/* What the @std/data/json natives share: a growable output buffer, the parse event interface between the
 * scanner and the two things that consume it (the document of json_doc.c and the tree builder of
 * json_tree.c), and the writer that json_tree.c walks into. */
#ifndef MS_RUNTIME_STD_JSON_INTERNAL_H
#define MS_RUNTIME_STD_JSON_INTERNAL_H

#include <stdbool.h>
#include <string.h>

#include "base/alloc.h"
#include "runtime/core/obj.h"
#include "runtime/std/json.h"
#include "base/string.h"
#include "base/list.h"
#include "base/safe.h"

/* The deepest container nesting a parse accepts or a write produces, and the widest indent a write honors. */
enum { JSON_DEPTH_CEILING = 100000, JSON_INDENT_CEILING = 10, JSON_INLINE_LEVELS = 32 };

/* What the scanner's inner steps answer besides a status: another value follows. */
enum { JSON_MORE = 255 };

/* ---- output buffer ---- */

/* Bytes under a size limit. */
typedef struct JsonBuffer {
  MsList bytes; /* owned; empty until the first append */
  size_t limit; /* the most bytes `bytes.len` may reach */
} JsonBuffer;

/* Each returns false, changing nothing, when the bytes would pass the limit. */
MS_NODISCARD bool json_buffer_append(JsonBuffer *buffer, MsSpan bytes);
MS_NODISCARD bool json_buffer_push(JsonBuffer *buffer, uint8_t byte);
MS_NODISCARD bool json_buffer_fill(JsonBuffer *buffer, uint8_t byte, size_t count);
void json_buffer_free(JsonBuffer *buffer);
typedef uint8_t JsonByteVec __attribute__((vector_size(16)));
typedef uint8_t JsonByteVecLoad __attribute__((vector_size(16), aligned(1), may_alias));

/* The first index at or after `from` of a quote, a backslash or a control character; false when there is none. */
static inline MS_ALWAYS_INLINE bool json_find_special(MsSpan text, size_t from, size_t *at) {
  const uint8_t *const p = text.ptr;
  const size_t n = text.len;
  size_t i = from;
  if (n - i >= 16) {
    const JsonByteVec zero = {0};
    const JsonByteVec v_ctrl = zero + (uint8_t)0x20;
    const JsonByteVec v_quote = zero + (uint8_t)'"';
    const JsonByteVec v_bs = zero + (uint8_t)'\\';
    for (; i + 16 <= n; i += 16) {
      const JsonByteVec v = *(const JsonByteVecLoad *)(p + i);
      const JsonByteVec hit = (v < v_ctrl) | (v == v_quote) | (v == v_bs);
      uint64_t halves[2];
      __builtin_memcpy(halves, &hit, 16);
      if ((halves[0] | halves[1]) != 0) {
        *at = halves[0] != 0 ? i + (size_t)__builtin_ctzll(halves[0]) / 8
                             : i + 8 + (size_t)__builtin_ctzll(halves[1]) / 8;
        return true;
      }
    }
  }
  const uint64_t lo = UINT64_C(0x0101010101010101);
  const uint64_t hi = UINT64_C(0x8080808080808080);
  if (i + 8 <= n) {
    const uint64_t word = ms_load64(p + i);
    const uint64_t control = (word - lo * 0x20) & ~word & hi;
    const uint64_t q = word ^ (lo * '"');
    const uint64_t bs = word ^ (lo * '\\');
    const uint64_t hit = control | ((q - lo) & ~q & hi) | ((bs - lo) & ~bs & hi);
    if (hit != 0) {
      *at = i + (size_t)__builtin_ctzll(hit) / 8;
      return true;
    }
    i += 8;
  }
  for (; i < n; i++) {
    const uint8_t c = p[i];
    if (c < 0x20 || c == '"' || c == '\\') {
      *at = i;
      return true;
    }
  }
  return false;
}

/* ---- parse events ---- */

/* The text of a string, key or number: borrowed from the scanner, valid until the sink returns. A string
 * without escapes is a span of the source (`source_offset` says where); a decoded one is scratch
 * (`source_offset` is JSON_DECODED). */
#define JSON_DECODED ((size_t)SIZE_MAX)
typedef struct JsonText {
  MsSpan bytes;
  size_t source_offset;
} JsonText;

/* What the scanner reports, in document order. Each function returns MS_STATUS_OK, MS_STATUS_LIMIT_EXCEEDED,
 * or (from `close`) MS_STATUS_INVALID_DATA for an object with a repeated key. */
typedef struct JsonSinkOps {
  uint8_t (*null)(void *sink);
  uint8_t (*boolean)(void *sink, bool value);
  uint8_t (*number)(void *sink, JsonText text);
  uint8_t (*string)(void *sink, JsonText text);
  uint8_t (*key)(void *sink, JsonText text);
  uint8_t (*open)(void *sink, bool is_array);
  uint8_t (*close)(void *sink, bool is_array);
} JsonSinkOps;

/* The limits of one parse; the byte budget was checked by json_limits. */
typedef struct JsonLimits {
  size_t max_depth;
  size_t max_values;
} JsonLimits;

/* Where a failed scan stopped: the byte offset, and whether it stopped at a repeated object key. */
typedef struct JsonStop {
  size_t at;
  bool duplicate;
} JsonStop;

/* Reads the optional budgets (`has_*`, value) of a parse into limits for text of `length` bytes.
 * MS_STATUS_INVALID_INPUT for a negative one, MS_STATUS_LIMIT_EXCEEDED for text over its byte budget or too
 * long for a string value. */
MS_NODISCARD uint8_t json_limits(size_t length, uint8_t has_max_bytes, int64_t max_bytes,
                                 uint8_t has_max_depth, int64_t max_depth, uint8_t has_max_values,
                                 int64_t max_values, JsonLimits *out);

/* Scans exactly one value of `text` into `ops`. MS_STATUS_OK, MS_STATUS_INVALID_DATA for a syntax error
 * (`stop` says where, and whether it was a repeated key) or MS_STATUS_LIMIT_EXCEEDED. */
MS_NODISCARD uint8_t json_scan(MsSpan text, JsonLimits limits, const JsonSinkOps *ops, void *sink,
                               JsonStop *stop);

/* `line L, column C: <reason>` for a syntax error, as an owned string. */
void json_explain(MsSpan text, JsonStop stop, MsString *out);

/* Advances `i` over ASCII digits, using 8-byte SWAR when at least 8 bytes remain. */
static inline size_t json_skip_digits(const uint8_t *p, size_t n, size_t i) {
  while (i + 8 <= n) {
    const uint64_t word = ms_load64(p + i);
    const uint64_t shifted = word ^ (UINT64_C(0x0101010101010101) * 0x30);
    const uint64_t not_digit =
        ((shifted + UINT64_C(0x0101010101010101) * 0x76) | shifted) & UINT64_C(0x8080808080808080);
    if (not_digit != 0) {
      return i + (size_t)__builtin_ctzll(not_digit) / 8;
    }
    i += 8;
  }
  while (i < n && (unsigned)(p[i] - '0') <= 9u) {
    i++;
  }
  return i;
}

/* Whether `text` is exactly one JSON number (RFC 8259). */
static inline bool json_number_valid(MsSpan text) {
  const uint8_t *const p = text.ptr;
  const size_t n = text.len;
  size_t i = 0;
  if (i < n && p[i] == '-') {
    i++;
  }
  if (i >= n) {
    return false;
  }
  if (p[i] == '0') {
    i++;
  } else {
    if ((unsigned)(p[i] - '1') > 8u) {
      return false;
    }
    i = json_skip_digits(p, n, i + 1);
  }
  if (i < n && p[i] == '.') {
    i++;
    if (i >= n || (unsigned)(p[i] - '0') > 9u) {
      return false;
    }
    i = json_skip_digits(p, n, i + 1);
  }
  if (i < n && (p[i] == 'e' || p[i] == 'E')) {
    i++;
    if (i < n && (p[i] == '+' || p[i] == '-')) {
      i++;
    }
    if (i >= n || (unsigned)(p[i] - '0') > 9u) {
      return false;
    }
    i = json_skip_digits(p, n, i + 1);
  }
  return i == n;
}

/* ---- writer ---- */

typedef struct JsonLevel {
  uint32_t count;
  size_t undo_length;
  uint32_t undo_count;
} JsonLevel;

typedef struct JsonWriter {
  MsObj header;
  JsonBuffer out;
  size_t width;   /* spaces per indent level, 0 for compact text */
  uint8_t status; /* MS_STATUS_OK until the first failure */
  JsonLevel *levels;
  size_t depth;
  size_t level_capacity;
  bool lost;      /* a value without a JSON form was left out */
  bool html_safe; /* `<`, `>`, `&`, U+2028 and U+2029 are escaped too */
  JsonLevel inline_levels[JSON_INLINE_LEVELS];
} JsonWriter;

void json_writer_init(JsonWriter *writer, uint8_t has_max_bytes, int64_t max_bytes, uint8_t has_indent,
                      int64_t indent);
void json_writer_destroy(JsonWriter *writer);
void json_w_put_slow(JsonWriter *writer, MsSpan bytes);
void json_w_newline(JsonWriter *writer, size_t level);
bool json_w_grow_levels(JsonWriter *writer);
void json_w_put_quoted_slow(JsonWriter *writer, MsSpan text, bool with_colon, size_t first_special);
bool json_w_find_special_html(MsSpan text, size_t from, size_t *at);

static inline void json_w_fail(JsonWriter *writer, uint8_t status) {
  if (writer->status == MS_STATUS_OK) {
    writer->status = status;
  }
}

static inline void json_w_put(JsonWriter *writer, MsSpan bytes) {
  MsList *out = &writer->out.bytes;
  if (writer->status == MS_STATUS_OK && out->cap != 0 && bytes.len <= out->cap - out->len &&
      out->len + bytes.len <= writer->out.limit) {
    if (bytes.len != 0) {
      __builtin_memcpy(out->ptr + out->len, bytes.ptr, bytes.len);
    }
    out->len += bytes.len;
    return;
  }
  json_w_put_slow(writer, bytes);
}

static inline void json_w_put_byte(JsonWriter *writer, uint8_t byte) {
  MsList *out = &writer->out.bytes;
  if (writer->status == MS_STATUS_OK && out->cap != 0 && out->len < out->cap && out->len < writer->out.limit) {
    out->ptr[out->len++] = byte;
    return;
  }
  json_w_put_slow(writer, ms_span_of(&byte, 1));
}

static inline void json_w_separate(JsonWriter *writer) {
  if (writer->status != MS_STATUS_OK || writer->depth == 0) {
    return;
  }
  JsonLevel *top = &writer->levels[writer->depth - 1];
  MsList *out = &writer->out.bytes;
  top->undo_length = out->len;
  top->undo_count = top->count;
  if (top->count++ > 0) {
    if (writer->width == 0 && out->cap != 0 && out->len < out->cap && out->len < writer->out.limit) {
      out->ptr[out->len++] = ',';
      return;
    }
    json_w_put_byte(writer, ',');
  }
  if (writer->width != 0) {
    json_w_newline(writer, writer->depth);
  }
}

static inline void json_w_put_quoted(JsonWriter *writer, MsSpan text, bool with_colon) {
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  size_t i = 0;
  const bool has_special =
      !writer->html_safe ? json_find_special(text, 0, &i) : json_w_find_special_html(text, 0, &i);
  if (!has_special) {
    const size_t need = text.len + 2 + (with_colon ? 1 : 0);
    MsList *out = &writer->out.bytes;
    if (out->cap != 0 && need <= out->cap - out->len && out->len + need <= writer->out.limit) {
      uint8_t *dst = out->ptr + out->len;
      dst[0] = '"';
      if (text.len != 0) {
        __builtin_memcpy(dst + 1, text.ptr, text.len);
      }
      dst[1 + text.len] = '"';
      if (with_colon) {
        dst[2 + text.len] = ':';
      }
      out->len += need;
      return;
    }
    json_w_put_byte(writer, '"');
    json_w_put(writer, text);
    json_w_put_byte(writer, '"');
    if (with_colon) {
      json_w_put_byte(writer, ':');
    }
    return;
  }
  json_w_put_quoted_slow(writer, text, with_colon, i);
}

static inline void json_w_key_span(JsonWriter *writer, MsSpan name) {
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  json_w_separate(writer);
  json_w_put_quoted(writer, name, true);
  if (writer->width > 0) {
    json_w_put_byte(writer, ' ');
  }
}

static inline void json_w_open(JsonWriter *writer, uint8_t opener) {
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  if (writer->depth >= JSON_DEPTH_CEILING) {
    json_w_fail(writer, MS_STATUS_INVALID_DATA);
    return;
  }
  if (writer->depth >= writer->level_capacity && !json_w_grow_levels(writer)) {
    json_w_fail(writer, MS_STATUS_LIMIT_EXCEEDED);
    return;
  }
  json_w_put_byte(writer, opener);
  writer->levels[writer->depth++] = (JsonLevel){0};
}

static inline void json_w_close(JsonWriter *writer, uint8_t closer) {
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  if (writer->depth == 0) {
    json_w_fail(writer, MS_STATUS_INVALID_DATA);
    return;
  }
  const JsonLevel level = writer->levels[--writer->depth];
  if (level.count > 0 && writer->width != 0) {
    json_w_newline(writer, writer->depth);
  }
  json_w_put_byte(writer, closer);
}

static inline void json_w_number(JsonWriter *writer, const MsString *text) {
  const MsSpan number = ms_string_span(text);
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  if (!json_number_valid(number)) {
    json_w_fail(writer, MS_STATUS_INVALID_DATA);
    return;
  }
  json_w_put(writer, number);
}

#endif
