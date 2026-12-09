/* runtime/core/string.c: String construction, queries, split/replace, case mapping, numbers & formatting. */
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
#define SPLIT_FRAME_TEXT_MAX 128
#define SPLIT_FRAME_PIECES 8
#define SPLIT_COUNT_TEXT_MAX 4096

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

static inline MsSpan between(MsSpan t, size_t start, size_t end) { return ms_span_of(t.ptr + start, end - start); }

static inline MsString with_spare(MsString s, size_t spare) {
  const uint64_t rec = spare > SPARE_MAX ? SPARE_MAX : spare;
  s.tagged = (s.tagged & ~(SPARE_MAX << SPARE_SHIFT)) | (rec << SPARE_SHIFT);
  return s;
}

static inline size_t recorded_spare(const MsString *s) { return (size_t)((s->tagged >> SPARE_SHIFT) & SPARE_MAX); }

MsString msrt_string_make(MsSpan text) {
  if (text.len == 0) return ms_string_empty();
  if (text.len > MSRT_STRING_LIMIT) { msrt_string_limit_post(); return ms_string_empty(); }
  return ms_string_from_span(text);
}

uint8_t *msrt_string_block(size_t length, MsString *out) {
  if (length > MSRT_STRING_LIMIT) ms_fault_text(MS_FAULT_KIND_FAULT, "limit exceeded");
  uint8_t *block = ms_alloc(length);
  *out = (MsString){.owned = block, .tagged = length};
  return block;
}

uint8_t *msrt_string_block_post(size_t length, MsString *out) {
  if (length > MSRT_STRING_LIMIT) { msrt_string_limit_post(); *out = ms_string_empty(); return NULL; }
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

static uint8_t *alloc_out_buf(size_t total, uint8_t *small, MsString *res, bool post) {
  *res = ms_string_empty();
  if (total <= MS_STRING_INLINE_MAX) return small;
  return post ? msrt_string_block_post(total, res) : msrt_string_block(total, res);
}

static MsString finish_out_buf(size_t total, const uint8_t *small, MsString res, bool ascii) {
  if (total <= MS_STRING_INLINE_MAX) return msrt_string_make(ms_span_of(small, total));
  if (ascii) msrt_string_mark_ascii(&res);
  return res;
}

void msrt_string_clone(const MsString *s, MsString *out) {
  ms_stats_copy(1, ms_string_span(s).len);
  *out = ms_string_clone(s);
  if (msrt_string_is_known_ascii(s)) msrt_string_mark_ascii(out);
}

void msrt_string_free(const MsString *s) { if (msrt_string_owns(s)) ms_free(s->owned); }

/* ---- concatenation, append & join frames ---- */

MsString msrt_string_join(const MsSpan *parts, size_t count) {
  size_t total = 0;
  for (size_t i = 0; i < count; i++) if (!string_total_post(total, parts[i].len, &total)) return ms_string_empty();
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
  if (ms_string_is_empty(b)) *out = ms_string_clone(a);
  else if (ms_string_is_empty(a)) *out = ms_string_clone(b);
  else { const MsSpan spans[] = {msrt_text(a), msrt_text(b)}; *out = msrt_string_join(spans, 2); }
  if (ascii) msrt_string_mark_ascii(out);
}

static bool lies_within(const MsString *s, MsSpan p) {
  const uintptr_t start = (uintptr_t)s->owned, at = (uintptr_t)p.ptr;
  return at >= start && at - start <= ms_string_length(s);
}

void msrt_string_append(const MsString *a, const MsString *b, MsString *out) {
  if (!msrt_string_owns(a)) { msrt_string_concat(a, b, out); return; }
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
    if (!string_total_post(length, added.len, &total)) { msrt_string_free(&first); *out = ms_string_empty(); return; }
    uint8_t *block = first.owned;
    size_t spare = recorded_spare(&first);
    if (spare >= added.len) spare -= added.len;
    else { const size_t cap = total + total / 2; block = ms_realloc(block, cap); spare = cap - total; }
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
  uint8_t *block = total > MS_STRING_INLINE_MAX ? ms_alloc(total + total / 2)
                                                : msrt_string_open(total, &frame->text);
  if (total > MS_STRING_INLINE_MAX) frame->text = with_spare((MsString){.owned = block, .tagged = total}, total / 2);
  const MsSpan old = msrt_text(&first);
  if (old.len != 0) __builtin_memcpy(block, old.ptr, old.len);
  frame->pending = msrt_string_owns(&first) ? first.owned : NULL;
  return block + length;
}

void msrt_string_close(MsJoinFrame *frame) { if (frame->pending != NULL) ms_free(frame->pending); }
size_t msrt_int_format(int64_t v, uint8_t *buffer) { return ms_fmt_i64_fixed(v, buffer); }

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
  if (count <= 0 || text.len == 0) { *out = ms_string_empty(); return; }
  if ((uint64_t)count > MSRT_STRING_LIMIT / text.len) { msrt_string_limit_post(); *out = ms_string_empty(); return; }
  const size_t total = text.len * (size_t)count;
  uint8_t small[MS_STRING_INLINE_MAX + 1];
  MsString res;
  uint8_t *dst = alloc_out_buf(total, small, &res, true);
  if (dst == NULL) { *out = res; return; }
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
  *out = finish_out_buf(total, small, res, msrt_string_is_known_ascii(s));
}

/* ---- queries, trim, slice & view ---- */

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

static uint8_t find_index(const MsString *a, const MsString *v, bool reverse, int64_t *out) {
  const MsSpan t = msrt_text(a), n = msrt_text(v);
  const size_t hit = reverse ? ms_rfind(t.ptr, t.len, n.ptr, n.len) : ms_find(t.ptr, t.len, n.ptr, n.len);
  if (hit == SIZE_MAX) return 0;
  *out = (int64_t)hit;
  return 1;
}

uint8_t msrt_string_index_of(const MsString *a, const MsString *v, int64_t *out) { return find_index(a, v, false, out); }
uint8_t msrt_string_last_index_of(const MsString *a, const MsString *v, int64_t *out) { return find_index(a, v, true, out); }

static void trim_view(const MsString *s, bool at_start, bool at_end, MsString *out) {
  const MsSpan t = msrt_text(s);
  size_t b = 0, e = t.len;
  while (at_start && b < e) {
    if (t.ptr[b] < 0x80) { if (!ms_ascii_is_space(t.ptr[b])) break; b++; }
    else { const MsRune r = ms_utf8_decode(t.ptr + b, e - b); if (!ms_utf8_is_space(r.rune)) break; b += r.width; }
  }
  while (at_end && e > b) {
    if (t.ptr[e - 1] < 0x80) { if (!ms_ascii_is_space(t.ptr[e - 1])) break; e--; }
    else { const MsRune r = ms_utf8_decode_last(t.ptr + b, e - b); if (!ms_utf8_is_space(r.rune)) break; e -= r.width; }
  }
  if (b == e) *out = ms_string_empty();
  else if (e - b == t.len && !msrt_string_owns(s)) *out = *s;
  else { *out = msrt_string_view_of(between(t, b, e)); if (msrt_string_is_known_ascii(s)) msrt_string_mark_ascii(out); }
}

void msrt_string_trim(const MsString *s, MsString *out) { trim_view(s, true, true, out); }
void msrt_string_trim_start(const MsString *s, MsString *out) { trim_view(s, true, false, out); }
void msrt_string_trim_end(const MsString *s, MsString *out) { trim_view(s, false, true, out); }

static bool is_boundary(MsSpan text, size_t idx) { return idx == text.len || !ms_utf8_is_continuation(text.ptr[idx]); }
static int64_t resolve_bound(int64_t b, int64_t len) { return b < 0 ? len + b : b; }
static size_t clamp_to(int64_t off, int64_t len) { return off < 0 ? 0 : (size_t)(off > len ? len : off); }

void msrt_string_slice(const MsString *s, int64_t start, int64_t end, MsString *out) {
  const MsSpan text = msrt_text(s);
  const int64_t length = (int64_t)text.len;
  const bool ascii = msrt_string_is_known_ascii(s);
  size_t first = clamp_to(resolve_bound(start, length), length), last = clamp_to(resolve_bound(end, length), length);
  if (!ascii) {
    while (first < last && !is_boundary(text, first)) first++;
    while (last > first && !is_boundary(text, last)) last--;
  }
  if (first >= last) *out = ms_string_empty();
  else {
    *out = last - first == text.len ? ms_string_clone(s) : msrt_string_make(between(text, first, last));
    if (ascii) msrt_string_mark_ascii(out);
  }
}

void msrt_string_view(const MsString *s, int64_t start, int64_t end, MsString *out) {
  const MsSpan text = msrt_text(s);
  const int64_t length = (int64_t)text.len, first = resolve_bound(start, length), last = resolve_bound(end, length);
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
  *out = last == first ? ms_string_empty() : msrt_string_view_of(between(text, (size_t)first, (size_t)last));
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
    if (b < 0x80) { items[count++] = inline_byte_str(b); at++; continue; }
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
  if (b < 0x80) { *out = inline_byte_str(b); return; }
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
    ms_string_list_push(&list, msrt_string_view_of(between(text, start, end)));
    start += found + 1;
  }
  if (start < text.len) ms_string_list_push(&list, msrt_string_view_of(between(text, start, text.len)));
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
  for (size_t at = 0, w = 0; at < text.len; at += w) {
    const bool space = space_at(between(text, at, text.len), &w);
    count += !space && !in_field;
    in_field = !space;
  }
  MsStringList list = {0};
  ms_string_list_reserve(&list, count);
  for (size_t at = 0, w = 0; at < text.len && list.len < count;) {
    while (at < text.len && space_at(between(text, at, text.len), &w)) at += w;
    const size_t start = at;
    while (at < text.len && !space_at(between(text, at, text.len), &w)) at += w;
    ms_string_list_push(&list, msrt_string_view_of(between(text, start, at)));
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
    if (esc != 0) { ms_strbuild_append_byte(&q, '\\'); ms_strbuild_append_byte(&q, esc); }
    else if (b < 0x20 || b == 0x7F) {
      ms_strbuild_append_text(&q, "\\x");
      ms_strbuild_append_byte(&q, (uint8_t)hex[b >> 4u]);
      ms_strbuild_append_byte(&q, (uint8_t)hex[b & 0xFu]);
    } else ms_strbuild_append_byte(&q, b);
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

typedef struct { int32_t lower, upper, flags; } UcdCase;

static inline uint16_t ucd_u16(size_t off, size_t idx) {
  uint16_t v; __builtin_memcpy(&v, ms_ucd + off + idx * 2, 2); return v;
}

static inline int32_t ucd_i32(size_t off, size_t idx) {
  int32_t v; __builtin_memcpy(&v, ms_ucd + off + idx * 4, 4); return v;
}

static inline UcdCase ucd_case_of(uint32_t scalar) {
  const uint32_t mb = 1u << (UCD_MID_BITS - UCD_LEAF_BITS);
  const size_t ma = (size_t)ms_ucd[UCD_OFF_CASE_TOP + (scalar >> UCD_MID_BITS)] * mb +
                    ((scalar >> UCD_LEAF_BITS) & (mb - 1u));
  const size_t la = (size_t)ucd_u16(UCD_OFF_CASE_MID, ma) * (1u << UCD_LEAF_BITS) +
                    (scalar & ((1u << UCD_LEAF_BITS) - 1u));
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
  uint64_t w = 0; __builtin_memcpy(&w, p, n < 8 ? n : 8); return w;
}

static bool has_flip(MsSpan text, bool to_upper) {
  if (text.len < 8) return flip_mask(head_word(text.ptr, text.len), to_upper) != 0;
  for (size_t at = 0; at + 8 <= text.len; at += 8) {
    if (flip_mask(ms_load64(text.ptr + at), to_upper) != 0) return true;
  }
  return flip_mask(ms_load64(text.ptr + text.len - 8), to_upper) != 0;
}

static void flip_ascii(uint8_t *dst, const uint8_t *src, size_t len, bool to_upper) {
  if (len < 8) { const uint64_t w = flipped_word(head_word(src, len), to_upper); __builtin_memcpy(dst, &w, len); return; }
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
    if (!has_flip(text, to_upper)) { MsString c = ms_string_clone(s); msrt_string_mark_ascii(&c); return c; }
    uint8_t small[MS_STRING_INLINE_MAX + 1];
    MsString res;
    uint8_t *dst = alloc_out_buf(text.len, small, &res, true);
    if (dst == NULL) return res;
    flip_ascii(dst, text.ptr, text.len, to_upper);
    return finish_out_buf(text.len, small, res, true);
  }
  MsStrBuild out = ms_strbuild_new();
  for (size_t at = 0; at < text.len;) {
    if (ms_strbuild_length(&out) > MSRT_STRING_LIMIT) { ms_strbuild_free(&out); msrt_string_limit_post(); return ms_string_empty(); }
    const uint8_t b = text.ptr[at];
    if (b < 0x80) { ms_strbuild_append_byte(&out, to_upper ? ms_ascii_to_upper(b) : ms_ascii_to_lower(b)); at++; continue; }
    const MsRune r = ms_utf8_decode_multi(text.ptr + at, text.len - at);
    const UcdCase rec = ucd_case_of(r.rune);
    const int32_t field = to_upper ? rec.upper : rec.lower;
    if (!to_upper && r.rune == SIGMA) {
      ms_strbuild_append_utf8(&out, scan_cased(text, at, false) && !scan_cased(text, at + 2, true) ? 0x3C2u : 0x3C3u);
    } else if (field == 0) ms_strbuild_append(&out, ms_span_of(text.ptr + at, r.width));
    else if (field < UCD_CASE_SPECIAL) ms_strbuild_append_utf8(&out, (uint32_t)((int32_t)r.rune + field));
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

/* ---- split & replace ---- */

static MS_ALWAYS_INLINE MsString make_piece(MsSpan bytes) {
  return bytes.len <= MS_STRING_INLINE_MAX ? ms_string_make_inline(bytes) : ms_string_view(bytes);
}

static MS_ALWAYS_INLINE uint64_t byte_mask_8(const uint8_t *p, uint64_t pat) {
  const uint64_t low7 = UINT64_C(0x7f7f7f7f7f7f7f7f), x = ms_load64(p) ^ pat;
  return ~(((x & low7) + low7) | x | low7);
}

typedef struct { MsString *buf; size_t cap, len; MsStringList *list; } SplitSink;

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
      if (text.ptr[i] == sep) { if (!emit_piece(sink, between(text, start, i))) return false; start = i + 1; }
    }
  } else {
    const uint64_t pat = UINT64_C(0x0101010101010101) * sep;
    size_t at = 0;
    for (; at + 8 <= text.len; at += 8) {
      for (uint64_t m = byte_mask_8(text.ptr + at, pat); m != 0; m &= m - 1) {
        const size_t end = at + (size_t)__builtin_ctzll(m) / 8;
        if (!emit_piece(sink, between(text, start, end))) return false;
        start = end + 1;
      }
    }
    if (at < text.len) {
      const size_t tail = text.len - 8;
      for (uint64_t m = byte_mask_8(text.ptr + tail, pat) & (~UINT64_C(0) << ((8 - (text.len - at)) * 8));
           m != 0; m &= m - 1) {
        const size_t end = tail + (size_t)__builtin_ctzll(m) / 8;
        if (!emit_piece(sink, between(text, start, end))) return false;
        start = end + 1;
      }
    }
  }
  return emit_piece(sink, between(text, start, text.len));
}

void msrt_string_split(const MsString *s, const MsString *sep, MsList *out) {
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
    SplitSink sink = {.list = &list};
    (void)split_byte(text, sb, &sink);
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
    if (text.len == 0) { msrt_post_index(0, 0); *out = make_piece(between(text, 0, 0)); return; }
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
  if (separator.len == 0) end = rest.len == 0 ? 0 : ms_utf8_decode(rest.ptr, rest.len).width;
  else {
    const MsNeedle needle = separator.len == 1 ? (MsNeedle){.pattern = separator} : ms_needle_for(separator, text.len);
    const size_t hit = ms_needle_find(&needle, rest);
    if (hit != SIZE_MAX) end = hit;
  }
  *out = make_piece(between(rest, 0, end));
}

static MS_ALWAYS_INLINE uint8_t *write_bytes(uint8_t *dst, MsSpan src) {
  const size_t n = src.len;
  if (n > 16) __builtin_memcpy(dst, src.ptr, n);
  else if (n >= 8) { __builtin_memcpy(dst, src.ptr, 8); __builtin_memcpy(dst + n - 8, src.ptr + n - 8, 8); }
  else if (n >= 4) { __builtin_memcpy(dst, src.ptr, 4); __builtin_memcpy(dst + n - 4, src.ptr + n - 4, 4); }
  else if (n >= 2) { __builtin_memcpy(dst, src.ptr, 2); dst[n - 1] = src.ptr[n - 1]; }
  else if (n == 1) dst[0] = src.ptr[0];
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
      if (before == SIZE_MAX) { *out = ms_string_clone(s); return; }
      uint8_t *const block = ms_alloc(text.len), *dst = block;
      while (before != SIZE_MAX) {
        dst = write_bytes(dst, ms_span_of(text.ptr + read, before));
        dst = write_bytes(dst, rep);
        read += before + needle.pattern.len;
        before = text.len - read >= needle.pattern.len ? ms_needle_find(&needle, between(text, read, text.len)) : SIZE_MAX;
      }
      dst = write_bytes(dst, between(text, read, text.len));
      const size_t len = (size_t)(dst - block);
      *out = msrt_string_from_block(len > text.len - (text.len >> 2) || len <= MS_STRING_INLINE_MAX ? block : ms_realloc(block, len), len);
      return;
    }
    for (size_t read = 0; text.len - read >= old_text.len;) {
      const size_t hit = ms_needle_find(&needle, between(text, read, text.len));
      if (hit == SIZE_MAX) break;
      matches++; read += hit + old_text.len;
    }
  }
  size_t added = 0, removed = 0, grown = 0, total = 0;
  if (!ms_size_mul(matches, rep.len, &added) || !ms_size_mul(matches, old_text.len, &removed) ||
      !ms_size_add(text.len, added, &grown) || !ms_size_sub(grown, removed, &total) || total > MSRT_STRING_LIMIT) {
    msrt_string_limit_post(); *out = ms_string_empty(); return;
  }
  if (matches == 0) { *out = ms_string_clone(s); return; }
  uint8_t small[MS_STRING_INLINE_MAX + 1];
  MsString res;
  uint8_t *dst = alloc_out_buf(total, small, &res, true);
  if (dst == NULL) { *out = res; return; }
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
  *out = finish_out_buf(total, small, res, false);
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
  if (neg || d.ptr[0] == '+') { d.ptr++; d.len--; if (d.len == 0) return 0; }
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
      if (c > 9 || __builtin_mul_overflow(mag, 10, &mag) || __builtin_add_overflow(mag, c, &mag) || mag > limit) return 0;
    }
  }
  *out = neg ? (int64_t)(UINT64_C(0) - mag) : (int64_t)mag;
  return 1;
}

uint8_t msrt_numbers_parse_float(const MsString *text, double *out) {
  switch (ms_parse_float(msrt_text(text), out)) {
  case MS_PARSE_FLOAT_OK: return MS_STATUS_OK;
  case MS_PARSE_FLOAT_INVALID: return MS_STATUS_INVALID_DATA;
  case MS_PARSE_FLOAT_OUT_OF_RANGE: return MS_STATUS_OUT_OF_RANGE;
  }
  return MS_STATUS_INVALID_DATA;
}

uint8_t msrt_string_parse_float(const MsString *s, double *out) { return msrt_numbers_parse_float(s, out) == MS_STATUS_OK; }

static void put_ascii(bool fitted, const uint8_t *buf, size_t len, MsString *out) {
  if (!fitted) { ms_fault_post_text(MS_FAULT_KIND_FAULT, "to_string: the text does not fit its buffer"); return; }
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
  uint8_t buf[MS_FMT_FLOAT_CAPACITY]; size_t len = 0;
  put_ascii(ms_fmt_float(v, buf, sizeof buf, &len), buf, len, out);
}

void msrt_float32_to_string(double v, MsString *out) {
  uint8_t buf[MS_FMT_FLOAT_CAPACITY]; size_t len = 0;
  put_ascii(ms_fmt_float32(v, buf, sizeof buf, &len), buf, len, out);
}

void msrt_bool_to_string(uint8_t v, MsString *out) {
  *out = msrt_string_make(ms_span_of_text(v != 0 ? "true" : "false"));
}

static void precision_out(double v, uint8_t format, int64_t digits, int64_t minimum, const char *name, MsString *out) {
  MsStrBuild msg = ms_strbuild_new();
  if (digits < minimum || digits > 100) {
    ms_strbuild_append_text(&msg, name);
    ms_strbuild_append_text(&msg, ": digits must be at least ");
    ms_strbuild_append_i64(&msg, minimum);
    ms_strbuild_append_text(&msg, " and at most 100, found ");
    ms_strbuild_append_i64(&msg, digits);
    ms_fault_post_built(MS_FAULT_KIND_FAULT, &msg);
    return;
  }
  uint8_t buf[MS_FMT_PRECISION_CAPACITY];
  size_t len = 0;
  if (!ms_fmt_float_precision(v, format, digits, buf, sizeof buf, &len)) {
    ms_strbuild_append_text(&msg, name);
    ms_strbuild_append_text(&msg, ": formatting buffer too small");
    ms_fault_post_built(MS_FAULT_KIND_FAULT, &msg);
    return;
  }
  *out = msrt_string_make(ms_span_of(buf, len));
}

void msrt_float_to_precision(double v, int64_t digits, MsString *out) { precision_out(v, 'g', digits, 1, "to_precision", out); }
void msrt_float_to_exponential(double v, int64_t digits, MsString *out) { precision_out(v, 'e', digits, 0, "to_exponential", out); }
void msrt_float_to_fixed(double v, int64_t digits, MsString *out) { precision_out(v, 'f', digits, 0, "to_fixed", out); }
