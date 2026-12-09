/* runtime/std/net_rt.c: IP/CIDR codecs, the network loop (DNS and the HTTP client), socket handles, mutex, filters,
 * and TLS sessions. */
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
#include <afunix.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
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
/* An op is shared by its poster and the loop; the last of the two frees it. */
static void op_unref(MsNetOp *op) {
  if (atomic_fetch_sub(&op->references, 1) != 1) return;
  if (op->token != 0) (void)ms_token_free(op->token);
  ms_free(op);
}
void ms_net_op_done(MsNetOp *op, int status) {
  op->status = status;
  if (op->token != 0)
    ms_token_post_remote(op->token, 1);
  else if (op->sem != NULL)
    uv_sem_post(op->sem);
  op_unref(op);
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
  (void)op;
  ms_sched_teardown();
  uv_close((uv_handle_t *)&net.wake, NULL);
  uv_stop(&net.loop);
}
static void enqueue(MsNetOp *op);
static void net_release_all(void) {
  if (!atomic_exchange(&loop_started, false)) return;
  MsNetOp stop = {.start = shutdown_start}; /* on this stack: the join below outlives it */
  enqueue(&stop);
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
void *ms_net_op_new(size_t size, void (*start)(MsNetOp *)) {
  MsNetOp *op = ms_alloc_zeroed(size);
  op->start = start;
  atomic_init(&op->references, 2);
  return op;
}
void ms_net_post(MsNetOp *op) {
  atomic_fetch_sub(&op->references, 1);
  enqueue(op);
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
      op_unref(op);
      return;
    }
  }
  uv_sem_t sem;
  (void)uv_sem_init(&sem, 0);
  op->sem = &sem;
  enqueue(op);
  uv_sem_wait(&sem);
  uv_sem_destroy(&sem);
  op_unref(op);
}
int64_t ms_net_timeout(uint8_t has_to, int64_t to) { return has_to != 0 && to >= 0 ? to : -1; }

typedef struct MsNetHandle {
  MsObj header;
  MsNetCore *core;
  unsigned generation;
} MsNetHandle;
static void handle_drop(MsObj *o) {
  MsNetHandle *h = (MsNetHandle *)o;
  MsNetCore *core = h->core;
  ms_free(h);
  if (atomic_fetch_sub(&core->handles, 1) == 1) ms_net_core_close(core, false);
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
    dead.sock = (uintptr_t)-1; /* owns no socket: never released */
    atomic_store(&dead.released, true);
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
  if (atomic_fetch_sub(&c->ends, 1) == 1) ms_net_core_close(c, true);
}
void msstd_net_connection_close(const MsObj *h) { ms_net_core_close(ms_net_handle_core(h), true); }
void msstd_net_connection_close_if_last(const MsObj *h) { handle_close_if_last(h); }
MsObj *msstd_net_connection_share(const MsObj *h) { return handle_share(h); }
MsObj *msstd_net_connection_alias(const MsObj *h) { return ms_net_handle_new(ms_net_handle_core(h)); }
void msstd_net_connection_local_address(const MsObj *h, MsString *out) {
  *out = ms_string_clone(&ms_net_handle_core(h)->local);
}
void msstd_net_listener_address(const MsObj *h, MsString *out) {
  *out = ms_string_clone(&ms_net_handle_core(h)->local);
}
void msstd_net_listener_close(const MsObj *h) { ms_net_core_close(ms_net_handle_core(h), true); }
MsObj *msstd_net_listener_share(const MsObj *h) { return ms_net_handle_new(ms_net_handle_core(h)); }
void msstd_net_datagram_address(const MsObj *h, MsString *out) {
  *out = ms_string_clone(&ms_net_handle_core(h)->local);
}
void msstd_net_datagram_close(const MsObj *h) { ms_net_core_close(ms_net_handle_core(h), true); }
void msstd_net_datagram_close_if_last(const MsObj *h) { handle_close_if_last(h); }
MsObj *msstd_net_datagram_share(const MsObj *h) { return handle_share(h); }

void ms_net_address_text(const struct sockaddr *address, MsString *out) {
  if (address->sa_family == AF_UNIX) {
    const char *path = ((const struct sockaddr_un *)(const void *)address)->sun_path;
    *out = ms_string_from_span(ms_span_of((const uint8_t *)path, strnlen(path, sizeof(struct sockaddr_un) - 2)));
    return;
  }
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
uint8_t ms_net_finish(int status, const char *operation, MsString *err) {
  *err = ms_string_empty();
  switch (status) {
    case 0: return MS_STATUS_OK;
    case MS_NET_CANCELLED: return MS_STATUS_CANCELLED;
    case MS_NET_TIMED_OUT: return MS_STATUS_TIMED_OUT;
    case MS_NET_CLOSED: return MS_STATUS_CLOSED;
    case UV_EACCES: return MS_STATUS_PERMISSION_DENIED;
    default: break;
  }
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

enum { TLS_NAME_BYTES = 256, TLS_ERROR_BYTES = 160, TLS_MAX_IO = 0x7fffffff };
struct MsNetTlsCtx {
  SSL_CTX *ssl;
  atomic_uint references;
  bool server;
  uint8_t *alpn;
  size_t alpn_length;
};
/* A session reads and writes the socket itself; `lock` serializes the tasks, on any thread, that use it. */
struct MsNetTls {
  SSL *ssl;
  MsSpin lock;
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
  /* A peer that closes TCP without close_notify ends the stream, as most HTTPS peers do. */
  SSL_CTX_set_options(ctx->ssl, SSL_OP_IGNORE_UNEXPECTED_EOF);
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
void ms_net_tls_free(MsNetTls *tls) {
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
static MsNetTls *tls_new(MsNetTlsCtx *ctx, MsSpan host, uintptr_t sock) {
  MsNetTls *tls = ms_alloc_zeroed(sizeof *tls);
  tls->ssl = SSL_new(ctx->ssl);
  if (tls->ssl == NULL || SSL_set_fd(tls->ssl, (int)sock) != 1) {
    ms_net_tls_free(tls);
    return NULL;
  }
  if (ctx->server) {
    SSL_set_accept_state(tls->ssl);
    return tls;
  }
  SSL_set_connect_state(tls->ssl);
  if (!set_server_name(tls->ssl, host)) {
    ms_net_tls_free(tls);
    return NULL;
  }
  return tls;
}
/* The step after an SSL call that returned `result`, read under the session lock. */
static MsNetTlsStep classify(MsNetTls *tls, int result) {
  const int err = SSL_get_error(tls->ssl, result);
  if (err == SSL_ERROR_WANT_READ) return MS_NET_TLS_WANT_READ;
  if (err == SSL_ERROR_WANT_WRITE) return MS_NET_TLS_WANT_WRITE;
  if (err == SSL_ERROR_ZERO_RETURN) return MS_NET_TLS_CLOSED;
  const unsigned long code = ERR_get_error();
  if (code != 0) ERR_error_string_n(code, tls->error, sizeof tls->error);
  ERR_clear_error();
  if (tls->error[0] == 0) (void)snprintf(tls->error, sizeof tls->error, "%s", "TLS I/O error");
  return MS_NET_TLS_ERROR;
}
typedef enum { TLS_READ, TLS_WRITE, TLS_SHUTDOWN, TLS_HANDSHAKE } TlsCall;
static MsNetTlsStep tls_call(MsNetTls *tls, TlsCall call, uint8_t *buf, size_t len, size_t *count) {
  const int n = (int)(len > TLS_MAX_IO ? TLS_MAX_IO : len);
  ms_spin_lock(&tls->lock);
  ERR_clear_error(); /* SSL_get_error reads the thread's queue, which other OpenSSL users on this thread share */
  const int r = call == TLS_READ       ? SSL_read(tls->ssl, buf, n)
                : call == TLS_WRITE    ? SSL_write(tls->ssl, buf, n)
                : call == TLS_SHUTDOWN ? (SSL_shutdown(tls->ssl) >= 0 ? 1 : -1)
                                       : SSL_do_handshake(tls->ssl);
  const MsNetTlsStep step = r > 0 ? MS_NET_TLS_DONE : classify(tls, r);
  ms_spin_unlock(&tls->lock);
  if (count != NULL) *count = r > 0 ? (size_t)r : 0;
  return step;
}
MsNetTlsStep ms_net_tls_read(MsNetTls *tls, uint8_t *buf, size_t cap, size_t *count) {
  return tls_call(tls, TLS_READ, buf, cap, count);
}
MsNetTlsStep ms_net_tls_write(MsNetTls *tls, const uint8_t *data, size_t len, size_t *count) {
  return tls_call(tls, TLS_WRITE, (uint8_t *)(uintptr_t)data, len, count);
}
MsNetTlsStep ms_net_tls_shutdown(MsNetTls *tls) { return tls_call(tls, TLS_SHUTDOWN, NULL, 0, NULL); }
MsSpan ms_net_tls_alpn(const MsNetTls *tls) {
  const unsigned char *n = NULL;
  unsigned int l = 0;
  SSL_get0_alpn_selected(tls->ssl, &n, &l);
  return ms_span_of(n, l);
}
/* Runs the handshake on the calling task, waiting on the socket between steps; a failure closes the socket. */
static uint8_t upgrade(MsNetCore *core, MsNetTlsCtx *ctx, MsSpan host, int64_t timeout_ns, MsString *err) {
  *err = ms_string_empty();
  MsNetTls *tls = tls_new(ctx, host, core->sock);
  if (tls == NULL) return MS_STATUS_INVALID_INPUT;
  ms_spin_lock(&core->lock);
  const bool fresh = core->tls == NULL && !atomic_load(&core->closed);
  if (fresh) core->tls = tls;
  ms_spin_unlock(&core->lock);
  if (!fresh) {
    ms_net_tls_free(tls);
    return atomic_load(&core->closed) ? ms_net_finish(MS_NET_CLOSED, "tls handshake", err) : MS_STATUS_INVALID_INPUT;
  }
  if (!ms_net_core_enter(core)) return ms_net_finish(MS_NET_CLOSED, "tls handshake", err);
  const int64_t deadline = ms_sched_deadline_after(timeout_ns);
  int code = 0;
  for (;;) {
    const bool reads = !atomic_load(&core->closed);
    const MsNetTlsStep step = reads ? tls_call(tls, TLS_HANDSHAKE, NULL, 0, NULL) : MS_NET_TLS_ERROR;
    if (!reads) code = MS_NET_CLOSED;
    if (step == MS_NET_TLS_DONE || !reads) break;
    if (step != MS_NET_TLS_WANT_READ && step != MS_NET_TLS_WANT_WRITE) {
      code = step == MS_NET_TLS_CLOSED ? UV_ECONNRESET : UV_EPROTO;
      break;
    }
    code = ms_net_wait(core, step == MS_NET_TLS_WANT_WRITE ? MS_NET_FOR_WRITE : MS_NET_FOR_READ, false, deadline);
    if (code != 0) break;
  }
  (void)ms_net_core_leave(core, 0);
  const uint8_t status = ms_net_finish(code, "tls handshake", err);
  if (code == UV_EPROTO) {
    ms_string_release(err);
    *err = ms_string_from_span(ms_span_of_text(tls->error));
  }
  if (status != MS_STATUS_OK) ms_net_core_close(core, false);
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
