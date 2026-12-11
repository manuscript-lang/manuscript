/* driver/key_hash.h: what every cache key is hashed from. Fixed-width little-endian numbers and length-prefixed spans,
 * so two different inputs never hash the same bytes. */
#ifndef MS_DRIVER_KEY_HASH_H
#define MS_DRIVER_KEY_HASH_H

#include "base/cache.h"
#include "base/sha256.h"

static inline void hash_u8(MsSha256 *ctx, uint8_t value) { ms_sha256_update(ctx, ms_span_of(&value, 1)); }

static inline void hash_bool(MsSha256 *ctx, bool value) { hash_u8(ctx, value ? 1 : 0); }

static inline void hash_u64(MsSha256 *ctx, uint64_t value) {
  uint8_t buf[8];
  for (unsigned i = 0; i < 8; i++) buf[i] = (uint8_t)(value >> (8 * i));
  ms_sha256_update(ctx, ms_span_of(buf, sizeof buf));
}

static inline void hash_u32(MsSha256 *ctx, uint32_t value) {
  uint8_t buf[4];
  for (unsigned i = 0; i < 4; i++) buf[i] = (uint8_t)(value >> (8 * i));
  ms_sha256_update(ctx, ms_span_of(buf, sizeof buf));
}

static inline void hash_span(MsSha256 *ctx, MsSpan span) {
  hash_u64(ctx, (uint64_t)span.len);
  if (span.len > 0) ms_sha256_update(ctx, span);
}

static inline void hash_text(MsSha256 *ctx, const char *text) { hash_span(ctx, ms_span_of_text(text)); }

/* Ends the hash; the key is the first MS_CACHE_KEY_LEN hex digits. */
static inline void finish_key(MsSha256 *ctx, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(ctx, full);
  __builtin_memcpy(out_key, full, MS_CACHE_KEY_LEN);
}

#endif
