/* runtime/std/crypto.c: the symmetric half of @std/crypto on OpenSSL: random bytes, digests, HMAC, PBKDF2, HKDF,
 * constant-time comparison, streaming hashers and AES (GCM, CTR, CBC). The only code besides the asymmetric and TLS
 * shims that calls OpenSSL. The standard library passes algorithm numbers (MsHashAlg in abi/abi.h) and Bytes, gets
 * Bytes back, and holds a hasher as an opaque handle; it never names an EVP function or type. */
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#include <string.h>
#include "abi/abi.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "runtime/std/fail.h"

enum { MAX_RANDOM = 16777216, MAX_PBKDF2_LENGTH = 1048576, GCM_TAG = 16, GCM_NONCE = 12, AES_BLOCK = 16 };

static const char *const hash_names[MS_HASH_COUNT] = {"MD5",    "SHA1",     "SHA224",   "SHA256",  "SHA384",
                                                      "SHA512", "SHA3-256", "SHA3-384", "SHA3-512"};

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

static uint8_t finish_bytes(const uint8_t *data, size_t len, MsBytes *out) {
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

/* ---- random ---- */

static uint8_t random_failed(MsErr *err) { return ms_std_text("the operating system's random source failed", err); }

uint8_t ms_random_bytes(int64_t count, MsBytes *out, MsErr *err) {
  if (count < 0 || count > MAX_RANDOM) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  if (count == 0) {
    *out = (MsBytes){0};
    return MS_STATUS_OK;
  }
  uint8_t *buf = ms_alloc((size_t)count);
  if (RAND_bytes(buf, (int)count) != 1) {
    ms_free(buf);
    return random_failed(err);
  }
  return take_bytes(buf, (size_t)count, (size_t)count, out);
}

uint8_t ms_random_u64(int64_t *out, MsErr *err) {
  uint64_t value = 0;
  if (RAND_bytes((uint8_t *)&value, sizeof value) != 1) return random_failed(err);
  *out = (int64_t)value;
  return MS_STATUS_OK;
}

/* ---- digests, MACs, key derivation ---- */

uint8_t ms_crypto_digest(int64_t alg, const MsBytes *data, MsBytes *out, MsErr *err) {
  const EVP_MD *md = md_of(alg);
  if (md == NULL) return ms_std_status(MS_STATUS_UNSUPPORTED, err);
  uint8_t buf[EVP_MAX_MD_SIZE];
  unsigned size = 0;
  const MsSpan in = ms_bytes_span(data);
  if (EVP_Digest(in.ptr, in.len, buf, &size, md, NULL) == 0) return ms_std_status(MS_STATUS_FAILED, err);
  return finish_bytes(buf, size, out);
}

/* HMAC of `data` under `key` with the digest `alg` into `buf`; the MAC length, or 0 on failure. */
static size_t hmac_raw(int64_t alg, MsSpan key, MsSpan data, uint8_t buf[EVP_MAX_MD_SIZE]) {
  size_t n = 0;
  const char *name = hash_names[alg];
  if (EVP_Q_mac(NULL, "HMAC", NULL, name, NULL, key.ptr, key.len, data.ptr, data.len, buf, EVP_MAX_MD_SIZE, &n) == NULL)
    return 0;
  return n;
}

static bool known_alg(int64_t alg) { return alg >= 0 && alg < MS_HASH_COUNT; }

uint8_t ms_crypto_hmac(int64_t alg, const MsBytes *key, const MsBytes *data, MsBytes *out, MsErr *err) {
  if (!known_alg(alg)) return ms_std_status(MS_STATUS_UNSUPPORTED, err);
  uint8_t buf[EVP_MAX_MD_SIZE];
  const size_t n = hmac_raw(alg, ms_bytes_span(key), ms_bytes_span(data), buf);
  if (n == 0) return ms_std_status(MS_STATUS_FAILED, err);
  return finish_bytes(buf, n, out);
}

uint8_t ms_crypto_pbkdf2(int64_t alg, const MsBytes *password, const MsBytes *salt, int64_t iterations, int64_t length,
                         MsBytes *out, MsErr *err) {
  const EVP_MD *md = md_of(alg);
  if (md == NULL) return ms_std_status(MS_STATUS_UNSUPPORTED, err);
  if (iterations <= 0 || iterations > INT32_MAX || length <= 0 || length > MAX_PBKDF2_LENGTH)
    return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  const MsSpan pw = ms_bytes_span(password), sl = ms_bytes_span(salt);
  if (pw.len > INT32_MAX || sl.len > INT32_MAX) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  uint8_t *buf = ms_alloc((size_t)length);
  if (PKCS5_PBKDF2_HMAC((const char *)pw.ptr, (int)pw.len, sl.ptr, (int)sl.len, (int)iterations, md, (int)length,
                        buf) != 1) {
    OPENSSL_cleanse(buf, (size_t)length);
    ms_free(buf);
    return ms_std_status(MS_STATUS_FAILED, err);
  }
  return take_bytes(buf, (size_t)length, (size_t)length, out);
}

uint8_t ms_crypto_hkdf(int64_t alg, const MsBytes *secret, const MsBytes *salt, const MsBytes *info, int64_t length,
                       MsBytes *out, MsErr *err) {
  const EVP_MD *md = md_of(alg);
  if (md == NULL) return ms_std_status(MS_STATUS_UNSUPPORTED, err);
  const int size = EVP_MD_get_size(md);
  if (length <= 0 || size <= 0 || length > 255 * (int64_t)size) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  EVP_KDF *kdf = EVP_KDF_fetch(NULL, "HKDF", NULL);
  EVP_KDF_CTX *ctx = kdf != NULL ? EVP_KDF_CTX_new(kdf) : NULL;
  EVP_KDF_free(kdf);
  if (ctx == NULL) return ms_std_status(MS_STATUS_FAILED, err);
  const MsSpan sec = ms_bytes_span(secret), sl = ms_bytes_span(salt), inf = ms_bytes_span(info);
  const char *digest = hash_names[alg];
  OSSL_PARAM params[] = {
      OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, (char *)(uintptr_t)digest, 0),
      OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, (void *)(uintptr_t)sec.ptr, sec.len),
      OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void *)(uintptr_t)sl.ptr, sl.len),
      OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, (void *)(uintptr_t)inf.ptr, inf.len),
      OSSL_PARAM_construct_end(),
  };
  uint8_t *result = ms_alloc((size_t)length);
  const bool ok = EVP_KDF_derive(ctx, result, (size_t)length, params) == 1;
  EVP_KDF_CTX_free(ctx);
  if (!ok) {
    OPENSSL_cleanse(result, (size_t)length);
    ms_free(result);
    return ms_std_status(MS_STATUS_FAILED, err);
  }
  return take_bytes(result, (size_t)length, (size_t)length, out);
}

uint8_t ms_crypto_equal(const MsBytes *left, const MsBytes *right) {
  const MsSpan a = ms_bytes_span(left), b = ms_bytes_span(right);
  if (a.len != b.len) return 0;
  return a.len == 0 || CRYPTO_memcmp(a.ptr, b.ptr, a.len) == 0;
}

/* ---- streaming hashers ---- */

/* A digest or HMAC that restarts after each finish: `init` holds the keyed start state and `cur` the running one. A
 * hasher that failed to start has neither and finishes with nothing. */
typedef struct Hasher {
  EVP_MD_CTX *md_init, *md_cur;
  EVP_MAC_CTX *mac_init, *mac_cur;
} Hasher;

void ms_crypto_hasher_free(void *o) {
  if (o == NULL) return;
  Hasher *h = (Hasher *)o;
  EVP_MD_CTX_free(h->md_cur);
  EVP_MD_CTX_free(h->md_init);
  EVP_MAC_CTX_free(h->mac_cur);
  EVP_MAC_CTX_free(h->mac_init);
  ms_free(h);
}

static void hasher_fail(Hasher *h) {
  EVP_MD_CTX_free(h->md_cur);
  EVP_MD_CTX_free(h->md_init);
  EVP_MAC_CTX_free(h->mac_cur);
  EVP_MAC_CTX_free(h->mac_init);
  h->md_cur = h->md_init = NULL;
  h->mac_cur = h->mac_init = NULL;
}

static void hasher_start_md(Hasher *h, const EVP_MD *md) {
  h->md_init = EVP_MD_CTX_new();
  h->md_cur = EVP_MD_CTX_new();
  if (md == NULL || h->md_init == NULL || h->md_cur == NULL || EVP_DigestInit_ex(h->md_init, md, NULL) == 0 ||
      EVP_MD_CTX_copy_ex(h->md_cur, h->md_init) == 0)
    hasher_fail(h);
}

static void hasher_start_hmac(Hasher *h, int64_t alg, MsSpan key) {
  if (!known_alg(alg)) return;
  EVP_MAC *mac = EVP_MAC_fetch(NULL, "HMAC", NULL);
  if (mac == NULL) return;
  h->mac_init = EVP_MAC_CTX_new(mac);
  EVP_MAC_free(mac);
  if (h->mac_init == NULL) return;
  OSSL_PARAM params[2] = {OSSL_PARAM_construct_utf8_string("digest", (char *)(uintptr_t)hash_names[alg], 0),
                          OSSL_PARAM_construct_end()};
  if (EVP_MAC_init(h->mac_init, key.ptr, key.len, params) == 0 || (h->mac_cur = EVP_MAC_CTX_dup(h->mac_init)) == NULL)
    hasher_fail(h);
}

void *ms_crypto_hasher_new(int64_t alg, const MsBytes *key, uint8_t hmac) {
  Hasher *h = ms_alloc_zeroed(sizeof *h);
  if (hmac)
    hasher_start_hmac(h, alg, ms_bytes_span(key));
  else
    hasher_start_md(h, md_of(alg));
  return h;
}

void ms_crypto_hasher_update(void *o, const MsBytes *data) {
  if (o == NULL) return;
  Hasher *h = (Hasher *)o;
  const MsSpan in = ms_bytes_span(data);
  if (in.len == 0) return;
  if (h->md_cur != NULL)
    EVP_DigestUpdate(h->md_cur, in.ptr, in.len);
  else if (h->mac_cur != NULL)
    EVP_MAC_update(h->mac_cur, in.ptr, in.len);
}

/* The digest or MAC so far, and the hasher restarts. */
void ms_crypto_hasher_finish(void *o, MsBytes *out) {
  if (o == NULL) {
    *out = (MsBytes){0};
    return;
  }
  Hasher *h = (Hasher *)o;
  uint8_t buf[EVP_MAX_MD_SIZE];
  size_t n = 0;
  if (h->md_cur != NULL && h->md_init != NULL) {
    unsigned len = 0;
    EVP_DigestFinal_ex(h->md_cur, buf, &len);
    n = len;
    EVP_MD_CTX_copy_ex(h->md_cur, h->md_init);
  } else if (h->mac_cur != NULL && h->mac_init != NULL) {
    EVP_MAC_final(h->mac_cur, buf, &n, sizeof buf);
    EVP_MAC_CTX_free(h->mac_cur);
    h->mac_cur = EVP_MAC_CTX_dup(h->mac_init);
  }
  *out = ms_bytes_from_span(ms_span_of(buf, n));
}

/* ---- AES ---- */

static const EVP_CIPHER *aes_cipher(int64_t mode, size_t key_len) {
  const bool k128 = key_len == 16, k192 = key_len == 24;
  switch (mode) {
    case MS_AES_GCM: return k128 ? EVP_aes_128_gcm() : k192 ? EVP_aes_192_gcm() : EVP_aes_256_gcm();
    case MS_AES_CTR: return k128 ? EVP_aes_128_ctr() : k192 ? EVP_aes_192_ctr() : EVP_aes_256_ctr();
    default: return k128 ? EVP_aes_128_cbc() : k192 ? EVP_aes_192_cbc() : EVP_aes_256_cbc();
  }
}

static bool aes_key_ok(MsSpan key) { return key.len == 16 || key.len == 24 || key.len == 32; }

/* `data` through `ctx` into `buf` (room for len + one block); the bytes produced, or -1. */
static int64_t aes_update(EVP_CIPHER_CTX *ctx, uint8_t *buf, MsSpan data, bool decrypt) {
  int64_t total = 0;
  size_t off = 0;
  while (off < data.len) {
    const int take = (int)(data.len - off > (1u << 30) ? (1u << 30) : data.len - off);
    int n = 0;
    const int ok = decrypt ? EVP_DecryptUpdate(ctx, buf + total, &n, data.ptr + off, take)
                           : EVP_EncryptUpdate(ctx, buf + total, &n, data.ptr + off, take);
    if (ok == 0) return -1;
    total += n;
    off += (size_t)take;
  }
  return total;
}

uint8_t ms_aes_seal(const MsBytes *key_b, const MsBytes *nonce_b, const MsBytes *data_b, const MsBytes *aad_b,
                    MsBytes *out, MsErr *err) {
  const MsSpan key = ms_bytes_span(key_b), nonce = ms_bytes_span(nonce_b), data = ms_bytes_span(data_b),
               aad = ms_bytes_span(aad_b);
  if (!aes_key_ok(key) || nonce.len != GCM_NONCE || data.len > 68719476704ull)
    return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  const size_t cap = data.len + GCM_TAG;
  uint8_t *buf = ms_alloc(cap);
  int64_t n = -1;
  int tail = 0;
  bool ok = ctx != NULL && EVP_EncryptInit_ex(ctx, aes_cipher(MS_AES_GCM, key.len), NULL, key.ptr, nonce.ptr) != 0;
  int scratch_len = 0;
  if (ok && aad.len != 0) ok = EVP_EncryptUpdate(ctx, NULL, &scratch_len, aad.ptr, (int)aad.len) != 0;
  if (ok) ok = (n = aes_update(ctx, buf, data, false)) >= 0;
  if (ok) ok = EVP_EncryptFinal_ex(ctx, buf + n, &tail) != 0;
  if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, GCM_TAG, buf + n + tail) != 0;
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) {
    OPENSSL_cleanse(buf, cap);
    ms_free(buf);
    return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  }
  return take_bytes(buf, (size_t)(n + tail + GCM_TAG), cap, out);
}

uint8_t ms_aes_open(const MsBytes *key_b, const MsBytes *nonce_b, const MsBytes *data_b, const MsBytes *aad_b,
                    MsBytes *out, MsErr *err) {
  const MsSpan key = ms_bytes_span(key_b), nonce = ms_bytes_span(nonce_b), data = ms_bytes_span(data_b),
               aad = ms_bytes_span(aad_b);
  if (!aes_key_ok(key) || nonce.len != GCM_NONCE) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  if (data.len < GCM_TAG) return ms_std_status(MS_STATUS_AUTHENTICATION_FAILED, err);
  const size_t len = data.len - GCM_TAG;
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  uint8_t *buf = len == 0 ? NULL : ms_alloc(len);
  uint8_t tag[GCM_TAG];
  memcpy(tag, data.ptr + len, GCM_TAG);
  int64_t n = -1;
  int tail = 0;
  bool ok = ctx != NULL && EVP_DecryptInit_ex(ctx, aes_cipher(MS_AES_GCM, key.len), NULL, key.ptr, nonce.ptr) != 0;
  int scratch_len = 0;
  if (ok && aad.len != 0) ok = EVP_DecryptUpdate(ctx, NULL, &scratch_len, aad.ptr, (int)aad.len) != 0;
  if (ok) ok = (n = aes_update(ctx, buf, ms_span_of(data.ptr, len), true)) >= 0;
  if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, GCM_TAG, tag) != 0;
  if (ok) ok = EVP_DecryptFinal_ex(ctx, tag, &tail) > 0;
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) {
    if (buf != NULL) {
      OPENSSL_cleanse(buf, len);
      ms_free(buf);
    }
    return ms_std_status(MS_STATUS_AUTHENTICATION_FAILED, err);
  }
  return take_bytes(buf, (size_t)n, len, out);
}

/* CTR, and CBC with PKCS#7 padding added when encrypting and checked and removed when decrypting. */
uint8_t ms_aes_stream(int64_t mode, uint8_t decrypt, const MsBytes *key_b, const MsBytes *iv_b, const MsBytes *data_b,
                      MsBytes *out, MsErr *err) {
  const MsSpan key = ms_bytes_span(key_b), iv = ms_bytes_span(iv_b), data = ms_bytes_span(data_b);
  const bool cbc = mode == MS_AES_CBC;
  if (!aes_key_ok(key) || iv.len != AES_BLOCK || (cbc && decrypt && (data.len == 0 || data.len % AES_BLOCK != 0)))
    return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  if (!cbc && data.len == 0) return finish_bytes(NULL, 0, out);
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  const size_t cap = cbc ? data.len + AES_BLOCK : data.len;
  uint8_t *buf = ms_alloc(cap);
  int64_t n = -1;
  int tail = 0;
  bool ok = ctx != NULL;
  if (ok) {
    const EVP_CIPHER *cipher = aes_cipher(mode, key.len);
    ok = decrypt ? EVP_DecryptInit_ex(ctx, cipher, NULL, key.ptr, iv.ptr) != 0
                 : EVP_EncryptInit_ex(ctx, cipher, NULL, key.ptr, iv.ptr) != 0;
  }
  if (ok && cbc && decrypt) EVP_CIPHER_CTX_set_padding(ctx, 0);
  if (ok) ok = (n = aes_update(ctx, buf, data, decrypt)) >= 0;
  if (ok && cbc)
    ok = (decrypt ? EVP_DecryptFinal_ex(ctx, buf + n, &tail) : EVP_EncryptFinal_ex(ctx, buf + n, &tail)) != 0;
  EVP_CIPHER_CTX_free(ctx);
  size_t len = ok ? (size_t)(n + tail) : 0;
  uint8_t status = MS_STATUS_OK;
  if (!ok) {
    status = ms_std_status(MS_STATUS_FAILED, err);
  } else if (cbc && decrypt) {
    /* PKCS#7: every one of the last `pad` bytes holds `pad`. */
    const size_t pad = buf[len - 1];
    bool good = len == data.len && pad != 0 && pad <= AES_BLOCK && pad <= len;
    for (size_t i = 0; good && i < pad; i++) good = buf[len - 1 - i] == pad;
    if (good)
      len -= pad;
    else
      status = ms_std_status(MS_STATUS_AUTHENTICATION_FAILED, err);
  }
  if (status != MS_STATUS_OK) {
    OPENSSL_cleanse(buf, cap);
    ms_free(buf);
    return status;
  }
  if (len < cap) OPENSSL_cleanse(buf + len, cap - len);
  return take_bytes(buf, len, cap, out);
}

/* ---- ChaCha20, Poly1305 and ChaCha20-Poly1305 ---- */

static bool chacha_fits_counter(uint64_t counter, size_t len) {
  const uint64_t blocks = ((uint64_t)len + 63ull) / 64ull;
  return counter + blocks <= 4294967296ull;
}

uint8_t ms_chacha20(const MsBytes *key_b, const MsBytes *nonce_b, int64_t counter, const MsBytes *data_b, MsBytes *out,
                    MsErr *err) {
  const MsSpan key = ms_bytes_span(key_b), nonce = ms_bytes_span(nonce_b), data = ms_bytes_span(data_b);
  if (key.len != 32 || nonce.len != 12 || counter < 0 || counter > UINT32_MAX ||
      !chacha_fits_counter((uint64_t)counter, data.len))
    return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  if (data.len == 0) {
    *out = (MsBytes){0};
    return MS_STATUS_OK;
  }
  uint8_t iv[16];
  const uint32_t ctr = (uint32_t)counter;
  iv[0] = (uint8_t)(ctr & 0xffu);
  iv[1] = (uint8_t)((ctr >> 8) & 0xffu);
  iv[2] = (uint8_t)((ctr >> 16) & 0xffu);
  iv[3] = (uint8_t)((ctr >> 24) & 0xffu);
  memcpy(iv + 4, nonce.ptr, 12);
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  uint8_t *buf = ms_alloc(data.len);
  int64_t n = -1;
  bool ok = ctx != NULL && EVP_EncryptInit_ex(ctx, EVP_chacha20(), NULL, key.ptr, iv) != 0;
  if (ok) ok = (n = aes_update(ctx, buf, data, false)) >= 0;
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) {
    OPENSSL_cleanse(buf, data.len);
    ms_free(buf);
    return ms_std_status(MS_STATUS_FAILED, err);
  }
  return take_bytes(buf, (size_t)n, data.len, out);
}

uint8_t ms_poly1305(const MsBytes *key_b, const MsBytes *data_b, MsBytes *out, MsErr *err) {
  const MsSpan key = ms_bytes_span(key_b), data = ms_bytes_span(data_b);
  if (key.len != 32) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  uint8_t tag[GCM_TAG];
  size_t n = 0;
  if (EVP_Q_mac(NULL, "POLY1305", NULL, NULL, NULL, key.ptr, key.len, data.ptr, data.len, tag, sizeof tag, &n) ==
      NULL)
    return ms_std_status(MS_STATUS_FAILED, err);
  return finish_bytes(tag, n, out);
}

uint8_t ms_chacha20poly1305_seal(const MsBytes *key_b, const MsBytes *nonce_b, const MsBytes *data_b,
                                 const MsBytes *aad_b, MsBytes *out, MsErr *err) {
  const MsSpan key = ms_bytes_span(key_b), nonce = ms_bytes_span(nonce_b), data = ms_bytes_span(data_b),
               aad = ms_bytes_span(aad_b);
  if (key.len != 32 || nonce.len != 12 || !chacha_fits_counter(1, data.len))
    return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  const size_t cap = data.len + GCM_TAG;
  uint8_t *buf = ms_alloc(cap);
  int64_t n = -1;
  int tail = 0;
  bool ok = ctx != NULL && EVP_EncryptInit_ex(ctx, EVP_chacha20_poly1305(), NULL, key.ptr, nonce.ptr) != 0;
  int scratch_len = 0;
  if (ok && aad.len != 0) ok = EVP_EncryptUpdate(ctx, NULL, &scratch_len, aad.ptr, (int)aad.len) != 0;
  if (ok) ok = (n = aes_update(ctx, buf, data, false)) >= 0;
  if (ok) ok = EVP_EncryptFinal_ex(ctx, buf + n, &tail) != 0;
  if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, GCM_TAG, buf + n + tail) != 0;
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) {
    OPENSSL_cleanse(buf, cap);
    ms_free(buf);
    return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  }
  return take_bytes(buf, (size_t)(n + tail + GCM_TAG), cap, out);
}

uint8_t ms_chacha20poly1305_open(const MsBytes *key_b, const MsBytes *nonce_b, const MsBytes *data_b,
                                 const MsBytes *aad_b, MsBytes *out, MsErr *err) {
  const MsSpan key = ms_bytes_span(key_b), nonce = ms_bytes_span(nonce_b), data = ms_bytes_span(data_b),
               aad = ms_bytes_span(aad_b);
  if (key.len != 32 || nonce.len != 12 || data.len < GCM_TAG || !chacha_fits_counter(1, data.len - GCM_TAG))
    return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  const size_t len = data.len - GCM_TAG;
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  uint8_t *buf = len == 0 ? NULL : ms_alloc(len);
  uint8_t tag[GCM_TAG];
  memcpy(tag, data.ptr + len, GCM_TAG);
  int64_t n = -1;
  int tail = 0;
  bool ok = ctx != NULL && EVP_DecryptInit_ex(ctx, EVP_chacha20_poly1305(), NULL, key.ptr, nonce.ptr) != 0;
  int scratch_len = 0;
  if (ok && aad.len != 0) ok = EVP_DecryptUpdate(ctx, NULL, &scratch_len, aad.ptr, (int)aad.len) != 0;
  if (ok) ok = (n = aes_update(ctx, buf, ms_span_of(data.ptr, len), true)) >= 0;
  if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, GCM_TAG, tag) != 0;
  if (ok) ok = EVP_DecryptFinal_ex(ctx, tag, &tail) > 0;
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) {
    if (buf != NULL) {
      OPENSSL_cleanse(buf, len);
      ms_free(buf);
    }
    return ms_std_status(MS_STATUS_AUTHENTICATION_FAILED, err);
  }
  return take_bytes(buf, (size_t)n, len, out);
}
