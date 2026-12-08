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

static inline void ms_sha256_u8(MsSha256 *ctx, uint8_t v) { ms_sha256_update(ctx, ms_span_of(&v, 1)); }

static inline void ms_sha256_u32(MsSha256 *ctx, uint32_t v) {
  const uint8_t raw[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  ms_sha256_update(ctx, ms_span_of(raw, 4));
}

static inline void ms_sha256_u64(MsSha256 *ctx, uint64_t v) {
  uint8_t raw[8];
  for (unsigned i = 0; i < 8; i++) raw[i] = (uint8_t)(v >> (8 * i));
  ms_sha256_update(ctx, ms_span_of(raw, 8));
}

static inline void ms_sha256_span(MsSha256 *ctx, MsSpan data) {
  ms_sha256_u32(ctx, (uint32_t)data.len);
  if (data.len > 0) ms_sha256_update(ctx, data);
}

/* Forces the portable rounds (true) or lets the processor's SHA-256 instructions be used again (false): for the unit
 * test, which checks both give the same digest. */
void ms_sha256_set_portable(bool portable);

#endif
