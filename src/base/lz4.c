/* base/lz4.c: self-contained, bounds-checked LZ4 block compressor and decoder (`MSZ1` frame). */
#include "base/lz4.h"

#include <stdint.h>

#include "base/alloc.h"

enum {
  FRAME_HEADER_LEN = 9,
  FLAG_RAW = 0,
  FLAG_LZ4 = 1,
  HASH_LOG = 12,
  HASH_SIZE = 1u << HASH_LOG,
  MIN_MATCH = 4,
  MAX_DISTANCE = 65535,
  MFLIMIT = 12,
  LAST_LITERALS = 5,
  MAX_RAW_LEN = 256u * 1024u * 1024u,
};

static inline uint32_t load_u32(const uint8_t *p) {
  uint32_t v;
  __builtin_memcpy(&v, p, sizeof v);
  return v;
}

static inline uint32_t read_u32_le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void write_u32_le(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static inline uint32_t hash4(uint32_t v) {
  return (v * UINT32_C(2654435761)) >> (32 - HASH_LOG);
}

bool ms_lz4_is_framed(MsSpan src) {
  return src.len >= FRAME_HEADER_LEN && src.ptr[0] == 'M' && src.ptr[1] == 'S' && src.ptr[2] == 'Z' &&
         src.ptr[3] == '1';
}

static uint8_t *write_len(uint8_t *op, size_t len) {
  while (len >= 255) {
    *op++ = 255;
    len -= 255;
  }
  *op++ = (uint8_t)len;
  return op;
}

/* Compresses `src[0..len-1]` into `dst[0..dst_cap-1]`. Returns compressed size, or 0 if it exceeds `dst_cap`. */
static size_t lz4_compress_block(const uint8_t *src, size_t len, uint8_t *dst, size_t dst_cap) {
  if (len < MFLIMIT + 1 || dst_cap == 0) return 0;
  uint32_t table[HASH_SIZE];
  __builtin_memset(table, 0, sizeof table);

  const uint8_t *const src_end = src + len;
  const uint8_t *const mflimit = src_end - MFLIMIT;
  const uint8_t *const match_limit = src_end - LAST_LITERALS;
  const uint8_t *const dst_end = dst + dst_cap;

  const uint8_t *ip = src;
  const uint8_t *anchor = src;
  uint8_t *op = dst;

  table[hash4(load_u32(ip))] = 0;
  ip++;

  for (;;) {
    const uint8_t *ref = NULL;
    size_t step = 1;
    size_t search_miss = 1u << 6;
    while (ip < mflimit) {
      const uint32_t v = load_u32(ip);
      const uint32_t h = hash4(v);
      const uint32_t idx = table[h];
      table[h] = (uint32_t)(ip - src);
      const uint8_t *cand = src + idx;
      if (cand < ip && (size_t)(ip - cand) <= MAX_DISTANCE && load_u32(cand) == v) {
        ref = cand;
        break;
      }
      ip += step;
      step = (++search_miss) >> 6;
    }
    if (ref == NULL) break;

    /* Extend match backwards while safe. */
    while (ip > anchor && ref > src && ip[-1] == ref[-1]) {
      ip--;
      ref--;
    }

    const size_t lit_len = (size_t)(ip - anchor);
    const size_t lit_extra = lit_len >= 15 ? (lit_len - 15) / 255 + 1 : 0;
    if ((size_t)(dst_end - op) < 1 + lit_extra + lit_len + 2 + 1) return 0;

    uint8_t *token = op++;
    if (lit_len >= 15) {
      *token = 15u << 4;
      op = write_len(op, lit_len - 15);
    } else {
      *token = (uint8_t)(lit_len << 4);
    }
    if (lit_len > 0) {
      __builtin_memcpy(op, anchor, lit_len);
      op += lit_len;
    }

    for (;;) {
      const uint16_t offset = (uint16_t)(ip - ref);
      op[0] = (uint8_t)offset;
      op[1] = (uint8_t)(offset >> 8);
      op += 2;

      ip += MIN_MATCH;
      ref += MIN_MATCH;
      const uint8_t *const match_start = ip;
      while (ip < match_limit && *ip == *ref) {
        ip++;
        ref++;
      }
      const size_t match_len = (size_t)(ip - match_start);
      const size_t match_extra = match_len >= 15 ? (match_len - 15) / 255 + 1 : 0;
      if ((size_t)(dst_end - op) < match_extra + 1) return 0;

      if (match_len >= 15) {
        *token |= 15u;
        op = write_len(op, match_len - 15);
      } else {
        *token |= (uint8_t)match_len;
      }

      anchor = ip;
      if (ip >= mflimit) goto emit_last;

      table[hash4(load_u32(ip - 2))] = (uint32_t)(ip - 2 - src);
      const uint32_t v = load_u32(ip);
      const uint32_t h = hash4(v);
      const uint32_t idx = table[h];
      table[h] = (uint32_t)(ip - src);
      const uint8_t *cand = src + idx;
      if (cand < ip && (size_t)(ip - cand) <= MAX_DISTANCE && load_u32(cand) == v) {
        ref = cand;
        if ((size_t)(dst_end - op) < 1 + 2 + 1) return 0;
        token = op++;
        *token = 0;
        continue;
      }
      ip++;
      break;
    }
  }

emit_last: {
  const size_t last_len = (size_t)(src_end - anchor);
  const size_t last_extra = last_len >= 15 ? (last_len - 15) / 255 + 1 : 0;
  if ((size_t)(dst_end - op) < 1 + last_extra + last_len) return 0;
  if (last_len >= 15) {
    *op++ = 15u << 4;
    op = write_len(op, last_len - 15);
  } else {
    *op++ = (uint8_t)(last_len << 4);
  }
  if (last_len > 0) {
    __builtin_memcpy(op, anchor, last_len);
    op += last_len;
  }
  return (size_t)(op - dst);
}
}

void ms_lz4_compress(MsSpan src, MsStrBuild *out) {
  uint8_t hdr[FRAME_HEADER_LEN] = {'M', 'S', 'Z', '1', 0, 0, 0, 0, FLAG_RAW};
  if (src.len <= UINT32_MAX) {
    write_u32_le(hdr + 4, (uint32_t)src.len);
  }
  if (src.len >= MFLIMIT + 1 && src.len <= MAX_RAW_LEN) {
    const size_t cap = src.len - 1;
    uint8_t *buf = ms_alloc(cap);
    const size_t n = lz4_compress_block(src.ptr, src.len, buf, cap);
    if (n > 0 && n < src.len) {
      hdr[8] = FLAG_LZ4;
      ms_strbuild_append(out, ms_span_of(hdr, FRAME_HEADER_LEN));
      ms_strbuild_append(out, ms_span_of(buf, n));
      ms_free(buf);
      return;
    }
    ms_free(buf);
  }
  hdr[8] = FLAG_RAW;
  ms_strbuild_append(out, ms_span_of(hdr, FRAME_HEADER_LEN));
  if (src.len > 0) {
    ms_strbuild_append(out, src);
  }
}

bool ms_lz4_decompress(MsSpan src, MsStrBuild *out) {
  if (!ms_lz4_is_framed(src)) return false;
  const uint32_t raw_len = read_u32_le(src.ptr + 4);
  const uint8_t flags = src.ptr[8];
  const uint8_t *ip = src.ptr + FRAME_HEADER_LEN;
  const uint8_t *const iend = src.ptr + src.len;

  if (flags == FLAG_RAW) {
    if ((size_t)(iend - ip) != (size_t)raw_len) return false;
    if (raw_len > 0) {
      ms_strbuild_append(out, ms_span_of(ip, raw_len));
    }
    return true;
  }
  if (flags != FLAG_LZ4 || raw_len > MAX_RAW_LEN) return false;
  const size_t comp_len = (size_t)(iend - ip);
  /* Every 1-byte LZ4 length extension adds at most 255 bytes; reject absurd expansion ratios before allocating. */
  if (comp_len == 0 || (uint64_t)raw_len > (uint64_t)comp_len * UINT64_C(255) + UINT64_C(64)) return false;

  uint8_t *dst = ms_alloc((size_t)raw_len + 1);
  uint8_t *op = dst;
  uint8_t *const oend = dst + raw_len;
  bool ok = true;

  while (ip < iend) {
    const uint8_t token = *ip++;
    size_t lit_len = (size_t)(token >> 4);
    if (lit_len == 15) {
      for (;;) {
        if (ip >= iend) { ok = false; break; }
        const uint8_t s = *ip++;
        lit_len += s;
        if (lit_len > (size_t)(oend - op)) { ok = false; break; }
        if (s != 255) break;
      }
      if (!ok) break;
    }
    if (lit_len > (size_t)(iend - ip) || lit_len > (size_t)(oend - op)) {
      ok = false;
      break;
    }
    if (lit_len > 0) {
      __builtin_memcpy(op, ip, lit_len);
      ip += lit_len;
      op += lit_len;
    }
    if (ip == iend) break;

    if ((size_t)(iend - ip) < 2) {
      ok = false;
      break;
    }
    const size_t offset = (size_t)ip[0] | ((size_t)ip[1] << 8);
    ip += 2;
    if (offset == 0 || offset > (size_t)(op - dst)) {
      ok = false;
      break;
    }

    size_t match_len = (size_t)(token & 0x0fu) + MIN_MATCH;
    if ((token & 0x0fu) == 15) {
      for (;;) {
        if (ip >= iend) { ok = false; break; }
        const uint8_t s = *ip++;
        match_len += s;
        if (match_len > (size_t)(oend - op)) { ok = false; break; }
        if (s != 255) break;
      }
      if (!ok) break;
    }
    if (match_len > (size_t)(oend - op)) {
      ok = false;
      break;
    }
    const uint8_t *match = op - offset;
    if (offset >= match_len) {
      __builtin_memcpy(op, match, match_len);
      op += match_len;
    } else {
      for (size_t i = 0; i < match_len; i++) {
        *op++ = *match++;
      }
    }
  }

  ok = ok && op == oend && ip == iend;
  if (ok && raw_len > 0) {
    ms_strbuild_append(out, ms_span_of(dst, raw_len));
  }
  ms_free(dst);
  return ok;
}
