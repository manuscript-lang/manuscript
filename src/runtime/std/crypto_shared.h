/* Private digest selection and owned byte results shared by the crypto runtime adapters. */
#ifndef MS_RUNTIME_STD_CRYPTO_SHARED_H
#define MS_RUNTIME_STD_CRYPTO_SHARED_H

#include <openssl/evp.h>
#include "abi/abi.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"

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

static const uint8_t crypto_empty_byte = 0;

static const uint8_t *crypto_non_null(MsSpan s) { return s.ptr != NULL ? s.ptr : &crypto_empty_byte; }

static uint8_t take_bytes(uint8_t *buf, size_t len, size_t cap, MsBytes *out) {
  if (len == 0) {
    ms_free(buf);
    *out = (MsBytes){0};
  } else {
    *out = (MsBytes){.ptr = buf, .len = len, .cap = cap};
  }
  return MS_STATUS_OK;
}

#endif
