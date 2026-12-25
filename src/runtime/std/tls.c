/* runtime/std/tls.c: TLS contexts, the TLS facts of a connection, and X.509 certificates for @std/net/tls: the only
 * code besides net_rt.c that calls OpenSSL's SSL and X509 APIs. The standard library gives it PEM text, DER bytes and
 * options as plain values, gets back a context pointer (`TlsCtx` in abi/types.ms), or the rows MsTlsInfo, MsCertInfo and
 * MsDnEntry (abi/abi.h), and never names an SSL_*, X509_* or ASN1_* function or type. */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>
#include <string.h>
#include "abi/abi.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/cstr.h"
#include "base/string.h"
#include "base/utf8.h"
#include "runtime/std/net_rt.h"

#ifdef _WIN32
#define SYSTEM_STORE "org.openssl.winstore://"
#endif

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
    X509 *dup = X509_dup(extra);
    X509_free(extra);
    if (dup == NULL)
      ok = false;
    else if (SSL_CTX_add_extra_chain_cert(ctx, dup) != 1) {
      X509_free(dup);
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
  if (ms_string_span(roots_pem).len == 0) return ms_net_tls_ctx_system_roots(ctx) == 1;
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
  SSL_CTX *ctx = SSL_CTX_new(server ? TLS_server_method() : TLS_client_method());
  if (ctx == NULL) return NULL;
  ms_net_tls_ctx_setup(ctx, server);
  if (!(server ? configure_server(ctx, &id) : configure_client(ctx, &id))) {
    SSL_CTX_free(ctx);
    ERR_clear_error();
    return NULL;
  }
  const MsSpan wire = ms_bytes_span(alpn);
  /* On failure the wrapper has released the context. */
  return ms_net_tls_ctx_wrap(ctx, wire.len != 0, server, wire.ptr, (int64_t)wire.len);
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
  SSL *ssl = ms_net_conn_ssl_lock(handle);
  if (ssl == NULL) return 0;
  const SSL *s = ssl;
  out->version = SSL_version(s);
  const SSL_CIPHER *cipher = SSL_get_current_cipher(s);
  out->cipher_suite = cipher == NULL ? 0 : SSL_CIPHER_get_protocol_id(cipher);
  const uint8_t *alpn = NULL;
  unsigned alpn_len = 0;
  SSL_get0_alpn_selected(s, &alpn, &alpn_len);
  out->alpn = alpn != NULL && alpn_len > 0 && ms_utf8_is_valid(alpn, alpn_len)
                  ? ms_string_from_span(ms_span_of(alpn, alpn_len))
                  : ms_string_empty();
  X509 *leaf = SSL_get1_peer_certificate(s);
  STACK_OF(X509) *chain = SSL_get_peer_cert_chain(s);
  const int chain_len = chain == NULL ? 0 : sk_X509_num(chain);
  const bool in_chain = leaf != NULL && chain_len > 0 && X509_cmp(sk_X509_value(chain, 0), leaf) == 0;
  out->certs = (MsList){0};
  if (leaf != NULL && !in_chain) push_der(&out->certs, leaf);
  for (int i = 0; i < chain_len; i++) push_der(&out->certs, sk_X509_value(chain, i));
  X509_free(leaf);
  out->verified = ms_net_ssl_verified(s);
  ms_net_conn_ssl_unlock(handle);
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

enum { OID_TEXT_MAX = 80 };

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

static bool set_verify_host(X509_VERIFY_PARAM *param, const char *host, size_t length) {
  ASN1_OCTET_STRING *ip = a2i_IPADDRESS(host);
  if (ip != NULL) {
    ASN1_OCTET_STRING_free(ip);
    return X509_VERIFY_PARAM_set1_ip_asc(param, host) == 1;
  }
  X509_VERIFY_PARAM_set_hostflags(param, X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
  return X509_VERIFY_PARAM_set1_host(param, host, length) == 1;
}

/* The name a certificate is checked for: a bracketed IPv6 literal loses its brackets. */
static bool set_verify_name(X509_VERIFY_PARAM *param, MsSpan name) {
  if (name.len >= 2 && name.ptr[0] == '[' && name.ptr[name.len - 1] == ']')
    name = ms_span_of(name.ptr + 1, name.len - 2);
  if (name.len == 0 || memchr(name.ptr, 0, name.len) != NULL) return false;
  MsStackCStr host;
  const bool ok = set_verify_host(param, ms_stack_cstr_init(&host, name), name.len);
  ms_stack_cstr_free(&host);
  return ok;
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
  if (roots->len == 0) {
#ifdef _WIN32
    X509_STORE_load_store(store, SYSTEM_STORE);
#else
    X509_STORE_set_default_paths(store);
#endif
  }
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
      ok = set_verify_name(param, ms_string_span(server_name)) && X509_verify_cert(ctx) == 1;
    }
  }
  X509_STORE_CTX_free(ctx);
  X509_STORE_free(store);
  sk_X509_pop_free(untrusted, X509_free);
  ERR_clear_error();
  return ok;
}
