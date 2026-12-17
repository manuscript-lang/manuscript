/* runtime/std/os.c: the small POSIX and libc queries of the standard library (wall clock, identity, groups, environment
 * text, symlink targets, whole-file reads, float parsing). The standard library calls these `ms_os_*` natives and never
 * a libc function. Results land in the caller's final `Bytes`/`List` with no staging copy. */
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
#include "base/string.h"
#include "runtime/std/fail.h"
#include "runtime/sys/process.h"

/* setgroups takes an int count on macOS and a size_t elsewhere. */
#ifdef __APPLE__
typedef int GroupCount;
#else
typedef size_t GroupCount;
#endif

enum { ENV_START = 256, READ_CHUNK = 65536 };

void ms_os_wall_clock(int64_t *sec, int64_t *nsec) {
  uv_timespec64_t ts = {0, 0};
  (void)uv_clock_gettime(UV_CLOCK_REALTIME, &ts);
  *sec = ts.tv_sec;
  *nsec = ts.tv_nsec;
}

/* The value of environment variable `name` as raw bytes; a missing variable is a failure. */
uint8_t ms_os_env_bytes(const MsString *name, MsBytes *out, MsErr *err) {
  MsStackCStr key;
  const char *key_c = ms_stack_cstr_init(&key, ms_string_span(name));
  char stack_buf[ENV_START];
  size_t size = sizeof stack_buf;
  char *buffer = stack_buf;
  int rc = uv_os_getenv(key_c, buffer, &size);
  if (rc == UV_ENOBUFS) {
    buffer = ms_alloc(size);
    rc = uv_os_getenv(key_c, buffer, &size);
  }
  ms_stack_cstr_free(&key);
  if (rc == 0) *out = ms_bytes_from_span(ms_span_of((const uint8_t *)buffer, size));
  if (buffer != stack_buf) ms_free(buffer);
  return ms_std_uv(rc, "getenv", ms_string_span(name), err);
}

/* The target of the symlink at `path`, as raw bytes. */
uint8_t ms_os_readlink(const MsString *path, MsBytes *out, MsErr *err) {
  MsStackCStr text;
  uv_fs_t req;
  const int rc = uv_fs_readlink(NULL, &req, ms_stack_cstr_init(&text, ms_string_span(path)), NULL);
  ms_stack_cstr_free(&text);
  if (rc == 0) {
    const char *target = (const char *)req.ptr;
    *out = ms_bytes_from_span(ms_span_of((const uint8_t *)target, strlen(target)));
  }
  uv_fs_req_cleanup(&req);
  return ms_std_uv(rc, "readlink", ms_string_span(path), err);
}

/* The whole file at `path`, read straight into the result's own buffer. */
uint8_t ms_os_read_file(const MsString *path, MsBytes *out, MsErr *err) {
  MsStackCStr text;
  uv_fs_t req;
  const int fd = uv_fs_open(NULL, &req, ms_stack_cstr_init(&text, ms_string_span(path)), UV_FS_O_RDONLY, 0, NULL);
  ms_stack_cstr_free(&text);
  uv_fs_req_cleanup(&req);
  if (fd < 0) return ms_std_uv(fd, "open", ms_string_span(path), err);
  MsBytes bytes = {0};
  size_t chunk = READ_CHUNK;
  if (uv_fs_fstat(NULL, &req, fd, NULL) == 0 && (req.statbuf.st_mode & 0170000u) == 0100000u &&
      req.statbuf.st_size > 0 && req.statbuf.st_size <= (uint64_t)(16u * 1024u * 1024u)) {
    chunk = (size_t)req.statbuf.st_size + 1;
    ms_list_reserve(&bytes, 1, chunk);
  }
  uv_fs_req_cleanup(&req);
  int rc = 0;
  for (;;) {
    ms_list_reserve(&bytes, 1, chunk);
    uv_buf_t buf = uv_buf_init((char *)bytes.ptr + bytes.len, (unsigned)chunk);
    const int n = uv_fs_read(NULL, &req, fd, &buf, 1, -1, NULL);
    uv_fs_req_cleanup(&req);
    if (n < 0) rc = n;
    if (n <= 0) break;
    bytes.len += (size_t)n;
    chunk = READ_CHUNK;
  }
  uv_fs_close(NULL, &req, fd, NULL);
  uv_fs_req_cleanup(&req);
  if (rc == 0)
    *out = bytes;
  else
    ms_bytes_free(&bytes);
  return ms_std_uv(rc, "read", ms_string_span(path), err);
}

/* `text` (already checked to be a JSON number) as a double or float. */
double ms_os_parse_f64(const MsString *text) {
  MsStackCStr copy;
  const double v = strtod(ms_stack_cstr_init(&copy, ms_string_span(text)), NULL);
  ms_stack_cstr_free(&copy);
  return v;
}
float ms_os_parse_f32(const MsString *text) {
  MsStackCStr copy;
  const float v = strtof(ms_stack_cstr_init(&copy, ms_string_span(text)), NULL);
  ms_stack_cstr_free(&copy);
  return v;
}

/* ---- identity and groups (POSIX; Windows has none) ---- */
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
  return ms_std_uv(UV_ENOTSUP, "set identity", ms_span_of(NULL, 0), err);
#else
  int rc = 0;
  if (which == 0)
    rc = setuid(id);
  else if (which == 1)
    rc = setgid(id);
  else if (which == 2)
    rc = seteuid(id);
  else
    rc = setegid(id);
  return ms_std_uv(rc == 0 ? 0 : -errno, "set identity", ms_span_of(NULL, 0), err);
#endif
}

uint8_t ms_os_groups(MsList *out, MsErr *err) {
#ifdef _WIN32
  (void)out;
  return ms_std_uv(UV_ENOTSUP, "getgroups", ms_span_of(NULL, 0), err);
#else
  const int total = getgroups(0, NULL);
  if (total < 0) return ms_std_uv(-errno, "getgroups", ms_span_of(NULL, 0), err);
  if (total == 0) return ms_std_uv(0, "getgroups", ms_span_of(NULL, 0), err);
  gid_t *ids = ms_alloc((size_t)total * sizeof *ids);
  const int got = getgroups(total, ids);
  if (got < 0) {
    ms_free(ids);
    return ms_std_uv(-errno, "getgroups", ms_span_of(NULL, 0), err);
  }
  uint64_t *dst = ms_list_extend(out, sizeof(uint64_t), (size_t)got);
  for (int i = 0; i < got; i++) dst[i] = ids[i];
  ms_free(ids);
  return ms_std_uv(0, "getgroups", ms_span_of(NULL, 0), err);
#endif
}

uint8_t ms_os_set_groups(const MsList *ids, MsErr *err) {
#ifdef _WIN32
  (void)ids;
  return ms_std_uv(UV_ENOTSUP, "setgroups", ms_span_of(NULL, 0), err);
#else
  const uint64_t *src = (const uint64_t *)(const void *)ids->ptr;
  gid_t *list = ms_alloc(ids->len * sizeof *list + 1);
  for (size_t i = 0; i < ids->len; i++) list[i] = (gid_t)src[i];
  const int rc = setgroups((GroupCount)ids->len, list);
  ms_free(list);
  return ms_std_uv(rc == 0 ? 0 : -errno, "setgroups", ms_span_of(NULL, 0), err);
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
    return ms_std_uv(rc, "getgrouplist", ms_span_of(NULL, 0), err);
  }
  if (raw != NULL && count > 0) {
    uint64_t *dst = ms_list_extend(out, sizeof(uint64_t), count);
    for (size_t i = 0; i < count; i++) dst[i] = (uint64_t)raw[i];
  }
  ms_free(raw);
  return MS_STATUS_OK;
}
