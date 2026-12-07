/* runtime/std/crypto.h: the @std/crypto natives (src/runtime/std/crypto.c and crypto_asym.c, on libcrypto).
 * Fallible functions return a status (0 ok, 1 InvalidInput, 9 Unsupported, 18 AuthenticationFailed) and write
 * the Bytes result through `out` only on success; `alg` is the HashAlgorithm case index. Symbols are listed
 * in src/runtime/symbols/crypto.txt. */
#ifndef MS_RUNTIME_STD_CRYPTO_H
#define MS_RUNTIME_STD_CRYPTO_H

#include "base/bytes.h"
#include "abi/status.h"

void msstd_crypto_digest(int64_t alg, const MsBytes *data, MsBytes *out);
uint8_t msstd_crypto_hmac(int64_t alg, const MsBytes *key, const MsBytes *data, MsBytes *out);
uint8_t msstd_crypto_derive_key(int64_t alg, const MsBytes *password, const MsBytes *salt, int64_t iterations,
                                int64_t length, MsBytes *out);
uint8_t msstd_crypto_hkdf(int64_t alg, const MsBytes *secret, const MsBytes *salt, const MsBytes *info,
                          int64_t length, MsBytes *out);
uint8_t msstd_crypto_constant_time_equal(const MsBytes *left, const MsBytes *right);
void *msstd_crypto_hasher_new(int64_t alg);
void *msstd_crypto_hmac_hasher_new(int64_t alg, const MsBytes *key);
void msstd_crypto_hasher_update(void *handle, const MsBytes *data);
void msstd_crypto_hasher_finish(void *handle, MsBytes *out);
uint8_t msstd_crypto_seal(const MsBytes *key, const MsBytes *nonce, const MsBytes *data, const MsBytes *aad,
                          MsBytes *out);
uint8_t msstd_crypto_open(const MsBytes *key, const MsBytes *nonce, const MsBytes *data, const MsBytes *aad,
                          MsBytes *out);
uint8_t msstd_crypto_aes_ctr(const MsBytes *key, const MsBytes *iv, const MsBytes *data, MsBytes *out);
uint8_t msstd_crypto_aes_cbc_encrypt(const MsBytes *key, const MsBytes *iv, const MsBytes *data,
                                     MsBytes *out);
uint8_t msstd_crypto_aes_cbc_decrypt(const MsBytes *key, const MsBytes *iv, const MsBytes *data,
                                     MsBytes *out);
uint8_t msstd_crypto_sign(const MsBytes *seed, const MsBytes *data, MsBytes *out);
uint8_t msstd_crypto_public_key(const MsBytes *seed, MsBytes *out);
uint8_t msstd_crypto_verify(const MsBytes *key, const MsBytes *data, const MsBytes *signature);
uint8_t msstd_crypto_ecdsa_generate(int64_t curve, MsBytes *out);
uint8_t msstd_crypto_rsa_generate(int64_t bits, MsBytes *out);
uint8_t msstd_crypto_public_key_der(const MsBytes *private_key, MsBytes *out);
uint8_t msstd_crypto_ecdsa_sign(const MsBytes *private_key, int64_t alg, const MsBytes *data, MsBytes *out);
uint8_t msstd_crypto_ecdsa_verify(const MsBytes *public_key, int64_t alg, const MsBytes *data,
                                  const MsBytes *signature);
uint8_t msstd_crypto_ecdh_shared_secret(const MsBytes *private_key, const MsBytes *peer, MsBytes *out);
uint8_t msstd_crypto_rsa_sign(const MsBytes *k, int64_t alg, const MsBytes *data, MsBytes *out);
uint8_t msstd_crypto_rsa_sign_pss(const MsBytes *k, int64_t alg, const MsBytes *data, MsBytes *out);
uint8_t msstd_crypto_rsa_verify(const MsBytes *k, int64_t alg, const MsBytes *data, const MsBytes *sig);
uint8_t msstd_crypto_rsa_verify_pss(const MsBytes *k, int64_t alg, const MsBytes *data, const MsBytes *sig);
uint8_t msstd_crypto_rsa_encrypt(const MsBytes *public_key, int64_t alg, const MsBytes *message,
                                 MsBytes *out);
uint8_t msstd_crypto_rsa_decrypt(const MsBytes *private_key, int64_t alg, const MsBytes *ciphertext,
                                 MsBytes *out);

#endif
