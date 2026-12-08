/* Consolidated @std/fs, @std/io, and descriptor stream shims on libuv. */
#define _POSIX_C_SOURCE 200809L /* libuv's headers need POSIX types under -std=c17 */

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
#include "runtime/io/pool.h"
#include "runtime/io/stdout.h"
#include "runtime/std/fail.h"
#include "runtime/sys/fs.h"

#define MS_FS_UNLIMITED INT64_MAX

typedef struct MsFsStatRaw {
  int64_t size, mode, block_size, blocks, rdev, device, inode, links, uid, gid;
  int64_t m_sec, m_ns, a_sec, a_ns, c_sec, c_ns, b_sec, b_ns, created_present;
} MsFsStatRaw;
_Static_assert(sizeof(MsFsStatRaw) == 152, "NativeStat layout");

typedef struct MsFsDirEntry { MsBytes name; int64_t kind; } MsFsDirEntry;
_Static_assert(sizeof(MsFsDirEntry) == 32, "NativeDirEntry layout");

typedef struct MsFsTimestamp { int64_t seconds, nanos; } MsFsTimestamp;
typedef struct MsFsFilesystem { int64_t kind, block_size, blocks, blocks_free, blocks_available, files, files_free; } MsFsFilesystem;
typedef struct MsFsEvent { MsString path, kind; } MsFsEvent;

uint8_t msstd_fs_admit(int64_t bytes);
void msstd_fs_release(void);
uint8_t msstd_fs_stat_raw(const MsBytes *path, uint8_t follow, MsFsStatRaw *out, MsString *err);
uint8_t msstd_fs_exists(const MsString *path, uint8_t follow, int64_t *out, MsString *err);
uint8_t msstd_fs_stat_filesystem(const MsString *path, MsFsFilesystem *out, MsString *err);
uint8_t msstd_fs_scandir_typed(const MsBytes *path, MsList *out, MsString *err);
uint8_t msstd_fs_path_op(int64_t op, const MsBytes *path, const MsBytes *other, int64_t a, int64_t b, uint8_t follow, MsString *err);
uint8_t msstd_fs_read_link(const MsBytes *path, MsBytes *out, MsString *err);
uint8_t msstd_fs_canonicalize(const MsBytes *path, MsBytes *out, MsString *err);
uint8_t msstd_fs_set_times(const MsBytes *path, const MsFsTimestamp *accessed, const MsFsTimestamp *modified, uint8_t follow, MsString *err);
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
uint8_t msstd_fs_file_pread(MsObj *handle, int64_t offset, int64_t max_bytes, uint8_t positioned, MsBytes *out, MsString *err);
uint8_t msstd_fs_file_pwrite(MsObj *handle, int64_t offset, const MsBytes *data, uint8_t positioned, MsString *err);
uint8_t msstd_fs_file_read_file(MsObj *handle, uint8_t has_max, int64_t max, MsBytes *out, MsString *err);
uint8_t msstd_fs_file_seek(MsObj *handle, int64_t offset, int64_t origin, int64_t *out, MsString *err);
uint8_t msstd_fs_file_stat_raw(MsObj *handle, MsFsStatRaw *out, MsString *err);
void msstd_fs_file_name(const MsObj *handle, MsString *out);
uint8_t msstd_fs_file_op(MsObj *handle, int64_t op, int64_t a, int64_t b, int64_t *out, MsString *err);
uint8_t msstd_fs_file_set_times(MsObj *handle, const MsFsTimestamp *accessed, const MsFsTimestamp *modified, MsString *err);
uint8_t msstd_io_stdout_status(uint8_t flush, MsString *err);
uint8_t msstd_fs_watch_native(const MsString *path, uint8_t recursive, uint8_t has_events, int64_t events, const MsString *overflow, MsObj **out, MsString *err);
uint8_t msstd_fs_watch_next(MsObj *handle, MsList *out, MsString *err);
void msstd_fs_watch_close(MsObj *handle);

enum {
  READ_CHUNK = 32 * 1024, READ_LARGEST = 1 << 20, READ_KNOWN_LIMIT = 1 << 28,
  WRITE_STEP = 65536, WRITE_JOB_STEP = 1 << 20, STREAM_CHUNK = 64 * 1024,
  READY_POLL_NS = 2 * 1000 * 1000, MAX_PERM = 07777, MAX_OWNER = 2147483647,
};

static int uv_done(uv_fs_t *req, int code) { uv_fs_req_cleanup(req); return code; }
static int uv_open_fd(const char *path, int flags, int mode) { uv_fs_t r; return uv_done(&r, uv_fs_open(NULL, &r, path, flags, mode, NULL)); }
static bool ms_fs_is_directory(const uv_stat_t *st) { return (st->st_mode & 0170000u) == 0040000u; }
static bool is_regular(const uv_stat_t *st) { return (st->st_mode & 0170000u) == 0100000u; }
static bool ms_fs_text_ok(MsSpan bytes) { return ms_utf8_is_valid(bytes.ptr, bytes.len); }

static int ms_fs_stat_path(const char *path, bool follow, uv_stat_t *out) {
  uv_fs_t r;
  const int code = follow ? uv_fs_stat(NULL, &r, path, NULL) : uv_fs_lstat(NULL, &r, path, NULL);
  if (code == 0) *out = r.statbuf;
  uv_fs_req_cleanup(&r);
  const size_t len = ms_span_of_text(path).len;
  if (code == 0 && len > 0 && ms_path_is_separator((uint8_t)path[len - 1]) && !ms_fs_is_directory(out) &&
      (out->st_mode & 0170000u) != 0120000u) return UV_ENOTDIR;
  return code;
}

static int ms_fs_fstat(uv_file fd, uv_stat_t *out) {
  uv_fs_t r; const int code = uv_fs_fstat(NULL, &r, fd, NULL);
  if (code == 0) *out = r.statbuf;
  return uv_done(&r, code);
}

static void ms_fs_append_lossy(MsStrBuild *out, MsSpan bytes) {
  if (ms_utf8_is_valid(bytes.ptr, bytes.len)) { ms_strbuild_append(out, bytes); return; }
  for (size_t at = 0; at < bytes.len;) {
    const MsRune r = ms_utf8_decode(bytes.ptr + at, bytes.len - at);
    if (r.rune == MS_RUNE_ERROR && !(r.width == 3 && bytes.ptr[at] == 0xEF)) ms_strbuild_append_utf8(out, MS_RUNE_ERROR);
    else ms_strbuild_append(out, ms_span_of(bytes.ptr + at, r.width));
    at += r.width;
  }
}

static bool ms_fs_limit(uint8_t present, int64_t value, int64_t *out) {
  *out = present == 0 ? MS_FS_UNLIMITED : value; return present == 0 || value >= 0;
}

static int64_t xfer_sync(uv_file fd, uint8_t *bytes, size_t size, bool wr, int64_t at) {
  const uv_buf_t buf = uv_buf_init((char *)bytes, (unsigned)(size > (size_t)INT_MAX ? (size_t)INT_MAX : size));
  uv_fs_t r;
  return (int64_t)uv_done(&r, (int)(wr ? uv_fs_write(NULL, &r, fd, &buf, 1, at, NULL) : uv_fs_read(NULL, &r, fd, &buf, 1, at, NULL)));
}

static void fill_stat_raw(MsFsStatRaw *out, const uv_stat_t *st) {
  *out = (MsFsStatRaw){
      .size = (int64_t)st->st_size, .mode = (int64_t)(st->st_mode & 0177777u), .block_size = (int64_t)st->st_blksize,
      .blocks = (int64_t)st->st_blocks, .rdev = (int64_t)st->st_rdev, .device = (int64_t)st->st_dev,
      .inode = (int64_t)st->st_ino, .links = (int64_t)st->st_nlink, .uid = (int64_t)st->st_uid, .gid = (int64_t)st->st_gid,
      .m_sec = (int64_t)st->st_mtim.tv_sec, .m_ns = (int64_t)st->st_mtim.tv_nsec,
      .a_sec = (int64_t)st->st_atim.tv_sec, .a_ns = (int64_t)st->st_atim.tv_nsec,
      .c_sec = (int64_t)st->st_ctim.tv_sec, .c_ns = (int64_t)st->st_ctim.tv_nsec,
      .b_sec = (int64_t)st->st_birthtim.tv_sec, .b_ns = (int64_t)st->st_birthtim.tv_nsec,
      .created_present = (st->st_birthtim.tv_sec != 0 || st->st_birthtim.tv_nsec != 0) ? 1 : 0,
  };
}

typedef struct FsJob {
  MsSpan path, other; MsFail fail; MsStrBuild text; MsBytes data; MsList list;
  uv_stat_t stat; uv_statfs_t fs_stat; MsFsTimestamp times[2];
  int64_t a, b, op; uint8_t flag; bool found, not_regular; uv_file fd;
} FsJob;

enum {
  J_MKDIR = 0, J_RM = 1, J_RENAME = 2, J_LINK = 3, J_SYMLINK = 4, J_CHMOD = 5, J_ACCESS = 6, J_CHOWN = 7,
  J_TRUNC = 8, J_STAT = 9, J_EXISTS = 10, J_STATFS = 11, J_SCANDIR = 12, J_READLINK = 13, J_REALPATH = 14,
  J_TIMES = 15, J_OPEN = 16,
};

static FsJob fs_job(MsSpan path) { return (FsJob){.path = path, .fail = ms_fail_new(), .text = ms_strbuild_new()}; }
static void fs_job_free(FsJob *j) { ms_fail_free(&j->fail); ms_strbuild_free(&j->text); ms_bytes_free(&j->data); }

static bool fs_open_path(FsJob *j, MsSpan p, MsOsText *out) {
  size_t at = 0;
  if (p.len == 0 || ms_span_find(p, ms_span_of((const uint8_t *)"\0", 1), &at)) { ms_fail_status(&j->fail, MS_STATUS_INVALID_INPUT); return false; }
  *out = ms_os_text_new(p); return true;
}

static void fs_job_fail(FsJob *j, int code, const char *op, MsSpan p) {
  if (p.len != 0 && !ms_fs_text_ok(p)) {
    MsStrBuild safe = ms_strbuild_new(); ms_fs_append_lossy(&safe, p);
    ms_fail_uv(&j->fail, code, op, ms_strbuild_span(&safe)); ms_strbuild_free(&safe); return;
  }
  ms_fail_uv(&j->fail, code, op, p);
}

static void fs_run(FsJob *j, void (*fn)(void *)) {
  if (ms_pool_on_thread() || ms_task_count() <= 1 || ms_task_others_stalled()) fn(j);
  else if (ms_pool_run_shielded(fn, j) != MS_POOL_DONE) ms_fail_text(&j->fail, "cancelled");
}

static uint8_t fs_finish(FsJob *j, MsSpan detail, MsString *err) {
  MsFail fail = j->fail; j->fail = ms_fail_new(); MsStrBuild safe = ms_strbuild_new(); MsSpan passed = detail;
  if (detail.len != 0 && !ms_fs_text_ok(detail)) { ms_fs_append_lossy(&safe, detail); passed = ms_strbuild_span(&safe); }
  fs_job_free(j);
  const uint8_t st = ms_fail_finish_at(&fail, passed, err); ms_strbuild_free(&safe); return st;
}

uint8_t msstd_fs_admit(int64_t bytes) {
  bool cancelled = false; const bool held = ms_pool_admit(bytes > 0 ? (size_t)bytes : 0, &cancelled);
  if (cancelled) { ms_cancel_deliver(); return 0; }
  return held ? 1 : 0;
}
void msstd_fs_release(void) { ms_pool_release(); }

uint8_t msstd_fs_wait_tick(int64_t interval_ns, MsString *err) {
  MsFail fail = ms_fail_new();
  if (!ms_fail_poll_cancel(&fail)) {
    if (ms_task_read_limit_passed()) ms_fail_status(&fail, MS_STATUS_TIMED_OUT);
    else if ((ms_task_sleep(interval_ns) & MS_WAIT_CANCELLED) != 0) ms_fail_text(&fail, "cancelled");
    else if (ms_task_read_limit_passed()) ms_fail_status(&fail, MS_STATUS_TIMED_OUT);
  }
  return ms_fail_finish(&fail, err);
}

static void path_job_fn(void *data) {
  FsJob *j = data; MsOsText p1;
  if (!fs_open_path(j, j->path, &p1)) return;
  uv_fs_t r; int code = 0; const char *op = "fs"; bool pair = false, swapped = false, bad = false;
  switch (j->op) {
    case J_MKDIR: op = "mkdir"; code = uv_done(&r, uv_fs_mkdir(NULL, &r, p1.ptr, (int)j->a, NULL)); break;
    case J_RM: {
      op = "remove"; const int u = uv_done(&r, uv_fs_unlink(NULL, &r, p1.ptr, NULL));
      if (u == 0) code = 0; else { const int d = uv_done(&r, uv_fs_rmdir(NULL, &r, p1.ptr, NULL)); code = (d == 0 || d != UV_ENOTDIR) ? d : u; }
      break;
    }
    case J_RENAME: case J_LINK: case J_SYMLINK: {
      MsOsText p2; if (!fs_open_path(j, j->other, &p2)) { ms_os_text_free(&p1); return; }
      pair = true;
      if (j->op == J_RENAME) { op = "rename"; code = uv_done(&r, uv_fs_rename(NULL, &r, p1.ptr, p2.ptr, NULL)); }
      else if (j->op == J_LINK) { op = "link"; code = uv_done(&r, uv_fs_link(NULL, &r, p1.ptr, p2.ptr, NULL)); }
      else { op = "symlink"; swapped = true; code = ms_sys_fs_symlink(p2.ptr, p1.ptr); }
      ms_os_text_free(&p2); break;
    }
    case J_CHMOD: op = "chmod"; bad = j->a < 0 || j->a > MAX_PERM; if (!bad) code = j->flag != 0 ? uv_done(&r, uv_fs_chmod(NULL, &r, p1.ptr, (int)j->a, NULL)) : ms_sys_fs_chmod_link(p1.ptr, (uint32_t)j->a); break;
    case J_ACCESS: op = "access"; bad = j->a < 0 || j->a > 7; if (!bad) code = uv_done(&r, uv_fs_access(NULL, &r, p1.ptr, (int)j->a, NULL)); break;
    case J_CHOWN:
      op = j->flag != 0 ? "chown" : "lchown"; bad = j->a < -1 || j->b < -1 || j->a > MAX_OWNER || j->b > MAX_OWNER;
      if (!bad) code = uv_done(&r, j->flag != 0 ? uv_fs_chown(NULL, &r, p1.ptr, (uv_uid_t)j->a, (uv_gid_t)j->b, NULL) : uv_fs_lchown(NULL, &r, p1.ptr, (uv_uid_t)j->a, (uv_gid_t)j->b, NULL));
      break;
    case J_TRUNC:
      op = "truncate"; bad = j->a < 0;
      if (!bad) { code = uv_open_fd(p1.ptr, UV_FS_O_WRONLY, 0); if (code >= 0) { const uv_file fd = code; code = uv_done(&r, uv_fs_ftruncate(NULL, &r, fd, j->a, NULL)); (void)ms_file_close_fd(fd); } }
      break;
    case J_STAT: case J_EXISTS:
      op = j->flag != 0 ? "stat" : "lstat"; code = ms_fs_stat_path(p1.ptr, j->flag != 0, &j->stat);
      if (j->op == J_EXISTS && (code == 0 || code == UV_ENOENT || code == UV_ENOTDIR)) { j->found = code == 0; code = 0; }
      break;
    case J_STATFS:
      op = "statfs"; code = uv_fs_statfs(NULL, &r, p1.ptr, NULL);
      if (code == 0) j->fs_stat = *(const uv_statfs_t *)r.ptr;
      uv_fs_req_cleanup(&r); break;
    case J_SCANDIR:
      op = "open"; code = uv_fs_scandir(NULL, &r, p1.ptr, 0, NULL);
      if (code >= 0) {
        uv_dirent_t ent;
        while (uv_fs_scandir_next(&r, &ent) != UV_EOF) {
          MsFsDirEntry it = {.name = ms_bytes_from_span(ms_span_of_text(ent.name)), .kind = ent.type == UV_DIRENT_DIR ? 2 : (ent.type == UV_DIRENT_LINK ? 3 : (ent.type == UV_DIRENT_UNKNOWN ? 0 : 1))};
          ms_list_push(&j->list, sizeof it, &it);
        }
        code = 0;
      }
      uv_fs_req_cleanup(&r); break;
    case J_READLINK: case J_REALPATH:
      op = j->op == J_READLINK ? "readlink" : "lstat";
      code = j->op == J_READLINK ? uv_fs_readlink(NULL, &r, p1.ptr, NULL) : uv_fs_realpath(NULL, &r, p1.ptr, NULL);
      if (code == 0) { if (j->op == J_REALPATH) ms_path_from_os(r.ptr, ms_span_of_text(r.ptr).len); ms_strbuild_append_text(&j->text, (const char *)r.ptr); }
      uv_fs_req_cleanup(&r); break;
    case J_TIMES: op = "chtimes"; code = ms_sys_fs_set_times(p1.ptr, j->times[0].seconds, j->times[0].nanos, j->times[1].seconds, j->times[1].nanos, j->flag != 0); break;
    case J_OPEN: {
      op = "open"; uv_stat_t info; const int fl = (int)j->a;
      const bool fifo = (fl & (UV_FS_O_WRONLY | UV_FS_O_RDWR)) == 0 && ms_fs_stat_path(p1.ptr, true, &info) == 0 && (info.st_mode & 0170000u) == 0010000u;
      const int fd = uv_open_fd(p1.ptr, fifo ? fl | UV_FS_O_NONBLOCK : fl, (int)j->b);
      if (fd >= 0) { j->fd = fd; j->found = true; code = 0; } else code = fd;
      break;
    }
    default: bad = true; break;
  }
  ms_os_text_free(&p1);
  if (bad) { ms_fail_status(&j->fail, MS_STATUS_INVALID_INPUT); return; }
  if (code == 0) return;
  if (pair) {
    MsStrBuild both = ms_strbuild_new();
    ms_strbuild_append(&both, swapped ? j->other : j->path); ms_strbuild_append_byte(&both, ' '); ms_strbuild_append(&both, swapped ? j->path : j->other);
    fs_job_fail(j, code, op, ms_strbuild_span(&both)); ms_strbuild_free(&both);
  } else fs_job_fail(j, code, op, j->path);
}

uint8_t msstd_fs_stat_raw(const MsBytes *path, uint8_t follow, MsFsStatRaw *out, MsString *err) {
  FsJob j = fs_job(ms_bytes_span(path)); j.op = J_STAT; j.flag = follow; fs_run(&j, path_job_fn);
  if (!ms_fail_failed(&j.fail)) fill_stat_raw(out, &j.stat);
  return fs_finish(&j, j.path, err);
}

uint8_t msstd_fs_exists(const MsString *path, uint8_t follow, int64_t *out, MsString *err) {
  FsJob j = fs_job(ms_string_span(path)); j.op = J_EXISTS; j.flag = follow; fs_run(&j, path_job_fn);
  if (!ms_fail_failed(&j.fail)) *out = j.found ? 1 : 0;
  return fs_finish(&j, j.path, err);
}

uint8_t msstd_fs_stat_filesystem(const MsString *path, MsFsFilesystem *out, MsString *err) {
  FsJob j = fs_job(ms_string_span(path)); j.op = J_STATFS; fs_run(&j, path_job_fn);
  if (!ms_fail_failed(&j.fail)) {
    *out = (MsFsFilesystem){(int64_t)j.fs_stat.f_type, (int64_t)j.fs_stat.f_bsize, (int64_t)j.fs_stat.f_blocks,
                            (int64_t)j.fs_stat.f_bfree, (int64_t)j.fs_stat.f_bavail, (int64_t)j.fs_stat.f_files, (int64_t)j.fs_stat.f_ffree};
  }
  return fs_finish(&j, j.path, err);
}

uint8_t msstd_fs_scandir_typed(const MsBytes *path, MsList *out, MsString *err) {
  FsJob j = fs_job(ms_bytes_span(path)); j.op = J_SCANDIR; fs_run(&j, path_job_fn);
  if (!ms_fail_failed(&j.fail)) { *out = j.list; j.list = (MsList){0}; }
  MsFsDirEntry *items = (MsFsDirEntry *)(void *)j.list.ptr;
  for (size_t i = 0; i < j.list.len; i++) ms_bytes_free(&items[i].name);
  ms_list_free(&j.list); return fs_finish(&j, j.path, err);
}

uint8_t msstd_fs_path_op(int64_t op, const MsBytes *path, const MsBytes *other, int64_t a, int64_t b, uint8_t follow, MsString *err) {
  FsJob j = fs_job(ms_bytes_span(path)); j.other = ms_bytes_span(other); j.op = op; j.a = a; j.b = b; j.flag = follow;
  fs_run(&j, path_job_fn); return fs_finish(&j, op == J_LINK ? ms_span_of(NULL, 0) : j.path, err);
}

static uint8_t run_bytes_out(const MsBytes *path, int64_t op, MsBytes *out, MsString *err) {
  FsJob j = fs_job(ms_bytes_span(path)); j.op = op; fs_run(&j, path_job_fn);
  if (!ms_fail_failed(&j.fail)) *out = ms_bytes_from_span(ms_strbuild_span(&j.text));
  return fs_finish(&j, j.path, err);
}
uint8_t msstd_fs_read_link(const MsBytes *path, MsBytes *out, MsString *err) { return run_bytes_out(path, J_READLINK, out, err); }
uint8_t msstd_fs_canonicalize(const MsBytes *path, MsBytes *out, MsString *err) { return run_bytes_out(path, J_REALPATH, out, err); }

uint8_t msstd_fs_set_times(const MsBytes *path, const MsFsTimestamp *acc, const MsFsTimestamp *mod, uint8_t follow, MsString *err) {
  FsJob j = fs_job(ms_bytes_span(path)); j.op = J_TIMES; j.times[0] = *acc; j.times[1] = *mod; j.flag = follow;
  fs_run(&j, path_job_fn); return fs_finish(&j, j.path, err);
}

static void read_limited(uv_file fd, int64_t max, bool cancel, const uv_stat_t *st, int64_t *at, MsBytes *out, MsFail *fail) {
  const size_t max_sz = max > (int64_t)(SIZE_MAX / 2) ? SIZE_MAX / 2 : (size_t)max;
  size_t cap = st != NULL && is_regular(st)
      ? (((size_t)(st->st_size > 0 ? st->st_size : 0) < max_sz ? (size_t)(st->st_size > 0 ? st->st_size : 0) : max_sz))
      : (max_sz < READ_CHUNK - 1 ? max_sz : READ_CHUNK - 1);
  if (st != NULL && is_regular(st) && cap > READ_KNOWN_LIMIT) cap = READ_KNOWN_LIMIT;
  cap += 1;
  uint8_t *buf = ms_alloc(cap); size_t filled = 0; const bool waits = cancel && st != NULL && !is_regular(st);
  for (;;) {
    if (cancel) {
      if (ms_fail_poll_cancel(fail)) break;
      if (ms_task_read_limit_passed()) { ms_fail_status(fail, MS_STATUS_TIMED_OUT); break; }
#ifndef _WIN32
      if (waits && (ms_task_wait_fd(fd, MS_WAIT_READ, -1) & MS_WAIT_CANCELLED) != 0) { ms_fail_text(fail, "cancelled"); break; }
#else
      (void)waits;
#endif
    }
    const int64_t rem = max - (int64_t)filled;
    if (filled == cap) { cap = cap * 2 > READ_CHUNK ? cap * 2 : READ_CHUNK; if (cap > max_sz + 1) cap = max_sz + 1; buf = ms_realloc(buf, cap); }
    const size_t room = (cap - filled) < READ_LARGEST ? (cap - filled) : READ_LARGEST;
    const size_t want = rem < (int64_t)room ? (size_t)rem + 1 : room;
    const int64_t n = xfer_sync(fd, buf + filled, want, false, at == NULL ? -1 : *at);
    if (n < 0) { ms_fail_status(fail, MS_STATUS_INVALID_DATA); break; }
    if (n > rem) { ms_fail_status(fail, MS_STATUS_LIMIT_EXCEEDED); break; }
    if (n == 0) { *out = (MsBytes){.ptr = buf, .len = filled, .cap = cap}; return; }
    filled += (size_t)n; if (at != NULL) *at += n;
  }
  ms_free(buf);
}

static bool open_fd_checked(FsJob *j, int flags, uv_file *fd, uv_stat_t *st, bool *have_st, bool only_regular) {
  MsOsText p; if (!fs_open_path(j, j->path, &p)) return false;
  const int opened = uv_open_fd(p.ptr, flags | UV_FS_O_NONBLOCK, 0600); ms_os_text_free(&p);
  if (only_regular && opened == UV_ENXIO) { j->not_regular = true; return false; }
  if (opened < 0) { fs_job_fail(j, opened, "open", j->path); return false; }
  *fd = opened; *have_st = ms_fs_fstat(opened, st) == 0;
  if (only_regular && !(*have_st && is_regular(st))) { (void)ms_file_close_fd(opened); j->not_regular = true; return false; }
  return true;
}

static void whole_read_exec(void *data) {
  FsJob *j = data; uv_file fd = -1; uv_stat_t st; bool have = false; const bool here = j->flag != 0;
  if (!open_fd_checked(j, UV_FS_O_RDONLY, &fd, &st, &have, !here)) return;
  if (here && have && ms_fs_is_directory(&st)) ms_fail_status(&j->fail, MS_STATUS_INVALID_INPUT);
  else read_limited(fd, j->a, here, have ? &st : NULL, NULL, &j->data, &j->fail);
  (void)ms_file_close_fd(fd);
}

static void whole_write_exec(void *data) {
  FsJob *j = data; uv_file fd = -1; uv_stat_t st; bool have = false; const bool here = j->flag != 0;
  if (!open_fd_checked(j, UV_FS_O_WRONLY | UV_FS_O_CREAT | (int)j->a, &fd, &st, &have, !here)) return;
  const size_t step = here ? WRITE_STEP : WRITE_JOB_STEP;
  for (size_t done = 0; done < j->other.len;) {
    if (here && ms_fail_poll_cancel(&j->fail)) break;
    const size_t end = j->other.len - done < step ? j->other.len - done : step;
    const int64_t n = xfer_sync(fd, (uint8_t *)(uintptr_t)j->other.ptr + done, end, true, -1);
    if (n < 0) { fs_job_fail(j, (int)n, "write", j->path); break; }
    if (n == 0) { ms_fail_text(&j->fail, "short write"); break; }
    done += (size_t)n;
  }
  const int code = ms_file_close_fd(fd);
  if (code != 0 && !ms_fail_failed(&j->fail)) fs_job_fail(j, code, "close", j->path);
}

static void exec_whole(FsJob *j, void (*fn)(void *)) {
  if (!ms_pool_on_thread()) { fs_run(j, fn); if (j->not_regular && !ms_fail_failed(&j->fail)) { j->flag = 1; fn(j); } }
  else { j->flag = 1; fn(j); }
}

uint8_t msstd_fs_read_file(const MsString *path, uint8_t has_max, int64_t max, MsBytes *out, MsString *err) {
  FsJob j = fs_job(ms_string_span(path));
  if (!ms_fs_limit(has_max, max, &j.a)) ms_fail_status(&j.fail, MS_STATUS_INVALID_INPUT); else exec_whole(&j, whole_read_exec);
  if (!ms_fail_failed(&j.fail)) { *out = j.data; j.data = (MsBytes){0}; }
  return fs_finish(&j, j.path, err);
}

static uint8_t write_with(const MsString *path, const MsBytes *data, int flags, MsString *err) {
  FsJob j = fs_job(ms_string_span(path)); j.other = ms_bytes_span(data); j.a = flags; exec_whole(&j, whole_write_exec);
  return fs_finish(&j, j.path, err);
}
uint8_t msstd_fs_write_file(const MsString *path, const MsBytes *data, uint8_t replace, MsString *err) { return write_with(path, data, replace != 0 ? UV_FS_O_TRUNC : UV_FS_O_EXCL, err); }
uint8_t msstd_fs_append_file(const MsString *path, const MsBytes *data, MsString *err) { return write_with(path, data, UV_FS_O_APPEND, err); }

/* ---- MsStream and FileHandle natives ---- */

typedef struct MsOpenFile { _Atomic int64_t references, at; bool tracked; } MsOpenFile;
typedef struct MsStream { MsObj header; uv_file fd; bool owned, closed, waitable, no_read, no_write, append; MsString name; MsOpenFile *file; } MsStream;
typedef enum MsAccess { MS_ACCESS_ANY = 0, MS_ACCESS_READ = 1, MS_ACCESS_WRITE = 2 } MsAccess;

static MsStream *stream_of(MsObj *h) { return (MsStream *)h; }
static bool stream_tracked(const MsStream *s) { return s->file != NULL && s->file->tracked; }
static int64_t stream_offset(const MsStream *s) { return stream_tracked(s) ? atomic_load(&s->file->at) : -1; }

static void stream_advance(const MsStream *s, int64_t off, int64_t count, bool wr) {
  if (!stream_tracked(s)) return;
  int64_t end = off + count; uv_stat_t st;
  if (wr && s->append && ms_fs_fstat(s->fd, &st) == 0) end = (int64_t)st.st_size;
  atomic_store(&s->file->at, end);
}

static bool stream_close(MsStream *s, MsFail *fail) {
  if (s->closed) return true;
  s->closed = true;
  if (!s->owned) return true;
  if (s->file != NULL) { MsOpenFile *const f = s->file; s->file = NULL; if (atomic_fetch_sub(&f->references, 1) != 1) return true; ms_free(f); }
  const int code = ms_file_close_fd(s->fd);
  if (code != 0) { ms_fail_uv_text(fail, code, "close", ms_string_span(&s->name)); return false; }
  return true;
}

static void stream_drop(MsObj *obj) {
  MsStream *s = (MsStream *)obj; MsFail ig = ms_fail_new(); (void)stream_close(s, &ig);
  ms_fail_free(&ig); ms_string_release(&s->name); ms_free(s);
}

static bool stream_admit(const MsStream *s, MsAccess acc, MsFail *fail) {
  if (s->closed) { ms_fail_status(fail, MS_STATUS_CLOSED); return false; }
  if (ms_fail_poll_cancel(fail)) return false;
  if ((acc == MS_ACCESS_READ && s->no_read) || (acc == MS_ACCESS_WRITE && s->no_write)) { ms_fail_status(fail, MS_STATUS_INVALID_INPUT); return false; }
  return true;
}

typedef struct IoJob { uv_file fd; int64_t at, res; uint8_t *buf; const uint8_t *data; size_t len, done; int err; bool write, loop_fill; } IoJob;

static void io_job_fn(void *arg) {
  IoJob *j = arg;
  do {
    const size_t left = j->len - j->done, step = j->loop_fill && left > STREAM_CHUNK ? STREAM_CHUNK : left;
    const int64_t at = (j->at >= 0 && j->loop_fill) ? j->at + (int64_t)j->done : j->at;
    const int64_t n = xfer_sync(j->fd, j->write ? (uint8_t *)(uintptr_t)(j->data + j->done) : j->buf + j->done, step, j->write, at);
    if (n < 0) { j->res = n; j->err = (int)n; return; }
    if (n == 0) { if (j->write && j->loop_fill) j->err = UV_EIO; j->res = (int64_t)j->done; return; }
    j->done += (size_t)n;
  } while (j->loop_fill && j->done < j->len);
  j->res = (int64_t)j->done;
}

static bool run_wait_fd(const MsStream *s, bool wr, MsFail *fail) {
  if (!s->waitable) {
    while (!wr && !ms_pool_on_thread() && ms_sys_fs_read_ready(s->fd) == 0)
      if ((ms_task_sleep(READY_POLL_NS) & MS_WAIT_CANCELLED) != 0) { ms_fail_text(fail, "cancelled"); return false; }
    return !ms_fail_poll_cancel(fail);
  }
  if ((ms_task_wait_fd(s->fd, wr ? MS_WAIT_WRITE : MS_WAIT_READ, -1) & MS_WAIT_CANCELLED) != 0) { ms_fail_text(fail, "cancelled"); return false; }
  return true;
}

static bool stream_xfer(const MsStream *s, IoJob *j, const char *op, bool text_err, size_t *done, MsFail *fail) {
  j->fd = s->fd;
  do {
    if (!j->loop_fill && !run_wait_fd(s, j->write, fail)) return false;
    if (!s->waitable && !ms_pool_on_thread()) { if (ms_pool_run_shielded(io_job_fn, j) != MS_POOL_DONE) { ms_fail_text(fail, "cancelled"); return false; } }
    else io_job_fn(j);
  } while (!j->loop_fill && j->res == UV_EAGAIN);
  if (j->res < 0 || j->err != 0) {
    const int c = j->err != 0 ? j->err : (int)j->res;
    if (text_err) ms_fail_uv_text(fail, c, op, ms_string_span(&s->name)); else ms_fail_uv(fail, c, op, ms_string_span(&s->name));
    return false;
  }
  *done = j->done; return true;
}

uint8_t msstd_fs_open(const MsBytes *path, int64_t mode_code, int64_t mode, MsObj **out, MsString *err) {
  static const int fl[10] = {
      UV_FS_O_RDONLY, UV_FS_O_RDWR, UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_TRUNC, UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_EXCL,
      UV_FS_O_RDWR | UV_FS_O_CREAT | UV_FS_O_TRUNC, UV_FS_O_RDWR | UV_FS_O_CREAT | UV_FS_O_EXCL,
      UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_APPEND, UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_APPEND | UV_FS_O_EXCL,
      UV_FS_O_RDWR | UV_FS_O_CREAT | UV_FS_O_APPEND, UV_FS_O_RDWR | UV_FS_O_CREAT | UV_FS_O_APPEND | UV_FS_O_EXCL,
  };
  FsJob j = fs_job(ms_bytes_span(path));
  if (mode_code < 0 || mode_code >= 10 || mode < 0 || mode > MAX_PERM) ms_fail_status(&j.fail, MS_STATUS_INVALID_INPUT);
  else { j.op = J_OPEN; j.a = fl[mode_code]; j.b = mode; fs_run(&j, path_job_fn); }
  if (j.found && !ms_fail_failed(&j.fail)) {
    MsStrBuild safe = ms_strbuild_new(); MsSpan name = j.path;
    if (name.len != 0 && !ms_fs_text_ok(name)) { ms_fs_append_lossy(&safe, name); name = ms_strbuild_span(&safe); }
    MsStream *s = ms_alloc_zeroed(sizeof *s); MsOpenFile *f = ms_alloc_zeroed(sizeof *f); uv_stat_t st;
    const int acc = fl[mode_code] & (UV_FS_O_WRONLY | UV_FS_O_RDWR);
    f->tracked = ms_fs_fstat(j.fd, &st) == 0 && is_regular(&st); atomic_store(&f->references, 1);
    *s = (MsStream){.header.drop = stream_drop, .fd = j.fd, .owned = true, .waitable = ms_sys_fs_waitable(j.fd),
                    .no_read = acc == UV_FS_O_WRONLY, .no_write = acc == 0, .append = (fl[mode_code] & UV_FS_O_APPEND) != 0,
                    .name = ms_string_from_span(name), .file = f};
    *out = &s->header; ms_strbuild_free(&safe);
  }
  return fs_finish(&j, j.path, err);
}

uint8_t msstd_fs_file_clone(const MsObj *h, MsObj **out, MsString *err) {
  const MsStream *s = (const MsStream *)(const void *)h; MsFail fail = ms_fail_new();
  if (s->closed) ms_fail_status(&fail, MS_STATUS_CLOSED);
  else if (s->file == NULL) ms_fail_status(&fail, MS_STATUS_UNSUPPORTED);
  else {
    MsStream *c = ms_alloc_zeroed(sizeof *c); *c = *s; c->header.drop = stream_drop;
    c->name = ms_string_clone(&s->name); atomic_fetch_add(&c->file->references, 1); *out = &c->header;
  }
  return ms_fail_finish(&fail, err);
}

static void clone_job(void *d) { FsJob *j = d; j->a = ms_sys_fs_clone_file((int)j->a, (int)j->b); }
uint8_t msstd_fs_file_clone_into(MsObj *output, MsObj *input, MsString *err) {
  MsStream *out_s = stream_of(output), *in_s = stream_of(input); MsFail fail = ms_fail_new();
  if (stream_admit(out_s, MS_ACCESS_WRITE, &fail) && stream_admit(in_s, MS_ACCESS_READ, &fail)) {
    FsJob j = fs_job(ms_string_span(&out_s->name)); j.a = out_s->fd; j.b = in_s->fd; fs_run(&j, clone_job);
    if (ms_fail_failed(&j.fail)) { fail = j.fail; j.fail = ms_fail_new(); } else if (j.a != 0) ms_fail_uv(&fail, (int)j.a, "ioctl", ms_string_span(&out_s->name));
    fs_job_free(&j);
  }
  return ms_fail_finish(&fail, err);
}

static uint8_t stream_read_impl(MsObj *h, int64_t off, int64_t max, bool pos, bool txt, bool eof, MsBytes *out, MsString *err) {
  MsStream *s = stream_of(h); MsFail fail = ms_fail_new();
  if (stream_admit(s, MS_ACCESS_READ, &fail)) {
    if ((pos && off < 0) || max < 0 || (eof && max == 0)) ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
    else if (max == 0) *out = (MsBytes){0};
    else {
      const size_t cap = (size_t)max; uint8_t *buf = ms_alloc(cap); const int64_t start = pos ? off : stream_offset(s);
      IoJob j = {.at = start, .buf = buf, .len = cap, .loop_fill = !eof && (pos || !s->waitable)}; size_t n = 0;
      if (stream_xfer(s, &j, "read", txt, &n, &fail)) {
        if (!pos) stream_advance(s, start, (int64_t)n, false);
        if (eof && n == 0) ms_fail_status(&fail, MS_STATUS_NONE); else { *out = (MsBytes){.ptr = buf, .len = n, .cap = cap}; buf = NULL; }
      }
      ms_free(buf);
    }
  }
  return ms_fail_finish(&fail, err);
}
uint8_t msstd_io_read(MsObj *h, uint8_t has, int64_t max, MsBytes *out, MsString *err) { return stream_read_impl(h, 0, (has != 0 && max <= STREAM_CHUNK) ? max : STREAM_CHUNK, false, true, true, out, err); }
uint8_t msstd_fs_file_pread(MsObj *h, int64_t off, int64_t max, uint8_t pos, MsBytes *out, MsString *err) { return stream_read_impl(h, off, max, pos != 0, false, false, out, err); }

static uint8_t stream_write_impl(MsObj *h, int64_t offset, const MsBytes *data, bool pos, bool txt, MsString *err) {
  MsStream *s = stream_of(h); MsFail fail = ms_fail_new();
  if (stream_admit(s, MS_ACCESS_WRITE, &fail)) {
    if ((pos && (offset < 0 || s->append)) || (!pos && offset >= 0)) ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
    else if (data->len > 0) {
      if (txt && s->fd >= 1 && s->fd <= 2) ms_stdout_flush();
      if (!pos && (txt || s->waitable)) {
        for (size_t done = 0; done < data->len;) {
          const size_t step = data->len - done < STREAM_CHUNK ? data->len - done : STREAM_CHUNK;
          const int64_t off = stream_offset(s);
          IoJob j = {.at = s->append ? -1 : off, .data = data->ptr + done, .len = step, .write = true}; size_t n = 0;
          if (!stream_xfer(s, &j, "write", txt, &n, &fail)) break;
          if (n == 0) { if (txt) ms_fail_text(&fail, "short write"); else ms_fail_uv(&fail, UV_EIO, "write", ms_string_span(&s->name)); break; }
          stream_advance(s, off, (int64_t)n, true); done += n;
        }
      } else {
        const int64_t start = pos ? offset : stream_offset(s);
        IoJob j = {.at = (!pos && s->append) ? -1 : start, .data = data->ptr, .len = data->len, .write = true, .loop_fill = true}; size_t n = 0;
        if (stream_xfer(s, &j, "write", txt, &n, &fail) && !pos) stream_advance(s, start, s->append ? 0 : (int64_t)n, true);
      }
    }
  }
  return ms_fail_finish(&fail, err);
}
uint8_t msstd_io_write_bytes(MsObj *h, const MsBytes *d, MsString *err) { return stream_write_impl(h, -1, d, false, true, err); }
uint8_t msstd_fs_file_pwrite(MsObj *h, int64_t off, const MsBytes *d, uint8_t pos, MsString *err) { return stream_write_impl(h, off, d, pos != 0, false, err); }
uint8_t msstd_io_close(MsObj *h, MsString *err) { MsFail fail = ms_fail_new(); (void)stream_close(stream_of(h), &fail); return ms_fail_finish(&fail, err); }

typedef struct ReadFileJob { uv_file fd; int64_t at, max; MsBytes data; MsFail fail; } ReadFileJob;
static void read_file_job(void *d) { ReadFileJob *j = d; uv_stat_t st; const bool have = ms_fs_fstat(j->fd, &st) == 0; read_limited(j->fd, j->max, false, have ? &st : NULL, j->at < 0 ? NULL : &j->at, &j->data, &j->fail); }

uint8_t msstd_fs_file_read_file(MsObj *h, uint8_t has_max, int64_t max, MsBytes *out, MsString *err) {
  MsStream *s = stream_of(h); MsFail fail = ms_fail_new(); int64_t lim = 0;
  if (!ms_fs_limit(has_max, max, &lim)) ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
  else if (stream_admit(s, MS_ACCESS_READ, &fail)) {
    if (!s->waitable) {
      ReadFileJob j = {.fd = s->fd, .at = stream_offset(s), .max = lim, .fail = ms_fail_new()};
      if (ms_pool_on_thread()) read_file_job(&j); else if (ms_pool_run_shielded(read_file_job, &j) != MS_POOL_DONE) ms_fail_text(&j.fail, "cancelled");
      if (j.at >= 0) atomic_store(&s->file->at, j.at);
      if (ms_fail_failed(&j.fail)) { fail = j.fail; ms_bytes_free(&j.data); } else *out = j.data;
    } else {
      uv_stat_t st; const bool have = ms_fs_fstat(s->fd, &st) == 0; int64_t at = stream_offset(s);
      read_limited(s->fd, lim, true, have ? &st : NULL, at < 0 ? NULL : &at, out, &fail);
      if (at >= 0) atomic_store(&s->file->at, at);
    }
    if (!ms_fail_failed(&fail) && s->closed) { ms_bytes_free(out); ms_fail_status(&fail, MS_STATUS_CLOSED); }
  }
  return ms_fail_finish(&fail, err);
}

uint8_t msstd_fs_file_seek(MsObj *h, int64_t off, int64_t org, int64_t *out, MsString *err) {
  MsStream *s = stream_of(h); MsFail fail = ms_fail_new();
  if (stream_admit(s, MS_ACCESS_ANY, &fail)) {
    if (org < 0 || org > 2 || (off < 0 && org == 0)) ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
    else if (!stream_tracked(s)) ms_fail_uv(&fail, UV_ESPIPE, "seek", ms_string_span(&s->name));
    else {
      int64_t base = org == 1 ? atomic_load(&s->file->at) : 0; uv_stat_t st;
      const int code = org == 2 ? ms_fs_fstat(s->fd, &st) : 0; if (org == 2) base = (int64_t)st.st_size;
      if (code != 0) ms_fail_uv(&fail, code, "seek", ms_string_span(&s->name));
      else if ((off > 0 && base > INT64_MAX - off) || base + off < 0) ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
      else { *out = base + off; atomic_store(&s->file->at, *out); }
    }
  }
  return ms_fail_finish(&fail, err);
}

uint8_t msstd_fs_file_stat_raw(MsObj *h, MsFsStatRaw *out, MsString *err) {
  MsStream *s = stream_of(h); MsFail fail = ms_fail_new();
  if (stream_admit(s, MS_ACCESS_ANY, &fail)) { uv_stat_t st; const int code = ms_fs_fstat(s->fd, &st); if (code != 0) ms_fail_uv(&fail, code, "stat", ms_string_span(&s->name)); else fill_stat_raw(out, &st); }
  return ms_fail_finish(&fail, err);
}
void msstd_fs_file_name(const MsObj *h, MsString *out) { *out = ms_string_clone(&((const MsStream *)(const void *)h)->name); }

uint8_t msstd_fs_file_op(MsObj *h, int64_t op, int64_t a, int64_t b, int64_t *out, MsString *err) {
  MsStream *s = stream_of(h); MsFail fail = ms_fail_new(); *out = 0;
  if (stream_admit(s, op == 0 ? MS_ACCESS_WRITE : MS_ACCESS_ANY, &fail)) {
    uv_fs_t r; int code = 0; const char *name = "file"; bool bad = false, taken = false;
    switch (op) {
      case 0: name = "truncate"; bad = a < 0; if (!bad) code = uv_done(&r, uv_fs_ftruncate(NULL, &r, s->fd, a, NULL)); break;
      case 1: name = "sync"; code = uv_done(&r, uv_fs_fsync(NULL, &r, s->fd, NULL)); break;
      case 2: name = "sync"; code = uv_done(&r, uv_fs_fdatasync(NULL, &r, s->fd, NULL)); break;
      case 3: name = "lock"; code = ms_sys_fs_try_lock(s->fd, a != 0, &taken); if (code == 0) *out = taken ? 1 : 0; break;
      case 4: name = "unlock"; code = ms_sys_fs_unlock(s->fd); break;
      case 5: name = "chmod"; bad = a < 0 || a > MAX_PERM; if (!bad) code = uv_done(&r, uv_fs_fchmod(NULL, &r, s->fd, (int)a, NULL)); break;
      case 6: name = "chown"; bad = a < -1 || b < -1 || a > MAX_OWNER || b > MAX_OWNER; if (!bad) code = uv_done(&r, uv_fs_fchown(NULL, &r, s->fd, (uv_uid_t)a, (uv_gid_t)b, NULL)); break;
      default: bad = true; break;
    }
    if (bad) ms_fail_status(&fail, MS_STATUS_INVALID_INPUT); else if (code != 0) ms_fail_uv(&fail, code, name, ms_string_span(&s->name));
  }
  return ms_fail_finish(&fail, err);
}

uint8_t msstd_fs_file_set_times(MsObj *h, const MsFsTimestamp *acc, const MsFsTimestamp *mod, MsString *err) {
  MsStream *s = stream_of(h); MsFail fail = ms_fail_new();
  if (stream_admit(s, MS_ACCESS_ANY, &fail)) { const int code = ms_sys_fs_set_times_fd(s->fd, acc->seconds, acc->nanos, mod->seconds, mod->nanos); if (code != 0) ms_fail_uv(&fail, code, "chtimes", ms_string_span(&s->name)); }
  return ms_fail_finish(&fail, err);
}

uint8_t msstd_io_stdout_status(uint8_t flush, MsString *err) {
  MsFail fail = ms_fail_new(); if (flush != 0) ms_stdout_flush();
  const int32_t code = ms_stdout_error(); if (code != 0) ms_fail_text(&fail, strerror(code));
  return ms_fail_finish(&fail, err);
}

/* ---- File watching (libuv uv_fs_event on a dedicated loop thread) ---- */

enum { DEFAULT_EVENT_CAPACITY = 128, MAX_EVENT_CAPACITY = 1048576, MAX_DEPTH = 4096 };
typedef struct WatchEvent { MsString path; bool rename, rescan; } WatchEvent;
typedef struct WatchRow { uv_fs_event_t handle; struct WatchRow *next; struct MsFsWatcher *owner; MsString path; bool is_directory, rescan; } WatchRow;
typedef struct MsFsWatcher {
  MsObj header; uint64_t token; uv_mutex_t lock; WatchEvent *queue; size_t head, count, capacity;
  MsString terminal_text, root; uv_loop_t loop; uv_async_t stop, rescan; uv_thread_t thread; WatchRow *rows;
  uint8_t terminal; bool recursive, closed, ended, lock_ready, ignore_overflow, rescan_overflow, loop_ready, stop_ready, rescan_ready, thread_started, ready;
} MsFsWatcher;

static void watcher_wake(MsFsWatcher *w) {
  if (!w->lock_ready) return;
  uv_mutex_lock(&w->lock); if (w->token != 0) ms_token_post_remote(w->token, 1); uv_mutex_unlock(&w->lock);
}

static bool watcher_wait(MsFsWatcher *w, uint64_t tok, int64_t timeout_ns, uint32_t *res) {
  uint64_t val = 0; *res = 0; (void)ms_token_park(tok, timeout_ns, &val, res);
  uv_mutex_lock(&w->lock); w->token = 0; uv_mutex_unlock(&w->lock);
  (void)ms_token_free(tok); return (*res & MS_WAIT_CANCELLED) == 0;
}

static void set_terminal(MsFsWatcher *w, uint8_t status, const char *text) {
  uv_mutex_lock(&w->lock);
  if (w->terminal == MS_STATUS_OK) { w->terminal = status; if (text != NULL) w->terminal_text = ms_string_from_span(ms_span_of_text(text)); }
  uv_mutex_unlock(&w->lock); watcher_wake(w);
}

static void queue_event(MsFsWatcher *w, MsSpan path, bool rename) {
  uv_mutex_lock(&w->lock);
  for (size_t i = 0; i < w->count; i++) {
    const WatchEvent *ev = &w->queue[(w->head + i) % w->capacity];
    if (!ev->rescan && ev->rename == rename && ms_span_equal(ms_string_span(&ev->path), path)) { uv_mutex_unlock(&w->lock); return; }
  }
  if (w->count >= w->capacity) {
    if (w->rescan_overflow) {
      for (size_t i = 0; i < w->count; i++) ms_string_release(&w->queue[(w->head + i) % w->capacity].path);
      w->head = 0; w->count = 1; w->queue[0] = (WatchEvent){.path = ms_string_clone(&w->root), .rescan = true};
    } else if (!w->ignore_overflow && w->terminal == MS_STATUS_OK) w->terminal = MS_STATUS_LIMIT_EXCEEDED;
  } else {
    w->queue[(w->head + w->count) % w->capacity] = (WatchEvent){.path = ms_string_from_span(path), .rename = rename}; w->count++;
  }
  uv_mutex_unlock(&w->lock); watcher_wake(w);
}

static void row_closed(uv_handle_t *h) { WatchRow *r = (WatchRow *)h; ms_string_release(&r->path); ms_free(r); }
static void row_close(WatchRow *r) { uv_fs_event_stop(&r->handle); uv_close((uv_handle_t *)&r->handle, row_closed); }
static int lstat_bytes(MsSpan path, uv_stat_t *out) { MsOsText t = ms_os_text_new(path); const int c = ms_fs_stat_path(t.ptr, false, out); ms_os_text_free(&t); return c; }
static void watch_event(uv_fs_event_t *handle, const char *filename, int events, int status);

static void tree_add(MsFsWatcher *w, MsSpan path, size_t depth, MsFail *fail) {
  uv_stat_t st; const int code = lstat_bytes(path, &st);
  if (code != 0) { ms_fail_uv(fail, code, "lstat", path); return; }
  const bool is_dir = ms_fs_is_directory(&st);
  if (depth > 0 && !is_dir) return;
  bool have = false;
  for (WatchRow *r = w->rows; r != NULL && !have; r = r->next) have = ms_span_equal(ms_string_span(&r->path), path);
  if (!have) {
    WatchRow *r = ms_alloc_zeroed(sizeof *r); r->path = ms_string_from_span(path); r->owner = w; r->is_directory = is_dir;
    MsOsText text = ms_os_text_new(path); int rc = uv_fs_event_init(&w->loop, &r->handle);
    if (rc != 0) { ms_os_text_free(&text); ms_string_release(&r->path); ms_free(r); ms_fail_uv(fail, rc, "watch", path); return; }
    rc = uv_fs_event_start(&r->handle, watch_event, text.ptr, (ms_sys_fs_watch_recursive() && w->recursive && is_dir) ? UV_FS_EVENT_RECURSIVE : 0);
    ms_os_text_free(&text);
    if (rc != 0) { uv_close((uv_handle_t *)&r->handle, row_closed); ms_fail_uv(fail, rc, "watch", path); return; }
    r->next = w->rows; w->rows = r;
  }
  if (!is_dir || !w->recursive || ms_sys_fs_watch_recursive() || depth > MAX_DEPTH) return;
  MsOsText dir_text = ms_os_text_new(path); uv_fs_t req; const int sc = uv_fs_scandir(NULL, &req, dir_text.ptr, 0, NULL); ms_os_text_free(&dir_text);
  if (sc < 0) { ms_fail_uv(fail, sc, "open", path); uv_fs_req_cleanup(&req); return; }
  uv_dirent_t ent;
  while (!ms_fail_failed(fail) && uv_fs_scandir_next(&req, &ent) != UV_EOF) {
    MsStrBuild child = ms_strbuild_new(); ms_path_join(path, ms_span_of_text(ent.name), &child);
    tree_add(w, ms_strbuild_span(&child), depth + 1, fail); ms_strbuild_free(&child);
  }
  uv_fs_req_cleanup(&req);
}

static void report_existing(MsFsWatcher *w, MsSpan directory, size_t depth) {
  if (depth > MAX_DEPTH) return;
  MsOsText dir_text = ms_os_text_new(directory); uv_fs_t req; const int sc = uv_fs_scandir(NULL, &req, dir_text.ptr, 0, NULL); ms_os_text_free(&dir_text);
  if (sc < 0) { uv_fs_req_cleanup(&req); return; }
  uv_dirent_t ent;
  while (uv_fs_scandir_next(&req, &ent) != UV_EOF) {
    MsStrBuild child = ms_strbuild_new(); ms_path_join(directory, ms_span_of_text(ent.name), &child);
    const MsSpan full = ms_strbuild_span(&child);
    if (ms_fs_text_ok(full)) {
      queue_event(w, full, true);
      uv_stat_t st; if (lstat_bytes(full, &st) == 0 && ms_fs_is_directory(&st)) report_existing(w, full, depth + 1);
    }
    ms_strbuild_free(&child);
  }
  uv_fs_req_cleanup(&req);
}

static void watch_event(uv_fs_event_t *handle, const char *filename, int events, int status) {
  WatchRow *row = (WatchRow *)handle; MsFsWatcher *w = row->owner;
  const bool dropped = filename == NULL && ms_sys_fs_watch_drops_batches() && (status == 0 || status == UV_UNKNOWN);
  if (status < 0 && !dropped) { set_terminal(w, MS_STATUS_FAILED, uv_strerror(status)); return; }
  if (dropped) { queue_event(w, ms_string_span(&row->path), false); if (w->recursive && row->is_directory) { row->rescan = true; (void)uv_async_send(&w->rescan); } return; }
  const char *prefix = ms_sys_fs_watch_ready_prefix();
  if (filename != NULL && prefix[0] != '\0' && ms_span_starts_with_text(ms_span_of_text(filename), prefix)) { uv_mutex_lock(&w->lock); w->ready = true; uv_mutex_unlock(&w->lock); watcher_wake(w); return; }
  const MsSpan own = ms_string_span(&row->path);
  bool self = !row->is_directory || filename == NULL || filename[0] == '\0';
  if (!self && ms_sys_fs_watch_names_self() && ms_span_equal(ms_span_of_text(filename), ms_path_base(own))) {
    MsStrBuild c = ms_strbuild_new(); uv_stat_t cst; ms_path_join(own, ms_path_base(own), &c);
    self = lstat_bytes(ms_strbuild_span(&c), &cst) != 0; ms_strbuild_free(&c);
  }
  MsStrBuild full_buf = ms_strbuild_new();
  if (self) ms_strbuild_append(&full_buf, own); else ms_path_join(own, ms_span_of_text(filename), &full_buf);
  const MsSpan full = ms_strbuild_span(&full_buf);
  if (!ms_fs_text_ok(full)) { ms_strbuild_free(&full_buf); set_terminal(w, MS_STATUS_UNSUPPORTED, NULL); return; }
  const bool rename = (events & UV_RENAME) != 0; uv_stat_t st; const bool exists = lstat_bytes(full, &st) == 0;
  bool fresh = rename && exists && w->recursive && ms_fs_is_directory(&st);
  if (rename && !ms_sys_fs_watch_recursive()) {
    if (!exists) {
      WatchRow **link = &w->rows;
      while (*link != NULL) {
        WatchRow *r = *link; const MsSpan rspan = ms_string_span(&r->path);
        if (ms_span_equal(rspan, full) || (rspan.len > full.len && ms_span_starts_with(rspan, full) && ms_path_is_separator(rspan.ptr[full.len]))) { *link = r->next; row_close(r); }
        else link = &r->next;
      }
      fresh = false;
    } else if (fresh) {
      MsFail fail = ms_fail_new(); tree_add(w, full, 1, &fail); fresh = !ms_fail_failed(&fail);
      if (ms_fail_failed(&fail) && fail.status != MS_STATUS_NOT_FOUND)
        set_terminal(w, fail.status, fail.status == MS_STATUS_FAILED ? (const char *)ms_string_span(&fail.message).ptr : NULL);
      ms_fail_free(&fail);
    }
  }
  if (prefix[0] != '\0' && self && exists && row->is_directory && filename != NULL && filename[0] != '\0') { ms_strbuild_free(&full_buf); return; }
  queue_event(w, full, rename); if (fresh) report_existing(w, full, 0);
  if (self && !exists && ms_span_equal(ms_string_span(&w->root), full)) { uv_mutex_lock(&w->lock); w->ended = true; uv_mutex_unlock(&w->lock); watcher_wake(w); }
  ms_strbuild_free(&full_buf);
}

static void stop_closed(uv_handle_t *h) { (void)h; }
static void rescan_requested(uv_async_t *h) {
  MsFsWatcher *w = h->data;
  for (WatchRow *r = w->rows; r != NULL; r = r->next) if (r->rescan) { r->rescan = false; report_existing(w, ms_string_span(&r->path), 0); }
}
static void stop_requested(uv_async_t *h) {
  MsFsWatcher *w = h->data; WatchRow *r = w->rows; w->rows = NULL;
  while (r != NULL) { WatchRow *nx = r->next; row_close(r); r = nx; }
  if (w->stop_ready) { w->stop_ready = false; uv_close((uv_handle_t *)&w->stop, stop_closed); }
  if (w->rescan_ready) { w->rescan_ready = false; uv_close((uv_handle_t *)&w->rescan, stop_closed); }
}
static void watch_thread(void *arg) { (void)uv_run(&((MsFsWatcher *)arg)->loop, UV_RUN_DEFAULT); }

static void native_shutdown(MsFsWatcher *w) {
  if (w->thread_started) { (void)uv_async_send(&w->stop); uv_thread_join(&w->thread); w->thread_started = false; }
  else if (w->loop_ready) { uv_async_t dummy = {.data = w}; stop_requested(&dummy); (void)uv_run(&w->loop, UV_RUN_DEFAULT); }
  if (w->loop_ready) { (void)uv_loop_close(&w->loop); w->loop_ready = false; }
}

static void watcher_drop(MsObj *obj) {
  MsFsWatcher *w = (MsFsWatcher *)obj; native_shutdown(w);
  for (size_t i = 0; w->queue != NULL && i < w->count; i++) ms_string_release(&w->queue[(w->head + i) % w->capacity].path);
  ms_free(w->queue); ms_string_release(&w->terminal_text); ms_string_release(&w->root);
  if (w->lock_ready) uv_mutex_destroy(&w->lock);
  ms_free(w);
}

static void native_wait_ready(MsFsWatcher *w, MsSpan root) {
  enum { READY_TRIES = 50, READY_SLICE_NS = 100000000 };
  uv_stat_t st; if (lstat_bytes(root, &st) != 0 || !ms_fs_is_directory(&st)) return;
  MsStrBuild name = ms_strbuild_new(), path = ms_strbuild_new();
  ms_strbuild_append_text(&name, ms_sys_fs_watch_ready_prefix()); ms_strbuild_append_u64(&name, (uint64_t)uv_os_getpid());
  ms_path_join(root, ms_strbuild_span(&name), &path); MsOsText text = ms_os_text_new(ms_strbuild_span(&path));
  for (int i = 0; i < READY_TRIES; i++) {
    uv_fs_t req; const int fd = uv_fs_open(NULL, &req, text.ptr, UV_FS_O_CREAT | UV_FS_O_WRONLY, 0600, NULL); uv_fs_req_cleanup(&req);
    if (fd < 0) break;
    (void)uv_fs_close(NULL, &req, (uv_file)fd, NULL); uv_fs_req_cleanup(&req);
    uv_mutex_lock(&w->lock); const uint64_t tok = w->ready ? 0 : (w->token = ms_token_new(MS_TOKEN_REMOTE)); uv_mutex_unlock(&w->lock);
    uint32_t res = 0; if (tok == 0 || !watcher_wait(w, tok, READY_SLICE_NS, &res)) break;
  }
  uv_fs_t req; (void)uv_fs_unlink(NULL, &req, text.ptr, NULL); uv_fs_req_cleanup(&req);
  ms_os_text_free(&text); ms_strbuild_free(&path); ms_strbuild_free(&name);
}

uint8_t msstd_fs_watch_native(const MsString *path, uint8_t recursive, uint8_t has_events, int64_t events, const MsString *overflow, MsObj **out, MsString *err) {
  MsFail fail = ms_fail_new(); const MsSpan root = ms_string_span(path), ov = ms_string_span(overflow);
  const int64_t cap = has_events != 0 ? events : DEFAULT_EVENT_CAPACITY;
  if (root.len == 0 || cap <= 0 || cap > MAX_EVENT_CAPACITY || (!ms_span_is_text(ov, "error") && !ms_span_is_text(ov, "ignore") && !ms_span_is_text(ov, "rescan"))) {
    ms_fail_status(&fail, MS_STATUS_INVALID_INPUT); return ms_fail_finish_at(&fail, root, err);
  }
  MsFsWatcher *w = ms_alloc_zeroed(sizeof *w); w->header.drop = watcher_drop;
  w->terminal_text = ms_string_empty(); w->root = ms_string_from_span(root); w->lock_ready = uv_mutex_init(&w->lock) == 0;
  if (!w->lock_ready) ms_fail_text(&fail, "watch: cannot initialise");
  else {
    w->recursive = recursive != 0; w->capacity = (size_t)cap; w->ignore_overflow = ms_span_is_text(ov, "ignore");
    w->rescan_overflow = ms_span_is_text(ov, "rescan"); w->queue = ms_alloc_zeroed(w->capacity * sizeof(WatchEvent));
    if (uv_loop_init(&w->loop) != 0) ms_fail_text(&fail, "watch: cannot create an event loop");
    else {
      w->loop_ready = true; w->stop.data = w; w->rescan.data = w;
      if (uv_async_init(&w->loop, &w->stop, stop_requested) != 0 || uv_async_init(&w->loop, &w->rescan, rescan_requested) != 0)
        ms_fail_text(&fail, "watch: cannot create an event loop");
      else {
        w->stop_ready = true; w->rescan_ready = true; tree_add(w, root, 0, &fail);
        if (!ms_fail_failed(&fail)) {
          if (uv_thread_create(&w->thread, watch_thread, w) != 0) ms_fail_status(&fail, MS_STATUS_UNSUPPORTED);
          else { w->thread_started = true; if (ms_sys_fs_watch_ready_prefix()[0] != '\0') native_wait_ready(w, root); }
        }
      }
    }
  }
  if (ms_fail_failed(&fail)) watcher_drop(&w->header); else *out = &w->header;
  return ms_fail_finish_at(&fail, root, err);
}

uint8_t msstd_fs_watch_next(MsObj *handle, MsList *out, MsString *err) {
  MsFsWatcher *w = (MsFsWatcher *)handle; MsFail fail = ms_fail_new();
  for (;;) {
    uv_mutex_lock(&w->lock);
    if (w->closed) { uv_mutex_unlock(&w->lock); ms_fail_status(&fail, MS_STATUS_CLOSED); return ms_fail_finish(&fail, err); }
    if (w->terminal != MS_STATUS_OK) {
      const uint8_t st = w->terminal; MsString text = w->terminal_text; w->terminal = MS_STATUS_OK; w->terminal_text = ms_string_empty(); uv_mutex_unlock(&w->lock);
      if (st == MS_STATUS_FAILED) { fail.status = MS_STATUS_FAILED; fail.message = ms_string_is_empty(&text) ? ms_string_from_span(ms_span_of_text("watch failed")) : text; }
      else { ms_fail_status(&fail, st); ms_string_release(&text); }
      return ms_fail_finish(&fail, err);
    }
    if (w->count > 0) {
      WatchEvent ev = w->queue[w->head]; w->head = (w->head + 1) % w->capacity; w->count--; uv_mutex_unlock(&w->lock);
      const MsFsEvent item = {.path = ev.path, .kind = ms_string_from_span(ms_span_of_text(ev.rescan ? "rescan" : (ev.rename ? "rename" : "change")))};
      ms_list_push(out, sizeof item, &item); ms_fail_free(&fail); *err = ms_string_empty(); return MS_STATUS_OK;
    }
    if (w->ended) { uv_mutex_unlock(&w->lock); ms_fail_free(&fail); *err = ms_string_empty(); return MS_STATUS_NONE; }
    const uint64_t tok = (w->token = ms_token_new(MS_TOKEN_REMOTE)); uv_mutex_unlock(&w->lock);
    if (ms_fail_poll_cancel(&fail) || ms_task_read_limit_passed()) {
      const bool lim = ms_task_read_limit_passed() && !ms_fail_failed(&fail);
      uv_mutex_lock(&w->lock); w->token = 0; uv_mutex_unlock(&w->lock); (void)ms_token_free(tok);
      if (lim) ms_fail_status(&fail, MS_STATUS_TIMED_OUT);
      return ms_fail_finish(&fail, err);
    }
    uint32_t res = 0; if (!watcher_wait(w, tok, -1, &res)) { ms_fail_text(&fail, "cancelled"); return ms_fail_finish(&fail, err); }
  }
}

void msstd_fs_watch_close(MsObj *handle) {
  MsFsWatcher *w = (MsFsWatcher *)handle;
  if (w->closed) return;
  if (w->lock_ready) { uv_mutex_lock(&w->lock); w->closed = true; uv_mutex_unlock(&w->lock); } else w->closed = true;
  watcher_wake(w); native_shutdown(w);
}
