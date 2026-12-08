/* runtime/core/string_split.c: split, split_view, split_view_into, split_first, split_at, replace,
 * replace_first, and replace_take. */
#include "runtime/core/string.h"

#include "base/alloc.h"
#include "base/desc.h"
#include "base/search.h"
#include "base/utf8.h"
#include "runtime/core/list.h"

#define SPLIT_FRAME_TEXT_MAX 128
#define SPLIT_FRAME_PIECES 8
#define SPLIT_COUNT_TEXT_MAX 4096

static MS_ALWAYS_INLINE MsString make_piece(MsSpan bytes) {
  if (bytes.len <= MS_STRING_INLINE_MAX) return ms_string_make_inline(bytes);
  return ms_string_view(bytes);
}

static MsSpan between(MsSpan t, size_t start, size_t end) { return ms_span_of(t.ptr + start, end - start); }

static MS_ALWAYS_INLINE uint64_t byte_mask_8(const uint8_t *p, uint64_t pattern) {
  const uint64_t low7 = UINT64_C(0x7f7f7f7f7f7f7f7f);
  const uint64_t x = ms_load64(p) ^ pattern;
  return ~(((x & low7) + low7) | x | low7);
}

static void split_into(const MsString *s, const MsString *sep, MsList *out) {
  const MsSpan text = msrt_text(s), separator = msrt_text(sep);
  MsStringList list = {0};
  if (separator.len == 0) {
    ms_string_list_reserve(&list, ms_utf8_count(text.ptr, text.len));
    for (size_t off = 0; off < text.len;) {
      const size_t w = ms_utf8_decode(text.ptr + off, text.len - off).width;
      ms_string_list_push(&list, make_piece(between(text, off, off + w)));
      off += w;
    }
  } else if (separator.len == 1) {
    const uint8_t sb = separator.ptr[0];
    if (text.len <= SPLIT_COUNT_TEXT_MAX) ms_string_list_reserve(&list, ms_count(text.ptr, text.len, &sb, 1) + 1);
    size_t start = 0;
    if (text.len < 8) {
      for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == sb) {
          ms_string_list_push(&list, make_piece(between(text, start, i)));
          start = i + 1;
        }
      }
    } else {
      const uint64_t pat = UINT64_C(0x0101010101010101) * sb;
      size_t at = 0;
      for (; at + 8 <= text.len; at += 8) {
        for (uint64_t m = byte_mask_8(text.ptr + at, pat); m != 0; m &= m - 1) {
          const size_t end = at + (size_t)__builtin_ctzll(m) / 8;
          ms_string_list_push(&list, make_piece(between(text, start, end)));
          start = end + 1;
        }
      }
      if (at < text.len) {
        const size_t tail = text.len - 8;
        uint64_t m = byte_mask_8(text.ptr + tail, pat) & (~UINT64_C(0) << ((8 - (text.len - at)) * 8));
        for (; m != 0; m &= m - 1) {
          const size_t end = tail + (size_t)__builtin_ctzll(m) / 8;
          ms_string_list_push(&list, make_piece(between(text, start, end)));
          start = end + 1;
        }
      }
    }
    ms_string_list_push(&list, make_piece(between(text, start, text.len)));
  } else {
    const MsNeedle needle = ms_needle_for(separator, text.len);
    if (text.len <= SPLIT_COUNT_TEXT_MAX) {
      ms_string_list_reserve(&list, ms_count(text.ptr, text.len, separator.ptr, separator.len) + 1);
    }
    for (size_t pstart = 0;;) {
      const size_t hit = ms_needle_find(&needle, between(text, pstart, text.len));
      if (hit == SIZE_MAX) { ms_string_list_push(&list, make_piece(between(text, pstart, text.len))); break; }
      ms_string_list_push(&list, make_piece(between(text, pstart, pstart + hit)));
      pstart += hit + separator.len;
    }
  }
  *out = *ms_string_list_erased(&list);
}

void msrt_string_split(const MsString *s, const MsString *sep, MsList *out) { split_into(s, sep, out); }

static bool split_into_buffer(MsSpan text, uint8_t sep, MsString *buffer, size_t *count) {
  size_t start = 0, pieces = 0;
  if (text.len < 8) {
    for (size_t i = 0; i < text.len; i++) {
      if (text.ptr[i] != sep) continue;
      if (pieces == SPLIT_FRAME_PIECES) return false;
      buffer[pieces++] = make_piece(between(text, start, i));
      start = i + 1;
    }
  } else {
    const uint64_t pat = UINT64_C(0x0101010101010101) * sep;
    size_t at = 0;
    for (; at + 8 <= text.len; at += 8) {
      for (uint64_t m = byte_mask_8(text.ptr + at, pat); m != 0; m &= m - 1) {
        if (pieces == SPLIT_FRAME_PIECES) return false;
        const size_t end = at + (size_t)__builtin_ctzll(m) / 8;
        buffer[pieces++] = make_piece(between(text, start, end));
        start = end + 1;
      }
    }
    if (at < text.len) {
      const size_t tail = text.len - 8;
      uint64_t m = byte_mask_8(text.ptr + tail, pat) & (~UINT64_C(0) << ((8 - (text.len - at)) * 8));
      for (; m != 0; m &= m - 1) {
        if (pieces == SPLIT_FRAME_PIECES) return false;
        const size_t end = tail + (size_t)__builtin_ctzll(m) / 8;
        buffer[pieces++] = make_piece(between(text, start, end));
        start = end + 1;
      }
    }
  }
  if (pieces == SPLIT_FRAME_PIECES) return false;
  buffer[pieces++] = make_piece(between(text, start, text.len));
  *count = pieces;
  return true;
}

void msrt_string_split_view_into(const MsString *s, const MsString *sep, MsString *buffer, MsList *out) {
  const MsSpan text = msrt_text(s), separator = msrt_text(sep);
  size_t count = 0;
  if (separator.len == 1 && text.len <= SPLIT_FRAME_TEXT_MAX &&
      split_into_buffer(text, separator.ptr[0], buffer, &count)) {
    *out = (MsList){.ptr = (uint8_t *)(void *)buffer, .len = count, .cap = 0};
    return;
  }
  split_into(s, sep, out);
}

void msrt_string_split_first(const MsString *s, const MsString *sep, MsString *out) {
  const MsSpan text = msrt_text(s), separator = msrt_text(sep);
  size_t end = 0;
  if (separator.len == 0) {
    if (text.len == 0) {
      msrt_post_index(0, 0);
      *out = make_piece(between(text, 0, 0)); /* the caller leaves */
      return;
    }
    end = ms_utf8_decode(text.ptr, text.len).width;
  } else {
    const MsNeedle needle = ms_needle_for(separator, text.len);
    end = ms_needle_find(&needle, text);
    if (end == SIZE_MAX) end = text.len;
  }
  *out = make_piece(between(text, 0, end));
}

void msrt_string_split_at(const MsString *s, const MsString *sep, int64_t at, MsString *out) {
  const MsSpan text = msrt_text(s), separator = msrt_text(sep), rest = between(text, (size_t)at, text.len);
  size_t end = rest.len;
  if (separator.len == 0) {
    end = rest.len == 0 ? 0 : ms_utf8_decode(rest.ptr, rest.len).width;
  } else {
    const MsNeedle needle = separator.len == 1 ? (MsNeedle){.pattern = separator} : ms_needle_for(separator, text.len);
    const size_t hit = ms_needle_find(&needle, rest);
    end = hit == SIZE_MAX ? rest.len : hit;
  }
  *out = make_piece(between(rest, 0, end));
}

static bool replaced_length(size_t text_len, size_t count, size_t old_len, size_t rep_len, size_t *out) {
  size_t added = 0, removed = 0, grown = 0, total = 0;
  if (!ms_size_mul(count, rep_len, &added) || !ms_size_mul(count, old_len, &removed) ||
      !ms_size_add(text_len, added, &grown) || !ms_size_sub(grown, removed, &total) || total > MSRT_STRING_LIMIT) {
    msrt_string_limit_post();
    return false;
  }
  *out = total;
  return true;
}

static MS_ALWAYS_INLINE uint8_t *write_bytes(uint8_t *dst, MsSpan src) {
  const size_t n = src.len;
  if (n <= 16) {
    if (n >= 8) { __builtin_memcpy(dst, src.ptr, 8); __builtin_memcpy(dst + n - 8, src.ptr + n - 8, 8); }
    else if (n >= 4) { __builtin_memcpy(dst, src.ptr, 4); __builtin_memcpy(dst + n - 4, src.ptr + n - 4, 4); }
    else if (n >= 2) { __builtin_memcpy(dst, src.ptr, 2); dst[n - 1] = src.ptr[n - 1]; }
    else if (n == 1) dst[0] = src.ptr[0];
  } else {
    __builtin_memcpy(dst, src.ptr, n);
  }
  return dst + n;
}

static uint8_t *alloc_for_total(size_t total, uint8_t *small, MsString *res) {
  *res = ms_string_empty();
  return total <= MS_STRING_INLINE_MAX ? small : msrt_string_block_post(total, res);
}

static MsString finish_for_total(size_t total, const uint8_t *small, MsString res) {
  return total <= MS_STRING_INLINE_MAX ? msrt_string_make(ms_span_of(small, total)) : res;
}

static bool replace_shrinking(const MsString *s, const MsNeedle *needle, MsSpan rep, MsString *out) {
  const MsSpan text = msrt_text(s);
  size_t read = 0, before = ms_needle_find(needle, text);
  if (before == SIZE_MAX) return false;
  uint8_t *const block = ms_alloc(text.len), *dst = block;
  while (before != SIZE_MAX) {
    dst = write_bytes(dst, ms_span_of(text.ptr + read, before));
    dst = write_bytes(dst, rep);
    read += before + needle->pattern.len;
    before = text.len - read >= needle->pattern.len ? ms_needle_find(needle, between(text, read, text.len)) : SIZE_MAX;
  }
  dst = write_bytes(dst, between(text, read, text.len));
  const size_t len = (size_t)(dst - block);
  *out = msrt_string_from_block(len > text.len - (text.len >> 2) || len <= MS_STRING_INLINE_MAX ? block : ms_realloc(block, len), len);
  return true;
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
      if (!replace_shrinking(s, &needle, rep, out)) *out = ms_string_clone(s);
      return;
    }
    for (size_t read = 0; text.len - read >= old_text.len;) {
      const size_t hit = ms_needle_find(&needle, between(text, read, text.len));
      if (hit == SIZE_MAX) break;
      matches++;
      read += hit + old_text.len;
    }
  }
  size_t total = 0;
  if (!replaced_length(text.len, matches, old_text.len, rep.len, &total)) return;
  if (matches == 0) { *out = ms_string_clone(s); return; }
  uint8_t small[MS_STRING_INLINE_MAX + 1];
  MsString res;
  uint8_t *dst = alloc_for_total(total, small, &res);
  if (dst == NULL) return;
  if (old_text.len == 0) {
    for (size_t read = 0;;) {
      dst = write_bytes(dst, rep);
      if (read >= text.len) break;
      const size_t w = ms_utf8_decode(text.ptr + read, text.len - read).width;
      dst = write_bytes(dst, between(text, read, read + w));
      read += w;
    }
  } else {
    size_t read = 0;
    for (size_t m = 0; m < matches; m++) {
      const MsSpan rest = between(text, read, text.len);
      const size_t before = ms_needle_find(&needle, rest);
      dst = write_bytes(dst, between(rest, 0, before));
      dst = write_bytes(dst, rep);
      read += before + old_text.len;
    }
    (void)write_bytes(dst, between(text, read, text.len));
  }
  *out = finish_for_total(total, small, res);
}

void msrt_string_replace_first(const MsString *s, const MsString *old, const MsString *replacement, MsString *out) {
  const MsSpan text = msrt_text(s), old_text = msrt_text(old), rep = msrt_text(replacement);
  size_t at = 0;
  if (old_text.len != 0) {
    at = ms_find(text.ptr, text.len, old_text.ptr, old_text.len);
    if (at == SIZE_MAX) { *out = ms_string_clone(s); return; }
  }
  size_t total = 0;
  if (!replaced_length(text.len, 1, old_text.len, rep.len, &total)) return;
  uint8_t small[MS_STRING_INLINE_MAX + 1];
  MsString res;
  uint8_t *dst = alloc_for_total(total, small, &res);
  if (dst == NULL) return;
  dst = write_bytes(dst, between(text, 0, at));
  dst = write_bytes(dst, rep);
  (void)write_bytes(dst, between(text, at + old_text.len, text.len));
  *out = finish_for_total(total, small, res);
}

void msrt_string_replace_take(MsString *s, const MsString *old, const MsString *replacement, MsString *out) {
  const MsSpan old_text = msrt_text(old), with = msrt_text(replacement);
  if (!msrt_string_owns(s) || old_text.len == 0 || with.len > old_text.len) {
    msrt_string_replace(s, old, replacement, out);
    msrt_string_free(s);
    return;
  }
  uint8_t *buf = s->owned;
  const size_t length = ms_string_length(s);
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
  if (read == 0) { *out = *s; return; }
  __builtin_memmove(buf + written, buf + read, length - read);
  *out = msrt_string_from_block(buf, written + (length - read));
}
