/* runtime/std/streams.c: generation-tagged descriptor stream table over libuv + poller. */
#define _POSIX_C_SOURCE 200809L

#include "runtime/std/streams.h"

#include <uv.h>

#include "base/alloc.h"
#include "base/file.h"
#include "base/strbuild.h"
#include "runtime/core/fault.h"
#include "runtime/core/promise.h"
#include "runtime/core/release.h"
#include "runtime/core/task.h"
#include "runtime/sys/sys.h"

enum { READ_CHUNK = 64 * 1024, FILE_CHUNK_MAX = 64 * 1024 * 1024, AUTO_DRAIN = 64 * 1024, FIRST_ENTRIES = 8 };

typedef struct {
  uint32_t gen;
  bool live, regular, nonblocking;
  uv_file fd;
  int64_t flags;
  uint8_t *out;
  size_t out_len, out_start, out_cap, file_left;
  MsPromise reading;
  MsString error;
} Entry;

static struct {
  uv_once_t once;
  uv_mutex_t lock;
  Entry *items;
  size_t count, cap;
} tbl = {.once = UV_ONCE_INIT};

static void init_lock(void) { (void)uv_mutex_init(&tbl.lock); }

static Entry *lock_entry(int64_t id) {
  uv_once(&tbl.once, init_lock);
  uv_mutex_lock(&tbl.lock);
  const int64_t pos = (id & 0xffffffff) - 1;
  if (pos >= 0 && (size_t)pos < tbl.count) {
    Entry *e = &tbl.items[pos];
    if (e->live && (int64_t)e->gen == id >> 32) return e;
  }
  uv_mutex_unlock(&tbl.lock);
  return NULL;
}

static void unlock_entry(void) { uv_mutex_unlock(&tbl.lock); }
static void reset_out(Entry *e) { e->out_len = e->out_start = 0; }
static void set_err(Entry *e, MsString msg) { ms_string_release(&e->error); e->error = msg; }

static void fail_op(Entry *e, const char *what, int code) {
  MsStrBuild b = ms_strbuild_new();
  ms_strbuild_append_text(&b, what);
  ms_strbuild_append_text(&b, ": ");
  ms_strbuild_append_text(&b, code != 0 ? uv_strerror(code) : "accepted no bytes");
  set_err(e, ms_strbuild_finish(&b));
}

static int64_t raw_xfer(const Entry *e, uint8_t *dst, const uint8_t *src, size_t len) {
  const unsigned n = len > (size_t)INT32_MAX ? (unsigned)INT32_MAX : (unsigned)len;
  const uv_buf_t buf = uv_buf_init(dst != NULL ? (char *)dst : (char *)(uintptr_t)src, n);
  int64_t r = 0;
  do {
    uv_fs_t req;
    r = dst != NULL ? uv_fs_read(NULL, &req, e->fd, &buf, 1, -1, NULL)
                    : uv_fs_write(NULL, &req, e->fd, &buf, 1, -1, NULL);
    uv_fs_req_cleanup(&req);
  } while (r == UV_EINTR);
  return r;
}

typedef struct { uint8_t kind; MsList data; } Step; /* 0=data, 1=end, 2=blocked, 3=failed */

static Step try_read(Entry *e) {
  Step s = {.kind = 2};
  if (!e->regular && !e->nonblocking && !ms_sys_fd_readable_now(e->fd)) return s;
  const bool whole = e->file_left > READ_CHUNK && ms_task_reads_whole();
  const size_t cap = !whole ? READ_CHUNK : (e->file_left < FILE_CHUNK_MAX ? e->file_left : FILE_CHUNK_MAX);
  uint8_t *blk = ms_alloc(cap);
  const int64_t r = raw_xfer(e, blk, NULL, cap);
  if (r > 0) {
    const size_t n = (size_t)r;
    if (n < cap / 2) { uint8_t *sm = ms_alloc(n); __builtin_memcpy(sm, blk, n); ms_free(blk); blk = sm; }
    s = (Step){.kind = 0, .data = {.ptr = blk, .len = n, .cap = n < cap / 2 ? n : cap}};
    e->file_left = n < e->file_left ? e->file_left - n : 0;
    return s;
  }
  ms_free(blk);
  if (r == 0) s.kind = 1;
  else if (r != UV_EAGAIN) { fail_op(e, "read", (int)r); s.kind = 3; }
  return s;
}

static void finish_step(MsPromise id, const Step *s) {
  if (s->kind != 0) { ms_promise_io_done(id); return; }
  MsList *blk = ms_alloc(sizeof *blk);
  *blk = s->data;
  ms_promise_io_done_block(id, blk, &ms_desc_bytes, 0);
}

static bool drain(Entry *e) {
  while (e->out_start < e->out_len) {
    const int64_t r = raw_xfer(e, NULL, e->out + e->out_start, e->out_len - e->out_start);
    if (r == UV_EAGAIN) return false;
    if (r <= 0) { fail_op(e, "write", r < 0 ? (int)r : 0); reset_out(e); return true; }
    e->out_start += (size_t)r;
  }
  reset_out(e);
  return true;
}

int64_t msrt_streams_open(int64_t fd, int64_t flags) {
  const bool nb = (flags & MS_STREAMS_NONBLOCK) != 0 && ms_sys_fd_set_nonblocking((int)fd, true);
  uv_once(&tbl.once, init_lock);
  uv_mutex_lock(&tbl.lock);
  size_t slot = 0;
  while (slot < tbl.count && (tbl.items[slot].live || tbl.items[slot].gen >= (uint32_t)INT32_MAX)) slot++;
  if (slot == tbl.count) {
    if (tbl.count == tbl.cap) {
      if (tbl.cap == 0) ms_release_at_exit(ms_streams_release_all);
      tbl.cap = tbl.cap == 0 ? FIRST_ENTRIES : tbl.cap * 2;
      tbl.items = ms_realloc(tbl.items, tbl.cap * sizeof(Entry));
    }
    tbl.items[tbl.count++] = (Entry){.error = ms_string_empty()};
  }
  Entry *e = &tbl.items[slot];
  e->gen++; e->live = true; e->fd = (uv_file)fd; e->flags = flags; e->reading = 0;
  e->regular = false; e->nonblocking = nb; e->file_left = 0;
  reset_out(e);
  if ((flags & MS_STREAMS_READS) != 0) {
    uv_fs_t r;
    if (uv_fs_fstat(NULL, &r, (uv_file)fd, NULL) == 0 && (r.statbuf.st_mode & S_IFMT) == S_IFREG) {
      e->regular = true;
      e->file_left = (size_t)r.statbuf.st_size;
    }
    uv_fs_req_cleanup(&r);
  }
  set_err(e, ms_string_empty());
  const int64_t id = (int64_t)e->gen << 32 | (int64_t)(slot + 1);
  unlock_entry();
  return id;
}

static bool read_retry(MsPromise id, uintptr_t stream, uint32_t bits) {
  Entry *e = lock_entry((int64_t)stream);
  if ((bits & MS_WAIT_CANCELLED) != 0) { if (e != NULL) { e->reading = 0; unlock_entry(); } return true; }
  if (e == NULL) { ms_promise_io_done(id); return true; }
  const Step s = try_read(e);
  if (s.kind != 2) e->reading = 0;
  unlock_entry();
  if (s.kind == 2) return false;
  finish_step(id, &s);
  return true;
}

int64_t msrt_streams_read(int64_t stream) {
  const MsPromise id = ms_promise_new();
  Entry *e = lock_entry(stream);
  if (e == NULL) { ms_promise_io_done(id); return id; }
  if ((e->flags & MS_STREAMS_READS) == 0) {
    set_err(e, ms_string_from_span(ms_span_of_text("read: the stream is not readable")));
    unlock_entry(); ms_promise_io_done(id); return id;
  }
  if (e->reading != 0) {
    unlock_entry(); ms_fault_post_text(MS_FAULT_KIND_FAULT, "stream: a read is already waiting"); ms_promise_io_done(id); return id;
  }
  set_err(e, ms_string_empty());
  const Step s = try_read(e);
  if (s.kind == 2) e->reading = id;
  const int fd = e->fd;
  unlock_entry();
  if (s.kind != 2) finish_step(id, &s);
  else if (!ms_promise_io_on_ready(id, fd, MS_WAIT_READ, -1, read_retry, (uintptr_t)stream)) {
    Entry *w = lock_entry(stream); if (w != NULL) { w->reading = 0; unlock_entry(); }
    ms_promise_io_done(id);
  }
  return id;
}

int64_t msrt_streams_write(int64_t stream, const MsList *data) {
  Entry *e = lock_entry(stream);
  if (e == NULL) return 1;
  if ((e->flags & MS_STREAMS_WRITES) == 0 || !ms_string_is_empty(&e->error)) {
    const int64_t r = (e->flags & MS_STREAMS_WRITES) == 0 ? 1 : 0;
    unlock_entry(); return r;
  }
  if (e->out_start > 0 && (e->out_start >= AUTO_DRAIN || e->out_len + data->len > e->out_cap)) {
    const size_t rem = e->out_len - e->out_start;
    if (rem > 0) __builtin_memmove(e->out, e->out + e->out_start, rem);
    e->out_len = rem; e->out_start = 0;
  }
  size_t need = 0, cap = e->out_cap == 0 ? READ_CHUNK : e->out_cap;
  while (ms_size_add(e->out_len, data->len, &need) && cap < need && cap <= SIZE_MAX / 2) cap *= 2;
  if (!ms_size_add(e->out_len, data->len, &need) || cap < need) {
    unlock_entry(); ms_fault_post_text(MS_FAULT_KIND_FAULT, "stream: write buffer limit exceeded"); return 0;
  }
  if (need > e->out_cap) { e->out = ms_realloc(e->out, cap); e->out_cap = cap; }
  if (data->len > 0) __builtin_memcpy(e->out + e->out_len, data->ptr, data->len);
  e->out_len = need;
  if (e->out_len - e->out_start >= AUTO_DRAIN) (void)drain(e);
  unlock_entry();
  return 0;
}

static bool write_retry(MsPromise id, uintptr_t stream, uint32_t bits) {
  if ((bits & MS_WAIT_CANCELLED) != 0) return true;
  Entry *e = lock_entry((int64_t)stream);
  const bool done = e == NULL || drain(e);
  if (e != NULL) unlock_entry();
  if (done) ms_promise_io_done_unit(id);
  return done;
}

int64_t msrt_streams_flush(int64_t stream) {
  const MsPromise id = ms_promise_new();
  Entry *e = lock_entry(stream);
  bool done = true; int fd = -1;
  if (e != NULL) { done = drain(e); fd = e->fd; unlock_entry(); }
  if (done || !ms_promise_io_on_ready(id, fd, MS_WAIT_WRITE, -1, write_retry, (uintptr_t)stream)) ms_promise_io_done_unit(id);
  return id;
}

int64_t msrt_streams_buffered(int64_t stream) {
  Entry *e = lock_entry(stream);
  if (e == NULL) return 0;
  const int64_t n = (int64_t)(e->out_len - e->out_start);
  unlock_entry();
  return n;
}

void msrt_streams_error(int64_t stream, MsString *out) {
  Entry *e = lock_entry(stream);
  if (e == NULL) { *out = ms_string_empty(); return; }
  *out = ms_string_clone(&e->error);
  unlock_entry();
}

void msrt_streams_close(int64_t stream) {
  Entry *e = lock_entry(stream);
  if (e == NULL) return;
  if ((e->flags & MS_STREAMS_WRITES) != 0) (void)drain(e);
  if ((e->flags & MS_STREAMS_OWNS) != 0) (void)ms_file_close_fd(e->fd);
  e->live = false; ms_free(e->out); e->out = NULL; e->out_cap = 0;
  reset_out(e); set_err(e, ms_string_empty());
  unlock_entry();
}

void ms_streams_release_all(void) {
  uv_once(&tbl.once, init_lock);
  uv_mutex_lock(&tbl.lock);
  for (size_t i = 0; i < tbl.count; i++) { ms_free(tbl.items[i].out); ms_string_release(&tbl.items[i].error); }
  ms_free(tbl.items); tbl.items = NULL; tbl.count = tbl.cap = 0;
  uv_mutex_unlock(&tbl.lock);
}
