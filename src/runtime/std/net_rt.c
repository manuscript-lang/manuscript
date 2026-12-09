/* runtime/std/net_rt.c: IP/CIDR codecs, shared libuv network loop, socket core/handles, mutex, and filters. */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif
#include "runtime/std/shape_text.h"
#include "runtime/std/net_rt.h"
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#endif
#include "base/alloc.h"
#include "base/cstr.h"
#include "runtime/core/alloc.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/std/fail.h"
#include "runtime/sys/sys.h"

typedef int32_t (*MsIpParseCb)(const uint8_t *ptr, int64_t len, void *out18);
typedef int32_t (*MsIpTextCb)(const uint8_t *raw18, void *out64);
int32_t msstd_net_codecs_ready(void);
void msstd_net_set_ip_codecs(MsIpParseCb pi, MsIpParseCb pc, MsIpTextCb ti, MsIpTextCb tc);
MsObj *msstd_net_ip_new(const MsBytes *raw);
MsObj *msstd_net_cidr_new(const MsBytes *raw);
void msstd_net_ip_bytes(const MsObj *o, MsBytes *out);
void msstd_net_cidr_bytes(const MsObj *o, MsBytes *out);
void msstd_net_connection_close_if_last(const MsObj *h);
MsObj *msstd_net_connection_share(const MsObj *h);
void msstd_net_connection_local_address(const MsObj *h, MsString *out);
void msstd_net_datagram_address(const MsObj *h, MsString *out);
void msstd_net_datagram_close(const MsObj *h);
void msstd_net_datagram_close_if_last(const MsObj *h);
MsObj *msstd_net_datagram_share(const MsObj *h);
void ms_net_tls_ctx_setup(void *ssl_ctx, uint8_t server);
int32_t ms_net_tls_ctx_add_chain(void *ssl_ctx, void *x509);
int32_t ms_net_tls_ctx_system_roots(void *ssl_ctx);
void *ms_net_tls_ctx_wrap(void *ssl_ctx, uint8_t has_alpn, uint8_t server, const uint8_t *alpn, int64_t alpn_len);
uint8_t ms_net_ssl_verified(const void *ssl);
void *ms_net_conn_ssl(const MsObj *h);
void ms_net_listener_set_tls(const MsObj *listener, void *ctx);
uint8_t msstd_net_tls_upgrade(const MsObj *h, void *ctx, const MsString *name, uint8_t consume, uint8_t ht, int64_t to,
                              MsObj **out, MsString *err);
typedef struct MsHttpMutex MsHttpMutex;
MsHttpMutex *ms_http_mutex_new(void);
void ms_http_mutex_free(MsHttpMutex *m);
void ms_http_mutex_lock(MsHttpMutex *m);
void ms_http_mutex_unlock(MsHttpMutex *m);
static void tls_free(MsNetTls *tls);

typedef struct NetAddrCell {
  MsObj header;
  uint8_t raw[18];
} NetAddrCell;
static void addr_drop(MsObj *o) { ms_free(o); }
static MsObj *addr_clone(MsObj *o) {
  NetAddrCell *c = ms_alloc(sizeof *c);
  *c = *(const NetAddrCell *)o;
  return &c->header;
}
static MsObj *addr_new(const uint8_t raw[18]) {
  NetAddrCell *c = ms_alloc(sizeof *c);
  c->header = (MsObj){.clone = addr_clone, .drop = addr_drop};
  memcpy(c->raw, raw, 18);
  return &c->header;
}
MsObj *msstd_net_ip_new(const MsBytes *raw) {
  uint8_t b[18] = {0};
  if (raw != NULL && raw->len > 0) memcpy(b, raw->ptr, raw->len < 18 ? raw->len : 18);
  return addr_new(b);
}
MsObj *msstd_net_cidr_new(const MsBytes *raw) { return msstd_net_ip_new(raw); }
void msstd_net_ip_bytes(const MsObj *o, MsBytes *out) {
  *out = ms_bytes_from_span(ms_span_of(((const NetAddrCell *)o)->raw, 18));
}
void msstd_net_cidr_bytes(const MsObj *o, MsBytes *out) { msstd_net_ip_bytes(o, out); }

static atomic_uintptr_t g_ip_cbs[4];
static const MsObjectCodec *object_codec(const char *name);
int32_t msstd_net_codecs_ready(void) { return atomic_load_explicit(&g_ip_cbs[0], memory_order_acquire) != 0 ? 1 : 0; }
void msstd_net_set_ip_codecs(MsIpParseCb pi, MsIpParseCb pc, MsIpTextCb ti, MsIpTextCb tc) {
  atomic_store_explicit(&g_ip_cbs[1], (uintptr_t)pc, memory_order_relaxed);
  atomic_store_explicit(&g_ip_cbs[2], (uintptr_t)ti, memory_order_relaxed);
  atomic_store_explicit(&g_ip_cbs[3], (uintptr_t)tc, memory_order_relaxed);
  atomic_store_explicit(&g_ip_cbs[0], (uintptr_t)pi, memory_order_release);
  ms_shape_set_object_codec(object_codec);
}
static uint8_t codec_dec(size_t slot, const MsString *t, MsObj **out) {
  if (atomic_load_explicit(&g_ip_cbs[0], memory_order_acquire) == 0) return MS_STATUS_INVALID_INPUT;
  const MsIpParseCb cb = (MsIpParseCb)atomic_load_explicit(&g_ip_cbs[slot], memory_order_relaxed);
  const MsSpan s = ms_string_span(t);
  uint8_t raw[18] = {0};
  if (cb == NULL || cb(s.ptr, (int64_t)s.len, raw) == 0) return MS_STATUS_INVALID_INPUT;
  *out = addr_new(raw);
  return MS_STATUS_OK;
}
static void codec_enc(size_t slot, const MsObj *obj, MsString *out) {
  if (atomic_load_explicit(&g_ip_cbs[0], memory_order_acquire) == 0) {
    *out = ms_string_empty();
    return;
  }
  const MsIpTextCb cb = (MsIpTextCb)atomic_load_explicit(&g_ip_cbs[slot], memory_order_relaxed);
  uint8_t buf[64];
  const int32_t len = cb == NULL ? 0 : cb(((const NetAddrCell *)obj)->raw, buf);
  *out = len > 0 ? ms_string_from_span(ms_span_of(buf, (size_t)len)) : ms_string_empty();
}
static uint8_t dec_ip(const MsString *t, MsObj **o) { return codec_dec(0, t, o); }
static uint8_t dec_cidr(const MsString *t, MsObj **o) { return codec_dec(1, t, o); }
static void enc_ip(const MsObj *o, MsString *out) { codec_enc(2, o, out); }
static void enc_cidr(const MsObj *o, MsString *out) { codec_enc(3, o, out); }
static const MsObjectCodec *object_codec(const char *name) {
  static const MsObjectCodec codecs[] = {{"IpAddress", enc_ip, dec_ip}, {"Cidr", enc_cidr, dec_cidr}};
  for (size_t i = 0; i < 2; i++)
    if (ms_cstr_equal(codecs[i].name, name)) return &codecs[i];
  return NULL;
}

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
    if (op->token != 0)
      ms_token_post_remote(op->token, 1);
    else if (op->sem != NULL)
      uv_sem_post(op->sem);
  }
  op_unref(op);
}
typedef struct Abandon {
  MsNetOp op;
  MsNetOp *target;
} Abandon;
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
static void run_loop(void *arg) {
  (void)arg;
  (void)uv_run(&net.loop, UV_RUN_DEFAULT);
}
static void shutdown_start(MsNetOp *op) {
  ms_net_op_done(op, 0);
  ms_sched_teardown();
  uv_close((uv_handle_t *)&net.wake, NULL);
  uv_stop(&net.loop);
}
static void net_release_all(void) {
  if (!atomic_exchange(&loop_started, false)) return;
  ms_net_post(ms_net_op_new(sizeof(MsNetOp), shutdown_start, NULL, NULL));
  (void)uv_thread_join(&net.thread);
  while (uv_run(&net.loop, UV_RUN_NOWAIT) != 0) {
  }
  (void)uv_loop_close(&net.loop);
  uv_mutex_destroy(&net.lock);
}
static void start_loop(void);
static void enqueue(MsNetOp *op) {
  uv_once(&net.once, start_loop);
  op->next = NULL;
  uv_mutex_lock(&net.lock);
  if (net.tail == NULL)
    net.head = op;
  else
    net.tail->next = op;
  net.tail = op;
  uv_mutex_unlock(&net.lock);
  (void)uv_async_send(&net.wake);
}
typedef struct Barrier {
  MsNetOp op;
  atomic_bool reached;
} Barrier;
static void barrier_start(MsNetOp *op) { atomic_store(&((Barrier *)op)->reached, true); }
static void net_quiesce(void) {
  if (!atomic_load(&loop_started)) return;
  Barrier b = {.op = {.start = barrier_start}};
  enqueue(&b.op);
  while (!atomic_load(&b.reached)) ms_sys_yield();
}
static void start_loop(void) {
  atomic_store(&loop_started, true);
  ms_quiesce_at_thread_exit(net_quiesce);
  ms_release_at_exit(net_release_all);
  (void)uv_loop_init(&net.loop);
  (void)uv_mutex_init(&net.lock);
  (void)uv_async_init(&net.loop, &net.wake, drain);
  (void)uv_thread_create(&net.thread, run_loop, NULL);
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
uint8_t ms_net_exec(MsNetOp *op, int64_t timeout_ns, const char *op_name, MsString *err) {
  const MsNetWait w = ms_net_run(op, timeout_ns);
  const uint8_t st = ms_net_finish(w, w == MS_NET_WAIT_DONE ? op->status : 0, op_name, err);
  if (st != MS_STATUS_OK && w == MS_NET_WAIT_DONE) ms_net_op_free(op);
  return st;
}
void ms_net_run_sync(MsNetOp *op) {
  if (ms_sched_can_park()) {
    op->token = ms_token_new(MS_TOKEN_REMOTE);
    if (op->token != 0) {
      enqueue(op);
      uint64_t v = 0;
      uint32_t r = 0;
      ms_shield_enter();
      while (ms_token_park(op->token, -1, &v, &r) == MS_TOKEN_OK && r != 0) {
      }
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
int64_t ms_net_timeout(uint8_t has_to, int64_t to) { return has_to != 0 && to >= 0 ? to : -1; }

MsNetCore *ms_net_core_new(MsNetKind kind, bool is_pipe) {
  MsNetCore *core = ms_alloc_zeroed(sizeof *core);
  core->kind = kind;
  core->is_pipe = is_pipe;
  atomic_init(&core->references, 1);
  atomic_init(&core->ends, 1);
  static atomic_uint_fast64_t next_id = 1;
  core->id = atomic_fetch_add(&next_id, 1);
  core->local = core->peer = ms_string_empty();
  return core;
}
void ms_net_core_unref(MsNetCore *core) {
  if (atomic_fetch_sub(&core->references, 1) != 1) return;
  ms_string_release(&core->local);
  ms_string_release(&core->peer);
  ms_free(core->path);
  tls_free(core->tls);
  ms_net_tls_ctx_release(core->tls_ctx);
  ms_free(core->stash);
  ms_free(core);
}
/* A waiting close is done when its core and every connection it discarded with it have been freed: `pending`
 * counts the closes still to come (net thread only). */
typedef struct CloseOp {
  MsNetOp op;
  MsNetCore *core;
  bool wait;
  unsigned pending;
} CloseOp;
static void on_closed(uv_handle_t *h) {
  MsNetCore *core = (MsNetCore *)h;
  if (core->path != NULL) {
    uv_fs_t r;
    (void)uv_fs_unlink(NULL, &r, core->path, NULL);
    uv_fs_req_cleanup(&r);
  }
  MsNetOp *w = core->close_wait;
  core->close_wait = NULL;
  ms_net_core_unref(core);
  if (w != NULL && --((CloseOp *)w)->pending == 0) ms_net_op_done(w, 0);
}
static void drain_unread(MsNetCore *core) {
  uv_os_fd_t fd;
  if (core->kind != MS_NET_CONNECTION || core->is_pipe || uv_fileno(&core->h.handle, &fd) != 0) return;
  char sink[4096];
#ifdef _WIN32
  while (recv((SOCKET)fd, sink, (int)sizeof sink, 0) > 0) {
  }
#else
  while (recv(fd, sink, sizeof sink, MSG_DONTWAIT) > 0) {
  }
#endif
}
static void close_start(MsNetOp *op) {
  MsNetCore *core = ((CloseOp *)op)->core;
  if (!uv_is_closing(&core->h.handle)) {
    while (atomic_load(&core->direct) != 0) ms_sys_yield();
    drain_unread(core);
    const bool wait = ((CloseOp *)op)->wait;
    if (wait) {
      core->close_wait = op;
      ((CloseOp *)op)->pending = 1;
    }
    ms_net_core_close_ops(core);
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
  if (!wait)
    ms_net_post(&op->op);
  else if (ms_net_run(&op->op, -1) == MS_NET_WAIT_DONE)
    ms_net_op_free(&op->op);
}
void ms_net_core_close(MsNetCore *core) { core_close(core, false); }

typedef struct MsNetHandle {
  MsObj header;
  MsNetCore *core;
  unsigned generation;
} MsNetHandle;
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
  while (atomic_load(&state) != 2) {
  }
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
void msstd_net_connection_local_address(const MsObj *h, MsString *out) {
  *out = ms_string_clone(&ms_net_handle_core(h)->local);
}
void msstd_net_listener_address(const MsObj *h, MsString *out) {
  *out = ms_string_clone(&ms_net_handle_core(h)->local);
}
void msstd_net_listener_close(const MsObj *h) { core_close(ms_net_handle_core(h), true); }
MsObj *msstd_net_listener_share(const MsObj *h) { return ms_net_handle_new(ms_net_handle_core(h)); }
void msstd_net_datagram_address(const MsObj *h, MsString *out) {
  *out = ms_string_clone(&ms_net_handle_core(h)->local);
}
void msstd_net_datagram_close(const MsObj *h) { core_close(ms_net_handle_core(h), true); }
void msstd_net_datagram_close_if_last(const MsObj *h) { handle_close_if_last(h); }
MsObj *msstd_net_datagram_share(const MsObj *h) { return handle_share(h); }

void ms_net_address_text(const struct sockaddr *address, MsString *out) {
  char host[INET6_ADDRSTRLEN + 1], buf[128];
  const uint16_t port =
      address->sa_family == AF_INET6  ? ntohs(((const struct sockaddr_in6 *)(const void *)address)->sin6_port)
      : address->sa_family == AF_INET ? ntohs(((const struct sockaddr_in *)(const void *)address)->sin_port)
                                      : 0;
  if ((address->sa_family != AF_INET && address->sa_family != AF_INET6) ||
      uv_ip_name(address, host, sizeof host) != 0) {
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
  if (core->is_pipe) {
    pipe_name(core, false, &core->local);
    pipe_name(core, true, &core->peer);
    return;
  }
  const struct sockaddr *sa = (const struct sockaddr *)(const void *)&addr;
  const bool udp = core->kind == MS_NET_DATAGRAM;
  const int l = udp ? uv_udp_getsockname(&core->h.udp, (struct sockaddr *)(void *)&addr, &len)
                    : uv_tcp_getsockname(&core->h.tcp, (struct sockaddr *)(void *)&addr, &len);
  core->local = core->peer = ms_string_empty();
  if (l == 0) ms_net_address_text(sa, &core->local);
  len = (int)sizeof addr;
  if (!udp && core->kind == MS_NET_CONNECTION &&
      uv_tcp_getpeername(&core->h.tcp, (struct sockaddr *)(void *)&addr, &len) == 0)
    ms_net_address_text(sa, &core->peer);
}
void ms_net_core_discard(MsNetCore *core) {
  atomic_store(&core->closed, true);
  if (uv_is_closing(&core->h.handle)) return;
  ms_net_core_close_ops(core);
  uv_close(&core->h.handle, on_closed);
}
void ms_net_core_discard_with(MsNetCore *core, MsNetCore *owner) {
  if (owner->close_wait != NULL && !uv_is_closing(&core->h.handle)) {
    core->close_wait = owner->close_wait;
    ((CloseOp *)owner->close_wait)->pending++;
  }
  ms_net_core_discard(core);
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

struct MsHttpMutex {
  uv_mutex_t mutex;
};
MsHttpMutex *ms_http_mutex_new(void) {
  MsHttpMutex *m = ms_alloc_zeroed(sizeof *m);
  (void)uv_mutex_init(&m->mutex);
  return m;
}
void ms_http_mutex_free(MsHttpMutex *m) {
  if (m != NULL) {
    uv_mutex_destroy(&m->mutex);
    ms_free(m);
  }
}
void ms_http_mutex_lock(MsHttpMutex *m) { uv_mutex_lock(&m->mutex); }
void ms_http_mutex_unlock(MsHttpMutex *m) { uv_mutex_unlock(&m->mutex); }

struct MsNetFilter {
  atomic_uint references;
  struct MsNetFilter *parent;
  MsString *hosts;
  size_t host_count;
  MsCidr *ranges;
  size_t range_count;
};
static bool cidr_contains(const MsCidr *c, uint8_t v6, const uint8_t b[16]) {
  if (c->v6 != v6) return false;
  const unsigned size = v6 != 0 ? 16u : 4u;
  for (unsigned i = 0; i < size; i++) {
    const unsigned keep = c->bits >= 8u * (i + 1u) ? 8u : (c->bits > 8u * i ? c->bits - 8u * i : 0u);
    if ((b[i] & (uint8_t)(0xff00u >> keep)) != c->b[i]) return false;
  }
  return true;
}
MsNetFilter *ms_net_filter_retain(MsNetFilter *f) {
  if (f != NULL) atomic_fetch_add(&f->references, 1);
  return f;
}
void ms_net_filter_release(MsNetFilter *f) {
  while (f != NULL && atomic_fetch_sub(&f->references, 1) == 1) {
    MsNetFilter *p = f->parent;
    for (size_t j = 0; j < f->host_count; j++) ms_string_release(&f->hosts[j]);
    ms_free(f->hosts);
    ms_free(f->ranges);
    ms_free(f);
    f = p;
  }
}
MsNetFilter *ms_net_filter_narrow(MsNetFilter *base, const MsList *folded_hosts, const MsBytes *packed_cidrs) {
  const MsString *hi = (const MsString *)(const void *)folded_hosts->ptr;
  const size_t rc = packed_cidrs->len / 18;
  MsNetFilter *f = ms_alloc_zeroed(sizeof *f);
  atomic_init(&f->references, 1);
  f->parent = ms_net_filter_retain(base);
  f->hosts = ms_alloc(folded_hosts->len * sizeof *f->hosts + 1);
  f->host_count = folded_hosts->len;
  f->ranges = ms_alloc(rc * sizeof *f->ranges + 1);
  f->range_count = rc;
  for (size_t i = 0; i < folded_hosts->len; i++) f->hosts[i] = ms_string_clone(&hi[i]);
  for (size_t i = 0; i < rc; i++) {
    const uint8_t *p = packed_cidrs->ptr + i * 18;
    f->ranges[i] = (MsCidr){.v6 = p[0], .bits = p[1]};
    memcpy(f->ranges[i].b, p + 2, 16);
  }
  return f;
}
bool ms_net_filter_host_allowed(const MsNetFilter *f, MsSpan folded_host, bool is_ip, uint8_t v6,
                                const uint8_t ip_b[16]) {
  for (; f != NULL; f = f->parent) {
    bool ok = false;
    for (size_t j = 0; j < f->host_count && !ok; j++) ok = ms_span_equal(ms_string_span(&f->hosts[j]), folded_host);
    if (!ok && is_ip)
      for (size_t r = 0; r < f->range_count && !ok; r++) ok = cidr_contains(&f->ranges[r], v6, ip_b);
    if (!ok) return false;
  }
  return true;
}
bool ms_net_filter_ip_allowed(const MsNetFilter *f, uint8_t v6, const uint8_t b[16]) {
  for (; f != NULL; f = f->parent) {
    bool ok = f->range_count == 0 && f->host_count > 0;
    for (size_t r = 0; r < f->range_count && !ok; r++) ok = cidr_contains(&f->ranges[r], v6, b);
    if (!ok) return false;
  }
  return true;
}
bool ms_net_filter_address_allowed(const MsNetFilter *f, const struct sockaddr *addr) {
  if (f == NULL) return true;
  uint8_t b[16] = {0}, v6 = 0;
  if (addr->sa_family == AF_INET)
    memcpy(b, &((const struct sockaddr_in *)(const void *)addr)->sin_addr, 4);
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
  } else
    return false;
  return ms_net_filter_ip_allowed(f, v6, b);
}

enum { TLS_NAME_BYTES = 256, TLS_ERROR_BYTES = 160, TLS_MAX_IO = 0x7fffffff, TLS_CIPHER_BYTES = 16 * 1024 };
struct MsNetTlsCtx {
  SSL_CTX *ssl;
  atomic_uint references;
  bool server;
  uint8_t *alpn;
  size_t alpn_length;
};
struct MsNetTls {
  SSL *ssl;
  BIO *in, *out;
  char error[TLS_ERROR_BYTES];
};

static int select_alpn(SSL *ssl, const unsigned char **out, unsigned char *out_len, const unsigned char *offered,
                       unsigned int offered_len, void *arg) {
  (void)ssl;
  const MsNetTlsCtx *ctx = arg;
  unsigned char *chosen = NULL;
  if (SSL_select_next_proto(&chosen, out_len, ctx->alpn, (unsigned int)ctx->alpn_length, offered, offered_len) !=
      OPENSSL_NPN_NEGOTIATED)
    return SSL_TLSEXT_ERR_NOACK;
  *out = chosen;
  return SSL_TLSEXT_ERR_OK;
}
void ms_net_tls_ctx_setup(void *ssl_ctx, uint8_t server) {
  SSL_CTX *ctx = ssl_ctx;
  SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
  SSL_CTX_set_mode(ctx, SSL_MODE_RELEASE_BUFFERS | SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
  SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF);
  SSL_CTX_set_options(ctx, SSL_OP_NO_TICKET | SSL_OP_NO_COMPRESSION | SSL_OP_NO_RENEGOTIATION);
  if (server == 0) SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
}
int32_t ms_net_tls_ctx_add_chain(void *ssl_ctx, void *x509) {
  return SSL_CTX_add_extra_chain_cert((SSL_CTX *)ssl_ctx, (X509 *)x509) == 1 ? 1 : 0;
}
int32_t ms_net_tls_ctx_system_roots(void *ssl_ctx) {
#ifdef _WIN32
  return SSL_CTX_load_verify_store((SSL_CTX *)ssl_ctx, "org.openssl.winstore://") == 1 ? 1 : 0;
#else
  return SSL_CTX_set_default_verify_paths((SSL_CTX *)ssl_ctx) == 1 ? 1 : 0;
#endif
}
void *ms_net_tls_ctx_wrap(void *ssl_ctx, uint8_t has_alpn, uint8_t server, const uint8_t *alpn, int64_t alpn_len) {
  MsNetTlsCtx *ctx = ms_alloc_zeroed(sizeof *ctx);
  atomic_init(&ctx->references, 1);
  ctx->ssl = ssl_ctx;
  ctx->server = server != 0;
  if (has_alpn != 0) {
    if (alpn_len > 0) {
      ctx->alpn = ms_alloc((size_t)alpn_len);
      memcpy(ctx->alpn, alpn, (size_t)alpn_len);
      ctx->alpn_length = (size_t)alpn_len;
    }
    if (ctx->server)
      SSL_CTX_set_alpn_select_cb(ctx->ssl, select_alpn, ctx);
    else if (SSL_CTX_set_alpn_protos(ctx->ssl, ctx->alpn, (unsigned int)ctx->alpn_length) != 0) {
      ERR_clear_error();
      ms_net_tls_ctx_release(ctx);
      return NULL;
    }
  }
  return ctx;
}
MsNetTlsCtx *ms_net_tls_ctx_retain(MsNetTlsCtx *ctx) {
  if (ctx != NULL) atomic_fetch_add(&ctx->references, 1);
  return ctx;
}
void ms_net_tls_ctx_release(MsNetTlsCtx *ctx) {
  if (ctx != NULL && atomic_fetch_sub(&ctx->references, 1) == 1) {
    SSL_CTX_free(ctx->ssl);
    ms_free(ctx->alpn);
    ms_free(ctx);
  }
}
uint8_t ms_net_ssl_verified(const void *ssl) {
  const SSL *s = ssl;
  X509 *leaf = SSL_get1_peer_certificate(s);
  const bool ok = leaf != NULL && SSL_get_verify_result(s) == X509_V_OK;
  X509_free(leaf);
  return ok ? 1 : 0;
}
void *ms_net_conn_ssl(const MsObj *h) {
  const MsNetTls *t = ms_net_handle_core(h)->tls;
  return t != NULL ? t->ssl : NULL;
}
void ms_net_listener_set_tls(const MsObj *listener, void *ctx) { ms_net_handle_core(listener)->tls_ctx = ctx; }
static void tls_free(MsNetTls *tls) {
  if (tls != NULL) {
    SSL_free(tls->ssl);
    ms_free(tls);
  }
}

static bool set_server_name(SSL *ssl, MsSpan host) {
  char name[TLS_NAME_BYTES];
  if (host.len == 0 || host.len >= sizeof name || ms_span_has_byte(host, 0)) return false;
  memcpy(name, host.ptr, host.len);
  name[host.len] = 0;
  SSL_set_hostflags(ssl, X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
  ASN1_OCTET_STRING *addr = a2i_IPADDRESS(name);
  const bool is_ip = addr != NULL;
  ASN1_OCTET_STRING_free(addr);
  return is_ip ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), name) == 1
               : SSL_set_tlsext_host_name(ssl, name) == 1 && SSL_set1_host(ssl, name) == 1;
}
static MsNetTls *tls_new(MsNetTlsCtx *ctx, MsSpan host) {
  MsNetTls *tls = ms_alloc_zeroed(sizeof *tls);
  tls->ssl = SSL_new(ctx->ssl);
  tls->in = BIO_new(BIO_s_mem());
  tls->out = BIO_new(BIO_s_mem());
  if (tls->ssl == NULL || tls->in == NULL || tls->out == NULL) {
    BIO_free(tls->in);
    BIO_free(tls->out);
    SSL_free(tls->ssl);
    ms_free(tls);
    return NULL;
  }
  BIO_set_mem_eof_return(tls->in, -1);
  SSL_set_bio(tls->ssl, tls->in, tls->out);
  if (ctx->server) {
    SSL_set_accept_state(tls->ssl);
    return tls;
  }
  SSL_set_connect_state(tls->ssl);
  if (!set_server_name(tls->ssl, host)) {
    tls_free(tls);
    return NULL;
  }
  return tls;
}
void ms_net_tls_incoming(MsNetTls *tls, MsSpan data) {
  for (size_t off = 0; off < data.len;) {
    const size_t chunk = data.len - off > TLS_MAX_IO ? TLS_MAX_IO : data.len - off;
    const int taken = BIO_write(tls->in, data.ptr + off, (int)chunk);
    if (taken <= 0) return;
    off += (size_t)taken;
  }
}
static MsNetTlsStep classify(MsNetTls *tls, int result) {
  const int err = SSL_get_error(tls->ssl, result);
  if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) return MS_NET_TLS_WANT_IO;
  if (err == SSL_ERROR_ZERO_RETURN) return MS_NET_TLS_CLOSED;
  const unsigned long code = ERR_get_error();
  if (code != 0) ERR_error_string_n(code, tls->error, sizeof tls->error);
  ERR_clear_error();
  if (tls->error[0] == 0) (void)snprintf(tls->error, sizeof tls->error, "%s", "TLS I/O error");
  return MS_NET_TLS_ERROR;
}
MsNetTlsStep ms_net_tls_read(MsNetTls *tls, uint8_t *buf, size_t cap, size_t *count) {
  const int r = SSL_read(tls->ssl, buf, (int)(cap > TLS_MAX_IO ? TLS_MAX_IO : cap));
  if (r > 0) {
    *count = (size_t)r;
    return MS_NET_TLS_DONE;
  }
  return classify(tls, r);
}
MsNetTlsStep ms_net_tls_write(MsNetTls *tls, const uint8_t *data, size_t len, size_t *count) {
  const int r = SSL_write(tls->ssl, data, (int)(len > TLS_MAX_IO ? TLS_MAX_IO : len));
  if (r > 0) {
    *count = (size_t)r;
    return MS_NET_TLS_DONE;
  }
  return classify(tls, r);
}
void ms_net_tls_shutdown(MsNetTls *tls) { (void)SSL_shutdown(tls->ssl); }
MsSpan ms_net_tls_alpn(const MsNetTls *tls) {
  const unsigned char *n = NULL;
  unsigned int l = 0;
  SSL_get0_alpn_selected(tls->ssl, &n, &l);
  return ms_span_of(n, l);
}
void ms_net_cipher_collect(MsNetCore *core, uint8_t **data, size_t *length) {
  BIO *out = core->tls->out;
  const size_t pending = BIO_ctrl_pending(out);
  if (pending == 0) {
    *data = NULL;
    *length = 0;
    return;
  }
  uint8_t *buf = ms_alloc(pending);
  size_t total = 0;
  while (total < pending) {
    const size_t rem = pending - total;
    const int n = BIO_read(out, buf + total, (int)(rem > TLS_MAX_IO ? TLS_MAX_IO : rem));
    if (n <= 0) break;
    total += (size_t)n;
  }
  *data = buf;
  *length = total;
}
typedef struct CipherWrite {
  uv_write_t request;
  uint8_t *data;
  void (*done)(void *, int);
  void *argument;
} CipherWrite;
static void on_cipher_written(uv_write_t *req, int status) {
  CipherWrite *w = req->data;
  if (w->done != NULL) w->done(w->argument, status);
  ms_free(w->data);
  ms_free(w);
}
int ms_net_cipher_flush(MsNetCore *core, void (*done)(void *arg, int status), void *arg) {
  uint8_t *data = NULL;
  size_t length = 0;
  ms_net_cipher_collect(core, &data, &length);
  if (length == 0) {
    ms_free(data);
    return 0;
  }
  CipherWrite *w = ms_alloc_zeroed(sizeof *w);
  *w = (CipherWrite){.data = data, .done = done, .argument = arg};
  w->request.data = w;
  uv_buf_t buf = uv_buf_init((char *)data, (unsigned int)length);
  const int code = uv_write(&w->request, &core->h.stream, &buf, 1, on_cipher_written);
  if (code != 0) {
    ms_free(data);
    ms_free(w);
    return code;
  }
  return 1;
}
typedef struct HandshakeOp {
  MsNetOp op;
  MsNetCore *core;
  MsNetTls *session;
  uint8_t *cipher;
} HandshakeOp;
static void handshake_release(MsNetOp *op) {
  HandshakeOp *h = (HandshakeOp *)op;
  tls_free(h->session);
  ms_free(h->cipher);
  ms_net_core_unref(h->core);
}
static void step(HandshakeOp *h);
static void on_alloc(uv_handle_t *handle, size_t suggested, uv_buf_t *buf) {
  (void)suggested;
  *buf = uv_buf_init((char *)((HandshakeOp *)((MsNetCore *)(void *)handle)->reading)->cipher, TLS_CIPHER_BYTES);
}
static void on_data(uv_stream_t *stream, ssize_t count, const uv_buf_t *buf) {
  (void)buf;
  MsNetCore *core = (MsNetCore *)(void *)stream;
  HandshakeOp *h = core->reading;
  if (count == 0 || h == NULL) return;
  core->reading = NULL;
  (void)uv_read_stop(stream);
  if (count < 0) {
    ms_net_op_done(&h->op, count == UV_EOF ? UV_ECONNRESET : (int)count);
    return;
  }
  ms_net_tls_incoming(core->tls, ms_span_of(h->cipher, (size_t)count));
  step(h);
}
static void on_final_flight(void *arg, int status) { ms_net_op_done(arg, status); }
static void step(HandshakeOp *h) {
  MsNetCore *core = h->core;
  const int r = SSL_do_handshake(core->tls->ssl);
  const MsNetTlsStep st = r == 1 ? MS_NET_TLS_DONE : classify(core->tls, r);
  if (st == MS_NET_TLS_DONE) {
    const int sent = ms_net_cipher_flush(core, on_final_flight, h);
    if (sent != 1) ms_net_op_done(&h->op, sent);
    return;
  }
  if (st != MS_NET_TLS_WANT_IO) {
    ms_net_op_done(&h->op, UV_EPROTO);
    return;
  }
  const int sent = ms_net_cipher_flush(core, NULL, NULL);
  if (sent < 0) {
    ms_net_op_done(&h->op, sent);
    return;
  }
  core->reading = h;
  const int code = uv_read_start(&core->h.stream, on_alloc, on_data);
  if (code != 0) {
    core->reading = NULL;
    ms_net_op_done(&h->op, code);
  }
}
static void handshake_start(MsNetOp *op) {
  HandshakeOp *h = (HandshakeOp *)op;
  MsNetCore *core = h->core;
  if (atomic_load(&core->closed) || core->broken)
    ms_net_op_done(op, MS_NET_CLOSED);
  else if (core->tls != NULL)
    ms_net_op_done(op, UV_EISCONN);
  else if (core->reading != NULL)
    ms_net_op_done(op, UV_EBUSY);
  else {
    core->tls = h->session;
    h->session = NULL;
    h->cipher = ms_alloc(TLS_CIPHER_BYTES);
    step(h);
  }
}
static void handshake_abandon(MsNetOp *op) {
  HandshakeOp *h = (HandshakeOp *)op;
  if (h->core->reading != h) return;
  h->core->reading = NULL;
  (void)uv_read_stop(&h->core->h.stream);
  ms_net_op_done(op, UV_ECANCELED);
}
static uint8_t upgrade(MsNetCore *core, MsNetTlsCtx *ctx, MsSpan host, int64_t timeout_ns, MsString *err) {
  *err = ms_string_empty();
  MsNetTls *session = tls_new(ctx, host);
  if (session == NULL) return MS_STATUS_INVALID_INPUT;
  HandshakeOp *h = ms_net_op_new(sizeof *h, handshake_start, handshake_abandon, handshake_release);
  atomic_fetch_add(&core->references, 1);
  h->core = core;
  h->session = session;
  const MsNetWait wait = ms_net_run(&h->op, timeout_ns);
  if (wait == MS_NET_WAIT_DONE && h->op.status == UV_EISCONN) {
    ms_net_op_free(&h->op);
    return MS_STATUS_INVALID_INPUT;
  }
  const bool protocol = wait == MS_NET_WAIT_DONE && h->op.status == UV_EPROTO;
  const uint8_t status = ms_net_finish(wait, wait == MS_NET_WAIT_DONE ? h->op.status : 0, "tls handshake", err);
  if (protocol) {
    ms_string_release(err);
    *err = ms_string_from_span(ms_span_of_text(core->tls->error));
  }
  if (wait == MS_NET_WAIT_DONE) ms_net_op_free(&h->op);
  if (status != MS_STATUS_OK) ms_net_core_close(core);
  return status;
}
uint8_t ms_net_tls_serve(MsNetCore *core, int64_t to, MsString *err) {
  return upgrade(core, core->tls_ctx, ms_span_of(NULL, 0), to, err);
}
uint8_t msstd_net_tls_upgrade(const MsObj *h, void *ctx_ptr, const MsString *server_name, uint8_t consume_old,
                              uint8_t has_to, int64_t to, MsObj **out, MsString *err) {
  *err = ms_string_empty();
  if (ctx_ptr == NULL) return MS_STATUS_INVALID_INPUT;
  const uint8_t st =
      upgrade(ms_net_handle_core(h), ctx_ptr, ms_string_span(server_name), ms_net_timeout(has_to, to), err);
  if (st == MS_STATUS_OK)
    *out = consume_old != 0 ? ms_net_handle_upgraded(h) : ms_net_handle_new(ms_net_handle_core(h));
  return st;
}
