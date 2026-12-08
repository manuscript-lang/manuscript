/* runtime/core/string.c: consolidated String construction, join/append, search/query, slice/trim/view,
 * case mapping, quoting, scalar/line/field views, and static UCD view. */
#include "runtime/core/string.h"

#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/chars.h"
#include "base/fmt.h"
#include "base/search.h"
#include "base/strbuild.h"
#include "base/utf8.h"
#include "runtime/core/fault.h"
#include "runtime/core/index_fault.h"
#include "runtime/core/stats.h"

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "ucd.bin assumes a little-endian host");

extern const uint8_t ms_ucd[];
extern const size_t ms_ucd_size;

void msrt_ucd_bytes(MsList *out) { *out = ms_bytes_view(ms_span_of(ms_ucd, ms_ucd_size)); }

/* ---- shared constructors & limit helpers ---- */

static void msrt_string_limit_fault(void) { ms_fault_text(MS_FAULT_KIND_FAULT, "limit exceeded"); }
void msrt_string_limit_post(void) { ms_fault_post_text(MS_FAULT_KIND_FAULT, "limit exceeded"); }

static size_t msrt_string_total(size_t a, size_t b) {
  size_t total = 0;
  if (!ms_size_add(a, b, &total) || total > MSRT_STRING_LIMIT) msrt_string_limit_fault();
  return total;
}

static bool msrt_string_total_post(size_t a, size_t b, size_t *out) {
  if (!ms_size_add(a, b, out) || *out > MSRT_STRING_LIMIT) {
    msrt_string_limit_post();
    return false;
  }
  return true;
}

MsString msrt_string_make(MsSpan text) {
  if (text.len == 0) return ms_string_empty();
  if (text.len > MSRT_STRING_LIMIT) {
    msrt_string_limit_post();
    return ms_string_empty();
  }
  return ms_string_from_span(text);
}

uint8_t *msrt_string_block(size_t length, MsString *out) {
  if (length > MSRT_STRING_LIMIT) msrt_string_limit_fault();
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
  for (size_t i = 0; i < count; i++) {
    if (!msrt_string_total_post(total, parts[i].len, &total)) return ms_string_empty();
  }
  MsString result = ms_string_empty();
  const bool small = total <= MS_STRING_INLINE_MAX;
  uint8_t *cursor = small ? result.inline_bytes : msrt_string_block(total, &result);
  for (size_t i = 0; i < count; i++) {
    if (parts[i].len != 0) __builtin_memcpy(cursor, parts[i].ptr, parts[i].len);
    cursor += parts[i].len;
  }
  if (small) result.tagged |= (uint64_t)total << MS_STRING_INLINE_SHIFT;
  return result;
}

static bool concat_inline(const MsString *a, const MsString *b, MsString *out) {
  const uint64_t text_mask = (UINT64_C(1) << MS_STRING_INLINE_SHIFT) - 1;
  if (!ms_string_is_inline(a) || !ms_string_is_inline(b)) return false;
  const unsigned a_len = (unsigned)(a->tagged >> MS_STRING_INLINE_SHIFT) & 15u;
  const unsigned b_len = (unsigned)(b->tagged >> MS_STRING_INLINE_SHIFT) & 15u;
  if (a_len + b_len > MS_STRING_INLINE_MAX) return false;
  const unsigned __int128 left = a->low_bits | ((unsigned __int128)(a->tagged & text_mask) << 64);
  const unsigned __int128 right = b->low_bits | ((unsigned __int128)(b->tagged & text_mask) << 64);
  const unsigned __int128 joined = left | (right << (8 * a_len));
  out->low_bits = (uint64_t)joined;
  out->tagged = ((uint64_t)(joined >> 64) & text_mask) | ((uint64_t)(a_len + b_len) << MS_STRING_INLINE_SHIFT) |
                (UINT64_C(1) << MS_STRING_TAG_SHIFT);
  return true;
}

void msrt_string_concat(const MsString *a, const MsString *b, MsString *out) {
  if (concat_inline(a, b, out)) return;
  const bool ascii = msrt_string_is_known_ascii(a) && msrt_string_is_known_ascii(b);
  if (ms_string_is_empty(b)) {
    *out = ms_string_clone(a);
  } else if (ms_string_is_empty(a)) {
    *out = ms_string_clone(b);
  } else {
    const MsSpan spans[] = {msrt_text(a), msrt_text(b)};
    *out = msrt_string_join(spans, MS_COUNT_OF(spans));
  }
  if (ascii) msrt_string_mark_ascii(out);
}

#define SPARE_SHIFT 31
#define SPARE_MAX (((UINT64_C(1) << 30) - 1))

static size_t recorded_spare(const MsString *s) { return (size_t)((s->tagged >> SPARE_SHIFT) & SPARE_MAX); }

static MsString with_spare(MsString s, size_t spare) {
  const uint64_t rec = spare > SPARE_MAX ? SPARE_MAX : spare;
  s.tagged = (s.tagged & ~(SPARE_MAX << SPARE_SHIFT)) | (rec << SPARE_SHIFT);
  return s;
}

static bool lies_within(const MsString *s, MsSpan piece) {
  const uintptr_t start = (uintptr_t)s->owned, at = (uintptr_t)piece.ptr;
  return at >= start && at - start <= ms_string_length(s);
}

static MsString append_part(const MsString *a, MsSpan added) {
  const MsString first = *a;
  const size_t length = ms_string_length(&first);
  if (!msrt_string_owns(&first) || lies_within(&first, added)) {
    const MsSpan all[] = {msrt_text(&first), added};
    const MsString res = msrt_string_join(all, 2);
    msrt_string_free(&first);
    return res;
  }
  if (added.len == 0) return first;
  size_t total = 0;
  if (!msrt_string_total_post(length, added.len, &total)) {
    msrt_string_free(&first);
    return ms_string_empty();
  }
  uint8_t *block = first.owned;
  size_t spare = recorded_spare(&first);
  if (spare >= added.len) {
    spare -= added.len;
  } else {
    const size_t cap = total + total / 2;
    block = ms_realloc(block, cap);
    spare = cap - total;
  }
  __builtin_memcpy(block + length, added.ptr, added.len);
  return with_spare((MsString){.owned = block, .tagged = total}, spare);
}

void msrt_string_append(const MsString *a, const MsString *b, MsString *out) {
  if (!msrt_string_owns(a)) { msrt_string_concat(a, b, out); return; }
  const bool ascii = msrt_string_is_known_ascii(a) && msrt_string_is_known_ascii(b);
  *out = append_part(a, msrt_text(b));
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
  const size_t length = ms_string_length(&first), total = msrt_string_total(length, extra);
  if (msrt_string_owns(&first) && recorded_spare(&first) >= extra) {
    frame->text = with_spare((MsString){.owned = first.owned, .tagged = total}, recorded_spare(&first) - extra);
    return first.owned + length;
  }
  uint8_t *block = total > MS_STRING_INLINE_MAX ? ms_alloc(total + total / 2)
                                                : msrt_string_open(total, &frame->text);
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

void msrt_string_reserve(MsString *s, int64_t bytes) {
  if (bytes <= (int64_t)MS_STRING_INLINE_MAX) return;
  const size_t cap_limit = (size_t)1 << 27;
  const size_t wanted = (size_t)bytes > cap_limit ? cap_limit : (size_t)bytes;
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

static void fill_repeated(uint8_t *dst, size_t length, MsSpan pat) {
  if (pat.len == 1) { __builtin_memset(dst, pat.ptr[0], length); return; }
  size_t filled = pat.len < length ? pat.len : length;
  __builtin_memcpy(dst, pat.ptr, filled);
  while (filled < length) {
    const size_t step = filled < length - filled ? filled : length - filled;
    __builtin_memcpy(dst + filled, dst, step);
    filled += step;
  }
}

void msrt_string_repeat(const MsString *s, int64_t count, MsString *out) {
  const MsSpan text = msrt_text(s);
  if (count <= 0 || text.len == 0) { *out = ms_string_empty(); return; }
  if ((uint64_t)count > MSRT_STRING_LIMIT / text.len) { msrt_string_limit_post(); return; }
  const size_t total = text.len * (size_t)count;
  if (text.len == 1 && total <= MS_STRING_INLINE_MAX) {
    const uint64_t bc = UINT64_C(0x0101010101010101) * text.ptr[0];
    const size_t low_len = total < 8 ? total : 8, high_len = total - low_len;
    const uint64_t low_mask = low_len == 8 ? ~UINT64_C(0) : (UINT64_C(1) << (low_len * 8)) - 1;
    out->low_bits = bc & low_mask;
    out->tagged = (bc & ((UINT64_C(1) << (high_len * 8)) - 1)) | ((uint64_t)total << MS_STRING_INLINE_SHIFT) |
                  (UINT64_C(1) << MS_STRING_TAG_SHIFT);
    return;
  }
  uint8_t small[MS_STRING_INLINE_MAX + 1];
  MsString res = ms_string_empty();
  uint8_t *dst = total <= MS_STRING_INLINE_MAX ? small : msrt_string_block_post(total, &res);
  if (dst == NULL) { *out = res; return; }
  fill_repeated(dst, total, text);
  if (total <= MS_STRING_INLINE_MAX) { *out = msrt_string_make(ms_span_of(small, total)); return; }
  if (msrt_string_is_known_ascii(s)) msrt_string_mark_ascii(&res);
  *out = res;
}

void msrt_string_reverse(const MsString *a, MsString *out) {
  const MsSpan text = msrt_text(a);
  const bool ascii = msrt_string_is_known_ascii(a);
  uint8_t small[MS_STRING_INLINE_MAX + 1];
  MsString res = ms_string_empty();
  uint8_t *dst = text.len <= MS_STRING_INLINE_MAX ? small : msrt_string_block_post(text.len, &res);
  if (dst == NULL) { *out = res; return; }
  if (ascii) {
    for (size_t i = 0; i < text.len; i++) dst[i] = text.ptr[text.len - 1 - i];
  } else {
    for (size_t end = text.len; end > 0;) {
      size_t start = end - 1;
      while (start > 0 && end - start < 4 && ms_utf8_is_continuation(text.ptr[start])) start--;
      __builtin_memcpy(dst, text.ptr + start, end - start);
      dst += end - start;
      end = start;
    }
  }
  if (text.len <= MS_STRING_INLINE_MAX) { *out = msrt_string_make(ms_span_of(small, text.len)); return; }
  if (ascii) msrt_string_mark_ascii(&res);
  *out = res;
}

/* ---- queries ---- */

int64_t msrt_string_hash(const MsString *s) { return (int64_t)ms_string_hash(s); }
uint8_t msrt_string_eq(const MsString *a, const MsString *b) { return ms_string_equal(a, b); }
int64_t msrt_string_compare(const MsString *a, const MsString *b) { return ms_string_compare(a, b); }
uint8_t msrt_string_starts_with(const MsString *a, const MsString *v) { return ms_span_starts_with(msrt_text(a), msrt_text(v)); }
uint8_t msrt_string_ends_with(const MsString *a, const MsString *v) { return ms_span_ends_with(msrt_text(a), msrt_text(v)); }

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

uint8_t msrt_string_index_of(const MsString *a, const MsString *v, int64_t *out) {
  const MsSpan t = msrt_text(a), n = msrt_text(v);
  const size_t found = ms_find(t.ptr, t.len, n.ptr, n.len);
  if (found == SIZE_MAX) return 0;
  *out = (int64_t)found;
  return 1;
}

uint8_t msrt_string_last_index_of(const MsString *a, const MsString *v, int64_t *out) {
  const MsSpan t = msrt_text(a), n = msrt_text(v);
  const size_t found = ms_rfind(t.ptr, t.len, n.ptr, n.len);
  if (found == SIZE_MAX) return 0;
  *out = (int64_t)found;
  return 1;
}

/* ---- trim, slice & view ---- */

static void trim_view(const MsString *s, bool at_start, bool at_end, MsString *out) {
  const MsSpan text = msrt_text(s);
  size_t begin = 0, end = text.len;
  while (at_start && begin < end) {
    if (text.ptr[begin] < 0x80) {
      if (!ms_ascii_is_space(text.ptr[begin])) break;
      begin++;
    } else {
      const MsRune r = ms_utf8_decode(text.ptr + begin, end - begin);
      if (!ms_utf8_is_space(r.rune)) break;
      begin += r.width;
    }
  }
  while (at_end && end > begin) {
    if (text.ptr[end - 1] < 0x80) {
      if (!ms_ascii_is_space(text.ptr[end - 1])) break;
      end--;
    } else {
      const MsRune r = ms_utf8_decode_last(text.ptr + begin, end - begin);
      if (!ms_utf8_is_space(r.rune)) break;
      end -= r.width;
    }
  }
  if (begin == end) {
    *out = ms_string_empty();
  } else if (end - begin == text.len && !msrt_string_owns(s)) {
    *out = *s;
  } else {
    *out = msrt_string_view_of(ms_span_of(text.ptr + begin, end - begin));
    if (msrt_string_is_known_ascii(s)) msrt_string_mark_ascii(out);
  }
}

void msrt_string_trim(const MsString *s, MsString *out) { trim_view(s, true, true, out); }
void msrt_string_trim_start(const MsString *s, MsString *out) { trim_view(s, true, false, out); }
void msrt_string_trim_end(const MsString *s, MsString *out) { trim_view(s, false, true, out); }

static bool is_boundary(MsSpan text, size_t index) { return index == text.len || !ms_utf8_is_continuation(text.ptr[index]); }
static int64_t resolve_bound(int64_t b, int64_t len) { return b < 0 ? len + b : b; }
static size_t clamp_to_text(int64_t off, int64_t len) { return off < 0 ? 0 : (size_t)(off > len ? len : off); }

void msrt_string_slice(const MsString *s, int64_t start, int64_t end, MsString *out) {
  const MsSpan text = msrt_text(s);
  const int64_t length = (int64_t)text.len;
  const bool ascii = msrt_string_is_known_ascii(s);
  size_t first = clamp_to_text(resolve_bound(start, length), length);
  size_t last = clamp_to_text(resolve_bound(end, length), length);
  if (!ascii) {
    while (first < last && !is_boundary(text, first)) first++;
    while (last > first && !is_boundary(text, last)) last--;
  }
  if (first >= last) {
    *out = ms_string_empty();
  } else {
    *out = last - first == text.len ? ms_string_clone(s)
                                    : msrt_string_make(ms_span_of(text.ptr + first, last - first));
    if (ascii) msrt_string_mark_ascii(out);
  }
}

void msrt_string_view(const MsString *s, int64_t start, int64_t end, MsString *out) {
  const MsSpan text = msrt_text(s);
  const int64_t length = (int64_t)text.len;
  const int64_t first = resolve_bound(start, length), last = resolve_bound(end, length);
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
  *out = last == first ? ms_string_empty()
                       : msrt_string_view_of(ms_span_of(text.ptr + first, (size_t)(last - first)));
  if (ascii) msrt_string_mark_ascii(out);
}

/* ---- chars, lines, fields, scalars & bytes conversions ---- */

void msrt_string_chars(const MsString *s, MsList *out) {
  static const uint8_t replacement[] = {0xEF, 0xBF, 0xBD};
  const MsSpan text = msrt_text(s);
  MsStringList list = {0};
  ms_string_list_reserve(&list, ms_utf8_count(text.ptr, text.len));
  MsString *items = list.ptr;
  size_t count = 0;
  for (size_t at = 0; at < text.len;) {
    const uint8_t byte = text.ptr[at];
    if (byte < 0x80) {
      items[count++] = (MsString){.low_bits = byte,
                                  .tagged = (UINT64_C(1) << MS_STRING_TAG_SHIFT) | (UINT64_C(1) << MS_STRING_INLINE_SHIFT)};
      at++;
      continue;
    }
    const MsRune r = ms_utf8_decode(text.ptr + at, text.len - at);
    const bool stray = r.rune == MS_RUNE_ERROR && r.width == 1;
    items[count++] = msrt_string_make(stray ? ms_span_of(replacement, sizeof replacement) : ms_span_of(text.ptr + at, r.width));
    at += r.width;
  }
  list.len = count;
  *out = *ms_string_list_erased(&list);
}

void msrt_string_scalar_text(const MsString *s, int64_t at, MsString *out) {
  const MsSpan text = msrt_text(s);
  const uint8_t byte = text.ptr[at];
  if (byte < 0x80) {
    *out = (MsString){.low_bits = byte,
                      .tagged = (UINT64_C(1) << MS_STRING_TAG_SHIFT) | (UINT64_C(1) << MS_STRING_INLINE_SHIFT)};
    return;
  }
  const MsRune r = ms_utf8_decode(text.ptr + at, text.len - (size_t)at);
  *out = ms_string_from_span(ms_span_of(text.ptr + at, r.width));
}

void msrt_string_lines(const MsString *s, MsList *out) {
  static const uint8_t lf = '\n';
  const MsSpan text = msrt_text(s);
  MsStringList list = {0};
  size_t lines = 0;
  for (size_t start = 0;;) {
    const size_t found = ms_find(text.ptr + start, text.len - start, &lf, 1);
    if (found == SIZE_MAX) { lines += start < text.len; break; }
    lines++;
    start += found + 1;
  }
  ms_string_list_reserve(&list, lines);
  size_t start = 0;
  for (;;) {
    const size_t found = ms_find(text.ptr + start, text.len - start, &lf, 1);
    if (found == SIZE_MAX) break;
    const size_t end = start + found > start && text.ptr[start + found - 1] == '\r' ? start + found - 1 : start + found;
    ms_string_list_push(&list, msrt_string_view_of(ms_span_of(text.ptr + start, end - start)));
    start += found + 1;
  }
  if (start < text.len) ms_string_list_push(&list, msrt_string_view_of(ms_span_of(text.ptr + start, text.len - start)));
  *out = *ms_string_list_erased(&list);
}

static bool space_at(MsSpan rest, size_t *width) {
  if (rest.ptr[0] < 0x80) { *width = 1; return ms_ascii_is_space(rest.ptr[0]); }
  const MsRune r = ms_utf8_decode(rest.ptr, rest.len);
  *width = r.width;
  return ms_utf8_is_space(r.rune);
}

void msrt_string_fields(const MsString *s, MsList *out) {
  const MsSpan text = msrt_text(s);
  size_t count = 0;
  bool in_field = false;
  for (size_t at = 0; at < text.len;) {
    size_t w = 0;
    const bool space = space_at(ms_span_of(text.ptr + at, text.len - at), &w);
    count += !space && !in_field;
    in_field = !space;
    at += w;
  }
  MsStringList list = {0};
  ms_string_list_reserve(&list, count);
  for (size_t at = 0, start = 0; at < text.len && list.len < count;) {
    size_t w = 0;
    while (at < text.len && space_at(ms_span_of(text.ptr + at, text.len - at), &w)) at += w;
    start = at;
    while (at < text.len && !space_at(ms_span_of(text.ptr + at, text.len - at), &w)) at += w;
    ms_string_list_push(&list, msrt_string_view_of(ms_span_of(text.ptr + start, at - start)));
  }
  *out = *ms_string_list_erased(&list);
}

void msrt_string_scalar_values(const MsString *s, MsList *out) {
  const MsSpan text = msrt_text(s);
  MsList values = {0};
  ms_list_reserve(&values, sizeof(int64_t), ms_utf8_count(text.ptr, text.len));
  for (size_t at = 0; at < text.len;) {
    const MsRune r = ms_utf8_decode(text.ptr + at, text.len - at);
    const int64_t value = (int64_t)r.rune;
    ms_list_push(&values, sizeof value, &value);
    at += r.width;
  }
  *out = values;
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

/* ---- quoting ---- */

void msrt_string_quote(const MsString *s, MsString *out) {
  static const char digits[] = "0123456789abcdef";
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
      ms_strbuild_append_byte(&q, (uint8_t)digits[b >> 4u]);
      ms_strbuild_append_byte(&q, (uint8_t)digits[b & 0xFu]);
    } else {
      ms_strbuild_append_byte(&q, b);
    }
  }
  ms_strbuild_append_byte(&q, '"');
  if (ms_strbuild_length(&q) > MSRT_STRING_LIMIT) { ms_strbuild_free(&q); msrt_string_limit_post(); return; }
  *out = ms_strbuild_finish(&q);
}

/* ---- case mapping ---- */

enum {
  UCD_MID_BITS = 9, UCD_LEAF_BITS = 4, UCD_OFF_CASE_RECORD = 11532, UCD_OFF_CASE_MID = 77542,
  UCD_OFF_CASE_LEAF = 81702, UCD_OFF_CASE_POOL = 92230, UCD_OFF_CASE_TOP = 94726,
  UCD_CASED = 1, UCD_CASE_IGNORABLE = 2, UCD_CASE_SPECIAL = 1 << 30, SIGMA = 0x3A3u
};

typedef struct MsUcdCase { int32_t lower; int32_t upper; int32_t flags; } MsUcdCase;

static inline uint16_t ucd_u16(size_t off, size_t idx) {
  uint16_t v;
  __builtin_memcpy(&v, ms_ucd + off + idx * sizeof v, sizeof v);
  return v;
}

static inline int32_t ucd_i32(size_t off, size_t idx) {
  int32_t v;
  __builtin_memcpy(&v, ms_ucd + off + idx * sizeof v, sizeof v);
  return v;
}

static inline MsUcdCase ucd_case_of(uint32_t scalar) {
  const uint32_t mb = 1u << (UCD_MID_BITS - UCD_LEAF_BITS);
  const size_t ma = (size_t)ms_ucd[UCD_OFF_CASE_TOP + (scalar >> UCD_MID_BITS)] * mb +
                    ((scalar >> UCD_LEAF_BITS) & (mb - 1u));
  const size_t la = (size_t)ucd_u16(UCD_OFF_CASE_MID, ma) * (1u << UCD_LEAF_BITS) +
                    (scalar & ((1u << UCD_LEAF_BITS) - 1u));
  const size_t idx = (size_t)ucd_u16(UCD_OFF_CASE_LEAF, la);
  return (MsUcdCase){ucd_i32(UCD_OFF_CASE_RECORD, 3u * idx), ucd_i32(UCD_OFF_CASE_RECORD, 3u * idx + 1u),
                     ucd_i32(UCD_OFF_CASE_RECORD, 3u * idx + 2u)};
}

static uint64_t letters_to_flip(uint64_t word, bool to_upper) {
  const uint64_t ones = UINT64_C(0x0101010101010101), high = UINT64_C(0x8080808080808080);
  const uint8_t first = to_upper ? 'a' : 'A', last = to_upper ? 'z' : 'Z';
  return (word + ones * (uint64_t)(0x80 - first)) & ~(word + ones * (uint64_t)(0x80 - last - 1)) & high;
}

static uint64_t flipped_word(uint64_t word, bool to_upper) { return word ^ (letters_to_flip(word, to_upper) >> 2); }

static uint64_t first_word(const uint8_t *p, size_t n) {
  uint64_t w = 0;
  __builtin_memcpy(&w, p, n < 8 ? n : 8);
  return w;
}

static bool has_letter_to_flip(MsSpan text, bool to_upper) {
  if (text.len < 8) return letters_to_flip(first_word(text.ptr, text.len), to_upper) != 0;
  for (size_t at = 0; at + 8 <= text.len; at += 8) {
    if (letters_to_flip(ms_load64(text.ptr + at), to_upper) != 0) return true;
  }
  return letters_to_flip(ms_load64(text.ptr + text.len - 8), to_upper) != 0;
}

static void flip_ascii_into(uint8_t *dst, const uint8_t *src, size_t length, bool to_upper) {
  if (length < 8) {
    const uint64_t w = flipped_word(first_word(src, length), to_upper);
    __builtin_memcpy(dst, &w, length);
    return;
  }
  const uint64_t tail = flipped_word(ms_load64(src + length - 8), to_upper);
  for (size_t at = 0; at + 8 <= length; at += 8) {
    const uint64_t w = flipped_word(ms_load64(src + at), to_upper);
    __builtin_memcpy(dst + at, &w, 8);
  }
  __builtin_memcpy(dst + length - 8, &tail, 8);
}

static bool cased_before(MsSpan text, size_t end) {
  while (end > 0) {
    const MsRune r = ms_utf8_decode_last(text.ptr, end);
    end -= r.width;
    const int32_t f = ucd_case_of(r.rune).flags;
    if ((f & UCD_CASE_IGNORABLE) == 0) return (f & UCD_CASED) != 0;
  }
  return false;
}

static bool cased_after(MsSpan text, size_t start) {
  while (start < text.len) {
    const MsRune r = ms_utf8_decode(text.ptr + start, text.len - start);
    start += r.width;
    const int32_t f = ucd_case_of(r.rune).flags;
    if ((f & UCD_CASE_IGNORABLE) == 0) return (f & UCD_CASED) != 0;
  }
  return false;
}

static MsString map_case(const MsString *s, bool to_upper) {
  const MsSpan text = msrt_text(s);
  if (msrt_string_is_known_ascii(s) || ms_utf8_is_ascii(text.ptr, text.len)) {
    if (!has_letter_to_flip(text, to_upper)) {
      MsString copy = ms_string_clone(s);
      msrt_string_mark_ascii(&copy);
      return copy;
    }
    uint8_t small[MS_STRING_INLINE_MAX + 1];
    MsString res = ms_string_empty();
    uint8_t *dst = text.len <= MS_STRING_INLINE_MAX ? small : msrt_string_block_post(text.len, &res);
    if (dst == NULL) return res;
    flip_ascii_into(dst, text.ptr, text.len, to_upper);
    if (text.len <= MS_STRING_INLINE_MAX) return msrt_string_make(ms_span_of(small, text.len));
    msrt_string_mark_ascii(&res);
    return res;
  }
  MsStrBuild out = ms_strbuild_new();
  for (size_t at = 0; at < text.len;) {
    if (ms_strbuild_length(&out) > MSRT_STRING_LIMIT) {
      ms_strbuild_free(&out); msrt_string_limit_post(); return ms_string_empty();
    }
    const uint8_t b = text.ptr[at];
    if (b < 0x80) { ms_strbuild_append_byte(&out, to_upper ? ms_ascii_to_upper(b) : ms_ascii_to_lower(b)); at++; continue; }
    const MsRune r = ms_utf8_decode_multi(text.ptr + at, text.len - at);
    const MsUcdCase rec = ucd_case_of(r.rune);
    const int32_t field = to_upper ? rec.upper : rec.lower;
    if (!to_upper && r.rune == SIGMA) {
      ms_strbuild_append_utf8(&out, cased_before(text, at) && !cased_after(text, at + 2) ? 0x3C2u : 0x3C3u);
    } else if (field == 0) {
      ms_strbuild_append(&out, ms_span_of(text.ptr + at, r.width));
    } else if (field < UCD_CASE_SPECIAL) {
      ms_strbuild_append_utf8(&out, (uint32_t)((int32_t)r.rune + field));
    } else {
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
    flip_ascii_into(s->owned, text.ptr, text.len, to_upper);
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
