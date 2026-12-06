/* base/sha256.h: the SHA-256 digest of a byte range, written as lowercase hexadecimal. */
#ifndef MS_BASE_SHA256_H
#define MS_BASE_SHA256_H

#include "base/safe.h"

#define MS_SHA256_HEX_LEN 64

typedef struct MsSha256 {
  uint32_t state[8];
  uint8_t block[64];
  size_t buffered;
  uint64_t total;
} MsSha256;

MS_NONNULL void ms_sha256_init(MsSha256 *ctx);
MS_NONNULL void ms_sha256_update(MsSha256 *ctx, MsSpan data);
MS_NONNULL void ms_sha256_finish_hex(MsSha256 *ctx, uint8_t out[MS_SHA256_HEX_LEN]);

/* Writes the 64 hexadecimal digits of the digest of `data` to `out`, with no terminator. */
MS_NONNULL void ms_sha256_hex(MsSpan data, uint8_t out[MS_SHA256_HEX_LEN]);

#endif
