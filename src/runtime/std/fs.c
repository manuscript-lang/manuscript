/* @std/fs natives on libuv: path operations and whole-file reads and writes, run on the blocking pool. */
#define _POSIX_C_SOURCE 200809L
#include "abi/buf.h"
#include "runtime/std/fs_shared.h"

void ms_fs_job_free(FsJob *j) {
  ms_fail_free(&j->fail);
  ms_strbuild_free(&j->text);
  ms_bytes_free(&j->data);
}
static bool fs_open_path(FsJob *j, MsSpan p, MsOsText *out) {
  size_t at = 0;
  if (p.len == 0 || ms_span_find(p, ms_span_of((const uint8_t *)"\0", 1), &at)) {
    ms_fail_status(&j->fail, MS_STATUS_INVALID_INPUT);
    return false;
  }
  *out = ms_os_text_new(p);
  return true;
}
static void fs_job_fail(FsJob *j, int code, const char *op, MsSpan p) {
  if (p.len != 0 && !ms_fs_text_ok(p)) {
    MsStrBuild safe = ms_strbuild_new();
    ms_fs_append_lossy(&safe, p);
    ms_fail_uv(&j->fail, code, op, ms_strbuild_span(&safe));
    ms_strbuild_free(&safe);
    return;
  }
  ms_fail_uv(&j->fail, code, op, p);
}
void ms_fs_run(FsJob *j, void (*fn)(void *)) {
  if (ms_pool_on_thread() || ms_task_count() <= 1 || ms_task_others_stalled())
    fn(j);
  else if (ms_pool_run_shielded(fn, j) != MS_POOL_DONE)
    ms_fail_text(&j->fail, "cancelled");
}
uint8_t ms_fs_finish(FsJob *j, MsSpan detail, MsErr *err) {
  MsFail fail = j->fail;
  j->fail = ms_fail_new();
  MsStrBuild safe = ms_strbuild_new();
  MsSpan passed = detail;
  if (detail.len != 0 && !ms_fs_text_ok(detail)) {
    ms_fs_append_lossy(&safe, detail);
    passed = ms_strbuild_span(&safe);
  }
  ms_fs_job_free(j);
  const uint8_t st = ms_fail_finish_at(&fail, passed, err);
  ms_strbuild_free(&safe);
  return st;
}
uint8_t msstd_fs_admit(int64_t bytes) {
  bool cancelled = false;
  const bool held = ms_pool_admit(bytes > 0 ? (size_t)bytes : 0, &cancelled);
  if (cancelled) {
    ms_cancel_deliver();
    return 0;
  }
  return held ? 1 : 0;
}
void msstd_fs_release(void) { ms_pool_release(); }
/* `take`: ask for `bytes` of the pool (returns whether granted) or give the room back. */
uint8_t msstd_fs_pool(uint8_t take, int64_t bytes) {
  if (take) return msstd_fs_admit(bytes);
  msstd_fs_release();
  return 0;
}
uint8_t msstd_fs_wait_tick(int64_t interval_ns, MsErr *err) {
  MsFail fail = ms_fail_new();
  if (!ms_fail_poll_cancel(&fail)) {
    if (ms_task_read_limit_passed())
      ms_fail_status(&fail, MS_STATUS_TIMED_OUT);
    else if ((ms_task_sleep(interval_ns) & MS_WAIT_CANCELLED) != 0)
      ms_fail_text(&fail, "cancelled");
    else if (ms_task_read_limit_passed())
      ms_fail_status(&fail, MS_STATUS_TIMED_OUT);
  }
  return ms_fail_finish(&fail, err);
}

void ms_fs_path_job(void *data) {
  FsJob *j = data;
  MsOsText p1;
  if (!fs_open_path(j, j->path, &p1)) return;
  uv_fs_t r;
  int code = 0;
  const char *op = "fs";
  bool pair = false, swapped = false, bad = false;
  switch (j->op) {
    case J_MKDIR:
      op = "mkdir";
      code = uv_done(&r, uv_fs_mkdir(NULL, &r, p1.ptr, (int)j->a, NULL));
      break;
    case J_RM: {
      op = "remove";
      const int u = uv_done(&r, uv_fs_unlink(NULL, &r, p1.ptr, NULL));
      if (u != 0) {
        const int d = uv_done(&r, uv_fs_rmdir(NULL, &r, p1.ptr, NULL));
        code = (d == 0 || d != UV_ENOTDIR) ? d : u;
      }
      break;
    }
    case J_RENAME:
    case J_LINK:
    case J_SYMLINK: {
      MsOsText p2;
      if (!fs_open_path(j, j->other, &p2)) {
        ms_os_text_free(&p1);
        return;
      }
      pair = true;
      if (j->op == J_RENAME) {
        op = "rename";
        code = uv_done(&r, uv_fs_rename(NULL, &r, p1.ptr, p2.ptr, NULL));
      } else if (j->op == J_LINK) {
        op = "link";
        code = uv_done(&r, uv_fs_link(NULL, &r, p1.ptr, p2.ptr, NULL));
      } else {
        op = "symlink";
        swapped = true;
        code = ms_sys_fs_symlink(p2.ptr, p1.ptr);
      }
      ms_os_text_free(&p2);
      break;
    }
    case J_CHMOD:
      op = "chmod";
      bad = j->a < 0 || j->a > MAX_PERM;
      if (!bad)
        code = j->flag != 0 ? uv_done(&r, uv_fs_chmod(NULL, &r, p1.ptr, (int)j->a, NULL))
                            : ms_sys_fs_chmod_link(p1.ptr, (uint32_t)j->a);
      break;
    case J_ACCESS:
      op = "access";
      bad = j->a < 0 || j->a > 7;
      if (!bad) code = uv_done(&r, uv_fs_access(NULL, &r, p1.ptr, (int)j->a, NULL));
      break;
    case J_CHOWN:
      op = j->flag != 0 ? "chown" : "lchown";
      bad = j->a < -1 || j->b < -1 || j->a > MAX_OWNER || j->b > MAX_OWNER;
      if (!bad)
        code = uv_done(&r, j->flag != 0 ? uv_fs_chown(NULL, &r, p1.ptr, (uv_uid_t)j->a, (uv_gid_t)j->b, NULL)
                                        : uv_fs_lchown(NULL, &r, p1.ptr, (uv_uid_t)j->a, (uv_gid_t)j->b, NULL));
      break;
    case J_TRUNC:
      op = "truncate";
      bad = j->a < 0;
      if (!bad) {
        code = uv_open_fd(p1.ptr, UV_FS_O_WRONLY, 0);
        if (code >= 0) {
          const uv_file fd = code;
          code = uv_done(&r, uv_fs_ftruncate(NULL, &r, fd, j->a, NULL));
          (void)ms_file_close_fd(fd);
        }
      }
      break;
    case J_STAT:
    case J_EXISTS:
      op = j->flag != 0 ? "stat" : "lstat";
      code = ms_fs_stat_path(p1.ptr, j->flag != 0, &j->stat);
      if (j->op == J_EXISTS && (code == 0 || code == UV_ENOENT || code == UV_ENOTDIR)) {
        j->found = code == 0;
        code = 0;
      }
      break;
    case J_STATFS:
      op = "statfs";
      code = uv_fs_statfs(NULL, &r, p1.ptr, NULL);
      if (code == 0) j->fs_stat = *(const uv_statfs_t *)r.ptr;
      uv_fs_req_cleanup(&r);
      break;
    case J_SCANDIR:
      op = "open";
      code = uv_fs_scandir(NULL, &r, p1.ptr, 0, NULL);
      if (code >= 0) {
        uv_dirent_t ent;
        while (uv_fs_scandir_next(&r, &ent) != UV_EOF) {
          MsFsDirEntry it = {.name = ms_bytes_from_span(ms_span_of_text(ent.name)),
                             .kind = ent.type == UV_DIRENT_DIR
                                         ? 2
                                         : (ent.type == UV_DIRENT_LINK ? 3 : (ent.type == UV_DIRENT_UNKNOWN ? 0 : 1))};
          ms_list_push(&j->list, sizeof it, &it);
        }
        code = 0;
      }
      uv_fs_req_cleanup(&r);
      break;
    case J_READLINK:
    case J_REALPATH:
      op = j->op == J_READLINK ? "readlink" : "lstat";
      code = j->op == J_READLINK ? uv_fs_readlink(NULL, &r, p1.ptr, NULL) : uv_fs_realpath(NULL, &r, p1.ptr, NULL);
      if (code == 0) {
        if (j->op == J_REALPATH) ms_path_from_os(r.ptr, ms_span_of_text(r.ptr).len);
        ms_strbuild_append_text(&j->text, (const char *)r.ptr);
      }
      uv_fs_req_cleanup(&r);
      break;
    case J_TIMES:
      op = "chtimes";
      code = ms_sys_fs_set_times(p1.ptr, j->times[0].seconds, j->times[0].nanos, j->times[1].seconds, j->times[1].nanos,
                                 j->flag != 0);
      break;
    case J_OPEN: {
      op = "open";
      uv_stat_t info;
      const int fl = (int)j->a;
      const bool fifo = (fl & (UV_FS_O_WRONLY | UV_FS_O_RDWR)) == 0 && ms_fs_stat_path(p1.ptr, true, &info) == 0 &&
                        (info.st_mode & 0170000u) == 0010000u;
      const int fd = uv_open_fd(p1.ptr, fifo ? fl | UV_FS_O_NONBLOCK : fl, (int)j->b);
      if (fd >= 0) {
        j->fd = fd;
        j->found = true;
        code = 0;
      } else
        code = fd;
      break;
    }
    default: bad = true; break;
  }
  ms_os_text_free(&p1);
  if (bad) {
    ms_fail_status(&j->fail, MS_STATUS_INVALID_INPUT);
    return;
  }
  if (code == 0) return;
  if (pair) {
    MsStrBuild both = ms_strbuild_new();
    ms_strbuild_append(&both, swapped ? j->other : j->path);
    ms_strbuild_append_byte(&both, ' ');
    ms_strbuild_append(&both, swapped ? j->path : j->other);
    fs_job_fail(j, code, op, ms_strbuild_span(&both));
    ms_strbuild_free(&both);
  } else
    fs_job_fail(j, code, op, j->path);
}

uint8_t msstd_fs_stat_raw(const MsBytes *path, uint8_t follow, MsFsStatRaw *out, MsErr *err) {
  FsJob j = fs_job(ms_bytes_span(path));
  j.op = J_STAT;
  j.flag = follow;
  ms_fs_run(&j, ms_fs_path_job);
  if (!ms_fail_failed(&j.fail)) fill_stat_raw(out, &j.stat);
  return ms_fs_finish(&j, j.path, err);
}
uint8_t msstd_fs_exists(const MsString *path, uint8_t follow, int64_t *out, MsErr *err) {
  FsJob j = fs_job(ms_string_span(path));
  j.op = J_EXISTS;
  j.flag = follow;
  ms_fs_run(&j, ms_fs_path_job);
  if (!ms_fail_failed(&j.fail)) *out = j.found ? 1 : 0;
  return ms_fs_finish(&j, j.path, err);
}
uint8_t msstd_fs_stat_filesystem(const MsString *path, MsFsFilesystem *out, MsErr *err) {
  FsJob j = fs_job(ms_string_span(path));
  j.op = J_STATFS;
  ms_fs_run(&j, ms_fs_path_job);
  if (!ms_fail_failed(&j.fail))
    *out = (MsFsFilesystem){(int64_t)j.fs_stat.f_type,  (int64_t)j.fs_stat.f_bsize,  (int64_t)j.fs_stat.f_blocks,
                            (int64_t)j.fs_stat.f_bfree, (int64_t)j.fs_stat.f_bavail, (int64_t)j.fs_stat.f_files,
                            (int64_t)j.fs_stat.f_ffree};
  return ms_fs_finish(&j, j.path, err);
}
/* A directory listing as a snapshot: Manuscript reads each entry by index and builds the list. */
typedef struct {
  MsObj header;
  MsList entries;
} DirSnapshot;
static void dir_snapshot_drop(MsObj *obj) {
  DirSnapshot *d = (DirSnapshot *)(uintptr_t)obj;
  MsFsDirEntry *items = (MsFsDirEntry *)(void *)d->entries.ptr;
  for (size_t i = 0; i < d->entries.len; i++) ms_bytes_free(&items[i].name);
  ms_list_free(&d->entries);
  ms_free(d);
}
uint8_t ms_fs_scandir_open(const MsBytes *path, MsObj **out, MsErr *err) {
  FsJob j = fs_job(ms_bytes_span(path));
  j.op = J_SCANDIR;
  ms_fs_run(&j, ms_fs_path_job);
  if (!ms_fail_failed(&j.fail)) {
    DirSnapshot *d = ms_alloc_zeroed(sizeof *d);
    d->header.drop = dir_snapshot_drop;
    d->entries = j.list;
    j.list = (MsList){0};
    *out = &d->header;
  }
  MsFsDirEntry *items = (MsFsDirEntry *)(void *)j.list.ptr;
  for (size_t i = 0; i < j.list.len; i++) ms_bytes_free(&items[i].name);
  ms_list_free(&j.list);
  return ms_fs_finish(&j, j.path, err);
}
uint64_t ms_fs_scandir_count(const MsObj *obj) {
  return (uint64_t)((const DirSnapshot *)(const void *)obj)->entries.len;
}
/* Hands the name of entry `index` over to the caller (taken once; later calls give an empty name). */
void ms_fs_scandir_take_name(MsObj *obj, uint64_t index, MsBuf *out) {
  DirSnapshot *d = (DirSnapshot *)(void *)obj;
  *out = (MsBuf){0};
  if (index >= d->entries.len) return;
  MsBytes *name = &((MsFsDirEntry *)(void *)d->entries.ptr)[index].name;
  *out = (MsBuf){.ptr = name->ptr, .len = name->len, .cap = name->cap};
  *name = (MsBytes){0};
}
int64_t ms_fs_scandir_kind(const MsObj *obj, uint64_t index) {
  const DirSnapshot *d = (const DirSnapshot *)(const void *)obj;
  return index < d->entries.len ? ((const MsFsDirEntry *)(const void *)d->entries.ptr)[index].kind : 0;
}
uint8_t msstd_fs_path_op(int64_t op, const MsBytes *path, const MsBytes *other, int64_t a, int64_t b, uint8_t follow,
                         MsErr *err) {
  FsJob j = fs_job(ms_bytes_span(path));
  j.other = ms_bytes_span(other);
  j.op = op;
  j.a = a;
  j.b = b;
  j.flag = follow;
  ms_fs_run(&j, ms_fs_path_job);
  return ms_fs_finish(&j, op == J_LINK ? ms_span_of(NULL, 0) : j.path, err);
}
/* A plain C ABI path resolution into the caller's buffer: `which` 0 is realpath, 1 is readlink. A result longer than
 * `cap` is NAME_TOO_LONG. */
uint8_t ms_fs_path_into(const MsBytes *path, int64_t which, uint8_t *dst, uint64_t cap, uint64_t *got, MsErr *err) {
  const int64_t op = which == 1 ? J_READLINK : J_REALPATH;
  FsJob j = fs_job(ms_bytes_span(path));
  j.op = op;
  ms_fs_run(&j, ms_fs_path_job);
  *got = 0;
  if (!ms_fail_failed(&j.fail)) {
    const MsSpan text = ms_strbuild_span(&j.text);
    if (text.len > cap)
      ms_fail_status(&j.fail, MS_STATUS_NAME_TOO_LONG);
    else {
      if (text.len > 0) memcpy(dst, text.ptr, text.len);
      *got = text.len;
    }
  }
  return ms_fs_finish(&j, j.path, err);
}
uint8_t msstd_fs_set_times(const MsBytes *path, const MsFsTimestamp *acc, const MsFsTimestamp *mod, uint8_t follow,
                           MsErr *err) {
  FsJob j = fs_job(ms_bytes_span(path));
  j.op = J_TIMES;
  j.times[0] = *acc;
  j.times[1] = *mod;
  j.flag = follow;
  ms_fs_run(&j, ms_fs_path_job);
  return ms_fs_finish(&j, j.path, err);
}

void ms_fs_read_limited(uv_file fd, int64_t max, bool cancel, const uv_stat_t *st, int64_t *at, MsBytes *out,
                        MsFail *fail) {
  const size_t max_sz = max > (int64_t)(SIZE_MAX / 2) ? SIZE_MAX / 2 : (size_t)max;
  size_t cap = st != NULL && is_regular(st)
                   ? ((size_t)(st->st_size > 0 ? st->st_size : 0) < max_sz ? (size_t)(st->st_size > 0 ? st->st_size : 0)
                                                                           : max_sz)
                   : (max_sz < READ_CHUNK - 1 ? max_sz : READ_CHUNK - 1);
  if (st != NULL && is_regular(st) && cap > READ_KNOWN_LIMIT) cap = READ_KNOWN_LIMIT;
  cap += 1;
  uint8_t *buf = ms_alloc(cap);
  size_t filled = 0;
  const bool waits = cancel && st != NULL && !is_regular(st);
  for (;;) {
    if (cancel) {
      if (ms_fail_poll_cancel(fail)) break;
      if (ms_task_read_limit_passed()) {
        ms_fail_status(fail, MS_STATUS_TIMED_OUT);
        break;
      }
#ifndef _WIN32
      if (waits && (ms_task_wait_fd(fd, MS_WAIT_READ, -1) & MS_WAIT_CANCELLED) != 0) {
        ms_fail_text(fail, "cancelled");
        break;
      }
#else
      (void)waits;
#endif
    }
    const int64_t rem = max - (int64_t)filled;
    if (filled == cap) {
      cap = cap * 2 > READ_CHUNK ? cap * 2 : READ_CHUNK;
      if (cap > max_sz + 1) cap = max_sz + 1;
      buf = ms_realloc(buf, cap);
    }
    const size_t room = (cap - filled) < READ_LARGEST ? (cap - filled) : READ_LARGEST;
    const size_t want = rem < (int64_t)room ? (size_t)rem + 1 : room;
    const int64_t n = xfer_sync(fd, buf + filled, want, false, at == NULL ? -1 : *at);
    if (n < 0) {
      ms_fail_status(fail, MS_STATUS_INVALID_DATA);
      break;
    }
    if (n > rem) {
      ms_fail_status(fail, MS_STATUS_LIMIT_EXCEEDED);
      break;
    }
    if (n == 0) {
      *out = (MsBytes){.ptr = buf, .len = filled, .cap = cap};
      return;
    }
    filled += (size_t)n;
    if (at != NULL) *at += n;
  }
  ms_free(buf);
}
static bool open_fd_checked(FsJob *j, int flags, uv_file *fd, uv_stat_t *st, bool *have_st, bool only_regular) {
  MsOsText p;
  if (!fs_open_path(j, j->path, &p)) return false;
  const int opened = uv_open_fd(p.ptr, flags | UV_FS_O_NONBLOCK, 0600);
  ms_os_text_free(&p);
  if (only_regular && opened == UV_ENXIO) {
    j->not_regular = true;
    return false;
  }
  if (opened < 0) {
    fs_job_fail(j, opened, "open", j->path);
    return false;
  }
  *fd = opened;
  *have_st = ms_fs_fstat(opened, st) == 0;
  if (only_regular && !(*have_st && is_regular(st))) {
    (void)ms_file_close_fd(opened);
    j->not_regular = true;
    return false;
  }
  return true;
}
static void whole_read_exec(void *data) {
  FsJob *j = data;
  uv_file fd = -1;
  uv_stat_t st;
  bool have = false;
  const bool here = j->flag != 0;
  if (!open_fd_checked(j, UV_FS_O_RDONLY, &fd, &st, &have, !here)) return;
  if (here && have && ms_fs_is_directory(&st))
    ms_fail_status(&j->fail, MS_STATUS_INVALID_INPUT);
  else
    ms_fs_read_limited(fd, j->a, here, have ? &st : NULL, NULL, &j->data, &j->fail);
  (void)ms_file_close_fd(fd);
}
static void whole_write_exec(void *data) {
  FsJob *j = data;
  uv_file fd = -1;
  uv_stat_t st;
  bool have = false;
  const bool here = j->flag != 0;
  if (!open_fd_checked(j, UV_FS_O_WRONLY | UV_FS_O_CREAT | (int)j->a, &fd, &st, &have, !here)) return;
  const size_t step = here ? WRITE_STEP : WRITE_JOB_STEP;
  for (size_t done = 0; done < j->other.len;) {
    if (here && ms_fail_poll_cancel(&j->fail)) break;
    const size_t end = j->other.len - done < step ? j->other.len - done : step;
    const int64_t n = xfer_sync(fd, (uint8_t *)(uintptr_t)j->other.ptr + done, end, true, -1);
    if (n < 0) {
      fs_job_fail(j, (int)n, "write", j->path);
      break;
    }
    if (n == 0) {
      ms_fail_text(&j->fail, "short write");
      break;
    }
    done += (size_t)n;
  }
  const int code = ms_file_close_fd(fd);
  if (code != 0 && !ms_fail_failed(&j->fail)) fs_job_fail(j, code, "close", j->path);
}
static void exec_whole(FsJob *j, void (*fn)(void *)) {
  if (!ms_pool_on_thread()) {
    ms_fs_run(j, fn);
    if (j->not_regular && !ms_fail_failed(&j->fail)) {
      j->flag = 1;
      fn(j);
    }
  } else {
    j->flag = 1;
    fn(j);
  }
}
uint8_t ms_fs_read_whole(const MsString *path, uint8_t has_max, int64_t max, MsBuf *out, MsErr *err) {
  FsJob j = fs_job(ms_string_span(path));
  if (!ms_fs_limit(has_max, max, &j.a))
    ms_fail_status(&j.fail, MS_STATUS_INVALID_INPUT);
  else
    exec_whole(&j, whole_read_exec);
  *out = (MsBuf){0};
  if (!ms_fail_failed(&j.fail)) {
    *out = (MsBuf){.ptr = j.data.ptr, .len = j.data.len, .cap = j.data.cap};
    j.data = (MsBytes){0};
  }
  return ms_fs_finish(&j, j.path, err);
}
static uint8_t write_with(const MsString *path, const MsBytes *data, int flags, MsErr *err) {
  FsJob j = fs_job(ms_string_span(path));
  j.other = ms_bytes_span(data);
  j.a = flags;
  exec_whole(&j, whole_write_exec);
  return ms_fs_finish(&j, j.path, err);
}
uint8_t msstd_fs_write_file(const MsString *path, const MsBytes *data, uint8_t replace, MsErr *err) {
  return write_with(path, data, replace != 0 ? UV_FS_O_TRUNC : UV_FS_O_EXCL, err);
}
uint8_t msstd_fs_append_file(const MsString *path, const MsBytes *data, MsErr *err) {
  return write_with(path, data, UV_FS_O_APPEND, err);
}
