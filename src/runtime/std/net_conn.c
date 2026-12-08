/* runtime/std/net_conn.c: TCP/Unix dial, read, write, shutdown, and edge-triggered direct I/O on ms_net_loop(). */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "base/alloc.h"
#include "base/bytes.h"
#include "runtime/core/isolate.h"
#include "runtime/core/task.h"
#include "runtime/io/reactor.h"
#include "runtime/std/net_rt.h"

enum { READ_DEFAULT = 64 * 1024, CIPHER_BYTES = 16 * 1024 };

/* ---- dial ---- */

typedef struct ConnectOp {
  MsNetOp op;
  char *host, *path;
  char service[8];
  uv_getaddrinfo_t resolve;
  uv_connect_t connect;
  struct addrinfo *found;
  const struct addrinfo *next;
  MsNetFilter *filter;
  MsNetCore *core;
  bool cancelled;
  int last;
} ConnectOp;

static void connect_release(MsNetOp *op) {
  ConnectOp *dial = (ConnectOp *)op;
  if (dial->found != NULL) uv_freeaddrinfo(dial->found);
  if (dial->core != NULL) ms_net_core_close(dial->core);
  ms_net_filter_release(dial->filter);
  ms_free(dial->host);
  ms_free(dial->path);
}

static void next_attempt(ConnectOp *dial);

static void on_connect(uv_connect_t *req, int status) {
  ConnectOp *dial = req->data;
  const int code = dial->cancelled ? UV_ECANCELED : status;
  if (code == 0) { ms_net_core_name(dial->core); ms_net_op_done(&dial->op, 0); return; }
  ms_net_core_discard(dial->core);
  dial->core = NULL;
  dial->last = code;
  if (dial->cancelled || dial->path != NULL) { ms_net_op_done(&dial->op, code); return; }
  next_attempt(dial);
}

static void next_attempt(ConnectOp *dial) {
  while (dial->next != NULL) {
    const struct addrinfo *entry = dial->next;
    dial->next = entry->ai_next;
    if (!ms_net_filter_address_allowed(dial->filter, entry->ai_addr)) { dial->last = UV_EACCES; continue; }
    dial->core = ms_net_core_new(MS_NET_CONNECTION, false);
    int code = uv_tcp_init(ms_net_loop(), &dial->core->h.tcp);
    if (code != 0) { ms_net_core_unref(dial->core); dial->core = NULL; dial->last = code; continue; }
    code = uv_tcp_connect(&dial->connect, &dial->core->h.tcp, entry->ai_addr, on_connect);
    if (code == 0) return;
    dial->last = code;
    ms_net_core_discard(dial->core);
    dial->core = NULL;
  }
  ms_net_op_done(&dial->op, dial->last != 0 ? dial->last : UV_EADDRNOTAVAIL);
}

static void on_resolved(uv_getaddrinfo_t *req, int status, struct addrinfo *found) {
  ConnectOp *dial = req->data;
  dial->found = found; dial->next = found;
  if (status < 0 || dial->cancelled) { ms_net_op_done(&dial->op, dial->cancelled ? UV_ECANCELED : status); return; }
  next_attempt(dial);
}

static void connect_start(MsNetOp *op) {
  ConnectOp *dial = (ConnectOp *)op;
  dial->connect.data = dial->resolve.data = dial;
  if (dial->path != NULL) {
    dial->core = ms_net_core_new(MS_NET_CONNECTION, true);
    const int code = uv_pipe_init(ms_net_loop(), &dial->core->h.pipe, 0);
    if (code != 0) { ms_net_core_unref(dial->core); dial->core = NULL; ms_net_op_done(op, code); return; }
    uv_pipe_connect(&dial->connect, &dial->core->h.pipe, dial->path, on_connect);
    return;
  }
  const struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM};
  const int code = uv_getaddrinfo(ms_net_loop(), &dial->resolve, on_resolved, dial->host, dial->service, &hints);
  if (code != 0) ms_net_op_done(op, code);
}

static void connect_abandon(MsNetOp *op) {
  ConnectOp *dial = (ConnectOp *)op;
  dial->cancelled = true;
  if (dial->core != NULL) ms_net_core_discard(dial->core);
  else if (dial->found == NULL) (void)uv_cancel((uv_req_t *)&dial->resolve);
}

uint8_t ms_net_dial(MsSpan target, int64_t port, MsNetFilter *filter, int64_t timeout_ns, MsObj **out, MsString *err) {
  *err = ms_string_empty();
  if (target.len == 0 || ms_span_has_byte(target, 0) || port > 65535) return MS_STATUS_INVALID_INPUT;
  ConnectOp *dial = ms_net_op_new(sizeof *dial, connect_start, connect_abandon, connect_release);
  char *copy = ms_alloc(target.len + 1);
  memcpy(copy, target.ptr, target.len);
  copy[target.len] = 0;
  if (port < 0) dial->path = copy;
  else {
    dial->filter = ms_net_filter_retain(filter);
    dial->host = copy;
    (void)snprintf(dial->service, sizeof dial->service, "%u", (unsigned)port);
  }
  const MsNetWait wait = ms_net_run(&dial->op, timeout_ns);
  const uint8_t status = ms_net_finish(wait, wait == MS_NET_WAIT_DONE ? dial->op.status : 0, "connect", err);
  if (wait == MS_NET_WAIT_DONE) {
    if (status == MS_STATUS_OK) { *out = ms_net_handle_new(dial->core); dial->core = NULL; }
    ms_net_op_free(&dial->op);
  }
  return status;
}

/* ---- read ---- */

typedef struct ReadOp {
  MsNetOp op;
  MsNetCore *core;
  uint8_t *data, *cipher;
  size_t capacity, length;
} ReadOp;

static void read_release(MsNetOp *op) {
  ReadOp *read = (ReadOp *)op;
  atomic_fetch_sub(&read->core->reads_posted, 1);
  ms_net_core_unref(read->core);
  ms_free(read->data);
  ms_free(read->cipher);
}

static void on_alloc(uv_handle_t *h, size_t suggested, uv_buf_t *buf) {
  ReadOp *read = ((MsNetCore *)(void *)h)->reading;
  (void)suggested;
  *buf = read->cipher != NULL ? uv_buf_init((char *)read->cipher, CIPHER_BYTES)
                              : uv_buf_init((char *)read->data, (unsigned int)read->capacity);
}

static void read_deliver(ReadOp *read) {
  if (atomic_load(&read->op.state) == MS_NET_OP_ABANDONED && read->length > 0) {
    MsNetCore *core = read->core;
    core->stash = ms_realloc(core->stash, core->stash_length + read->length);
    memcpy(core->stash + core->stash_length, read->data, read->length);
    core->stash_length += read->length;
    read->length = 0;
  }
  ms_net_op_done(&read->op, 0);
}

static void tls_read_step(ReadOp *read);

static void on_stream_read(uv_stream_t *stream, ssize_t count, const uv_buf_t *buf) {
  MsNetCore *core = (MsNetCore *)(void *)stream;
  ReadOp *read = core->reading;
  (void)buf;
  if (count == 0 || read == NULL) return;
  core->reading = NULL;
  (void)uv_read_stop(stream);
  if (count == UV_EOF) { core->eof = true; ms_net_op_done(&read->op, 0); return; }
  if (count < 0) { ms_net_op_done(&read->op, (int)count); return; }
  if (core->tls != NULL) {
    ms_net_tls_incoming(core->tls, ms_span_of(read->cipher, (size_t)count));
    tls_read_step(read);
    return;
  }
  read->length = (size_t)count;
  read_deliver(read);
}

static void tls_read_step(ReadOp *read) {
  MsNetCore *core = read->core;
  size_t count = 0;
  switch (ms_net_tls_read(core->tls, read->data, read->capacity, &count)) {
  case MS_NET_TLS_DONE: read->length = count; read_deliver(read); return;
  case MS_NET_TLS_CLOSED: core->eof = true; ms_net_op_done(&read->op, 0); return;
  case MS_NET_TLS_ERROR: ms_net_op_done(&read->op, UV_EPROTO); return;
  case MS_NET_TLS_WANT_IO: break;
  }
  (void)ms_net_cipher_flush(core, NULL, NULL);
  if (read->cipher == NULL) read->cipher = ms_alloc(CIPHER_BYTES);
  core->reading = read;
  const int code = uv_read_start(&core->h.stream, on_alloc, on_stream_read);
  if (code != 0) { core->reading = NULL; ms_net_op_done(&read->op, code); }
}

static void read_start(MsNetOp *op) {
  ReadOp *read = (ReadOp *)op;
  MsNetCore *core = read->core;
  if (atomic_load(&core->closed) || core->broken) { ms_net_op_done(op, MS_NET_CLOSED); return; }
  if (core->stash_length > 0) {
    read->length = core->stash_length < read->capacity ? core->stash_length : read->capacity;
    memcpy(read->data, core->stash, read->length);
    core->stash_length -= read->length;
    memmove(core->stash, core->stash + read->length, core->stash_length);
    ms_net_op_done(op, 0);
  } else if (core->eof) {
    ms_net_op_done(op, 0);
  } else if (core->reading != NULL) {
    ms_net_op_done(op, UV_EBUSY);
  } else if (core->tls != NULL) {
    tls_read_step(read);
  } else {
    core->reading = read;
    const int code = uv_read_start(&core->h.stream, on_alloc, on_stream_read);
    if (code != 0) { core->reading = NULL; ms_net_op_done(op, code); }
  }
}

static void read_abandon(MsNetOp *op) {
  ReadOp *read = (ReadOp *)op;
  if (read->core->reading != read) return;
  read->core->reading = NULL;
  (void)uv_read_stop(&read->core->h.stream);
  ms_net_op_done(op, UV_ECANCELED);
}

void ms_net_core_set_stealable(MsNetCore *core, bool stealable) { atomic_store(&core->stealable, stealable); }

static _Thread_local uint8_t read_scratch[READ_DEFAULT];

bool ms_net_core_steal_read(MsNetCore *core, MsBytes *out) {
  ms_spin_lock(&core->steal_lock);
  ReadOp *read_op = core->open_read;
  if (read_op != NULL && atomic_load(&read_op->op.state) == MS_NET_OP_DONE && read_op->op.status == 0 && read_op->length > 0) {
    core->open_read = NULL;
    ms_spin_unlock(&core->steal_lock);
    *out = (MsBytes){.ptr = read_op->data, .len = read_op->length, .cap = read_op->capacity};
    read_op->data = NULL;
    ms_net_op_free(&read_op->op);
    return true;
  }
#ifndef _WIN32
  if (read_op == NULL && core->edge_task != 0 && !atomic_load(&core->closed) && !atomic_load(&core->broken)) {
    atomic_fetch_add(&core->direct, 1);
    uv_os_fd_t fd = 0;
    ssize_t count = -1;
    if (!atomic_load(&core->closed) && uv_fileno((const uv_handle_t *)&core->h.stream, &fd) == 0)
      count = read((int)fd, read_scratch, sizeof read_scratch);
    atomic_fetch_sub(&core->direct, 1);
    if (count > 0) {
      core->edge_gen++;
      const uint32_t old_isolate = core->edge_isolate;
      const uint64_t old_task = core->edge_task;
      const int old_fd = core->edge_fd;
      core->edge_task = 0;
      core->drained = false;
      ms_spin_unlock(&core->steal_lock);
      *out = ms_bytes_from_span(ms_span_of(read_scratch, (size_t)count));
      ms_task_wake_fd_remote(old_isolate, old_task, old_fd);
      return true;
    }
  }
#endif
  ms_spin_unlock(&core->steal_lock);
  return false;
}

static void append(MsBytes *out, const uint8_t *data, size_t count) {
  __builtin_memcpy(ms_list_extend(out, 1, count), data, count);
}

static ssize_t read_direct(MsNetCore *core, size_t capacity, MsBytes *out) {
  if (core->kind != MS_NET_CONNECTION || core->is_pipe || core->tls != NULL || capacity == 0 ||
      atomic_load(&core->reads_posted) != 0 || ms_isolate_count() < 2)
    return -1;
  atomic_fetch_add(&core->direct, 1);
  ssize_t count = -1;
  uv_os_fd_t fd;
  if (!atomic_load(&core->closed) && !atomic_load(&core->broken) && atomic_load(&core->reads_posted) == 0 &&
      uv_fileno((const uv_handle_t *)&core->h.stream, &fd) == 0) {
    const size_t len = capacity < sizeof read_scratch ? capacity : sizeof read_scratch;
#ifdef _WIN32
    count = recv((SOCKET)fd, (char *)read_scratch, (int)len, 0);
#else
    count = read(fd, read_scratch, len);
#endif
    if (count > 0) append(out, read_scratch, (size_t)count);
    else if (count < 0) count = -1;
  }
  atomic_fetch_sub(&core->direct, 1);
  return count;
}

void ms_net_conn_wake_readers(MsNetCore *core) {
#ifndef _WIN32
  ms_spin_lock(&core->steal_lock);
  const uint32_t iso = core->edge_isolate;
  const uint64_t task = core->edge_task;
  const int fd = core->edge_fd;
  core->edge_task = 0;
  ms_spin_unlock(&core->steal_lock);
  if (task != 0) ms_task_wake_fd_remote(iso, task, fd);
#else
  (void)core;
#endif
}

static bool edge_reads(const MsNetCore *core) {
  return core->kind == MS_NET_CONNECTION && !core->is_pipe && core->tls == NULL && ms_io_edge_supported();
}

#ifndef _WIN32
static bool edge_closed(int fd, uint64_t id, MsString *err, uint8_t *result) {
  ms_io_edge_forget(fd, id);
  *err = ms_string_empty();
  *result = MS_STATUS_CLOSED;
  return true;
}
#endif

static bool read_edge(MsNetCore *core, size_t capacity, int64_t timeout_ns, MsBytes *out, MsString *err, uint8_t *result) {
#ifdef _WIN32
  (void)core; (void)capacity; (void)timeout_ns; (void)out; (void)err; (void)result;
  return false;
#else
  if (capacity == 0 || atomic_load(&core->reads_posted) != 0) return false;
  uv_os_fd_t fd = 0;
  atomic_fetch_add(&core->direct, 1);
  const bool bad_fd = atomic_load(&core->closed) || uv_fileno((const uv_handle_t *)&core->h.stream, &fd) != 0;
  atomic_fetch_sub(&core->direct, 1);
  if (bad_fd) return false;
  const int64_t deadline = ms_sched_deadline_after(timeout_ns);
  const size_t length = capacity < sizeof read_scratch ? capacity : sizeof read_scratch;
  const uint64_t id = core->id, me = ms_task_current();
  const uint32_t self = ms_isolate_self();
  const bool multi_steal = atomic_load_explicit(&core->stealable, memory_order_relaxed) && ms_isolate_count() >= 2;
  bool handled = false;
  MsNetWait ended = MS_NET_WAIT_DONE;
  for (;;) {
    if (atomic_load(&core->closed)) { handled = edge_closed((int)fd, id, err, result); break; }
    if (atomic_load(&core->broken) || atomic_load(&core->reads_posted) != 0) break;
    if (!core->drained || ms_io_edge_ready((int)fd, id, MS_IO_BIT_READ)) {
      if (!ms_io_edge_reset((int)fd, id, MS_IO_BIT_READ)) break;
      atomic_fetch_add(&core->direct, 1);
      if (atomic_load(&core->closed)) {
        atomic_fetch_sub(&core->direct, 1);
        handled = edge_closed((int)fd, id, err, result);
        break;
      }
      const ssize_t count = read((int)fd, read_scratch, length);
      atomic_fetch_sub(&core->direct, 1);
      if (count > 0) {
        core->drained = (size_t)count < length;
        append(out, read_scratch, (size_t)count);
        *err = ms_string_empty();
        *result = MS_STATUS_OK;
        handled = true;
        break;
      }
      if (count == 0) { *err = ms_string_empty(); *result = MS_STATUS_NONE; handled = true; break; }
      if (errno != EAGAIN && errno != EWOULDBLOCK) break;
      core->drained = true;
    }
    ms_spin_lock(&core->steal_lock);
    if (atomic_load(&core->closed)) { ms_spin_unlock(&core->steal_lock); handled = edge_closed((int)fd, id, err, result); break; }
    if (core->edge_task != 0) { ms_spin_unlock(&core->steal_lock); break; }
    const uint32_t my_gen = core->edge_gen;
    core->edge_isolate = self;
    core->edge_task = me;
    core->edge_fd = (int)fd;
    ms_spin_unlock(&core->steal_lock);
    if (multi_steal) atomic_fetch_add(&core->references, 1);
    const uint32_t waited = ms_task_wait_fd_at((int)fd, MS_WAIT_READ | MS_WAIT_EDGE, deadline);
    ms_spin_lock(&core->steal_lock);
    const bool stolen = core->edge_gen != my_gen;
    if (!stolen && core->edge_task == me) core->edge_task = 0;
    ms_spin_unlock(&core->steal_lock);
    if (multi_steal) ms_net_core_unref(core);
    if (stolen) { handled = edge_closed((int)fd, id, err, result); break; }
    if ((waited & MS_WAIT_FAILED) != 0) break;
    if ((waited & (MS_WAIT_TIMEOUT | MS_WAIT_CANCELLED)) != 0) {
      ended = (waited & MS_WAIT_CANCELLED) != 0 ? MS_NET_WAIT_CANCELLED : MS_NET_WAIT_TIMED_OUT;
      handled = true;
      break;
    }
    core->drained = false;
  }
  if (ended != MS_NET_WAIT_DONE) *result = ms_net_finish(ended, 0, "read", err);
  return handled;
#endif
}

static uint8_t net_read(MsNetCore *core, size_t capacity, int64_t timeout_ns, MsBytes *out, MsString *err) {
  uint8_t result = MS_STATUS_OK;
  if (edge_reads(core) && read_edge(core, capacity, timeout_ns, out, err, &result)) return result;
  const ssize_t direct = read_direct(core, capacity, out);
  if (direct >= 0) { *err = ms_string_empty(); return direct == 0 ? MS_STATUS_NONE : MS_STATUS_OK; }
  ReadOp *read = ms_net_op_new(sizeof *read, read_start, read_abandon, read_release);
  atomic_fetch_add(&core->references, 1);
  atomic_fetch_add(&core->reads_posted, 1);
  read->core = core;
  read->capacity = capacity;
  read->data = ms_alloc(capacity);
  const bool registered = atomic_load(&core->stealable);
  if (registered) {
    atomic_fetch_add(&read->op.references, 1);
    ms_spin_lock(&core->steal_lock);
    core->open_read = read;
    ms_spin_unlock(&core->steal_lock);
  }
  const MsNetWait wait = ms_net_run(&read->op, timeout_ns);
  bool stolen = false;
  if (registered) {
    ms_spin_lock(&core->steal_lock);
    stolen = core->open_read != read;
    if (!stolen) core->open_read = NULL;
    ms_spin_unlock(&core->steal_lock);
    if (!stolen) ms_net_op_free(&read->op);
  }
  if (stolen) { ms_net_op_free(&read->op); *err = ms_string_empty(); return MS_STATUS_CLOSED; }
  const uint8_t status = ms_net_finish(wait, wait == MS_NET_WAIT_DONE ? read->op.status : 0, "read", err);
  if (wait != MS_NET_WAIT_DONE) return status;
  if (status == MS_STATUS_OK) {
    if (read->length == 0) { ms_net_op_free(&read->op); return MS_STATUS_NONE; }
    append(out, read->data, read->length);
  }
  ms_net_op_free(&read->op);
  return status;
}

/* ---- write and shutdown ---- */

typedef struct WriteOp {
  MsNetOp op;
  MsNetCore *core;
  uint8_t *data;
  size_t length;
  uv_write_t request;
  uv_shutdown_t shutdown;
  bool shutting;
} WriteOp;

static void write_release(MsNetOp *op) {
  WriteOp *w = (WriteOp *)op;
  atomic_fetch_sub(&w->core->writing, 1);
  ms_net_core_unref(w->core);
  ms_free(w->data);
}
static void on_shutdown(uv_shutdown_t *req, int status) { ms_net_op_done(&((WriteOp *)req->data)->op, status); }
static void on_write(uv_write_t *req, int status) {
  WriteOp *w = req->data;
  if (w->shutting && status == 0) {
    const int code = uv_shutdown(&w->shutdown, &w->core->h.stream, on_shutdown);
    if (code == 0) return;
    status = code;
  }
  ms_net_op_done(&w->op, status);
}
static bool tls_seal(WriteOp *w) {
  MsNetCore *core = w->core;
  size_t offset = 0;
  if (w->shutting) ms_net_tls_shutdown(core->tls);
  while (offset < w->length) {
    size_t count = 0;
    if (ms_net_tls_write(core->tls, w->data + offset, w->length - offset, &count) != MS_NET_TLS_DONE) return false;
    offset += count;
  }
  ms_free(w->data);
  ms_net_cipher_collect(core, &w->data, &w->length);
  return true;
}
static void write_start(MsNetOp *op) {
  WriteOp *w = (WriteOp *)op;
  MsNetCore *core = w->core;
  if (atomic_load(&core->closed) || core->broken) { ms_net_op_done(op, MS_NET_CLOSED); return; }
  w->request.data = w->shutdown.data = w;
  if (core->tls != NULL && !tls_seal(w)) { ms_net_op_done(op, UV_EPROTO); return; }
  int code = 0;
  if (w->shutting && w->length == 0) code = uv_shutdown(&w->shutdown, &core->h.stream, on_shutdown);
  else {
    uv_buf_t buf = uv_buf_init((char *)w->data, (unsigned int)w->length);
    code = uv_write(&w->request, &core->h.stream, &buf, 1, on_write);
  }
  if (code != 0) ms_net_op_done(op, code);
}
static void write_abandon(MsNetOp *op) { ((WriteOp *)op)->core->broken = true; }

static ssize_t write_direct(MsNetCore *core, MsSpan data) {
  if (core->kind != MS_NET_CONNECTION || core->is_pipe || core->tls != NULL || data.len == 0 ||
      data.len > (size_t)INT32_MAX || atomic_load(&core->writing) != 0 || (ms_isolate_count() < 2 && !edge_reads(core)))
    return UV_EAGAIN;
  atomic_fetch_add(&core->direct, 1);
  ssize_t result = UV_EAGAIN;
  if (!atomic_load(&core->closed) && atomic_load(&core->writing) == 0) {
    uv_buf_t buf = uv_buf_init((char *)(uintptr_t)data.ptr, (unsigned int)data.len);
    result = uv_try_write(&core->h.stream, &buf, 1);
  }
  atomic_fetch_sub(&core->direct, 1);
  return result;
}

static uint8_t write_run(MsNetCore *core, MsSpan data, bool shutting, int64_t timeout_ns, const char *op_name, MsString *err) {
  if (!shutting) {
    const ssize_t sent = write_direct(core, data);
    if (sent >= 0 && (size_t)sent == data.len) { *err = ms_string_empty(); return MS_STATUS_OK; }
    if (sent < 0 && sent != UV_EAGAIN) return ms_net_finish(MS_NET_WAIT_DONE, (int)sent, op_name, err);
    if (sent > 0) data = ms_span_of(data.ptr + sent, data.len - (size_t)sent);
  }
  WriteOp *w = ms_net_op_new(sizeof *w, write_start, write_abandon, write_release);
  atomic_fetch_add(&core->references, 1);
  atomic_fetch_add(&core->writing, 1);
  w->core = core;
  w->shutting = shutting;
  w->length = data.len;
  w->data = ms_alloc(data.len + 1);
  if (data.len != 0) memcpy(w->data, data.ptr, data.len);
  const MsNetWait wait = ms_net_run(&w->op, timeout_ns);
  const uint8_t status = ms_net_finish(wait, wait == MS_NET_WAIT_DONE ? w->op.status : 0, op_name, err);
  if (wait == MS_NET_WAIT_DONE) ms_net_op_free(&w->op);
  return status;
}

void ms_net_conn_close_ops(MsNetCore *core) {
  if (core->kind != MS_NET_CONNECTION || core->reading == NULL) return;
  ReadOp *read = core->reading;
  core->reading = NULL;
  (void)uv_read_stop(&core->h.stream);
  ms_net_op_done(&read->op, MS_NET_CLOSED);
}

/* ---- natives ---- */

uint8_t msstd_net_connection_read(const MsObj *h, uint8_t has_max, int64_t max, uint8_t has_to, int64_t to, MsBytes *out, MsString *err) {
  *err = ms_string_empty();
  if (has_max != 0 && max < 0) return MS_STATUS_INVALID_INPUT;
  const size_t cap = has_max != 0 ? (size_t)max : READ_DEFAULT;
  *out = (MsBytes){0};
  return cap == 0 ? MS_STATUS_OK : net_read(ms_net_handle_core(h), cap, ms_net_timeout(has_to, to), out, err);
}
uint8_t ms_net_connection_append(const MsObj *h, int64_t to, MsBytes *out, MsString *err) {
  *err = ms_string_empty();
  return net_read(ms_net_handle_core(h), READ_DEFAULT, to, out, err);
}
uint8_t msstd_net_connection_write_bytes(const MsObj *h, const MsBytes *d, uint8_t has_to, int64_t to, MsString *err) {
  return write_run(ms_net_handle_core(h), ms_bytes_span(d), false, ms_net_timeout(has_to, to), "write", err);
}
uint8_t msstd_net_connection_shutdown_write(const MsObj *h, MsString *err) {
  return write_run(ms_net_handle_core(h), ms_span_of(NULL, 0), true, -1, "shutdown", err);
}
uint8_t msstd_net_connection_is_closed(const MsObj *h) { return atomic_load(&ms_net_handle_core(h)->closed) ? 1 : 0; }
void msstd_net_connection_peer_address(const MsObj *h, MsString *out) { *out = ms_string_clone(&ms_net_handle_core(h)->peer); }
uint8_t msstd_net_connection_adopt(int64_t raw, MsObj **out, MsString *err) {
  *err = ms_string_empty();
  if (raw == 0) return MS_STATUS_INVALID_INPUT;
  *out = ms_net_handle_new((MsNetCore *)(uintptr_t)raw);
  return MS_STATUS_OK;
}
void msstd_net_pending_release(int64_t raw) { if (raw != 0) ms_net_core_close((MsNetCore *)(uintptr_t)raw); }
