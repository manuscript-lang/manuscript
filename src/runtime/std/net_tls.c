/* runtime/std/net_tls.c: OpenSSL macro/platform shims, memory-BIO TLS engine, and loop-thread handshake/pump. */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "base/alloc.h"
#include "runtime/std/net_rt.h"

enum { NAME_BYTES = 256, ERROR_BYTES = 160, MAX_IO = 0x7fffffff, CIPHER_BYTES = 16 * 1024 };

struct MsNetTlsCtx { SSL_CTX *ssl; atomic_uint references; bool server; uint8_t *alpn; size_t alpn_length; };
struct MsNetTls { SSL *ssl; BIO *in, *out; char error[ERROR_BYTES]; };

static int select_alpn(SSL *ssl, const unsigned char **out, unsigned char *out_len, const unsigned char *offered,
                       unsigned int offered_len, void *arg) {
  const MsNetTlsCtx *ctx = arg;
  unsigned char *chosen = NULL;
  (void)ssl;
  if (SSL_select_next_proto(&chosen, out_len, ctx->alpn, (unsigned int)ctx->alpn_length, offered, offered_len) != OPENSSL_NPN_NEGOTIATED)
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
    if (alpn_len > 0) { ctx->alpn = ms_alloc((size_t)alpn_len); memcpy(ctx->alpn, alpn, (size_t)alpn_len); ctx->alpn_length = (size_t)alpn_len; }
    if (ctx->server) SSL_CTX_set_alpn_select_cb(ctx->ssl, select_alpn, ctx);
    else if (SSL_CTX_set_alpn_protos(ctx->ssl, ctx->alpn, (unsigned int)ctx->alpn_length) != 0) {
      ERR_clear_error();
      ms_net_tls_ctx_release(ctx);
      return NULL;
    }
  }
  return ctx;
}

MsNetTlsCtx *ms_net_tls_ctx_retain(MsNetTlsCtx *ctx) { if (ctx != NULL) atomic_fetch_add(&ctx->references, 1); return ctx; }
void ms_net_tls_ctx_release(MsNetTlsCtx *ctx) {
  if (ctx != NULL && atomic_fetch_sub(&ctx->references, 1) == 1) { SSL_CTX_free(ctx->ssl); ms_free(ctx->alpn); ms_free(ctx); }
}

uint8_t ms_net_ssl_verified(const void *ssl) {
  const SSL *s = ssl;
  X509 *leaf = SSL_get1_peer_certificate(s);
  const bool ok = leaf != NULL && SSL_get_verify_result(s) == X509_V_OK;
  X509_free(leaf);
  return ok ? 1 : 0;
}
void *ms_net_conn_ssl(const MsObj *h) { const MsNetTls *t = ms_net_handle_core(h)->tls; return t != NULL ? t->ssl : NULL; }
void ms_net_listener_set_tls(const MsObj *listener, void *ctx) { ms_net_handle_core(listener)->tls_ctx = ctx; }

/* ---- Memory-BIO TLS session ---- */

static bool set_server_name(SSL *ssl, MsSpan host) {
  char name[NAME_BYTES];
  if (host.len == 0 || host.len >= sizeof name || ms_span_has_byte(host, 0)) return false;
  memcpy(name, host.ptr, host.len);
  name[host.len] = 0;
  SSL_set_hostflags(ssl, X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
  ASN1_OCTET_STRING *address = a2i_IPADDRESS(name);
  const bool is_ip = address != NULL;
  ASN1_OCTET_STRING_free(address);
  return is_ip ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), name) == 1
               : SSL_set_tlsext_host_name(ssl, name) == 1 && SSL_set1_host(ssl, name) == 1;
}

static MsNetTls *tls_new(MsNetTlsCtx *ctx, MsSpan host) {
  MsNetTls *tls = ms_alloc_zeroed(sizeof *tls);
  tls->ssl = SSL_new(ctx->ssl);
  tls->in = BIO_new(BIO_s_mem());
  tls->out = BIO_new(BIO_s_mem());
  if (tls->ssl == NULL || tls->in == NULL || tls->out == NULL) {
    BIO_free(tls->in); BIO_free(tls->out); SSL_free(tls->ssl); ms_free(tls);
    return NULL;
  }
  BIO_set_mem_eof_return(tls->in, -1);
  SSL_set_bio(tls->ssl, tls->in, tls->out);
  if (ctx->server) { SSL_set_accept_state(tls->ssl); return tls; }
  SSL_set_connect_state(tls->ssl);
  if (!set_server_name(tls->ssl, host)) { ms_net_tls_free(tls); return NULL; }
  return tls;
}

void ms_net_tls_free(MsNetTls *tls) { if (tls != NULL) { SSL_free(tls->ssl); ms_free(tls); } }

void ms_net_tls_incoming(MsNetTls *tls, MsSpan data) {
  for (size_t off = 0; off < data.len;) {
    const size_t chunk = data.len - off > MAX_IO ? MAX_IO : data.len - off;
    const int taken = BIO_write(tls->in, data.ptr + off, (int)chunk);
    if (taken <= 0) return;
    off += (size_t)taken;
  }
}

size_t ms_net_tls_outgoing_pending(const MsNetTls *tls) { return BIO_ctrl_pending(tls->out); }
size_t ms_net_tls_outgoing(MsNetTls *tls, uint8_t *buf, size_t cap) {
  if (BIO_ctrl_pending(tls->out) == 0) return 0;
  const int taken = BIO_read(tls->out, buf, (int)(cap > MAX_IO ? MAX_IO : cap));
  return taken < 0 ? 0 : (size_t)taken;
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
  const int r = SSL_read(tls->ssl, buf, (int)(cap > MAX_IO ? MAX_IO : cap));
  if (r > 0) { *count = (size_t)r; return MS_NET_TLS_DONE; }
  return classify(tls, r);
}
MsNetTlsStep ms_net_tls_write(MsNetTls *tls, const uint8_t *data, size_t len, size_t *count) {
  const int r = SSL_write(tls->ssl, data, (int)(len > MAX_IO ? MAX_IO : len));
  if (r > 0) { *count = (size_t)r; return MS_NET_TLS_DONE; }
  return classify(tls, r);
}
void ms_net_tls_shutdown(MsNetTls *tls) { (void)SSL_shutdown(tls->ssl); }
MsSpan ms_net_tls_alpn(const MsNetTls *tls) {
  const unsigned char *name = NULL;
  unsigned int length = 0;
  SSL_get0_alpn_selected(tls->ssl, &name, &length);
  return ms_span_of(name, length);
}

/* ---- Ciphertext pump and handshake on ms_net_loop() ---- */

void ms_net_cipher_collect(MsNetCore *core, uint8_t **data, size_t *length) {
  const size_t pending = ms_net_tls_outgoing_pending(core->tls);
  if (pending == 0) { *data = NULL; *length = 0; return; }
  uint8_t *buf = ms_alloc(pending);
  size_t total = 0;
  while (total < pending) {
    const size_t n = ms_net_tls_outgoing(core->tls, buf + total, pending - total);
    if (n == 0) break;
    total += n;
  }
  *data = buf;
  *length = total;
}

typedef struct CipherWrite { uv_write_t request; uint8_t *data; void (*done)(void *, int); void *argument; } CipherWrite;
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
  if (length == 0) { ms_free(data); return 0; }
  CipherWrite *w = ms_alloc_zeroed(sizeof *w);
  *w = (CipherWrite){.data = data, .done = done, .argument = arg};
  w->request.data = w;
  uv_buf_t buf = uv_buf_init((char *)data, (unsigned int)length);
  const int code = uv_write(&w->request, &core->h.stream, &buf, 1, on_cipher_written);
  if (code != 0) { ms_free(data); ms_free(w); return code; }
  return 1;
}

typedef struct HandshakeOp { MsNetOp op; MsNetCore *core; MsNetTls *session; uint8_t *cipher; } HandshakeOp;
static void handshake_release(MsNetOp *op) {
  HandshakeOp *h = (HandshakeOp *)op;
  ms_net_tls_free(h->session);
  ms_free(h->cipher);
  ms_net_core_unref(h->core);
}
static void step(HandshakeOp *h);
static void on_alloc(uv_handle_t *handle, size_t suggested, uv_buf_t *buf) {
  HandshakeOp *h = ((MsNetCore *)(void *)handle)->reading;
  (void)suggested;
  *buf = uv_buf_init((char *)h->cipher, CIPHER_BYTES);
}
static void on_data(uv_stream_t *stream, ssize_t count, const uv_buf_t *buf) {
  MsNetCore *core = (MsNetCore *)(void *)stream;
  HandshakeOp *h = core->reading;
  (void)buf;
  if (count == 0 || h == NULL) return;
  core->reading = NULL;
  (void)uv_read_stop(stream);
  if (count < 0) { ms_net_op_done(&h->op, count == UV_EOF ? UV_ECONNRESET : (int)count); return; }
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
  if (st != MS_NET_TLS_WANT_IO) { ms_net_op_done(&h->op, UV_EPROTO); return; }
  const int sent = ms_net_cipher_flush(core, NULL, NULL);
  if (sent < 0) { ms_net_op_done(&h->op, sent); return; }
  core->reading = h;
  const int code = uv_read_start(&core->h.stream, on_alloc, on_data);
  if (code != 0) { core->reading = NULL; ms_net_op_done(&h->op, code); }
}
static void handshake_start(MsNetOp *op) {
  HandshakeOp *h = (HandshakeOp *)op;
  MsNetCore *core = h->core;
  if (atomic_load(&core->closed) || core->broken) ms_net_op_done(op, MS_NET_CLOSED);
  else if (core->tls != NULL) ms_net_op_done(op, UV_EISCONN);
  else if (core->reading != NULL) ms_net_op_done(op, UV_EBUSY);
  else { core->tls = h->session; h->session = NULL; h->cipher = ms_alloc(CIPHER_BYTES); step(h); }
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
  if (wait == MS_NET_WAIT_DONE && h->op.status == UV_EISCONN) { ms_net_op_free(&h->op); return MS_STATUS_INVALID_INPUT; }
  const bool protocol = wait == MS_NET_WAIT_DONE && h->op.status == UV_EPROTO;
  const uint8_t status = ms_net_finish(wait, wait == MS_NET_WAIT_DONE ? h->op.status : 0, "tls handshake", err);
  if (protocol) { ms_string_release(err); *err = ms_string_from_span(ms_span_of_text(core->tls->error)); }
  if (wait == MS_NET_WAIT_DONE) ms_net_op_free(&h->op);
  if (status != MS_STATUS_OK) ms_net_core_close(core);
  return status;
}

uint8_t ms_net_tls_serve(MsNetCore *core, int64_t to, MsString *err) { return upgrade(core, core->tls_ctx, ms_span_of(NULL, 0), to, err); }

uint8_t msstd_net_tls_upgrade(const MsObj *h, void *ctx_ptr, const MsString *server_name, uint8_t consume_old,
                              uint8_t has_to, int64_t to, MsObj **out, MsString *err) {
  *err = ms_string_empty();
  if (ctx_ptr == NULL) return MS_STATUS_INVALID_INPUT;
  const uint8_t status = upgrade(ms_net_handle_core(h), ctx_ptr, ms_string_span(server_name), ms_net_timeout(has_to, to), err);
  if (status == MS_STATUS_OK) *out = consume_old != 0 ? ms_net_handle_upgraded(h) : ms_net_handle_new(ms_net_handle_core(h));
  return status;
}
