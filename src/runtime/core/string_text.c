/* runtime/core/string_text.c: String case mapping, split and replace, numeric conversion and formatting. */
#include "runtime/core/string.h"

#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/chars.h"
#include "base/float_parse.h"
#include "base/fmt.h"
#include "base/index.h"
#include "base/search.h"
#include "base/strbuild.h"
#include "base/utf8.h"
#include "runtime/core/alloc.h"
#include "runtime/core/fault.h"
#include "runtime/core/list.h"

extern const uint8_t ms_ucd[];

#define SPLIT_FRAME_TEXT_MAX 128
#define SPLIT_FRAME_PIECES 8
#define SPLIT_COUNT_TEXT_MAX 4096

/* ---- case mapping ---- */

enum {
  UCD_MID_BITS = 9,
  UCD_LEAF_BITS = 4,
  UCD_OFF_CASE_RECORD = 11532,
  UCD_OFF_CASE_MID = 77542,
  UCD_OFF_CASE_LEAF = 81702,
  UCD_OFF_CASE_POOL = 92230,
  UCD_OFF_CASE_TOP = 94726,
  UCD_CASED = 1,
  UCD_CASE_IGNORABLE = 2,
  UCD_CASE_SPECIAL = 1 << 30,
  SIGMA = 0x3A3u
};

typedef struct {
  int32_t lower, upper, flags;
} UcdCase;

static inline uint16_t ucd_u16(size_t off, size_t idx) {
  uint16_t v;
  __builtin_memcpy(&v, ms_ucd + off + idx * 2, 2);
  return v;
}

static inline int32_t ucd_i32(size_t off, size_t idx) {
  int32_t v;
  __builtin_memcpy(&v, ms_ucd + off + idx * 4, 4);
  return v;
}

static inline UcdCase ucd_case_of(uint32_t scalar) {
  const uint32_t mb = 1u << (UCD_MID_BITS - UCD_LEAF_BITS);
  const size_t ma =
      (size_t)ms_ucd[UCD_OFF_CASE_TOP + (scalar >> UCD_MID_BITS)] * mb + ((scalar >> UCD_LEAF_BITS) & (mb - 1u));
  const size_t la =
      (size_t)ucd_u16(UCD_OFF_CASE_MID, ma) * (1u << UCD_LEAF_BITS) + (scalar & ((1u << UCD_LEAF_BITS) - 1u));
  const size_t idx = (size_t)ucd_u16(UCD_OFF_CASE_LEAF, la);
  return (UcdCase){ucd_i32(UCD_OFF_CASE_RECORD, 3u * idx), ucd_i32(UCD_OFF_CASE_RECORD, 3u * idx + 1u),
                   ucd_i32(UCD_OFF_CASE_RECORD, 3u * idx + 2u)};
}

static uint64_t flip_mask(uint64_t word, bool to_upper) {
  const uint64_t ones = UINT64_C(0x0101010101010101), high = UINT64_C(0x8080808080808080);
  const uint8_t first = to_upper ? 'a' : 'A', last = to_upper ? 'z' : 'Z';
  return (word + ones * (uint64_t)(0x80 - first)) & ~(word + ones * (uint64_t)(0x80 - last - 1)) & high;
}

static uint64_t flipped_word(uint64_t word, bool to_upper) { return word ^ (flip_mask(word, to_upper) >> 2); }

static uint64_t head_word(const uint8_t *p, size_t n) {
  uint64_t w = 0;
  __builtin_memcpy(&w, p, n < 8 ? n : 8);
  return w;
}

static bool has_flip(MsSpan text, bool to_upper) {
  if (text.len < 8) return flip_mask(head_word(text.ptr, text.len), to_upper) != 0;
  for (size_t at = 0; at + 8 <= text.len; at += 8)
    if (flip_mask(ms_load64(text.ptr + at), to_upper) != 0) return true;
  return flip_mask(ms_load64(text.ptr + text.len - 8), to_upper) != 0;
}

static void flip_ascii(uint8_t *dst, const uint8_t *src, size_t len, bool to_upper) {
  if (len < 8) {
    const uint64_t w = flipped_word(head_word(src, len), to_upper);
    __builtin_memcpy(dst, &w, len);
    return;
  }
  const uint64_t tail = flipped_word(ms_load64(src + len - 8), to_upper);
  for (size_t at = 0; at + 8 <= len; at += 8) {
    const uint64_t w = flipped_word(ms_load64(src + at), to_upper);
    __builtin_memcpy(dst + at, &w, 8);
  }
  __builtin_memcpy(dst + len - 8, &tail, 8);
}

static bool scan_cased(MsSpan text, size_t pos, bool forward) {
  while (forward ? pos < text.len : pos > 0) {
    const MsRune r = forward ? ms_utf8_decode(text.ptr + pos, text.len - pos) : ms_utf8_decode_last(text.ptr, pos);
    pos = forward ? pos + r.width : pos - r.width;
    const int32_t f = ucd_case_of(r.rune).flags;
    if ((f & UCD_CASE_IGNORABLE) == 0) return (f & UCD_CASED) != 0;
  }
  return false;
}

static MsString map_case(const MsString *s, bool to_upper) {
  const MsSpan text = msrt_text(s);
  if (msrt_string_is_known_ascii(s) || ms_utf8_is_ascii(text.ptr, text.len)) {
    if (!has_flip(text, to_upper)) {
      MsString c = ms_string_clone(s);
      msrt_string_mark_ascii(&c);
      return c;
    }
    uint8_t small[MS_STRING_INLINE_MAX + 1];
    MsString res;
    uint8_t *dst = msrt_string_out_buf(text.len, small, &res, true);
    if (dst == NULL) return res;
    flip_ascii(dst, text.ptr, text.len, to_upper);
    return msrt_string_out_finish(text.len, small, res, true);
  }
  MsStrBuild out = ms_strbuild_new();
  for (size_t at = 0; at < text.len;) {
    if (ms_strbuild_length(&out) > MSRT_STRING_LIMIT) {
      ms_strbuild_free(&out);
      msrt_string_limit_post();
      return ms_string_empty();
    }
    const uint8_t b = text.ptr[at];
    if (b < 0x80) {
      ms_strbuild_append_byte(&out, to_upper ? ms_ascii_to_upper(b) : ms_ascii_to_lower(b));
      at++;
      continue;
    }
    const MsRune r = ms_utf8_decode_multi(text.ptr + at, text.len - at);
    const UcdCase rec = ucd_case_of(r.rune);
    const int32_t field = to_upper ? rec.upper : rec.lower;
    if (!to_upper && r.rune == SIGMA)
      ms_strbuild_append_utf8(&out, scan_cased(text, at, false) && !scan_cased(text, at + 2, true) ? 0x3C2u : 0x3C3u);
    else if (field == 0)
      ms_strbuild_append(&out, ms_span_of(text.ptr + at, r.width));
    else if (field < UCD_CASE_SPECIAL)
      ms_strbuild_append_utf8(&out, (uint32_t)((int32_t)r.rune + field));
    else {
      const uint32_t count = ((uint32_t)field >> 16) & 0x3FFFu, offset = (uint32_t)field & 0xFFFFu;
      for (uint32_t i = 0; i < count; i++) ms_strbuild_append_utf8(&out, ucd_u16(UCD_OFF_CASE_POOL, offset + i));
    }
    at += r.width;
  }
  return ms_strbuild_finish(&out);
}

static void map_case_take(MsString *s, bool to_upper, MsString *out) {
  const MsSpan text = msrt_text(s);
  if (msrt_string_owns(s) && (msrt_string_is_known_ascii(s) || ms_utf8_is_ascii(text.ptr, text.len))) {
    flip_ascii(s->owned, text.ptr, text.len, to_upper);
    msrt_string_mark_ascii(s);
    *out = *s;
    return;
  }
  *out = map_case(s, to_upper);
  msrt_string_free(s);
}

void msrt_string_upper(const MsString *s, MsString *out) { *out = map_case(s, true); }
void msrt_string_lower(const MsString *s, MsString *out) { *out = map_case(s, false); }
void msrt_string_upper_take(MsString *s, MsString *out) { map_case_take(s, true, out); }
void msrt_string_lower_take(MsString *s, MsString *out) { map_case_take(s, false, out); }

void msrt_string_ascii_lower(const MsString *s, MsString *out) {
  const MsSpan text = msrt_text(s);
  if (msrt_string_is_known_ascii(s) || ms_utf8_is_ascii(text.ptr, text.len)) {
    if (!has_flip(text, false)) {
      MsString c = ms_string_clone(s);
      msrt_string_mark_ascii(&c);
      *out = c;
      return;
    }
    uint8_t small[MS_STRING_INLINE_MAX + 1];
    MsString res;
    uint8_t *dst = msrt_string_out_buf(text.len, small, &res, true);
    if (dst == NULL) {
      *out = res;
      return;
    }
    flip_ascii(dst, text.ptr, text.len, false);
    *out = msrt_string_out_finish(text.len, small, res, true);
    return;
  }
  size_t first = 0;
  while (first < text.len && !(text.ptr[first] >= 'A' && text.ptr[first] <= 'Z')) first++;
  if (first == text.len) {
    *out = ms_string_clone(s);
    return;
  }
  uint8_t small[MS_STRING_INLINE_MAX + 1];
  MsString res;
  uint8_t *dst = msrt_string_out_buf(text.len, small, &res, false);
  if (dst == NULL) {
    *out = res;
    return;
  }
  if (first > 0) __builtin_memcpy(dst, text.ptr, first);
  for (size_t i = first; i < text.len; i++) dst[i] = ms_ascii_to_lower(text.ptr[i]);
  *out = msrt_string_out_finish(text.len, small, res, false);
}

/* ---- split & replace ---- */

static MS_ALWAYS_INLINE MsString make_piece(MsSpan bytes) {
  return bytes.len <= MS_STRING_INLINE_MAX ? ms_string_make_inline(bytes) : ms_string_view(bytes);
}

static MS_ALWAYS_INLINE uint64_t byte_mask_8(const uint8_t *p, uint64_t pat) {
  const uint64_t low7 = UINT64_C(0x7f7f7f7f7f7f7f7f), x = ms_load64(p) ^ pat;
  return ~(((x & low7) + low7) | x | low7);
}

typedef struct {
  MsString *buf;
  size_t cap, len;
  MsStringList *list;
} SplitSink;

static MS_ALWAYS_INLINE bool emit_piece(SplitSink *sink, MsSpan piece) {
  const MsString v = make_piece(piece);
  if (sink->buf != NULL) {
    if (sink->len == sink->cap) return false;
    sink->buf[sink->len++] = v;
    return true;
  }
  ms_string_list_push(sink->list, v);
  return true;
}

static MS_ALWAYS_INLINE bool split_byte(MsSpan text, uint8_t sep, SplitSink *sink) {
  size_t start = 0;
  if (text.len < 8) {
    for (size_t i = 0; i < text.len; i++) {
      if (text.ptr[i] == sep) {
        if (!emit_piece(sink, msrt_string_between(text, start, i))) return false;
        start = i + 1;
      }
    }
  } else {
    const uint64_t pat = UINT64_C(0x0101010101010101) * sep;
    size_t at = 0;
    for (; at + 8 <= text.len; at += 8) {
      for (uint64_t m = byte_mask_8(text.ptr + at, pat); m != 0; m &= m - 1) {
        const size_t end = at + (size_t)__builtin_ctzll(m) / 8;
        if (!emit_piece(sink, msrt_string_between(text, start, end))) return false;
        start = end + 1;
      }
    }
    if (at < text.len) {
      const size_t tail = text.len - 8;
      for (uint64_t m = byte_mask_8(text.ptr + tail, pat) & (~UINT64_C(0) << ((8 - (text.len - at)) * 8)); m != 0;
           m &= m - 1) {
        const size_t end = tail + (size_t)__builtin_ctzll(m) / 8;
        if (!emit_piece(sink, msrt_string_between(text, start, end))) return false;
        start = end + 1;
      }
    }
  }
  return emit_piece(sink, msrt_string_between(text, start, text.len));
}

void msrt_string_split(const MsString *s, const MsString *sep, MsList *out) {
  const MsSpan text = msrt_text(s), separator = msrt_text(sep);
  MsStringList list = {0};
  if (separator.len == 0) {
    ms_string_list_reserve(&list, ms_utf8_count(text.ptr, text.len));
    for (size_t off = 0; off < text.len;) {
      const size_t w = ms_utf8_decode(text.ptr + off, text.len - off).width;
      ms_string_list_push(&list, make_piece(msrt_string_between(text, off, off + w)));
      off += w;
    }
  } else if (separator.len == 1) {
    const uint8_t sb = separator.ptr[0];
    if (text.len <= SPLIT_COUNT_TEXT_MAX) ms_string_list_reserve(&list, ms_count(text.ptr, text.len, &sb, 1) + 1);
    SplitSink sink = {.list = &list};
    (void)split_byte(text, sb, &sink);
  } else {
    const MsNeedle needle = ms_needle_for(separator, text.len);
    if (text.len <= SPLIT_COUNT_TEXT_MAX)
      ms_string_list_reserve(&list, ms_count(text.ptr, text.len, separator.ptr, separator.len) + 1);
    for (size_t pstart = 0;;) {
      const size_t hit = ms_needle_find(&needle, msrt_string_between(text, pstart, text.len));
      if (hit == SIZE_MAX) {
        ms_string_list_push(&list, make_piece(msrt_string_between(text, pstart, text.len)));
        break;
      }
      ms_string_list_push(&list, make_piece(msrt_string_between(text, pstart, pstart + hit)));
      pstart += hit + separator.len;
    }
  }
  *out = *ms_string_list_erased(&list);
}

void msrt_string_split_view_into(const MsString *s, const MsString *sep, MsString *buffer, MsList *out) {
  const MsSpan text = msrt_text(s), separator = msrt_text(sep);
  SplitSink sink = {.buf = buffer, .cap = SPLIT_FRAME_PIECES};
  if (separator.len == 1 && text.len <= SPLIT_FRAME_TEXT_MAX && split_byte(text, separator.ptr[0], &sink)) {
    *out = (MsList){.ptr = (uint8_t *)(void *)buffer, .len = sink.len, .cap = 0};
    return;
  }
  msrt_string_split(s, sep, out);
}

void msrt_string_split_first(const MsString *s, const MsString *sep, MsString *out) {
  const MsSpan text = msrt_text(s), separator = msrt_text(sep);
  size_t end = 0;
  if (separator.len == 0) {
    if (text.len == 0) {
      msrt_post_index(0, 0);
      *out = make_piece(msrt_string_between(text, 0, 0));
      return;
    }
    end = ms_utf8_decode(text.ptr, text.len).width;
  } else {
    const MsNeedle needle = ms_needle_for(separator, text.len);
    end = ms_needle_find(&needle, text);
    if (end == SIZE_MAX) end = text.len;
  }
  *out = make_piece(msrt_string_between(text, 0, end));
}

void msrt_string_split_at(const MsString *s, const MsString *sep, int64_t at, MsString *out) {
  const MsSpan text = msrt_text(s), separator = msrt_text(sep), rest = msrt_string_between(text, (size_t)at, text.len);
  size_t end = rest.len;
  if (separator.len == 0)
    end = rest.len == 0 ? 0 : ms_utf8_decode(rest.ptr, rest.len).width;
  else if (separator.len == 1) {
    const void *p = rest.len == 0 ? NULL : __builtin_memchr(rest.ptr, separator.ptr[0], rest.len);
    if (p != NULL) end = (size_t)((const uint8_t *)p - rest.ptr);
  } else {
    const MsNeedle needle = ms_needle_for(separator, text.len);
    const size_t hit = ms_needle_find(&needle, rest);
    if (hit != SIZE_MAX) end = hit;
  }
  *out = make_piece(msrt_string_between(rest, 0, end));
}

void msrt_string_char_at(const MsString *s, int64_t at, MsString *out) {
  const MsSpan text = msrt_text(s);
  const size_t off = (size_t)at;
  const size_t w = off < text.len ? ms_utf8_decode(text.ptr + off, text.len - off).width : 0;
  *out = make_piece(msrt_string_between(text, off, off + w));
}

static MS_ALWAYS_INLINE uint8_t *write_bytes(uint8_t *dst, MsSpan src) {
  const size_t n = src.len;
  if (n > 16)
    __builtin_memcpy(dst, src.ptr, n);
  else if (n >= 8) {
    __builtin_memcpy(dst, src.ptr, 8);
    __builtin_memcpy(dst + n - 8, src.ptr + n - 8, 8);
  } else if (n >= 4) {
    __builtin_memcpy(dst, src.ptr, 4);
    __builtin_memcpy(dst + n - 4, src.ptr + n - 4, 4);
  } else if (n >= 2) {
    __builtin_memcpy(dst, src.ptr, 2);
    dst[n - 1] = src.ptr[n - 1];
  } else if (n == 1)
    dst[0] = src.ptr[0];
  return dst + n;
}

void msrt_string_replace(const MsString *s, const MsString *old, const MsString *replacement, MsString *out) {
  const MsSpan text = msrt_text(s), old_text = msrt_text(old), rep = msrt_text(replacement);
  MsNeedle needle = {.pattern = old_text};
  size_t matches = 0;
  if (old_text.len == 0) {
    matches = ms_utf8_count(text.ptr, text.len) + 1;
  } else {
    needle = ms_needle_for(old_text, text.len);
    if (rep.len <= old_text.len) {
      size_t read = 0, before = ms_needle_find(&needle, text);
      if (before == SIZE_MAX) {
        *out = ms_string_clone(s);
        return;
      }
      uint8_t *const block = ms_alloc(text.len), *dst = block;
      while (before != SIZE_MAX) {
        dst = write_bytes(dst, ms_span_of(text.ptr + read, before));
        dst = write_bytes(dst, rep);
        read += before + needle.pattern.len;
        before = text.len - read >= needle.pattern.len
                     ? ms_needle_find(&needle, msrt_string_between(text, read, text.len))
                     : SIZE_MAX;
      }
      dst = write_bytes(dst, msrt_string_between(text, read, text.len));
      const size_t len = (size_t)(dst - block);
      *out = msrt_string_from_block(
          len > text.len - (text.len >> 2) || len <= MS_STRING_INLINE_MAX ? block : ms_realloc(block, len), len);
      return;
    }
    for (size_t read = 0; text.len - read >= old_text.len;) {
      const size_t hit = ms_needle_find(&needle, msrt_string_between(text, read, text.len));
      if (hit == SIZE_MAX) break;
      matches++;
      read += hit + old_text.len;
    }
  }
  size_t added = 0, removed = 0, grown = 0, total = 0;
  if (!ms_size_mul(matches, rep.len, &added) || !ms_size_mul(matches, old_text.len, &removed) ||
      !ms_size_add(text.len, added, &grown) || !ms_size_sub(grown, removed, &total) || total > MSRT_STRING_LIMIT) {
    msrt_string_limit_post();
    *out = ms_string_empty();
    return;
  }
  if (matches == 0) {
    *out = ms_string_clone(s);
    return;
  }
  uint8_t small[MS_STRING_INLINE_MAX + 1];
  MsString res;
  uint8_t *dst = msrt_string_out_buf(total, small, &res, true);
  if (dst == NULL) {
    *out = res;
    return;
  }
  if (old_text.len == 0) {
    for (size_t read = 0;;) {
      dst = write_bytes(dst, rep);
      if (read >= text.len) break;
      const size_t w = ms_utf8_decode(text.ptr + read, text.len - read).width;
      dst = write_bytes(dst, msrt_string_between(text, read, read + w));
      read += w;
    }
  } else {
    size_t read = 0;
    for (size_t m = 0; m < matches; m++) {
      const MsSpan rest = msrt_string_between(text, read, text.len);
      const size_t before = ms_needle_find(&needle, rest);
      dst = write_bytes(dst, msrt_string_between(rest, 0, before));
      dst = write_bytes(dst, rep);
      read += before + old_text.len;
    }
    (void)write_bytes(dst, msrt_string_between(text, read, text.len));
  }
  *out = msrt_string_out_finish(total, small, res, false);
}

void msrt_string_replace_take(MsString *s, const MsString *old, const MsString *replacement, MsString *out) {
  const MsSpan old_text = msrt_text(old), with = msrt_text(replacement);
  const bool owns = msrt_string_owns(s);
  uint8_t *const buf = owns ? s->owned : NULL;
  const size_t length = owns ? ms_string_length(s) : 0;
  const uintptr_t lo = (uintptr_t)buf, hi = lo + length;
  const bool aliases_old = owns && (uintptr_t)old_text.ptr >= lo && (uintptr_t)old_text.ptr < hi;
  const bool aliases_with = owns && with.len != 0 && (uintptr_t)with.ptr >= lo && (uintptr_t)with.ptr < hi;
  if (!owns || old_text.len == 0 || with.len > old_text.len || aliases_old || aliases_with) {
    msrt_string_replace(s, old, replacement, out);
    msrt_string_free(s);
    return;
  }
  const MsNeedle needle = ms_needle_for(old_text, length);
  size_t written = 0, read = 0;
  for (;;) {
    const size_t before = ms_needle_find(&needle, ms_span_of(buf + read, length - read));
    if (before == SIZE_MAX) break;
    __builtin_memmove(buf + written, buf + read, before);
    written += before;
    if (with.len != 0) __builtin_memcpy(buf + written, with.ptr, with.len);
    written += with.len;
    read += before + old_text.len;
  }
  if (read == 0) {
    *out = *s;
    return;
  }
  __builtin_memmove(buf + written, buf + read, length - read);
  *out = msrt_string_from_block(buf, written + (length - read));
}

/* ---- numeric conversions, parsing & formatting ---- */

#define MS_RADIX_MAX 36

uint8_t msrt_float_to_float32(double v, float *out) {
  const float narrowed = (float)v;
  if (v == v && v - v == 0.0 && (narrowed > 3.4028234663852886e38f || narrowed < -3.4028234663852886e38f)) return 0;
  *out = narrowed;
  return 1;
}

uint8_t msrt_string_parse_int(const MsString *s, int64_t *out) {
  MsSpan d = msrt_text(s);
  if (d.len == 0) return 0;
  const bool neg = d.ptr[0] == '-';
  if (neg || d.ptr[0] == '+') {
    d.ptr++;
    d.len--;
    if (d.len == 0) return 0;
  }
  const uint64_t limit = neg ? (UINT64_C(1) << 63) : (UINT64_C(1) << 63) - 1;
  uint64_t mag = 0;
  if (d.len <= 18) {
    for (size_t i = 0; i < d.len; i++) {
      const uint32_t c = (uint32_t)d.ptr[i] - '0';
      if (c > 9) return 0;
      mag = mag * 10 + c;
    }
  } else {
    for (size_t i = 0; i < d.len; i++) {
      const uint32_t c = (uint32_t)d.ptr[i] - '0';
      if (c > 9 || __builtin_mul_overflow(mag, 10, &mag) || __builtin_add_overflow(mag, c, &mag) || mag > limit)
        return 0;
    }
  }
  *out = neg ? (int64_t)(UINT64_C(0) - mag) : (int64_t)mag;
  return 1;
}

uint8_t msrt_string_parse_float(const MsString *s, double *out) {
  return ms_parse_float(msrt_text(s), out) == MS_PARSE_FLOAT_OK;
}

static void put_ascii(bool fitted, const uint8_t *buf, size_t len, MsString *out) {
  if (!fitted) {
    ms_fault_post_text(MS_FAULT_KIND_FAULT, "to_string: the text does not fit its buffer");
    *out = ms_string_empty();
    return;
  }
  *out = msrt_string_make(ms_span_of(buf, len));
  msrt_string_mark_ascii(out);
}

void msrt_int_to_string(int64_t v, MsString *out) {
  uint8_t buf[MS_FMT_INTEGER_CAPACITY];
  put_ascii(true, buf, ms_fmt_i64_fixed(v, buf), out);
}

void msrt_uint_to_string(int64_t v, MsString *out) {
  uint8_t buf[MS_FMT_INTEGER_CAPACITY];
  size_t len = 0;
  put_ascii(ms_fmt_u64((uint64_t)v, buf, sizeof buf, &len), buf, len, out);
}

static uint8_t radix_out(uint64_t mag, bool neg, int64_t radix, MsString *out) {
  if (radix < 2 || radix > MS_RADIX_MAX) return 0;
  uint8_t buf[MS_FMT_RADIX_CAPACITY];
  size_t len = 0;
  put_ascii(ms_fmt_radix(mag, (uint32_t)radix, neg, buf, sizeof buf, &len), buf, len, out);
  return 1;
}

uint8_t msrt_int_to_string_radix(int64_t v, int64_t radix, MsString *out) {
  return radix_out(v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v, v < 0, radix, out);
}

uint8_t msrt_uint_to_string_radix(int64_t v, int64_t radix, MsString *out) {
  return radix_out((uint64_t)v, false, radix, out);
}

void msrt_float_to_string(double v, MsString *out) {
  uint8_t buf[MS_FMT_FLOAT_CAPACITY];
  size_t len = 0;
  put_ascii(ms_fmt_float(v, buf, sizeof buf, &len), buf, len, out);
}

void msrt_float32_to_string(double v, MsString *out) {
  uint8_t buf[MS_FMT_FLOAT_CAPACITY];
  size_t len = 0;
  put_ascii(ms_fmt_float32(v, buf, sizeof buf, &len), buf, len, out);
}

void msrt_bool_to_string(uint8_t v, MsString *out) {
  *out = msrt_string_make(ms_span_of_text(v != 0 ? "true" : "false"));
  msrt_string_mark_ascii(out);
}

static void precision_out(double v, uint8_t format, int64_t digits, int64_t minimum, const char *name, MsString *out) {
  if (digits < minimum || digits > 100) {
    ms_fault_postf(MS_FAULT_KIND_FAULT, "%s: digits must be at least %lld and at most 100, found %lld", name,
                   (long long)minimum, (long long)digits);
    *out = ms_string_empty();
    return;
  }
  uint8_t buf[MS_FMT_PRECISION_CAPACITY];
  size_t len = 0;
  if (!ms_fmt_float_precision(v, format, digits, buf, sizeof buf, &len)) {
    ms_fault_postf(MS_FAULT_KIND_FAULT, "%s: formatting buffer too small", name);
    *out = ms_string_empty();
    return;
  }
  *out = msrt_string_make(ms_span_of(buf, len));
  msrt_string_mark_ascii(out);
}

void msrt_float_to_precision(double v, int64_t digits, MsString *out) {
  precision_out(v, 'g', digits, 1, "to_precision", out);
}
void msrt_float_to_exponential(double v, int64_t digits, MsString *out) {
  precision_out(v, 'e', digits, 0, "to_exponential", out);
}
void msrt_float_to_fixed(double v, int64_t digits, MsString *out) { precision_out(v, 'f', digits, 0, "to_fixed", out); }
