/* runtime/std/system.c: OS failure helpers and libuv/sys bridges for host info, env map, signals, UUIDv7. */
#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <uv.h>
#ifdef _WIN32
#include <iphlpapi.h>
#else
#include <net/if.h>
#endif
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/list.h"
#include "base/map.h"
#include "base/strbuild.h"
#include "base/utf8.h"
#include "runtime/core/unwind.h"
#include "runtime/io/io.h"
#include "runtime/std/fail.h"
#include "runtime/sys/fs.h"
#include "runtime/sys/process.h"

/* ---- failure classification and cancellation helpers ---- */
MsFail ms_fail_new(void) { return (MsFail){.status = MS_STATUS_OK, .message = ms_string_empty()}; }
bool ms_fail_failed(const MsFail *f) { return f->status != MS_STATUS_OK; }
void ms_fail_free(MsFail *f) {
  ms_string_release(&f->message);
  f->message = ms_string_empty();
}
void ms_fail_status(MsFail *f, uint8_t status) {
  ms_fail_free(f);
  f->status = status;
}
void ms_fail_text(MsFail *f, const char *text) {
  ms_fail_free(f);
  f->status = MS_STATUS_FAILED;
  f->message = ms_string_from_span(ms_span_of_text(text));
}
void ms_fail_uv_text(MsFail *f, int code, const char *op, MsSpan name) {
  MsStrBuild b = ms_strbuild_new();
  ms_strbuild_append_text(&b, op);
  if (name.len != 0) {
    ms_strbuild_append_byte(&b, ' ');
    ms_strbuild_append(&b, name);
  }
  ms_strbuild_append_text(&b, ": ");
  ms_strbuild_append_text(&b, uv_strerror(code));
  ms_fail_free(f);
  f->status = MS_STATUS_FAILED;
  f->message = ms_strbuild_finish(&b);
  ms_strbuild_free(&b);
}
void ms_fail_uv(MsFail *f, int code, const char *op, MsSpan name) {
  static const struct {
    int uv;
    uint8_t st;
  } tbl[] = {{UV_ENOENT, MS_STATUS_NOT_FOUND},
             {UV_EEXIST, MS_STATUS_ALREADY_EXISTS},
             {UV_ENOTEMPTY, MS_STATUS_NOT_EMPTY},
             {UV_ENOTDIR, MS_STATUS_INVALID_INPUT},
             {UV_EISDIR, MS_STATUS_INVALID_INPUT},
             {UV_EINVAL, MS_STATUS_INVALID_INPUT},
             {UV_EACCES, MS_STATUS_PERMISSION_DENIED},
             {UV_EPERM, MS_STATUS_PERMISSION_DENIED},
             {UV_ENOTSUP, MS_STATUS_UNSUPPORTED},
             {UV_ENOSYS, MS_STATUS_UNSUPPORTED},
             {UV_EBUSY, MS_STATUS_BUSY},
             {UV_ETXTBSY, MS_STATUS_BUSY},
             {UV_ENAMETOOLONG, MS_STATUS_NAME_TOO_LONG},
             {UV_ELOOP, MS_STATUS_LINK_LOOP},
             {UV_ENOSPC, MS_STATUS_NO_SPACE},
             {UV_EROFS, MS_STATUS_READ_ONLY},
             {UV_EXDEV, MS_STATUS_CROSS_DEVICE},
             {UV_EMFILE, MS_STATUS_TOO_MANY_OPEN},
             {UV_ENFILE, MS_STATUS_TOO_MANY_OPEN}};
  code = ms_sys_fs_refine_error(code, (const char *)name.ptr, name.len);
  for (size_t i = 0; i < sizeof tbl / sizeof tbl[0]; i++)
    if (tbl[i].uv == code) {
      ms_fail_status(f, tbl[i].st);
      return;
    }
  ms_fail_uv_text(f, code, op, name);
}
uint8_t ms_fail_kill(int code, MsString *err) {
  MsFail f = ms_fail_new();
  if (code == UV_ESRCH)
    ms_fail_status(&f, MS_STATUS_NOT_FOUND);
  else if (code != 0)
    ms_fail_uv(&f, code, "kill", ms_span_of(NULL, 0));
  return ms_fail_finish(&f, err);
}
bool ms_fail_cancel_requested(void) { return !ms_pool_on_thread() && ms_cancel_flag() != 0; }
bool ms_fail_poll_cancel(MsFail *f) {
  if (!ms_fail_cancel_requested()) return false;
  ms_fail_text(f, "cancelled");
  return true;
}
uint8_t ms_fail_finish_at(MsFail *f, MsSpan detail, MsString *err) {
  const uint8_t st = f->status;
  *err = ms_string_empty();
  if (st != MS_STATUS_OK && ms_fail_cancel_requested()) {
    ms_fail_free(f);
    return MS_STATUS_CANCELLED;
  }
  if (st == MS_STATUS_FAILED) {
    *err = f->message;
    f->message = ms_string_empty();
  } else if (st != MS_STATUS_OK)
    *err = ms_string_from_span(detail);
  return st;
}
uint8_t ms_fail_finish(MsFail *f, MsString *err) { return ms_fail_finish_at(f, ms_span_of(NULL, 0), err); }
uint8_t ms_fail_finish_with(uint8_t st, MsString *text, MsString *err) {
  MsFail f = {.status = st, .message = *text};
  *text = ms_string_empty();
  return ms_fail_finish(&f, err);
}

/* ---- system, environment, and signal natives ---- */
enum { MAX_SIG = 64, STAMP_SEQUENCE_BITS = 12, SEED_MASK = 0x7ff };
typedef struct {
  MsString username;
  int64_t uid, gid;
  MsString home, shell;
} MsUserRow;
typedef struct {
  MsString model;
  int64_t speed_mhz, user, nice, system, idle, irq;
} MsCpuRow;
typedef struct {
  MsString name, address, netmask;
  int64_t family;
  MsString mac;
  uint8_t internal;
  int64_t scope_id;
} MsIfRow;
typedef struct {
  int64_t u_us, s_us, rss, minf, majf, inb, oub, nvc, niv;
} MsProcessResources;
_Static_assert(sizeof(MsUserRow) == 64 && sizeof(MsCpuRow) == 64 && sizeof(MsIfRow) == 88, "row layout");
static _Atomic int64_t last_stamp;

int64_t msstd_random_v7_next(int64_t millis, int64_t seed);
int64_t msstd_sys_platform_bits(void);
int64_t msstd_sys_cpu_count(void);
uint8_t msstd_sys_uname_field(int64_t kind, MsString *out, MsString *err);
uint8_t msstd_uv_fail(int64_t rc, const MsString *op, const MsString *name, MsString *err);
void msstd_system_constants(MsMap *out);
uint8_t msstd_system_user_info(MsUserRow *out, MsString *err);
uint8_t msstd_system_cpus(MsBytes *out, MsString *err);
uint8_t msstd_system_network_interfaces_raw(MsBytes *out, MsString *err);
uint8_t msstd_process_environment_map(MsMap *out, MsString *err);
uint8_t msstd_process_send_signal(int64_t pid, int64_t signal, MsString *err);
uint8_t msstd_process_kill(int64_t pid, int64_t signal, MsString *err);
uint8_t msstd_process_resource_usage(MsProcessResources *out, MsString *err);

static MsSpan no_span(void) { return ms_span_of(NULL, 0); }
static bool text_ok(const char *t) {
  const MsSpan s = ms_span_of_text(t);
  return ms_utf8_is_valid(s.ptr, s.len);
}
static MsString text_str(const char *t) { return ms_string_from_span(ms_span_of_text(t)); }
static uint8_t ret_status(uint8_t st, MsString *err) {
  MsFail f = ms_fail_new();
  ms_fail_status(&f, st);
  return ms_fail_finish(&f, err);
}
static uint8_t ret_uv(int rc, const char *op, MsSpan name, MsString *err) {
  MsFail f = ms_fail_new();
  if (rc != 0) ms_fail_uv(&f, rc, op, name);
  return ms_fail_finish(&f, err);
}

int64_t msstd_random_v7_next(int64_t millis, int64_t seed) {
  const int64_t fresh = (int64_t)((uint64_t)millis << STAMP_SEQUENCE_BITS) | (seed & SEED_MASK);
  int64_t last = atomic_load_explicit(&last_stamp, memory_order_relaxed), next;
  do {
    next = fresh > last ? fresh : last + 1;
  } while (
      !atomic_compare_exchange_weak_explicit(&last_stamp, &last, next, memory_order_relaxed, memory_order_relaxed));
  return next;
}
uint8_t msstd_uv_fail(int64_t rc, const MsString *op, const MsString *name, MsString *err) {
  MsFail f = ms_fail_new();
  if (rc != 0) {
    const MsSpan os = ms_string_span(op);
    char buf[64];
    const size_t n = os.len < sizeof buf - 1 ? os.len : sizeof buf - 1;
    if (n > 0) memcpy(buf, os.ptr, n);
    buf[n] = '\0';
    ms_fail_uv(&f, (int)rc, buf, ms_string_span(name));
  }
  return ms_fail_finish(&f, err);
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
  const uint16_t p = 1;
  uint8_t lo = 0;
  memcpy(&lo, &p, 1);
  return lo == 0 ? (b | 8) : b;
}
int64_t msstd_sys_cpu_count(void) {
  uv_cpu_info_t *cpus = NULL;
  int n = 0;
  if (uv_cpu_info(&cpus, &n) < 0) return 1;
  uv_free_cpu_info(cpus, n);
  return n > 0 ? n : 1;
}
uint8_t msstd_sys_uname_field(int64_t kind, MsString *out, MsString *err) {
  uv_utsname_t u;
  const int rc = uv_os_uname(&u);
  if (rc < 0) return ret_uv(rc, "uname", no_span(), err);
  char *t = kind == 2 ? u.release : (kind == 3 ? u.version : u.machine);
  size_t n = ms_span_of_text(t).len;
  while (n > 0 && (t[n - 1] == ' ' || t[n - 1] == '\n' || t[n - 1] == '\t')) n--;
  t[n] = '\0';
  if (!text_ok(t)) return ret_status(MS_STATUS_UNSUPPORTED, err);
  *out = text_str(t);
  return ret_status(MS_STATUS_OK, err);
}
void msstd_system_constants(MsMap *out) {
  *out = (MsMap){0};
#ifndef _WIN32
  static const struct {
    const char *k;
    int64_t v;
  } tbl[] = {{"SIGHUP", SIGHUP},   {"SIGINT", SIGINT},   {"SIGQUIT", SIGQUIT}, {"SIGABRT", SIGABRT},
             {"SIGKILL", SIGKILL}, {"SIGUSR1", SIGUSR1}, {"SIGSEGV", SIGSEGV}, {"SIGUSR2", SIGUSR2},
             {"SIGPIPE", SIGPIPE}, {"SIGALRM", SIGALRM}, {"SIGTERM", SIGTERM}, {"SIGCHLD", SIGCHLD},
             {"SIGCONT", SIGCONT}, {"SIGSTOP", SIGSTOP}, {"PRIORITY_LOW", 19}, {"PRIORITY_HIGH", -20}};
  for (size_t i = 0; i < sizeof tbl / sizeof tbl[0]; i++) {
    MsString k = text_str(tbl[i].k);
    int64_t v = tbl[i].v;
    ms_map_insert(out, &ms_desc_string, &ms_desc_int, (uint8_t *)&k, (uint8_t *)&v);
  }
#endif
}
uint8_t msstd_system_user_info(MsUserRow *out, MsString *err) {
  uv_passwd_t p;
  const int rc = uv_os_get_passwd(&p);
  if (rc < 0) return ret_uv(rc, "user", no_span(), err);
  const char *sh = p.shell != NULL ? p.shell : "";
  const bool ok = text_ok(p.username) && text_ok(p.homedir) && text_ok(sh);
  if (ok)
    *out = (MsUserRow){text_str(p.username), p.uid == (unsigned long)-1 ? -1 : (int64_t)p.uid,
                       p.gid == (unsigned long)-1 ? -1 : (int64_t)p.gid, text_str(p.homedir), text_str(sh)};
  uv_os_free_passwd(&p);
  return ret_status(ok ? MS_STATUS_OK : MS_STATUS_UNSUPPORTED, err);
}
uint8_t msstd_system_cpus(MsBytes *out, MsString *err) {
  uv_cpu_info_t *cpus = NULL;
  int n = 0;
  const int rc = uv_cpu_info(&cpus, &n);
  if (rc < 0) return ret_uv(rc, "cpus", no_span(), err);
  for (int i = 0; i < n; i++)
    if (!text_ok(cpus[i].model)) {
      uv_free_cpu_info(cpus, n);
      return ret_status(MS_STATUS_UNSUPPORTED, err);
    }
  *out = (MsBytes){0};
  ms_list_reserve(out, sizeof(MsCpuRow), (size_t)n);
  for (int i = 0; i < n; i++) {
    MsCpuRow r = {text_str(cpus[i].model),         cpus[i].speed,
                  (int64_t)cpus[i].cpu_times.user, (int64_t)cpus[i].cpu_times.nice,
                  (int64_t)cpus[i].cpu_times.sys,  (int64_t)cpus[i].cpu_times.idle,
                  (int64_t)cpus[i].cpu_times.irq};
    ms_list_push(out, sizeof r, &r);
  }
  uv_free_cpu_info(cpus, n);
  return ret_status(MS_STATUS_OK, err);
}
static bool ip_str(const uv_interface_address_t *it, bool mask, char *b, size_t n) {
  const struct sockaddr *sa = mask ? (const struct sockaddr *)&it->netmask : (const struct sockaddr *)&it->address;
  return sa->sa_family == AF_INET6 ? uv_ip6_name(mask ? &it->netmask.netmask6 : &it->address.address6, b, n) == 0
                                   : uv_ip4_name(mask ? &it->netmask.netmask4 : &it->address.address4, b, n) == 0;
}
uint8_t msstd_system_network_interfaces_raw(MsBytes *out, MsString *err) {
  uv_interface_address_t *items = NULL;
  int count = 0;
  const int rc = uv_interface_addresses(&items, &count);
  if (rc < 0) return ret_uv(rc, "interfaces", no_span(), err);
  *out = (MsBytes){0};
  const size_t n = (size_t)count;
  ms_list_reserve(out, sizeof(MsIfRow), n);
  bool ok = true;
  for (size_t i = 0; i < n && ok; i++) {
    char addr[64], mask[64], mac[18] = {0};
    if (!ip_str(&items[i], false, addr, sizeof addr) || !ip_str(&items[i], true, mask, sizeof mask) ||
        !text_ok(items[i].name)) {
      ok = false;
      break;
    }
    const uint8_t *m = (const uint8_t *)items[i].phys_addr;
    if (m[0] | m[1] | m[2] | m[3] | m[4] | m[5])
      snprintf(mac, sizeof mac, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    const uint32_t idx = if_nametoindex(items[i].name);
    MsIfRow r = {text_str(items[i].name),
                 text_str(addr),
                 text_str(mask),
                 ((const struct sockaddr *)&items[i].address)->sa_family == AF_INET6 ? 1 : 0,
                 text_str(mac),
                 items[i].is_internal != 0,
                 idx != 0 ? (int64_t)idx : (int64_t)i + 1};
    ms_list_push(out, sizeof r, &r);
  }
  uv_free_interface_addresses(items, count);
  if (!ok) {
    MsIfRow *rows = (MsIfRow *)(void *)out->ptr;
    for (size_t i = 0; i < out->len; i++) {
      ms_string_release(&rows[i].name);
      ms_string_release(&rows[i].address);
      ms_string_release(&rows[i].netmask);
      ms_string_release(&rows[i].mac);
    }
    ms_free(out->ptr);
    *out = (MsBytes){0};
    return ret_status(MS_STATUS_UNSUPPORTED, err);
  }
  return ret_status(MS_STATUS_OK, err);
}
uint8_t msstd_process_environment_map(MsMap *out, MsString *err) {
  *out = (MsMap){0};
  uv_env_item_t *items = NULL;
  int n = 0;
  const int rc = uv_os_environ(&items, &n);
  if (rc != 0) return ret_uv(rc, "environ", no_span(), err);
  for (int i = 0; i < n; i++)
    if (text_ok(items[i].name) && text_ok(items[i].value)) {
      MsString k = text_str(items[i].name), v = text_str(items[i].value);
      ms_map_insert(out, &ms_desc_string, &ms_desc_string, (uint8_t *)&k, (uint8_t *)&v);
    }
  uv_os_free_environ(items, n);
  return ret_status(MS_STATUS_OK, err);
}
static bool raise_self(int64_t pid, int sig) {
  if (!ms_sys_signal_self_by_raise() || pid != (int64_t)uv_os_getpid() || (sig != 2 && sig != 15)) return false;
  ms_io_stop_raise(sig);
  ms_sys_signal_raise(sig);
  return true;
}
uint8_t msstd_process_send_signal(int64_t pid, int64_t sig, MsString *err) {
  if (pid < INT32_MIN || pid > INT32_MAX || sig < 0 || sig > MAX_SIG) return ret_status(MS_STATUS_INVALID_INPUT, err);
  return raise_self(pid, (int)sig) ? ret_status(MS_STATUS_OK, err) : ms_fail_kill(uv_kill((int)pid, (int)sig), err);
}
uint8_t msstd_process_kill(int64_t pid, int64_t sig, MsString *err) {
  if (pid < INT32_MIN || pid > INT32_MAX || sig < 0 || sig >= MS_SYS_KILL_COUNT)
    return ret_status(MS_STATUS_INVALID_INPUT, err);
  const int own = sig == MS_SYS_KILL_INTERRUPT ? 2 : (sig == MS_SYS_KILL_TERMINATE ? 15 : 0);
  return (own != 0 && raise_self(pid, own)) ? ret_status(MS_STATUS_OK, err)
                                            : ms_fail_kill(ms_sys_kill_send(pid, (MsSysKill)sig), err);
}
static int64_t usecs(uv_timeval_t t) { return (int64_t)t.tv_sec * 1000000 + (int64_t)t.tv_usec; }
uint8_t msstd_process_resource_usage(MsProcessResources *out, MsString *err) {
  uv_rusage_t u;
  const int rc = uv_getrusage(&u);
  if (rc != 0) return ret_uv(rc, "getrusage", no_span(), err);
  *out = (MsProcessResources){usecs(u.ru_utime),     usecs(u.ru_stime),    (int64_t)u.ru_maxrss * 1024,
                              (int64_t)u.ru_minflt,  (int64_t)u.ru_majflt, (int64_t)u.ru_inblock,
                              (int64_t)u.ru_oublock, (int64_t)u.ru_nvcsw,  (int64_t)u.ru_nivcsw};
  return ret_status(MS_STATUS_OK, err);
}
