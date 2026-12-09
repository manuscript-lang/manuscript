/* base/wire.h: header-only little-endian / LEB128 wire encoder and bounds-checked reader. */
#ifndef MS_BASE_WIRE_H
#define MS_BASE_WIRE_H

#include "base/safe.h"
#include "base/strbuild.h"

static inline void ms_wire_u8(MsStrBuild *b, uint8_t v) { ms_strbuild_append_byte(b, v); }

static inline void ms_wire_u16(MsStrBuild *b, uint16_t v) {
  const uint8_t raw[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
  ms_strbuild_append(b, ms_span_of(raw, 2));
}

static inline void ms_wire_u32(MsStrBuild *b, uint32_t v) {
  const uint8_t raw[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  ms_strbuild_append(b, ms_span_of(raw, 4));
}

static inline void ms_wire_u64(MsStrBuild *b, uint64_t v) {
  uint8_t raw[8];
  for (unsigned i = 0; i < 8; i++) raw[i] = (uint8_t)(v >> (8 * i));
  ms_strbuild_append(b, ms_span_of(raw, 8));
}

static inline void ms_wire_vu32(MsStrBuild *b, uint32_t v) {
  if (v < 128u) {
    ms_strbuild_append_byte(b, (uint8_t)v);
    return;
  }
  uint8_t tmp[5];
  size_t n = 0;
  while (v >= 128u) {
    tmp[n++] = (uint8_t)((v & 0x7Fu) | 0x80u);
    v >>= 7;
  }
  tmp[n++] = (uint8_t)v;
  ms_strbuild_append(b, ms_span_of(tmp, n));
}

typedef struct MsWireIn {
  const uint8_t *ptr;
  size_t len, at;
  bool ok;
} MsWireIn;

static inline MsWireIn ms_wire_in(MsSpan data) { return (MsWireIn){.ptr = data.ptr, .len = data.len, .ok = true}; }

static inline bool ms_wire_rem_allows(const MsWireIn *r, uint32_t count, size_t min_bytes) {
  return r->ok && (size_t)count <= (r->len - r->at) / min_bytes;
}

static inline uint8_t ms_wire_get_u8(MsWireIn *r) {
  if (!r->ok || r->at >= r->len) {
    r->ok = false;
    return 0;
  }
  return r->ptr[r->at++];
}

static inline uint16_t ms_wire_get_u16(MsWireIn *r) {
  if (!r->ok || r->len - r->at < 2) {
    r->ok = false;
    return 0;
  }
  const uint8_t *p = r->ptr + r->at;
  r->at += 2;
  return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static inline uint32_t ms_wire_get_u32(MsWireIn *r) {
  if (!r->ok || r->len - r->at < 4) {
    r->ok = false;
    return 0;
  }
  const uint8_t *p = r->ptr + r->at;
  r->at += 4;
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t ms_wire_get_u64(MsWireIn *r) {
  if (!r->ok || r->len - r->at < 8) {
    r->ok = false;
    return 0;
  }
  uint64_t acc = 0;
  for (unsigned i = 0; i < 8; i++) acc |= (uint64_t)r->ptr[r->at + i] << (8 * i);
  r->at += 8;
  return acc;
}

static inline uint32_t ms_wire_get_vu32(MsWireIn *r) {
  if (!r->ok || r->at >= r->len) {
    r->ok = false;
    return 0;
  }
  const uint8_t b0 = r->ptr[r->at++];
  if (b0 < 128u) return b0;
  uint32_t out = (uint32_t)(b0 & 0x7Fu);
  for (uint32_t shift = 7; shift <= 28; shift += 7) {
    if (r->at >= r->len) {
      r->ok = false;
      return 0;
    }
    const uint8_t b = r->ptr[r->at++];
    if (shift == 28 && b >= 16u) {
      r->ok = false;
      return 0;
    }
    out |= (uint32_t)(b & 0x7Fu) << shift;
    if (b < 128u) return out;
  }
  r->ok = false;
  return 0;
}

static inline MsSpan ms_wire_get_bytes(MsWireIn *r, size_t n) {
  if (!r->ok || n > r->len - r->at) {
    r->ok = false;
    return (MsSpan){0};
  }
  const MsSpan out = ms_span_of(r->ptr + r->at, n);
  r->at += n;
  return out;
}

#endif
