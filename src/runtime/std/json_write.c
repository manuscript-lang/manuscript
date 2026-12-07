/* The JSON writer of @std/data/json: typed encoders call it in document order and it writes text straight
 * into one buffer. A failure (the byte budget, a number that is not JSON, nesting past the ceiling, a bad
 * budget) is kept as the writer's status and every later call does nothing. Strings escape quotes,
 * backslashes and control characters only; floats are Go's shortest round-trip digits, `null` for NaN and
 * infinities. */
#include <math.h>

#include "runtime/core/string_support.h"
#include "runtime/std/json_internal.h"
#include "base/array.h"
#include "base/list.h"
#include "base/fmt.h"
#include "runtime/std/json.h"
#include "base/strbuild.h"

void json_writer_destroy(JsonWriter *writer) {
  json_buffer_free(&writer->out);
  if (writer->levels != writer->inline_levels) {
    ms_free(writer->levels);
  }
}

static void writer_drop(MsObj *object) {
  JsonWriter *writer = (JsonWriter *)object;
  json_writer_destroy(writer);
  ms_free(writer);
}

void json_w_put_slow(JsonWriter *writer, MsSpan bytes) {
  if (writer->status == MS_STATUS_OK && !json_buffer_append(&writer->out, bytes)) {
    json_w_fail(writer, MS_STATUS_LIMIT_EXCEEDED);
  }
}

static inline void put_text(JsonWriter *writer, const char *text) {
  json_w_put(writer, ms_span_of_text(text));
}

/* A newline and the indent of `level`, when indenting. */
void json_w_newline(JsonWriter *writer, size_t level) {
  if (writer->width == 0 || writer->status != MS_STATUS_OK) {
    return;
  }
  json_w_put_byte(writer, '\n');
  size_t spaces = 0;
  if (writer->status == MS_STATUS_OK &&
      (!ms_size_mul(writer->width, level, &spaces) || !json_buffer_fill(&writer->out, ' ', spaces))) {
    json_w_fail(writer, MS_STATUS_LIMIT_EXCEEDED);
  }
}

/* The sizes a limit allows: the budget, and what a string value can hold. */
static size_t effective_limit(size_t max_bytes) {
  return max_bytes < MS_STRING_MAX_LENGTH ? max_bytes : MS_STRING_MAX_LENGTH;
}

static const uint8_t hex_digits[] = "0123456789abcdef";

/* The first index at or after `from` of a byte `html_safe` output escapes: `<`, `>`, `&`, the first byte of U+2028 or
 * U+2029, or what json_find_special finds. */
bool json_w_find_special_html(MsSpan text, size_t from, size_t *at) {
  for (size_t i = from; i < text.len; i++) {
    const uint8_t c = text.ptr[i];
    const bool separator = c == 0xE2 && i + 2 < text.len && text.ptr[i + 1] == 0x80 &&
                           (text.ptr[i + 2] == 0xA8 || text.ptr[i + 2] == 0xA9);
    if (c == '"' || c == '\\' || c < 0x20 || c == '<' || c == '>' || c == '&' || separator) {
      *at = i;
      return true;
    }
  }
  return false;
}

static inline bool find_special(const JsonWriter *writer, MsSpan text, size_t from, size_t *at) {
  return !writer->html_safe ? json_find_special(text, from, at) : json_w_find_special_html(text, from, at);
}

void json_w_put_quoted_slow(JsonWriter *writer, MsSpan text, bool with_colon, size_t i) {
  json_w_put_byte(writer, '"');
  size_t run = 0;
  do {
    const uint8_t c = text.ptr[i];
    json_w_put(writer, ms_span_of(text.ptr + run, i - run));
    run = i + 1;
    switch (c) {
    case '"':
      put_text(writer, "\\\"");
      break;
    case '\\':
      put_text(writer, "\\\\");
      break;
    case '\b':
      put_text(writer, "\\b");
      break;
    case '\f':
      put_text(writer, "\\f");
      break;
    case '\n':
      put_text(writer, "\\n");
      break;
    case '\r':
      put_text(writer, "\\r");
      break;
    case '\t':
      put_text(writer, "\\t");
      break;
    case 0xE2: {
      /* the first byte of U+2028 or U+2029: write the escape and skip the other two bytes */
      const uint8_t escape[] = {'\\', 'u', '2', '0', '2', hex_digits[text.ptr[i + 2] & 0xF]};
      json_w_put(writer, ms_span_of(escape, sizeof escape));
      run = i + 3;
      break;
    }
    default: {
      const uint8_t escape[] = {'\\', 'u', '0', '0', hex_digits[c >> 4], hex_digits[c & 0xF]};
      json_w_put(writer, ms_span_of(escape, sizeof escape));
    }
    }
  } while (find_special(writer, text, run, &i));
  json_w_put(writer, ms_span_of(text.ptr + run, text.len - run));
  json_w_put_byte(writer, '"');
  if (with_colon) {
    json_w_put_byte(writer, ':');
  }
}

bool json_w_grow_levels(JsonWriter *writer) {
  if (writer->levels == writer->inline_levels) {
    const size_t cap = JSON_INLINE_LEVELS * 2;
    JsonLevel *heap = ms_alloc(cap * sizeof *heap);
    __builtin_memcpy(heap, writer->inline_levels, writer->depth * sizeof *heap);
    writer->levels = heap;
    writer->level_capacity = cap;
    return true;
  }
  void *levels = writer->levels;
  if (!ms_array_reserve(&levels, &writer->level_capacity, writer->depth + 1, sizeof *writer->levels)) {
    return false;
  }
  writer->levels = levels;
  return true;
}

/* A float; NaN and infinities are `null`. */
static void put_float(JsonWriter *writer, double value, bool single) {
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  if (!isfinite(value)) {
    put_text(writer, "null");
    return;
  }
  MsList *out = &writer->out.bytes;
  size_t length = 0;
  if (out->cap != 0 && out->cap - out->len >= MS_FMT_FLOAT_CAPACITY &&
      out->len + MS_FMT_FLOAT_CAPACITY <= writer->out.limit) {
    const bool formatted = single ? ms_fmt_float32(value, out->ptr + out->len, MS_FMT_FLOAT_CAPACITY, &length)
                                  : ms_fmt_float(value, out->ptr + out->len, MS_FMT_FLOAT_CAPACITY, &length);
    if (!formatted) {
      json_w_fail(writer, MS_STATUS_FAILED);
      return;
    }
    out->len += length;
    return;
  }
  uint8_t text[MS_FMT_FLOAT_CAPACITY];
  const bool formatted = single ? ms_fmt_float32(value, text, sizeof text, &length)
                                : ms_fmt_float(value, text, sizeof text, &length);
  if (!formatted) {
    json_w_fail(writer, MS_STATUS_FAILED);
    return;
  }
  json_w_put(writer, ms_span_of(text, length));
}

/* ---- the natives ---- */

uint8_t msstd_json_w_finish(void *w, MsString *out) {
  JsonWriter *writer = w;
  if (writer->status != MS_STATUS_OK) {
    return writer->status;
  }
  if (writer->depth != 0) {
    return MS_STATUS_INVALID_DATA;
  }
  JsonBuffer *buffer = &writer->out;
  if (buffer->bytes.ptr == NULL) {
    *out = ms_string_empty();
  } else {
    *out = msrt_string_from_block(buffer->bytes.ptr, buffer->bytes.len);
    buffer->bytes.ptr = NULL;
    buffer->bytes.len = 0;
    buffer->bytes.cap = 0;
  }
  return MS_STATUS_OK;
}

void json_writer_init(JsonWriter *writer, uint8_t has_max_bytes, int64_t max_bytes, uint8_t has_indent,
                      int64_t indent) {
  *writer = (JsonWriter){0};
  writer->header.drop = writer_drop;
  writer->levels = writer->inline_levels;
  writer->level_capacity = JSON_INLINE_LEVELS;
  size_t limit = SIZE_MAX;
  if (has_max_bytes && max_bytes < 0) {
    writer->status = MS_STATUS_INVALID_INPUT;
  } else if (has_max_bytes) {
    limit = (uint64_t)max_bytes > SIZE_MAX ? SIZE_MAX : (size_t)max_bytes;
  }
  if (has_indent && indent < 0) {
    json_w_fail(writer, MS_STATUS_INVALID_INPUT);
  } else if (has_indent) {
    writer->width = indent > JSON_INDENT_CEILING ? JSON_INDENT_CEILING : (size_t)indent;
  }
  writer->out.limit = effective_limit(limit);
}

void *msstd_json_writer_new(uint8_t has_max_bytes, int64_t max_bytes, uint8_t has_indent, int64_t indent) {
  JsonWriter *writer = ms_alloc(sizeof *writer);
  json_writer_init(writer, has_max_bytes, max_bytes, has_indent, indent);
  return writer;
}

void msstd_json_w_html_safe(void *writer) {
  ((JsonWriter *)writer)->html_safe = true;
}

void msstd_json_w_item(void *w) {
  json_w_separate(w);
}

void msstd_json_w_key(void *w, const MsString *key) {
  json_w_key_span(w, ms_string_span(key));
}

/* Removes the last item or key and whatever followed it. */
void msstd_json_w_undo(void *w) {
  JsonWriter *writer = w;
  if (writer->status != MS_STATUS_OK || writer->depth == 0) {
    return;
  }
  JsonLevel *top = &writer->levels[writer->depth - 1];
  writer->out.bytes.len = top->undo_length;
  top->count = top->undo_count;
}

void msstd_json_w_begin_array(void *w) {
  json_w_open(w, '[');
}
void msstd_json_w_end_array(void *w) {
  json_w_close(w, ']');
}
void msstd_json_w_begin_object(void *w) {
  json_w_open(w, '{');
}
void msstd_json_w_end_object(void *w) {
  json_w_close(w, '}');
}

void msstd_json_w_no_form(void *w) {
  ((JsonWriter *)w)->lost = true;
}

uint8_t msstd_json_w_lost(const void *w) {
  return ((const JsonWriter *)w)->lost;
}

void msstd_json_w_null(void *w) {
  put_text(w, "null");
}

void msstd_json_w_bool(void *w, uint8_t value) {
  put_text(w, value ? "true" : "false");
}

void msstd_json_w_int(void *w, int64_t value) {
  JsonWriter *writer = w;
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  MsList *out = &writer->out.bytes;
  size_t length = 0;
  if (out->cap != 0 && out->cap - out->len >= MS_FMT_INTEGER_CAPACITY &&
      out->len + MS_FMT_INTEGER_CAPACITY <= writer->out.limit) {
    if (ms_fmt_i64(value, out->ptr + out->len, MS_FMT_INTEGER_CAPACITY, &length)) {
      out->len += length;
    }
    return;
  }
  uint8_t text[MS_FMT_INTEGER_CAPACITY];
  if (ms_fmt_i64(value, text, sizeof text, &length)) {
    json_w_put(writer, ms_span_of(text, length));
  }
}

/* A UInt64 given as its bit pattern. */
void msstd_json_w_uint(void *w, int64_t value) {
  JsonWriter *writer = w;
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  MsList *out = &writer->out.bytes;
  size_t length = 0;
  if (out->cap != 0 && out->cap - out->len >= MS_FMT_INTEGER_CAPACITY &&
      out->len + MS_FMT_INTEGER_CAPACITY <= writer->out.limit) {
    if (ms_fmt_u64((uint64_t)value, out->ptr + out->len, MS_FMT_INTEGER_CAPACITY, &length)) {
      out->len += length;
    }
    return;
  }
  uint8_t text[MS_FMT_INTEGER_CAPACITY];
  if (ms_fmt_u64((uint64_t)value, text, sizeof text, &length)) {
    json_w_put(writer, ms_span_of(text, length));
  }
}

/* A Float32 held in a double, written as the shortest decimal that reads back as that Float32. */
void msstd_json_w_float32(void *w, double value) {
  put_float(w, value, true);
}

void msstd_json_w_float(void *w, double value) {
  put_float(w, value, false);
}

/* Number text from a caller, which has to be one JSON number. */
void msstd_json_w_number(void *w, const MsString *text) {
  json_w_number(w, text);
}

void msstd_json_w_string(void *w, const MsString *text) {
  json_w_put_quoted(w, ms_string_span(text), false);
}
