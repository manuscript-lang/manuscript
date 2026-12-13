/* runtime/std/host.c: the host queries of @std/os (process, system, environment, clock), the only code that calls libuv for
 * them. Each native takes and returns standard-library values (`String`, `Int`, the `MsHostMetrics` row of abi/abi.h), so
 * the standard library never names a libuv function or type. Text a native returns is built here, once, in its final
 * `MsString`; a failure goes through ms_fail_uv_finish like every other host call. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <string.h>
#include <uv.h>
#include "abi/abi.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/cstr.h"
#include "base/path.h"
#include "base/string.h"
#include "base/utf8.h"
#include "runtime/std/fail.h"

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

/* Calls `fill` with a buffer that grows to the size libuv asks for, then writes the text it produced. */
static uint8_t text_out(FillText fill, const char *operation, bool path, MsString *out, MsErr *err) {
  char stack_buf[TEXT_START];
  size_t capacity = sizeof stack_buf, size = sizeof stack_buf;
  char *buffer = stack_buf;
  int rc = fill(buffer, &size);
  while (rc == UV_ENOBUFS && size > capacity) {
    capacity = size;
    if (buffer != stack_buf) ms_free(buffer);
    buffer = ms_alloc(capacity);
    rc = fill(buffer, &size);
  }
  uint8_t status = ms_fail_uv_finish(rc, operation, no_name(), err);
  if (rc == 0 && !take_text(buffer, size, path, out)) status = ms_fail_status_finish(MS_STATUS_UNSUPPORTED, err);
  if (buffer != stack_buf) ms_free(buffer);
  return status;
}

/* ---- process ---- */

int64_t ms_host_pid(void) { return uv_os_getpid(); }
int64_t ms_host_ppid(void) { return uv_os_getppid(); }

uint8_t ms_host_priority(int64_t pid, int64_t *out, MsErr *err) {
  int priority = 0;
  const int rc = uv_os_getpriority((uv_pid_t)pid, &priority);
  *out = priority;
  return ms_fail_uv_finish(rc, "getpriority", no_name(), err);
}

uint8_t ms_host_set_priority(int64_t pid, int64_t priority, MsErr *err) {
  return ms_fail_uv_finish(uv_os_setpriority((uv_pid_t)pid, (int)priority), "setpriority", no_name(), err);
}

uint8_t ms_host_title(MsString *out, MsErr *err) {
  char title[TITLE_MAX];
  const int rc = uv_get_process_title(title, sizeof title);
  uint8_t status = ms_fail_uv_finish(rc, "title", no_name(), err);
  if (rc == 0 && !take_text(title, ms_span_of_text(title).len, false, out))
    status = ms_fail_status_finish(MS_STATUS_UNSUPPORTED, err);
  return status;
}

uint8_t ms_host_set_title(const MsString *title, MsErr *err) {
  MsStackCStr text;
  const int rc = uv_set_process_title(ms_stack_cstr_init(&text, ms_string_span(title)));
  ms_stack_cstr_free(&text);
  return ms_fail_uv_finish(rc, "set title", no_name(), err);
}

/* The executable path: uv_exepath truncates silently when the buffer is short, so a result that fills it is read again with
 * a larger one. */
uint8_t ms_host_executable(MsString *out, MsErr *err) {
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
  uint8_t status = ms_fail_uv_finish(rc, "executable", no_name(), err);
  if (rc == 0 && !take_text(buffer, size, false, out)) status = ms_fail_status_finish(MS_STATUS_UNSUPPORTED, err);
  if (buffer != stack_buf) ms_free(buffer);
  return status;
}

/* ---- environment and working directory ---- */

uint8_t ms_host_cwd(MsString *out, MsErr *err) { return text_out(uv_cwd, "getwd", true, out, err); }

uint8_t ms_host_chdir(const MsString *path, MsErr *err) {
  MsStackCStr text;
  const int rc = uv_chdir(ms_stack_cstr_init(&text, ms_string_span(path)));
  ms_stack_cstr_free(&text);
  return ms_fail_uv_finish(rc, "chdir", ms_string_span(path), err);
}

uint8_t ms_host_env_is_set(const MsString *name) {
  MsStackCStr key;
  char probe[TEXT_START];
  size_t size = sizeof probe;
  const int rc = uv_os_getenv(ms_stack_cstr_init(&key, ms_string_span(name)), probe, &size);
  ms_stack_cstr_free(&key);
  return rc == 0 || rc == UV_ENOBUFS;
}

/* Copies variable `name` into `dst` and returns its length plus one (more than `cap` + 1 when it did not fit), or 0 when
 * it is unset. Manuscript builds the `String`, so a value that is not UTF-8 is its to reject. */
uint64_t ms_host_env_text(const MsString *name, uint8_t *dst, uint64_t cap) {
  MsStackCStr key;
  const char *key_c = ms_stack_cstr_init(&key, ms_string_span(name));
  char stack_buf[TEXT_START];
  size_t capacity = sizeof stack_buf, size = sizeof stack_buf;
  char *buffer = stack_buf;
  int rc = uv_os_getenv(key_c, buffer, &size);
  while (rc == UV_ENOBUFS && size > capacity) {
    capacity = size;
    if (buffer != stack_buf) ms_free(buffer);
    buffer = ms_alloc(capacity);
    rc = uv_os_getenv(key_c, buffer, &size);
  }
  ms_stack_cstr_free(&key);
  uint64_t result = 0;
  if (rc == 0) {
    result = (uint64_t)size + 1;
    if (size <= cap && size > 0) memcpy(dst, buffer, size);
  }
  if (buffer != stack_buf) ms_free(buffer);
  return result;
}

uint8_t ms_host_set_env(const MsString *name, const MsString *value, MsErr *err) {
  MsStackCStr key, text;
  const int rc =
      uv_os_setenv(ms_stack_cstr_init(&key, ms_string_span(name)), ms_stack_cstr_init(&text, ms_string_span(value)));
  ms_stack_cstr_free(&key);
  ms_stack_cstr_free(&text);
  return ms_fail_uv_finish(rc, "setenv", ms_string_span(name), err);
}

uint8_t ms_host_unset_env(const MsString *name, MsErr *err) {
  MsStackCStr key;
  const int rc = uv_os_unsetenv(ms_stack_cstr_init(&key, ms_string_span(name)));
  ms_stack_cstr_free(&key);
  return ms_fail_uv_finish(rc, "setenv", ms_string_span(name), err);
}

/* ---- system ---- */

uint8_t ms_host_hostname(MsString *out, MsErr *err) { return text_out(uv_os_gethostname, "sys", false, out, err); }
uint8_t ms_host_home_dir(MsString *out, MsErr *err) { return text_out(uv_os_homedir, "sys", false, out, err); }

/* The temporary directory in `/` form as bytes (the host may give any), or empty when it has none to give. */
void ms_host_tmp_dir(MsBytes *out) {
  char buffer[TEXT_START];
  size_t size = sizeof buffer;
  *out = ms_bytes_from_span(no_name());
  int rc = uv_os_tmpdir(buffer, &size);
  if (rc == UV_ENOBUFS) {
    char *grown = ms_alloc(size);
    size_t grown_size = size;
    rc = uv_os_tmpdir(grown, &grown_size);
    if (rc == 0) {
      ms_path_from_os(grown, grown_size);
      *out = ms_bytes_from_span(ms_span_of((const uint8_t *)grown, grown_size));
    }
    ms_free(grown);
    return;
  }
  if (rc != 0) return;
  ms_path_from_os(buffer, size);
  *out = ms_bytes_from_span(ms_span_of((const uint8_t *)buffer, size));
}

/* One field of the host's uname: 1 system name, 2 release, 3 version, 4 machine; trailing blanks dropped. */
uint8_t ms_host_uname(int64_t kind, MsString *out, MsErr *err) {
  uv_utsname_t name;
  const int rc = uv_os_uname(&name);
  uint8_t status = ms_fail_uv_finish(rc, "uname", no_name(), err);
  if (rc != 0) return status;
  char *field = kind == 1 ? name.sysname : kind == 2 ? name.release : kind == 3 ? name.version : name.machine;
  size_t size = strnlen(field, sizeof name.sysname);
  while (size > 0 && (field[size - 1] == ' ' || (field[size - 1] >= '\t' && field[size - 1] <= '\r'))) size--;
  if (!take_text(field, size, false, out)) status = ms_fail_status_finish(MS_STATUS_UNSUPPORTED, err);
  return status;
}

uint8_t ms_host_metrics(MsHostMetrics *out, MsErr *err) {
  double uptime = 0, load[3] = {0, 0, 0};
  const int rc = uv_uptime(&uptime);
  if (rc < 0) return ms_fail_uv_finish(rc, "uptime", no_name(), err);
  uv_loadavg(load);
  const uint64_t free_memory = uv_get_free_memory();
  const double nanos = uptime * 1e9;
  *out = (MsHostMetrics){.total_memory = uv_get_total_memory(),
                         .free_memory = free_memory,
                         .available_memory = free_memory,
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
  return ms_fail_uv_finish(rc, "resident memory", no_name(), err);
}

/* The number of logical processors libuv lists, or 1 when it cannot list them. */
uint64_t ms_host_cpu_count(void) {
  uv_cpu_info_t *infos = NULL;
  int count = 0;
  if (uv_cpu_info(&infos, &count) < 0) return 1;
  uv_free_cpu_info(infos, count);
  return count > 0 ? (uint64_t)count : 1;
}

/* ---- clock and streams ---- */

uint64_t ms_host_hrtime(void) { return uv_hrtime(); }

/* Which of standard input, output and error are terminals: bit 0, 1 and 2. */
int64_t ms_host_tty_bits(void) {
  int64_t bits = 0;
  for (int fd = 0; fd < 3; fd++)
    if (uv_guess_handle(fd) == UV_TTY) bits |= (int64_t)1 << fd;
  return bits;
}

/* Whether the host error `rc` carries the name `name` (`ENOENT`). */
uint8_t ms_host_error_is(int64_t rc, const MsString *name) {
  const MsSpan wanted = ms_string_span(name);
  return ms_span_equal(ms_span_of_text(uv_err_name((int)rc)), wanted);
}
