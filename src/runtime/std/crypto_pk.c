/* runtime/std/crypto_pk.c: the public-key half of @std/crypto on OpenSSL: RSA (PKCS#1 v1.5 and PSS signatures, OAEP),
 * ECDSA and ECDH on P-256, P-384 and P-521, X25519, and Ed25519. Keys cross as the DER bytes the program holds
 * (PKCS#8 private, SubjectPublicKeyInfo public); this file parses them, accepts only the canonical forms, and never
 * hands an OpenSSL object to Manuscript. Algorithms, schemes and curves cross as the integers of MsHashAlg,
 * MsPkScheme and MsCurve in abi/abi.h. */
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <string.h>
#include "abi/abi.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/cstr.h"
#include "runtime/std/fail.h"

enum { ECDH_SECRET_MAX = 66, RSA_MIN_BITS = 2048, RSA_MAX_BITS = 8192 };

typedef enum Kind { K_NONE, K_P256, K_P384, K_P521, K_X25519, K_ED25519, K_RSA } Kind;

typedef struct Key {
  EVP_PKEY *pkey; /* NULL when kind is K_NONE */
  Kind kind;
} Key;

static const EVP_MD *md_of(int64_t alg) {
  switch (alg) {
    case MS_HASH_MD5: return EVP_md5();
    case MS_HASH_SHA1: return EVP_sha1();
    case MS_HASH_SHA224: return EVP_sha224();
    case MS_HASH_SHA256: return EVP_sha256();
    case MS_HASH_SHA384: return EVP_sha384();
    case MS_HASH_SHA512: return EVP_sha512();
    case MS_HASH_SHA3_256: return EVP_sha3_256();
    case MS_HASH_SHA3_384: return EVP_sha3_384();
    case MS_HASH_SHA3_512: return EVP_sha3_512();
    default: return NULL;
  }
}

static uint8_t out_bytes(const uint8_t *data, size_t len, MsBytes *out) {
  *out = ms_bytes_from_span(ms_span_of(data, len));
  return MS_STATUS_OK;
}

static uint8_t take_bytes(uint8_t *buf, size_t len, size_t cap, MsBytes *out) {
  if (len == 0) {
    ms_free(buf);
    *out = (MsBytes){0};
  } else {
    *out = (MsBytes){.ptr = buf, .len = len, .cap = cap};
  }
  return MS_STATUS_OK;
}

static uint8_t fail(uint8_t status, MsErr *err) { return ms_std_status(status, err); }

static bool is_ec(Kind k) { return k == K_P256 || k == K_P384 || k == K_P521; }

/* ---- key parsing ---- */

static Kind ec_kind(EVP_PKEY *key) {
  char name[32];
  if (EVP_PKEY_get_group_name(key, name, sizeof name, NULL) != 1) return K_NONE;
  if (ms_cstr_equal(name, "prime256v1")) return K_P256;
  if (ms_cstr_equal(name, "secp384r1")) return K_P384;
  if (ms_cstr_equal(name, "secp521r1")) return K_P521;
  return K_NONE;
}

/* True when `pkey` encodes to exactly `der` as PKCS#8. */
static bool pkcs8_equal(EVP_PKEY *pkey, MsSpan der) {
  PKCS8_PRIV_KEY_INFO *again = EVP_PKEY2PKCS8(pkey);
  if (again == NULL) return false;
  uint8_t *enc = NULL;
  const int n = i2d_PKCS8_PRIV_KEY_INFO(again, &enc);
  PKCS8_PRIV_KEY_INFO_free(again);
  if (enc == NULL) return false;
  const bool same = n >= 0 && (size_t)n == der.len && (der.len == 0 || CRYPTO_memcmp(enc, der.ptr, der.len) == 0);
  if (n > 0)
    OPENSSL_clear_free(enc, (size_t)n);
  else
    OPENSSL_free(enc);
  return same;
}

/* The key of a PKCS#8 private key DER (Curve25519, ECDSA or RSA), or no key. */
static Key parse_private(MsSpan v) {
  const Key none = {NULL, K_NONE};
  if (v.len == 0) return none;
  const uint8_t *p = v.ptr;
  PKCS8_PRIV_KEY_INFO *info = d2i_PKCS8_PRIV_KEY_INFO(NULL, &p, (long)v.len);
  const bool whole = p == v.ptr + v.len;
  if (info == NULL) return none;
  EVP_PKEY *pkey = whole ? EVP_PKCS82PKEY(info) : NULL;
  PKCS8_PRIV_KEY_INFO_free(info);
  if (pkey == NULL) return none;
  const int base_id = EVP_PKEY_get_base_id(pkey);
  if (base_id == EVP_PKEY_EC) {
    const Kind kind = ec_kind(pkey);
    EVP_PKEY_CTX *check = kind != K_NONE ? EVP_PKEY_CTX_new(pkey, NULL) : NULL;
    const bool valid = check != NULL && EVP_PKEY_private_check(check) == 1;
    EVP_PKEY_CTX_free(check);
    if (valid) return (Key){pkey, kind};
  } else if (base_id == EVP_PKEY_X25519 || base_id == EVP_PKEY_ED25519) {
    if (pkcs8_equal(pkey, v)) return (Key){pkey, base_id == EVP_PKEY_X25519 ? K_X25519 : K_ED25519};
  } else if (base_id == EVP_PKEY_RSA) {
    EVP_PKEY_CTX *check = EVP_PKEY_CTX_new(pkey, NULL);
    const bool valid = check != NULL && EVP_PKEY_check(check) == 1;
    EVP_PKEY_CTX_free(check);
    if (valid && pkcs8_equal(pkey, v)) return (Key){pkey, K_RSA};
  }
  EVP_PKEY_free(pkey);
  return none;
}

/* The key of a canonical SubjectPublicKeyInfo DER (Curve25519, ECDSA or RSA), or no key. */
static Key parse_public(MsSpan v) {
  const Key none = {NULL, K_NONE};
  if (v.len == 0) return none;
  const uint8_t *p = v.ptr;
  EVP_PKEY *key = d2i_PUBKEY(NULL, &p, (long)v.len);
  if (key == NULL) return none;
  Kind kind = K_NONE;
  if (p == v.ptr + v.len) {
    uint8_t *enc = NULL;
    const int n = i2d_PUBKEY(key, &enc);
    const bool canonical = enc != NULL && n >= 0 && (size_t)n == v.len && CRYPTO_memcmp(enc, v.ptr, v.len) == 0;
    OPENSSL_free(enc);
    if (canonical) {
      const int id = EVP_PKEY_get_base_id(key);
      kind = id == EVP_PKEY_EC        ? ec_kind(key)
             : id == EVP_PKEY_RSA     ? K_RSA
             : id == EVP_PKEY_X25519  ? K_X25519
             : id == EVP_PKEY_ED25519 ? K_ED25519
                                      : K_NONE;
    }
  }
  if (kind == K_NONE) {
    EVP_PKEY_free(key);
    return none;
  }
  return (Key){key, kind};
}

/* ---- generation and export ---- */

static uint8_t export_pkcs8(EVP_PKEY *key, MsBytes *out, MsErr *err) {
  PKCS8_PRIV_KEY_INFO *info = EVP_PKEY2PKCS8(key);
  if (info == NULL) return fail(MS_STATUS_INVALID_INPUT, err);
  uint8_t *der = NULL;
  const int n = i2d_PKCS8_PRIV_KEY_INFO(info, &der);
  PKCS8_PRIV_KEY_INFO_free(info);
  if (n <= 0 || der == NULL) {
    if (der != NULL) OPENSSL_clear_free(der, n > 0 ? (size_t)n : 0);
    return fail(MS_STATUS_INVALID_INPUT, err);
  }
  const uint8_t status = out_bytes(der, (size_t)n, out);
  OPENSSL_clear_free(der, (size_t)n);
  return status;
}

static uint8_t export_generated(EVP_PKEY *key, bool generated, MsBytes *out, MsErr *err) {
  if (!generated || key == NULL) {
    EVP_PKEY_free(key);
    return fail(MS_STATUS_INVALID_INPUT, err);
  }
  const uint8_t status = export_pkcs8(key, out, err);
  EVP_PKEY_free(key);
  return status;
}

uint8_t ms_rsa_generate(int64_t bits, MsBytes *out, MsErr *err) {
  if (bits < RSA_MIN_BITS || bits > RSA_MAX_BITS) return fail(MS_STATUS_INVALID_INPUT, err);
  EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(NULL, "RSA", NULL);
  if (ctx == NULL) return fail(MS_STATUS_INVALID_INPUT, err);
  EVP_PKEY *key = NULL;
  const bool generated = EVP_PKEY_keygen_init(ctx) == 1 && EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, (int)bits) > 0 &&
                         EVP_PKEY_generate(ctx, &key) == 1;
  EVP_PKEY_CTX_free(ctx);
  return export_generated(key, generated, out, err);
}

uint8_t ms_ec_generate(int64_t curve, MsBytes *out, MsErr *err) {
  static const int nids[] = {NID_X9_62_prime256v1, NID_secp384r1, NID_secp521r1};
  if (curve < 0 || curve > MS_CURVE_X25519) return fail(MS_STATUS_INVALID_INPUT, err);
  const bool x25519 = curve == MS_CURVE_X25519;
  EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(NULL, x25519 ? "X25519" : "EC", NULL);
  if (ctx == NULL) return fail(MS_STATUS_INVALID_INPUT, err);
  EVP_PKEY *key = NULL;
  const bool generated = EVP_PKEY_keygen_init(ctx) == 1 &&
                         (x25519 || EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, nids[curve]) > 0) &&
                         EVP_PKEY_generate(ctx, &key) == 1;
  EVP_PKEY_CTX_free(ctx);
  return export_generated(key, generated, out, err);
}

/* The SubjectPublicKeyInfo of a private key. */
uint8_t ms_pk_public_der(const MsBytes *private_key, MsBytes *out, MsErr *err) {
  const Key key = parse_private(ms_bytes_span(private_key));
  if (key.pkey == NULL) return fail(MS_STATUS_INVALID_INPUT, err);
  uint8_t *der = NULL;
  const int n = i2d_PUBKEY(key.pkey, &der);
  EVP_PKEY_free(key.pkey);
  if (n <= 0 || der == NULL) {
    OPENSSL_free(der);
    return fail(MS_STATUS_INVALID_INPUT, err);
  }
  const uint8_t status = out_bytes(der, (size_t)n, out);
  OPENSSL_free(der);
  return status;
}

/* ---- signatures ---- */

static bool set_rsa_sig_params(EVP_PKEY_CTX *pctx, const EVP_MD *md, MsPkScheme scheme) {
  if (scheme != MS_PK_RSA_PKCS1 && scheme != MS_PK_RSA_PSS) return true;
  if (pctx == NULL ||
      EVP_PKEY_CTX_set_rsa_padding(pctx, scheme == MS_PK_RSA_PSS ? RSA_PKCS1_PSS_PADDING : RSA_PKCS1_PADDING) != 1)
    return false;
  return scheme != MS_PK_RSA_PSS ||
         (md != NULL && EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) == 1 &&
          EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, md) == 1);
}

/* The signature of `data` under `key` (`md` NULL for Ed25519). */
static uint8_t digest_sign(EVP_PKEY *key, const EVP_MD *md, MsPkScheme scheme, MsSpan data, MsBytes *out, MsErr *err) {
  const int max = EVP_PKEY_get_size(key);
  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
  if (max <= 0 || ctx == NULL) {
    EVP_MD_CTX_free(ctx);
    return fail(MS_STATUS_INVALID_INPUT, err);
  }
  uint8_t *sig = ms_alloc((size_t)max);
  size_t n = (size_t)max;
  EVP_PKEY_CTX *pctx = NULL;
  const bool ok = EVP_DigestSignInit(ctx, &pctx, md, NULL, key) == 1 && set_rsa_sig_params(pctx, md, scheme) &&
                  EVP_DigestSign(ctx, sig, &n, data.ptr, data.len) == 1;
  EVP_MD_CTX_free(ctx);
  if (!ok) {
    ms_free(sig);
    return fail(MS_STATUS_INVALID_INPUT, err);
  }
  return take_bytes(sig, n, (size_t)max, out);
}

static bool digest_verify(EVP_PKEY *key, const EVP_MD *md, MsPkScheme scheme, MsSpan data, MsSpan sig) {
  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
  if (ctx == NULL) return false;
  EVP_PKEY_CTX *pctx = NULL;
  const bool ok = EVP_DigestVerifyInit(ctx, &pctx, md, NULL, key) == 1 && set_rsa_sig_params(pctx, md, scheme) &&
                  EVP_DigestVerify(ctx, sig.ptr, sig.len, data.ptr, data.len) == 1;
  EVP_MD_CTX_free(ctx);
  return ok;
}

static bool scheme_accepts(MsPkScheme scheme, Kind kind) { return scheme == MS_PK_ECDSA ? is_ec(kind) : kind == K_RSA; }

/* An RSA public key that also passes OpenSSL's public check. */
static Key rsa_public_checked(Key key) {
  if (key.pkey == NULL || key.kind != K_RSA) {
    EVP_PKEY_free(key.pkey);
    return (Key){NULL, K_NONE};
  }
  EVP_PKEY_CTX *check = EVP_PKEY_CTX_new(key.pkey, NULL);
  const bool valid = check != NULL && EVP_PKEY_public_check(check) == 1;
  EVP_PKEY_CTX_free(check);
  if (valid) return key;
  EVP_PKEY_free(key.pkey);
  return (Key){NULL, K_NONE};
}

uint8_t ms_pk_sign(int64_t scheme, const MsBytes *private_key, int64_t alg, const MsBytes *data, MsBytes *out,
                   MsErr *err) {
  const EVP_MD *md = md_of(alg);
  if (md == NULL) return fail(MS_STATUS_UNSUPPORTED, err);
  const Key key = parse_private(ms_bytes_span(private_key));
  if (key.pkey == NULL || !scheme_accepts((MsPkScheme)scheme, key.kind)) {
    EVP_PKEY_free(key.pkey);
    return fail(MS_STATUS_INVALID_INPUT, err);
  }
  const uint8_t status = digest_sign(key.pkey, md, (MsPkScheme)scheme, ms_bytes_span(data), out, err);
  EVP_PKEY_free(key.pkey);
  return status;
}

uint8_t ms_pk_verify(int64_t scheme, const MsBytes *public_key, int64_t alg, const MsBytes *data, const MsBytes *sig) {
  const EVP_MD *md = md_of(alg);
  if (md == NULL) return 0;
  Key key = parse_public(ms_bytes_span(public_key));
  if (scheme == MS_PK_RSA_PKCS1 || scheme == MS_PK_RSA_PSS) key = rsa_public_checked(key);
  if (key.pkey == NULL || !scheme_accepts((MsPkScheme)scheme, key.kind)) {
    EVP_PKEY_free(key.pkey);
    return 0;
  }
  const bool ok = digest_verify(key.pkey, md, (MsPkScheme)scheme, ms_bytes_span(data), ms_bytes_span(sig));
  EVP_PKEY_free(key.pkey);
  return ok;
}

/* ---- Ed25519 ---- */

static EVP_PKEY *ed25519_private(MsSpan seed) {
  return seed.len == 32 ? EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, seed.ptr, 32) : NULL;
}

uint8_t ms_ed25519_sign(const MsBytes *seed, const MsBytes *data, MsBytes *out, MsErr *err) {
  EVP_PKEY *key = ed25519_private(ms_bytes_span(seed));
  if (key == NULL) return fail(MS_STATUS_INVALID_INPUT, err);
  const uint8_t status = digest_sign(key, NULL, MS_PK_ECDSA, ms_bytes_span(data), out, err);
  EVP_PKEY_free(key);
  return status;
}

uint8_t ms_ed25519_public(const MsBytes *seed, MsBytes *out, MsErr *err) {
  EVP_PKEY *key = ed25519_private(ms_bytes_span(seed));
  if (key == NULL) return fail(MS_STATUS_INVALID_INPUT, err);
  uint8_t pub[32];
  size_t n = sizeof pub;
  const bool ok = EVP_PKEY_get_raw_public_key(key, pub, &n) != 0;
  EVP_PKEY_free(key);
  return ok ? out_bytes(pub, n, out) : fail(MS_STATUS_INVALID_INPUT, err);
}

uint8_t ms_ed25519_verify(const MsBytes *key_b, const MsBytes *data, const MsBytes *sig) {
  const MsSpan key = ms_bytes_span(key_b), s = ms_bytes_span(sig);
  if (key.len != 32 || s.len != 64) return 0;
  EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, key.ptr, 32);
  if (pkey == NULL) return 0;
  const bool ok = digest_verify(pkey, NULL, MS_PK_ECDSA, ms_bytes_span(data), s);
  EVP_PKEY_free(pkey);
  return ok;
}

/* ---- ECDH and X25519 ---- */

uint8_t ms_ecdh(const MsBytes *private_key, const MsBytes *peer_public_key, MsBytes *out, MsErr *err) {
  const Key mine = parse_private(ms_bytes_span(private_key));
  const Key theirs = parse_public(ms_bytes_span(peer_public_key));
  /* X25519 agrees only with X25519 and each NIST curve only with itself. */
  if (mine.pkey == NULL || theirs.pkey == NULL || mine.kind != theirs.kind || mine.kind == K_RSA ||
      mine.kind == K_ED25519) {
    EVP_PKEY_free(mine.pkey);
    EVP_PKEY_free(theirs.pkey);
    return fail(MS_STATUS_INVALID_INPUT, err);
  }
  EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new(mine.pkey, NULL);
  uint8_t secret[ECDH_SECRET_MAX];
  size_t n = sizeof secret;
  const bool ok = ctx != NULL && EVP_PKEY_derive_init(ctx) == 1 && EVP_PKEY_derive_set_peer(ctx, theirs.pkey) == 1 &&
                  EVP_PKEY_derive(ctx, secret, &n) == 1;
  EVP_PKEY_CTX_free(ctx);
  EVP_PKEY_free(mine.pkey);
  EVP_PKEY_free(theirs.pkey);
  uint8_t status = ok ? MS_STATUS_OK : fail(MS_STATUS_INVALID_INPUT, err);
  if (ok && mine.kind == K_X25519) {
    uint8_t any = 0;
    for (size_t i = 0; i < n; i++) any |= secret[i];
    if (any == 0) status = fail(MS_STATUS_INVALID_INPUT, err);
  }
  if (status == MS_STATUS_OK) status = out_bytes(secret, n, out);
  OPENSSL_cleanse(secret, sizeof secret);
  return status;
}

/* ---- RSA OAEP ---- */

static uint8_t rsa_oaep(Key key, const EVP_MD *md, bool encrypt, MsSpan in, uint8_t fail_status, MsBytes *out,
                        MsErr *err) {
  const int max = key.pkey != NULL ? EVP_PKEY_get_size(key.pkey) : 0;
  EVP_PKEY_CTX *ctx = max > 0 ? EVP_PKEY_CTX_new(key.pkey, NULL) : NULL;
  const bool ready = ctx != NULL && (encrypt ? EVP_PKEY_encrypt_init(ctx) : EVP_PKEY_decrypt_init(ctx)) == 1 &&
                     EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_OAEP_PADDING) == 1 &&
                     EVP_PKEY_CTX_set_rsa_oaep_md(ctx, md) == 1 && EVP_PKEY_CTX_set_rsa_mgf1_md(ctx, md) == 1;
  if (!ready) {
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(key.pkey);
    return fail(fail_status, err);
  }
  uint8_t *buf = ms_alloc((size_t)max);
  size_t n = (size_t)max;
  const bool ok = (encrypt ? EVP_PKEY_encrypt : EVP_PKEY_decrypt)(ctx, buf, &n, in.ptr, in.len) == 1;
  EVP_PKEY_CTX_free(ctx);
  EVP_PKEY_free(key.pkey);
  if (!ok) {
    if (!encrypt) OPENSSL_cleanse(buf, (size_t)max);
    ms_free(buf);
    return fail(fail_status, err);
  }
  if (!encrypt && n < (size_t)max) OPENSSL_cleanse(buf + n, (size_t)max - n);
  return take_bytes(buf, n, (size_t)max, out);
}

uint8_t ms_rsa_encrypt(const MsBytes *public_key, int64_t alg, const MsBytes *message, MsBytes *out, MsErr *err) {
  const EVP_MD *md = md_of(alg);
  if (md == NULL) return fail(MS_STATUS_UNSUPPORTED, err);
  const Key key = rsa_public_checked(parse_public(ms_bytes_span(public_key)));
  if (key.pkey == NULL) return fail(MS_STATUS_INVALID_INPUT, err);
  return rsa_oaep(key, md, true, ms_bytes_span(message), MS_STATUS_INVALID_INPUT, out, err);
}

uint8_t ms_rsa_decrypt(const MsBytes *private_key, int64_t alg, const MsBytes *ciphertext, MsBytes *out, MsErr *err) {
  const EVP_MD *md = md_of(alg);
  if (md == NULL) return fail(MS_STATUS_UNSUPPORTED, err);
  const Key key = parse_private(ms_bytes_span(private_key));
  if (key.pkey == NULL || key.kind != K_RSA) {
    EVP_PKEY_free(key.pkey);
    return fail(MS_STATUS_INVALID_INPUT, err);
  }
  return rsa_oaep(key, md, false, ms_bytes_span(ciphertext), MS_STATUS_AUTHENTICATION_FAILED, out, err);
}
