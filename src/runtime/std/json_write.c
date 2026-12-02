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

/* An open array or object: how many members it holds, and where the last separator began for `undo`. */
typedef struct Level {
  uint32_t count;
  size_t undo_length;
  uint32_t undo_count;
} Level;

typedef struct JsonWriter {
  MsObj header;
  JsonBuffer out;
  size_t width;   /* spaces per indent level, 0 for compact text */
  uint8_t status; /* MS_STATUS_OK until the first failure */
  Level *levels;  /* owned */
  size_t depth;
  size_t level_capacity;
  bool lost; /* a value without a JSON form was left out */
  bool html_safe; /* `<`, `>`, `&`, U+2028 and U+2029 are escaped too */
} JsonWriter;

static void writer_drop(MsObj *object) {
  JsonWriter *writer = (JsonWriter *)object;
  json_buffer_free(&writer->out);
  ms_free(writer->levels);
  ms_free(writer);
}

static void fail(JsonWriter *writer, uint8_t status) {
  if (writer->status == MS_STATUS_OK) {
    writer->status = status;
  }
}

/* Appends bytes unless the writer already failed; passing the byte budget or the string limit is a failure.
 */
static void put(JsonWriter *writer, MsSpan bytes) {
  MsList *out = &writer->out.bytes;
  if (writer->status == MS_STATUS_OK && out->cap != 0 && bytes.len <= out->cap - out->len &&
      out->len + bytes.len <= writer->out.limit) {
    __builtin_memcpy(out->ptr + out->len, bytes.ptr, bytes.len); /* fits the room already reserved */
    out->len += bytes.len;
  } else if (writer->status == MS_STATUS_OK && !json_buffer_append(&writer->out, bytes)) {
    fail(writer, MS_STATUS_LIMIT_EXCEEDED);
  }
}

static void put_byte(JsonWriter *writer, uint8_t byte) {
  put(writer, ms_span_of(&byte, 1));
}

static void put_text(JsonWriter *writer, const char *text) {
  put(writer, ms_span_of_text(text));
}

/* A newline and the indent of `level`, when indenting. */
static void newline(JsonWriter *writer, size_t level) {
  if (writer->width == 0 || writer->status != MS_STATUS_OK) {
    return;
  }
  put_byte(writer, '\n');
  size_t spaces = 0;
  if (writer->status == MS_STATUS_OK &&
      (!ms_size_mul(writer->width, level, &spaces) || !json_buffer_fill(&writer->out, ' ', spaces))) {
    fail(writer, MS_STATUS_LIMIT_EXCEEDED);
  }
}

/* The separator before a member or element of the open container; a top-level value has none. */
static inline void separate(JsonWriter *writer) {
  if (writer->depth == 0) {
    return;
  }
  Level *top = &writer->levels[writer->depth - 1];
  MsList *out = &writer->out.bytes;
  top->undo_length = out->len;
  top->undo_count = top->count;
  if (top->count++ > 0) {
    if (writer->width == 0 && out->cap != 0 && out->len < out->cap && out->len < writer->out.limit) {
      out->ptr[out->len++] = ',';
      return;
    }
    put_byte(writer, ',');
  }
  if (writer->width != 0) {
    newline(writer, writer->depth);
  }
}

/* The sizes a limit allows: the budget, and what a string value can hold. */
static size_t effective_limit(size_t max_bytes) {
  return max_bytes < MS_STRING_MAX_LENGTH ? max_bytes : MS_STRING_MAX_LENGTH;
}

static const uint8_t hex_digits[] = "0123456789abcdef";

/* The first index at or after `from` of a byte `html_safe` output escapes: `<`, `>`, `&`, the first byte of U+2028 or
 * U+2029, or what json_find_special finds. */
static bool find_special(const JsonWriter *writer, MsSpan text, size_t from, size_t *at) {
  if (!writer->html_safe) {
    return json_find_special(text, from, at);
  }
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

/* The quoted, escaped text of `text`, plus a trailing ':' when `with_colon` is set. */
static void put_quoted(JsonWriter *writer, MsSpan text, bool with_colon) {
  size_t i = 0;
  const bool has_special = find_special(writer, text, 0, &i);
  if (!has_special) {
    const size_t need = text.len + 2 + (with_colon ? 1 : 0);
    MsList *out = &writer->out.bytes;
    if (writer->status == MS_STATUS_OK && out->cap != 0 && need <= out->cap - out->len &&
        out->len + need <= writer->out.limit) {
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
    put_byte(writer, '"');
    put(writer, text);
    put_byte(writer, '"');
    if (with_colon) {
      put_byte(writer, ':');
    }
    return;
  }
  put_byte(writer, '"');
  size_t run = 0;
  do {
    const uint8_t c = text.ptr[i];
    put(writer, ms_span_of(text.ptr + run, i - run));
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
      put(writer, ms_span_of(escape, sizeof escape));
      run = i + 3;
      break;
    }
    default: {
      const uint8_t escape[] = {'\\', 'u', '0', '0', hex_digits[c >> 4], hex_digits[c & 0xF]};
      put(writer, ms_span_of(escape, sizeof escape));
    }
    }
  } while (find_special(writer, text, run, &i));
  put(writer, ms_span_of(text.ptr + run, text.len - run));
  put_byte(writer, '"');
  if (with_colon) {
    put_byte(writer, ':');
  }
}

static void json_writer_item(JsonWriter *writer) {
  if (writer->status == MS_STATUS_OK) {
    separate(writer);
  }
}

/* Starts member `name` of the open object. */
static void json_writer_key(JsonWriter *writer, MsSpan name) {
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  separate(writer);
  put_quoted(writer, name, true);
  if (writer->width > 0) {
    put_byte(writer, ' ');
  }
}

static void open_container(JsonWriter *writer, uint8_t opener) {
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  if (writer->depth >= JSON_DEPTH_CEILING) {
    fail(writer, MS_STATUS_INVALID_DATA);
    return;
  }
  void *levels = writer->levels;
  if (!ms_array_reserve(&levels, &writer->level_capacity, writer->depth + 1, sizeof *writer->levels)) {
    fail(writer, MS_STATUS_LIMIT_EXCEEDED);
    return;
  }
  writer->levels = levels;
  put_byte(writer, opener);
  writer->levels[writer->depth++] = (Level){0};
}

static void close_container(JsonWriter *writer, uint8_t closer) {
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  if (writer->depth == 0) {
    fail(writer, MS_STATUS_INVALID_DATA);
    return;
  }
  const Level level = writer->levels[--writer->depth];
  if (level.count > 0) {
    newline(writer, writer->depth);
  }
  put_byte(writer, closer);
}

static void json_writer_begin(JsonWriter *writer, bool is_array) {
  open_container(writer, is_array ? '[' : '{');
}

static void json_writer_end(JsonWriter *writer, bool is_array) {
  close_container(writer, is_array ? ']' : '}');
}

/* A float; NaN and infinities are `null`. */
static void put_float(JsonWriter *writer, double value, bool single) {
  uint8_t text[MS_FMT_FLOAT_CAPACITY];
  size_t length = 0;
  if (!isfinite(value)) {
    put_text(writer, "null");
    return;
  }
  const bool formatted = single ? ms_fmt_float32(value, text, sizeof text, &length)
                                : ms_fmt_float(value, text, sizeof text, &length);
  if (!formatted) {
    fail(writer, MS_STATUS_FAILED);
    return;
  }
  put(writer, ms_span_of(text, length));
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

void *msstd_json_writer_new(uint8_t has_max_bytes, int64_t max_bytes, uint8_t has_indent, int64_t indent) {
  JsonWriter *writer = ms_alloc_zeroed(sizeof *writer);
  writer->header.drop = writer_drop;
  size_t limit = SIZE_MAX;
  if (has_max_bytes && max_bytes < 0) {
    writer->status = MS_STATUS_INVALID_INPUT;
  } else if (has_max_bytes) {
    limit = (uint64_t)max_bytes > SIZE_MAX ? SIZE_MAX : (size_t)max_bytes;
  }
  if (has_indent && indent < 0) {
    fail(writer, MS_STATUS_INVALID_INPUT);
  } else if (has_indent) {
    writer->width = indent > JSON_INDENT_CEILING ? JSON_INDENT_CEILING : (size_t)indent;
  }
  writer->out.limit = effective_limit(limit);
  return writer;
}

void msstd_json_w_html_safe(void *writer) {
  ((JsonWriter *)writer)->html_safe = true;
}

void msstd_json_w_item(void *w) {
  json_writer_item(w);
}

void msstd_json_w_key(void *w, const MsString *key) {
  json_writer_key(w, ms_string_span(key));
}

/* Removes the last item or key and whatever followed it. */
void msstd_json_w_undo(void *w) {
  JsonWriter *writer = w;
  if (writer->status != MS_STATUS_OK || writer->depth == 0) {
    return;
  }
  Level *top = &writer->levels[writer->depth - 1];
  writer->out.bytes.len = top->undo_length;
  top->count = top->undo_count;
}

void msstd_json_w_begin_array(void *w) {
  json_writer_begin(w, true);
}
void msstd_json_w_end_array(void *w) {
  json_writer_end(w, true);
}
void msstd_json_w_begin_object(void *w) {
  json_writer_begin(w, false);
}
void msstd_json_w_end_object(void *w) {
  json_writer_end(w, false);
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
  uint8_t text[MS_FMT_INTEGER_CAPACITY];
  size_t length = 0;
  if (ms_fmt_i64(value, text, sizeof text, &length)) {
    put(w, ms_span_of(text, length));
  }
}

/* A UInt64 given as its bit pattern. */
void msstd_json_w_uint(void *w, int64_t value) {
  uint8_t text[MS_FMT_INTEGER_CAPACITY];
  size_t length = 0;
  if (ms_fmt_u64((uint64_t)value, text, sizeof text, &length)) {
    put(w, ms_span_of(text, length));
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
  JsonWriter *writer = w;
  const MsSpan number = ms_string_span(text);
  if (writer->status != MS_STATUS_OK) {
    return;
  }
  if (!json_number_valid(number)) {
    fail(writer, MS_STATUS_INVALID_DATA);
    return;
  }
  put(writer, number);
}

void msstd_json_w_string(void *w, const MsString *text) {
  JsonWriter *writer = w;
  if (writer->status == MS_STATUS_OK) {
    put_quoted(writer, ms_string_span(text), false);
  }
}
