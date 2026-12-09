/* runtime/std/net_conn.c: TCP/Unix dial, read/write, listeners, datagrams, Network handle, and system DNS lookups. */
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
#include "runtime/core/unwind.h"
#include "runtime/io/io.h"
#include "runtime/std/net_rt.h"

typedef struct MsDatagramWire { MsBytes data; MsString sender; } MsDatagramWire;
uint8_t msstd_net_connection_read(const MsObj *h, uint8_t has_max, int64_t max, uint8_t has_to, int64_t to, MsBytes *out, MsString *err);
uint8_t msstd_net_connection_is_closed(const MsObj *h);
void msstd_net_connection_peer_address(const MsObj *h, MsString *out);
uint8_t msstd_net_listen_ip(const MsString *ip, int64_t port, uint8_t v6, uint8_t any, MsObj **out, MsString *err);
uint8_t msstd_net_listener_accept(const MsObj *h, uint8_t has_to, int64_t to, MsObj **out, MsString *err);
uint8_t msstd_net_datagram_receive(const MsObj *h, uint8_t has_max, int64_t max, uint8_t has_to, int64_t to, MsDatagramWire *out, MsString *err);
uint8_t msstd_net_datagram_send_ip(const MsObj *h, const MsBytes *d, const MsString *ip, int64_t port, uint8_t v6, uint8_t has_to, int64_t to, MsString *err);
MsObj *msstd_net_network(void);
void msstd_net_network_close(const MsObj *net);
uint8_t msstd_net_network_is_open(const MsObj *net);
uint8_t msstd_net_network_is_restricted(const MsObj *net);
uint8_t msstd_net_network_allow_listen(const MsObj *net);
void msstd_net_network_resolver(const MsObj *net, MsString *out);
uint8_t msstd_net_network_allows_host(const MsObj *net, const MsString *fh, uint8_t is_ip, uint8_t v6, const MsBytes *b);
uint8_t msstd_net_network_allows_ip(const MsObj *net, uint8_t v6, const MsBytes *b);
uint8_t msstd_net_network_restrict(const MsObj *net, const MsList *fh, const MsBytes *cidrs, uint8_t allow_listen, MsObj **out, MsString *err);
uint8_t msstd_net_network_with_resolver(const MsObj *net, const MsString *addr, MsObj **out, MsString *err);
uint8_t msstd_net_network_dial(const MsObj *net, const MsString *target, int64_t port, uint8_t has_to, int64_t to, MsObj **out, MsString *err);
uint8_t msstd_net_network_bind_listener(const MsObj *net, const MsString *target, int64_t port, uint8_t flags, MsObj **out, MsString *err);
uint8_t msstd_net_network_bind_dgram(const MsObj *net, const MsString *target, int64_t port, uint8_t flags, MsObj **out, MsString *err);
uint8_t msstd_net_network_lookup_sys(const MsObj *net, const MsString *name, int64_t fam, uint8_t has_max, int64_t max, uint8_t has_to, int64_t to, MsList *out, MsString *err);

enum { READ_DEFAULT = 64 * 1024, CIPHER_BYTES = 16 * 1024, BACKLOG = 511, RECEIVE_DEFAULT = 64 * 1024, RECEIVE_LIMIT = 64 * 1024 };
static _Thread_local uint8_t read_scratch[READ_DEFAULT];
static char *cstr_from_span(MsSpan s) { char *p = ms_alloc(s.len + 1); if (s.len > 0) memcpy(p, s.ptr, s.len); p[s.len] = 0; return p; }
static void append_bytes(MsBytes *out, const uint8_t *data, size_t count) { __builtin_memcpy(ms_list_extend(out, 1, count), data, count); }

/* ---- dial ---- */
typedef struct ConnectOp {
  MsNetOp op; char *host, *path; char service[8]; uv_getaddrinfo_t resolve; uv_connect_t connect;
  struct addrinfo *found; const struct addrinfo *next; MsNetFilter *filter; MsNetCore *core; bool cancelled; int last;
} ConnectOp;
static void connect_release(MsNetOp *op) {
  ConnectOp *d = (ConnectOp *)op;
  if (d->found != NULL) uv_freeaddrinfo(d->found);
  if (d->core != NULL) ms_net_core_close(d->core);
  ms_net_filter_release(d->filter); ms_free(d->host); ms_free(d->path);
}
static void next_attempt(ConnectOp *dial);
static void on_connect(uv_connect_t *req, int status) {
  ConnectOp *d = req->data; const int code = d->cancelled ? UV_ECANCELED : status;
  if (code == 0) { ms_net_core_name(d->core); ms_net_op_done(&d->op, 0); return; }
  ms_net_core_discard(d->core); d->core = NULL; d->last = code;
  if (d->cancelled || d->path != NULL) { ms_net_op_done(&d->op, code); return; }
  next_attempt(d);
}
static void next_attempt(ConnectOp *dial) {
  while (dial->next != NULL) {
    const struct addrinfo *e = dial->next; dial->next = e->ai_next;
    if (!ms_net_filter_address_allowed(dial->filter, e->ai_addr)) { dial->last = UV_EACCES; continue; }
    dial->core = ms_net_core_new(MS_NET_CONNECTION, false);
    int code = uv_tcp_init(ms_net_loop(), &dial->core->h.tcp);
    if (code != 0) { ms_net_core_unref(dial->core); dial->core = NULL; dial->last = code; continue; }
    code = uv_tcp_connect(&dial->connect, &dial->core->h.tcp, e->ai_addr, on_connect);
    if (code == 0) return;
    dial->last = code; ms_net_core_discard(dial->core); dial->core = NULL;
  }
  ms_net_op_done(&dial->op, dial->last != 0 ? dial->last : UV_EADDRNOTAVAIL);
}
static void on_resolved(uv_getaddrinfo_t *req, int status, struct addrinfo *found) {
  ConnectOp *d = req->data; d->found = found; d->next = found;
  if (status < 0 || d->cancelled) { ms_net_op_done(&d->op, d->cancelled ? UV_ECANCELED : status); return; }
  next_attempt(d);
}
static void connect_start(MsNetOp *op) {
  ConnectOp *d = (ConnectOp *)op; d->connect.data = d->resolve.data = d;
  if (d->path != NULL) {
    d->core = ms_net_core_new(MS_NET_CONNECTION, true);
    const int code = uv_pipe_init(ms_net_loop(), &d->core->h.pipe, 0);
    if (code != 0) { ms_net_core_unref(d->core); d->core = NULL; ms_net_op_done(op, code); return; }
    uv_pipe_connect(&d->connect, &d->core->h.pipe, d->path, on_connect); return;
  }
  const struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM};
  const int code = uv_getaddrinfo(ms_net_loop(), &d->resolve, on_resolved, d->host, d->service, &hints);
  if (code != 0) ms_net_op_done(op, code);
}
static void connect_abandon(MsNetOp *op) {
  ConnectOp *d = (ConnectOp *)op; d->cancelled = true;
  if (d->core != NULL) ms_net_core_discard(d->core);
  else if (d->found == NULL) (void)uv_cancel((uv_req_t *)&d->resolve);
}
static uint8_t net_dial(MsSpan target, int64_t port, MsNetFilter *filter, int64_t timeout_ns, MsObj **out, MsString *err) {
  *err = ms_string_empty(); if (target.len == 0 || ms_span_has_byte(target, 0) || port > 65535) return MS_STATUS_INVALID_INPUT;
  ConnectOp *d = ms_net_op_new(sizeof *d, connect_start, connect_abandon, connect_release);
  char *copy = cstr_from_span(target);
  if (port < 0) d->path = copy; else { d->filter = ms_net_filter_retain(filter); d->host = copy; (void)snprintf(d->service, sizeof d->service, "%u", (unsigned)port); }
  const uint8_t status = ms_net_exec(&d->op, timeout_ns, "connect", err);
  if (status == MS_STATUS_OK) { *out = ms_net_handle_new(d->core); d->core = NULL; ms_net_op_free(&d->op); }
  return status;
}

/* ---- read ---- */
typedef struct ReadOp { MsNetOp op; MsNetCore *core; uint8_t *data, *cipher; size_t capacity, length; } ReadOp;
static void read_release(MsNetOp *op) {
  ReadOp *r = (ReadOp *)op; atomic_fetch_sub(&r->core->reads_posted, 1); ms_net_core_unref(r->core); ms_free(r->data); ms_free(r->cipher);
}
static void on_alloc(uv_handle_t *h, size_t suggested, uv_buf_t *buf) {
  (void)suggested; ReadOp *r = ((MsNetCore *)(void *)h)->reading;
  *buf = r->cipher != NULL ? uv_buf_init((char *)r->cipher, CIPHER_BYTES) : uv_buf_init((char *)r->data, (unsigned int)r->capacity);
}
static void read_deliver(ReadOp *r) {
  if (atomic_load(&r->op.state) == MS_NET_OP_ABANDONED && r->length > 0) {
    MsNetCore *c = r->core; c->stash = ms_realloc(c->stash, c->stash_length + r->length);
    memcpy(c->stash + c->stash_length, r->data, r->length); c->stash_length += r->length; r->length = 0;
  }
  ms_net_op_done(&r->op, 0);
}
static void tls_read_step(ReadOp *r);
static void on_stream_read(uv_stream_t *stream, ssize_t count, const uv_buf_t *buf) {
  (void)buf; MsNetCore *c = (MsNetCore *)(void *)stream; ReadOp *r = c->reading; if (count == 0 || r == NULL) return;
  c->reading = NULL; (void)uv_read_stop(stream);
  if (count == UV_EOF) { c->eof = true; ms_net_op_done(&r->op, 0); return; }
  if (count < 0) { ms_net_op_done(&r->op, (int)count); return; }
  if (c->tls != NULL) { ms_net_tls_incoming(c->tls, ms_span_of(r->cipher, (size_t)count)); tls_read_step(r); return; }
  r->length = (size_t)count; read_deliver(r);
}
static void tls_read_step(ReadOp *r) {
  MsNetCore *c = r->core; size_t count = 0;
  switch (ms_net_tls_read(c->tls, r->data, r->capacity, &count)) {
  case MS_NET_TLS_DONE: r->length = count; read_deliver(r); return;
  case MS_NET_TLS_CLOSED: c->eof = true; ms_net_op_done(&r->op, 0); return;
  case MS_NET_TLS_ERROR: ms_net_op_done(&r->op, UV_EPROTO); return;
  case MS_NET_TLS_WANT_IO: break;
  }
  (void)ms_net_cipher_flush(c, NULL, NULL); if (r->cipher == NULL) r->cipher = ms_alloc(CIPHER_BYTES);
  c->reading = r; const int code = uv_read_start(&c->h.stream, on_alloc, on_stream_read);
  if (code != 0) { c->reading = NULL; ms_net_op_done(&r->op, code); }
}
static void read_start(MsNetOp *op) {
  ReadOp *r = (ReadOp *)op; MsNetCore *c = r->core;
  if (atomic_load(&c->closed) || c->broken) { ms_net_op_done(op, MS_NET_CLOSED); return; }
  if (c->stash_length > 0) {
    r->length = c->stash_length < r->capacity ? c->stash_length : r->capacity;
    memcpy(r->data, c->stash, r->length); c->stash_length -= r->length; memmove(c->stash, c->stash + r->length, c->stash_length);
    ms_net_op_done(op, 0);
  } else if (c->eof) ms_net_op_done(op, 0);
  else if (c->reading != NULL) ms_net_op_done(op, UV_EBUSY);
  else if (c->tls != NULL) tls_read_step(r);
  else { c->reading = r; const int code = uv_read_start(&c->h.stream, on_alloc, on_stream_read); if (code != 0) { c->reading = NULL; ms_net_op_done(op, code); } }
}
static void read_abandon(MsNetOp *op) {
  ReadOp *r = (ReadOp *)op; if (r->core->reading != r) return;
  r->core->reading = NULL; (void)uv_read_stop(&r->core->h.stream); ms_net_op_done(op, UV_ECANCELED);
}
void ms_net_core_set_stealable(MsNetCore *core, bool stealable) { atomic_store(&core->stealable, stealable); }
bool ms_net_core_steal_read(MsNetCore *core, MsBytes *out) {
  ms_spin_lock(&core->steal_lock); ReadOp *read_op = core->open_read;
  if (read_op != NULL && atomic_load(&read_op->op.state) == MS_NET_OP_DONE && read_op->op.status == 0 && read_op->length > 0) {
    core->open_read = NULL; ms_spin_unlock(&core->steal_lock);
    *out = (MsBytes){.ptr = read_op->data, .len = read_op->length, .cap = read_op->capacity};
    read_op->data = NULL; ms_net_op_free(&read_op->op); return true;
  }
#ifndef _WIN32
  if (read_op == NULL && core->edge_task != 0 && !atomic_load(&core->closed) && !atomic_load(&core->broken)) {
    atomic_fetch_add(&core->direct, 1); uv_os_fd_t fd = 0; ssize_t count = -1;
    if (!atomic_load(&core->closed) && uv_fileno((const uv_handle_t *)&core->h.stream, &fd) == 0) count = read((int)fd, read_scratch, sizeof read_scratch);
    atomic_fetch_sub(&core->direct, 1);
    if (count > 0) {
      core->edge_gen++; const uint32_t iso = core->edge_isolate; const uint64_t task = core->edge_task; const int efd = core->edge_fd;
      core->edge_task = 0; core->drained = false; ms_spin_unlock(&core->steal_lock);
      *out = ms_bytes_from_span(ms_span_of(read_scratch, (size_t)count)); ms_task_wake_fd_remote(iso, task, efd); return true;
    }
  }
#endif
  ms_spin_unlock(&core->steal_lock); return false;
}
static ssize_t read_direct(MsNetCore *core, size_t capacity, MsBytes *out) {
  if (core->kind != MS_NET_CONNECTION || core->is_pipe || core->tls != NULL || capacity == 0 || atomic_load(&core->reads_posted) != 0 || ms_isolate_count() < 2) return -1;
  atomic_fetch_add(&core->direct, 1); ssize_t count = -1; uv_os_fd_t fd;
  if (!atomic_load(&core->closed) && !atomic_load(&core->broken) && atomic_load(&core->reads_posted) == 0 && uv_fileno((const uv_handle_t *)&core->h.stream, &fd) == 0) {
    const size_t len = capacity < sizeof read_scratch ? capacity : sizeof read_scratch;
#ifdef _WIN32
    count = recv((SOCKET)fd, (char *)read_scratch, (int)len, 0);
#else
    count = read(fd, read_scratch, len);
#endif
    if (count > 0) append_bytes(out, read_scratch, (size_t)count); else if (count < 0) count = -1;
  }
  atomic_fetch_sub(&core->direct, 1); return count;
}
void ms_net_conn_wake_readers(MsNetCore *core) {
#ifndef _WIN32
  ms_spin_lock(&core->steal_lock);
  const uint32_t iso = core->edge_isolate; const uint64_t task = core->edge_task; const int fd = core->edge_fd; core->edge_task = 0;
  ms_spin_unlock(&core->steal_lock);
  if (task != 0) ms_task_wake_fd_remote(iso, task, fd);
#else
  (void)core;
#endif
}
static bool edge_reads(const MsNetCore *c) { return c->kind == MS_NET_CONNECTION && !c->is_pipe && c->tls == NULL && ms_io_edge_supported(); }
#ifndef _WIN32
static bool edge_closed(int fd, uint64_t id, MsString *err, uint8_t *res) { ms_io_edge_forget(fd, id); *err = ms_string_empty(); *res = MS_STATUS_CLOSED; return true; }
#endif
static bool read_edge(MsNetCore *core, size_t capacity, int64_t timeout_ns, MsBytes *out, MsString *err, uint8_t *result) {
#ifdef _WIN32
  (void)core; (void)capacity; (void)timeout_ns; (void)out; (void)err; (void)result; return false;
#else
  if (capacity == 0 || atomic_load(&core->reads_posted) != 0) return false;
  uv_os_fd_t fd = 0; atomic_fetch_add(&core->direct, 1);
  const bool bad_fd = atomic_load(&core->closed) || uv_fileno((const uv_handle_t *)&core->h.stream, &fd) != 0;
  atomic_fetch_sub(&core->direct, 1);
  if (bad_fd) return false;
  const int64_t deadline = ms_sched_deadline_after(timeout_ns); const size_t length = capacity < sizeof read_scratch ? capacity : sizeof read_scratch;
  const uint64_t id = core->id, me = ms_task_current(); const uint32_t self = ms_isolate_self();
  const bool multi_steal = atomic_load_explicit(&core->stealable, memory_order_relaxed) && ms_isolate_count() >= 2;
  bool handled = false; MsNetWait ended = MS_NET_WAIT_DONE;
  for (;;) {
    if (atomic_load(&core->closed)) { handled = edge_closed((int)fd, id, err, result); break; }
    if (atomic_load(&core->broken) || atomic_load(&core->reads_posted) != 0) break;
    if (!core->drained || ms_io_edge_ready((int)fd, id, MS_IO_BIT_READ)) {
      if (!ms_io_edge_reset((int)fd, id, MS_IO_BIT_READ)) break;
      atomic_fetch_add(&core->direct, 1);
      if (atomic_load(&core->closed)) { atomic_fetch_sub(&core->direct, 1); handled = edge_closed((int)fd, id, err, result); break; }
      const ssize_t count = read((int)fd, read_scratch, length); atomic_fetch_sub(&core->direct, 1);
      if (count > 0) { core->drained = (size_t)count < length; append_bytes(out, read_scratch, (size_t)count); *err = ms_string_empty(); *result = MS_STATUS_OK; handled = true; break; }
      if (count == 0) { *err = ms_string_empty(); *result = MS_STATUS_NONE; handled = true; break; }
      if (errno != EAGAIN && errno != EWOULDBLOCK) break;
      core->drained = true;
    }
    ms_spin_lock(&core->steal_lock);
    if (atomic_load(&core->closed)) { ms_spin_unlock(&core->steal_lock); handled = edge_closed((int)fd, id, err, result); break; }
    if (core->edge_task != 0) { ms_spin_unlock(&core->steal_lock); break; }
    const uint32_t my_gen = core->edge_gen; core->edge_isolate = self; core->edge_task = me; core->edge_fd = (int)fd;
    ms_spin_unlock(&core->steal_lock);
    if (multi_steal) atomic_fetch_add(&core->references, 1);
    const uint32_t waited = ms_task_wait_fd_at((int)fd, MS_WAIT_READ | MS_WAIT_EDGE, deadline);
    ms_spin_lock(&core->steal_lock); const bool stolen = core->edge_gen != my_gen; if (!stolen && core->edge_task == me) core->edge_task = 0; ms_spin_unlock(&core->steal_lock);
    if (multi_steal) ms_net_core_unref(core);
    if (stolen) { handled = edge_closed((int)fd, id, err, result); break; }
    if ((waited & MS_WAIT_FAILED) != 0) break;
    if ((waited & (MS_WAIT_TIMEOUT | MS_WAIT_CANCELLED)) != 0) { ended = (waited & MS_WAIT_CANCELLED) != 0 ? MS_NET_WAIT_CANCELLED : MS_NET_WAIT_TIMED_OUT; handled = true; break; }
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
  atomic_fetch_add(&core->references, 1); atomic_fetch_add(&core->reads_posted, 1);
  read->core = core; read->capacity = capacity; read->data = ms_alloc(capacity);
  const bool registered = atomic_load(&core->stealable);
  if (registered) { atomic_fetch_add(&read->op.references, 1); ms_spin_lock(&core->steal_lock); core->open_read = read; ms_spin_unlock(&core->steal_lock); }
  const MsNetWait wait = ms_net_run(&read->op, timeout_ns); bool stolen = false;
  if (registered) {
    ms_spin_lock(&core->steal_lock); stolen = core->open_read != read; if (!stolen) core->open_read = NULL; ms_spin_unlock(&core->steal_lock);
    if (!stolen) ms_net_op_free(&read->op);
  }
  if (stolen) { ms_net_op_free(&read->op); *err = ms_string_empty(); return MS_STATUS_CLOSED; }
  const uint8_t status = ms_net_finish(wait, wait == MS_NET_WAIT_DONE ? read->op.status : 0, "read", err);
  if (wait != MS_NET_WAIT_DONE) return status;
  if (status == MS_STATUS_OK) { if (read->length == 0) { ms_net_op_free(&read->op); return MS_STATUS_NONE; } append_bytes(out, read->data, read->length); }
  ms_net_op_free(&read->op); return status;
}

/* ---- write and shutdown ---- */
typedef struct WriteOp { MsNetOp op; MsNetCore *core; uint8_t *data; size_t length; uv_write_t request; uv_shutdown_t shutdown; bool shutting; } WriteOp;
static void write_release(MsNetOp *op) { WriteOp *w = (WriteOp *)op; atomic_fetch_sub(&w->core->writing, 1); ms_net_core_unref(w->core); ms_free(w->data); }
static void on_shutdown(uv_shutdown_t *req, int status) { ms_net_op_done(&((WriteOp *)req->data)->op, status); }
static void on_write(uv_write_t *req, int status) {
  WriteOp *w = req->data;
  if (w->shutting && status == 0) { const int code = uv_shutdown(&w->shutdown, &w->core->h.stream, on_shutdown); if (code == 0) return; status = code; }
  ms_net_op_done(&w->op, status);
}
static bool tls_seal(WriteOp *w) {
  MsNetCore *c = w->core; size_t off = 0; if (w->shutting) ms_net_tls_shutdown(c->tls);
  while (off < w->length) { size_t n = 0; if (ms_net_tls_write(c->tls, w->data + off, w->length - off, &n) != MS_NET_TLS_DONE) return false; off += n; }
  ms_free(w->data); ms_net_cipher_collect(c, &w->data, &w->length); return true;
}
static void write_start(MsNetOp *op) {
  WriteOp *w = (WriteOp *)op; MsNetCore *c = w->core;
  if (atomic_load(&c->closed) || c->broken) { ms_net_op_done(op, MS_NET_CLOSED); return; }
  w->request.data = w->shutdown.data = w;
  if (c->tls != NULL && !tls_seal(w)) { ms_net_op_done(op, UV_EPROTO); return; }
  int code = 0;
  if (w->shutting && w->length == 0) code = uv_shutdown(&w->shutdown, &c->h.stream, on_shutdown);
  else { uv_buf_t buf = uv_buf_init((char *)w->data, (unsigned int)w->length); code = uv_write(&w->request, &c->h.stream, &buf, 1, on_write); }
  if (code != 0) ms_net_op_done(op, code);
}
static void write_abandon(MsNetOp *op) { ((WriteOp *)op)->core->broken = true; }
static ssize_t write_direct(MsNetCore *core, MsSpan data) {
  if (core->kind != MS_NET_CONNECTION || core->is_pipe || core->tls != NULL || data.len == 0 ||
      data.len > (size_t)INT32_MAX || atomic_load(&core->writing) != 0 || (ms_isolate_count() < 2 && !edge_reads(core))) return UV_EAGAIN;
  atomic_fetch_add(&core->direct, 1); ssize_t res = UV_EAGAIN;
  if (!atomic_load(&core->closed) && atomic_load(&core->writing) == 0) { uv_buf_t buf = uv_buf_init((char *)(uintptr_t)data.ptr, (unsigned int)data.len); res = uv_try_write(&core->h.stream, &buf, 1); }
  atomic_fetch_sub(&core->direct, 1); return res;
}
static uint8_t write_run(MsNetCore *core, MsSpan data, bool shutting, int64_t timeout_ns, const char *op_name, MsString *err) {
  if (!shutting) {
    const ssize_t sent = write_direct(core, data);
    if (sent >= 0 && (size_t)sent == data.len) { *err = ms_string_empty(); return MS_STATUS_OK; }
    if (sent < 0 && sent != UV_EAGAIN) return ms_net_finish(MS_NET_WAIT_DONE, (int)sent, op_name, err);
    if (sent > 0) data = ms_span_of(data.ptr + sent, data.len - (size_t)sent);
  }
  WriteOp *w = ms_net_op_new(sizeof *w, write_start, write_abandon, write_release);
  atomic_fetch_add(&core->references, 1); atomic_fetch_add(&core->writing, 1);
  w->core = core; w->shutting = shutting; w->length = data.len; w->data = ms_alloc(data.len + 1);
  if (data.len != 0) memcpy(w->data, data.ptr, data.len);
  const uint8_t st = ms_net_exec(&w->op, timeout_ns, op_name, err);
  if (st == MS_STATUS_OK) ms_net_op_free(&w->op);
  return st;
}
uint8_t msstd_net_connection_read(const MsObj *h, uint8_t has_max, int64_t max, uint8_t has_to, int64_t to, MsBytes *out, MsString *err) {
  *err = ms_string_empty(); if (has_max != 0 && max < 0) return MS_STATUS_INVALID_INPUT;
  const size_t cap = has_max != 0 ? (size_t)max : READ_DEFAULT; *out = (MsBytes){0};
  return cap == 0 ? MS_STATUS_OK : net_read(ms_net_handle_core(h), cap, ms_net_timeout(has_to, to), out, err);
}
uint8_t ms_net_connection_append(const MsObj *h, int64_t to, MsBytes *out, MsString *err) { *err = ms_string_empty(); return net_read(ms_net_handle_core(h), READ_DEFAULT, to, out, err); }
uint8_t msstd_net_connection_write_bytes(const MsObj *h, const MsBytes *d, uint8_t has_to, int64_t to, MsString *err) { return write_run(ms_net_handle_core(h), ms_bytes_span(d), false, ms_net_timeout(has_to, to), "write", err); }
uint8_t msstd_net_connection_shutdown_write(const MsObj *h, MsString *err) { return write_run(ms_net_handle_core(h), ms_span_of(NULL, 0), true, -1, "shutdown", err); }
uint8_t msstd_net_connection_is_closed(const MsObj *h) { return atomic_load(&ms_net_handle_core(h)->closed) ? 1 : 0; }
void msstd_net_connection_peer_address(const MsObj *h, MsString *out) { *out = ms_string_clone(&ms_net_handle_core(h)->peer); }
uint8_t msstd_net_connection_adopt(int64_t raw, MsObj **out, MsString *err) {
  *err = ms_string_empty(); if (raw == 0) return MS_STATUS_INVALID_INPUT;
  *out = ms_net_handle_new((MsNetCore *)(uintptr_t)raw); return MS_STATUS_OK;
}
void msstd_net_pending_release(int64_t raw) { if (raw != 0) ms_net_core_close((MsNetCore *)(uintptr_t)raw); }

/* ---- listeners and UDP binds ---- */
typedef struct AcceptOp { MsNetOp op; MsNetCore *listener, *result; struct AcceptOp *next; } AcceptOp;
typedef struct Ready { MsNetCore *core; struct Ready *next; } Ready;
typedef struct ListenOp { MsNetOp op; struct sockaddr_storage address; char *path; bool datagram, any_host; MsNetCore *core; } ListenOp;
static void listen_release(MsNetOp *op) { ListenOp *l = (ListenOp *)op; if (l->core != NULL) ms_net_core_close(l->core); ms_free(l->path); }
static void accept_ready(MsNetCore *listener, MsNetCore *client) {
  AcceptOp *w = listener->accepting;
  if (w != NULL) { listener->accepting = w->next; if (listener->accepting == NULL) listener->accepting_tail = NULL; w->result = client; ms_net_op_done(&w->op, 0); return; }
  Ready *e = ms_alloc(sizeof *e); *e = (Ready){.core = client, .next = NULL};
  if (listener->ready_tail != NULL) ((Ready *)listener->ready_tail)->next = e; else listener->ready = e;
  listener->ready_tail = e;
}
static void on_connection(uv_stream_t *server, int status) {
  if (status < 0) return;
  MsNetCore *l = (MsNetCore *)(void *)server, *c = ms_net_core_new(MS_NET_CONNECTION, l->is_pipe);
  if ((l->is_pipe ? uv_pipe_init(ms_net_loop(), &c->h.pipe, 0) : uv_tcp_init(ms_net_loop(), &c->h.tcp)) != 0) { ms_net_core_unref(c); return; }
  if (uv_accept(server, &c->h.stream) != 0) { ms_net_core_discard(c); return; }
  ms_net_core_name(c); accept_ready(l, c);
}
static bool retry_any_v4(ListenOp *l, int code) {
  if (!l->any_host || (code != UV_EAFNOSUPPORT && code != UV_EPROTONOSUPPORT && code != UV_EADDRNOTAVAIL)) return false;
  const uint16_t port = ntohs(((const struct sockaddr_in6 *)(const void *)&l->address)->sin6_port);
  l->any_host = false; return uv_ip4_addr("0.0.0.0", port, (struct sockaddr_in *)(void *)&l->address) == 0;
}
static void listen_start(MsNetOp *op) {
  ListenOp *l = (ListenOp *)op; const bool is_pipe = l->path != NULL;
  MsNetCore *c = ms_net_core_new(l->datagram ? MS_NET_DATAGRAM : MS_NET_LISTENER, is_pipe);
  int code = l->datagram ? uv_udp_init(ms_net_loop(), &c->h.udp) : (is_pipe ? uv_pipe_init(ms_net_loop(), &c->h.pipe, 0) : uv_tcp_init(ms_net_loop(), &c->h.tcp));
  if (code != 0) { ms_net_core_unref(c); ms_net_op_done(op, code); return; }
  const struct sockaddr *sa = (const struct sockaddr *)(const void *)&l->address;
  code = l->datagram ? uv_udp_bind(&c->h.udp, sa, 0) : (is_pipe ? uv_pipe_bind(&c->h.pipe, l->path) : uv_tcp_bind(&c->h.tcp, sa, 0));
  if (code == 0 && !l->datagram) code = uv_listen(&c->h.stream, BACKLOG, on_connection);
  if (code != 0) { ms_net_core_discard(c); if (retry_any_v4(l, code)) { listen_start(op); return; } ms_net_op_done(op, code); return; }
  if (is_pipe) { c->path = l->path; l->path = NULL; }
  ms_net_core_name(c); l->core = c; ms_net_op_done(op, 0);
}
static uint8_t net_bind_core(MsSpan target, int64_t port, uint8_t flags, MsObj **out, MsString *err) {
  *err = ms_string_empty(); ListenOp *l = NULL;
  if (port < 0) {
    if (target.len == 0 || ms_span_has_byte(target, 0)) return MS_STATUS_INVALID_INPUT;
    l = ms_net_op_new(sizeof *l, listen_start, NULL, listen_release); l->path = cstr_from_span(target);
  } else {
    struct sockaddr_storage parsed;
    if (port > 65535 || !ms_net_sockaddr_from_ip(target, (uint16_t)port, (flags & 1) != 0, &parsed)) return MS_STATUS_INVALID_INPUT;
    l = ms_net_op_new(sizeof *l, listen_start, NULL, listen_release);
    l->address = parsed; l->any_host = (flags & 2) != 0; l->datagram = (flags & 4) != 0;
  }
  ms_shield_enter(); const uint8_t st = ms_net_exec(&l->op, -1, "listen", err); ms_shield_exit();
  if (st == MS_STATUS_OK) { *out = ms_net_handle_new(l->core); l->core = NULL; ms_net_op_free(&l->op); }
  return st;
}
uint8_t msstd_net_listen_ip(const MsString *ip, int64_t port, uint8_t v6, uint8_t any, MsObj **out, MsString *err) {
  if (port < 0 || port > 65535) { *err = ms_string_empty(); return MS_STATUS_INVALID_INPUT; }
  return net_bind_core(ms_string_span(ip), port, (uint8_t)((v6 != 0 ? 1 : 0) | (any != 0 ? 2 : 0)), out, err);
}

/* ---- accept & close_ops ---- */
static void accept_release(MsNetOp *op) { AcceptOp *a = (AcceptOp *)op; if (a->result != NULL) ms_net_core_close(a->result); ms_net_core_unref(a->listener); }
static void accept_start(MsNetOp *op) {
  AcceptOp *a = (AcceptOp *)op; MsNetCore *l = a->listener; Ready *e = l->ready;
  if (atomic_load(&l->closed)) { ms_net_op_done(op, MS_NET_CLOSED); return; }
  if (e != NULL) { l->ready = e->next; if (l->ready == NULL) l->ready_tail = NULL; a->result = e->core; ms_free(e); ms_net_op_done(op, 0); return; }
  a->next = NULL; if (l->accepting_tail != NULL) ((AcceptOp *)l->accepting_tail)->next = a; else l->accepting = a; l->accepting_tail = a;
}
static void accept_abandon(MsNetOp *op) {
  AcceptOp *a = (AcceptOp *)op; MsNetCore *l = a->listener; AcceptOp *prev = NULL, *cur = l->accepting;
  while (cur != NULL && cur != a) { prev = cur; cur = cur->next; }
  if (cur != a) return;
  if (prev != NULL) prev->next = a->next; else l->accepting = a->next;
  if (l->accepting_tail == a) l->accepting_tail = prev;
  ms_net_op_done(op, UV_ECANCELED);
}
static uint8_t accept_run(const MsObj *handle, int64_t timeout_ns, bool raw, MsObj **h_out, int64_t *raw_out, MsString *err) {
  MsNetCore *l = ms_net_handle_core(handle); const uint64_t started = uv_hrtime();
  AcceptOp *a = ms_net_op_new(sizeof *a, accept_start, accept_abandon, accept_release);
  atomic_fetch_add(&l->references, 1); a->listener = l;
  const uint8_t st = ms_net_exec(&a->op, timeout_ns, "accept", err);
  if (st != MS_STATUS_OK) return st;
  MsNetCore *acc = a->result; a->result = NULL; ms_net_op_free(&a->op);
  if (raw) { *raw_out = (int64_t)(uintptr_t)acc; return st; }
  *h_out = ms_net_handle_new(acc);
  if (l->tls_ctx == NULL) return st;
  acc->tls_ctx = ms_net_tls_ctx_retain(l->tls_ctx);
  const int64_t left = timeout_ns < 0 ? -1 : timeout_ns - (int64_t)(uv_hrtime() - started);
  const uint8_t served = ms_net_tls_serve(acc, timeout_ns < 0 ? -1 : (left > 0 ? left : 0), err);
  if (served != MS_STATUS_OK) { (*h_out)->drop(*h_out); *h_out = NULL; }
  return served;
}
uint8_t msstd_net_listener_accept(const MsObj *h, uint8_t has_to, int64_t to, MsObj **out, MsString *err) { return accept_run(h, ms_net_timeout(has_to, to), false, out, NULL, err); }
uint8_t msstd_net_listener_accept_raw(const MsObj *h, uint8_t has_to, int64_t to, int64_t *out, MsString *err) { return accept_run(h, ms_net_timeout(has_to, to), true, NULL, out, err); }

/* ---- datagrams ---- */
typedef struct DgramOp { MsNetOp op; MsNetCore *core; uint8_t *data; size_t capacity, length; MsString sender; struct sockaddr_storage target; uv_udp_send_t request; bool sending; } DgramOp;
static void dgram_release(MsNetOp *op) { DgramOp *d = (DgramOp *)op; ms_net_core_unref(d->core); ms_string_release(&d->sender); ms_free(d->data); }
static void on_dgram_alloc(uv_handle_t *h, size_t s, uv_buf_t *b) { (void)s; DgramOp *d = ((MsNetCore *)(void *)h)->reading; *b = uv_buf_init((char *)d->data, (unsigned int)d->capacity); }
static void on_receive(uv_udp_t *h, ssize_t count, const uv_buf_t *b, const struct sockaddr *from, unsigned fl) {
  (void)b; (void)fl; MsNetCore *c = (MsNetCore *)(void *)h; DgramOp *d = c->reading; if (d == NULL || (count == 0 && from == NULL)) return;
  c->reading = NULL; (void)uv_udp_recv_stop(h);
  if (count < 0) { ms_net_op_done(&d->op, (int)count); return; }
  d->length = (size_t)count; if (from != NULL) ms_net_address_text(from, &d->sender); ms_net_op_done(&d->op, 0);
}
static void on_sent(uv_udp_send_t *req, int status) { ms_net_op_done(&((DgramOp *)req->data)->op, status); }
static void dgram_start(MsNetOp *op) {
  DgramOp *d = (DgramOp *)op; MsNetCore *c = d->core;
  if (atomic_load(&c->closed)) { ms_net_op_done(op, MS_NET_CLOSED); return; }
  if (d->sending) {
    d->request.data = d; uv_buf_t buf = uv_buf_init((char *)d->data, (unsigned int)d->length);
    const int code = uv_udp_send(&d->request, &c->h.udp, &buf, 1, (const struct sockaddr *)(const void *)&d->target, on_sent);
    if (code != 0) ms_net_op_done(op, code);
  } else if (c->reading != NULL) ms_net_op_done(op, UV_EBUSY);
  else { c->reading = d; const int code = uv_udp_recv_start(&c->h.udp, on_dgram_alloc, on_receive); if (code != 0) { c->reading = NULL; ms_net_op_done(op, code); } }
}
static void dgram_abandon(MsNetOp *op) {
  DgramOp *d = (DgramOp *)op; if (d->core->reading != d) return;
  d->core->reading = NULL; (void)uv_udp_recv_stop(&d->core->h.udp); ms_net_op_done(op, UV_ECANCELED);
}
static DgramOp *dgram_new(MsNetCore *core, bool sending) {
  DgramOp *d = ms_net_op_new(sizeof *d, dgram_start, dgram_abandon, dgram_release);
  atomic_fetch_add(&core->references, 1); d->core = core; d->sending = sending; d->sender = ms_string_empty(); return d;
}
uint8_t msstd_net_datagram_receive(const MsObj *h, uint8_t has_max, int64_t max, uint8_t has_to, int64_t to, MsDatagramWire *out, MsString *err) {
  *err = ms_string_empty(); if (has_max != 0 && max < 0) return MS_STATUS_INVALID_INPUT;
  const size_t cap = has_max != 0 ? (max > RECEIVE_LIMIT ? RECEIVE_LIMIT : (size_t)max) : RECEIVE_DEFAULT;
  DgramOp *d = dgram_new(ms_net_handle_core(h), false); d->capacity = cap > 0 ? cap : 1; d->data = ms_alloc(d->capacity);
  const uint8_t st = ms_net_exec(&d->op, ms_net_timeout(has_to, to), "receive", err);
  if (st != MS_STATUS_OK) return st;
  out->data = ms_bytes_from_span(ms_span_of(d->data, d->length < cap ? d->length : cap)); out->sender = ms_string_clone(&d->sender);
  ms_net_op_free(&d->op); return st;
}
uint8_t msstd_net_datagram_send_ip(const MsObj *h, const MsBytes *data, const MsString *ip, int64_t port, uint8_t v6, uint8_t has_to, int64_t to, MsString *err) {
  struct sockaddr_storage target; *err = ms_string_empty();
  if (port < 0 || port > 65535 || !ms_net_sockaddr_from_ip(ms_string_span(ip), (uint16_t)port, v6 != 0, &target)) return MS_STATUS_INVALID_INPUT;
  DgramOp *d = dgram_new(ms_net_handle_core(h), true); d->target = target; d->length = data->len; d->data = ms_alloc(data->len + 1);
  if (data->len != 0) memcpy(d->data, data->ptr, data->len);
  const uint8_t st = ms_net_exec(&d->op, ms_net_timeout(has_to, to), "send", err);
  if (st == MS_STATUS_OK) ms_net_op_free(&d->op);
  return st;
}
void ms_net_core_close_ops(MsNetCore *core) {
  if (core->kind == MS_NET_LISTENER) {
    while (core->accepting != NULL) { AcceptOp *w = core->accepting; core->accepting = w->next; ms_net_op_done(&w->op, MS_NET_CLOSED); }
    core->accepting_tail = NULL;
    while (core->ready != NULL) { Ready *e = core->ready; core->ready = e->next; ms_net_core_discard(e->core); ms_free(e); }
    core->ready_tail = NULL;
  } else if (core->reading != NULL) {
    if (core->kind == MS_NET_CONNECTION) { ReadOp *r = core->reading; core->reading = NULL; (void)uv_read_stop(&core->h.stream); ms_net_op_done(&r->op, MS_NET_CLOSED); }
    else { DgramOp *d = core->reading; core->reading = NULL; (void)uv_udp_recv_stop(&core->h.udp); ms_net_op_done(&d->op, MS_NET_CLOSED); }
  }
}

/* ---- Network handle, membership, and system DNS lookup ---- */
typedef struct Member { MsObj *object; bool network, client; } Member;
typedef struct Network { atomic_uint handles; uv_mutex_t lock; bool closed, allow_listen; MsNetFilter *filter; MsString resolver; Member *members; size_t count, capacity, swept; } Network;
typedef struct NetworkHandle { MsObj header; Network *network; } NetworkHandle;
static Network *network_of(const MsObj *h) { return ((const NetworkHandle *)h)->network; }
static void drop_object(MsObj *o) { o->drop(o); }
static void network_free(Network *n) {
  for (size_t i = 0; i < n->count; i++) drop_object(n->members[i].object);
  ms_free(n->members); ms_net_filter_release(n->filter); ms_string_release(&n->resolver); uv_mutex_destroy(&n->lock); ms_free(n);
}
static void network_handle_drop(MsObj *o) { NetworkHandle *h = (NetworkHandle *)o; Network *n = h->network; ms_free(h); if (atomic_fetch_sub(&n->handles, 1) == 1) network_free(n); }
static MsObj *network_handle_new(Network *n) {
  NetworkHandle *h = ms_alloc_zeroed(sizeof *h); atomic_fetch_add(&n->handles, 1); h->header.drop = network_handle_drop; h->network = n; return &h->header;
}
static Network *network_new(MsNetFilter *filter, bool allow_listen, MsString resolver) {
  Network *n = ms_alloc_zeroed(sizeof *n); (void)uv_mutex_init(&n->lock); n->filter = filter; n->allow_listen = allow_listen; n->resolver = resolver; return n;
}
MsObj *msstd_net_network(void) { return network_handle_new(network_new(NULL, true, ms_string_empty())); }
static bool track(Network *n, MsObj *obj, bool is_network, bool is_client) {
  MsObj **gone = NULL; size_t gone_count = 0;
  uv_mutex_lock(&n->lock);
  const bool open = !n->closed;
  if (open) {
    if (n->count >= 8 && n->count >= 2 * n->swept) {
      size_t kept = 0;
      for (size_t i = 0; i < n->count; i++) {
        const Member m = n->members[i];
        const bool closed = m.client ? ms_http_client_handle_closed(m.object) : !m.network && atomic_load(&ms_net_handle_core(m.object)->closed);
        if (closed) { if (gone == NULL) gone = ms_alloc((n->count - i) * sizeof *gone); gone[gone_count++] = m.object; }
        else n->members[kept++] = m;
      }
      n->count = n->swept = kept;
    }
    if (n->count == n->capacity) { n->capacity = n->capacity == 0 ? 8 : n->capacity * 2; n->members = ms_realloc(n->members, n->capacity * sizeof *n->members); }
    n->members[n->count++] = (Member){.object = obj, .network = is_network, .client = is_client};
  }
  uv_mutex_unlock(&n->lock);
  for (size_t i = 0; i < gone_count; i++) drop_object(gone[i]);
  ms_free(gone); return open;
}
static void close_network(Network *n) {
  uv_mutex_lock(&n->lock);
  const bool first = !n->closed; n->closed = true; Member *members = n->members; const size_t count = n->count;
  n->members = NULL; n->count = n->capacity = n->swept = 0;
  uv_mutex_unlock(&n->lock);
  if (!first) return;
  for (size_t i = 0; i < count; i++) {
    const Member m = members[i];
    if (m.client) msstd_http_client_close(m.object); else if (m.network) close_network(network_of(m.object)); else msstd_net_connection_close(m.object);
    drop_object(m.object);
  }
  ms_free(members);
}
void msstd_net_network_close(const MsObj *net) { close_network(network_of(net)); }
static bool is_open(Network *n) { uv_mutex_lock(&n->lock); const bool o = !n->closed; uv_mutex_unlock(&n->lock); return o; }
static uint8_t adopt_socket(Network *n, uint8_t status, MsObj *socket, MsObj **out) {
  if (status != MS_STATUS_OK) return status;
  if (!track(n, msstd_net_connection_alias(socket), false, false)) { msstd_net_connection_close(socket); drop_object(socket); return MS_STATUS_CLOSED; }
  *out = socket; return MS_STATUS_OK;
}
static MsObj *derive_network(Network *parent, MsNetFilter *filter, bool allow_listen, MsString resolver) {
  MsObj *child = network_handle_new(network_new(filter, allow_listen, resolver));
  if (!track(parent, network_handle_new(network_of(child)), true, false)) close_network(network_of(child));
  return child;
}
static void ip_bytes16(const MsBytes *b, uint8_t out[16]) { memset(out, 0, 16); if (b != NULL && b->len > 0) memcpy(out, b->ptr, b->len < 16 ? b->len : 16); }
uint8_t msstd_net_network_is_open(const MsObj *net) { return is_open(network_of(net)) ? 1 : 0; }
uint8_t msstd_net_network_is_restricted(const MsObj *net) { return network_of(net)->filter != NULL ? 1 : 0; }
uint8_t msstd_net_network_allow_listen(const MsObj *net) { return network_of(net)->allow_listen ? 1 : 0; }
void msstd_net_network_resolver(const MsObj *net, MsString *out) { *out = ms_string_clone(&network_of(net)->resolver); }
uint8_t msstd_net_network_allows_host(const MsObj *net, const MsString *fh, uint8_t is_ip, uint8_t v6, const MsBytes *b) {
  uint8_t raw[16]; ip_bytes16(b, raw); return ms_net_filter_host_allowed(network_of(net)->filter, ms_string_span(fh), is_ip != 0, v6, raw) ? 1 : 0;
}
uint8_t msstd_net_network_allows_ip(const MsObj *net, uint8_t v6, const MsBytes *b) {
  uint8_t raw[16]; ip_bytes16(b, raw); return ms_net_filter_ip_allowed(network_of(net)->filter, v6, raw) ? 1 : 0;
}
uint8_t msstd_net_network_restrict(const MsObj *net, const MsList *fh, const MsBytes *cidrs, uint8_t allow_listen, MsObj **out, MsString *err) {
  Network *n = network_of(net); *err = ms_string_empty(); if (!is_open(n)) return MS_STATUS_CLOSED;
  *out = derive_network(n, ms_net_filter_narrow(n->filter, fh, cidrs), n->allow_listen && allow_listen != 0, ms_string_clone(&n->resolver));
  return MS_STATUS_OK;
}
uint8_t msstd_net_network_with_resolver(const MsObj *net, const MsString *addr, MsObj **out, MsString *err) {
  Network *n = network_of(net); *err = ms_string_empty(); if (!is_open(n)) return MS_STATUS_CLOSED;
  *out = derive_network(n, ms_net_filter_retain(n->filter), n->allow_listen, ms_string_clone(addr));
  return MS_STATUS_OK;
}
uint8_t msstd_net_network_dial(const MsObj *net, const MsString *target, int64_t port, uint8_t has_to, int64_t to, MsObj **out, MsString *err) {
  Network *n = network_of(net); *err = ms_string_empty();
  if (!is_open(n)) return MS_STATUS_CLOSED;
  if (port < 0 && n->filter != NULL) return MS_STATUS_PERMISSION_DENIED;
  if (port > 65535) return MS_STATUS_INVALID_INPUT;
  MsObj *socket = NULL; const uint8_t st = net_dial(ms_string_span(target), port, n->filter, ms_net_timeout(has_to, to), &socket, err);
  return adopt_socket(n, st, socket, out);
}
static uint8_t net_bind(const MsObj *net, const MsString *target, int64_t port, uint8_t flags, MsObj **out, MsString *err) {
  Network *n = network_of(net); *err = ms_string_empty();
  if (!is_open(n)) return MS_STATUS_CLOSED;
  if (port < 0 && n->filter != NULL) return MS_STATUS_PERMISSION_DENIED;
  if (port >= 0 && n->filter != NULL && !n->allow_listen) return MS_STATUS_PERMISSION_DENIED;
  if (port > 65535) return MS_STATUS_INVALID_INPUT;
  MsObj *socket = NULL; const uint8_t st = net_bind_core(ms_string_span(target), port, flags, &socket, err);
  return adopt_socket(n, st, socket, out);
}
uint8_t msstd_net_network_bind_listener(const MsObj *net, const MsString *target, int64_t port, uint8_t flags, MsObj **out, MsString *err) { return net_bind(net, target, port, flags, out, err); }
uint8_t msstd_net_network_bind_dgram(const MsObj *net, const MsString *target, int64_t port, uint8_t flags, MsObj **out, MsString *err) { return net_bind(net, target, port, flags, out, err); }

typedef struct LookupOp { MsNetOp op; char *name; int family; uv_getaddrinfo_t request; MsNetFilter *filter; size_t limit; MsList found; } LookupOp;
static void lookup_release(MsNetOp *op) {
  LookupOp *l = (LookupOp *)op; MsString *items = (MsString *)(void *)l->found.ptr;
  for (size_t i = 0; i < l->found.len; i++) ms_string_release(&items[i]);
  ms_list_free(&l->found); ms_net_filter_release(l->filter); ms_free(l->name);
}
static void on_lookup(uv_getaddrinfo_t *req, int status, struct addrinfo *result) {
  LookupOp *l = req->data;
  for (const struct addrinfo *e = result; status == 0 && e != NULL && l->found.len < l->limit; e = e->ai_next) {
    char text[INET6_ADDRSTRLEN + 1];
    if (!ms_net_filter_address_allowed(l->filter, e->ai_addr) || uv_ip_name(e->ai_addr, text, sizeof text) != 0) continue;
    const MsSpan name = ms_span_of_text(text); const MsString *items = (const MsString *)(const void *)l->found.ptr;
    bool dup = false; for (size_t i = 0; i < l->found.len && !dup; i++) dup = ms_span_equal(ms_string_span(&items[i]), name);
    if (!dup) { MsString item = ms_string_from_span(name); ms_list_push(&l->found, sizeof item, &item); }
  }
  if (result != NULL) uv_freeaddrinfo(result);
  ms_net_op_done(&l->op, status == 0 && l->found.len == 0 ? UV_EAI_NONAME : status);
}
static void lookup_start(MsNetOp *op) {
  LookupOp *l = (LookupOp *)op; l->request.data = l;
  const struct addrinfo hints = {.ai_family = l->family, .ai_socktype = SOCK_STREAM};
  const int code = uv_getaddrinfo(ms_net_loop(), &l->request, on_lookup, l->name, NULL, &hints);
  if (code != 0) ms_net_op_done(op, code);
}
static void lookup_abandon(MsNetOp *op) { (void)uv_cancel((uv_req_t *)&((LookupOp *)op)->request); }
uint8_t msstd_net_network_lookup_sys(const MsObj *net, const MsString *name, int64_t fam, uint8_t has_max, int64_t max, uint8_t has_to, int64_t to, MsList *out, MsString *err) {
  Network *n = network_of(net); const MsSpan text = ms_string_span(name); *err = ms_string_empty();
  if (!is_open(n)) return MS_STATUS_CLOSED;
  if (text.len == 0 || ms_span_has_byte(text, 0) || (has_max != 0 && max < 0)) return MS_STATUS_INVALID_INPUT;
  LookupOp *l = ms_net_op_new(sizeof *l, lookup_start, lookup_abandon, lookup_release);
  l->name = cstr_from_span(text); l->family = fam == 4 ? AF_INET : (fam == 6 ? AF_INET6 : AF_UNSPEC);
  l->filter = ms_net_filter_retain(n->filter); l->limit = has_max != 0 ? (size_t)max : SIZE_MAX;
  const uint8_t st = ms_net_exec(&l->op, ms_net_timeout(has_to, to), "lookup", err);
  if (st != MS_STATUS_OK) return st;
  *out = l->found; l->found = (MsList){0}; ms_net_op_free(&l->op); return st;
}
MsNetFilter *ms_net_network_filter(const MsObj *net) { return ms_net_filter_retain(network_of(net)->filter); }
bool ms_net_network_adopt_client(const MsObj *net, MsObj *client) { return track(network_of(net), client, false, true); }
void ms_net_network_forget_client(const MsObj *net, MsObj *client) {
  Network *n = network_of(net); uv_mutex_lock(&n->lock); bool found = false;
  for (size_t i = 0; i < n->count && !found; i++) { found = n->members[i].object == client; if (found) n->members[i] = n->members[--n->count]; }
  uv_mutex_unlock(&n->lock); if (found) drop_object(client);
}
