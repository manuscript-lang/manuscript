/* runtime/std/tls.c: TLS contexts, sessions, handshakes, connection facts, and X.509 certificates for @std/net/tls.
 * The sole file calling OpenSSL's SSL and X509 APIs. */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>
#include <stdio.h>
#include <string.h>
#include "abi/abi.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/cstr.h"
#include "base/string.h"
#include "base/utf8.h"
#include "runtime/core/task.h"
#include "runtime/std/net_rt.h"

enum { TLS_NAME_BYTES = 256, TLS_ERROR_BYTES = 160, TLS_MAX_IO = 0x7fffffff, OID_TEXT_MAX = 80 };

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

/* ---- shared OpenSSL helpers ---- */

static bool load_system_roots(X509_STORE *store) {
#ifdef _WIN32
  return X509_STORE_load_store(store, "org.openssl.winstore://") == 1;
#else
  return X509_STORE_set_default_paths(store) == 1;
#endif
}

/* Configures hostname or IP verification on `param` (and SNI on `ssl` when non-NULL). */
static bool set_verify_name(X509_VERIFY_PARAM *param, SSL *ssl, MsSpan name) {
  if (name.len >= 2 && name.ptr[0] == '[' && name.ptr[name.len - 1] == ']')
    name = ms_span_of(name.ptr + 1, name.len - 2);
  if (name.len == 0 || (ssl != NULL && name.len >= TLS_NAME_BYTES) || ms_span_has_byte(name, 0)) return false;
  MsStackCStr buf;
  const char *host = ms_stack_cstr_init(&buf, name);
  X509_VERIFY_PARAM_set_hostflags(param, X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
  ASN1_OCTET_STRING *ip = a2i_IPADDRESS(host);
  const bool is_ip = ip != NULL;
  ASN1_OCTET_STRING_free(ip);
  const bool ok = is_ip ? X509_VERIFY_PARAM_set1_ip_asc(param, host) == 1
                        : (ssl == NULL || SSL_set_tlsext_host_name(ssl, (char *)(uintptr_t)host) == 1) &&
                              X509_VERIFY_PARAM_set1_host(param, host, name.len) == 1;
  ms_stack_cstr_free(&buf);
  return ok;
}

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

void ms_net_tls_free(MsNetTls *tls) {
  if (tls != NULL) {
    SSL_free(tls->ssl);
    ms_free(tls);
  }
}

/* ---- contexts ---- */

static BIO *bio_of(const MsString *text) {
  const MsSpan s = ms_string_span(text);
  if (s.len == 0 || s.len > 0x7fffffff) return NULL;
  return BIO_new_mem_buf(s.ptr, (int)s.len);
}

static bool store_add_cert(X509_STORE *store, X509 *cert) {
  if (X509_STORE_add_cert(store, cert) == 1) return true;
  if (ERR_GET_REASON(ERR_peek_last_error()) == X509_R_CERT_ALREADY_IN_HASH_TABLE) {
    ERR_clear_error();
    return true;
  }
  return false;
}

static bool add_pem_roots(SSL_CTX *ctx, const MsString *roots_pem) {
  X509_STORE *store = SSL_CTX_get_cert_store(ctx);
  BIO *bio = bio_of(roots_pem);
  if (store == NULL || bio == NULL) {
    BIO_free(bio);
    return false;
  }
  int count = 0;
  bool ok = true;
  for (X509 *cert; ok && (cert = PEM_read_bio_X509(bio, NULL, NULL, NULL)) != NULL;) {
    count++;
    if (!store_add_cert(store, cert)) ok = false;
    X509_free(cert);
  }
  BIO_free(bio);
  ERR_clear_error();
  return ok && count > 0;
}

/* The certificate chain of `cert_pem` (leaf first) and its private key. */
static bool use_identity(SSL_CTX *ctx, const MsString *cert_pem, const MsString *key_pem) {
  BIO *cert_bio = bio_of(cert_pem), *key_bio = bio_of(key_pem);
  bool ok = cert_bio != NULL && key_bio != NULL;
  X509 *leaf = ok ? PEM_read_bio_X509(cert_bio, NULL, NULL, NULL) : NULL;
  ok = leaf != NULL && SSL_CTX_use_certificate(ctx, leaf) == 1;
  X509_free(leaf);
  while (ok) {
    X509 *extra = PEM_read_bio_X509(cert_bio, NULL, NULL, NULL);
    if (extra == NULL) break;
    if (SSL_CTX_add_extra_chain_cert(ctx, extra) != 1) {
      X509_free(extra);
      ok = false;
    }
  }
  ERR_clear_error();
  if (ok) {
    EVP_PKEY *pkey = PEM_read_bio_PrivateKey(key_bio, NULL, NULL, NULL);
    ok = pkey != NULL && SSL_CTX_use_PrivateKey(ctx, pkey) == 1 && SSL_CTX_check_private_key(ctx) == 1;
    EVP_PKEY_free(pkey);
    ERR_clear_error();
  }
  BIO_free(cert_bio);
  BIO_free(key_bio);
  return ok;
}

/* The trust roots: `roots_pem` when given, else the system roots. */
static bool use_roots(SSL_CTX *ctx, const MsString *roots_pem) {
  if (ms_string_span(roots_pem).len == 0) return load_system_roots(SSL_CTX_get_cert_store(ctx));
  return add_pem_roots(ctx, roots_pem);
}

typedef struct Identity {
  const MsString *certificate_pem, *private_key_pem, *roots_pem;
  bool require_client_certificate;
} Identity;

static bool configure_server(SSL_CTX *ctx, const Identity *id) {
  if (!use_identity(ctx, id->certificate_pem, id->private_key_pem)) return false;
  if (ms_string_span(id->roots_pem).len == 0 && !id->require_client_certificate) return true;
  if (!use_roots(ctx, id->roots_pem)) return false;
  SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | (id->require_client_certificate ? SSL_VERIFY_FAIL_IF_NO_PEER_CERT : 0),
                     NULL);
  return true;
}

static bool configure_client(SSL_CTX *ctx, const Identity *id) {
  if (ms_string_span(id->certificate_pem).len != 0 && !use_identity(ctx, id->certificate_pem, id->private_key_pem))
    return false;
  return use_roots(ctx, id->roots_pem);
}

/* A context for one side, or NULL when the arguments do not make a usable one. `alpn` is the wire form of the
 * protocol names (empty for none). A client cannot demand a client certificate. */
MsNetTlsCtx *ms_tls_ctx_build(uint8_t server, const MsString *certificate_pem, const MsString *private_key_pem,
                              const MsString *roots_pem, uint8_t require_client_certificate, const MsBytes *alpn) {
  if (!server && require_client_certificate) return NULL;
  const Identity id = {certificate_pem, private_key_pem, roots_pem, require_client_certificate != 0};
  SSL_CTX *ssl_ctx = SSL_CTX_new(server ? TLS_server_method() : TLS_client_method());
  if (ssl_ctx == NULL) return NULL;
  SSL_CTX_set_min_proto_version(ssl_ctx, TLS1_2_VERSION);
  SSL_CTX_set_mode(ssl_ctx,
                   SSL_MODE_RELEASE_BUFFERS | SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
  SSL_CTX_set_session_cache_mode(ssl_ctx, SSL_SESS_CACHE_OFF);
  SSL_CTX_set_num_tickets(ssl_ctx, 0);
  /* A peer that closes TCP without close_notify ends the stream, as most HTTPS peers do. */
  SSL_CTX_set_options(
      ssl_ctx, SSL_OP_NO_TICKET | SSL_OP_NO_COMPRESSION | SSL_OP_NO_RENEGOTIATION | SSL_OP_IGNORE_UNEXPECTED_EOF);
  if (server == 0) SSL_CTX_set_verify(ssl_ctx, SSL_VERIFY_PEER, NULL);
  if (!(server ? configure_server(ssl_ctx, &id) : configure_client(ssl_ctx, &id))) {
    SSL_CTX_free(ssl_ctx);
    ERR_clear_error();
    return NULL;
  }
  MsNetTlsCtx *ctx = ms_alloc_zeroed(sizeof *ctx);
  atomic_init(&ctx->references, 1);
  ctx->ssl = ssl_ctx;
  ctx->server = server != 0;
  const MsSpan wire = ms_bytes_span(alpn);
  if (wire.len > 0) {
    ctx->alpn = ms_alloc(wire.len);
    memcpy(ctx->alpn, wire.ptr, wire.len);
    ctx->alpn_length = wire.len;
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

/* ---- sessions and handshakes ---- */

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
  if (!set_verify_name(SSL_get0_param(tls->ssl), tls->ssl, host)) {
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
static uint8_t upgrade(MsNetCore *core, MsNetTlsCtx *ctx, MsSpan host, int64_t timeout_ns, MsErr *err) {
  ms_err_set(err, ms_string_empty());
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
    ms_err_release(err);
    ms_err_set(err, ms_string_from_span(ms_span_of_text(tls->error)));
  }
  if (status != MS_STATUS_OK) ms_net_core_close(core, false);
  return status;
}

uint8_t ms_net_tls_serve(MsNetCore *core, int64_t to, MsErr *err) {
  return upgrade(core, core->tls_ctx, ms_span_of(NULL, 0), to, err);
}

uint8_t msstd_net_tls_upgrade(const void *h, void *ctx_ptr, const MsString *server_name, uint8_t consume_old,
                              uint8_t has_to, int64_t to, void **out, MsErr *err) {
  *out = NULL;
  ms_err_set(err, ms_string_empty());
  if (ctx_ptr == NULL) return MS_STATUS_INVALID_INPUT;
  const uint8_t st =
      upgrade(ms_net_handle_core(h), ctx_ptr, ms_string_span(server_name), ms_net_timeout(has_to, to), err);
  if (st == MS_STATUS_OK)
    *out = consume_old != 0 ? ms_net_handle_upgraded(h) : ms_net_handle_new(ms_net_handle_core(h));
  return st;
}

/* ---- connection facts ---- */

static void push_der(MsList *list, X509 *cert) {
  uint8_t *der = NULL;
  const int n = i2d_X509(cert, &der);
  if (n > 0 && der != NULL) {
    const MsBytes bytes = ms_bytes_from_span(ms_span_of(der, (size_t)n));
    ms_list_push(list, sizeof bytes, &bytes);
  }
  OPENSSL_free(der);
}

/* The facts of the TLS session of `handle`; false when it has none. The peer's certificates are its leaf unless the
 * chain starts with it, then the chain. */
uint8_t ms_tls_info(const void *handle, MsTlsInfo *out) {
  MsNetTls *t = ms_net_handle_core(handle)->tls;
  if (t == NULL) return 0;
  ms_spin_lock(&t->lock);
  const SSL *s = t->ssl;
  out->version = SSL_version(s);
  const SSL_CIPHER *cipher = SSL_get_current_cipher(s);
  out->cipher_suite = cipher == NULL ? 0 : SSL_CIPHER_get_protocol_id(cipher);
  const MsSpan alpn = ms_net_tls_alpn(t);
  out->alpn = alpn.len > 0 && ms_utf8_is_valid(alpn.ptr, alpn.len) ? ms_string_from_span(alpn) : ms_string_empty();
  X509 *leaf = SSL_get1_peer_certificate(s);
  STACK_OF(X509) *chain = SSL_get_peer_cert_chain(s);
  const int chain_len = chain == NULL ? 0 : sk_X509_num(chain);
  const bool in_chain = leaf != NULL && chain_len > 0 && X509_cmp(sk_X509_value(chain, 0), leaf) == 0;
  out->certs = (MsList){0};
  if (leaf != NULL && !in_chain) push_der(&out->certs, leaf);
  for (int i = 0; i < chain_len; i++) push_der(&out->certs, sk_X509_value(chain, i));
  out->verified = (leaf != NULL && SSL_get_verify_result(s) == X509_V_OK) ? 1 : 0;
  X509_free(leaf);
  ms_spin_unlock(&t->lock);
  return 1;
}

/* ---- certificates ---- */

static X509 *parse_der(MsSpan der) {
  if (der.len == 0 || der.len > LONG_MAX) return NULL;
  const uint8_t *p = der.ptr;
  X509 *cert = d2i_X509(NULL, &p, (long)der.len);
  if (cert != NULL && p != der.ptr + der.len) {
    X509_free(cert);
    return NULL;
  }
  return cert;
}

/* Seconds since the epoch of `time`, or false. */
static bool time_seconds(const ASN1_TIME *time, int64_t *out) {
  if (time == NULL) return false;
  ASN1_TIME *epoch = ASN1_TIME_set(NULL, 0);
  if (epoch == NULL) return false;
  int days = 0, secs = 0;
  const bool ok = ASN1_TIME_diff(&days, &secs, epoch, time) == 1;
  ASN1_TIME_free(epoch);
  *out = (int64_t)days * 86400 + secs;
  return ok;
}

/* The attribute type and UTF-8 value of each entry of `name`, in order; an entry OpenSSL cannot convert is skipped. */
static void dn_entries(const X509_NAME *name, MsList *out) {
  if (name == NULL) return;
  const int count = X509_NAME_entry_count(name);
  for (int i = 0; i < count; i++) {
    const X509_NAME_ENTRY *entry = X509_NAME_get_entry(name, i);
    const ASN1_STRING *data = entry == NULL ? NULL : X509_NAME_ENTRY_get_data(entry);
    const ASN1_OBJECT *obj = entry == NULL ? NULL : X509_NAME_ENTRY_get_object(entry);
    if (data == NULL || obj == NULL) continue;
    uint8_t *utf8 = NULL;
    const int len = ASN1_STRING_to_UTF8(&utf8, data);
    if (len < 0) {
      OPENSSL_free(utf8);
      continue;
    }
    char oid[OID_TEXT_MAX];
    const int n = OBJ_obj2txt(oid, OID_TEXT_MAX, obj, 1);
    MsDnEntry row = {.oid = n <= 0 ? ms_string_empty()
                                   : ms_string_from_span(ms_span_of((const uint8_t *)oid,
                                                                    (size_t)(n < OID_TEXT_MAX ? n : OID_TEXT_MAX - 1))),
                     .value = ms_bytes_from_span(ms_span_of(utf8, len > 0 ? (size_t)len : 0))};
    OPENSSL_free(utf8);
    ms_list_push(out, sizeof row, &row);
  }
}

static void dns_names(X509 *cert, MsList *out) {
  GENERAL_NAMES *names = X509_get_ext_d2i(cert, NID_subject_alt_name, NULL, NULL);
  if (names == NULL) return;
  const int count = sk_GENERAL_NAME_num(names);
  for (int i = 0; i < count; i++) {
    const GENERAL_NAME *g = sk_GENERAL_NAME_value(names, i);
    if (g == NULL || g->type != GEN_DNS || g->d.dNSName == NULL) continue;
    const int len = ASN1_STRING_length(g->d.dNSName);
    const uint8_t *data = ASN1_STRING_get0_data(g->d.dNSName);
    if (len < 0 || (len > 0 && data == NULL)) continue;
    const MsString name = len > 0 && ms_utf8_is_valid(data, (size_t)len)
                              ? ms_string_from_span(ms_span_of(data, (size_t)len))
                              : ms_string_empty();
    ms_list_push(out, sizeof name, &name);
  }
  GENERAL_NAMES_free(names);
}

/* The identity and validity of a DER certificate; false when it does not parse or has no usable validity. */
uint8_t ms_cert_describe(const MsBytes *der, MsCertInfo *out) {
  X509 *cert = parse_der(ms_bytes_span(der));
  if (cert == NULL) return 0;
  int64_t from = 0, to = 0;
  if (!time_seconds(X509_get0_notBefore(cert), &from) || !time_seconds(X509_get0_notAfter(cert), &to)) {
    X509_free(cert);
    return 0;
  }
  out->subject = out->issuer = out->dns_names = (MsList){0};
  dn_entries(X509_get_subject_name(cert), &out->subject);
  dn_entries(X509_get_issuer_name(cert), &out->issuer);
  dns_names(cert, &out->dns_names);
  out->not_before = from;
  out->not_after = to;
  X509_free(cert);
  return 1;
}

static bool load_roots(X509_STORE *store, const MsList *roots) {
  const MsBytes *items = (const MsBytes *)(const void *)roots->ptr;
  for (size_t i = 0; i < roots->len; i++) {
    X509 *anchor = parse_der(ms_bytes_span(&items[i]));
    if (anchor == NULL) return false;
    const bool added = store_add_cert(store, anchor);
    X509_free(anchor);
    if (!added) return false;
  }
  if (roots->len == 0) (void)load_system_roots(store);
  return true;
}

/* Whether the chain (leaf first) is valid for `server_name` at `now` seconds against `roots` (the system roots when
 * there are none). */
uint8_t ms_cert_verify(const MsList *chain, const MsList *roots, const MsString *server_name, int64_t now) {
  STACK_OF(X509) *untrusted = sk_X509_new_null();
  X509_STORE *store = X509_STORE_new();
  X509_STORE_CTX *ctx = X509_STORE_CTX_new();
  X509 *leaf = NULL;
  bool ok = untrusted != NULL && store != NULL && ctx != NULL && chain->len > 0;
  const MsBytes *items = (const MsBytes *)(const void *)chain->ptr;
  for (size_t i = 0; ok && i < chain->len; i++) {
    X509 *cert = parse_der(ms_bytes_span(&items[i]));
    if (cert == NULL) {
      ok = false;
      break;
    }
    if (i == 0) leaf = cert;
    sk_X509_push(untrusted, cert);
  }
  ok = ok && load_roots(store, roots) && X509_STORE_CTX_init(ctx, store, leaf, untrusted) == 1;
  if (ok) {
    X509_VERIFY_PARAM *param = X509_STORE_CTX_get0_param(ctx);
    ok = param != NULL;
    if (ok) {
      X509_VERIFY_PARAM_set_time(param, (time_t)now);
      X509_VERIFY_PARAM_set_purpose(param, X509_PURPOSE_SSL_SERVER);
      ok = set_verify_name(param, NULL, ms_string_span(server_name)) && X509_verify_cert(ctx) == 1;
    }
  }
  X509_STORE_CTX_free(ctx);
  X509_STORE_free(store);
  sk_X509_pop_free(untrusted, X509_free);
  ERR_clear_error();
  return ok;
}
