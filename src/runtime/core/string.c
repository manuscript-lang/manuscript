/* runtime/core/string.c: String construction, concatenation, queries, slicing and bytes (string_text.c: case, split, numbers). */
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

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "ucd.bin assumes a little-endian host");

extern const uint8_t ms_ucd[];
extern const size_t ms_ucd_size;

void msrt_ucd_bytes(MsList *out) { *out = ms_bytes_view(ms_span_of(ms_ucd, ms_ucd_size)); }

/* ---- shared constructors & limits ---- */

#define SPARE_SHIFT 31
#define SPARE_MAX (((UINT64_C(1) << 30) - 1))

void msrt_string_limit_post(void) { ms_fault_post_text(MS_FAULT_KIND_FAULT, "limit exceeded"); }

static size_t string_total(size_t a, size_t b) {
  size_t total = 0;
  if (!ms_size_add(a, b, &total) || total > MSRT_STRING_LIMIT) ms_fault_text(MS_FAULT_KIND_FAULT, "limit exceeded");
  return total;
}

static bool string_total_post(size_t a, size_t b, size_t *out) {
  if (ms_size_add(a, b, out) && *out <= MSRT_STRING_LIMIT) return true;
  msrt_string_limit_post();
  return false;
}

static inline MsString with_spare(MsString s, size_t spare) {
  const uint64_t rec = spare > SPARE_MAX ? SPARE_MAX : spare;
  s.tagged = (s.tagged & ~(SPARE_MAX << SPARE_SHIFT)) | (rec << SPARE_SHIFT);
  return s;
}

static inline size_t recorded_spare(const MsString *s) { return (size_t)((s->tagged >> SPARE_SHIFT) & SPARE_MAX); }

MsString msrt_string_make(MsSpan text) {
  if (text.len == 0) return ms_string_empty();
  if (text.len > MSRT_STRING_LIMIT) {
    msrt_string_limit_post();
    return ms_string_empty();
  }
  return ms_string_from_span(text);
}

uint8_t *msrt_string_block(size_t length, MsString *out) {
  if (length > MSRT_STRING_LIMIT) ms_fault_text(MS_FAULT_KIND_FAULT, "limit exceeded");
  uint8_t *block = ms_alloc(length);
  *out = (MsString){.owned = block, .tagged = length};
  return block;
}

uint8_t *msrt_string_block_post(size_t length, MsString *out) {
  if (length > MSRT_STRING_LIMIT) {
    msrt_string_limit_post();
    *out = ms_string_empty();
    return NULL;
  }
  return msrt_string_block(length, out);
}

MsString msrt_string_view_of(MsSpan text) {
  return text.len <= MS_STRING_INLINE_MAX ? ms_string_from_span(text) : ms_string_view(text);
}

MsString msrt_string_from_block(uint8_t *block, size_t length) {
  if (length > MS_STRING_INLINE_MAX) return (MsString){.owned = block, .tagged = length};
  const MsString small = msrt_string_make(ms_span_of(block, length));
  ms_free(block);
  return small;
}

void msrt_string_clone(const MsString *s, MsString *out) {
  ms_stats_copy(1, ms_string_span(s).len);
  *out = ms_string_clone(s);
  if (msrt_string_is_known_ascii(s)) msrt_string_mark_ascii(out);
}

void msrt_string_free(const MsString *s) {
  if (msrt_string_owns(s)) ms_free(s->owned);
}

/* ---- concatenation, append & join frames ---- */

MsString msrt_string_join(const MsSpan *parts, size_t count) {
  size_t total = 0;
  for (size_t i = 0; i < count; i++)
    if (!string_total_post(total, parts[i].len, &total)) return ms_string_empty();
  MsString res = ms_string_empty();
  const bool small = total <= MS_STRING_INLINE_MAX;
  uint8_t *cursor = small ? res.inline_bytes : msrt_string_block(total, &res);
  for (size_t i = 0; i < count; i++) {
    if (parts[i].len != 0) __builtin_memcpy(cursor, parts[i].ptr, parts[i].len);
    cursor += parts[i].len;
  }
  if (small) res.tagged |= (uint64_t)total << MS_STRING_INLINE_SHIFT;
  return res;
}

static bool concat_inline(const MsString *a, const MsString *b, MsString *out) {
  const uint64_t mask = (UINT64_C(1) << MS_STRING_INLINE_SHIFT) - 1;
  if (!ms_string_is_inline(a) || !ms_string_is_inline(b)) return false;
  const unsigned al = (unsigned)(a->tagged >> MS_STRING_INLINE_SHIFT) & 15u;
  const unsigned bl = (unsigned)(b->tagged >> MS_STRING_INLINE_SHIFT) & 15u;
  if (al + bl > MS_STRING_INLINE_MAX) return false;
  const unsigned __int128 left = a->low_bits | ((unsigned __int128)(a->tagged & mask) << 64);
  const unsigned __int128 right = b->low_bits | ((unsigned __int128)(b->tagged & mask) << 64);
  const unsigned __int128 joined = left | (right << (8 * al));
  out->low_bits = (uint64_t)joined;
  out->tagged = ((uint64_t)(joined >> 64) & mask) | ((uint64_t)(al + bl) << MS_STRING_INLINE_SHIFT) |
                (UINT64_C(1) << MS_STRING_TAG_SHIFT);
  return true;
}

void msrt_string_concat(const MsString *a, const MsString *b, MsString *out) {
  if (concat_inline(a, b, out)) return;
  const bool ascii = msrt_string_is_known_ascii(a) && msrt_string_is_known_ascii(b);
  if (ms_string_is_empty(b))
    *out = ms_string_clone(a);
  else if (ms_string_is_empty(a))
    *out = ms_string_clone(b);
  else {
    const MsSpan spans[] = {msrt_text(a), msrt_text(b)};
    *out = msrt_string_join(spans, 2);
  }
  if (ascii) msrt_string_mark_ascii(out);
}

static bool lies_within(const MsString *s, MsSpan p) {
  const uintptr_t start = (uintptr_t)s->owned, at = (uintptr_t)p.ptr;
  return at >= start && at - start <= ms_string_length(s);
}

void msrt_string_append(const MsString *a, const MsString *b, MsString *out) {
  if (!msrt_string_owns(a)) {
    msrt_string_concat(a, b, out);
    return;
  }
  const bool ascii = msrt_string_is_known_ascii(a) && msrt_string_is_known_ascii(b);
  const MsString first = *a;
  const MsSpan added = msrt_text(b);
  const size_t length = ms_string_length(&first);
  if (lies_within(&first, added)) {
    const MsSpan all[] = {msrt_text(&first), added};
    *out = msrt_string_join(all, 2);
    msrt_string_free(&first);
  } else if (added.len == 0) {
    *out = first;
  } else {
    size_t total = 0;
    if (!string_total_post(length, added.len, &total)) {
      msrt_string_free(&first);
      *out = ms_string_empty();
      return;
    }
    uint8_t *block = first.owned;
    size_t spare = recorded_spare(&first);
    if (spare >= added.len)
      spare -= added.len;
    else {
      const size_t cap = total + total / 2;
      block = ms_realloc(block, cap);
      spare = cap - total;
    }
    __builtin_memcpy(block + length, added.ptr, added.len);
    *out = with_spare((MsString){.owned = block, .tagged = total}, spare);
  }
  if (ascii) msrt_string_mark_ascii(out);
}

uint8_t *msrt_string_open(size_t total, MsString *out) {
  if (total > MS_STRING_INLINE_MAX) return msrt_string_block(total, out);
  *out = ms_string_empty();
  out->tagged |= (uint64_t)total << MS_STRING_INLINE_SHIFT;
  return out->inline_bytes;
}

uint8_t *msrt_string_extend(MsJoinFrame *frame, size_t extra) {
  frame->pending = NULL;
  const MsString first = frame->text;
  const size_t length = ms_string_length(&first), total = string_total(length, extra);
  if (msrt_string_owns(&first) && recorded_spare(&first) >= extra) {
    frame->text = with_spare((MsString){.owned = first.owned, .tagged = total}, recorded_spare(&first) - extra);
    return first.owned + length;
  }
  uint8_t *block = total > MS_STRING_INLINE_MAX ? ms_alloc(total + total / 2) : msrt_string_open(total, &frame->text);
  if (total > MS_STRING_INLINE_MAX) frame->text = with_spare((MsString){.owned = block, .tagged = total}, total / 2);
  const MsSpan old = msrt_text(&first);
  if (old.len != 0) __builtin_memcpy(block, old.ptr, old.len);
  frame->pending = msrt_string_owns(&first) ? first.owned : NULL;
  return block + length;
}

void msrt_string_close(MsJoinFrame *frame) {
  if (frame->pending != NULL) ms_free(frame->pending);
}
size_t msrt_int_format(int64_t v, uint8_t *buffer) { return ms_fmt_i64_fixed(v, buffer); }
size_t msrt_uint_format(int64_t v, uint8_t *buffer) {
  size_t length = 0;
  (void)ms_fmt_u64((uint64_t)v, buffer, MS_FMT_INTEGER_CAPACITY, &length);
  return length;
}

void msrt_string_reserve(MsString *s, int64_t bytes) {
  if (bytes <= (int64_t)MS_STRING_INLINE_MAX) return;
  const size_t cap_limit = (size_t)1 << 27, wanted = (size_t)bytes > cap_limit ? cap_limit : (size_t)bytes;
  const size_t length = ms_string_length(s);
  if (wanted <= length) return;
  const bool ascii = msrt_string_is_known_ascii(s);
  if (msrt_string_owns(s)) {
    if (length + recorded_spare(s) >= wanted) return;
    *s = with_spare((MsString){.owned = ms_realloc(s->owned, wanted), .tagged = length}, wanted - length);
  } else {
    uint8_t *block = ms_alloc(wanted);
    const MsSpan text = msrt_text(s);
    if (text.len != 0) __builtin_memcpy(block, text.ptr, text.len);
    *s = with_spare((MsString){.owned = block, .tagged = length}, wanted - length);
  }
  if (ascii) msrt_string_mark_ascii(s);
}

void msrt_string_repeat(const MsString *s, int64_t count, MsString *out) {
  const MsSpan text = msrt_text(s);
  if (count == 0 || text.len == 0) {
    *out = ms_string_empty();
    return;
  }
  if ((uint64_t)count > MSRT_STRING_LIMIT / text.len) {
    msrt_string_limit_post();
    *out = ms_string_empty();
    return;
  }
  const size_t total = text.len * (size_t)count;
  uint8_t small[MS_STRING_INLINE_MAX + 1];
  MsString res;
  uint8_t *dst = msrt_string_out_buf(total, small, &res, true);
  if (dst == NULL) {
    *out = res;
    return;
  }
  if (text.len == 1) {
    __builtin_memset(dst, text.ptr[0], total);
  } else {
    __builtin_memcpy(dst, text.ptr, text.len);
    for (size_t filled = text.len; filled < total;) {
      const size_t step = filled < total - filled ? filled : total - filled;
      __builtin_memcpy(dst + filled, dst, step);
      filled += step;
    }
  }
  *out = msrt_string_out_finish(total, small, res, msrt_string_is_known_ascii(s));
}

/* ---- queries, trim, slice & view ---- */

int64_t msrt_string_hash(const MsString *s) { return (int64_t)ms_string_hash(s); }
uint8_t msrt_string_eq(const MsString *a, const MsString *b) { return ms_string_equal(a, b); }
int64_t msrt_string_compare(const MsString *a, const MsString *b) { return ms_string_compare(a, b); }
uint8_t msrt_string_starts_with(const MsString *a, const MsString *v) {
  return ms_span_starts_with(msrt_text(a), msrt_text(v));
}
uint8_t msrt_string_ends_with(const MsString *a, const MsString *v) {
  return ms_span_ends_with(msrt_text(a), msrt_text(v));
}

int64_t msrt_string_scalar_length(const MsString *s) {
  if (msrt_string_is_known_ascii(s)) return (int64_t)ms_string_length(s);
  const MsSpan text = msrt_text(s);
  return (int64_t)ms_utf8_count(text.ptr, text.len);
}

uint8_t msrt_string_contains(const MsString *a, const MsString *v) {
  const MsSpan t = msrt_text(a), n = msrt_text(v);
  return ms_find(t.ptr, t.len, n.ptr, n.len) != SIZE_MAX;
}

int64_t msrt_string_count(const MsString *a, const MsString *v) {
  const MsSpan t = msrt_text(a), n = msrt_text(v);
  return n.len == 0 ? msrt_string_scalar_length(a) + 1 : (int64_t)ms_count(t.ptr, t.len, n.ptr, n.len);
}

static uint8_t find_index(const MsString *a, const MsString *v, bool reverse, int64_t *out) {
  const MsSpan t = msrt_text(a), n = msrt_text(v);
  const size_t hit = reverse ? ms_rfind(t.ptr, t.len, n.ptr, n.len) : ms_find(t.ptr, t.len, n.ptr, n.len);
  if (hit == SIZE_MAX) return 0;
  *out = (int64_t)hit;
  return 1;
}

uint8_t msrt_string_index_of(const MsString *a, const MsString *v, int64_t *out) {
  return find_index(a, v, false, out);
}
uint8_t msrt_string_last_index_of(const MsString *a, const MsString *v, int64_t *out) {
  return find_index(a, v, true, out);
}

static void trim_view(const MsString *s, bool at_start, bool at_end, MsString *out) {
  const MsSpan t = msrt_text(s);
  size_t b = 0, e = t.len;
  while (at_start && b < e) {
    if (t.ptr[b] < 0x80) {
      if (!ms_ascii_is_space(t.ptr[b])) break;
      b++;
    } else {
      const MsRune r = ms_utf8_decode(t.ptr + b, e - b);
      if (!ms_utf8_is_space(r.rune)) break;
      b += r.width;
    }
  }
  while (at_end && e > b) {
    if (t.ptr[e - 1] < 0x80) {
      if (!ms_ascii_is_space(t.ptr[e - 1])) break;
      e--;
    } else {
      const MsRune r = ms_utf8_decode_last(t.ptr + b, e - b);
      if (!ms_utf8_is_space(r.rune)) break;
      e -= r.width;
    }
  }
  if (b == e)
    *out = ms_string_empty();
  else if (e - b == t.len && !msrt_string_owns(s))
    *out = *s;
  else {
    *out = msrt_string_view_of(msrt_string_between(t, b, e));
    if (msrt_string_is_known_ascii(s)) msrt_string_mark_ascii(out);
  }
}

void msrt_string_trim(const MsString *s, MsString *out) { trim_view(s, true, true, out); }
void msrt_string_trim_start(const MsString *s, MsString *out) { trim_view(s, true, false, out); }
void msrt_string_trim_end(const MsString *s, MsString *out) { trim_view(s, false, true, out); }

static bool is_boundary(MsSpan text, size_t index) { return index == text.len || !ms_utf8_is_continuation(text.ptr[index]); }
/* Bounds are UInt positions passed as int64_t words: a word that reads negative is a UInt past
 * Int's maximum, so it is past the end of any text. */
static size_t clamp_to_text(int64_t off, int64_t len) { return off < 0 || off > len ? (size_t)len : (size_t)off; }

void msrt_string_slice(const MsString *s, int64_t start, int64_t end, MsString *out) {
  const MsSpan text = msrt_text(s);
  const int64_t length = (int64_t)text.len;
  const bool ascii = msrt_string_is_known_ascii(s);
  size_t first = clamp_to_text(start, length);
  size_t last = clamp_to_text(end, length);
  if (!ascii) {
    while (first < last && !is_boundary(text, first)) first++;
    while (last > first && !is_boundary(text, last)) last--;
  }
  if (first >= last)
    *out = ms_string_empty();
  else {
    *out = last - first == text.len ? ms_string_clone(s) : msrt_string_make(msrt_string_between(text, first, last));
    if (ascii) msrt_string_mark_ascii(out);
  }
}

void msrt_string_view(const MsString *s, int64_t start, int64_t end, MsString *out) {
  const MsSpan text = msrt_text(s);
  const int64_t length = (int64_t)text.len;
  const int64_t first = start, last = end;
  const bool ascii = msrt_string_is_known_ascii(s);
  if (first < 0 || last < first || last > length ||
      (!ascii && (!is_boundary(text, (size_t)first) || !is_boundary(text, (size_t)last)))) {
    MsStrBuild msg = ms_strbuild_new();
    ms_strbuild_append_text(&msg, "String.view: bounds ");
    ms_strbuild_append_i64(&msg, start);
    ms_strbuild_append_text(&msg, "..");
    ms_strbuild_append_i64(&msg, end);
    ms_strbuild_append_text(&msg, " are outside the text or inside a scalar");
    ms_fault_post_built(MS_FAULT_KIND_FAULT, &msg);
    return;
  }
  *out =
      last == first ? ms_string_empty() : msrt_string_view_of(msrt_string_between(text, (size_t)first, (size_t)last));
  if (ascii) msrt_string_mark_ascii(out);
}

/* ---- chars, lines, scalars, bytes & quoting ---- */

static inline MsString inline_byte_str(uint8_t byte) {
  return (MsString){.low_bits = byte,
                    .tagged = (UINT64_C(1) << MS_STRING_TAG_SHIFT) | (UINT64_C(1) << MS_STRING_INLINE_SHIFT)};
}

void msrt_string_chars(const MsString *s, MsList *out) {
  static const uint8_t replacement[] = {0xEF, 0xBF, 0xBD};
  const MsSpan text = msrt_text(s);
  MsStringList list = {0};
  ms_string_list_reserve(&list, ms_utf8_count(text.ptr, text.len));
  MsString *items = list.ptr;
  size_t count = 0;
  for (size_t at = 0; at < text.len;) {
    const uint8_t b = text.ptr[at];
    if (b < 0x80) {
      items[count++] = inline_byte_str(b);
      at++;
      continue;
    }
    const MsRune r = ms_utf8_decode(text.ptr + at, text.len - at);
    const bool stray = r.rune == MS_RUNE_ERROR && r.width == 1;
    items[count++] = msrt_string_make(stray ? ms_span_of(replacement, 3) : ms_span_of(text.ptr + at, r.width));
    at += r.width;
  }
  list.len = count;
  *out = *ms_string_list_erased(&list);
}

void msrt_string_scalar_text(const MsString *s, int64_t at, MsString *out) {
  const MsSpan text = msrt_text(s);
  const uint8_t b = text.ptr[at];
  if (b < 0x80) {
    *out = inline_byte_str(b);
    return;
  }
  const MsRune r = ms_utf8_decode(text.ptr + at, text.len - (size_t)at);
  *out = ms_string_from_span(ms_span_of(text.ptr + at, r.width));
}

void msrt_string_lines(const MsString *s, MsList *out) {
  static const uint8_t lf = '\n';
  const MsSpan text = msrt_text(s);
  MsStringList list = {0};
  const size_t lines = text.len == 0 ? 0 : ms_count(text.ptr, text.len, &lf, 1) + (text.ptr[text.len - 1] != '\n');
  ms_string_list_reserve(&list, lines);
  size_t start = 0;
  for (;;) {
    const size_t found = ms_find(text.ptr + start, text.len - start, &lf, 1);
    if (found == SIZE_MAX) break;
    const size_t end = found > 0 && text.ptr[start + found - 1] == '\r' ? start + found - 1 : start + found;
    ms_string_list_push(&list, msrt_string_view_of(msrt_string_between(text, start, end)));
    start += found + 1;
  }
  if (start < text.len) ms_string_list_push(&list, msrt_string_view_of(msrt_string_between(text, start, text.len)));
  *out = *ms_string_list_erased(&list);
}

static bool space_at(MsSpan rest, size_t *width) {
  if (rest.ptr[0] < 0x80) {
    *width = 1;
    return ms_ascii_is_space(rest.ptr[0]);
  }
  const MsRune r = ms_utf8_decode(rest.ptr, rest.len);
  *width = r.width;
  return ms_utf8_is_space(r.rune);
}

void msrt_string_fields(const MsString *s, MsList *out) {
  const MsSpan text = msrt_text(s);
  size_t count = 0;
  bool in_field = false;
  for (size_t at = 0, w = 0; at < text.len; at += w) {
    const bool space = space_at(msrt_string_between(text, at, text.len), &w);
    count += !space && !in_field;
    in_field = !space;
  }
  MsStringList list = {0};
  ms_string_list_reserve(&list, count);
  for (size_t at = 0, w = 0; at < text.len && list.len < count;) {
    while (at < text.len && space_at(msrt_string_between(text, at, text.len), &w)) at += w;
    const size_t start = at;
    while (at < text.len && !space_at(msrt_string_between(text, at, text.len), &w)) at += w;
    ms_string_list_push(&list, msrt_string_view_of(msrt_string_between(text, start, at)));
  }
  *out = *ms_string_list_erased(&list);
}

void msrt_string_to_bytes(const MsString *s, MsList *out) { *out = ms_bytes_from_span(msrt_text(s)); }

void msrt_string_into_bytes(MsString *s, MsList *out) {
  const MsSpan text = msrt_text(s);
  if (text.len == 0 || !msrt_string_owns(s) || ms_string_is_inline(s)) {
    *out = ms_bytes_from_span(text);
    msrt_string_free(s);
  } else {
    *out = (MsList){.ptr = s->owned, .len = text.len, .cap = text.len};
  }
  *s = (MsString){0};
}

void msrt_string_view_bytes(const MsString *s, MsList *out) {
  const MsSpan text = msrt_text(s);
  *out = text.len == 0 ? (MsList){0} : ms_bytes_view(text);
}

int64_t msrt_string_scalar_at(const MsString *s, int64_t offset, uint8_t has_default, int64_t fallback) {
  const MsSpan text = msrt_text(s);
  if (offset >= 0 && (uint64_t)offset < text.len && !ms_utf8_is_continuation(text.ptr[offset])) {
    return (int64_t)ms_utf8_decode(text.ptr + offset, text.len - (size_t)offset).rune;
  }
  if (has_default != 0) return fallback;
  MsStrBuild msg = ms_strbuild_new();
  ms_strbuild_append_text(&msg, "String.scalar_at: offset ");
  ms_strbuild_append_i64(&msg, offset);
  ms_strbuild_append_text(&msg, " does not start a scalar of the ");
  ms_strbuild_append_u64(&msg, text.len);
  ms_strbuild_append_text(&msg, " byte text; pass a default");
  ms_fault_post_built(MS_FAULT_KIND_FAULT, &msg);
  return 0;
}

void msrt_string_quote(const MsString *s, MsString *out) {
  static const char hex[] = "0123456789abcdef";
  const MsSpan text = msrt_text(s);
  MsStrBuild q = ms_strbuild_new();
  ms_strbuild_append_byte(&q, '"');
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    const uint8_t esc = b == '"' ? '"' : b == '\\' ? '\\' : b == '\n' ? 'n' : b == '\t' ? 't' : b == '\r' ? 'r' : 0;
    if (esc != 0) {
      ms_strbuild_append_byte(&q, '\\');
      ms_strbuild_append_byte(&q, esc);
    } else if (b < 0x20 || b == 0x7F) {
      ms_strbuild_append_text(&q, "\\x");
      ms_strbuild_append_byte(&q, (uint8_t)hex[b >> 4u]);
      ms_strbuild_append_byte(&q, (uint8_t)hex[b & 0xFu]);
    } else
      ms_strbuild_append_byte(&q, b);
  }
  ms_strbuild_append_byte(&q, '"');
  if (ms_strbuild_length(&q) > MSRT_STRING_LIMIT) {
    ms_strbuild_free(&q);
    msrt_string_limit_post();
    return;
  }
  *out = ms_strbuild_finish(&q);
}
