/* @std/fs natives on libuv: path operations and whole-file reads and writes, run on the blocking pool. */
#define _POSIX_C_SOURCE 200809L
#ifndef _WIN32
#include <fcntl.h>
#endif
#include "abi/abi.h"
#include "base/cstr.h"
#include "runtime/std/fs_shared.h"

void ms_fs_job_free(FsJob *j) {
  if (j->fd >= 0) {
    (void)ms_file_close_fd(j->fd);
    j->fd = -1;
  }
  ms_err_release(&j->err);
  ms_strbuild_free(&j->text);
  ms_bytes_free(&j->data);
}
static bool fs_open_path(FsJob *j, MsSpan p, MsStackCStr *out) {
  size_t at = 0;
  if (p.len == 0 || ms_span_find(p, ms_span_of((const uint8_t *)"\0", 1), &at)) {
    j->status = MS_STATUS_INVALID_INPUT;
    return false;
  }
  (void)ms_stack_cstr_init(out, p);
  return true;
}
static void fs_job_fail(FsJob *j, int code, const char *op, MsSpan p) {
  ms_err_release(&j->err);
  if (p.len != 0 && !ms_fs_text_ok(p)) {
    MsStrBuild safe = ms_strbuild_new();
    ms_fs_append_lossy(&safe, p);
    j->status = ms_std_uv(code, op, ms_strbuild_span(&safe), &j->err);
    ms_strbuild_free(&safe);
    return;
  }
  j->status = ms_std_uv(code, op, p, &j->err);
}
void ms_fs_run(FsJob *j, void (*fn)(void *)) {
  if (ms_pool_on_thread() || ms_task_count() <= 1 || ms_task_others_stalled())
    fn(j);
  else if (ms_pool_run_shielded(fn, j) != MS_POOL_DONE) {
    ms_err_release(&j->err);
    j->status = ms_std_text("cancelled", &j->err);
  }
}
uint8_t ms_fs_finish(FsJob *j, MsSpan detail, MsErr *err) {
  const uint8_t st = j->status;
  *err = j->err;
  j->err = (MsErr){0};
  ms_fs_job_free(j);
  if (st != MS_STATUS_OK && ms_std_cancelled()) {
    ms_err_release(err);
    return MS_STATUS_CANCELLED;
  }
  if (st != MS_STATUS_OK && st != MS_STATUS_FAILED && detail.len != 0) {
    ms_err_release(err);
    if (ms_fs_text_ok(detail))
      ms_err_set_span(err, detail);
    else {
      MsStrBuild safe = ms_strbuild_new();
      ms_fs_append_lossy(&safe, detail);
      ms_err_set_span(err, ms_strbuild_span(&safe));
      ms_strbuild_free(&safe);
    }
  }
  return st;
}
/* `take`: ask for `bytes` of the pool (returns whether granted) or give the room back. */
uint8_t msstd_fs_pool(uint8_t take, int64_t bytes) {
  if (!take) {
    ms_pool_release();
    return 0;
  }
  bool cancelled = false;
  const bool held = ms_pool_admit(bytes > 0 ? (size_t)bytes : 0, &cancelled);
  if (cancelled) {
    ms_cancel_deliver();
    return 0;
  }
  return held ? 1 : 0;
}
uint8_t msstd_fs_wait_tick(int64_t interval_ns, MsErr *err) {
  if (ms_std_cancelled()) return ms_std_text("cancelled", err);
  if (ms_task_read_limit_passed()) return ms_std_status(MS_STATUS_TIMED_OUT, err);
  if ((ms_task_sleep(interval_ns) & MS_WAIT_CANCELLED) != 0) return ms_std_text("cancelled", err);
  return ms_std_status(ms_task_read_limit_passed() ? MS_STATUS_TIMED_OUT : MS_STATUS_OK, err);
}

void ms_fs_path_job(void *data) {
  FsJob *j = data;
  MsStackCStr p1;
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
      MsStackCStr p2;
      if (!fs_open_path(j, j->other, &p2)) {
        ms_stack_cstr_free(&p1);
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
      ms_stack_cstr_free(&p2);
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
        if (code > 0) ms_list_reserve(&j->list, sizeof(MsFsDirEntry), (size_t)code);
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
  ms_stack_cstr_free(&p1);
  if (bad) {
    j->status = MS_STATUS_INVALID_INPUT;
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
  if (j.status == MS_STATUS_OK) fill_stat_raw(out, &j.stat);
  return ms_fs_finish(&j, j.path, err);
}
uint8_t msstd_fs_exists(const MsString *path, uint8_t follow, uint8_t *out, MsErr *err) {
  FsJob j = fs_job(ms_string_span(path));
  j.op = J_EXISTS;
  j.flag = follow;
  ms_fs_run(&j, ms_fs_path_job);
  if (j.status == MS_STATUS_OK) *out = j.found ? 1 : 0;
  return ms_fs_finish(&j, j.path, err);
}
uint8_t msstd_fs_stat_filesystem(const MsString *path, MsFsFilesystem *out, MsErr *err) {
  FsJob j = fs_job(ms_string_span(path));
  j.op = J_STATFS;
  ms_fs_run(&j, ms_fs_path_job);
  if (j.status == MS_STATUS_OK)
    *out = (MsFsFilesystem){(int64_t)j.fs_stat.f_type,  (int64_t)j.fs_stat.f_bsize,  (int64_t)j.fs_stat.f_blocks,
                            (int64_t)j.fs_stat.f_bfree, (int64_t)j.fs_stat.f_bavail, (int64_t)j.fs_stat.f_files,
                            (int64_t)j.fs_stat.f_ffree};
  return ms_fs_finish(&j, j.path, err);
}
uint8_t msstd_fs_scandir_typed(const MsBytes *path, MsList *out, MsErr *err) {
  FsJob j = fs_job(ms_bytes_span(path));
  j.op = J_SCANDIR;
  ms_fs_run(&j, ms_fs_path_job);
  if (j.status == MS_STATUS_OK) {
    *out = j.list;
    j.list = (MsList){0};
  }
  MsFsDirEntry *items = (MsFsDirEntry *)(void *)j.list.ptr;
  for (size_t i = 0; i < j.list.len; i++) ms_bytes_free(&items[i].name);
  ms_list_free(&j.list);
  return ms_fs_finish(&j, j.path, err);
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
/* Resolves `path`: `which` 0 is realpath, 1 is readlink. */
uint8_t ms_fs_path_resolve(const MsBytes *path, int64_t which, MsBytes *out, MsErr *err) {
  const int64_t op = which == 1 ? J_READLINK : J_REALPATH;
  FsJob j = fs_job(ms_bytes_span(path));
  j.op = op;
  ms_fs_run(&j, ms_fs_path_job);
  *out = (MsBytes){0};
  if (j.status == MS_STATUS_OK) *out = ms_bytes_from_span(ms_strbuild_span(&j.text));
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

uint8_t ms_fs_read_limited(uv_file fd, int64_t max, bool cancel, const uv_stat_t *st, int64_t *at, MsBytes *out,
                           MsErr *err) {
  *err = (MsErr){0};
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
  uint8_t status = MS_STATUS_OK;
  for (;;) {
    if (cancel) {
      if (ms_std_cancelled()) {
        status = ms_std_text("cancelled", err);
        break;
      }
      if (ms_task_read_limit_passed()) {
        status = ms_std_status(MS_STATUS_TIMED_OUT, err);
        break;
      }
#ifndef _WIN32
      if (waits) {
        const uint32_t r = ms_task_wait_fd(fd, MS_WAIT_READ, -1);
        if ((r & MS_WAIT_CANCELLED) != 0) {
          status = ms_std_text("cancelled", err);
          break;
        }
        if ((r & MS_WAIT_TIMEOUT) != 0) {
          status = ms_std_status(MS_STATUS_TIMED_OUT, err);
          break;
        }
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
    if (n == UV_EAGAIN && waits) continue;
    if (n < 0) {
      status = ms_std_status(MS_STATUS_INVALID_DATA, err);
      break;
    }
    if (n > rem) {
      status = ms_std_status(MS_STATUS_LIMIT_EXCEEDED, err);
      break;
    }
    if (n == 0) {
      *out = (MsBytes){.ptr = buf, .len = filled, .cap = cap};
      return MS_STATUS_OK;
    }
    filled += (size_t)n;
    if (at != NULL) *at += n;
  }
  ms_free(buf);
  return status;
}
static bool open_fd_checked(FsJob *j, int flags, uv_file *fd, uv_stat_t *st, bool *have_st, bool only_regular) {
  if (!only_regular && j->fd >= 0) {
    *fd = j->fd;
    j->fd = -1;
    *have_st = ms_fs_fstat(*fd, st) == 0;
    return true;
  }
  MsStackCStr p;
  if (!fs_open_path(j, j->path, &p)) return false;
  int opened = uv_open_fd(p.ptr, flags | UV_FS_O_NONBLOCK, 0600);
  ms_stack_cstr_free(&p);
  if (only_regular && opened == UV_ENXIO) {
    j->not_regular = true;
    return false;
  }
  if (!only_regular && opened == UV_ENXIO && (flags & (UV_FS_O_WRONLY | UV_FS_O_RDWR)) != 0) {
    FsJob open_j = fs_job(j->path);
    open_j.op = J_OPEN;
    open_j.a = flags;
    open_j.b = 0600;
    ms_fs_run(&open_j, ms_fs_path_job);
    if (open_j.found && open_j.status == MS_STATUS_OK) {
      opened = open_j.fd;
      open_j.fd = -1;
#ifndef _WIN32
      const int cur = fcntl(opened, F_GETFL, 0);
      if (cur >= 0) (void)fcntl(opened, F_SETFL, cur | O_NONBLOCK);
#endif
    } else {
      j->status = open_j.status;
      ms_err_release(&j->err);
      j->err = open_j.err;
      open_j.err = (MsErr){0};
      ms_fs_job_free(&open_j);
      return false;
    }
    ms_fs_job_free(&open_j);
  }
  if (opened < 0) {
    fs_job_fail(j, opened, "open", j->path);
    return false;
  }
  *fd = opened;
  *have_st = ms_fs_fstat(opened, st) == 0;
  if (only_regular && !(*have_st && is_regular(st))) {
    j->fd = opened;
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
    j->status = MS_STATUS_INVALID_INPUT;
  else
    j->status = ms_fs_read_limited(fd, j->a, here, have ? &st : NULL, NULL, &j->data, &j->err);
  (void)ms_file_close_fd(fd);
}
static void whole_write_exec(void *data) {
  FsJob *j = data;
  uv_file fd = -1;
  uv_stat_t st;
  bool have = false;
  const bool here = j->flag != 0;
  if (!open_fd_checked(j, UV_FS_O_WRONLY | UV_FS_O_CREAT | (int)j->a, &fd, &st, &have, !here)) return;
  const bool waits = here && have && !is_regular(&st);
  const size_t step = here ? WRITE_STEP : WRITE_JOB_STEP;
  for (size_t done = 0; done < j->other.len;) {
    if (here && ms_std_cancelled()) {
      j->status = ms_std_text("cancelled", &j->err);
      break;
    }
#ifndef _WIN32
    if (waits) {
      const uint32_t r = ms_task_wait_fd(fd, MS_WAIT_WRITE, -1);
      if ((r & MS_WAIT_CANCELLED) != 0) {
        j->status = ms_std_text("cancelled", &j->err);
        break;
      }
      if ((r & MS_WAIT_TIMEOUT) != 0) {
        j->status = ms_std_status(MS_STATUS_TIMED_OUT, &j->err);
        break;
      }
    }
#else
    (void)waits;
#endif
    const size_t end = j->other.len - done < step ? j->other.len - done : step;
    const int64_t n = xfer_sync(fd, (uint8_t *)(uintptr_t)j->other.ptr + done, end, true, -1);
    if (n == UV_EAGAIN && waits) continue;
    if (n < 0) {
      fs_job_fail(j, (int)n, "write", j->path);
      break;
    }
    if (n == 0) {
      j->status = ms_std_text("short write", &j->err);
      break;
    }
    done += (size_t)n;
  }
  const int code = ms_file_close_fd(fd);
  if (code != 0 && j->status == MS_STATUS_OK) fs_job_fail(j, code, "close", j->path);
}
static void exec_whole(FsJob *j, void (*fn)(void *)) {
  if (!ms_pool_on_thread()) {
    ms_fs_run(j, fn);
    if (j->not_regular && j->status == MS_STATUS_OK) {
      j->flag = 1;
      fn(j);
    }
  } else {
    j->flag = 1;
    fn(j);
  }
}
uint8_t ms_fs_read_whole(const MsString *path, uint8_t has_max, uint64_t max, MsBytes *out, MsErr *err) {
  FsJob j = fs_job(ms_string_span(path));
  if (!ms_fs_limit(has_max, max, &j.a))
    j.status = MS_STATUS_INVALID_INPUT;
  else
    exec_whole(&j, whole_read_exec);
  *out = (MsBytes){0};
  if (j.status == MS_STATUS_OK) {
    *out = j.data;
    j.data = (MsBytes){0};
  }
  return ms_fs_finish(&j, j.path, err);
}
/* `mode`: 0 create (excl), 1 replace (trunc), 2 append. */
uint8_t msstd_fs_write_file(const MsString *path, const MsBytes *data, int64_t mode, MsErr *err) {
  const int flags = mode == 2 ? UV_FS_O_APPEND : (mode == 1 ? UV_FS_O_TRUNC : UV_FS_O_EXCL);
  FsJob j = fs_job(ms_string_span(path));
  j.other = ms_bytes_span(data);
  j.a = flags;
  exec_whole(&j, whole_write_exec);
  return ms_fs_finish(&j, j.path, err);
}
