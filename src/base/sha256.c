/* Owns the SHA-256 compression of base/sha256.h (FIPS 180-4). */
#include "base/sha256.h"
#include "base/sha256_hw.h"

#include <stdatomic.h>

const uint32_t ms_sha256_rounds[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static uint32_t rotr(uint32_t x, unsigned n) {
  return (x >> n) | (x << (32 - n));
}

static void compress_portable_block(uint32_t state[8], const uint8_t block[64]) {
  uint32_t w[64];
  for (size_t i = 0; i < 16; i++) {
    w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
           ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
  }
  for (size_t i = 16; i < 64; i++) {
    const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t v[8];
  for (size_t i = 0; i < 8; i++) {
    v[i] = state[i];
  }
  for (size_t i = 0; i < 64; i++) {
    const uint32_t s1 = rotr(v[4], 6) ^ rotr(v[4], 11) ^ rotr(v[4], 25);
    const uint32_t choose = (v[4] & v[5]) ^ (~v[4] & v[6]);
    const uint32_t t1 = v[7] + s1 + choose + ms_sha256_rounds[i] + w[i];
    const uint32_t s0 = rotr(v[0], 2) ^ rotr(v[0], 13) ^ rotr(v[0], 22);
    const uint32_t majority = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
    const uint32_t t2 = s0 + majority;
    v[7] = v[6];
    v[6] = v[5];
    v[5] = v[4];
    v[4] = v[3] + t1;
    v[3] = v[2];
    v[2] = v[1];
    v[1] = v[0];
    v[0] = t1 + t2;
  }
  for (size_t i = 0; i < 8; i++) {
    state[i] += v[i];
  }
}

static void compress_portable(uint32_t state[8], const uint8_t *blocks, size_t count) {
  for (size_t i = 0; i < count; i++) {
    compress_portable_block(state, blocks + i * 64);
  }
}

/* The compression of `count` whole blocks: the processor's SHA-256 instructions when it has them (sha256_hw.c), else
 * the portable rounds above. Chosen once; every choice computes the same digest. */
typedef void (*CompressFn)(uint32_t state[8], const uint8_t *blocks, size_t count);

static _Atomic(CompressFn) chosen;
static atomic_bool force_portable;

static void compress(uint32_t state[8], const uint8_t *blocks, size_t count) {
  CompressFn fn = atomic_load_explicit(&chosen, memory_order_relaxed);
  if (fn == NULL || atomic_load_explicit(&force_portable, memory_order_relaxed)) {
    fn = compress_portable;
    if (!atomic_load_explicit(&force_portable, memory_order_relaxed)) {
      CompressFn hw = ms_sha256_hw_compress();
      fn = hw != NULL ? hw : compress_portable;
      atomic_store_explicit(&chosen, fn, memory_order_relaxed);
    }
  }
  fn(state, blocks, count);
}

void ms_sha256_set_portable(bool portable) {
  atomic_store_explicit(&force_portable, portable, memory_order_relaxed);
}

/* The final one or two blocks: the unconsumed tail, a 0x80 byte, zeros and the bit length. */
static void finish(uint32_t state[8], const uint8_t *tail, size_t tail_len, uint64_t total) {
  uint8_t block[128] = {0};
  for (size_t i = 0; i < tail_len; i++) {
    block[i] = tail[i];
  }
  block[tail_len] = 0x80;
  const size_t used = tail_len + 1 + 8 > 64 ? 128 : 64;
  const uint64_t bits = total * 8;
  for (size_t i = 0; i < 8; i++) {
    block[used - 1 - i] = (uint8_t)(bits >> (8 * i));
  }
  compress(state, block, used / 64);
}

void ms_sha256_init(MsSha256 *ctx) {
  static const uint32_t initial[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                      0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  for (size_t i = 0; i < 8; i++) {
    ctx->state[i] = initial[i];
  }
  ctx->buffered = 0;
  ctx->total = 0;
}

void ms_sha256_update(MsSha256 *ctx, MsSpan data) {
  if (data.len == 0) {
    return;
  }
  ctx->total += data.len;
  size_t offset = 0;
  if (ctx->buffered > 0) {
    const size_t need = 64 - ctx->buffered;
    const size_t take = data.len < need ? data.len : need;
    __builtin_memcpy(ctx->block + ctx->buffered, data.ptr, take);
    ctx->buffered += take;
    offset += take;
    if (ctx->buffered == 64) {
      compress(ctx->state, ctx->block, 1);
      ctx->buffered = 0;
    }
  }
  const size_t whole = (data.len - offset) / 64;
  if (whole > 0) {
    compress(ctx->state, data.ptr + offset, whole);
    offset += whole * 64;
  }
  if (offset < data.len) {
    ctx->buffered = data.len - offset;
    __builtin_memcpy(ctx->block, data.ptr + offset, ctx->buffered);
  }
}

void ms_sha256_finish_hex(MsSha256 *ctx, uint8_t out[MS_SHA256_HEX_LEN]) {
  finish(ctx->state, ctx->block, ctx->buffered, ctx->total);
  static const char digits[] = "0123456789abcdef";
  for (size_t i = 0; i < 8; i++) {
    for (size_t j = 0; j < 4; j++) {
      const uint8_t byte = (uint8_t)(ctx->state[i] >> (24 - 8 * j));
      out[i * 8 + j * 2] = (uint8_t)digits[byte >> 4];
      out[i * 8 + j * 2 + 1] = (uint8_t)digits[byte & 15];
    }
  }
}

void ms_sha256_hex(MsSpan data, uint8_t out[MS_SHA256_HEX_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, data);
  ms_sha256_finish_hex(&ctx, out);
}
