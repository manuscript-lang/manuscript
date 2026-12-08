/* runtime/std/system.c: thin libuv host/system query wrappers; platform selection lives in @std/internal/system.ms. */
#define _POSIX_C_SOURCE 200809L

#include <signal.h>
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
#include "base/utf8.h"

typedef struct { MsString username; int64_t uid, gid; MsString home, shell; } MsUserRow;
typedef struct { int64_t total_mem, free_mem, avail_mem, uptime_ns; double l1, l5, l15; int64_t avail_par; } MsMetricsRow;
typedef struct { MsString model; int64_t speed_mhz, user, nice, system, idle, irq; } MsCpuRow;
typedef struct { MsString name, address, netmask; int64_t family; MsString mac; uint8_t internal; int64_t scope_id; } MsIfRow;

_Static_assert(sizeof(MsUserRow) == 64, "UserInfoOut layout");
_Static_assert(sizeof(MsMetricsRow) == 64, "MetricsOut layout");
_Static_assert(sizeof(MsCpuRow) == 64, "CpuOut layout");
_Static_assert(sizeof(MsIfRow) == 88, "InterfaceOut layout");

int64_t msstd_sys_platform_bits(void);
int64_t msstd_sys_cpu_count(void);
uint8_t msstd_sys_query_text(int64_t kind, MsString *out, MsString *err);
void msstd_system_constants(MsMap *out);
uint8_t msstd_system_user_info(MsUserRow *out, MsString *err);
uint8_t msstd_system_get_priority(int64_t pid, int64_t *out, MsString *err);
uint8_t msstd_system_set_priority(int64_t pid, int64_t priority, MsString *err);
uint8_t msstd_system_cpus(MsBytes *out, MsString *err);
uint8_t msstd_system_metrics(MsMetricsRow *out, MsString *err);
uint8_t msstd_system_network_interfaces(MsBytes *out, MsString *err);

static uint8_t fail_msg(uint8_t s, const char *t, MsString *e) {
  if (e != NULL) *e = t == NULL ? ms_string_empty() : ms_string_from_span(ms_span_of_text(t));
  return s;
}

static uint8_t fail_uv(int c, MsString *e) {
  if (c == UV_EINVAL) return fail_msg(MS_STATUS_INVALID_INPUT, NULL, e);
  if (c == UV_ESRCH || c == UV_ENOENT) return fail_msg(MS_STATUS_NOT_FOUND, NULL, e);
  if (c == UV_EPERM || c == UV_EACCES) return fail_msg(MS_STATUS_PERMISSION_DENIED, NULL, e);
  if (c == UV_ENOSYS || c == UV_ENOTSUP) return fail_msg(MS_STATUS_UNSUPPORTED, NULL, e);
  return fail_msg(MS_STATUS_FAILED, uv_strerror(c), e);
}

static bool valid_utf8(const char *t) {
  const MsSpan s = ms_span_of_text(t);
  return ms_utf8_is_valid(s.ptr, s.len);
}

static uint8_t text_out(const char *t, MsString *out, MsString *err) {
  if (!valid_utf8(t)) return fail_msg(MS_STATUS_UNSUPPORTED, NULL, err);
  *out = ms_string_from_span(ms_span_of_text(t));
  return MS_STATUS_OK;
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
  const uint16_t probe = 1;
  uint8_t lo = 0;
  memcpy(&lo, &probe, 1);
  if (lo == 0) b |= 8;
  return b;
}

int64_t msstd_sys_cpu_count(void) {
  uv_cpu_info_t *cpus = NULL;
  int n = 0;
  if (uv_cpu_info(&cpus, &n) < 0) return 1;
  uv_free_cpu_info(cpus, n);
  return n > 0 ? n : 1;
}

uint8_t msstd_sys_query_text(int64_t kind, MsString *out, MsString *err) {
  if (kind <= 1) {
    char buf[1024];
    size_t sz = sizeof buf;
    int rc = kind == 0 ? uv_os_gethostname(buf, &sz) : uv_os_homedir(buf, &sz);
    if (rc != UV_ENOBUFS) return rc < 0 ? fail_uv(rc, err) : text_out(buf, out, err);
    char *grown = ms_alloc(sz);
    rc = kind == 0 ? uv_os_gethostname(grown, &sz) : uv_os_homedir(grown, &sz);
    const uint8_t st = rc < 0 ? fail_uv(rc, err) : text_out(grown, out, err);
    ms_free(grown);
    return st;
  }
  uv_utsname_t u;
  const int rc = uv_os_uname(&u);
  if (rc < 0) return fail_uv(rc, err);
  char *t = kind == 2 ? u.release : (kind == 3 ? u.version : u.machine);
  size_t len = ms_span_of_text(t).len;
  while (len > 0 && (t[len - 1] == ' ' || t[len - 1] == '\n' || t[len - 1] == '\t')) len--;
  t[len] = '\0';
  return text_out(t, out, err);
}

void msstd_system_constants(MsMap *out) {
  *out = (MsMap){0};
#ifndef _WIN32
  static const struct { const char *k; int64_t v; } tbl[] = {
      {"SIGHUP", SIGHUP},   {"SIGINT", SIGINT},   {"SIGQUIT", SIGQUIT}, {"SIGABRT", SIGABRT},
      {"SIGKILL", SIGKILL}, {"SIGUSR1", SIGUSR1}, {"SIGSEGV", SIGSEGV}, {"SIGUSR2", SIGUSR2},
      {"SIGPIPE", SIGPIPE}, {"SIGALRM", SIGALRM}, {"SIGTERM", SIGTERM}, {"SIGCHLD", SIGCHLD},
      {"SIGCONT", SIGCONT}, {"SIGSTOP", SIGSTOP}, {"PRIORITY_LOW", 19}, {"PRIORITY_HIGH", -20}};
  for (size_t i = 0; i < sizeof tbl / sizeof tbl[0]; i++) {
    MsString key = ms_string_from_span(ms_span_of_text(tbl[i].k));
    int64_t val = tbl[i].v;
    ms_map_insert(out, &ms_desc_string, &ms_desc_int, (uint8_t *)&key, (uint8_t *)&val);
  }
#endif
}

uint8_t msstd_system_user_info(MsUserRow *out, MsString *err) {
  uv_passwd_t p;
  const int rc = uv_os_get_passwd(&p);
  if (rc < 0) return fail_uv(rc, err);
  const char *sh = p.shell != NULL ? p.shell : "";
  const bool ok = valid_utf8(p.username) && valid_utf8(p.homedir) && valid_utf8(sh);
  if (ok) {
    *out = (MsUserRow){
        .username = ms_string_from_span(ms_span_of_text(p.username)),
        .uid = p.uid == (unsigned long)-1 ? -1 : (int64_t)p.uid,
        .gid = p.gid == (unsigned long)-1 ? -1 : (int64_t)p.gid,
        .home = ms_string_from_span(ms_span_of_text(p.homedir)),
        .shell = ms_string_from_span(ms_span_of_text(sh)),
    };
  }
  uv_os_free_passwd(&p);
  return ok ? MS_STATUS_OK : fail_msg(MS_STATUS_UNSUPPORTED, NULL, err);
}

uint8_t msstd_system_get_priority(int64_t pid, int64_t *out, MsString *err) {
  if (pid < 0 || pid > INT32_MAX) return fail_msg(MS_STATUS_INVALID_INPUT, NULL, err);
  int prio = 0;
  const int rc = uv_os_getpriority((uv_pid_t)pid, &prio);
  if (rc < 0) return fail_uv(rc, err);
  *out = prio;
  return MS_STATUS_OK;
}

uint8_t msstd_system_set_priority(int64_t pid, int64_t prio, MsString *err) {
  if (pid < 0 || pid > INT32_MAX || prio < -20 || prio > 19) return fail_msg(MS_STATUS_INVALID_INPUT, NULL, err);
  const int rc = uv_os_setpriority((uv_pid_t)pid, (int)prio);
  return rc < 0 ? fail_uv(rc, err) : MS_STATUS_OK;
}

uint8_t msstd_system_cpus(MsBytes *out, MsString *err) {
  uv_cpu_info_t *cpus = NULL;
  int n = 0;
  const int rc = uv_cpu_info(&cpus, &n);
  if (rc < 0) return fail_uv(rc, err);
  for (int i = 0; i < n; i++) {
    if (!valid_utf8(cpus[i].model)) { uv_free_cpu_info(cpus, n); return fail_msg(MS_STATUS_UNSUPPORTED, NULL, err); }
  }
  *out = (MsBytes){0};
  ms_list_reserve(out, sizeof(MsCpuRow), (size_t)n);
  for (int i = 0; i < n; i++) {
    MsCpuRow r = {
        .model = ms_string_from_span(ms_span_of_text(cpus[i].model)),
        .speed_mhz = cpus[i].speed,
        .user = (int64_t)cpus[i].cpu_times.user,
        .nice = (int64_t)cpus[i].cpu_times.nice,
        .system = (int64_t)cpus[i].cpu_times.sys,
        .idle = (int64_t)cpus[i].cpu_times.idle,
        .irq = (int64_t)cpus[i].cpu_times.irq,
    };
    ms_list_push(out, sizeof r, &r);
  }
  uv_free_cpu_info(cpus, n);
  return MS_STATUS_OK;
}

static int64_t clamp_i64(uint64_t v) { return v > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)v; }

uint8_t msstd_system_metrics(MsMetricsRow *out, MsString *err) {
  double up = 0, load[3] = {0, 0, 0};
  const int rc = uv_uptime(&up);
  if (rc < 0) return fail_uv(rc, err);
  uv_loadavg(load);
  const int64_t free_m = clamp_i64(uv_get_free_memory());
  *out = (MsMetricsRow){
      .total_mem = clamp_i64(uv_get_total_memory()),
      .free_mem = free_m,
      .avail_mem = free_m,
      .uptime_ns = (int64_t)(up * 1e9),
      .l1 = load[0],
      .l5 = load[1],
      .l15 = load[2],
      .avail_par = uv_available_parallelism(),
  };
  return MS_STATUS_OK;
}

static bool addr_str(const uv_interface_address_t *it, bool mask, char *buf, size_t cap) {
  const struct sockaddr *sa = mask ? (const struct sockaddr *)&it->netmask : (const struct sockaddr *)&it->address;
  return sa->sa_family == AF_INET6
             ? uv_ip6_name(mask ? &it->netmask.netmask6 : &it->address.address6, buf, cap) == 0
             : uv_ip4_name(mask ? &it->netmask.netmask4 : &it->address.address4, buf, cap) == 0;
}

uint8_t msstd_system_network_interfaces(MsBytes *out, MsString *err) {
  uv_interface_address_t *items = NULL;
  int count = 0;
  const int rc = uv_interface_addresses(&items, &count);
  if (rc < 0) return fail_uv(rc, err);
  const size_t n = (size_t)count;
  size_t *ord = ms_alloc((n + 1) * sizeof *ord);
  int64_t *scopes = ms_alloc((n + 1) * sizeof *scopes);
  MsIfRow *rows = ms_alloc((n + 1) * sizeof *rows);
  bool ok = true;
  size_t built = 0;
  for (size_t i = 0; i < n; i++) {
    ord[i] = i;
    const uint32_t idx = if_nametoindex(items[i].name);
    scopes[i] = idx != 0 ? (int64_t)idx : (int64_t)i + 1;
    char addr[64], mask[64], mac[18] = {0};
    if (!addr_str(&items[i], false, addr, sizeof addr) || !addr_str(&items[i], true, mask, sizeof mask) ||
        !valid_utf8(items[i].name)) {
      ok = false;
      break;
    }
    const uint8_t *m = (const uint8_t *)items[i].phys_addr;
    if (m[0] | m[1] | m[2] | m[3] | m[4] | m[5])
      snprintf(mac, sizeof mac, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    rows[i] = (MsIfRow){
        .name = ms_string_from_span(ms_span_of_text(items[i].name)),
        .address = ms_string_from_span(ms_span_of_text(addr)),
        .netmask = ms_string_from_span(ms_span_of_text(mask)),
        .family = ((const struct sockaddr *)&items[i].address)->sa_family == AF_INET6 ? 1 : 0,
        .mac = ms_string_from_span(ms_span_of_text(mac)),
        .internal = items[i].is_internal != 0,
        .scope_id = scopes[i],
    };
    built++;
  }
  *out = (MsBytes){0};
  if (ok) {
    for (size_t i = 1; i < n; i++) {
      size_t mv = ord[i], j = i;
      while (j > 0 && scopes[ord[j - 1]] > scopes[mv]) { ord[j] = ord[j - 1]; j--; }
      ord[j] = mv;
    }
    ms_list_reserve(out, sizeof(MsIfRow), n);
    for (size_t i = 0; i < n; i++) ms_list_push(out, sizeof rows[0], &rows[ord[i]]);
  } else {
    for (size_t i = 0; i < built; i++) {
      ms_string_release(&rows[i].name);
      ms_string_release(&rows[i].address);
      ms_string_release(&rows[i].netmask);
      ms_string_release(&rows[i].mac);
    }
  }
  ms_free(rows);
  ms_free(scopes);
  ms_free(ord);
  uv_free_interface_addresses(items, count);
  return ok ? MS_STATUS_OK : fail_msg(MS_STATUS_UNSUPPORTED, NULL, err);
}
