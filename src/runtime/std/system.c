/* runtime/std/system.c: thin libuv/sys queries for host info, env, signals, ids, usage. */
#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <uv.h>
#if defined(_WIN32)
#include <iphlpapi.h>
#else
#include <net/if.h>
#endif

#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/list.h"
#include "base/map.h"
#include "base/ostext.h"
#include "base/path.h"
#include "base/strbuild.h"
#include "base/utf8.h"
#include "runtime/core/alloc.h"
#include "runtime/entry/entry.h"
#include "runtime/io/stop.h"
#include "runtime/std/fail.h"
#include "runtime/sys/process.h"
#include "runtime/sys/sys.h"

enum { MAX_ID = 2147483647, MAX_SIG = 64, PATH_BUF = 1024, TITLE_BUF = 4096 };

typedef struct { MsString username; int64_t uid, gid; MsString home, shell; } MsUserRow;
typedef struct { int64_t total_mem, free_mem, avail_mem, uptime_ns; double l1, l5, l15; int64_t avail_par; } MsMetricsRow;
typedef struct { MsString model; int64_t speed_mhz, user, nice, system, idle, irq; } MsCpuRow;
typedef struct { MsString name, address, netmask; int64_t family; MsString mac; uint8_t internal; int64_t scope_id; } MsIfRow;
typedef struct { int64_t u_us, s_us, rss, minf, majf, inb, oub, nvc, niv; } MsProcessResources;
typedef struct { int64_t pid, parent_pid; MsString executable; int64_t uid, gid, euid, egid; } MsProcessInfoRaw;
typedef struct { int64_t allocations, allocated_bytes, list_copies, list_copy_bytes, string_clones, string_clone_bytes, operations; } MsProcessCounts;

_Static_assert(sizeof(MsUserRow) == 64 && sizeof(MsMetricsRow) == 64 && sizeof(MsCpuRow) == 64 && sizeof(MsIfRow) == 88 && sizeof(MsProcessInfoRaw) == 64, "row layout");

int64_t msstd_sys_platform_bits(void);
int64_t msstd_sys_cpu_count(void);
uint8_t msstd_sys_query_text(int64_t kind, MsString *out, MsString *err);
void msstd_system_constants(MsMap *out);
uint8_t msstd_system_user_info(MsUserRow *out, MsString *err);
uint8_t msstd_system_get_priority(int64_t pid, int64_t *out, MsString *err);
uint8_t msstd_system_set_priority(int64_t pid, int64_t prio, MsString *err);
uint8_t msstd_system_cpus(MsBytes *out, MsString *err);
uint8_t msstd_system_metrics(MsMetricsRow *out, MsString *err);
uint8_t msstd_system_network_interfaces_raw(MsBytes *out, MsString *err);
uint8_t msstd_process_working_directory(MsString *out, MsString *err);
uint8_t msstd_process_change_directory(const MsString *path, MsString *err);
uint8_t msstd_process_environment_map(MsMap *out, MsString *err);
uint8_t msstd_process_set_environment(const MsString *name, uint8_t has_val, const MsString *val, MsString *err);
uint8_t msstd_process_environment_is_set(const MsString *name);
uint8_t msstd_process_send_signal(int64_t pid, int64_t signal, MsString *err);
uint8_t msstd_process_kill(int64_t pid, int64_t signal, MsString *err);
uint8_t msstd_process_groups(MsList *out, MsString *err);
uint8_t msstd_process_user_groups(const MsString *username, MsList *out, MsString *err);
uint8_t msstd_process_set_groups(const MsList *groups, MsString *err);
uint8_t msstd_process_set_identity(int64_t kind, int64_t id, MsString *err);
uint8_t msstd_process_title(MsString *out, MsString *err);
uint8_t msstd_process_set_title(const MsString *title, MsString *err);
int64_t msstd_process_memory_stat(int64_t constrained);
uint8_t msstd_process_resource_usage(MsProcessResources *out, MsString *err);
uint8_t msstd_process_info_raw(MsProcessInfoRaw *out, MsString *err);
uint8_t msstd_process_runtime_counts(MsProcessCounts *out);
int64_t msstd_process_uptime(void);

static MsSpan no_span(void) { return ms_span_of(NULL, 0); }
static bool text_ok(const char *t) { const MsSpan s = ms_span_of_text(t); return ms_utf8_is_valid(s.ptr, s.len); }
static MsString text_str(const char *t) { return ms_string_from_span(ms_span_of_text(t)); }
static int64_t clamp_i64(uint64_t v) { return v > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)v; }

static uint8_t ret_status(uint8_t st, MsString *err) {
  MsFail f = ms_fail_new(); ms_fail_status(&f, st); return ms_fail_finish(&f, err);
}

static uint8_t ret_uv(int rc, const char *op, MsSpan name, MsString *err) {
  MsFail f = ms_fail_new(); if (rc != 0) ms_fail_uv(&f, rc, op, name); return ms_fail_finish(&f, err);
}

static uint8_t utf8_out(const char *t, MsString *out, MsString *err) {
  if (!text_ok(t)) return ret_status(MS_STATUS_UNSUPPORTED, err);
  *out = text_str(t); return ret_status(MS_STATUS_OK, err);
}

int64_t msstd_sys_platform_bits(void) {
#if defined(_WIN32)
  int64_t b = 2;
#elif defined(__APPLE__)
  int64_t b = 1;
#elif defined(__linux__)
  int64_t b = 0;
#else
  int64_t b = 3;
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
  b |= 4;
#endif
  const uint16_t p = 1; uint8_t lo = 0; memcpy(&lo, &p, 1);
  return lo == 0 ? (b | 8) : b;
}

int64_t msstd_sys_cpu_count(void) {
  uv_cpu_info_t *cpus = NULL; int n = 0;
  if (uv_cpu_info(&cpus, &n) < 0) return 1;
  uv_free_cpu_info(cpus, n);
  return n > 0 ? n : 1;
}

uint8_t msstd_sys_query_text(int64_t kind, MsString *out, MsString *err) {
  if (kind <= 1) {
    char stack[PATH_BUF]; size_t sz = sizeof stack;
    int rc = kind == 0 ? uv_os_gethostname(stack, &sz) : uv_os_homedir(stack, &sz);
    if (rc != UV_ENOBUFS) return rc < 0 ? ret_uv(rc, "sys", no_span(), err) : utf8_out(stack, out, err);
    char *heap = ms_alloc(sz);
    rc = kind == 0 ? uv_os_gethostname(heap, &sz) : uv_os_homedir(heap, &sz);
    const uint8_t st = rc < 0 ? ret_uv(rc, "sys", no_span(), err) : utf8_out(heap, out, err);
    ms_free(heap);
    return st;
  }
  uv_utsname_t u; const int rc = uv_os_uname(&u);
  if (rc < 0) return ret_uv(rc, "uname", no_span(), err);
  char *t = kind == 2 ? u.release : (kind == 3 ? u.version : u.machine);
  size_t n = ms_span_of_text(t).len;
  while (n > 0 && (t[n - 1] == ' ' || t[n - 1] == '\n' || t[n - 1] == '\t')) n--;
  t[n] = '\0';
  return utf8_out(t, out, err);
}

void msstd_system_constants(MsMap *out) {
  *out = (MsMap){0};
#ifndef _WIN32
  static const struct { const char *k; int64_t v; } tbl[] = {
    {"SIGHUP", SIGHUP}, {"SIGINT", SIGINT}, {"SIGQUIT", SIGQUIT}, {"SIGABRT", SIGABRT}, {"SIGKILL", SIGKILL},
    {"SIGUSR1", SIGUSR1}, {"SIGSEGV", SIGSEGV}, {"SIGUSR2", SIGUSR2}, {"SIGPIPE", SIGPIPE}, {"SIGALRM", SIGALRM},
    {"SIGTERM", SIGTERM}, {"SIGCHLD", SIGCHLD}, {"SIGCONT", SIGCONT}, {"SIGSTOP", SIGSTOP},
    {"PRIORITY_LOW", 19}, {"PRIORITY_HIGH", -20}};
  for (size_t i = 0; i < sizeof tbl / sizeof tbl[0]; i++) {
    MsString k = text_str(tbl[i].k); int64_t v = tbl[i].v;
    ms_map_insert(out, &ms_desc_string, &ms_desc_int, (uint8_t *)&k, (uint8_t *)&v);
  }
#endif
}

uint8_t msstd_system_user_info(MsUserRow *out, MsString *err) {
  uv_passwd_t p; const int rc = uv_os_get_passwd(&p);
  if (rc < 0) return ret_uv(rc, "user", no_span(), err);
  const char *sh = p.shell != NULL ? p.shell : "";
  const bool ok = text_ok(p.username) && text_ok(p.homedir) && text_ok(sh);
  if (ok) *out = (MsUserRow){text_str(p.username), p.uid == (unsigned long)-1 ? -1 : (int64_t)p.uid,
    p.gid == (unsigned long)-1 ? -1 : (int64_t)p.gid, text_str(p.homedir), text_str(sh)};
  uv_os_free_passwd(&p);
  return ret_status(ok ? MS_STATUS_OK : MS_STATUS_UNSUPPORTED, err);
}

uint8_t msstd_system_get_priority(int64_t pid, int64_t *out, MsString *err) {
  if (pid < 0 || pid > INT32_MAX) return ret_status(MS_STATUS_INVALID_INPUT, err);
  int p = 0; const int rc = uv_os_getpriority((uv_pid_t)pid, &p);
  if (rc == 0) *out = p;
  return ret_uv(rc, "getpriority", no_span(), err);
}

uint8_t msstd_system_set_priority(int64_t pid, int64_t prio, MsString *err) {
  if (pid < 0 || pid > INT32_MAX || prio < -20 || prio > 19) return ret_status(MS_STATUS_INVALID_INPUT, err);
  return ret_uv(uv_os_setpriority((uv_pid_t)pid, (int)prio), "setpriority", no_span(), err);
}

uint8_t msstd_system_cpus(MsBytes *out, MsString *err) {
  uv_cpu_info_t *cpus = NULL; int n = 0;
  const int rc = uv_cpu_info(&cpus, &n);
  if (rc < 0) return ret_uv(rc, "cpus", no_span(), err);
  for (int i = 0; i < n; i++) if (!text_ok(cpus[i].model)) { uv_free_cpu_info(cpus, n); return ret_status(MS_STATUS_UNSUPPORTED, err); }
  *out = (MsBytes){0};
  ms_list_reserve(out, sizeof(MsCpuRow), (size_t)n);
  for (int i = 0; i < n; i++) {
    MsCpuRow r = {text_str(cpus[i].model), cpus[i].speed, (int64_t)cpus[i].cpu_times.user,
      (int64_t)cpus[i].cpu_times.nice, (int64_t)cpus[i].cpu_times.sys, (int64_t)cpus[i].cpu_times.idle, (int64_t)cpus[i].cpu_times.irq};
    ms_list_push(out, sizeof r, &r);
  }
  uv_free_cpu_info(cpus, n);
  return ret_status(MS_STATUS_OK, err);
}

uint8_t msstd_system_metrics(MsMetricsRow *out, MsString *err) {
  double up = 0, l[3] = {0, 0, 0}; const int rc = uv_uptime(&up);
  if (rc < 0) return ret_uv(rc, "uptime", no_span(), err);
  uv_loadavg(l);
  const int64_t fm = clamp_i64(uv_get_free_memory());
  *out = (MsMetricsRow){clamp_i64(uv_get_total_memory()), fm, fm, (int64_t)(up * 1e9), l[0], l[1], l[2], uv_available_parallelism()};
  return ret_status(MS_STATUS_OK, err);
}

static bool ip_str(const uv_interface_address_t *it, bool mask, char *b, size_t n) {
  const struct sockaddr *sa = mask ? (const struct sockaddr *)&it->netmask : (const struct sockaddr *)&it->address;
  return sa->sa_family == AF_INET6 ? uv_ip6_name(mask ? &it->netmask.netmask6 : &it->address.address6, b, n) == 0
                                   : uv_ip4_name(mask ? &it->netmask.netmask4 : &it->address.address4, b, n) == 0;
}

uint8_t msstd_system_network_interfaces_raw(MsBytes *out, MsString *err) {
  uv_interface_address_t *items = NULL; int count = 0;
  const int rc = uv_interface_addresses(&items, &count);
  if (rc < 0) return ret_uv(rc, "interfaces", no_span(), err);
  *out = (MsBytes){0};
  const size_t n = (size_t)count;
  ms_list_reserve(out, sizeof(MsIfRow), n);
  bool ok = true;
  for (size_t i = 0; i < n && ok; i++) {
    char addr[64], mask[64], mac[18] = {0};
    if (!ip_str(&items[i], false, addr, sizeof addr) || !ip_str(&items[i], true, mask, sizeof mask) || !text_ok(items[i].name)) { ok = false; break; }
    const uint8_t *m = (const uint8_t *)items[i].phys_addr;
    if (m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) snprintf(mac, sizeof mac, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    const uint32_t idx = if_nametoindex(items[i].name);
    MsIfRow r = {text_str(items[i].name), text_str(addr), text_str(mask),
      ((const struct sockaddr *)&items[i].address)->sa_family == AF_INET6 ? 1 : 0, text_str(mac), items[i].is_internal != 0, idx != 0 ? (int64_t)idx : (int64_t)i + 1};
    ms_list_push(out, sizeof r, &r);
  }
  uv_free_interface_addresses(items, count);
  if (!ok) {
    MsIfRow *rows = (MsIfRow *)(void *)out->ptr;
    for (size_t i = 0; i < out->len; i++) { ms_string_release(&rows[i].name); ms_string_release(&rows[i].address); ms_string_release(&rows[i].netmask); ms_string_release(&rows[i].mac); }
    ms_free(out->ptr); *out = (MsBytes){0};
    return ret_status(MS_STATUS_UNSUPPORTED, err);
  }
  return ret_status(MS_STATUS_OK, err);
}

uint8_t msstd_process_working_directory(MsString *out, MsString *err) {
  size_t cap = PATH_BUF, sz = cap; char *buf = ms_alloc(cap); int rc = uv_cwd(buf, &sz);
  if (rc == UV_ENOBUFS) { cap = sz > cap ? sz : cap * 2; buf = ms_realloc(buf, cap); sz = cap; rc = uv_cwd(buf, &sz); }
  uint8_t st = MS_STATUS_OK;
  if (rc != 0) st = ret_uv(rc, "getwd", no_span(), err);
  else if (!ms_utf8_is_valid((const uint8_t *)buf, sz)) st = ret_status(MS_STATUS_UNSUPPORTED, err);
  else { ms_path_from_os(buf, sz); *out = ms_string_from_span(ms_span_of((const uint8_t *)buf, sz)); *err = ms_string_empty(); }
  ms_free(buf);
  return st;
}

uint8_t msstd_process_change_directory(const MsString *path, MsString *err) {
  const MsSpan name = ms_string_span(path);
  if (name.len == 0 || ms_span_has_byte(name, 0)) return ret_status(MS_STATUS_INVALID_INPUT, err);
  MsOsText os = ms_os_text_new(name); const int rc = uv_chdir(os.ptr); ms_os_text_free(&os);
  return ret_uv(rc, "chdir", name, err);
}

uint8_t msstd_process_environment_map(MsMap *out, MsString *err) {
  *out = (MsMap){0};
  uv_env_item_t *items = NULL; int n = 0; const int rc = uv_os_environ(&items, &n);
  if (rc != 0) return ret_uv(rc, "environ", no_span(), err);
  for (int i = 0; i < n; i++) {
    if (text_ok(items[i].name) && text_ok(items[i].value)) {
      MsString k = text_str(items[i].name), v = text_str(items[i].value);
      ms_map_insert(out, &ms_desc_string, &ms_desc_string, (uint8_t *)&k, (uint8_t *)&v);
    }
  }
  uv_os_free_environ(items, n);
  return ret_status(MS_STATUS_OK, err);
}

uint8_t msstd_process_set_environment(const MsString *name, uint8_t has_val, const MsString *val, MsString *err) {
  const MsSpan k = ms_string_span(name), v = ms_string_span(val);
  if (k.len == 0 || ms_span_has_byte(k, 0) || ms_span_has_byte(k, '=') || (has_val != 0 && ms_span_has_byte(v, 0)))
    return ret_status(MS_STATUS_INVALID_INPUT, err);
  MsOsText ko = ms_os_text_new(k); int rc = 0;
  if (has_val == 0) rc = uv_os_unsetenv(ko.ptr);
  else { MsOsText vo = ms_os_text_new(v); rc = uv_os_setenv(ko.ptr, vo.ptr); ms_os_text_free(&vo); }
  ms_os_text_free(&ko);
  return ret_uv(rc, "setenv", k, err);
}

uint8_t msstd_process_environment_is_set(const MsString *name) {
  const MsSpan k = ms_string_span(name);
  if (ms_span_has_byte(k, '=') || ms_span_has_byte(k, 0)) return 0;
  MsOsText ko = ms_os_text_new(k); char buf[PATH_BUF]; size_t sz = sizeof buf;
  const int rc = uv_os_getenv(ko.ptr, buf, &sz);
  ms_os_text_free(&ko);
  return rc == 0 || rc == UV_ENOBUFS ? 1 : 0;
}

static bool raise_self(int64_t pid, int sig) {
  if (!ms_sys_signal_self_by_raise() || pid != (int64_t)uv_os_getpid() || (sig != 2 && sig != 15)) return false;
  ms_io_stop_raise(sig); ms_sys_signal_raise(sig);
  return true;
}

uint8_t msstd_process_send_signal(int64_t pid, int64_t sig, MsString *err) {
  if (pid < INT32_MIN || pid > INT32_MAX || sig < 0 || sig > MAX_SIG) return ret_status(MS_STATUS_INVALID_INPUT, err);
  return raise_self(pid, (int)sig) ? ret_status(MS_STATUS_OK, err) : ms_fail_kill(uv_kill((int)pid, (int)sig), err);
}

uint8_t msstd_process_kill(int64_t pid, int64_t sig, MsString *err) {
  if (pid < INT32_MIN || pid > INT32_MAX || sig < 0 || sig >= MS_SYS_KILL_COUNT) return ret_status(MS_STATUS_INVALID_INPUT, err);
  const int own = sig == MS_SYS_KILL_INTERRUPT ? 2 : (sig == MS_SYS_KILL_TERMINATE ? 15 : 0);
  return (own != 0 && raise_self(pid, own)) ? ret_status(MS_STATUS_OK, err) : ms_fail_kill(ms_sys_kill_send(pid, (MsSysKill)sig), err);
}

static MsList i64_list(const int64_t *p, size_t n) {
  MsList l = {0}; ms_list_reserve(&l, sizeof(int64_t), n);
  for (size_t i = 0; i < n; i++) ms_list_push(&l, sizeof(int64_t), &p[i]);
  return l;
}

uint8_t msstd_process_groups(MsList *out, MsString *err) {
  int64_t *g = NULL; size_t n = 0; const int rc = ms_sys_process_groups(&g, &n);
  if (rc != 0) return ret_uv(rc, "getgroups", no_span(), err);
  *out = i64_list(g, n); ms_free(g);
  return ret_status(MS_STATUS_OK, err);
}

uint8_t msstd_process_user_groups(const MsString *username, MsList *out, MsString *err) {
  const MsSpan name = ms_string_span(username);
  if (name.len == 0 || ms_span_has_byte(name, 0)) return ret_status(MS_STATUS_INVALID_INPUT, err);
  MsOsText os = ms_os_text_new(name); int64_t *g = NULL; size_t n = 0;
  const int rc = ms_sys_process_user_groups(os.ptr, &g, &n);
  ms_os_text_free(&os);
  if (rc == UV_ENOENT) {
    MsStrBuild b = ms_strbuild_new(); ms_strbuild_append_text(&b, "user: unknown user "); ms_strbuild_append(&b, name);
    MsString msg = ms_strbuild_finish(&b);
    return ms_fail_finish_with(MS_STATUS_FAILED, &msg, err);
  }
  if (rc != 0) return ret_uv(rc, "getgrouplist", no_span(), err);
  *out = i64_list(g, n); ms_free(g);
  return ret_status(MS_STATUS_OK, err);
}

uint8_t msstd_process_set_groups(const MsList *groups, MsString *err) {
  const int64_t *p = (const int64_t *)(const void *)groups->ptr;
  for (size_t i = 0; i < groups->len; i++) if (p[i] < 0 || p[i] > MAX_ID) return ret_status(MS_STATUS_INVALID_INPUT, err);
  return ret_uv(ms_sys_process_set_groups(p, groups->len), "setgroups", no_span(), err);
}

uint8_t msstd_process_set_identity(int64_t kind, int64_t id, MsString *err) {
  static const MsSysIdentity ks[] = {MS_SYS_ID_UID, MS_SYS_ID_GID, MS_SYS_ID_EUID, MS_SYS_ID_EGID};
  if (id < 0 || id > MAX_ID || kind < 0 || (size_t)kind >= sizeof ks / sizeof ks[0]) return ret_status(MS_STATUS_INVALID_INPUT, err);
  return ret_uv(ms_sys_process_set_identity(ks[kind], (uint32_t)id), "set identity", no_span(), err);
}

uint8_t msstd_process_title(MsString *out, MsString *err) {
  char buf[TITLE_BUF]; const int rc = uv_get_process_title(buf, sizeof buf);
  return rc != 0 ? ret_uv(rc, "title", no_span(), err) : utf8_out(buf, out, err);
}

uint8_t msstd_process_set_title(const MsString *title, MsString *err) {
  const MsSpan t = ms_string_span(title);
  if (ms_span_has_byte(t, 0) || ms_span_has_byte(t, '\n')) return ret_status(MS_STATUS_INVALID_INPUT, err);
  char *c = ms_alloc(t.len + 1); __builtin_memcpy(c, t.ptr, t.len); c[t.len] = '\0';
  const int rc = uv_set_process_title(c); ms_free(c);
  return ret_uv(rc, "set title", no_span(), err);
}

int64_t msstd_process_memory_stat(int64_t constrained) {
  const uint64_t b = constrained ? uv_get_constrained_memory() : uv_get_available_memory();
  return b > (uint64_t)INT64_MAX ? 0 : (int64_t)b;
}

static int64_t usecs(uv_timeval_t t) { return (int64_t)t.tv_sec * 1000000 + (int64_t)t.tv_usec; }

uint8_t msstd_process_resource_usage(MsProcessResources *out, MsString *err) {
  uv_rusage_t u; const int rc = uv_getrusage(&u);
  if (rc != 0) return ret_uv(rc, "getrusage", no_span(), err);
  *out = (MsProcessResources){usecs(u.ru_utime), usecs(u.ru_stime), (int64_t)u.ru_maxrss * 1024,
    (int64_t)u.ru_minflt, (int64_t)u.ru_majflt, (int64_t)u.ru_inblock, (int64_t)u.ru_oublock, (int64_t)u.ru_nvcsw, (int64_t)u.ru_nivcsw};
  return ret_status(MS_STATUS_OK, err);
}

uint8_t msstd_process_info_raw(MsProcessInfoRaw *out, MsString *err) {
  size_t cap = PATH_BUF, sz = 0; char *buf = ms_alloc(cap); int rc = 0;
  for (;;) {
    sz = cap; rc = uv_exepath(buf, &sz);
    if (rc != UV_ENOBUFS && !(rc == 0 && sz >= cap - 1)) break;
    cap *= 2; buf = ms_realloc(buf, cap);
  }
  uint8_t st = MS_STATUS_OK;
  if (rc != 0) st = ret_uv(rc, "executable", no_span(), err);
  else if (!ms_utf8_is_valid((const uint8_t *)buf, sz)) st = ret_status(MS_STATUS_UNSUPPORTED, err);
  else {
    *out = (MsProcessInfoRaw){(int64_t)uv_os_getpid(), (int64_t)uv_os_getppid(),
      ms_string_from_span(ms_span_of((const uint8_t *)buf, sz)),
      ms_sys_process_identity(MS_SYS_ID_UID), ms_sys_process_identity(MS_SYS_ID_GID),
      ms_sys_process_identity(MS_SYS_ID_EUID), ms_sys_process_identity(MS_SYS_ID_EGID)};
    *err = ms_string_empty();
  }
  ms_free(buf);
  return st;
}

uint8_t msstd_process_runtime_counts(MsProcessCounts *out) {
  *out = (MsProcessCounts){.operations = ms_core_operations()};
  ms_alloc_counts(&out->allocations, &out->allocated_bytes);
  return MS_STATUS_OK;
}

int64_t msstd_process_uptime(void) {
  static _Atomic int64_t origin0;
  const int64_t now = ms_sys_monotonic_ns();
  int64_t org = msrt_start_nanos();
  if (org == 0) {
    int64_t unset = 0;
    (void)atomic_compare_exchange_strong(&origin0, &unset, now);
    org = atomic_load(&origin0);
  }
  return now - org;
}
