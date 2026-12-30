/* runtime/std/host.c: the host, OS, clock, identity, group, environment, and float-parse queries of @std/os. */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#endif
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>
#ifndef _WIN32
#include <grp.h>
#include <unistd.h>
#endif
#include "abi/abi.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/cstr.h"
#include "base/list.h"
#include "base/path.h"
#include "base/string.h"
#include "base/utf8.h"
#include "runtime/std/fail.h"
#include "runtime/sys/process.h"

/* setgroups takes an int count on macOS and a size_t elsewhere. */
#ifdef __APPLE__
typedef int GroupCount;
#else
typedef size_t GroupCount;
#endif

enum { TEXT_START = 1024, TITLE_MAX = 4096 };

static MsSpan no_name(void) { return ms_span_of(NULL, 0); }

/* Hands `size` bytes of mutable host text over as a String; false when it is not UTF-8. */
static bool take_text(char *text, size_t size, bool path, MsString *out) {
  if (path) ms_path_from_os(text, size);
  const bool valid = ms_utf8_is_valid((const uint8_t *)text, size);
  if (valid) *out = ms_string_from_span(ms_span_of((const uint8_t *)text, size));
  return valid;
}

typedef int (*FillText)(char *buffer, size_t *size);

/* Calls `fill(buf, &size)` (or `uv_os_getenv(env_key, buf, &size)` when `fill == NULL`), growing on UV_ENOBUFS.
 * Sets `*out_buf` to `stack_buf` or a heap buffer the caller frees when `*out_buf != stack_buf`. */
static int uv_grow_text(FillText fill, const char *env_key, char *stack_buf, size_t cap, char **out_buf,
                        size_t *out_size) {
  char *buf = stack_buf;
  size_t size = cap;
  int rc = fill != NULL ? fill(buf, &size) : uv_os_getenv(env_key, buf, &size);
  while (rc == UV_ENOBUFS && size > cap) {
    cap = size;
    if (buf != stack_buf) ms_free(buf);
    buf = ms_alloc(cap);
    rc = fill != NULL ? fill(buf, &size) : uv_os_getenv(env_key, buf, &size);
  }
  *out_buf = buf;
  *out_size = size;
  return rc;
}

static uint8_t text_out(FillText fill, const char *operation, bool path, MsString *out, MsErr *err) {
  char stack_buf[TEXT_START], *buffer = NULL;
  size_t size = 0;
  const int rc = uv_grow_text(fill, NULL, stack_buf, sizeof stack_buf, &buffer, &size);
  uint8_t status = ms_std_uv(rc, operation, no_name(), err);
  if (rc == 0 && !take_text(buffer, size, path, out)) status = ms_std_status(MS_STATUS_UNSUPPORTED, err);
  if (buffer != stack_buf) ms_free(buffer);
  return status;
}

/* ---- process ---- */

uint8_t ms_host_priority(int64_t pid, int64_t *out, MsErr *err) {
  int priority = 0;
  const int rc = uv_os_getpriority((uv_pid_t)pid, &priority);
  *out = priority;
  return ms_std_uv(rc, "getpriority", no_name(), err);
}

uint8_t ms_host_set_priority(int64_t pid, int64_t priority, MsErr *err) {
  return ms_std_uv(uv_os_setpriority((uv_pid_t)pid, (int)priority), "setpriority", no_name(), err);
}

uint8_t ms_host_title(MsString *out, MsErr *err) {
  char title[TITLE_MAX];
  const int rc = uv_get_process_title(title, sizeof title);
  uint8_t status = ms_std_uv(rc, "title", no_name(), err);
  if (rc == 0 && !take_text(title, ms_span_of_text(title).len, false, out))
    status = ms_std_status(MS_STATUS_UNSUPPORTED, err);
  return status;
}

uint8_t ms_host_set_title(const MsString *title, MsErr *err) {
  MsStackCStr text;
  const int rc = uv_set_process_title(ms_stack_cstr_init(&text, ms_string_span(title)));
  ms_stack_cstr_free(&text);
  return ms_std_uv(rc, "set title", no_name(), err);
}

/* The executable path: uv_exepath truncates silently when the buffer is short, so a result that fills it is read again with
 * a larger one. */
uint8_t ms_host_executable_and_pids(int64_t *pid, int64_t *parent_pid, MsString *out, MsErr *err) {
  char stack_buf[TEXT_START];
  size_t capacity = sizeof stack_buf, size = 0;
  char *buffer = stack_buf;
  int rc;
  for (;;) {
    size = capacity;
    rc = uv_exepath(buffer, &size);
    if (rc != UV_ENOBUFS && !(rc == 0 && size >= capacity - 1)) break;
    capacity *= 2;
    if (buffer != stack_buf) ms_free(buffer);
    buffer = ms_alloc(capacity);
  }
  uint8_t status = ms_std_uv(rc, "executable", no_name(), err);
  if (rc == 0 && !take_text(buffer, size, false, out)) status = ms_std_status(MS_STATUS_UNSUPPORTED, err);
  if (buffer != stack_buf) ms_free(buffer);
  if (status == MS_STATUS_OK) {
    *pid = uv_os_getpid();
    *parent_pid = uv_os_getppid();
  }
  return status;
}

/* ---- environment and working directory ---- */

uint8_t ms_host_cwd(MsString *out, MsErr *err) { return text_out(uv_cwd, "getwd", true, out, err); }

uint8_t ms_host_chdir(const MsString *path, MsErr *err) {
  MsStackCStr text;
  const int rc = uv_chdir(ms_stack_cstr_init(&text, ms_string_span(path)));
  ms_stack_cstr_free(&text);
  return ms_std_uv(rc, "chdir", ms_string_span(path), err);
}

uint8_t ms_host_set_env(const MsString *name, const MsString *value, MsErr *err) {
  MsStackCStr key, text;
  const int rc =
      uv_os_setenv(ms_stack_cstr_init(&key, ms_string_span(name)), ms_stack_cstr_init(&text, ms_string_span(value)));
  ms_stack_cstr_free(&key);
  ms_stack_cstr_free(&text);
  return ms_std_uv(rc, "setenv", ms_string_span(name), err);
}

uint8_t ms_host_unset_env(const MsString *name, MsErr *err) {
  MsStackCStr key;
  const int rc = uv_os_unsetenv(ms_stack_cstr_init(&key, ms_string_span(name)));
  ms_stack_cstr_free(&key);
  return ms_std_uv(rc, "setenv", ms_string_span(name), err);
}

/* The value of environment variable `name` as raw bytes; a missing variable is a failure. */
uint8_t ms_os_env_bytes(const MsString *name, MsBytes *out, MsErr *err) {
  MsStackCStr key;
  char stack_buf[TEXT_START], *buffer = NULL;
  size_t size = 0;
  const int rc =
      uv_grow_text(NULL, ms_stack_cstr_init(&key, ms_string_span(name)), stack_buf, sizeof stack_buf, &buffer, &size);
  ms_stack_cstr_free(&key);
  if (rc == 0) *out = ms_bytes_from_span(ms_span_of((const uint8_t *)buffer, size));
  if (buffer != stack_buf) ms_free(buffer);
  return ms_std_uv(rc, "getenv", ms_string_span(name), err);
}

/* ---- system ---- */

uint8_t ms_host_hostname(MsString *out, MsErr *err) { return text_out(uv_os_gethostname, "sys", false, out, err); }
uint8_t ms_host_home_dir(MsString *out, MsErr *err) { return text_out(uv_os_homedir, "sys", false, out, err); }

/* The temporary directory in `/` form as bytes (the host may give any), or empty when it has none to give. */
void ms_host_tmp_dir(MsBytes *out) {
  char stack_buf[TEXT_START], *buffer = NULL;
  size_t size = 0;
  const int rc = uv_grow_text(uv_os_tmpdir, NULL, stack_buf, sizeof stack_buf, &buffer, &size);
  if (rc == 0) ms_path_from_os(buffer, size);
  *out = ms_bytes_from_span(rc == 0 ? ms_span_of((const uint8_t *)buffer, size) : no_name());
  if (buffer != stack_buf) ms_free(buffer);
}

/* One field of the host's uname: 2 release, 3 version, 4 machine; trailing blanks dropped. */
uint8_t ms_host_uname(int64_t kind, MsString *out, MsErr *err) {
  uv_utsname_t name;
  const int rc = uv_os_uname(&name);
  uint8_t status = ms_std_uv(rc, "uname", no_name(), err);
  if (rc != 0) return status;
  char *field = kind == 2 ? name.release : kind == 3 ? name.version : name.machine;
  size_t size = strnlen(field, sizeof name.release);
  while (size > 0 && (field[size - 1] == ' ' || (field[size - 1] >= '\t' && field[size - 1] <= '\r'))) size--;
  if (!take_text(field, size, false, out)) status = ms_std_status(MS_STATUS_UNSUPPORTED, err);
  return status;
}

uint8_t ms_host_metrics(MsHostMetrics *out, MsErr *err) {
  double uptime = 0, load[3] = {0, 0, 0};
  const int rc = uv_uptime(&uptime);
  if (rc < 0) return ms_std_uv(rc, "uptime", no_name(), err);
  uv_loadavg(load);
  const double nanos = uptime * 1e9;
  *out = (MsHostMetrics){.total_memory = uv_get_total_memory(),
                         .free_memory = uv_get_free_memory(),
                         .uptime_nanos = nanos >= 0 && nanos < 9.2e18 ? (int64_t)nanos : 0,
                         .load_1 = load[0],
                         .load_5 = load[1],
                         .load_15 = load[2],
                         .available_parallelism = uv_available_parallelism()};
  return MS_STATUS_OK;
}

uint64_t ms_host_available_memory(void) { return uv_get_available_memory(); }
uint64_t ms_host_constrained_memory(void) { return uv_get_constrained_memory(); }

uint8_t ms_host_resident_memory(uint64_t *out, MsErr *err) {
  size_t rss = 0;
  const int rc = uv_resident_set_memory(&rss);
  *out = rss;
  return ms_std_uv(rc, "resident memory", no_name(), err);
}

/* The number of logical processors available, or 1 when it cannot be determined. */
uint64_t ms_host_cpu_count(void) {
  const unsigned n = uv_available_parallelism();
  return n > 0 ? (uint64_t)n : 1;
}

/* ---- clock, float parse, identity, and groups ---- */

uint64_t ms_host_hrtime(void) { return uv_hrtime(); }

typedef struct {
  int64_t seconds, nanos;
} MsWallClock;
_Static_assert(sizeof(MsWallClock) == 16, "Timestamp layout");

void msstd_os_wall_clock(MsWallClock *out) {
  uv_timespec64_t ts = {0, 0};
  (void)uv_clock_gettime(UV_CLOCK_REALTIME, &ts);
  *out = (MsWallClock){.seconds = ts.tv_sec, .nanos = ts.tv_nsec};
}

/* `text` (already checked to be a JSON number) as a 32-bit float. */
float ms_os_parse_f32(const MsString *text) {
  MsStackCStr copy;
  const float v = strtof(ms_stack_cstr_init(&copy, ms_string_span(text)), NULL);
  ms_stack_cstr_free(&copy);
  return v;
}

/* Read the real and effective ids in ProcessInfo order. Windows has no numeric ids. */
void ms_os_credentials(int64_t *uid, int64_t *gid, int64_t *effective_uid, int64_t *effective_gid) {
#ifdef _WIN32
  *uid = *gid = *effective_uid = *effective_gid = -1;
#else
  *uid = (int64_t)getuid();
  *gid = (int64_t)getgid();
  *effective_uid = (int64_t)geteuid();
  *effective_gid = (int64_t)getegid();
#endif
}

uint8_t ms_os_set_identity(int64_t which, uint32_t id, MsErr *err) {
#ifdef _WIN32
  (void)which;
  (void)id;
  return ms_std_uv(UV_ENOTSUP, "set identity", no_name(), err);
#else
  const int rc = which == 0 ? setuid(id) : which == 1 ? setgid(id) : which == 2 ? seteuid(id) : setegid(id);
  return ms_std_uv(rc == 0 ? 0 : -errno, "set identity", no_name(), err);
#endif
}

uint8_t ms_os_groups(MsList *out, MsErr *err) {
#ifdef _WIN32
  (void)out;
  return ms_std_uv(UV_ENOTSUP, "getgroups", no_name(), err);
#else
  const int total = getgroups(0, NULL);
  if (total < 0) return ms_std_uv(-errno, "getgroups", no_name(), err);
  if (total == 0) return ms_std_uv(0, "getgroups", no_name(), err);
  gid_t *ids = ms_alloc((size_t)total * sizeof *ids);
  const int got = getgroups(total, ids);
  if (got < 0) {
    ms_free(ids);
    return ms_std_uv(-errno, "getgroups", no_name(), err);
  }
  uint64_t *dst = ms_list_extend(out, sizeof(uint64_t), (size_t)got);
  for (int i = 0; i < got; i++) dst[i] = ids[i];
  ms_free(ids);
  return ms_std_uv(0, "getgroups", no_name(), err);
#endif
}

uint8_t ms_os_set_groups(const MsList *ids, MsErr *err) {
#ifdef _WIN32
  (void)ids;
  return ms_std_uv(UV_ENOTSUP, "setgroups", no_name(), err);
#else
  const uint64_t *src = (const uint64_t *)(const void *)ids->ptr;
  gid_t *list = ms_alloc(ids->len * sizeof *list + 1);
  for (size_t i = 0; i < ids->len; i++) list[i] = (gid_t)src[i];
  const int rc = setgroups((GroupCount)ids->len, list);
  ms_free(list);
  return ms_std_uv(rc == 0 ? 0 : -errno, "setgroups", no_name(), err);
#endif
}

uint8_t ms_os_user_groups(const MsString *username, MsList *out, MsErr *err) {
  *out = (MsList){0};
  MsStackCStr name;
  const char *name_c = ms_stack_cstr_init(&name, ms_string_span(username));
  int64_t *raw = NULL;
  size_t count = 0;
  const int rc = ms_sys_process_user_groups(name_c, &raw, &count);
  ms_stack_cstr_free(&name);
  if (rc != 0) {
    ms_free(raw);
    return ms_std_uv(rc, "getgrouplist", no_name(), err);
  }
  if (raw != NULL && count > 0) {
    uint64_t *dst = ms_list_extend(out, sizeof(uint64_t), count);
    for (size_t i = 0; i < count; i++) dst[i] = (uint64_t)raw[i];
  }
  ms_free(raw);
  return MS_STATUS_OK;
}
