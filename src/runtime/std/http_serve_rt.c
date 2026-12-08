/* runtime/std/http_serve_rt.c: scheduler stealing, guarded dispatch, net/TLS primitives, and nghttp2 trampolines. */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <nghttp2/nghttp2.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <uv.h>
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/list.h"
#include "base/string.h"
#include "runtime/core/isolate.h"
#include "runtime/core/obj.h"
#include "runtime/core/release.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/core/watch.h"
#include "runtime/core/worker.h"
#include "runtime/std/net_rt.h"
#include "runtime/sys/spin.h"

int64_t ms_serve_realtime_seconds(void);
int64_t ms_serve_deadline_after(int64_t timeout_ns);
int64_t ms_serve_ptr_to_int(const void *p);
void *ms_serve_int_to_ptr(int64_t v);
uint8_t msstd_serve_rt_new(const MsObj *listener, int64_t max_requests, int64_t max_body, int64_t max_response,
                           int64_t max_header, int64_t timeout_ns, int64_t grace_ns, void *tls_ctx, MsObj *handler,
                           void (*conn_entry)(void *), void (*h2_drop)(void *), MsObj **out, MsString *err);
MsObj *msstd_serve_rt_spec(const MsObj *serving);
void msstd_serve_rt_address(const MsObj *serving, MsString *out);
uint8_t msstd_serve_rt_accept(const MsObj *serving, MsObj **out, MsString *err);
uint8_t msstd_serve_rt_worker_new(const MsObj *spec, MsObj **out, MsString *err);
void msstd_serve_rt_worker_adopt(const MsObj *worker, const MsObj *accepted);
void msstd_serve_rt_worker_close(const MsObj *worker);
void msstd_serve_rt_release(const MsObj *serving);
int64_t ms_serve_rt_conn_get(const void *c, int64_t which);
void ms_serve_rt_conn_set(void *c, int64_t which, int64_t val);
uint8_t ms_serve_rt_conn_admit(void *c);
void ms_serve_rt_conn_unadmit(void *c);
void ms_serve_rt_conn_idle_list(void *c);
uint8_t ms_serve_rt_conn_idle_unlist(void *c);
uint8_t ms_serve_rt_conn_handshake(void *c, int64_t timeout_ns);
void msstd_serve_rt_conn_unread(const void *c, MsBytes *out);
void ms_serve_rt_conn_consume(void *c, int64_t n);
uint8_t ms_serve_rt_conn_fill(void *c, int64_t deadline_ns);
uint8_t ms_serve_rt_conn_write_ptr(void *c, const uint8_t *ptr, int64_t len, int64_t deadline_ns);
void ms_serve_rt_conn_shutdown_write(void *c);
void ms_serve_rt_conn_drain_peer(void *c);
void ms_serve_rt_conn_close(void *c);
MsObj *msstd_serve_rt_conn_hijack(int64_t conn_addr);
uint8_t msstd_serve_rt_conn_take_hijacked(int64_t conn_addr, MsObj **out, MsString *err);
int32_t ms_serve_rt_call_handler(void *c, int64_t exchange_addr, int64_t deadline_ns, uint8_t watch_peer);
void *ms_serve_slots_new(void);
void ms_serve_slots_free(void *p);
void msstd_serve_slot_swap_bb(void *p, int64_t idx, MsBytes *val);
void msstd_serve_slot_swap_ints(void *p, int64_t idx, MsList *val);
void msstd_serve_slot_swap_str(void *p, int64_t idx, MsString *val);
void msstd_serve_slot_clone_bb(const void *p, int64_t idx, MsBytes *out);
void msstd_serve_slot_clone_ints(const void *p, int64_t idx, MsList *out);
void msstd_serve_slot_clone_str(const void *p, int64_t idx, MsString *out);
void msstd_serve_copy_bb(const void *src, int64_t len, MsBytes *out);
void msstd_serve_copy_ints(const void *src, int64_t len, MsList *out);
void msstd_serve_copy_str(const void *src, int64_t len, MsString *out);
void *ms_serve_rt_conn_take_h2(void *c);
void ms_serve_rt_conn_set_h2_state(void *c, void *session, void *ng_session, uint64_t writer_token);
uint64_t ms_serve_rt_spawn(void (*entry)(void *), void *arg, uint8_t detached);
void ms_serve_rt_task_cancel(uint64_t handle);
void ms_serve_rt_task_join(uint64_t handle);
uint64_t ms_serve_rt_token_new(void);
int32_t ms_serve_rt_token_park_at(uint64_t token, int64_t deadline_ns);
void ms_serve_rt_token_post(uint64_t token);
void ms_serve_rt_token_free(uint64_t token);
void ms_serve_rt_shield_enter(void);
void ms_serve_rt_shield_exit(void);
typedef int32_t (*MsH2OnHeaderFn)(void *user, int32_t stream_id, const uint8_t *name, size_t namelen, const uint8_t *val, size_t valuelen);
typedef int64_t (*MsH2ReadFn)(void *user, int32_t stream_id, uint8_t *buf, size_t length, uint32_t *data_flags, void *source_ptr);
void ms_serve_h2_set_on_header(void *callbacks, MsH2OnHeaderFn fn);
int32_t ms_serve_h2_submit_response(void *ng_session, int32_t stream_id, const void *nva, size_t nvlen, void *source_ptr, MsH2ReadFn read_fn);
static const int64_t HANDSHAKE_NS = 10LL * 1000 * 1000 * 1000, DRAIN_NS = 50LL * 1000 * 1000;
enum { EMPTY_BACKOFF_TICKS = 20, DRAIN_BYTES = 4096 };
typedef struct { MsObj header; int64_t (*code)(void *, int64_t); } HandlerClosure;
typedef struct ServeRtConn ServeRtConn;
typedef struct ServeWorker ServeWorker;
typedef struct ServeIdle ServeIdle;
typedef struct {
  atomic_uint refs; int64_t limits[6]; uint8_t has_tls; atomic_size_t admitted;
  MsNetTlsCtx *tls_ctx; MsObj *handler; void (*conn_entry)(void *); void (*h2_drop)(void *);
} ServeRtShared;
typedef struct { MsObj header; ServeRtShared *shared; MsObj *listener; } ServeServing;
typedef struct { MsObj header; ServeRtShared *shared; } ServeSpec;
typedef struct { MsObj header; int64_t raw; } ServeAccepted;
struct ServeIdle {
  atomic_int refs; ServeRtShared *shared; uint32_t isolate; MsSpin lock; ServeWorker *worker;
  ServeRtConn **listed; size_t count, capacity; atomic_size_t waiting; atomic_bool taking, found_last; atomic_uint_fast64_t not_before;
};
struct ServeWorker { MsObj header; ServeRtShared *shared; ServeIdle *idle; ServeRtConn *conns; size_t count; uint64_t closer; bool closing; };
struct ServeRtConn {
  ServeWorker *worker; MsObj *net_conn, *hijacked; MsBytes in; size_t in_pos; MsTaskHandle task;
  ServeRtConn *prev, *next; size_t listed_at; void *h2_session; nghttp2_session *h2_ng; uint64_t h2_writer_token;
  atomic_bool h2_writer_parked, h2_handed; atomic_int_fast64_t h2_active_streams;
  bool h2, resumed, idle, idle_swept, listed, taken, eof, cancelled;
};
static MsObj *mutable_obj(const MsObj *o) { return (MsObj *)(uintptr_t)o; }
int64_t ms_serve_realtime_seconds(void) { uv_timeval64_t tv; return uv_gettimeofday(&tv) == 0 ? (int64_t)tv.tv_sec : 0; }
int64_t ms_serve_deadline_after(int64_t t) { return t < 0 ? -1 : ms_sched_deadline_after(t); }
int64_t ms_serve_ptr_to_int(const void *p) { return (int64_t)(intptr_t)p; }
void *ms_serve_int_to_ptr(int64_t v) { return (void *)(intptr_t)v; }
static ServeRtShared *shared_retain(ServeRtShared *s) { atomic_fetch_add(&s->refs, 1); return s; }
static void shared_release(ServeRtShared *s) {
  if (s == NULL || atomic_fetch_sub(&s->refs, 1) != 1) return;
  if (s->handler != NULL) msrt_obj_drop(s->handler);
  ms_net_tls_ctx_release(s->tls_ctx); ms_free(s);
}
static void idle_release(ServeIdle *i) { if (atomic_fetch_sub(&i->refs, 1) == 1) { ms_free(i->listed); ms_free(i); } }
static struct { MsSpin lock; ServeIdle **all; size_t count, capacity; } g_reg;
typedef struct { MsObj *net_conn; MsBytes first; void *h2_session; } TakeItem;
typedef struct { ServeIdle *from, *to; } TakeReq;
static bool worker_adopt_internal(ServeWorker *w, MsObj *net_conn, bool h2, MsBytes first, void *h2_session, bool resumed);
static void take_entry(void *arg) {
  TakeReq *req = arg; ServeIdle *from = req->from, *to = req->to; ms_free(req);
  size_t cap = atomic_load(&from->waiting);
  if (cap < 16) cap = 16;
  TakeItem *const batch = ms_alloc(cap * sizeof *batch);
  size_t found = 0;
  ms_spin_lock(&from->lock);
  for (size_t i = 0; i < from->count && found < cap;) {
    ServeRtConn *c = from->listed[i];
    if (c->h2 && (!atomic_load(&c->h2_writer_parked) || atomic_load(&c->h2_active_streams) != 0 ||
                  c->h2_ng == NULL || nghttp2_session_want_write(c->h2_ng))) { i++; continue; }
    MsBytes first = {0};
    if (!ms_net_core_steal_read(ms_net_handle_core(c->net_conn), &first)) { i++; continue; }
    c->taken = true; c->listed = false;
    void *sess = c->h2 ? c->h2_session : NULL;
    uint64_t wtok = c->h2 ? c->h2_writer_token : 0;
    if (c->h2) { atomic_store(&c->h2_handed, true); c->h2_session = NULL; c->h2_ng = NULL; }
    batch[found++] = (TakeItem){.net_conn = c->net_conn, .first = first, .h2_session = sess};
    if (i < --from->count) { from->listed[i] = from->listed[from->count]; from->listed[i]->listed_at = i; }
    if (wtok != 0) ms_token_post_remote(wtok, 0);
  }
  atomic_store(&from->waiting, from->count);
  ms_spin_unlock(&from->lock);
  ms_spin_lock(&to->lock); ServeWorker *w = to->worker; ms_spin_unlock(&to->lock);
  for (size_t i = 0; i < found; i++) {
    if (w == NULL || w->closing || !worker_adopt_internal(w, batch[i].net_conn, batch[i].h2_session != NULL,
                                                            batch[i].first, batch[i].h2_session, true)) {
      ms_bytes_free(&batch[i].first);
      if (batch[i].h2_session != NULL) to->shared->h2_drop(batch[i].h2_session);
      msstd_net_connection_close(batch[i].net_conn); msrt_obj_drop(batch[i].net_conn);
    }
  }
  ms_free(batch);
  atomic_store(&from->found_last, found > 0);
  atomic_store(&from->not_before, ms_watch_epoch() + (found > 0 ? 0 : EMPTY_BACKOFF_TICKS));
  atomic_store(&from->taking, false);
  idle_release(from); idle_release(to);
}
static void take_mail(MsMail *m) {
  TakeReq *r = ms_alloc(sizeof *r); r->from = m->p; r->to = (ServeIdle *)(uintptr_t)(const void *)m->q; ms_free(m);
  MsTaskStatus st = MS_TASK_OK;
  if (ms_task_spawn(take_entry, r, MS_SPAWN_DETACHED, 0, &st) == 0) {
    atomic_store(&r->from->taking, false); idle_release(r->from); idle_release(r->to); ms_free(r);
  }
}
static void take_discard(MsMail *m) {
  ServeIdle *f = m->p; atomic_store(&f->taking, false); idle_release(f); idle_release((ServeIdle *)(uintptr_t)(const void *)m->q);
}
static bool steal_hook(MsWatchLook look, uint64_t resting) {
  bool asked = false;
  ms_spin_lock(&g_reg.lock);
  for (size_t i = 0; i < g_reg.count; i++) {
    ServeIdle *h = g_reg.all[i];
    if (atomic_load(&h->waiting) == 0 || atomic_load(&h->taking) ||
        !ms_watch_held_up(look, resting, h->isolate) || look.now < atomic_load(&h->not_before)) continue;
    ServeIdle *peer = NULL;
    for (size_t j = 0; j < g_reg.count; j++) {
      ServeIdle *p = g_reg.all[j];
      if (p != h && p->shared == h->shared && (resting >> p->isolate & 1) != 0) { peer = p; break; }
    }
    if (peer == NULL) continue;
    atomic_store(&h->taking, true); atomic_fetch_add(&h->refs, 1); atomic_fetch_add(&peer->refs, 1);
    MsMail *m = ms_alloc_zeroed(sizeof *m); m->kind = MS_MAIL_IDLE; m->from = MS_NO_ISOLATE; m->p = h; m->q = peer;
    if (ms_isolate_post(peer->isolate, m)) { asked = asked || atomic_load(&h->found_last); /* look often only while takes keep finding connections */ continue; }
    ms_free(m); atomic_store(&h->taking, false); idle_release(h); idle_release(peer);
  }
  ms_spin_unlock(&g_reg.lock);
  return asked;
}
static void release_registry(void) {
  ms_spin_lock(&g_reg.lock);
  if (g_reg.count == 0) { ms_free(g_reg.all); g_reg.all = NULL; g_reg.capacity = 0; }
  ms_spin_unlock(&g_reg.lock);
}
static ServeIdle *idle_open(ServeWorker *w) {
  if (ms_workers_limit() <= 1 || ms_isolate_self() == MS_NO_ISOLATE) return NULL;
  static const MsMailKindOps ops = {.handle = take_mail, .discard = take_discard};
  ms_isolate_set_mail_kind(MS_MAIL_IDLE, &ops); ms_release_at_exit(release_registry);
  if (!ms_watch_add_hook(steal_hook)) return NULL;
  ServeIdle *idle = ms_alloc_zeroed(sizeof *idle);
  atomic_init(&idle->refs, 2); idle->shared = w->shared; idle->isolate = ms_isolate_self(); idle->worker = w;
  ms_spin_lock(&g_reg.lock);
  if (g_reg.count == g_reg.capacity) {
    g_reg.capacity = g_reg.capacity == 0 ? 8 : g_reg.capacity * 2;
    g_reg.all = ms_realloc(g_reg.all, g_reg.capacity * sizeof *g_reg.all);
  }
  g_reg.all[g_reg.count++] = idle;
  ms_spin_unlock(&g_reg.lock);
  return idle;
}
static void idle_close(ServeIdle *idle) {
  if (idle == NULL) return;
  ms_spin_lock(&idle->lock); idle->worker = NULL; ms_spin_unlock(&idle->lock);
  bool drop_reg = false;
  ms_spin_lock(&g_reg.lock);
  for (size_t i = 0; i < g_reg.count; i++) if (g_reg.all[i] == idle) { g_reg.all[i] = g_reg.all[--g_reg.count]; drop_reg = true; break; }
  ms_spin_unlock(&g_reg.lock);
  if (drop_reg) idle_release(idle);
  idle_release(idle);
}
static void worker_notify(ServeWorker *w) {
  if (w->closer != 0) { const uint64_t c = w->closer; w->closer = 0; ms_token_post(c, 0); }
}
static void conn_task(void *arg) {
  ServeRtConn *c = arg; MsFaultText msg = {0};
  (void)ms_guard_call(c->worker->shared->conn_entry, c, &msg);
  ms_fault_text_free(&msg);
  if (c->hijacked != NULL) { msrt_obj_drop(c->hijacked); c->hijacked = NULL; }
  if (ms_serve_rt_conn_idle_unlist(c) == 0 && c->net_conn != NULL) { msstd_net_connection_close(c->net_conn); msrt_obj_drop(c->net_conn); }
  if (c->h2_session != NULL) c->worker->shared->h2_drop(c->h2_session);
  ServeWorker *w = c->worker;
  if (c->prev != NULL) c->prev->next = c->next; else w->conns = c->next;
  if (c->next != NULL) c->next->prev = c->prev;
  w->count--; worker_notify(w); ms_bytes_free(&c->in); ms_free(c);
}
static bool worker_adopt_internal(ServeWorker *w, MsObj *net_conn, bool h2, MsBytes first, void *h2_session, bool resumed) {
  ServeRtConn *c = ms_alloc_zeroed(sizeof *c);
  c->worker = w; c->net_conn = net_conn; c->in = first; c->h2 = h2 || h2_session != NULL;
  c->h2_session = h2_session; c->resumed = resumed; c->next = w->conns;
  if (c->next != NULL) c->next->prev = c;
  w->conns = c; w->count++;
  MsTaskStatus st = MS_TASK_OK;
  c->task = ms_task_spawn(conn_task, c, MS_SPAWN_DETACHED, 0, &st);
  if (c->task == 0) {
    w->conns = c->next; if (w->conns != NULL) w->conns->prev = NULL;
    w->count--; worker_notify(w); ms_free(c); return false;
  }
  return true;
}
static void serving_drop(MsObj *o) {
  ServeServing *s = (ServeServing *)(void *)o;
  msstd_net_listener_close(s->listener); s->listener->drop(s->listener); shared_release(s->shared); ms_free(s);
}
static void spec_drop(MsObj *o) { ServeSpec *s = (ServeSpec *)(void *)o; shared_release(s->shared); ms_free(s); }
static MsObj *spec_clone(MsObj *o) {
  ServeSpec *c = ms_alloc_zeroed(sizeof *c);
  c->header = (MsObj){.clone = spec_clone, .drop = spec_drop};
  c->shared = shared_retain(((ServeSpec *)(void *)o)->shared);
  return &c->header;
}
static void worker_drop(MsObj *o) { msstd_serve_rt_worker_close(o); ms_free(o); }
static void accepted_drop(MsObj *o) { msstd_net_pending_release(((ServeAccepted *)(void *)o)->raw); ms_free(o); }

uint8_t msstd_serve_rt_new(const MsObj *listener, int64_t max_requests, int64_t max_body, int64_t max_response,
                           int64_t max_header, int64_t timeout_ns, int64_t grace_ns, void *tls_ctx, MsObj *handler,
                           void (*conn_entry)(void *), void (*h2_drop)(void *), MsObj **out, MsString *err) {
  *err = ms_string_empty();
  ServeRtShared *sh = ms_alloc_zeroed(sizeof *sh);
  atomic_init(&sh->refs, 1);
  sh->limits[0] = max_requests; sh->limits[1] = max_body; sh->limits[2] = max_response;
  sh->limits[3] = max_header; sh->limits[4] = timeout_ns; sh->limits[5] = grace_ns;
  sh->has_tls = tls_ctx != NULL ? 1 : 0;
  sh->tls_ctx = ms_net_tls_ctx_retain((MsNetTlsCtx *)tls_ctx);
  sh->handler = handler; sh->conn_entry = conn_entry; sh->h2_drop = h2_drop;
  ServeServing *sv = ms_alloc_zeroed(sizeof *sv);
  sv->header.drop = serving_drop; sv->shared = sh; sv->listener = msstd_net_listener_share(listener);
  *out = &sv->header;
  return MS_STATUS_OK;
}
MsObj *msstd_serve_rt_spec(const MsObj *o) {
  ServeSpec *c = ms_alloc_zeroed(sizeof *c);
  c->header = (MsObj){.clone = spec_clone, .drop = spec_drop};
  c->shared = shared_retain(((const ServeServing *)(const void *)o)->shared);
  return &c->header;
}
void msstd_serve_rt_address(const MsObj *o, MsString *out) { msstd_net_listener_address(((const ServeServing *)(const void *)o)->listener, out); }
uint8_t msstd_serve_rt_accept(const MsObj *o, MsObj **out, MsString *err) {
  int64_t raw = 0;
  const uint8_t st = msstd_net_listener_accept_raw(((const ServeServing *)(const void *)o)->listener, 0, 0, &raw, err);
  if (st != MS_STATUS_OK) return st;
  ServeAccepted *a = ms_alloc_zeroed(sizeof *a); a->header.drop = accepted_drop; a->raw = raw; *out = &a->header;
  return MS_STATUS_OK;
}
uint8_t msstd_serve_rt_worker_new(const MsObj *spec, MsObj **out, MsString *err) {
  *err = ms_string_empty();
  ServeWorker *w = ms_alloc_zeroed(sizeof *w); w->header.drop = worker_drop;
  w->shared = shared_retain(((const ServeSpec *)(const void *)spec)->shared); w->idle = idle_open(w);
  *out = &w->header;
  return MS_STATUS_OK;
}
void msstd_serve_rt_worker_adopt(const MsObj *w_o, const MsObj *a_o) {
  ServeWorker *w = (ServeWorker *)(void *)mutable_obj(w_o); ServeAccepted *a = (ServeAccepted *)(void *)mutable_obj(a_o);
  const int64_t raw = a->raw; if (raw == 0) return;
  a->raw = 0;
  MsObj *nc = NULL; MsString err = ms_string_empty();
  const uint8_t st = msstd_net_connection_adopt(raw, &nc, &err); ms_string_release(&err);
  if (st != MS_STATUS_OK) { msstd_net_pending_release(raw); return; }
  if (!worker_adopt_internal(w, nc, false, (MsBytes){0}, NULL, false)) { msstd_net_connection_close(nc); msrt_obj_drop(nc); }
}
void msstd_serve_rt_worker_close(const MsObj *w_o) {
  ServeWorker *w = (ServeWorker *)(void *)mutable_obj(w_o); if (w->shared == NULL) return;
  w->closing = true;
  const int64_t g = w->shared->limits[5], deadline = g < 0 ? MS_NO_DEADLINE : ms_sched_deadline_after(g),
                wait_until = deadline == MS_NO_DEADLINE ? -1 : deadline;
  for (;;) {
    for (;;) {
      ServeRtConn *c = w->conns; while (c != NULL && (c->idle_swept || !c->idle)) c = c->next;
      if (c == NULL) break;
      c->idle_swept = true;
      if (ms_serve_rt_conn_idle_unlist(c) == 0 && c->net_conn != NULL) msstd_net_connection_close(c->net_conn);
    }
    if (w->count == 0 || ms_sched_now() >= deadline) break;
    w->closer = ms_task_wait_word(); const uint32_t wr = ms_task_park_word(wait_until, false); w->closer = 0;
    if (wr == MS_WAIT_CANCELLED) break;
  }
  for (;;) {
    ServeRtConn *c = w->conns; while (c != NULL && c->cancelled) c = c->next;
    if (c == NULL) break;
    c->cancelled = true; ms_task_cancel(c->task);
    if (ms_serve_rt_conn_idle_unlist(c) == 0 && c->net_conn != NULL) msstd_net_connection_close(c->net_conn);
  }
  ms_shield_enter();
  while (w->count > 0) { w->closer = ms_task_wait_word(); (void)ms_task_park_word(-1, false); w->closer = 0; }
  ms_shield_exit();
  idle_close(w->idle); w->idle = NULL; shared_release(w->shared); w->shared = NULL;
}
void msstd_serve_rt_release(const MsObj *o) { msstd_net_listener_close(((const ServeServing *)(const void *)o)->listener); }

int64_t ms_serve_rt_conn_get(const void *p, int64_t which) {
  const ServeRtConn *c = p;
  if (which >= 0 && which <= 5) return c->worker->shared->limits[which];
  switch (which) {
  case 6: return c->worker->shared->has_tls;
  case 7: return c->h2 ? 1 : 0;
  case 8: return c->resumed ? 1 : 0;
  case 9: return c->worker->closing ? 1 : 0;
  case 10: return c->eof ? 1 : 0;
  case 11: return c->cancelled ? 1 : 0;
  case 12: return c->taken ? 1 : 0;
  case 13: return atomic_load(&c->h2_handed) ? 1 : 0;
  case 14: return (int64_t)(c->in.len - c->in_pos);
  default: return 0;
  }
}
void ms_serve_rt_conn_set(void *p, int64_t which, int64_t val) {
  ServeRtConn *c = p;
  if (which == 0) { c->idle = val != 0; if (c->idle) worker_notify(c->worker); }
  else if (which == 1) atomic_store(&c->h2_writer_parked, val != 0);
  else if (which == 2) atomic_store(&c->h2_active_streams, val);
}
uint8_t ms_serve_rt_conn_admit(void *p) {
  ServeRtShared *s = ((ServeRtConn *)p)->worker->shared;
  if (s->limits[0] < 0) return 1;
  if (atomic_fetch_add(&s->admitted, 1) < (size_t)s->limits[0]) return 1;
  atomic_fetch_sub(&s->admitted, 1); return 0;
}
void ms_serve_rt_conn_unadmit(void *p) {
  ServeRtShared *s = ((ServeRtConn *)p)->worker->shared;
  if (s->limits[0] >= 0) atomic_fetch_sub(&s->admitted, 1);
}
void ms_serve_rt_conn_idle_list(void *p) {
  ServeRtConn *c = p; ServeIdle *idle = c->worker->idle;
  if (idle == NULL || c->listed) return;
  ms_net_core_set_stealable(ms_net_handle_core(c->net_conn), true);
  ms_spin_lock(&idle->lock);
  if (idle->count == idle->capacity) {
    idle->capacity = idle->capacity == 0 ? 16 : idle->capacity * 2;
    idle->listed = ms_realloc(idle->listed, idle->capacity * sizeof *idle->listed);
  }
  c->listed_at = idle->count; idle->listed[idle->count++] = c; c->listed = true;
  atomic_store(&idle->waiting, idle->count);
  ms_spin_unlock(&idle->lock);
}
uint8_t ms_serve_rt_conn_idle_unlist(void *p) {
  ServeRtConn *c = p; ServeIdle *idle = c->worker->idle;
  if (idle == NULL) return c->taken ? 1 : 0;
  ms_spin_lock(&idle->lock);
  if (c->listed) {
    if (c->listed_at < --idle->count) { idle->listed[c->listed_at] = idle->listed[idle->count]; idle->listed[c->listed_at]->listed_at = c->listed_at; }
    c->listed = false; atomic_store(&idle->waiting, idle->count);
  }
  const bool taken = c->taken;
  ms_spin_unlock(&idle->lock);
  if (!taken && c->net_conn != NULL) ms_net_core_set_stealable(ms_net_handle_core(c->net_conn), false);
  return taken ? 1 : 0;
}
uint8_t ms_serve_rt_conn_handshake(void *p, int64_t timeout_ns) {
  ServeRtConn *c = p; ServeRtShared *s = c->worker->shared;
  if (s->has_tls == 0 || c->resumed) return MS_STATUS_OK;
  MsNetCore *core = ms_net_handle_core(c->net_conn);
  core->tls_ctx = ms_net_tls_ctx_retain(s->tls_ctx);
  MsString err = ms_string_empty();
  const uint8_t st = ms_net_tls_serve(core, timeout_ns < 0 ? HANDSHAKE_NS : timeout_ns, &err);
  ms_string_release(&err);
  if (st == MS_STATUS_OK) c->h2 = ms_span_is_text(ms_net_tls_alpn(core->tls), "h2");
  return st;
}
void msstd_serve_rt_conn_unread(const void *p, MsBytes *out) {
  const ServeRtConn *c = p;
  *out = c->in.ptr != NULL && c->in_pos < c->in.len ? ms_bytes_view(ms_span_of(c->in.ptr + c->in_pos, c->in.len - c->in_pos)) : (MsBytes){0};
}
void ms_serve_rt_conn_consume(void *p, int64_t n) {
  ServeRtConn *c = p; if (n <= 0) return;
  c->in_pos += (size_t)n; if (c->in_pos >= c->in.len) { c->in.len = 0; c->in_pos = 0; }
}
uint8_t ms_serve_rt_conn_fill(void *p, int64_t deadline_ns) {
  ServeRtConn *c = p;
  if (c->in_pos > 0) {
    const size_t k = c->in.len - c->in_pos; if (k > 0) memmove(c->in.ptr, c->in.ptr + c->in_pos, k);
    c->in.len = k; c->in_pos = 0;
  }
  int64_t t = -1;
  if (deadline_ns >= 0) { const int64_t l = deadline_ns - ms_sched_now(); t = l > 0 ? l : 0; }
  MsString err = ms_string_empty(); const uint8_t st = ms_net_connection_append(c->net_conn, t, &c->in, &err);
  ms_string_release(&err); if (st == MS_STATUS_NONE) c->eof = true;
  return st;
}
uint8_t ms_serve_rt_conn_write_ptr(void *p, const uint8_t *ptr, int64_t len, int64_t deadline_ns) {
  if (len <= 0) return MS_STATUS_OK;
  ServeRtConn *c = p; int64_t t = 0; uint8_t ht = 0;
  if (deadline_ns >= 0) { const int64_t l = deadline_ns - ms_sched_now(); t = l > 0 ? l : 0; ht = 1; }
  const MsBytes view = ms_bytes_view(ms_span_of(ptr, (size_t)len));
  MsString err = ms_string_empty();
  const uint8_t st = msstd_net_connection_write_bytes(c->net_conn, &view, ht, t, &err);
  ms_string_release(&err); return st;
}
void ms_serve_rt_conn_shutdown_write(void *p) {
  ServeRtConn *c = p; if (c->cancelled || c->net_conn == NULL) return;
  MsString err = ms_string_empty(); (void)msstd_net_connection_shutdown_write(c->net_conn, &err); ms_string_release(&err);
}
void ms_serve_rt_conn_drain_peer(void *p) {
  ServeRtConn *c = p; if (c->cancelled || c->net_conn == NULL) return;
  ms_serve_rt_conn_shutdown_write(c);
  const int64_t dl = ms_sched_deadline_after(DRAIN_NS);
  for (size_t d = 0; d < DRAIN_BYTES && !c->eof;) {
    const size_t before = c->in.len;
    if (ms_serve_rt_conn_fill(c, dl) != MS_STATUS_OK) break;
    d += c->in.len - before; c->in.len = 0; c->in_pos = 0;
  }
}
void ms_serve_rt_conn_close(void *p) { ServeRtConn *c = p; if (c->net_conn != NULL) msstd_net_connection_close(c->net_conn); }
MsObj *msstd_serve_rt_conn_hijack(int64_t conn_addr) {
  ServeRtConn *c = (ServeRtConn *)(intptr_t)conn_addr;
  MsObj *sock = c->net_conn; c->net_conn = NULL;
  if (c->hijacked != NULL) msrt_obj_drop(c->hijacked);
  c->hijacked = msstd_net_connection_alias(sock); ms_task_limit_current_at(MS_NO_DEADLINE);
  return sock;
}
uint8_t msstd_serve_rt_conn_take_hijacked(int64_t conn_addr, MsObj **out, MsString *err) {
  *err = ms_string_empty();
  ServeRtConn *c = (ServeRtConn *)(intptr_t)conn_addr;
  if (c->hijacked == NULL) return MS_STATUS_NONE;
  *out = c->hijacked; c->hijacked = NULL; return MS_STATUS_OK;
}

typedef struct { ServeRtConn *conn; int64_t exchange_addr, deadline_ns, end; } GuardReq;
typedef struct { ServeRtConn *conn; MsTaskHandle handler, watcher; } PeerWatch;
static void watch_peer_task(void *arg) { PeerWatch *pw = arg; if (ms_serve_rt_conn_fill(pw->conn, -1) == MS_STATUS_NONE) ms_task_cancel(pw->handler); }
static void start_peer_watch(void *arg) { PeerWatch *pw = arg; MsTaskStatus st = MS_TASK_OK; if (!pw->conn->eof) pw->watcher = ms_task_spawn(watch_peer_task, pw, 0, 0, &st); }
static void guard_req_body(void *arg) {
  GuardReq *r = arg; if (r->deadline_ns >= 0) ms_task_limit_current_at(r->deadline_ns);
  HandlerClosure *hc = (HandlerClosure *)(void *)r->conn->worker->shared->handler; r->end = hc->code(hc, r->exchange_addr);
}
int32_t ms_serve_rt_call_handler(void *p, int64_t exchange_addr, int64_t deadline_ns, uint8_t watch_peer) {
  ServeRtConn *c = p; PeerWatch pw = {.conn = c, .handler = c->task, .watcher = 0};
  if (watch_peer != 0 && !c->eof) ms_task_on_park(start_peer_watch, &pw);
  GuardReq req = {.conn = c, .exchange_addr = exchange_addr, .deadline_ns = deadline_ns, .end = 0};
  MsFaultText msg = {0}; const MsGuardStatus g = ms_guard_call(guard_req_body, &req, &msg);
  ms_task_on_park(NULL, NULL);
  if (deadline_ns >= 0) ms_task_limit_current_at(MS_NO_DEADLINE);
  if (pw.watcher != 0) {
    uint8_t ign = 0; MsFaultText imsg = {0}; ms_task_cancel(pw.watcher);
    ms_shield_enter(); (void)ms_task_join(pw.watcher, &ign, &imsg); ms_shield_exit(); ms_fault_text_free(&imsg);
  }
  int32_t failure = 3;
  if (g == MS_GUARD_OK) failure = req.end == 0 ? 0 : 1;
  else if (g == MS_GUARD_FAULT) {
    failure = 2; (void)fwrite("HTTP stream handler fault: ", 1, 27, stderr);
    (void)fwrite(msg.bytes, 1, msg.length, stderr); (void)fputc('\n', stderr);
  }
  ms_fault_text_free(&msg);
  if (!c->cancelled && (failure == 3 || ms_cancel_flag() != 0)) ms_cancel_set_task(0);
  return failure;
}

void *ms_serve_rt_conn_take_h2(void *p) { ServeRtConn *c = p; void *s = c->h2_session; c->h2_session = NULL; return s; }
void ms_serve_rt_conn_set_h2_state(void *p, void *session, void *ng_session, uint64_t wtok) {
  ServeRtConn *c = p; c->h2_session = session; c->h2_ng = ng_session; c->h2_writer_token = wtok; atomic_store(&c->h2_handed, false);
}
uint64_t ms_serve_rt_spawn(void (*entry)(void *), void *arg, uint8_t detached) {
  MsTaskStatus st = MS_TASK_OK; return ms_task_spawn(entry, arg, detached != 0 ? (MS_SPAWN_DETACHED | MS_SPAWN_FRONT) : 0u, 0, &st);
}
void ms_serve_rt_task_cancel(uint64_t handle) { ms_task_cancel((MsTaskHandle)handle); }
void ms_serve_rt_task_join(uint64_t handle) {
  if (handle == 0) return;
  uint8_t out = 0; MsFaultText msg = {0}; ms_shield_enter(); (void)ms_task_join((MsTaskHandle)handle, &out, &msg); ms_shield_exit(); ms_fault_text_free(&msg);
}
uint64_t ms_serve_rt_token_new(void) { return ms_token_new(0); }
int32_t ms_serve_rt_token_park_at(uint64_t token, int64_t deadline_ns) {
  int64_t t = -1;
  if (deadline_ns >= 0) { const int64_t l = deadline_ns - ms_sched_now(); t = l > 0 ? l : 0; }
  uint64_t v = 0; uint32_t r = 0; (void)ms_token_park(token, t, &v, &r);
  if ((r & MS_WAIT_CANCELLED) != 0) return 2;
  return (r & MS_WAIT_TIMEOUT) != 0 ? 1 : 0;
}
void ms_serve_rt_token_post(uint64_t token) { if (token != 0) ms_token_post(token, 0); }
void ms_serve_rt_token_free(uint64_t token) { if (token != 0) (void)ms_token_free(token); }
void ms_serve_rt_shield_enter(void) { ms_shield_enter(); }
void ms_serve_rt_shield_exit(void) { ms_shield_exit(); }
static atomic_uintptr_t g_h2_on_header, g_h2_read_cb;
static int trampoline_on_header(nghttp2_session *s, const nghttp2_frame *f, const uint8_t *n, size_t nl,
                                const uint8_t *v, size_t vl, uint8_t fl, void *user) {
  (void)s; (void)fl;
  if (f->hd.type != NGHTTP2_HEADERS || f->headers.cat != NGHTTP2_HCAT_REQUEST) return 0;
  MsH2OnHeaderFn fn = (MsH2OnHeaderFn)(uintptr_t)atomic_load_explicit(&g_h2_on_header, memory_order_acquire);
  return fn != NULL ? (int)fn(user, f->hd.stream_id, n, nl, v, vl) : 0;
}
static ssize_t trampoline_read_cb(nghttp2_session *s, int32_t sid, uint8_t *buf, size_t len, uint32_t *df,
                                  nghttp2_data_source *src, void *user) {
  (void)s;
  MsH2ReadFn fn = (MsH2ReadFn)(uintptr_t)atomic_load_explicit(&g_h2_read_cb, memory_order_acquire);
  return fn != NULL ? (ssize_t)fn(user, sid, buf, len, df, src->ptr) : NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
}
void ms_serve_h2_set_on_header(void *cbs, MsH2OnHeaderFn fn) {
  atomic_store_explicit(&g_h2_on_header, (uintptr_t)fn, memory_order_release);
  nghttp2_session_callbacks_set_on_header_callback((nghttp2_session_callbacks *)cbs, trampoline_on_header);
}
int32_t ms_serve_h2_submit_response(void *ng, int32_t sid, const void *nva, size_t nvlen, void *src, MsH2ReadFn fn) {
  if (src == NULL) return (int32_t)nghttp2_submit_response2((nghttp2_session *)ng, sid, (const nghttp2_nv *)nva, nvlen, NULL);
  atomic_store_explicit(&g_h2_read_cb, (uintptr_t)fn, memory_order_release);
  nghttp2_data_provider2 prd = {.source.ptr = src, .read_callback = trampoline_read_cb};
  return (int32_t)nghttp2_submit_response2((nghttp2_session *)ng, sid, (const nghttp2_nv *)nva, nvlen, &prd);
}
typedef struct { MsBytes b[7]; MsList i[6]; MsString s[3]; } ServeSlots;
void *ms_serve_slots_new(void) { return ms_alloc_zeroed(sizeof(ServeSlots)); }
void ms_serve_slots_free(void *p) {
  if (p == NULL) return;
  ServeSlots *s = p;
  for (size_t k = 0; k < 7; k++) ms_bytes_free(&s->b[k]);
  for (size_t k = 0; k < 6; k++) ms_list_free(&s->i[k]);
  for (size_t k = 0; k < 3; k++) ms_string_release(&s->s[k]);
  ms_free(s);
}
void msstd_serve_slot_swap_bb(void *p, int64_t idx, MsBytes *v) { ServeSlots *s = p; MsBytes t = s->b[idx]; s->b[idx] = *v; *v = t; }
void msstd_serve_slot_swap_ints(void *p, int64_t idx, MsList *v) { ServeSlots *s = p; MsList t = s->i[idx]; s->i[idx] = *v; *v = t; }
void msstd_serve_slot_swap_str(void *p, int64_t idx, MsString *v) { ServeSlots *s = p; MsString t = s->s[idx]; s->s[idx] = *v; *v = t; }
void msstd_serve_slot_clone_bb(const void *p, int64_t idx, MsBytes *out) { *out = ms_bytes_from_span(ms_bytes_span(&((const ServeSlots *)p)->b[idx])); }
void msstd_serve_slot_clone_ints(const void *p, int64_t idx, MsList *out) {
  const MsList *src = &((const ServeSlots *)p)->i[idx]; *out = (MsList){0};
  if (src->len > 0) __builtin_memcpy(ms_list_extend(out, sizeof(int64_t), src->len), src->ptr, src->len * sizeof(int64_t));
}
void msstd_serve_slot_clone_str(const void *p, int64_t idx, MsString *out) { *out = ms_string_from_span(ms_string_span(&((const ServeSlots *)p)->s[idx])); }
void msstd_serve_copy_bb(const void *src, int64_t len, MsBytes *out) { *out = ms_bytes_from_span(ms_span_of((const uint8_t *)src, len > 0 ? (size_t)len : 0)); }
void msstd_serve_copy_ints(const void *src, int64_t len, MsList *out) {
  *out = (MsList){0}; if (len > 0) __builtin_memcpy(ms_list_extend(out, sizeof(int64_t), (size_t)len), src, (size_t)len * sizeof(int64_t));
}
void msstd_serve_copy_str(const void *src, int64_t len, MsString *out) { *out = ms_string_from_span(ms_span_of((const uint8_t *)src, len > 0 ? (size_t)len : 0)); }
