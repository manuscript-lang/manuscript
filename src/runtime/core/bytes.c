/* runtime/core/bytes.c: Bytes and BytesBuilder natives and UTF-8 decoding. */
#include "runtime/core/bytes.h"

#include "base/alloc.h"
#include "base/index.h"
#include "base/search.h"
#include "base/strbuild.h"
#include "base/utf8.h"
#include "runtime/core/fault.h"
#include "runtime/core/list.h"
#include "runtime/core/string.h"

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__,
               "msrt_bytes_read_word assumes a little-endian host");

static const MsBytes empty_bytes = {0};

static void post_bytes_overflow(void) { ms_fault_post_text(MS_FAULT_KIND_OVERFLOW, "bytes size overflow"); }

static bool check_byte(const char *what, int64_t value) {
  if (value >= 0 && value <= UINT8_MAX) return true;
  MsStrBuild message = ms_strbuild_new();
  ms_strbuild_append_text(&message, what);
  ms_strbuild_append_text(&message, ": value must be between 0 and 255, found ");
  ms_strbuild_append_i64(&message, value);
  ms_fault_post_built(MS_FAULT_KIND_FAULT, &message);
  return false;
}

void msrt_bytes_copy(const MsBytes *b, MsBytes *out) { *out = ms_bytes_from_span(ms_bytes_span(b)); }
const uint8_t *msrt_bytes_data(const MsBytes *b) { return b->ptr; }

uint8_t msrt_bytes_index_of_byte(const MsBytes *b, int64_t value, int64_t start, int64_t *out) {
  const size_t from = start > 0 ? (size_t)start : 0;
  if (value < 0 || value > UINT8_MAX || from >= b->len) return 0;
  const uint8_t *hit = __builtin_memchr(b->ptr + from, (int)value, b->len - from);
  if (hit == NULL) return 0;
  *out = (int64_t)(hit - b->ptr);
  return 1;
}

int64_t msrt_bytes_find(const MsBytes *b, const MsBytes *v) {
  const size_t at = ms_find(b->ptr, b->len, v->ptr, v->len);
  return at == SIZE_MAX ? -1 : (int64_t)at;
}

int64_t msrt_bytes_rfind(const MsBytes *b, const MsBytes *v) {
  const size_t at = ms_rfind(b->ptr, b->len, v->ptr, v->len);
  return at == SIZE_MAX ? -1 : (int64_t)at;
}

static inline void view_of(const MsBytes *b, int64_t start, int64_t end, MsBytes *out) {
  size_t from = 0, to = 0;
  if (!ms_resolve_bounds(b->len, start, end, &from, &to)) {
    MsStrBuild message = ms_strbuild_new();
    ms_strbuild_append_text(&message, "Bytes.view: bounds ");
    ms_strbuild_append_i64(&message, start);
    ms_strbuild_append_text(&message, "..");
    ms_strbuild_append_i64(&message, end);
    ms_strbuild_append_text(&message, " are outside a length of ");
    ms_strbuild_append_i64(&message, (int64_t)b->len);
    ms_fault_post_built(MS_FAULT_KIND_FAULT, &message);
    return;
  }
  *out = from == to ? empty_bytes : ms_bytes_view(ms_span_of(b->ptr + from, to - from));
}

void msrt_bytes_view(const MsBytes *b, int64_t start, int64_t end, MsBytes *out) { view_of(b, start, end, out); }

/* `BytesBuilder.view(start, end)`: the same borrow of the appended bytes. */
void msrt_bytesbuilder_view(const MsBytes *b, int64_t start, int64_t end, MsBytes *out) { view_of(b, start, end, out); }

void msrt_bytesbuilder_clear(MsBytes *b) { b->len = 0; }

void msrt_bytesbuilder_reserve(MsBytes *b, int64_t extra) {
  if (extra > 0) ms_list_reserve(b, 1, (size_t)extra);
}

void msrt_bytesbuilder_set(MsBytes *b, int64_t index, int64_t value) {
  size_t position = 0;
  if (!ms_resolve_index(b->len, index, &position)) {
    msrt_post_collection_index("BytesBuilder.set", (int64_t)b->len, index);
    return;
  }
  if (!check_byte("BytesBuilder.set", value)) return;
  b->ptr[position] = (uint8_t)value;
}

void msrt_bytes_concat(const MsBytes *a, const MsBytes *b, MsBytes *out) {
  size_t total = 0;
  if (!ms_size_add(a->len, b->len, &total)) { post_bytes_overflow(); return; }
  if (total == 0) { *out = empty_bytes; return; }
  uint8_t *buffer = ms_alloc(total);
  if (a->len != 0) __builtin_memcpy(buffer, a->ptr, a->len);
  if (b->len != 0) __builtin_memcpy(buffer + a->len, b->ptr, b->len);
  *out = (MsBytes){.ptr = buffer, .len = total, .cap = total};
}

void msrt_bytes_concat_grow(MsBytes *a, const MsBytes *b, MsBytes *out) {
  if (b->len == 0) {
    *out = (a->cap != 0 || a->len == 0) ? *a : ms_bytes_from_span(ms_bytes_span(a));
    return;
  }
  size_t total = 0;
  if (!ms_size_add(a->len, b->len, &total)) { post_bytes_overflow(); return; }
  const bool inside = a->cap != 0 && b->ptr >= a->ptr && b->ptr < a->ptr + a->cap;
  MsBytes held = {0};
  const MsBytes *piece = b;
  if (inside) { held = ms_bytes_from_span(ms_bytes_span(b)); piece = &held; }
  __builtin_memcpy(ms_list_extend_grow(a, 1, piece->len), piece->ptr, piece->len);
  if (inside) ms_bytes_free(&held);
  *out = *a;
}

void msrt_bytes_from_ints(const MsList *values, MsBytes *out) {
  if (values->len == 0) { *out = empty_bytes; return; }
  uint8_t *narrowed = ms_alloc(values->len);
  for (size_t at = 0; at < values->len; at++) {
    int64_t element;
    __builtin_memcpy(&element, values->ptr + at * sizeof element, sizeof element);
    narrowed[at] = (uint8_t)element;
  }
  *out = (MsBytes){.ptr = narrowed, .len = values->len, .cap = values->len};
}

void msrt_bytesbuilder_append(MsBytes *b, uint8_t value) {
  ms_list_push(b, 1, &value);
}

void msrt_bytesbuilder_append_bytes(MsBytes *b, const MsBytes *values) {
  if (values->len != 0) __builtin_memcpy(ms_list_extend(b, 1, values->len), values->ptr, values->len);
}

void msrt_bytes_builder_with_capacity(int64_t capacity, MsBytes *out) {
  *out = empty_bytes;
  if (capacity > 0) ms_list_reserve(out, 1, (size_t)capacity);
}

uint8_t msrt_bytes_read_word(const MsBytes *b, int64_t at, int64_t width, uint8_t little, int64_t *out) {
  if (at < 0 || (uint64_t)at > b->len || (width != 1 && width != 2 && width != 4 && width != 8)) {
    return MS_STATUS_OUT_OF_RANGE;
  }
  const size_t start = (size_t)at, count = (size_t)width;
  if (b->len - start < count) return MS_STATUS_OUT_OF_RANGE;
  uint64_t raw = 0;
  __builtin_memcpy(&raw, b->ptr + start, count);
  if (little == 0 && count != 1) raw = __builtin_bswap64(raw) >> (64 - 8 * count);
  *out = (int64_t)raw;
  return MS_STATUS_OK;
}

void msrt_bytes_from_ptr(const uint8_t *src, int64_t len, MsBytes *out) {
  if (len <= 0 || src == NULL) { *out = empty_bytes; return; }
  const size_t size = (size_t)len;
  uint8_t *buffer = ms_alloc(size);
  __builtin_memcpy(buffer, src, size);
  *out = (MsBytes){.ptr = buffer, .len = size, .cap = size};
}

uint8_t msrt_bytes_decode_utf8(const MsBytes *b, MsString *out) {
  if (!ms_utf8_is_valid(b->ptr, b->len)) return 0;
  *out = msrt_string_make(ms_bytes_span(b));
  return 1;
}

uint8_t msrt_bytes_decode_utf8_take(MsBytes *b, MsString *out) {
  if (!ms_utf8_is_valid(b->ptr, b->len)) { ms_bytes_free(b); return 0; }
  if (b->cap == 0 || b->len <= MS_STRING_INLINE_MAX) {
    *out = msrt_string_make(ms_bytes_span(b));
    ms_bytes_free(b);
    return 1;
  }
  *out = msrt_string_from_block(b->ptr, b->len);
  *b = empty_bytes;
  return 1;
}

uint8_t msrt_bytes_decode_utf8_range(const MsBytes *b, int64_t start, int64_t end, MsString *out) {
  if (start < 0 || end < start || (uint64_t)end > b->len) {
    MsStrBuild message = ms_strbuild_new();
    ms_strbuild_append_text(&message, "Bytes.decode_utf8_range: bounds ");
    ms_strbuild_append_i64(&message, start);
    ms_strbuild_append_text(&message, "..");
    ms_strbuild_append_i64(&message, end);
    ms_strbuild_append_text(&message, " are outside 0..");
    ms_strbuild_append_i64(&message, (int64_t)b->len);
    ms_fault_post_built(MS_FAULT_KIND_FAULT, &message);
    return 0;
  }
  const MsSpan part = ms_span_of(b->ptr + start, (size_t)(end - start));
  if (!ms_utf8_is_valid(part.ptr, part.len)) return 0;
  *out = msrt_string_make(part);
  return 1;
}

void msrt_bytesbuilder_build(MsBytes *b, MsBytes *out) {
  *out = *b;
  *b = empty_bytes;
}

void msrt_bytesbuilder_drain(MsBytes *b, MsBytes *out) { msrt_bytesbuilder_build(b, out); }

/* `BytesBuilder.drain_string()`: the appended bytes as text, taken like `Bytes.into_string`. */
uint8_t msrt_bytesbuilder_drain_string(MsBytes *b, MsString *out) { return msrt_bytes_decode_utf8_take(b, out); }
