/* runtime/std/crypto_pk.c: the public-key half of @std/crypto on OpenSSL: RSA (PKCS#1 v1.5 and PSS signatures, OAEP),
 * ECDSA and ECDH on P-256, P-384 and P-521, X25519, and Ed25519. Keys cross as the DER bytes the program holds
 * (PKCS#8 private, SubjectPublicKeyInfo public); this file parses them, accepts only the canonical forms, and never
 * hands an OpenSSL object to Manuscript. Algorithms, schemes and curves cross as the integers of MsHashAlg,
 * MsPkScheme and MsCurve in abi/abi.h. */
#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <string.h>
#include "abi/abi.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/cstr.h"
#include "runtime/std/fail.h"

enum {
  EC_POINT_MAX = 133,
  EC_SCALAR_MAX = 66,
  ECDH_SECRET_MAX = 66,
  RSA_MIN_BITS = 2048,
  RSA_MAX_BITS = 8192,
  PKCS8_25519_PREFIX = 16,
  SPKI_25519_PREFIX = 12,
  OID_X25519 = 0x6e,
  OID_ED25519 = 0x70
};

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

static uint8_t fail(uint8_t status, MsErr *err) { return ms_fail_status_finish(status, err); }

static bool is_ec(Kind k) { return k == K_P256 || k == K_P384 || k == K_P521; }

/* ---- DER reading ---- */

typedef struct Tlv {
  bool ok;
  int tag;
  size_t content_start, content_len, next;
} Tlv;

enum { TAG_INTEGER = 2, TAG_OCTET_STRING = 4, TAG_SEQUENCE = 48 };

static Tlv read_tlv(MsSpan s, size_t start, size_t limit) {
  const Tlv bad = {0};
  if (start + 2 > limit) return bad;
  const int tag = s.ptr[start];
  if (tag % 32 == 31) return bad;
  const unsigned b1 = s.ptr[start + 1];
  size_t len = 0, hdr = 2;
  if (b1 < 0x80) {
    len = b1;
  } else {
    const unsigned k = b1 % 128;
    if (k < 1 || k > 4 || start + 2 + k > limit) return bad;
    for (unsigned i = 0; i < k; i++) len = len * 256 + s.ptr[start + 2 + i];
    hdr = 2 + k;
  }
  const size_t cstart = start + hdr;
  if (cstart > limit || len > limit - cstart) return bad;
  return (Tlv){true, tag, cstart, len, cstart + len};
}

/* The length of the DER SEQUENCE at the start of `s` (header included), or 0 when it is not well formed. */
static size_t first_element(MsSpan s) {
  if (s.len < 2 || s.ptr[0] != TAG_SEQUENCE) return 0;
  const Tlv t = read_tlv(s, 0, s.len);
  return t.ok ? t.next : 0;
}

/* The private scalar of an ECPrivateKey DER of exactly `s.len` bytes, or a Tlv that is not ok. */
static Tlv ec_scalar_tlv(MsSpan s) {
  const Tlv bad = {0};
  if (first_element(s) != s.len) return bad;
  const Tlv seq = read_tlv(s, 0, s.len);
  if (!seq.ok || seq.tag != TAG_SEQUENCE) return bad;
  const size_t end = seq.content_start + seq.content_len;
  const Tlv ver = read_tlv(s, seq.content_start, end);
  if (!ver.ok || ver.tag != TAG_INTEGER || ver.content_len != 1 || s.ptr[ver.content_start] != 1) return bad;
  const Tlv scalar = read_tlv(s, ver.next, end);
  if (!scalar.ok || scalar.tag != TAG_OCTET_STRING || scalar.content_len == 0 || scalar.content_len > EC_SCALAR_MAX)
    return bad;
  return scalar;
}

/* ---- key parsing ---- */

static const uint8_t pkcs8_25519[PKCS8_25519_PREFIX] = {0x30, 0x2e, 0x02, 0x01, 0x00, 0x30, 0x05, 0x06,
                                                        0x03, 0x2b, 0x65, 0,    0x04, 0x22, 0x04, 0x20};
static const uint8_t spki_25519[SPKI_25519_PREFIX] = {0x30, 0x2a, 0x30, 0x05, 0x06, 0x03,
                                                      0x2b, 0x65, 0,    0x03, 0x21, 0x00};

static bool has_prefix(MsSpan s, const uint8_t *prefix, size_t n, size_t oid_at, uint8_t oid) {
  if (s.len < n) return false;
  for (size_t i = 0; i < n; i++)
    if (s.ptr[i] != (i == oid_at ? oid : prefix[i])) return false;
  return true;
}

static Key private_25519(MsSpan v) {
  const struct {
    uint8_t oid;
    int type;
    Kind kind;
  } kinds[] = {{OID_X25519, EVP_PKEY_X25519, K_X25519}, {OID_ED25519, EVP_PKEY_ED25519, K_ED25519}};
  for (size_t i = 0; i < 2; i++) {
    if (!has_prefix(v, pkcs8_25519, PKCS8_25519_PREFIX, 11, kinds[i].oid)) continue;
    EVP_PKEY *k = EVP_PKEY_new_raw_private_key(kinds[i].type, NULL, v.ptr + 16, 32);
    if (k != NULL) return (Key){k, kinds[i].kind};
  }
  return (Key){NULL, K_NONE};
}

static Key public_25519(MsSpan v) {
  const struct {
    uint8_t oid;
    int type;
    Kind kind;
  } kinds[] = {{OID_X25519, EVP_PKEY_X25519, K_X25519}, {OID_ED25519, EVP_PKEY_ED25519, K_ED25519}};
  for (size_t i = 0; i < 2; i++) {
    if (!has_prefix(v, spki_25519, SPKI_25519_PREFIX, 8, kinds[i].oid)) continue;
    EVP_PKEY *k = EVP_PKEY_new_raw_public_key(kinds[i].type, NULL, v.ptr + 12, 32);
    if (k != NULL) return (Key){k, kinds[i].kind};
  }
  return (Key){NULL, K_NONE};
}

static const char *curve_group(int nid, Kind *kind) {
  switch (nid) {
    case NID_X9_62_prime256v1: *kind = K_P256; return "P-256";
    case NID_secp384r1: *kind = K_P384; return "P-384";
    case NID_secp521r1: *kind = K_P521; return "P-521";
    default: return NULL;
  }
}

/* The key pair of the private scalar `d` on `nid`'s curve, with its public point computed. */
static EVP_PKEY *ec_pair(const BIGNUM *d, int nid, const char *group_name) {
  EC_GROUP *group = EC_GROUP_new_by_curve_name(nid);
  if (group == NULL) return NULL;
  EC_POINT *point = EC_POINT_new(group);
  uint8_t pub[EC_POINT_MAX];
  size_t pub_len = 0;
  if (point != NULL && EC_POINT_mul(group, point, d, NULL, NULL, NULL) == 1)
    pub_len = EC_POINT_point2oct(group, point, POINT_CONVERSION_UNCOMPRESSED, pub, sizeof pub, NULL);
  EC_POINT_free(point);
  EC_GROUP_free(group);
  if (pub_len == 0) return NULL;

  EVP_PKEY *key = NULL;
  OSSL_PARAM_BLD *bld = OSSL_PARAM_BLD_new();
  OSSL_PARAM *params = NULL;
  if (bld != NULL && OSSL_PARAM_BLD_push_utf8_string(bld, "group", group_name, 0) != 0 &&
      OSSL_PARAM_BLD_push_BN(bld, "priv", d) != 0 && OSSL_PARAM_BLD_push_octet_string(bld, "pub", pub, pub_len) != 0)
    params = OSSL_PARAM_BLD_to_param(bld);
  OSSL_PARAM_BLD_free(bld);
  if (params == NULL) return NULL;
  EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(NULL, "EC", NULL);
  if (ctx != NULL &&
      (EVP_PKEY_fromdata_init(ctx) != 1 || EVP_PKEY_fromdata(ctx, &key, EVP_PKEY_KEYPAIR, params) != 1)) {
    EVP_PKEY_free(key);
    key = NULL;
  }
  EVP_PKEY_CTX_free(ctx);
  OSSL_PARAM_free(params);
  return key;
}

static Key parse_ec_private(MsSpan inner, int nid) {
  Kind kind = K_NONE;
  const char *group_name = curve_group(nid, &kind);
  const Key none = {NULL, K_NONE};
  if (group_name == NULL || inner.len == 0) return none;
  const Tlv scalar = ec_scalar_tlv(inner);
  if (!scalar.ok) return none;
  BIGNUM *d = BN_bin2bn(inner.ptr + scalar.content_start, (int)scalar.content_len, NULL);
  if (d == NULL) return none;
  EVP_PKEY *pair = ec_pair(d, nid, group_name);
  BN_clear_free(d);
  if (pair == NULL) return none;
  EVP_PKEY_CTX *check = EVP_PKEY_CTX_new(pair, NULL);
  const bool valid = check != NULL && EVP_PKEY_private_check(check) == 1;
  EVP_PKEY_CTX_free(check);
  if (!valid) {
    EVP_PKEY_free(pair);
    return none;
  }
  return (Key){pair, kind};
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

static Key parse_pkcs8_private(MsSpan v) {
  const Key none = {NULL, K_NONE};
  uint8_t *copy = ms_alloc(v.len);
  memcpy(copy, v.ptr, v.len);
  const uint8_t *p = copy;
  PKCS8_PRIV_KEY_INFO *info = d2i_PKCS8_PRIV_KEY_INFO(NULL, &p, (long)v.len);
  const bool whole = p == copy + v.len;
  OPENSSL_cleanse(copy, v.len);
  ms_free(copy);
  if (info == NULL) return none;
  if (!whole) {
    PKCS8_PRIV_KEY_INFO_free(info);
    return none;
  }
  const ASN1_OBJECT *alg_oid = NULL;
  const uint8_t *inner = NULL;
  int inner_len = 0;
  const X509_ALGOR *alg = NULL;
  if (PKCS8_pkey_get0(&alg_oid, &inner, &inner_len, &alg, info) == 0) {
    PKCS8_PRIV_KEY_INFO_free(info);
    return none;
  }
  if (OBJ_obj2nid(alg_oid) == EVP_PKEY_EC) {
    int nid = NID_undef, param_type = 0;
    const void *param = NULL;
    if (alg != NULL) X509_ALGOR_get0(&alg_oid, &param_type, &param, alg);
    if (param_type == V_ASN1_OBJECT && param != NULL) nid = OBJ_obj2nid((const ASN1_OBJECT *)param);
    const Key key =
        inner == NULL ? none : parse_ec_private(ms_span_of(inner, inner_len > 0 ? (size_t)inner_len : 0), nid);
    PKCS8_PRIV_KEY_INFO_free(info);
    return key;
  }
  EVP_PKEY *pkey = EVP_PKCS82PKEY(info);
  PKCS8_PRIV_KEY_INFO_free(info);
  if (pkey == NULL) return none;
  if (EVP_PKEY_get_base_id(pkey) == EVP_PKEY_RSA) {
    EVP_PKEY_CTX *check = EVP_PKEY_CTX_new(pkey, NULL);
    const bool valid = check != NULL && EVP_PKEY_check(check) == 1;
    EVP_PKEY_CTX_free(check);
    if (valid && pkcs8_equal(pkey, v)) return (Key){pkey, K_RSA};
  }
  EVP_PKEY_free(pkey);
  return none;
}

/* The key of a PKCS#8 private key DER (Curve25519, ECDSA or RSA), or no key. */
static Key parse_private(MsSpan v) {
  const Key none = {NULL, K_NONE};
  const size_t len = first_element(v);
  if (len == 0) return none;
  if (len == 48) {
    const Key raw = private_25519(v);
    if (raw.pkey != NULL) return raw;
  }
  return parse_pkcs8_private(ms_span_of(v.ptr, len));
}

static Kind ec_kind(EVP_PKEY *key) {
  char name[32];
  if (EVP_PKEY_get_group_name(key, name, sizeof name, NULL) != 1) return K_NONE;
  if (ms_cstr_equal(name, "prime256v1")) return K_P256;
  if (ms_cstr_equal(name, "secp384r1")) return K_P384;
  if (ms_cstr_equal(name, "secp521r1")) return K_P521;
  return K_NONE;
}

/* The key of a canonical SubjectPublicKeyInfo DER (Curve25519, ECDSA or RSA), or no key. */
static Key parse_public(MsSpan v) {
  const Key none = {NULL, K_NONE};
  if (v.len == 44) {
    const Key raw = public_25519(v);
    if (raw.pkey != NULL) return raw;
  }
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
      kind = id == EVP_PKEY_EC ? ec_kind(key) : id == EVP_PKEY_RSA ? K_RSA : K_NONE;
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

/* A PKCS#8 X25519 private key of 32 random bytes. */
static uint8_t generate_x25519(MsBytes *out, MsErr *err) {
  uint8_t der[PKCS8_25519_PREFIX + 32];
  memcpy(der, pkcs8_25519, PKCS8_25519_PREFIX);
  der[11] = OID_X25519;
  if (RAND_bytes(der + PKCS8_25519_PREFIX, 32) != 1) return fail(MS_STATUS_INVALID_INPUT, err);
  const uint8_t status = out_bytes(der, sizeof der, out);
  OPENSSL_cleanse(der, sizeof der);
  return status;
}

uint8_t ms_ec_generate(int64_t curve, MsBytes *out, MsErr *err) {
  static const int nids[] = {NID_X9_62_prime256v1, NID_secp384r1, NID_secp521r1};
  if (curve == MS_CURVE_X25519) return generate_x25519(out, err);
  if (curve < 0 || curve > MS_CURVE_P521) return fail(MS_STATUS_INVALID_INPUT, err);
  EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(NULL, "EC", NULL);
  if (ctx == NULL) return fail(MS_STATUS_INVALID_INPUT, err);
  EVP_PKEY *key = NULL;
  const bool generated = EVP_PKEY_keygen_init(ctx) == 1 &&
                         EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, nids[curve]) > 0 &&
                         EVP_PKEY_generate(ctx, &key) == 1;
  EVP_PKEY_CTX_free(ctx);
  return export_generated(key, generated, out, err);
}

/* The SubjectPublicKeyInfo of a private key. */
uint8_t ms_pk_public_der(const MsBytes *private_key, MsBytes *out, MsErr *err) {
  const Key key = parse_private(ms_bytes_span(private_key));
  if (key.pkey == NULL) return fail(MS_STATUS_INVALID_INPUT, err);
  if (key.kind == K_X25519 || key.kind == K_ED25519) {
    uint8_t der[SPKI_25519_PREFIX + 32];
    size_t n = 32;
    const bool got = EVP_PKEY_get_raw_public_key(key.pkey, der + SPKI_25519_PREFIX, &n) == 1;
    EVP_PKEY_free(key.pkey);
    if (!got) return fail(MS_STATUS_INVALID_INPUT, err);
    memcpy(der, spki_25519, SPKI_25519_PREFIX);
    der[8] = key.kind == K_X25519 ? OID_X25519 : OID_ED25519;
    return out_bytes(der, SPKI_25519_PREFIX + n, out);
  }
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

/* The signature of `data` under `key` (`md` NULL for Ed25519; RSA `pad` of 0 means none). */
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
  bool ok = EVP_DigestSignInit(ctx, &pctx, md, NULL, key) == 1;
  if (ok && (scheme == MS_PK_RSA_PKCS1 || scheme == MS_PK_RSA_PSS)) {
    ok = pctx != NULL &&
         EVP_PKEY_CTX_set_rsa_padding(pctx, scheme == MS_PK_RSA_PSS ? RSA_PKCS1_PSS_PADDING : RSA_PKCS1_PADDING) == 1;
    if (ok && scheme == MS_PK_RSA_PSS)
      ok = md != NULL && EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) == 1 &&
           EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, md) == 1;
  }
  if (ok) ok = EVP_DigestSign(ctx, sig, &n, data.ptr, data.len) == 1;
  EVP_MD_CTX_free(ctx);
  const uint8_t status = ok ? out_bytes(sig, n, out) : fail(MS_STATUS_INVALID_INPUT, err);
  ms_free(sig);
  return status;
}

static bool digest_verify(EVP_PKEY *key, const EVP_MD *md, MsPkScheme scheme, MsSpan data, MsSpan sig) {
  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
  if (ctx == NULL) return false;
  EVP_PKEY_CTX *pctx = NULL;
  bool ok = EVP_DigestVerifyInit(ctx, &pctx, md, NULL, key) == 1;
  if (ok && (scheme == MS_PK_RSA_PKCS1 || scheme == MS_PK_RSA_PSS)) {
    ok = pctx != NULL &&
         EVP_PKEY_CTX_set_rsa_padding(pctx, scheme == MS_PK_RSA_PSS ? RSA_PKCS1_PSS_PADDING : RSA_PKCS1_PADDING) == 1;
    if (ok && scheme == MS_PK_RSA_PSS)
      ok = md != NULL && EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) == 1 &&
           EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, md) == 1;
  }
  if (ok) ok = EVP_DigestVerify(ctx, sig.ptr, sig.len, data.ptr, data.len) == 1;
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

static EVP_PKEY_CTX *oaep_ctx(EVP_PKEY *key, const EVP_MD *md, bool encrypt) {
  EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new(key, NULL);
  if (ctx == NULL) return NULL;
  const bool ok = (encrypt ? EVP_PKEY_encrypt_init(ctx) : EVP_PKEY_decrypt_init(ctx)) == 1 &&
                  EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_OAEP_PADDING) == 1 &&
                  EVP_PKEY_CTX_set_rsa_oaep_md(ctx, md) == 1 && EVP_PKEY_CTX_set_rsa_mgf1_md(ctx, md) == 1;
  if (ok) return ctx;
  EVP_PKEY_CTX_free(ctx);
  return NULL;
}

uint8_t ms_rsa_encrypt(const MsBytes *public_key, int64_t alg, const MsBytes *message, MsBytes *out, MsErr *err) {
  const EVP_MD *md = md_of(alg);
  if (md == NULL) return fail(MS_STATUS_UNSUPPORTED, err);
  const Key key = rsa_public_checked(parse_public(ms_bytes_span(public_key)));
  if (key.pkey == NULL) return fail(MS_STATUS_INVALID_INPUT, err);
  const int max = EVP_PKEY_get_size(key.pkey);
  EVP_PKEY_CTX *ctx = oaep_ctx(key.pkey, md, true);
  if (ctx == NULL || max <= 0) {
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(key.pkey);
    return fail(MS_STATUS_INVALID_INPUT, err);
  }
  const MsSpan in = ms_bytes_span(message);
  uint8_t *buf = ms_alloc((size_t)max);
  size_t n = (size_t)max;
  const bool ok = EVP_PKEY_encrypt(ctx, buf, &n, in.ptr, in.len) == 1;
  EVP_PKEY_CTX_free(ctx);
  EVP_PKEY_free(key.pkey);
  const uint8_t status = ok ? out_bytes(buf, n, out) : fail(MS_STATUS_INVALID_INPUT, err);
  ms_free(buf);
  return status;
}

uint8_t ms_rsa_decrypt(const MsBytes *private_key, int64_t alg, const MsBytes *ciphertext, MsBytes *out, MsErr *err) {
  const EVP_MD *md = md_of(alg);
  if (md == NULL) return fail(MS_STATUS_UNSUPPORTED, err);
  const Key key = parse_private(ms_bytes_span(private_key));
  if (key.pkey == NULL || key.kind != K_RSA) {
    EVP_PKEY_free(key.pkey);
    return fail(MS_STATUS_INVALID_INPUT, err);
  }
  const int max = EVP_PKEY_get_size(key.pkey);
  EVP_PKEY_CTX *ctx = oaep_ctx(key.pkey, md, false);
  if (ctx == NULL || max <= 0) {
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(key.pkey);
    return fail(MS_STATUS_AUTHENTICATION_FAILED, err);
  }
  const MsSpan in = ms_bytes_span(ciphertext);
  uint8_t *buf = ms_alloc((size_t)max);
  size_t n = (size_t)max;
  const bool ok = EVP_PKEY_decrypt(ctx, buf, &n, in.ptr, in.len) == 1;
  EVP_PKEY_CTX_free(ctx);
  EVP_PKEY_free(key.pkey);
  const uint8_t status = ok ? out_bytes(buf, n, out) : fail(MS_STATUS_AUTHENTICATION_FAILED, err);
  OPENSSL_cleanse(buf, (size_t)max);
  ms_free(buf);
  return status;
}
