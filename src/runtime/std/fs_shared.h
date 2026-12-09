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
#include "base/string.h"
#include "base/utf8.h"
#include "runtime/core/isolate.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/io/io.h"
#include "runtime/std/fail.h"
#include "runtime/sys/fs.h"

#define MS_FS_UNLIMITED INT64_MAX
typedef struct MsFsStatRaw {
  int64_t size, mode, block_size, blocks, rdev, device, inode, links, uid, gid, m_sec, m_ns, a_sec, a_ns, c_sec, c_ns,
      b_sec, b_ns, created_present;
} MsFsStatRaw;
_Static_assert(sizeof(MsFsStatRaw) == 152, "NativeStat layout");
typedef struct MsFsDirEntry {
  MsBytes name;
  int64_t kind;
} MsFsDirEntry;
_Static_assert(sizeof(MsFsDirEntry) == 32, "NativeDirEntry layout");
typedef struct MsFsTimestamp {
  int64_t seconds, nanos;
} MsFsTimestamp;
typedef struct MsFsFilesystem {
  int64_t kind, block_size, blocks, blocks_free, blocks_available, files, files_free;
} MsFsFilesystem;
typedef struct MsFsEvent {
  MsString path, kind;
} MsFsEvent;

uint8_t msstd_fs_admit(int64_t bytes);
void msstd_fs_release(void);
uint8_t msstd_fs_stat_raw(const MsBytes *path, uint8_t follow, MsFsStatRaw *out, MsString *err);
uint8_t msstd_fs_exists(const MsString *path, uint8_t follow, int64_t *out, MsString *err);
uint8_t msstd_fs_stat_filesystem(const MsString *path, MsFsFilesystem *out, MsString *err);
uint8_t msstd_fs_scandir_typed(const MsBytes *path, MsList *out, MsString *err);
uint8_t msstd_fs_path_op(int64_t op, const MsBytes *path, const MsBytes *other, int64_t a, int64_t b, uint8_t follow,
                         MsString *err);
uint8_t msstd_fs_read_link(const MsBytes *path, MsBytes *out, MsString *err);
uint8_t msstd_fs_canonicalize(const MsBytes *path, MsBytes *out, MsString *err);
uint8_t msstd_fs_set_times(const MsBytes *path, const MsFsTimestamp *acc, const MsFsTimestamp *mod, uint8_t follow,
                           MsString *err);
uint8_t msstd_fs_wait_tick(int64_t interval_ns, MsString *err);
uint8_t msstd_fs_read_file(const MsString *path, uint8_t has_max, int64_t max, MsBytes *out, MsString *err);
uint8_t msstd_fs_write_file(const MsString *path, const MsBytes *data, uint8_t replace, MsString *err);
uint8_t msstd_fs_append_file(const MsString *path, const MsBytes *data, MsString *err);
uint8_t msstd_fs_open(const MsBytes *path, int64_t mode_code, int64_t mode, MsObj **out, MsString *err);
uint8_t msstd_fs_file_clone(const MsObj *handle, MsObj **out, MsString *err);
uint8_t msstd_fs_file_clone_into(MsObj *output, MsObj *input, MsString *err);
uint8_t msstd_io_read(MsObj *handle, uint8_t has_max, int64_t max, MsBytes *out, MsString *err);
uint8_t msstd_io_write_bytes(MsObj *handle, const MsBytes *data, MsString *err);
uint8_t msstd_io_close(MsObj *handle, MsString *err);
uint8_t msstd_fs_file_pread(MsObj *handle, int64_t offset, int64_t max_bytes, uint8_t positioned, MsBytes *out,
                            MsString *err);
uint8_t msstd_fs_file_pwrite(MsObj *handle, int64_t offset, const MsBytes *data, uint8_t positioned, MsString *err);
uint8_t msstd_fs_file_read_file(MsObj *handle, uint8_t has_max, int64_t max, MsBytes *out, MsString *err);
uint8_t msstd_fs_file_seek(MsObj *handle, int64_t offset, int64_t origin, int64_t *out, MsString *err);
uint8_t msstd_fs_file_stat_raw(MsObj *handle, MsFsStatRaw *out, MsString *err);
void msstd_fs_file_name(const MsObj *handle, MsString *out);
uint8_t msstd_fs_file_op(MsObj *handle, int64_t op, int64_t a, int64_t b, int64_t *out, MsString *err);
uint8_t msstd_fs_file_set_times(MsObj *handle, const MsFsTimestamp *acc, const MsFsTimestamp *mod, MsString *err);
uint8_t msstd_io_stdout_status(uint8_t flush, MsString *err);
uint8_t msstd_fs_watch_native(const MsString *path, uint8_t recursive, uint8_t has_events, int64_t events,
                              const MsString *overflow, MsObj **out, MsString *err);
uint8_t msstd_fs_watch_next(MsObj *handle, MsList *out, MsString *err);
void msstd_fs_watch_close(MsObj *handle);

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
static inline bool ms_fs_limit(uint8_t present, int64_t value, int64_t *out) {
  *out = present == 0 ? MS_FS_UNLIMITED : value;
  return present == 0 || value >= 0;
}
static inline int64_t xfer_sync(uv_file fd, uint8_t *bytes, size_t size, bool wr, int64_t at) {
  const uv_buf_t buf = uv_buf_init((char *)bytes, (unsigned)(size > (size_t)INT_MAX ? (size_t)INT_MAX : size));
  uv_fs_t r;
  return (int64_t)uv_done(
      &r, (int)(wr ? uv_fs_write(NULL, &r, fd, &buf, 1, at, NULL) : uv_fs_read(NULL, &r, fd, &buf, 1, at, NULL)));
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
  MsFail fail;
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
static inline FsJob fs_job(MsSpan path) {
  return (FsJob){.path = path, .fail = ms_fail_new(), .text = ms_strbuild_new()};
}

/* Defined in fs.c. */
void ms_fs_run(FsJob *j, void (*fn)(void *));
uint8_t ms_fs_finish(FsJob *j, MsSpan detail, MsString *err);
void ms_fs_job_free(FsJob *j);
void ms_fs_path_job(void *data);
void ms_fs_read_limited(uv_file fd, int64_t max, bool cancel, const uv_stat_t *st, int64_t *at, MsBytes *out,
                        MsFail *fail);

#endif
