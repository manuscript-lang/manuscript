/* @std/fs file handles and @std/io descriptor streams on libuv. */
#define _POSIX_C_SOURCE 200809L
#include "runtime/std/c_text.h"
#include "runtime/std/fs_shared.h"

/* ---- MsStream and FileHandle natives ---- */
typedef struct MsOpenFile {
  _Atomic int64_t references, at;
  bool tracked;
} MsOpenFile;
typedef struct MsStream {
  MsObj header;
  uv_file fd;
  bool owned, closed, waitable, no_read, no_write, append;
  MsString name;
  MsOpenFile *file;
} MsStream;
typedef enum MsAccess { MS_ACCESS_ANY = 0, MS_ACCESS_READ = 1, MS_ACCESS_WRITE = 2 } MsAccess;
static MsStream *stream_of(MsObj *h) { return (MsStream *)h; }
static bool stream_tracked(const MsStream *s) { return s->file != NULL && s->file->tracked; }
static int64_t stream_offset(const MsStream *s) { return stream_tracked(s) ? atomic_load(&s->file->at) : -1; }
static void stream_advance(const MsStream *s, int64_t off, int64_t count, bool wr) {
  if (!stream_tracked(s)) return;
  int64_t end = off + count;
  uv_stat_t st;
  if (wr && s->append && ms_fs_fstat(s->fd, &st) == 0) end = (int64_t)st.st_size;
  atomic_store(&s->file->at, end);
}
static bool stream_close(MsStream *s, MsFail *fail) {
  if (s->closed) return true;
  s->closed = true;
  if (!s->owned) return true;
  if (s->file != NULL) {
    MsOpenFile *const f = s->file;
    s->file = NULL;
    if (atomic_fetch_sub(&f->references, 1) != 1) return true;
    ms_free(f);
  }
  const int code = ms_file_close_fd(s->fd);
  if (code != 0) {
    ms_fail_uv_text(fail, code, "close", ms_string_span(&s->name));
    return false;
  }
  return true;
}
static void stream_drop(MsObj *obj) {
  MsStream *s = (MsStream *)obj;
  MsFail ig = ms_fail_new();
  (void)stream_close(s, &ig);
  ms_fail_free(&ig);
  ms_string_release(&s->name);
  ms_free(s);
}
static bool stream_admit(const MsStream *s, MsAccess acc, MsFail *fail) {
  if (s->closed) {
    ms_fail_status(fail, MS_STATUS_CLOSED);
    return false;
  }
  if (ms_fail_poll_cancel(fail)) return false;
  if ((acc == MS_ACCESS_READ && s->no_read) || (acc == MS_ACCESS_WRITE && s->no_write)) {
    ms_fail_status(fail, MS_STATUS_INVALID_INPUT);
    return false;
  }
  return true;
}
typedef struct IoJob {
  uv_file fd;
  int64_t at, res;
  uint8_t *buf;
  const uint8_t *data;
  size_t len, done;
  int err;
  bool write, loop_fill;
} IoJob;
static void io_job_fn(void *arg) {
  IoJob *j = arg;
  do {
    const size_t left = j->len - j->done, step = j->loop_fill && left > STREAM_CHUNK ? STREAM_CHUNK : left;
    const int64_t at = (j->at >= 0 && j->loop_fill) ? j->at + (int64_t)j->done : j->at;
    const int64_t n =
        xfer_sync(j->fd, j->write ? (uint8_t *)(uintptr_t)(j->data + j->done) : j->buf + j->done, step, j->write, at);
    if (n < 0) {
      j->res = n;
      j->err = (int)n;
      return;
    }
    if (n == 0) {
      if (j->write && j->loop_fill) j->err = UV_EIO;
      j->res = (int64_t)j->done;
      return;
    }
    j->done += (size_t)n;
  } while (j->loop_fill && j->done < j->len);
  j->res = (int64_t)j->done;
}
static bool run_wait_fd(const MsStream *s, bool wr, MsFail *fail) {
  if (!s->waitable) {
    while (!wr && !ms_pool_on_thread() && ms_sys_fs_read_ready(s->fd) == 0)
      if ((ms_task_sleep(READY_POLL_NS) & MS_WAIT_CANCELLED) != 0) {
        ms_fail_text(fail, "cancelled");
        return false;
      }
    return !ms_fail_poll_cancel(fail);
  }
  if ((ms_task_wait_fd(s->fd, wr ? MS_WAIT_WRITE : MS_WAIT_READ, -1) & MS_WAIT_CANCELLED) != 0) {
    ms_fail_text(fail, "cancelled");
    return false;
  }
  return true;
}
static bool stream_xfer(const MsStream *s, IoJob *j, const char *op, bool text_err, size_t *done, MsFail *fail) {
  j->fd = s->fd;
  do {
    if (!j->loop_fill && !run_wait_fd(s, j->write, fail)) return false;
    if (!s->waitable && !ms_pool_on_thread()) {
      if (ms_pool_run_shielded(io_job_fn, j) != MS_POOL_DONE) {
        ms_fail_text(fail, "cancelled");
        return false;
      }
    } else
      io_job_fn(j);
  } while (!j->loop_fill && j->res == UV_EAGAIN);
  if (j->res < 0 || j->err != 0) {
    const int c = j->err != 0 ? j->err : (int)j->res;
    if (text_err)
      ms_fail_uv_text(fail, c, op, ms_string_span(&s->name));
    else
      ms_fail_uv(fail, c, op, ms_string_span(&s->name));
    return false;
  }
  *done = j->done;
  return true;
}
uint8_t msstd_fs_open(const MsBytes *path, int64_t mode_code, int64_t mode, MsObj **out, MsString *err) {
  static const int fl[10] = {UV_FS_O_RDONLY,
                             UV_FS_O_RDWR,
                             UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_TRUNC,
                             UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_EXCL,
                             UV_FS_O_RDWR | UV_FS_O_CREAT | UV_FS_O_TRUNC,
                             UV_FS_O_RDWR | UV_FS_O_CREAT | UV_FS_O_EXCL,
                             UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_APPEND,
                             UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_APPEND | UV_FS_O_EXCL,
                             UV_FS_O_RDWR | UV_FS_O_CREAT | UV_FS_O_APPEND,
                             UV_FS_O_RDWR | UV_FS_O_CREAT | UV_FS_O_APPEND | UV_FS_O_EXCL};
  FsJob j = fs_job(ms_bytes_span(path));
  if (mode_code < 0 || mode_code >= 10 || mode < 0 || mode > MAX_PERM)
    ms_fail_status(&j.fail, MS_STATUS_INVALID_INPUT);
  else {
    j.op = J_OPEN;
    j.a = fl[mode_code];
    j.b = mode;
    ms_fs_run(&j, ms_fs_path_job);
  }
  if (j.found && !ms_fail_failed(&j.fail)) {
    MsStrBuild safe = ms_strbuild_new();
    MsSpan name = j.path;
    if (name.len != 0 && !ms_fs_text_ok(name)) {
      ms_fs_append_lossy(&safe, name);
      name = ms_strbuild_span(&safe);
    }
    MsStream *s = ms_alloc_zeroed(sizeof *s);
    MsOpenFile *f = ms_alloc_zeroed(sizeof *f);
    uv_stat_t st;
    const int acc = fl[mode_code] & (UV_FS_O_WRONLY | UV_FS_O_RDWR);
    f->tracked = ms_fs_fstat(j.fd, &st) == 0 && is_regular(&st);
    atomic_store(&f->references, 1);
    *s = (MsStream){.header.drop = stream_drop,
                    .fd = j.fd,
                    .owned = true,
                    .waitable = ms_sys_fs_waitable(j.fd),
                    .no_read = acc == UV_FS_O_WRONLY,
                    .no_write = acc == 0,
                    .append = (fl[mode_code] & UV_FS_O_APPEND) != 0,
                    .name = ms_string_from_span(name),
                    .file = f};
    *out = &s->header;
    ms_strbuild_free(&safe);
  }
  return ms_fs_finish(&j, j.path, err);
}
uint8_t msstd_fs_file_clone(const MsObj *h, MsObj **out, MsString *err) {
  const MsStream *s = (const MsStream *)(const void *)h;
  MsFail fail = ms_fail_new();
  if (s->closed)
    ms_fail_status(&fail, MS_STATUS_CLOSED);
  else if (s->file == NULL)
    ms_fail_status(&fail, MS_STATUS_UNSUPPORTED);
  else {
    MsStream *c = ms_alloc_zeroed(sizeof *c);
    *c = *s;
    c->header.drop = stream_drop;
    c->name = ms_string_clone(&s->name);
    atomic_fetch_add(&c->file->references, 1);
    *out = &c->header;
  }
  return ms_fail_finish(&fail, err);
}
static void clone_job(void *d) {
  FsJob *j = d;
  j->a = ms_sys_fs_clone_file((int)j->a, (int)j->b);
}
uint8_t msstd_fs_file_clone_into(MsObj *output, MsObj *input, MsString *err) {
  MsStream *out_s = stream_of(output), *in_s = stream_of(input);
  MsFail fail = ms_fail_new();
  if (stream_admit(out_s, MS_ACCESS_WRITE, &fail) && stream_admit(in_s, MS_ACCESS_READ, &fail)) {
    FsJob j = fs_job(ms_string_span(&out_s->name));
    j.a = out_s->fd;
    j.b = in_s->fd;
    ms_fs_run(&j, clone_job);
    if (ms_fail_failed(&j.fail)) {
      fail = j.fail;
      j.fail = ms_fail_new();
    } else if (j.a != 0)
      ms_fail_uv(&fail, (int)j.a, "ioctl", ms_string_span(&out_s->name));
    ms_fs_job_free(&j);
  }
  return ms_fail_finish(&fail, err);
}
static uint8_t stream_read_impl(MsObj *h, int64_t off, int64_t max, bool pos, bool txt, bool eof, MsBytes *out,
                                MsString *err) {
  MsStream *s = stream_of(h);
  MsFail fail = ms_fail_new();
  if (stream_admit(s, MS_ACCESS_READ, &fail)) {
    if ((pos && off < 0) || max < 0 || (eof && max == 0))
      ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
    else if (max == 0)
      *out = (MsBytes){0};
    else {
      const size_t cap = (size_t)max;
      uint8_t *buf = ms_alloc(cap);
      const int64_t start = pos ? off : stream_offset(s);
      IoJob j = {.at = start, .buf = buf, .len = cap, .loop_fill = !eof && (pos || !s->waitable)};
      size_t n = 0;
      if (stream_xfer(s, &j, "read", txt, &n, &fail)) {
        if (!pos) stream_advance(s, start, (int64_t)n, false);
        if (eof && n == 0)
          ms_fail_status(&fail, MS_STATUS_NONE);
        else {
          *out = (MsBytes){.ptr = buf, .len = n, .cap = cap};
          buf = NULL;
        }
      }
      ms_free(buf);
    }
  }
  return ms_fail_finish(&fail, err);
}
uint8_t msstd_io_read(MsObj *h, uint8_t has, int64_t max, MsBytes *out, MsString *err) {
  return stream_read_impl(h, 0, (has != 0 && max <= STREAM_CHUNK) ? max : STREAM_CHUNK, false, true, true, out, err);
}
uint8_t msstd_fs_file_pread(MsObj *h, int64_t off, int64_t max, uint8_t pos, MsBytes *out, MsString *err) {
  return stream_read_impl(h, off, max, pos != 0, false, false, out, err);
}
static uint8_t stream_write_impl(MsObj *h, int64_t offset, const MsBytes *data, bool pos, bool txt, MsString *err) {
  MsStream *s = stream_of(h);
  MsFail fail = ms_fail_new();
  if (stream_admit(s, MS_ACCESS_WRITE, &fail)) {
    if ((pos && (offset < 0 || s->append)) || (!pos && offset >= 0))
      ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
    else if (data->len > 0) {
      if (txt && s->fd >= 1 && s->fd <= 2) ms_stdout_flush();
      if (!pos && (txt || s->waitable)) {
        for (size_t done = 0; done < data->len;) {
          const size_t step = data->len - done < STREAM_CHUNK ? data->len - done : STREAM_CHUNK;
          const int64_t off = stream_offset(s);
          IoJob j = {.at = s->append ? -1 : off, .data = data->ptr + done, .len = step, .write = true};
          size_t n = 0;
          if (!stream_xfer(s, &j, "write", txt, &n, &fail)) break;
          if (n == 0) {
            if (txt)
              ms_fail_text(&fail, "short write");
            else
              ms_fail_uv(&fail, UV_EIO, "write", ms_string_span(&s->name));
            break;
          }
          stream_advance(s, off, (int64_t)n, true);
          done += n;
        }
      } else {
        const int64_t start = pos ? offset : stream_offset(s);
        IoJob j = {.at = (!pos && s->append) ? -1 : start,
                   .data = data->ptr,
                   .len = data->len,
                   .write = true,
                   .loop_fill = true};
        size_t n = 0;
        if (stream_xfer(s, &j, "write", txt, &n, &fail) && !pos)
          stream_advance(s, start, s->append ? 0 : (int64_t)n, true);
      }
    }
  }
  return ms_fail_finish(&fail, err);
}
uint8_t msstd_io_write_bytes(MsObj *h, const MsBytes *d, MsString *err) {
  return stream_write_impl(h, -1, d, false, true, err);
}
uint8_t msstd_fs_file_pwrite(MsObj *h, int64_t off, const MsBytes *d, uint8_t pos, MsString *err) {
  return stream_write_impl(h, off, d, pos != 0, false, err);
}
uint8_t msstd_io_close(MsObj *h, MsString *err) {
  MsFail fail = ms_fail_new();
  (void)stream_close(stream_of(h), &fail);
  return ms_fail_finish(&fail, err);
}

typedef struct ReadFileJob {
  uv_file fd;
  int64_t at, max;
  MsBytes data;
  MsFail fail;
} ReadFileJob;
static void read_file_job(void *d) {
  ReadFileJob *j = d;
  uv_stat_t st;
  const bool have = ms_fs_fstat(j->fd, &st) == 0;
  ms_fs_read_limited(j->fd, j->max, false, have ? &st : NULL, j->at < 0 ? NULL : &j->at, &j->data, &j->fail);
}
uint8_t msstd_fs_file_read_file(MsObj *h, uint8_t has_max, int64_t max, MsBytes *out, MsString *err) {
  MsStream *s = stream_of(h);
  MsFail fail = ms_fail_new();
  int64_t lim = 0;
  if (!ms_fs_limit(has_max, max, &lim))
    ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
  else if (stream_admit(s, MS_ACCESS_READ, &fail)) {
    if (!s->waitable) {
      ReadFileJob j = {.fd = s->fd, .at = stream_offset(s), .max = lim, .fail = ms_fail_new()};
      if (ms_pool_on_thread())
        read_file_job(&j);
      else if (ms_pool_run_shielded(read_file_job, &j) != MS_POOL_DONE)
        ms_fail_text(&j.fail, "cancelled");
      if (j.at >= 0) atomic_store(&s->file->at, j.at);
      if (ms_fail_failed(&j.fail)) {
        fail = j.fail;
        ms_bytes_free(&j.data);
      } else
        *out = j.data;
    } else {
      uv_stat_t st;
      const bool have = ms_fs_fstat(s->fd, &st) == 0;
      int64_t at = stream_offset(s);
      ms_fs_read_limited(s->fd, lim, true, have ? &st : NULL, at < 0 ? NULL : &at, out, &fail);
      if (at >= 0) atomic_store(&s->file->at, at);
    }
    if (!ms_fail_failed(&fail) && s->closed) {
      ms_bytes_free(out);
      ms_fail_status(&fail, MS_STATUS_CLOSED);
    }
  }
  return ms_fail_finish(&fail, err);
}
uint8_t msstd_fs_file_seek(MsObj *h, int64_t off, int64_t org, int64_t *out, MsString *err) {
  MsStream *s = stream_of(h);
  MsFail fail = ms_fail_new();
  if (stream_admit(s, MS_ACCESS_ANY, &fail)) {
    if (org < 0 || org > 2 || (off < 0 && org == 0))
      ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
    else if (!stream_tracked(s))
      ms_fail_uv(&fail, UV_ESPIPE, "seek", ms_string_span(&s->name));
    else {
      int64_t base = org == 1 ? atomic_load(&s->file->at) : 0;
      uv_stat_t st;
      const int code = org == 2 ? ms_fs_fstat(s->fd, &st) : 0;
      if (org == 2) base = (int64_t)st.st_size;
      if (code != 0)
        ms_fail_uv(&fail, code, "seek", ms_string_span(&s->name));
      else if ((off > 0 && base > INT64_MAX - off) || base + off < 0)
        ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
      else {
        *out = base + off;
        atomic_store(&s->file->at, *out);
      }
    }
  }
  return ms_fail_finish(&fail, err);
}
uint8_t msstd_fs_file_stat_raw(MsObj *h, MsFsStatRaw *out, MsString *err) {
  MsStream *s = stream_of(h);
  MsFail fail = ms_fail_new();
  if (stream_admit(s, MS_ACCESS_ANY, &fail)) {
    uv_stat_t st;
    const int code = ms_fs_fstat(s->fd, &st);
    if (code != 0)
      ms_fail_uv(&fail, code, "stat", ms_string_span(&s->name));
    else
      fill_stat_raw(out, &st);
  }
  return ms_fail_finish(&fail, err);
}
uint64_t ms_fs_file_name_text(const MsObj *h, uint8_t *buf, uint64_t cap) {
  return ms_string_copy_out(&((const MsStream *)(const void *)h)->name, buf, cap);
}
uint8_t msstd_fs_file_op(MsObj *h, int64_t op, int64_t a, int64_t b, int64_t *out, MsString *err) {
  if (op == 7) return msstd_fs_file_seek(h, a, b, out, err); /* FILE_OP_SEEK in internal/fs/fs.ms */
  MsStream *s = stream_of(h);
  MsFail fail = ms_fail_new();
  *out = 0;
  if (stream_admit(s, op == 0 ? MS_ACCESS_WRITE : MS_ACCESS_ANY, &fail)) {
    uv_fs_t r;
    int code = 0;
    const char *name = "file";
    bool bad = false, taken = false;
    switch (op) {
      case 0:
        name = "truncate";
        bad = a < 0;
        if (!bad) code = uv_done(&r, uv_fs_ftruncate(NULL, &r, s->fd, a, NULL));
        break;
      case 1:
        name = "sync";
        code = uv_done(&r, uv_fs_fsync(NULL, &r, s->fd, NULL));
        break;
      case 2:
        name = "sync";
        code = uv_done(&r, uv_fs_fdatasync(NULL, &r, s->fd, NULL));
        break;
      case 3:
        name = "lock";
        code = ms_sys_fs_try_lock(s->fd, a != 0, &taken);
        if (code == 0) *out = taken ? 1 : 0;
        break;
      case 4:
        name = "unlock";
        code = ms_sys_fs_unlock(s->fd);
        break;
      case 5:
        name = "chmod";
        bad = a < 0 || a > MAX_PERM;
        if (!bad) code = uv_done(&r, uv_fs_fchmod(NULL, &r, s->fd, (int)a, NULL));
        break;
      case 6:
        name = "chown";
        bad = a < -1 || b < -1 || a > MAX_OWNER || b > MAX_OWNER;
        if (!bad) code = uv_done(&r, uv_fs_fchown(NULL, &r, s->fd, (uv_uid_t)a, (uv_gid_t)b, NULL));
        break;
      default: bad = true; break;
    }
    if (bad)
      ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
    else if (code != 0)
      ms_fail_uv(&fail, code, name, ms_string_span(&s->name));
  }
  return ms_fail_finish(&fail, err);
}
uint8_t msstd_fs_file_set_times(MsObj *h, const MsFsTimestamp *acc, const MsFsTimestamp *mod, MsString *err) {
  MsStream *s = stream_of(h);
  MsFail fail = ms_fail_new();
  if (stream_admit(s, MS_ACCESS_ANY, &fail)) {
    const int code = ms_sys_fs_set_times_fd(s->fd, acc->seconds, acc->nanos, mod->seconds, mod->nanos);
    if (code != 0) ms_fail_uv(&fail, code, "chtimes", ms_string_span(&s->name));
  }
  return ms_fail_finish(&fail, err);
}
uint8_t msstd_io_stdout_status(uint8_t flush, MsString *err) {
  MsFail fail = ms_fail_new();
  if (flush != 0) ms_stdout_flush();
  const int32_t code = ms_stdout_error();
  if (code != 0) ms_fail_text(&fail, strerror(code));
  return ms_fail_finish(&fail, err);
}
