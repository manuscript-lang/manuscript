/* runtime/std/fs_shared.h: the types, constants and helpers shared by fs.c (paths and whole files), fs_stream.c
 * (file handles and descriptor streams) and fs_watch.c (file watching). */
#ifndef MS_RUNTIME_STD_FS_SHARED_H
#define MS_RUNTIME_STD_FS_SHARED_H

#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/file.h"
#include "base/list.h"
#include "base/ostext.h"
#include "base/path.h"
#include "base/strbuild.h"
#include "abi/abi.h"
#include "base/string.h"
#include "base/utf8.h"
#include "runtime/core/isolate.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/io/io.h"
#include "runtime/std/fail.h"
#include "runtime/sys/fs.h"

#define MS_FS_UNLIMITED INT64_MAX
typedef struct MsFsTimestamp {
  int64_t seconds, nanos;
} MsFsTimestamp;
typedef struct MsFsFilesystem {
  int64_t kind, block_size, blocks, blocks_free, blocks_available, files, files_free;
} MsFsFilesystem;
enum {
  READ_CHUNK = 32 * 1024,
  READ_LARGEST = 1 << 20,
  READ_KNOWN_LIMIT = 1 << 28,
  WRITE_STEP = 65536,
  WRITE_JOB_STEP = 1 << 20,
  STREAM_CHUNK = 64 * 1024,
  READY_POLL_NS = 2 * 1000 * 1000,
  MAX_PERM = 07777,
  MAX_OWNER = 2147483647
};
static inline int uv_done(uv_fs_t *req, int code) {
  uv_fs_req_cleanup(req);
  return code;
}
static inline int uv_open_fd(const char *path, int flags, int mode) {
  uv_fs_t r;
  return uv_done(&r, uv_fs_open(NULL, &r, path, flags, mode, NULL));
}
static inline bool ms_fs_is_directory(const uv_stat_t *st) { return (st->st_mode & 0170000u) == 0040000u; }
static inline bool is_regular(const uv_stat_t *st) { return (st->st_mode & 0170000u) == 0100000u; }
static inline bool ms_fs_text_ok(MsSpan bytes) { return ms_utf8_is_valid(bytes.ptr, bytes.len); }
static inline int ms_fs_stat_path(const char *path, bool follow, uv_stat_t *out) {
  uv_fs_t r;
  const int code = follow ? uv_fs_stat(NULL, &r, path, NULL) : uv_fs_lstat(NULL, &r, path, NULL);
  if (code == 0) *out = r.statbuf;
  uv_fs_req_cleanup(&r);
  const size_t len = ms_span_of_text(path).len;
  if (code == 0 && len > 0 && ms_path_is_separator((uint8_t)path[len - 1]) && !ms_fs_is_directory(out) &&
      (out->st_mode & 0170000u) != 0120000u)
    return UV_ENOTDIR;
  return code;
}
static inline int ms_fs_fstat(uv_file fd, uv_stat_t *out) {
  uv_fs_t r;
  const int code = uv_fs_fstat(NULL, &r, fd, NULL);
  if (code == 0) *out = r.statbuf;
  return uv_done(&r, code);
}
static inline void ms_fs_append_lossy(MsStrBuild *out, MsSpan bytes) {
  if (ms_utf8_is_valid(bytes.ptr, bytes.len)) {
    ms_strbuild_append(out, bytes);
    return;
  }
  for (size_t at = 0; at < bytes.len;) {
    const MsRune r = ms_utf8_decode(bytes.ptr + at, bytes.len - at);
    if (r.rune == MS_RUNE_ERROR && !(r.width == 3 && bytes.ptr[at] == 0xEF))
      ms_strbuild_append_utf8(out, MS_RUNE_ERROR);
    else
      ms_strbuild_append(out, ms_span_of(bytes.ptr + at, r.width));
    at += r.width;
  }
}
static inline MsSpan ms_fs_safe_span(MsSpan bytes, MsStrBuild *buf) {
  if (bytes.len == 0 || ms_fs_text_ok(bytes)) return bytes;
  ms_fs_append_lossy(buf, bytes);
  return ms_strbuild_span(buf);
}
static inline uint8_t ms_fs_wait_fd(int fd, bool wr, bool check_limit, MsErr *err) {
  const uint32_t r = ms_task_wait_fd(fd, wr ? MS_WAIT_WRITE : MS_WAIT_READ, -1);
  if ((r & MS_WAIT_CANCELLED) != 0) return ms_std_text("cancelled", err);
  if ((r & MS_WAIT_TIMEOUT) != 0 || (check_limit && ms_task_read_limit_passed()))
    return ms_std_status(MS_STATUS_TIMED_OUT, err);
  return MS_STATUS_OK;
}
static inline int64_t ms_fs_limit(uint8_t present, uint64_t value) {
  return present == 0 ? MS_FS_UNLIMITED : (value > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)value);
}
/* One blocking read or write of up to `size` bytes at `at` (-1: the current offset), retried when a signal cuts
 * it short: the byte count, or a libuv error. */
static inline int64_t xfer_sync(uv_file fd, uint8_t *bytes, size_t size, bool wr, int64_t at) {
  const uv_buf_t buf = uv_buf_init((char *)bytes, (unsigned)(size > (size_t)INT_MAX ? (size_t)INT_MAX : size));
  int64_t n = 0;
  do {
    uv_fs_t r;
    n = uv_done(&r,
                (int)(wr ? uv_fs_write(NULL, &r, fd, &buf, 1, at, NULL) : uv_fs_read(NULL, &r, fd, &buf, 1, at, NULL)));
  } while (n == UV_EINTR);
  return n;
}
static inline void fill_stat_raw(MsFsStatRaw *out, const uv_stat_t *st) {
  *out = (MsFsStatRaw){(int64_t)st->st_size,
                       (int64_t)(st->st_mode & 0177777u),
                       (int64_t)st->st_blksize,
                       (int64_t)st->st_blocks,
                       (int64_t)st->st_rdev,
                       (int64_t)st->st_dev,
                       (int64_t)st->st_ino,
                       (int64_t)st->st_nlink,
                       (int64_t)st->st_uid,
                       (int64_t)st->st_gid,
                       (int64_t)st->st_mtim.tv_sec,
                       (int64_t)st->st_mtim.tv_nsec,
                       (int64_t)st->st_atim.tv_sec,
                       (int64_t)st->st_atim.tv_nsec,
                       (int64_t)st->st_ctim.tv_sec,
                       (int64_t)st->st_ctim.tv_nsec,
                       (int64_t)st->st_birthtim.tv_sec,
                       (int64_t)st->st_birthtim.tv_nsec,
                       (st->st_birthtim.tv_sec != 0 || st->st_birthtim.tv_nsec != 0) ? 1 : 0};
}

typedef struct FsJob {
  MsSpan path, other;
  uint8_t status;
  MsErr err;
  MsStrBuild text;
  MsBytes data;
  MsList list;
  uv_stat_t stat;
  uv_statfs_t fs_stat;
  MsFsTimestamp times[2];
  int64_t a, b, op;
  uint8_t flag;
  bool found, not_regular;
  uv_file fd;
} FsJob;
/* The `op` of msstd_fs_file_op; keep in step with FILE_OP_* in stdlib/internal/abi/fs.ms. */
enum {
  FILE_OP_TRUNCATE = 0,
  FILE_OP_SYNC,
  FILE_OP_DATA_SYNC,
  FILE_OP_TRY_LOCK,
  FILE_OP_UNLOCK,
  FILE_OP_CHMOD,
  FILE_OP_CHOWN,
  FILE_OP_SEEK
};
/* The `op` of msstd_fs_path_op; keep in step with PATH_OP_* in stdlib/internal/abi/fs.ms. */
enum {
  J_MKDIR = 0,
  J_RM = 1,
  J_RENAME = 2,
  J_LINK = 3,
  J_SYMLINK = 4,
  J_CHMOD = 5,
  J_ACCESS = 6,
  J_CHOWN = 7,
  J_TRUNC = 8,
  J_STAT = 9,
  J_EXISTS = 10,
  J_STATFS = 11,
  J_SCANDIR = 12,
  J_READLINK = 13,
  J_REALPATH = 14,
  J_TIMES = 15,
  J_OPEN = 16
};
static inline FsJob fs_job(MsSpan path) { return (FsJob){.path = path, .text = ms_strbuild_new(), .fd = -1}; }

/* Defined in fs.c. */
void ms_fs_run(FsJob *j, void (*fn)(void *));
uint8_t ms_fs_finish(FsJob *j, MsSpan detail, MsErr *err);
void ms_fs_job_free(FsJob *j);
void ms_fs_path_job(void *data);
uint8_t ms_fs_read_limited(uv_file fd, int64_t max, bool cancel, const uv_stat_t *st, int64_t *at, MsBytes *out,
                           MsErr *err);

#endif
