/* runtime/std/http_serve_rt.c: scheduler stealing, guarded dispatch, and net/TLS primitives. */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <uv.h>
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/list.h"
#include "base/string.h"
#include "runtime/core/alloc.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/std/net_rt.h"

static const int64_t HANDSHAKE_NS = 10LL * 1000 * 1000 * 1000;
typedef struct {
  MsObj header;
  int64_t (*code)(void *, int64_t);
} HandlerClosure;
typedef struct ServeRtConn ServeRtConn;
typedef struct ServeWorker ServeWorker;
typedef struct {
  atomic_uint refs;
  int64_t limits[6];
  uint8_t has_tls;
  atomic_size_t admitted;
  MsNetTlsCtx *tls_ctx;
  MsObj *handler;
  void (*conn_entry)(void *);
} ServeRtShared;
typedef struct {
  ServeRtShared *shared;
  void *listener;
} ServeServing;
struct ServeWorker {
  ServeRtShared *shared;
  ServeRtConn *conns;
  size_t count;
  uint64_t closer;
  bool closing;
};
struct ServeRtConn {
  ServeWorker *worker;
  void *net_conn, *hijacked;
  MsBytes in;
  size_t in_pos;
  MsTaskHandle task;
  ServeRtConn *prev, *next;
  bool h2, idle, idle_swept, eof, cancelled;
};
int64_t ms_serve_realtime_seconds(void) {
  uv_timeval64_t tv;
  return uv_gettimeofday(&tv) == 0 ? (int64_t)tv.tv_sec : 0;
}
int64_t ms_serve_ptr_to_int(const void *p) { return (int64_t)(intptr_t)p; }
void *ms_serve_int_to_ptr(int64_t v) { return (void *)(intptr_t)v; }
static ServeRtShared *shared_retain(ServeRtShared *s) {
  atomic_fetch_add(&s->refs, 1);
  return s;
}
static void shared_release(ServeRtShared *s) {
  if (s == NULL || atomic_fetch_sub(&s->refs, 1) != 1) return;
  if (s->handler != NULL) msrt_obj_drop(s->handler);
  ms_net_tls_ctx_release(s->tls_ctx);
  ms_free(s);
}
static void worker_notify(ServeWorker *w) {
  if (w->closer != 0) {
    const uint64_t c = w->closer;
    w->closer = 0;
    ms_token_post(c);
  }
}
static void conn_task(void *arg) {
  ServeRtConn *c = arg;
  MsFaultText msg = {0};
  (void)ms_guard_call(c->worker->shared->conn_entry, c, &msg);
  ms_fault_text_free(&msg);
  if (c->hijacked != NULL) {
    ms_net_handle_free(c->hijacked);
    c->hijacked = NULL;
  }
  if (c->net_conn != NULL) {
    msstd_net_handle_close(c->net_conn);
    ms_net_handle_free(c->net_conn);
  }
  ServeWorker *w = c->worker;
  if (c->prev != NULL)
    c->prev->next = c->next;
  else
    w->conns = c->next;
  if (c->next != NULL) c->next->prev = c->prev;
  w->count--;
  worker_notify(w);
  ms_bytes_free(&c->in);
  ms_free(c);
}
static bool worker_adopt_internal(ServeWorker *w, void *net_conn) {
  ServeRtConn *c = ms_alloc_zeroed(sizeof *c);
  c->worker = w;
  c->net_conn = net_conn;
  c->next = w->conns;
  if (c->next != NULL) c->next->prev = c;
  w->conns = c;
  w->count++;
  c->task = ms_task_spawn(conn_task, c, MS_SPAWN_DETACHED, 0);
  if (c->task == 0) {
    w->conns = c->next;
    if (w->conns != NULL) w->conns->prev = NULL;
    w->count--;
    worker_notify(w);
    ms_free(c);
    return false;
  }
  return true;
}
void ms_serve_rt_serving_free(void *o) {
  if (o == NULL) return;
  ServeServing *s = (ServeServing *)o;
  msstd_net_handle_close(s->listener);
  ms_net_handle_free(s->listener);
  shared_release(s->shared);
  ms_free(s);
}
void ms_serve_rt_spec_free(void *o) {
  if (o != NULL) shared_release((ServeRtShared *)o);
}
void *ms_serve_rt_spec_retain(void *o) { return o != NULL ? shared_retain((ServeRtShared *)o) : NULL; }
void msstd_serve_rt_worker_close(void *w_o) {
  if (w_o == NULL) return;
  ServeWorker *w = (ServeWorker *)w_o;
  if (w->shared == NULL) return;
  w->closing = true;
  const int64_t g = w->shared->limits[5], deadline = g < 0 ? MS_NO_DEADLINE : ms_sched_deadline_after(g),
                wait_until = deadline == MS_NO_DEADLINE ? -1 : deadline;
  for (;;) {
    for (;;) {
      ServeRtConn *c = w->conns;
      while (c != NULL && (c->idle_swept || !c->idle)) c = c->next;
      if (c == NULL) break;
      c->idle_swept = true;
      if (c->net_conn != NULL) msstd_net_handle_close(c->net_conn);
    }
    if (w->count == 0 || ms_sched_now() >= deadline) break;
    w->closer = ms_task_wait_word();
    const uint32_t wr = ms_task_park_word(wait_until, false);
    w->closer = 0;
    if (wr == MS_WAIT_CANCELLED) break;
  }
  for (;;) {
    ServeRtConn *c = w->conns;
    while (c != NULL && c->cancelled) c = c->next;
    if (c == NULL) break;
    c->cancelled = true;
    ms_task_cancel(c->task);
    if (c->net_conn != NULL) msstd_net_handle_close(c->net_conn);
  }
  ms_shield_enter();
  while (w->count > 0) {
    w->closer = ms_task_wait_word();
    (void)ms_task_park_word(-1, false);
    w->closer = 0;
  }
  ms_shield_exit();
  shared_release(w->shared);
  w->shared = NULL;
}
void ms_serve_rt_worker_free(void *o) {
  if (o == NULL) return;
  msstd_serve_rt_worker_close(o);
  ms_free(o);
}

uint8_t msstd_serve_rt_new(const void *l, int64_t mr, int64_t mb, int64_t mres, int64_t mh, int64_t to, int64_t gr,
                           void *tls_ctx, MsObj *h, void (*ce)(void *), void **out, MsErr *err) {
  *out = NULL;
  ms_err_set(err, ms_string_empty());
  ServeRtShared *sh = ms_alloc_zeroed(sizeof *sh);
  atomic_init(&sh->refs, 1);
  sh->limits[0] = mr;
  sh->limits[1] = mb;
  sh->limits[2] = mres;
  sh->limits[3] = mh;
  sh->limits[4] = to;
  sh->limits[5] = gr;
  sh->has_tls = tls_ctx != NULL ? 1 : 0;
  sh->tls_ctx = ms_net_tls_ctx_retain((MsNetTlsCtx *)tls_ctx);
  sh->handler = h;
  sh->conn_entry = ce;
  ServeServing *sv = ms_alloc_zeroed(sizeof *sv);
  sv->shared = sh;
  sv->listener = msstd_net_handle_alias(l);
  *out = sv;
  return MS_STATUS_OK;
}
void *msstd_serve_rt_spec(void *o) { return shared_retain(((const ServeServing *)o)->shared); }
void ms_serve_rt_address_text(void *o, MsBytes *out) {
  if (o == NULL) {
    *out = (MsBytes){0};
    return;
  }
  ms_net_handle_text(((const ServeServing *)o)->listener, 0, out);
}
uint8_t msstd_serve_rt_accept(void *o, int64_t *out, MsErr *err) {
  *out = 0;
  if (o == NULL) return MS_STATUS_CLOSED;
  return msstd_net_listener_accept_raw(((const ServeServing *)o)->listener, 0, 0, out, err);
}
uint8_t msstd_serve_rt_worker_new(void *spec, void **out, MsErr *err) {
  *out = NULL;
  ms_err_set(err, ms_string_empty());
  ServeWorker *w = ms_alloc_zeroed(sizeof *w);
  w->shared = shared_retain((ServeRtShared *)spec);
  *out = w;
  return MS_STATUS_OK;
}
void msstd_serve_rt_worker_adopt(void *w_o, int64_t raw) {
  if (raw == 0) return;
  if (w_o == NULL) {
    msstd_net_pending_release(raw);
    return;
  }
  ServeWorker *w = (ServeWorker *)w_o;
  void *nc = NULL;
  MsErr err = {0};
  const uint8_t st = msstd_net_connection_adopt(raw, &nc, &err);
  ms_err_release(&err);
  if (st != MS_STATUS_OK) {
    msstd_net_pending_release(raw);
    return;
  }
  if (!worker_adopt_internal(w, nc)) {
    msstd_net_handle_close(nc);
    ms_net_handle_free(nc);
  }
}
void msstd_serve_rt_release(void *o) {
  if (o != NULL) msstd_net_handle_close(((const ServeServing *)o)->listener);
}

int64_t ms_serve_rt_conn_get(const void *p, int64_t which) {
  const ServeRtConn *c = p;
  if (which >= 0 && which <= 5) return c->worker->shared->limits[which];
  switch (which) {
    case 6: return c->worker->shared->has_tls;
    case 7: return c->h2 ? 1 : 0;
    case 9: return c->worker->closing ? 1 : 0;
    case 10: return c->eof ? 1 : 0;
    case 11: return c->cancelled ? 1 : 0;
    case 14: return (int64_t)(c->in.len - c->in_pos);
    default: return 0;
  }
}
void ms_serve_rt_conn_set(void *p, int64_t which, int64_t val) {
  ServeRtConn *c = p;
  if (which == 0) {
    c->idle = val != 0;
    if (c->idle) worker_notify(c->worker);
  } else if (which == 2 && val == 0 && c->net_conn != NULL) {
    ms_net_core_rouse_reader(ms_net_handle_core(c->net_conn));
  }
}
static uint8_t ms_serve_rt_conn_admit(void *p) {
  ServeRtShared *s = ((ServeRtConn *)p)->worker->shared;
  if (s->limits[0] < 0) return 1;
  if (atomic_fetch_add(&s->admitted, 1) < (size_t)s->limits[0]) return 1;
  atomic_fetch_sub(&s->admitted, 1);
  return 0;
}
static void ms_serve_rt_conn_unadmit(void *p) {
  ServeRtShared *s = ((ServeRtConn *)p)->worker->shared;
  if (s->limits[0] >= 0) atomic_fetch_sub(&s->admitted, 1);
}
uint8_t ms_serve_rt_conn_slot(void *p, uint8_t on) {
  if (on) return ms_serve_rt_conn_admit(p);
  ms_serve_rt_conn_unadmit(p);
  return 0;
}
uint8_t ms_serve_rt_conn_handshake(void *p) {
  ServeRtConn *c = p;
  ServeRtShared *s = c->worker->shared;
  if (s->has_tls == 0) return MS_STATUS_OK;
  const int64_t timeout_ns = s->limits[4];
  MsNetCore *core = ms_net_handle_core(c->net_conn);
  core->tls_ctx = ms_net_tls_ctx_retain(s->tls_ctx);
  MsErr err = {0};
  const uint8_t st = ms_net_tls_serve(core, timeout_ns < 0 ? HANDSHAKE_NS : timeout_ns, &err);
  ms_err_release(&err);
  if (st == MS_STATUS_OK) c->h2 = ms_span_is_text(ms_net_tls_alpn(core->tls), "h2");
  return st;
}
void msstd_serve_rt_conn_unread(const void *p, MsBytes *out) {
  const ServeRtConn *c = p;
  *out = c->in.ptr != NULL && c->in_pos < c->in.len
             ? ms_bytes_view(ms_span_of(c->in.ptr + c->in_pos, c->in.len - c->in_pos))
             : (MsBytes){0};
}
void ms_serve_rt_conn_consume(void *p, int64_t n) {
  ServeRtConn *c = p;
  if (n > 0) {
    c->in_pos += (size_t)n;
    if (c->in_pos >= c->in.len) {
      c->in.len = 0;
      c->in_pos = 0;
    }
  }
}
// The time left until an absolute deadline, or -1 for none.
static int64_t left_until(int64_t deadline_ns) {
  if (deadline_ns < 0) return -1;
  const int64_t l = deadline_ns - ms_sched_now();
  return l > 0 ? l : 0;
}
uint8_t ms_serve_rt_conn_fill(void *p, int64_t deadline_ns) {
  ServeRtConn *c = p;
  if (c->net_conn == NULL) return MS_STATUS_CLOSED;
  if (c->in_pos > 0) {
    const size_t k = c->in.len - c->in_pos;
    if (k > 0) memmove(c->in.ptr, c->in.ptr + c->in_pos, k);
    c->in.len = k;
    c->in_pos = 0;
  }
  MsErr err = {0};
  const uint8_t st = ms_net_connection_append(c->net_conn, left_until(deadline_ns), &c->in, &err);
  ms_err_release(&err);
  if (st == MS_STATUS_NONE) c->eof = true;
  return st;
}
uint8_t ms_serve_rt_conn_write_ptr(void *p, const uint8_t *ptr, int64_t len, int64_t deadline_ns) {
  if (len <= 0) return MS_STATUS_OK;
  ServeRtConn *c = p;
  const MsBytes view = ms_bytes_view(ms_span_of(ptr, (size_t)len));
  MsErr err = {0};
  const uint8_t st =
      msstd_net_connection_write_bytes(c->net_conn, &view, deadline_ns >= 0, left_until(deadline_ns), &err);
  ms_err_release(&err);
  return st;
}
static void conn_shutdown_write(void *p) {
  ServeRtConn *c = p;
  if (c->cancelled || c->net_conn == NULL) return;
  MsErr err = {0};
  (void)msstd_net_connection_shutdown_write(c->net_conn, &err);
  ms_err_release(&err);
}
static void conn_close(void *p) {
  ServeRtConn *c = p;
  if (c->net_conn != NULL) msstd_net_handle_close(c->net_conn);
}
void ms_serve_rt_conn_end(void *p, uint8_t close) {
  if (close)
    conn_close(p);
  else
    conn_shutdown_write(p);
}
void *msstd_serve_rt_conn_hijack(int64_t conn_addr) {
  ServeRtConn *c = (ServeRtConn *)(intptr_t)conn_addr;
  void *sock = c->net_conn;
  c->net_conn = NULL;
  if (c->hijacked != NULL) ms_net_handle_free(c->hijacked);
  c->hijacked = msstd_net_handle_alias(sock);
  ms_task_limit_current_at(MS_NO_DEADLINE);
  return sock;
}
uint8_t msstd_serve_rt_conn_take_hijacked(int64_t conn_addr, void **out, MsErr *err) {
  *out = NULL;
  ms_err_set(err, ms_string_empty());
  ServeRtConn *c = (ServeRtConn *)(intptr_t)conn_addr;
  if (c->hijacked == NULL) return MS_STATUS_NONE;
  *out = c->hijacked;
  c->hijacked = NULL;
  return MS_STATUS_OK;
}

typedef struct {
  ServeRtConn *conn;
  int64_t exchange_addr, deadline_ns, end;
} GuardReq;
typedef struct {
  ServeRtConn *conn;
  MsTaskHandle handler, watcher;
} PeerWatch;
void ms_serve_rt_task_join(uint64_t handle) {
  if (handle == 0) return;
  uint8_t out = 0;
  MsFaultText msg = {0};
  ms_shield_enter();
  (void)ms_task_join((MsTaskHandle)handle, &out, &msg);
  ms_shield_exit();
  ms_fault_text_free(&msg);
}
static void watch_peer_task(void *arg) {
  PeerWatch *pw = arg;
  if (ms_serve_rt_conn_fill(pw->conn, -1) == MS_STATUS_NONE) ms_task_cancel(pw->handler);
}
static void start_peer_watch(void *arg) {
  PeerWatch *pw = arg;
  if (!pw->conn->eof) pw->watcher = ms_task_spawn(watch_peer_task, pw, 0, 0);
}
static void guard_req_body(void *arg) {
  GuardReq *r = arg;
  if (r->deadline_ns >= 0) ms_task_limit_current_at(r->deadline_ns);
  HandlerClosure *hc = (HandlerClosure *)(void *)r->conn->worker->shared->handler;
  r->end = hc->code(hc, r->exchange_addr);
}
int32_t ms_serve_rt_call_handler(void *p, int64_t exchange_addr, int64_t deadline_ns, uint8_t watch_peer) {
  ServeRtConn *c = p;
  PeerWatch pw = {.conn = c, .handler = c->task, .watcher = 0};
  if (watch_peer != 0 && !c->eof) ms_task_on_park(start_peer_watch, &pw);
  GuardReq req = {.conn = c, .exchange_addr = exchange_addr, .deadline_ns = deadline_ns, .end = 0};
  MsFaultText msg = {0};
  const MsGuardStatus g = ms_guard_call(guard_req_body, &req, &msg);
  ms_task_on_park(NULL, NULL);
  if (deadline_ns >= 0) ms_task_limit_current_at(MS_NO_DEADLINE);
  if (pw.watcher != 0) {
    ms_task_cancel(pw.watcher);
    ms_serve_rt_task_join((uint64_t)pw.watcher);
  }
  int32_t failure = 3;
  if (g == MS_GUARD_OK)
    failure = req.end == 0 ? 0 : 1;
  else if (g == MS_GUARD_FAULT) {
    failure = 2;
    (void)fwrite("HTTP stream handler fault: ", 1, 27, stderr);
    (void)fwrite(msg.bytes, 1, msg.length, stderr);
    (void)fputc('\n', stderr);
  }
  ms_fault_text_free(&msg);
  if (!c->cancelled && (failure == 3 || ms_cancel_flag() != 0)) ms_cancel_set_task(0);
  return failure;
}

uint64_t ms_serve_rt_spawn(void (*entry)(void *), void *arg, uint8_t detached) {
  return ms_task_spawn(entry, arg, detached != 0 ? (MS_SPAWN_DETACHED | MS_SPAWN_FRONT) : 0u, 0);
}
int32_t ms_serve_rt_token_park_at(uint64_t token, int64_t deadline_ns) {
  const uint32_t r = ms_token_park_at(token, deadline_ns < 0 ? MS_NO_DEADLINE : deadline_ns);
  if ((r & MS_WAIT_CANCELLED) != 0) return 2;
  return (r & MS_WAIT_TIMEOUT) != 0 ? 1 : 0;
}
