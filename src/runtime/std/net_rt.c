/* runtime/std/net_rt.c: IP/CIDR codecs, shared libuv network loop, socket core/handles, mutex, and filters. */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include "runtime/std/shape_json.h"
#include "runtime/std/net_rt.h"

#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#endif

#include "base/alloc.h"
#include "base/cstr.h"
#include "base/strbuild.h"
#include "runtime/core/release.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/std/fail.h"
#include "runtime/sys/sys.h"

/* ---- IP/CIDR object cells and JSON codecs ---- */

typedef struct NetAddrCell { MsObj header; uint8_t raw[18]; } NetAddrCell;
static void addr_drop(MsObj *o) { ms_free(o); }
static MsObj *addr_clone(MsObj *o) {
  NetAddrCell *copy = ms_alloc(sizeof *copy);
  *copy = *(const NetAddrCell *)o;
  return &copy->header;
}
static MsObj *addr_new(const uint8_t raw[18]) {
  NetAddrCell *cell = ms_alloc(sizeof *cell);
  cell->header = (MsObj){.clone = addr_clone, .drop = addr_drop};
  memcpy(cell->raw, raw, 18);
  return &cell->header;
}
MsObj *msstd_net_ip_new(const MsBytes *raw) {
  uint8_t buf[18] = {0};
  if (raw != NULL && raw->len > 0) memcpy(buf, raw->ptr, raw->len < 18 ? raw->len : 18);
  return addr_new(buf);
}
MsObj *msstd_net_cidr_new(const MsBytes *raw) { return msstd_net_ip_new(raw); }
void msstd_net_ip_bytes(const MsObj *o, MsBytes *out) { *out = ms_bytes_from_span(ms_span_of(((const NetAddrCell *)o)->raw, 18)); }
void msstd_net_cidr_bytes(const MsObj *o, MsBytes *out) { msstd_net_ip_bytes(o, out); }

static atomic_uintptr_t g_ip_cbs[4];
int32_t msstd_net_codecs_ready(void) { return atomic_load_explicit(&g_ip_cbs[0], memory_order_acquire) != 0 ? 1 : 0; }
void msstd_net_set_ip_codecs(MsIpParseCb pi, MsIpParseCb pc, MsIpTextCb ti, MsIpTextCb tc) {
  atomic_store_explicit(&g_ip_cbs[1], (uintptr_t)pc, memory_order_relaxed);
  atomic_store_explicit(&g_ip_cbs[2], (uintptr_t)ti, memory_order_relaxed);
  atomic_store_explicit(&g_ip_cbs[3], (uintptr_t)tc, memory_order_relaxed);
  atomic_store_explicit(&g_ip_cbs[0], (uintptr_t)pi, memory_order_release);
}
static uint8_t codec_dec(size_t slot, const MsString *text, MsObj **out) {
  if (atomic_load_explicit(&g_ip_cbs[0], memory_order_acquire) == 0) return MS_STATUS_INVALID_INPUT;
  const MsIpParseCb cb = (MsIpParseCb)atomic_load_explicit(&g_ip_cbs[slot], memory_order_relaxed);
  const MsSpan s = ms_string_span(text);
  uint8_t raw[18] = {0};
  if (cb == NULL || cb(s.ptr, (int64_t)s.len, raw) == 0) return MS_STATUS_INVALID_INPUT;
  *out = addr_new(raw);
  return MS_STATUS_OK;
}
static void codec_enc(size_t slot, const MsObj *obj, MsString *out) {
  if (atomic_load_explicit(&g_ip_cbs[0], memory_order_acquire) == 0) { *out = ms_string_empty(); return; }
  const MsIpTextCb cb = (MsIpTextCb)atomic_load_explicit(&g_ip_cbs[slot], memory_order_relaxed);
  uint8_t buf[64];
  const int32_t len = cb == NULL ? 0 : cb(((const NetAddrCell *)obj)->raw, buf);
  *out = len > 0 ? ms_string_from_span(ms_span_of(buf, (size_t)len)) : ms_string_empty();
}
static uint8_t dec_ip(const MsString *t, MsObj **out) { return codec_dec(0, t, out); }
static uint8_t dec_cidr(const MsString *t, MsObj **out) { return codec_dec(1, t, out); }
static void enc_ip(const MsObj *o, MsString *out) { codec_enc(2, o, out); }
static void enc_cidr(const MsObj *o, MsString *out) { codec_enc(3, o, out); }

const MsObjectCodec *ms_object_codec(const char *name) {
  static const MsObjectCodec codecs[] = {{"IpAddress", enc_ip, dec_ip}, {"Cidr", enc_cidr, dec_cidr}};
  for (size_t i = 0; i < 2; i++) if (ms_cstr_equal(codecs[i].name, name)) return &codecs[i];
  return NULL;
}

/* ---- Shared libuv network loop and operation protocol ---- */

static struct {
  uv_once_t once;
  uv_loop_t loop;
  uv_async_t wake;
  uv_mutex_t lock;
  MsNetOp *head, *tail;
  uv_thread_t thread;
} net = {.once = UV_ONCE_INIT};
static atomic_bool loop_started;

uv_loop_t *ms_net_loop(void) { return &net.loop; }
bool ms_net_on_loop_thread(void) {
  if (!atomic_load(&loop_started)) return false;
  const uv_thread_t self = uv_thread_self();
  return uv_thread_equal(&self, &net.thread) != 0;
}

static void op_unref(MsNetOp *op) {
  if (atomic_fetch_sub(&op->references, 1) != 1) return;
  if (op->release != NULL) op->release(op);
  if (op->token != 0) (void)ms_token_free(op->token);
  ms_free(op);
}
void ms_net_op_free(MsNetOp *op) { op_unref(op); }

void ms_net_op_done(MsNetOp *op, int status) {
  int expected = MS_NET_OP_PENDING;
  op->status = status;
  op->finished = true;
  if (atomic_compare_exchange_strong(&op->state, &expected, MS_NET_OP_DONE)) {
    if (op->token != 0) ms_token_post_remote(op->token, 1);
    else if (op->sem != NULL) uv_sem_post(op->sem);
  }
  op_unref(op);
}

typedef struct Abandon { MsNetOp op; MsNetOp *target; } Abandon;
static void abandon_start(MsNetOp *req) {
  MsNetOp *t = ((Abandon *)req)->target;
  if (!t->finished && t->abandon != NULL) t->abandon(t);
  op_unref(t);
  ms_net_op_done(req, 0);
}

static void drain(uv_async_t *h) {
  (void)h;
  for (;;) {
    uv_mutex_lock(&net.lock);
    MsNetOp *op = net.head;
    net.head = net.tail = NULL;
    uv_mutex_unlock(&net.lock);
    if (op == NULL) return;
    while (op != NULL) {
      MsNetOp *next = op->next;
      op->next = NULL;
      op->start(op);
      op = next;
    }
  }
}

static void run_loop(void *arg) { (void)arg; (void)uv_run(&net.loop, UV_RUN_DEFAULT); }
static void start_loop(void) {
  atomic_store(&loop_started, true);
  ms_quiesce_at_thread_exit(ms_net_quiesce);
  ms_release_at_exit(ms_net_release_all);
  (void)uv_loop_init(&net.loop);
  (void)uv_mutex_init(&net.lock);
  (void)uv_async_init(&net.loop, &net.wake, drain);
  (void)uv_thread_create(&net.thread, run_loop, NULL);
}

static void enqueue(MsNetOp *op) {
  uv_once(&net.once, start_loop);
  op->next = NULL;
  uv_mutex_lock(&net.lock);
  if (net.tail == NULL) net.head = op;
  else net.tail->next = op;
  net.tail = op;
  uv_mutex_unlock(&net.lock);
  (void)uv_async_send(&net.wake);
}

void *ms_net_op_new(size_t size, void (*start)(MsNetOp *), void (*abandon)(MsNetOp *), void (*release)(MsNetOp *)) {
  MsNetOp *op = ms_alloc_zeroed(size);
  op->start = start;
  op->abandon = abandon;
  op->release = release;
  atomic_init(&op->references, 2);
  atomic_init(&op->state, MS_NET_OP_PENDING);
  return op;
}

void ms_net_post(MsNetOp *op) {
  atomic_store(&op->state, MS_NET_OP_ABANDONED);
  atomic_fetch_sub(&op->references, 1);
  enqueue(op);
}

MsNetWait ms_net_run(MsNetOp *op, int64_t timeout_ns) {
  op->token = ms_token_new(MS_TOKEN_REMOTE);
  enqueue(op);
  uint64_t v = 0;
  uint32_t res = 0;
  (void)ms_token_park(op->token, timeout_ns, &v, &res);
  if (res == 0) return MS_NET_WAIT_DONE;
  int expected = MS_NET_OP_PENDING;
  if (!atomic_compare_exchange_strong(&op->state, &expected, MS_NET_OP_ABANDONED)) return MS_NET_WAIT_DONE;
  Abandon *req = ms_net_op_new(sizeof *req, abandon_start, NULL, NULL);
  atomic_fetch_add(&op->references, 1);
  req->target = op;
  atomic_store(&req->op.state, MS_NET_OP_ABANDONED);
  atomic_fetch_sub(&req->op.references, 1);
  enqueue(&req->op);
  op_unref(op);
  return (res & MS_WAIT_CANCELLED) != 0 ? MS_NET_WAIT_CANCELLED : MS_NET_WAIT_TIMED_OUT;
}

void ms_net_run_sync(MsNetOp *op) {
  if (ms_sched_can_park()) {
    op->token = ms_token_new(MS_TOKEN_REMOTE);
    if (op->token != 0) {
      enqueue(op);
      uint64_t v = 0;
      uint32_t r = 0;
      ms_shield_enter();
      while (ms_token_park(op->token, -1, &v, &r) == MS_TOKEN_OK && r != 0) {}
      ms_shield_exit();
      ms_net_op_free(op);
      return;
    }
  }
  uv_sem_t sem;
  (void)uv_sem_init(&sem, 0);
  op->sem = &sem;
  enqueue(op);
  uv_sem_wait(&sem);
  uv_sem_destroy(&sem);
  ms_net_op_free(op);
}

typedef struct Barrier { MsNetOp op; atomic_bool reached; } Barrier;
static void barrier_start(MsNetOp *op) { atomic_store(&((Barrier *)op)->reached, true); }
void ms_net_quiesce(void) {
  if (!atomic_load(&loop_started)) return;
  Barrier b = {.op = {.start = barrier_start}};
  enqueue(&b.op);
  while (!atomic_load(&b.reached)) ms_sys_yield();
}

int64_t ms_net_timeout(uint8_t has_to, int64_t to) { return has_to != 0 && to >= 0 ? to : -1; }

static void shutdown_start(MsNetOp *op) {
  ms_net_op_done(op, 0);
  ms_sched_teardown();
  uv_close((uv_handle_t *)&net.wake, NULL);
  uv_stop(&net.loop);
}
void ms_net_release_all(void) {
  if (!atomic_exchange(&loop_started, false)) return;
  ms_net_post(ms_net_op_new(sizeof(MsNetOp), shutdown_start, NULL, NULL));
  (void)uv_thread_join(&net.thread);
  while (uv_run(&net.loop, UV_RUN_NOWAIT) != 0) {}
  (void)uv_loop_close(&net.loop);
  uv_mutex_destroy(&net.lock);
}

/* ---- Socket core, handles, and names ---- */

MsNetCore *ms_net_core_new(MsNetKind kind, bool is_pipe) {
  MsNetCore *core = ms_alloc_zeroed(sizeof *core);
  core->kind = kind;
  core->is_pipe = is_pipe;
  atomic_init(&core->references, 1);
  atomic_init(&core->ends, 1);
  static atomic_uint_fast64_t next_id = 1;
  core->id = atomic_fetch_add(&next_id, 1);
  core->local = ms_string_empty();
  core->peer = ms_string_empty();
  return core;
}

void ms_net_core_unref(MsNetCore *core) {
  if (atomic_fetch_sub(&core->references, 1) != 1) return;
  ms_string_release(&core->local);
  ms_string_release(&core->peer);
  ms_free(core->path);
  ms_net_tls_free(core->tls);
  ms_net_tls_ctx_release(core->tls_ctx);
  ms_free(core->stash);
  ms_free(core);
}

typedef struct CloseOp { MsNetOp op; MsNetCore *core; bool wait; } CloseOp;
static void on_closed(uv_handle_t *h) {
  MsNetCore *core = (MsNetCore *)h;
  if (core->path != NULL) { uv_fs_t r; (void)uv_fs_unlink(NULL, &r, core->path, NULL); uv_fs_req_cleanup(&r); }
  MsNetOp *waiting = core->close_wait;
  core->close_wait = NULL;
  ms_net_core_unref(core);
  if (waiting != NULL) ms_net_op_done(waiting, 0);
}
static void drain_unread(MsNetCore *core) {
  uv_os_fd_t fd;
  if (core->kind != MS_NET_CONNECTION || core->is_pipe || uv_fileno(&core->h.handle, &fd) != 0) return;
  char sink[4096];
#ifdef _WIN32
  while (recv((SOCKET)fd, sink, (int)sizeof sink, 0) > 0) {}
#else
  while (recv(fd, sink, sizeof sink, MSG_DONTWAIT) > 0) {}
#endif
}
static void close_start(MsNetOp *op) {
  MsNetCore *core = ((CloseOp *)op)->core;
  if (!uv_is_closing(&core->h.handle)) {
    while (atomic_load(&core->direct) != 0) ms_sys_yield();
    drain_unread(core);
    ms_net_conn_close_ops(core);
    ms_net_listen_close_ops(core);
    ms_net_dgram_close_ops(core);
    const bool wait = ((CloseOp *)op)->wait;
    if (wait) core->close_wait = op;
    uv_close(&core->h.handle, on_closed);
    ms_net_core_unref(core);
    if (!wait) ms_net_op_done(op, 0);
    return;
  }
  ms_net_core_unref(core);
  ms_net_op_done(op, 0);
}
static void core_close(MsNetCore *core, bool wait) {
  if (atomic_exchange(&core->closed, true)) return;
  ms_net_conn_wake_readers(core);
  CloseOp *op = ms_net_op_new(sizeof *op, close_start, NULL, NULL);
  atomic_fetch_add(&core->references, 1);
  op->core = core;
  op->wait = wait;
  if (!wait) ms_net_post(&op->op);
  else if (ms_net_run(&op->op, -1) == MS_NET_WAIT_DONE) ms_net_op_free(&op->op);
}
void ms_net_core_close(MsNetCore *core) { core_close(core, false); }

typedef struct MsNetHandle { MsObj header; MsNetCore *core; unsigned generation; } MsNetHandle;
static void handle_drop(MsObj *o) {
  MsNetHandle *h = (MsNetHandle *)o;
  MsNetCore *core = h->core;
  ms_free(h);
  if (atomic_fetch_sub(&core->handles, 1) == 1) core_close(core, false);
  ms_net_core_unref(core);
}
MsObj *ms_net_handle_new(MsNetCore *core) {
  MsNetHandle *h = ms_alloc_zeroed(sizeof *h);
  atomic_fetch_add(&core->references, 1);
  atomic_fetch_add(&core->handles, 1);
  h->header.drop = handle_drop;
  h->core = core;
  h->generation = atomic_load(&core->generation);
  return &h->header;
}
static MsNetCore *consumed_core(void) {
  static MsNetCore dead;
  static atomic_int state;
  int expected = 0;
  if (atomic_compare_exchange_strong(&state, &expected, 1)) {
    dead.kind = MS_NET_CONNECTION;
    dead.local = dead.peer = ms_string_empty();
    atomic_store(&dead.ends, 1);
    atomic_store(&dead.closed, true);
    atomic_store(&dead.references, 1 << 30);
    atomic_store(&state, 2);
  }
  while (atomic_load(&state) != 2) {}
  return &dead;
}
MsNetCore *ms_net_handle_core(const MsObj *h) {
  const MsNetHandle *s = (const MsNetHandle *)h;
  return s->generation == atomic_load(&s->core->generation) ? s->core : consumed_core();
}
MsObj *ms_net_handle_upgraded(const MsObj *h) {
  MsNetCore *c = ms_net_handle_core(h);
  atomic_fetch_add(&c->generation, 1);
  return ms_net_handle_new(c);
}
static MsObj *handle_share(const MsObj *h) {
  MsNetCore *c = ms_net_handle_core(h);
  atomic_fetch_add(&c->ends, 1);
  return ms_net_handle_new(c);
}
static void handle_close_if_last(const MsObj *h) {
  MsNetCore *c = ms_net_handle_core(h);
  if (atomic_fetch_sub(&c->ends, 1) == 1) core_close(c, true);
}

void msstd_net_connection_close(const MsObj *h) { core_close(ms_net_handle_core(h), true); }
void msstd_net_connection_close_if_last(const MsObj *h) { handle_close_if_last(h); }
MsObj *msstd_net_connection_share(const MsObj *h) { return handle_share(h); }
MsObj *msstd_net_connection_alias(const MsObj *h) { return ms_net_handle_new(ms_net_handle_core(h)); }
void msstd_net_connection_local_address(const MsObj *h, MsString *out) { *out = ms_string_clone(&ms_net_handle_core(h)->local); }
void msstd_net_listener_address(const MsObj *h, MsString *out) { *out = ms_string_clone(&ms_net_handle_core(h)->local); }
void msstd_net_listener_close(const MsObj *h) { core_close(ms_net_handle_core(h), true); }
MsObj *msstd_net_listener_share(const MsObj *h) { return ms_net_handle_new(ms_net_handle_core(h)); }
void msstd_net_datagram_address(const MsObj *h, MsString *out) { *out = ms_string_clone(&ms_net_handle_core(h)->local); }
void msstd_net_datagram_close(const MsObj *h) { core_close(ms_net_handle_core(h), true); }
void msstd_net_datagram_close_if_last(const MsObj *h) { handle_close_if_last(h); }
MsObj *msstd_net_datagram_share(const MsObj *h) { return handle_share(h); }

void ms_net_address_text(const struct sockaddr *address, MsString *out) {
  char host[INET6_ADDRSTRLEN + 1], buf[128];
  uint16_t port = address->sa_family == AF_INET6 ? ntohs(((const struct sockaddr_in6 *)(const void *)address)->sin6_port)
                  : address->sa_family == AF_INET ? ntohs(((const struct sockaddr_in *)(const void *)address)->sin_port)
                                                  : 0;
  if ((address->sa_family != AF_INET && address->sa_family != AF_INET6) || uv_ip_name(address, host, sizeof host) != 0) {
    *out = ms_string_empty();
    return;
  }
  const int len = snprintf(buf, sizeof buf, address->sa_family == AF_INET6 ? "[%s]:%u" : "%s:%u", host, (unsigned)port);
  *out = len > 0 ? ms_string_from_span(ms_span_of((const uint8_t *)buf, (size_t)len)) : ms_string_empty();
}

bool ms_net_sockaddr_from_ip(MsSpan ip, uint16_t port, bool is_v6, struct sockaddr_storage *out) {
  char text[128];
  if (ip.len == 0 || ip.len >= sizeof text || ms_span_has_byte(ip, 0)) return false;
  memcpy(text, ip.ptr, ip.len);
  text[ip.len] = 0;
  return (is_v6 ? uv_ip6_addr(text, port, (struct sockaddr_in6 *)(void *)out)
                : uv_ip4_addr(text, port, (struct sockaddr_in *)(void *)out)) == 0;
}

static void pipe_name(MsNetCore *core, bool peer, MsString *out) {
  char buf[1024];
  size_t size = sizeof buf;
  int code = peer ? uv_pipe_getpeername(&core->h.pipe, buf, &size) : uv_pipe_getsockname(&core->h.pipe, buf, &size);
  if (code == UV_ENOBUFS) {
    char *grown = ms_alloc(size);
    code = peer ? uv_pipe_getpeername(&core->h.pipe, grown, &size) : uv_pipe_getsockname(&core->h.pipe, grown, &size);
    *out = code == 0 ? ms_string_from_span(ms_span_of((const uint8_t *)grown, size)) : ms_string_empty();
    ms_free(grown);
    return;
  }
  *out = code == 0 ? ms_string_from_span(ms_span_of((const uint8_t *)buf, size)) : ms_string_empty();
}

void ms_net_core_name(MsNetCore *core) {
  struct sockaddr_storage addr;
  int len = (int)sizeof addr;
  ms_string_release(&core->local);
  ms_string_release(&core->peer);
  if (core->is_pipe) { pipe_name(core, false, &core->local); pipe_name(core, true, &core->peer); return; }
  const struct sockaddr *sa = (const struct sockaddr *)(const void *)&addr;
  const bool udp = core->kind == MS_NET_DATAGRAM;
  const int l = udp ? uv_udp_getsockname(&core->h.udp, (struct sockaddr *)(void *)&addr, &len)
                    : uv_tcp_getsockname(&core->h.tcp, (struct sockaddr *)(void *)&addr, &len);
  core->local = core->peer = ms_string_empty();
  if (l == 0) ms_net_address_text(sa, &core->local);
  len = (int)sizeof addr;
  if (!udp && core->kind == MS_NET_CONNECTION && uv_tcp_getpeername(&core->h.tcp, (struct sockaddr *)(void *)&addr, &len) == 0)
    ms_net_address_text(sa, &core->peer);
}

void ms_net_core_discard(MsNetCore *core) {
  atomic_store(&core->closed, true);
  if (uv_is_closing(&core->h.handle)) return;
  ms_net_conn_close_ops(core);
  ms_net_listen_close_ops(core);
  ms_net_dgram_close_ops(core);
  uv_close(&core->h.handle, on_closed);
}

uint8_t ms_net_finish(MsNetWait wait, int status, const char *operation, MsString *err) {
  *err = ms_string_empty();
  if (wait == MS_NET_WAIT_CANCELLED) return MS_STATUS_CANCELLED;
  if (wait == MS_NET_WAIT_TIMED_OUT) return MS_STATUS_TIMED_OUT;
  if (status == 0) return MS_STATUS_OK;
  if (status == MS_NET_CLOSED) return MS_STATUS_CLOSED;
  if (status == UV_EACCES) return MS_STATUS_PERMISSION_DENIED;
  MsFail fail = ms_fail_new();
  ms_fail_uv_text(&fail, status, operation, ms_span_of(NULL, 0));
  return ms_fail_finish(&fail, err);
}

/* ---- Mutex shared with @std/internal/ws.ms ---- */
struct MsHttpMutex { uv_mutex_t mutex; };
MsHttpMutex *ms_http_mutex_new(void) { MsHttpMutex *m = ms_alloc_zeroed(sizeof *m); (void)uv_mutex_init(&m->mutex); return m; }
void ms_http_mutex_free(MsHttpMutex *m) { if (m != NULL) { uv_mutex_destroy(&m->mutex); ms_free(m); } }
void ms_http_mutex_lock(MsHttpMutex *m) { uv_mutex_lock(&m->mutex); }
void ms_http_mutex_unlock(MsHttpMutex *m) { uv_mutex_unlock(&m->mutex); }

/* ---- Network restrictions ---- */
typedef struct Level { MsString *hosts; size_t host_count; MsCidr *ranges; size_t range_count; } Level;
struct MsNetFilter { atomic_uint references; Level *levels; size_t count; };

static bool cidr_contains(const MsCidr *c, uint8_t v6, const uint8_t b[16]) {
  if (c->v6 != v6) return false;
  const unsigned size = v6 != 0 ? 16u : 4u;
  for (unsigned i = 0; i < size; i++) {
    const unsigned keep = c->bits >= 8u * (i + 1u) ? 8u : (c->bits > 8u * i ? c->bits - 8u * i : 0u);
    if ((b[i] & (uint8_t)(0xff00u >> keep)) != c->b[i]) return false;
  }
  return true;
}

MsNetFilter *ms_net_filter_retain(MsNetFilter *f) { if (f != NULL) atomic_fetch_add(&f->references, 1); return f; }
void ms_net_filter_release(MsNetFilter *f) {
  if (f == NULL || atomic_fetch_sub(&f->references, 1) != 1) return;
  for (size_t i = 0; i < f->count; i++) {
    for (size_t j = 0; j < f->levels[i].host_count; j++) ms_string_release(&f->levels[i].hosts[j]);
    ms_free(f->levels[i].hosts);
    ms_free(f->levels[i].ranges);
  }
  ms_free(f->levels);
  ms_free(f);
}

MsNetFilter *ms_net_filter_narrow(const MsNetFilter *base, const MsList *folded_hosts, const MsBytes *packed_cidrs) {
  const MsString *hi = (const MsString *)(const void *)folded_hosts->ptr;
  const size_t rc = packed_cidrs->len / 18;
  Level lvl = {.hosts = ms_alloc(folded_hosts->len * sizeof *lvl.hosts + 1),
               .host_count = folded_hosts->len,
               .ranges = ms_alloc(rc * sizeof *lvl.ranges + 1),
               .range_count = rc};
  for (size_t i = 0; i < folded_hosts->len; i++) lvl.hosts[i] = ms_string_clone(&hi[i]);
  for (size_t i = 0; i < rc; i++) {
    const uint8_t *p = packed_cidrs->ptr + i * 18;
    lvl.ranges[i] = (MsCidr){.v6 = p[0], .bits = p[1]};
    memcpy(lvl.ranges[i].b, p + 2, 16);
  }
  const size_t before = base == NULL ? 0 : base->count;
  MsNetFilter *f = ms_alloc_zeroed(sizeof *f);
  atomic_init(&f->references, 1);
  f->levels = ms_alloc((before + 1) * sizeof *f->levels);
  for (size_t i = 0; i < before; i++) {
    const Level *from = &base->levels[i];
    Level *to = &f->levels[i];
    *to = (Level){.hosts = ms_alloc(from->host_count * sizeof *to->hosts + 1),
                  .host_count = from->host_count,
                  .ranges = ms_alloc(from->range_count * sizeof *to->ranges + 1),
                  .range_count = from->range_count};
    for (size_t j = 0; j < from->host_count; j++) to->hosts[j] = ms_string_clone(&from->hosts[j]);
    memcpy(to->ranges, from->ranges, from->range_count * sizeof *to->ranges);
  }
  f->levels[before] = lvl;
  f->count = before + 1;
  return f;
}

bool ms_net_filter_host_allowed(const MsNetFilter *f, MsSpan folded_host, bool is_ip, uint8_t v6, const uint8_t ip_b[16]) {
  if (f == NULL) return true;
  for (size_t i = 0; i < f->count; i++) {
    const Level *l = &f->levels[i];
    bool ok = false;
    for (size_t j = 0; j < l->host_count && !ok; j++) ok = ms_span_equal(ms_string_span(&l->hosts[j]), folded_host);
    if (!ok && is_ip) for (size_t r = 0; r < l->range_count && !ok; r++) ok = cidr_contains(&l->ranges[r], v6, ip_b);
    if (!ok) return false;
  }
  return true;
}

bool ms_net_filter_ip_allowed(const MsNetFilter *f, uint8_t v6, const uint8_t b[16]) {
  if (f == NULL) return true;
  for (size_t i = 0; i < f->count; i++) {
    const Level *l = &f->levels[i];
    bool ok = l->range_count == 0 && l->host_count > 0;
    for (size_t r = 0; r < l->range_count && !ok; r++) ok = cidr_contains(&l->ranges[r], v6, b);
    if (!ok) return false;
  }
  return true;
}

bool ms_net_filter_address_allowed(const MsNetFilter *f, const struct sockaddr *addr) {
  if (f == NULL) return true;
  uint8_t b[16] = {0}, v6 = 0;
  if (addr->sa_family == AF_INET) memcpy(b, &((const struct sockaddr_in *)(const void *)addr)->sin_addr, 4);
  else if (addr->sa_family == AF_INET6) {
    v6 = 1;
    memcpy(b, &((const struct sockaddr_in6 *)(const void *)addr)->sin6_addr, 16);
    bool mapped = true;
    for (size_t i = 0; i < 10 && mapped; i++) mapped = b[i] == 0;
    if (mapped && b[10] == 0xff && b[11] == 0xff) {
      v6 = 0;
      uint8_t v4[4] = {b[12], b[13], b[14], b[15]};
      memset(b, 0, sizeof b);
      memcpy(b, v4, 4);
    }
  } else return false;
  return ms_net_filter_ip_allowed(f, v6, b);
}
