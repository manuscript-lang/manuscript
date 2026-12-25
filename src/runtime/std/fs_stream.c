/* @std/fs file handles and @std/io descriptor streams on libuv. */
#define _POSIX_C_SOURCE 200809L
#include "abi/abi.h"
#include "runtime/std/fs_shared.h"
#include "runtime/sys/fs.h"

/* ---- MsStream and FileHandle natives ---- */
typedef struct MsOpenFile {
  _Atomic int64_t references, at;
  bool tracked;
} MsOpenFile;
typedef struct MsStream {
  uv_file fd;
  bool owned, closed, waitable, no_read, no_write, append;
  MsString name;
  MsOpenFile *file;
} MsStream;
typedef enum MsAccess { MS_ACCESS_ANY = 0, MS_ACCESS_READ = 1, MS_ACCESS_WRITE = 2 } MsAccess;
static MsStream *stream_of(void *h) { return (MsStream *)h; }
static bool stream_tracked(const MsStream *s) { return s->file != NULL && s->file->tracked; }
static int64_t stream_offset(const MsStream *s) { return stream_tracked(s) ? atomic_load(&s->file->at) : -1; }
static void stream_advance(const MsStream *s, int64_t off, int64_t count, bool wr) {
  if (!stream_tracked(s)) return;
  int64_t end = off + count;
  uv_stat_t st;
  if (wr && s->append && ms_fs_fstat(s->fd, &st) == 0) end = (int64_t)st.st_size;
  atomic_store(&s->file->at, end);
}
static uint8_t stream_close(MsStream *s, MsErr *err) {
  if (s == NULL || s->closed) return ms_std_status(MS_STATUS_OK, err);
  s->closed = true;
  if (!s->owned) return ms_std_status(MS_STATUS_OK, err);
  if (s->file != NULL) {
    MsOpenFile *const f = s->file;
    s->file = NULL;
    if (atomic_fetch_sub(&f->references, 1) != 1) return ms_std_status(MS_STATUS_OK, err);
    ms_free(f);
  }
  const int code = ms_file_close_fd(s->fd);
  return code != 0 ? ms_std_uv_text(code, "close", ms_string_span(&s->name), err) : ms_std_status(MS_STATUS_OK, err);
}
void ms_fs_file_free(void *obj) {
  if (obj == NULL) return;
  MsStream *s = (MsStream *)obj;
  MsErr ig = {0};
  (void)stream_close(s, &ig);
  ms_err_release(&ig);
  ms_string_release(&s->name);
  ms_free(s);
}
static uint8_t stream_admit(const MsStream *s, MsAccess acc, MsErr *err) {
  if (s == NULL || s->closed) return ms_std_status(MS_STATUS_CLOSED, err);
  if (ms_std_cancelled()) return ms_std_text("cancelled", err);
  if ((acc == MS_ACCESS_READ && s->no_read) || (acc == MS_ACCESS_WRITE && s->no_write))
    return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  return ms_std_status(MS_STATUS_OK, err);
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
static uint8_t run_wait_fd(const MsStream *s, bool wr, MsErr *err) {
  if (!s->waitable) {
    while (!wr && !ms_pool_on_thread() && ms_sys_fs_read_ready(s->fd) == 0) {
      const uint32_t r = ms_task_sleep(READY_POLL_NS);
      if ((r & MS_WAIT_CANCELLED) != 0) return ms_std_text("cancelled", err);
      if (ms_task_read_limit_passed()) return ms_std_status(MS_STATUS_TIMED_OUT, err);
    }
    if (ms_std_cancelled()) return ms_std_text("cancelled", err);
    return ms_task_read_limit_passed() ? ms_std_status(MS_STATUS_TIMED_OUT, err) : MS_STATUS_OK;
  }
  const uint32_t r = ms_task_wait_fd(s->fd, wr ? MS_WAIT_WRITE : MS_WAIT_READ, -1);
  if ((r & MS_WAIT_CANCELLED) != 0) return ms_std_text("cancelled", err);
  if ((r & MS_WAIT_TIMEOUT) != 0 || ms_task_read_limit_passed()) return ms_std_status(MS_STATUS_TIMED_OUT, err);
  return MS_STATUS_OK;
}
static uint8_t stream_xfer(const MsStream *s, IoJob *j, const char *op, bool text_err, size_t *done, MsErr *err) {
  j->fd = s->fd;
  do {
    j->res = 0;
    j->err = 0;
    if (!j->loop_fill) {
      const uint8_t wst = run_wait_fd(s, j->write, err);
      if (wst != MS_STATUS_OK) return wst;
    }
    if (!s->waitable && !ms_pool_on_thread()) {
      if (ms_pool_run_shielded(io_job_fn, j) != MS_POOL_DONE) return ms_std_text("cancelled", err);
    } else
      io_job_fn(j);
  } while (!j->loop_fill && j->res == UV_EAGAIN);
  if (j->res < 0 || j->err != 0) {
    const int c = j->err != 0 ? j->err : (int)j->res;
    return text_err ? ms_std_uv_text(c, op, ms_string_span(&s->name), err)
                    : ms_std_uv(c, op, ms_string_span(&s->name), err);
  }
  *done = j->done;
  return MS_STATUS_OK;
}
uint8_t msstd_fs_open(const MsBytes *path, int64_t mode_code, int64_t mode, void **out, MsErr *err) {
  *out = NULL;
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
    j.status = MS_STATUS_INVALID_INPUT;
  else {
    j.op = J_OPEN;
    j.a = fl[mode_code];
    j.b = mode;
    ms_fs_run(&j, ms_fs_path_job);
  }
  if (j.found && j.status == MS_STATUS_OK) {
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
    *s = (MsStream){.fd = j.fd,
                    .owned = true,
                    .waitable = ms_sys_fs_waitable(j.fd),
                    .no_read = acc == UV_FS_O_WRONLY,
                    .no_write = acc == 0,
                    .append = (fl[mode_code] & UV_FS_O_APPEND) != 0,
                    .name = ms_string_from_span(name),
                    .file = f};
    *out = s;
    j.fd = -1;
    ms_strbuild_free(&safe);
  }
  return ms_fs_finish(&j, j.path, err);
}
uint8_t msstd_fs_file_clone(void *h, void **out, MsErr *err) {
  *out = NULL;
  const MsStream *s = (const MsStream *)h;
  if (s == NULL || s->closed) return ms_std_status(MS_STATUS_CLOSED, err);
  if (s->file == NULL) return ms_std_status(MS_STATUS_UNSUPPORTED, err);
  MsStream *c = ms_alloc_zeroed(sizeof *c);
  *c = *s;
  c->name = ms_string_clone(&s->name);
  atomic_fetch_add(&c->file->references, 1);
  *out = c;
  return ms_std_status(MS_STATUS_OK, err);
}
static void clone_job(void *d) {
  FsJob *j = d;
  j->a = ms_sys_fs_clone_file((int)j->a, (int)j->b);
}
uint8_t msstd_fs_file_clone_into(void *output, void *input, MsErr *err) {
  MsStream *out_s = stream_of(output), *in_s = stream_of(input);
  uint8_t st = stream_admit(out_s, MS_ACCESS_WRITE, err);
  if (st != MS_STATUS_OK) return st;
  st = stream_admit(in_s, MS_ACCESS_READ, err);
  if (st != MS_STATUS_OK) return st;
  FsJob j = fs_job(ms_string_span(&out_s->name));
  j.a = out_s->fd;
  j.b = in_s->fd;
  ms_fs_run(&j, clone_job);
  if (j.status != MS_STATUS_OK) return ms_fs_finish(&j, ms_span_of(NULL, 0), err);
  const int rc = (int)j.a;
  ms_fs_job_free(&j);
  return rc != 0 ? ms_std_uv(rc, "ioctl", ms_string_span(&out_s->name), err) : ms_std_status(MS_STATUS_OK, err);
}
/* Reads up to `cap` bytes into `out`: `off` is used when `pos` is set (else the stream's offset);
 * `eof` makes zero bytes the status NONE (end of the stream). */
uint8_t ms_io_read(void *h, int64_t off, uint8_t pos, uint8_t eof, uint64_t cap, MsBytes *out, MsErr *err) {
  MsStream *s = stream_of(h);
  *out = (MsBytes){0};
  uint8_t st = stream_admit(s, MS_ACCESS_READ, err);
  if (st != MS_STATUS_OK) return st;
  if ((pos != 0 && off < 0) || (eof != 0 && cap == 0)) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  if (cap == 0) return MS_STATUS_OK;
  const bool loop_fill = eof == 0 && (pos != 0 || !s->waitable);
  const int64_t start = pos != 0 ? off : stream_offset(s);
  const size_t step_cap = cap < (uint64_t)STREAM_CHUNK ? (size_t)cap : (size_t)STREAM_CHUNK;
  if (!loop_fill) {
    uint8_t *buf = ms_alloc(step_cap);
    IoJob j = {.at = start, .buf = buf, .len = step_cap, .loop_fill = false};
    size_t n = 0;
    st = stream_xfer(s, &j, "read", eof != 0, &n, err);
    if (st != MS_STATUS_OK) {
      ms_free(buf);
      return st;
    }
    if (pos == 0) stream_advance(s, start, (int64_t)n, false);
    if (n == 0) {
      ms_free(buf);
      return eof != 0 ? ms_std_status(MS_STATUS_NONE, err) : MS_STATUS_OK;
    }
    *out = (MsBytes){.ptr = buf, .len = n, .cap = step_cap};
    return MS_STATUS_OK;
  }
  size_t bcap = step_cap, total = 0;
  uint8_t *buf = ms_alloc(bcap);
  while ((uint64_t)total < cap) {
    const uint64_t rem = cap - (uint64_t)total;
    const size_t want = rem < (uint64_t)STREAM_CHUNK ? (size_t)rem : (size_t)STREAM_CHUNK;
    if (total + want > bcap) {
      size_t ncap = bcap * 2;
      if (ncap < total + want) ncap = total + want;
      if ((uint64_t)ncap > cap) ncap = (size_t)cap;
      buf = ms_realloc(buf, ncap);
      bcap = ncap;
    }
    IoJob j = {.at = start >= 0 ? start + (int64_t)total : -1, .buf = buf + total, .len = want, .loop_fill = true};
    size_t n = 0;
    st = stream_xfer(s, &j, "read", false, &n, err);
    if (st != MS_STATUS_OK) {
      ms_free(buf);
      return st;
    }
    total += n;
    if (n < want) break;
  }
  if (pos == 0) stream_advance(s, start, (int64_t)total, false);
  if (total == 0) {
    ms_free(buf);
    return MS_STATUS_OK;
  }
  *out = (MsBytes){.ptr = buf, .len = total, .cap = bcap};
  return MS_STATUS_OK;
}
uint8_t msstd_fs_file_write(void *h, int64_t offset, const MsBytes *data, uint8_t positioned, MsErr *err) {
  MsStream *s = stream_of(h);
  const bool pos = positioned != 0;
  uint8_t st = stream_admit(s, MS_ACCESS_WRITE, err);
  if (st != MS_STATUS_OK) return st;
  if (pos && (offset < 0 || s->append)) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  if (data->len == 0) return MS_STATUS_OK;
  if (!pos && s->waitable) {
#ifdef PIPE_BUF
    const size_t max_step = PIPE_BUF < STREAM_CHUNK ? (size_t)PIPE_BUF : STREAM_CHUNK;
#else
    const size_t max_step = 512u;
#endif
    for (size_t done = 0; done < data->len;) {
      const size_t step = data->len - done < max_step ? data->len - done : max_step;
      const int64_t off = stream_offset(s);
      IoJob j = {.at = s->append ? -1 : off, .data = data->ptr + done, .len = step, .write = true};
      size_t n = 0;
      st = stream_xfer(s, &j, "write", false, &n, err);
      if (st != MS_STATUS_OK) return st;
      if (n == 0) return ms_std_uv(UV_EIO, "write", ms_string_span(&s->name), err);
      stream_advance(s, off, (int64_t)n, true);
      done += n;
    }
    return MS_STATUS_OK;
  }
  const int64_t start = pos ? offset : stream_offset(s);
  IoJob j = {
      .at = (!pos && s->append) ? -1 : start, .data = data->ptr, .len = data->len, .write = true, .loop_fill = true};
  size_t n = 0;
  st = stream_xfer(s, &j, "write", false, &n, err);
  if (st == MS_STATUS_OK && !pos) stream_advance(s, start, s->append ? 0 : (int64_t)n, true);
  return st;
}
uint8_t msstd_io_close(void *h, MsErr *err) { return stream_close(stream_of(h), err); }

typedef struct ReadFileJob {
  uv_file fd;
  int64_t at, max;
  MsBytes data;
  uint8_t status;
  MsErr err;
} ReadFileJob;
static void read_file_job(void *d) {
  ReadFileJob *j = d;
  uv_stat_t st;
  const bool have = ms_fs_fstat(j->fd, &st) == 0;
  j->status = ms_fs_read_limited(j->fd, j->max, false, have ? &st : NULL, j->at < 0 ? NULL : &j->at, &j->data, &j->err);
}
uint8_t ms_fs_file_read_whole(void *h, uint8_t has_max, uint64_t max, MsBytes *out, MsErr *err) {
  MsBytes data = {0};
  *out = (MsBytes){0};
  MsStream *s = stream_of(h);
  int64_t lim = 0;
  if (!ms_fs_limit(has_max, max, &lim)) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  uint8_t st = stream_admit(s, MS_ACCESS_READ, err);
  if (st != MS_STATUS_OK) return st;
  if (!s->waitable) {
    ReadFileJob j = {.fd = s->fd, .at = stream_offset(s), .max = lim};
    if (ms_pool_on_thread())
      read_file_job(&j);
    else if (ms_pool_run_shielded(read_file_job, &j) != MS_POOL_DONE) {
      ms_err_release(&j.err);
      j.status = ms_std_text("cancelled", &j.err);
    }
    if (j.at >= 0 && s->file != NULL) atomic_store(&s->file->at, j.at);
    if (j.status != MS_STATUS_OK) {
      ms_bytes_free(&j.data);
      *err = j.err;
      if (ms_std_cancelled()) {
        ms_err_release(err);
        return MS_STATUS_CANCELLED;
      }
      return j.status;
    }
    data = j.data;
  } else {
    uv_stat_t stat;
    const bool have = ms_fs_fstat(s->fd, &stat) == 0;
    int64_t at = stream_offset(s);
    st = ms_fs_read_limited(s->fd, lim, true, have ? &stat : NULL, at < 0 ? NULL : &at, &data, err);
    if (at >= 0 && s->file != NULL) atomic_store(&s->file->at, at);
    if (st != MS_STATUS_OK) return st;
  }
  if (s->closed) {
    ms_bytes_free(&data);
    return ms_std_status(MS_STATUS_CLOSED, err);
  }
  *out = data;
  return MS_STATUS_OK;
}
static uint8_t msstd_fs_file_seek(void *h, int64_t off, int64_t org, int64_t *out, MsErr *err) {
  MsStream *s = stream_of(h);
  const uint8_t st = stream_admit(s, MS_ACCESS_ANY, err);
  if (st != MS_STATUS_OK) return st;
  if (org < 0 || org > 2 || (off < 0 && org == 0)) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  if (!stream_tracked(s)) return ms_std_uv(UV_ESPIPE, "seek", ms_string_span(&s->name), err);
  int64_t base = org == 1 ? atomic_load(&s->file->at) : 0;
  uv_stat_t stat;
  const int code = org == 2 ? ms_fs_fstat(s->fd, &stat) : 0;
  if (org == 2) base = (int64_t)stat.st_size;
  if (code != 0) return ms_std_uv(code, "seek", ms_string_span(&s->name), err);
  if ((off > 0 && base > INT64_MAX - off) || base + off < 0) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  *out = base + off;
  atomic_store(&s->file->at, *out);
  return MS_STATUS_OK;
}
uint8_t msstd_fs_file_stat_raw(void *h, MsFsStatRaw *out, MsErr *err) {
  MsStream *s = stream_of(h);
  const uint8_t st = stream_admit(s, MS_ACCESS_ANY, err);
  if (st != MS_STATUS_OK) return st;
  uv_stat_t stat;
  const int code = ms_fs_fstat(s->fd, &stat);
  if (code != 0) return ms_std_uv(code, "stat", ms_string_span(&s->name), err);
  fill_stat_raw(out, &stat);
  return MS_STATUS_OK;
}
void ms_fs_file_name_text(void *h, MsBytes *out) {
  *out = h == NULL ? (MsBytes){0} : ms_bytes_from_span(ms_string_span(&((const MsStream *)h)->name));
}
uint8_t msstd_fs_file_op(void *h, int64_t op, int64_t a, int64_t b, int64_t *out, MsErr *err) {
  if (op == FILE_OP_SEEK) return msstd_fs_file_seek(h, a, b, out, err);
  MsStream *s = stream_of(h);
  *out = 0;
  const uint8_t st = stream_admit(s, op == FILE_OP_TRUNCATE ? MS_ACCESS_WRITE : MS_ACCESS_ANY, err);
  if (st != MS_STATUS_OK) return st;
  uv_fs_t r;
  int code = 0;
  const char *name = "file";
  bool bad = false, taken = false;
  switch (op) {
    case FILE_OP_TRUNCATE:
      name = "truncate";
      bad = a < 0;
      if (!bad) code = uv_done(&r, uv_fs_ftruncate(NULL, &r, s->fd, a, NULL));
      break;
    case FILE_OP_SYNC:
      name = "sync";
      code = uv_done(&r, uv_fs_fsync(NULL, &r, s->fd, NULL));
      break;
    case FILE_OP_DATA_SYNC:
      name = "sync";
      code = uv_done(&r, uv_fs_fdatasync(NULL, &r, s->fd, NULL));
      break;
    case FILE_OP_TRY_LOCK:
      name = "lock";
      code = ms_sys_fs_try_lock(s->fd, a != 0, &taken);
      if (code == 0) *out = taken ? 1 : 0;
      break;
    case FILE_OP_UNLOCK:
      name = "unlock";
      code = ms_sys_fs_unlock(s->fd);
      break;
    case FILE_OP_CHMOD:
      name = "chmod";
      bad = a < 0 || a > MAX_PERM;
      if (!bad) code = uv_done(&r, uv_fs_fchmod(NULL, &r, s->fd, (int)a, NULL));
      break;
    case FILE_OP_CHOWN:
      name = "chown";
      bad = a < -1 || b < -1 || a > MAX_OWNER || b > MAX_OWNER;
      if (!bad) code = uv_done(&r, uv_fs_fchown(NULL, &r, s->fd, (uv_uid_t)a, (uv_gid_t)b, NULL));
      break;
    default: bad = true; break;
  }
  if (bad) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  return ms_std_uv(code, name, ms_string_span(&s->name), err);
}
uint8_t msstd_fs_file_set_times(void *h, const MsFsTimestamp *acc, const MsFsTimestamp *mod, MsErr *err) {
  MsStream *s = stream_of(h);
  const uint8_t st = stream_admit(s, MS_ACCESS_ANY, err);
  if (st != MS_STATUS_OK) return st;
  const int code = ms_sys_fs_set_times_fd(s->fd, acc->seconds, acc->nanos, mod->seconds, mod->nanos);
  return ms_std_uv(code, "chtimes", ms_string_span(&s->name), err);
}
static uint8_t stdout_status(MsErr *err) {
  const int32_t code = ms_stdout_error();
  return code != 0 ? ms_std_text(strerror(code), err) : ms_std_status(MS_STATUS_OK, err);
}
uint8_t msstd_io_write_bytes_stdout(const MsList *bytes, MsErr *err) {
  ms_stdout_write(ms_span_of(bytes->ptr, bytes->len));
  return stdout_status(err);
}
uint8_t msstd_io_flush_stdout(MsErr *err) {
  ms_stdout_flush();
  return stdout_status(err);
}
uint8_t msstd_io_redirect_null(int64_t which, MsErr *err) {
  ms_stdout_flush();
  return ms_std_uv(ms_sys_fs_redirect_null((int)which), "redirect", ms_span_of_text("standard stream"), err);
}
