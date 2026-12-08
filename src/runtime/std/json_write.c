/* runtime/std/json_write.c: JSON writer + shape serializer for @std/data/json. */
#include <math.h>
#include <stdbool.h>
#include <string.h>

#include "abi/status.h"
#include "base/alloc.h"
#include "base/array.h"
#include "base/bytes.h"
#include "base/fmt.h"
#include "base/list.h"
#include "base/map.h"
#include "runtime/core/string_support.h"
#include "runtime/core/task.h"
#include "runtime/std/shape_json.h"
#include "runtime/std/shape_text.h"

enum {
  JSON_DEPTH_CEILING = 100000,
  JSON_INDENT_CEILING = 10,
  JSON_INLINE_LEVELS = 32,
  MAX_DEPTH = 2 * JSON_DEPTH_CEILING,
  STACK_CHECK_LEVELS = 16,
  WRITTEN = 0,
  NO_FORM = -1
};

#define AT(type, address) ((const type *)(const void *)(address))

typedef struct JsonLevel {
  size_t count;
  size_t undo_length;
  size_t undo_count;
} JsonLevel;

typedef struct JsonWriter {
  MsList out;
  size_t limit;
  size_t width;
  uint8_t status;
  bool html_safe;
  bool lost;
  JsonLevel inline_levels[JSON_INLINE_LEVELS];
  JsonLevel *levels;
  size_t depth;
  size_t level_capacity;
} JsonWriter;

typedef struct Encode {
  const MsShapeTable *table;
  JsonWriter *writer;
} Encode;

typedef uint8_t JsonByteVec __attribute__((vector_size(16)));
typedef uint8_t JsonByteVecLoad __attribute__((vector_size(16), aligned(1), may_alias));

static inline bool find_special_plain(MsSpan text, size_t from, size_t *at) {
  const uint8_t *const p = text.ptr;
  const size_t n = text.len;
  size_t i = from;
  if (n - i >= 16) {
    const JsonByteVec zero = {0}, v_ctrl = zero + 0x20u, v_q = zero + (uint8_t)'"', v_bs = zero + (uint8_t)'\\';
    for (; i + 16 <= n; i += 16) {
      const JsonByteVec v = *(const JsonByteVecLoad *)(p + i);
      const JsonByteVec hit = (v < v_ctrl) | (v == v_q) | (v == v_bs);
      uint64_t halves[2];
      __builtin_memcpy(halves, &hit, 16);
      if ((halves[0] | halves[1]) != 0) {
        *at = halves[0] != 0 ? i + (size_t)__builtin_ctzll(halves[0]) / 8
                             : i + 8 + (size_t)__builtin_ctzll(halves[1]) / 8;
        return true;
      }
    }
  }
  for (; i < n; i++) {
    if (p[i] < 0x20 || p[i] == '"' || p[i] == '\\') { *at = i; return true; }
  }
  return false;
}

static bool find_special_html(MsSpan text, size_t from, size_t *at) {
  for (size_t i = from; i < text.len; i++) {
    const uint8_t c = text.ptr[i];
    const bool sep = c == 0xE2 && i + 2 < text.len && text.ptr[i + 1] == 0x80 &&
                     (text.ptr[i + 2] == 0xA8 || text.ptr[i + 2] == 0xA9);
    if (c < 0x20 || c == '"' || c == '\\' || c == '<' || c == '>' || c == '&' || sep) { *at = i; return true; }
  }
  return false;
}

static void w_fail(JsonWriter *w, uint8_t code) {
  if (w->status == MS_STATUS_OK) w->status = code;
}

static void w_put_slow(JsonWriter *w, MsSpan s) {
  if (w->status != MS_STATUS_OK) return;
  size_t needed = 0;
  if (!ms_size_add(w->out.len, s.len, &needed) || needed > w->limit) {
    w_fail(w, MS_STATUS_LIMIT_EXCEEDED);
    return;
  }
  ms_list_reserve(&w->out, 1, s.len);
  if (s.len != 0) memcpy(w->out.ptr + w->out.len, s.ptr, s.len);
  w->out.len = needed;
}

static inline void w_put(JsonWriter *w, MsSpan s) {
  if (w->status == MS_STATUS_OK && s.len <= w->limit - w->out.len && w->out.cap - w->out.len >= s.len) {
    if (s.len != 0) __builtin_memcpy(w->out.ptr + w->out.len, s.ptr, s.len);
    w->out.len += s.len;
    return;
  }
  w_put_slow(w, s);
}

static inline void w_byte(JsonWriter *w, uint8_t b) {
  if (w->status == MS_STATUS_OK && w->out.len < w->limit && w->out.len < w->out.cap) {
    w->out.ptr[w->out.len++] = b;
    return;
  }
  w_put_slow(w, ms_span_of(&b, 1));
}

static inline void w_text(JsonWriter *w, const char *s) { w_put(w, ms_span_of_text(s)); }

static void w_fill(JsonWriter *w, uint8_t b, size_t count) {
  if (w->status != MS_STATUS_OK || count == 0) return;
  size_t needed = 0;
  if (!ms_size_add(w->out.len, count, &needed) || needed > w->limit) {
    w_fail(w, MS_STATUS_LIMIT_EXCEEDED);
    return;
  }
  ms_list_reserve(&w->out, 1, count);
  memset(w->out.ptr + w->out.len, b, count);
  w->out.len = needed;
}

static void w_newline(JsonWriter *w, size_t level) {
  if (w->width == 0 || w->status != MS_STATUS_OK) return;
  w_byte(w, '\n');
  size_t spaces = 0;
  if (!ms_size_mul(w->width, level, &spaces)) { w_fail(w, MS_STATUS_LIMIT_EXCEEDED); return; }
  w_fill(w, ' ', spaces);
}

static inline void w_quoted(JsonWriter *w, MsSpan text, bool with_colon) {
  size_t i = 0;
  const bool found = !w->html_safe ? find_special_plain(text, 0, &i) : find_special_html(text, 0, &i);
  if (!found) {
    const size_t total = text.len + (with_colon ? 3u : 2u);
    if (w->status == MS_STATUS_OK && total <= w->limit - w->out.len && w->out.cap - w->out.len >= total) {
      uint8_t *dst = w->out.ptr + w->out.len;
      dst[0] = '"';
      if (text.len != 0) __builtin_memcpy(dst + 1, text.ptr, text.len);
      dst[1 + text.len] = '"';
      if (with_colon) dst[2 + text.len] = ':';
      w->out.len += total;
      return;
    }
    w_byte(w, '"');
    w_put(w, text);
    w_byte(w, '"');
    if (with_colon) w_byte(w, ':');
    return;
  }
  static const uint8_t hex[] = "0123456789abcdef";
  w_byte(w, '"');
  size_t run = 0;
  do {
    const uint8_t c = text.ptr[i];
    w_put(w, ms_span_of(text.ptr + run, i - run));
    run = i + 1;
    switch (c) {
    case '"': w_text(w, "\\\""); break;
    case '\\': w_text(w, "\\\\"); break;
    case '\b': w_text(w, "\\b"); break;
    case '\f': w_text(w, "\\f"); break;
    case '\n': w_text(w, "\\n"); break;
    case '\r': w_text(w, "\\r"); break;
    case '\t': w_text(w, "\\t"); break;
    case 0xE2: {
      const uint8_t esc[] = {'\\', 'u', '2', '0', '2', hex[text.ptr[i + 2] & 0xF]};
      w_put(w, ms_span_of(esc, sizeof esc));
      run = i + 3;
      break;
    }
    default: {
      const uint8_t esc[] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 0xF]};
      w_put(w, ms_span_of(esc, sizeof esc));
    }
    }
  } while ((!w->html_safe ? find_special_plain(text, run, &i) : find_special_html(text, run, &i)));
  w_put(w, ms_span_of(text.ptr + run, text.len - run));
  w_byte(w, '"');
  if (with_colon) w_byte(w, ':');
}

static inline void w_separate(JsonWriter *w) {
  if (w->depth == 0) return;
  JsonLevel *top = &w->levels[w->depth - 1];
  top->undo_length = w->out.len;
  top->undo_count = top->count;
  if (top->count++ > 0) w_byte(w, ',');
  w_newline(w, w->depth);
}

static void w_undo(JsonWriter *w) {
  if (w->status != MS_STATUS_OK || w->depth == 0) return;
  JsonLevel *top = &w->levels[w->depth - 1];
  w->out.len = top->undo_length;
  top->count = top->undo_count;
}

static void w_key(JsonWriter *w, MsSpan key) {
  w_separate(w);
  w_quoted(w, key, true);
  if (w->width > 0) w_byte(w, ' ');
}

static bool w_grow_levels(JsonWriter *w) {
  if (w->levels == w->inline_levels) {
    const size_t cap = JSON_INLINE_LEVELS * 2;
    JsonLevel *heap = ms_alloc(cap * sizeof *heap);
    __builtin_memcpy(heap, w->inline_levels, w->depth * sizeof *heap);
    w->levels = heap;
    w->level_capacity = cap;
    return true;
  }
  void *lv = w->levels;
  if (!ms_array_reserve(&lv, &w->level_capacity, w->depth + 1, sizeof *w->levels)) return false;
  w->levels = lv;
  return true;
}

static void w_open(JsonWriter *w, uint8_t opener) {
  if (w->depth >= JSON_DEPTH_CEILING) { w_fail(w, MS_STATUS_LIMIT_EXCEEDED); return; }
  if (w->depth >= w->level_capacity && !w_grow_levels(w)) { w_fail(w, MS_STATUS_LIMIT_EXCEEDED); return; }
  w_byte(w, opener);
  w->levels[w->depth++] = (JsonLevel){0};
}

static void w_close(JsonWriter *w, uint8_t closer) {
  if (w->depth == 0) { w_fail(w, MS_STATUS_INVALID_DATA); return; }
  const size_t count = w->levels[--w->depth].count;
  if (count > 0) w_newline(w, w->depth);
  w_byte(w, closer);
}

static inline void w_int(JsonWriter *w, int64_t val) {
  if (w->status != MS_STATUS_OK) return;
  size_t len = 0;
  if (w->out.cap != 0 && w->out.cap - w->out.len >= MS_FMT_INTEGER_CAPACITY &&
      w->out.len + MS_FMT_INTEGER_CAPACITY <= w->limit) {
    if (ms_fmt_i64(val, w->out.ptr + w->out.len, MS_FMT_INTEGER_CAPACITY, &len)) w->out.len += len;
    return;
  }
  uint8_t buf[MS_FMT_INTEGER_CAPACITY];
  if (ms_fmt_i64(val, buf, sizeof buf, &len)) w_put(w, ms_span_of(buf, len));
}

static inline void w_uint(JsonWriter *w, uint64_t val) {
  if (w->status != MS_STATUS_OK) return;
  size_t len = 0;
  if (w->out.cap != 0 && w->out.cap - w->out.len >= MS_FMT_INTEGER_CAPACITY &&
      w->out.len + MS_FMT_INTEGER_CAPACITY <= w->limit) {
    if (ms_fmt_u64(val, w->out.ptr + w->out.len, MS_FMT_INTEGER_CAPACITY, &len)) w->out.len += len;
    return;
  }
  uint8_t buf[MS_FMT_INTEGER_CAPACITY];
  if (ms_fmt_u64(val, buf, sizeof buf, &len)) w_put(w, ms_span_of(buf, len));
}

static inline void w_float(JsonWriter *w, double val, bool single) {
  if (w->status != MS_STATUS_OK) return;
  if (!isfinite(val)) { w_text(w, "null"); return; }
  size_t len = 0;
  if (w->out.cap != 0 && w->out.cap - w->out.len >= MS_FMT_FLOAT_CAPACITY &&
      w->out.len + MS_FMT_FLOAT_CAPACITY <= w->limit) {
    const bool ok = single ? ms_fmt_float32(val, w->out.ptr + w->out.len, MS_FMT_FLOAT_CAPACITY, &len)
                           : ms_fmt_float(val, w->out.ptr + w->out.len, MS_FMT_FLOAT_CAPACITY, &len);
    if (!ok) { w_fail(w, MS_STATUS_FAILED); return; }
    w->out.len += len;
    return;
  }
  uint8_t buf[MS_FMT_FLOAT_CAPACITY];
  const bool ok = single ? ms_fmt_float32(val, buf, sizeof buf, &len) : ms_fmt_float(val, buf, sizeof buf, &len);
  if (!ok) { w_fail(w, MS_STATUS_FAILED); return; }
  w_put(w, ms_span_of(buf, len));
}

static bool valid_json_number(MsSpan t) {
  size_t i = 0;
  if (i < t.len && t.ptr[i] == '-') i++;
  if (i >= t.len) return false;
  if (t.ptr[i] == '0') i++;
  else {
    size_t d = 0;
    while (i < t.len && t.ptr[i] >= '0' && t.ptr[i] <= '9') { i++; d++; }
    if (d == 0) return false;
  }
  if (i < t.len && t.ptr[i] == '.') {
    i++;
    size_t d = 0;
    while (i < t.len && t.ptr[i] >= '0' && t.ptr[i] <= '9') { i++; d++; }
    if (d == 0) return false;
  }
  if (i < t.len && (t.ptr[i] == 'e' || t.ptr[i] == 'E')) {
    i++;
    if (i < t.len && (t.ptr[i] == '+' || t.ptr[i] == '-')) i++;
    size_t d = 0;
    while (i < t.len && t.ptr[i] >= '0' && t.ptr[i] <= '9') { i++; d++; }
    if (d == 0) return false;
  }
  return i == t.len;
}

static void w_number_text(JsonWriter *w, const MsString *s) {
  const MsSpan span = ms_string_span(s);
  if (!valid_json_number(span)) { w_fail(w, MS_STATUS_INVALID_DATA); return; }
  w_put(w, span);
}

static void encode_b64(const MsBytes *data, MsString *out) {
  static const char alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  if (data->len == 0) { *out = ms_string_empty(); return; }
  const size_t len = ((data->len + 2) / 3) * 4;
  uint8_t *dst = msrt_string_block(len, out);
  const uint8_t *in = data->ptr;
  size_t i = 0, w = 0;
  for (; i + 3 <= data->len; i += 3, w += 4) {
    const uint32_t g = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
    dst[w] = (uint8_t)alpha[g >> 18];
    dst[w + 1] = (uint8_t)alpha[(g >> 12) & 63];
    dst[w + 2] = (uint8_t)alpha[(g >> 6) & 63];
    dst[w + 3] = (uint8_t)alpha[g & 63];
  }
  const size_t rem = data->len - i;
  if (rem == 1) {
    dst[w++] = (uint8_t)alpha[in[i] >> 2];
    dst[w++] = (uint8_t)alpha[(in[i] & 3u) << 4];
    dst[w++] = '='; dst[w++] = '=';
  } else if (rem == 2) {
    dst[w++] = (uint8_t)alpha[in[i] >> 2];
    dst[w++] = (uint8_t)alpha[((in[i] & 3u) << 4) | (in[i + 1] >> 4)];
    dst[w++] = (uint8_t)alpha[(in[i + 1] & 15u) << 2];
    dst[w++] = '=';
  }
  msrt_string_mark_ascii(out);
}

/* ---- shape encoder ---- */

static int encode(Encode *state, uint32_t shape_idx, const uint8_t *slot, int depth);

static int no_form(Encode *state) {
  state->writer->lost = true;
  return NO_FORM;
}

static void encode_item(Encode *state, uint32_t shape_idx, const uint8_t *slot, int depth) {
  w_separate(state->writer);
  if (encode(state, shape_idx, slot, depth + 1) == NO_FORM) {
    w_undo(state->writer);
    w_separate(state->writer);
    w_text(state->writer, "null");
  }
}

static void encode_member(Encode *state, const MsShapeMember *field, const uint8_t *base, int depth) {
  uint32_t shape_idx = field->shape;
  const uint8_t *slot = ms_shape_member_at(base, field);
  const MsShape *shape = ms_shape_at(state->table, shape_idx);
  if (shape->kind == MS_SHAPE_OPTIONAL && (shape->flags & MS_SHAPE_JSON_FORM) == 0) {
    slot = ms_shape_some(shape, ms_shape_resolve(shape, slot));
    if (slot == NULL) return;
    shape_idx = shape->elem;
  }
  w_key(state->writer, ms_span_of_text(ms_shape_text(state->table, field->name)));
  if (encode(state, shape_idx, slot, depth + 1) == NO_FORM) w_undo(state->writer);
}

static bool plain_alt(const MsShapeTable *table, const MsShape *shape) {
  if (shape->kind != MS_SHAPE_ALTERNATIVE || shape->count == 0) return false;
  for (uint32_t i = 0; i < shape->count; i++) {
    if (ms_shape_member(table, shape->first + i)->count != 0) return false;
  }
  return true;
}

static bool keyable(const MsShapeTable *table, const MsShape *key) {
  switch (key->kind) {
  case MS_SHAPE_STRING: case MS_SHAPE_INT: case MS_SHAPE_UINT:
  case MS_SHAPE_BOOL: case MS_SHAPE_FLOAT: case MS_SHAPE_DECIMAL: return true;
  default: return (key->flags & MS_SHAPE_TEXT_FORM) != 0 || plain_alt(table, key);
  }
}

typedef struct TreeCall { Encode *state; const MsShape *shape; const uint8_t *slot; int depth; int res; } TreeCall;
static int encode_tree_here(Encode *state, const MsShape *shape, const uint8_t *slot, int depth);
static void tree_trampoline(void *arg) {
  TreeCall *c = arg;
  c->res = encode_tree_here(c->state, c->shape, c->slot, c->depth);
}
static inline int encode_tree(Encode *state, const MsShape *shape, const uint8_t *slot, int depth) {
  if (depth % STACK_CHECK_LEVELS != 0) return encode_tree_here(state, shape, slot, depth);
  TreeCall c = {.state = state, .shape = shape, .slot = slot, .depth = depth};
  ms_stack_call(tree_trampoline, &c);
  return c.res;
}

static int encode_tree_here(Encode *state, const MsShape *shape, const uint8_t *slot, int depth) {
  if (depth >= MAX_DEPTH) return no_form(state);
  const uint8_t *base = ms_shape_resolve(shape, slot);
  const MsShapeMember *first = ms_shape_member(state->table, shape->first);
  const MsShapeMember *which = ms_shape_active_case(state->table, shape, base);
  const MsShapeMember *field = ms_shape_member(state->table, which->first);
  const uint8_t *payload = ms_shape_member_at(base, field);
  switch (which - first) {
  case 0: w_text(state->writer, "null"); return WRITTEN;
  case 1: w_text(state->writer, *payload ? "true" : "false"); return WRITTEN;
  case 2: w_number_text(state->writer, AT(MsString, payload)); return WRITTEN;
  case 3: w_quoted(state->writer, ms_string_span(AT(MsString, payload)), false); return WRITTEN;
  case 4: {
    const MsList *list = AT(MsList, payload);
    const MsShape *ls = ms_shape_at(state->table, field->shape), *el = ms_shape_at(state->table, ls->elem);
    const uint8_t *data = list->ptr;
    w_open(state->writer, '[');
    if ((el->flags & MS_SHAPE_JSON_TREE) != 0 && el->kind == MS_SHAPE_ALTERNATIVE) {
      for (size_t i = 0; i < list->len; i++) {
        w_separate(state->writer);
        if (encode_tree(state, el, data + i * el->size, depth + 1) == NO_FORM) {
          w_undo(state->writer); w_separate(state->writer); w_text(state->writer, "null");
        }
      }
    } else {
      for (size_t i = 0; i < list->len; i++) encode_item(state, ls->elem, data + i * el->size, depth);
    }
    w_close(state->writer, ']');
    return WRITTEN;
  }
  case 5: {
    const MsMap *map = AT(MsMap, payload);
    const MsShape *ms = ms_shape_at(state->table, field->shape);
    const MsShape *ks = ms_shape_at(state->table, ms->elem), *vs = ms_shape_at(state->table, ms->value);
    if (ks->kind == MS_SHAPE_STRING && (vs->flags & MS_SHAPE_JSON_TREE) != 0 && vs->kind == MS_SHAPE_ALTERNATIVE) {
      const MsMapLayout lo = ms_map_layout_of(ks->size, ks->align, vs->size, vs->align);
      w_open(state->writer, '{');
      const uint8_t *entry = map->slots;
      for (size_t i = 0; i < map->used; i++, entry += lo.stride) {
        if ((*AT(uint64_t, entry) & MS_MAP_LIVE) == 0) continue;
        w_key(state->writer, ms_string_span(AT(MsString, entry + lo.key_offset)));
        if (encode_tree(state, vs, entry + lo.value_offset, depth + 1) == NO_FORM) w_undo(state->writer);
      }
      w_close(state->writer, '}');
      return WRITTEN;
    }
    return encode(state, field->shape, payload, depth + 1);
  }
  default: return encode(state, field->shape, payload, depth + 1);
  }
}

static int encode_here(Encode *state, uint32_t shape_idx, const uint8_t *slot, int depth) {
  const MsShape *shape = ms_shape_at(state->table, shape_idx);
  if (depth >= MAX_DEPTH) return no_form(state);
  if ((shape->flags & MS_SHAPE_JSON_FORM) != 0) {
    const MsShapeHook *hook = ms_shape_hook(state->table, shape_idx);
    if (hook != NULL && hook->json_encode != NULL) {
      MsOwnSlot own;
      const uint8_t st = hook->json_encode(ms_own_gather(&own, state->table, shape, slot), state->writer);
      ms_own_done(&own);
      return st == 0 ? WRITTEN : no_form(state);
    }
  }
  if ((shape->flags & MS_SHAPE_JSON_TREE) != 0 && shape->kind == MS_SHAPE_ALTERNATIVE) {
    return encode_tree_here(state, shape, slot, depth);
  }
  const uint8_t *value = ms_shape_resolve(shape, slot);
  switch (shape->kind) {
  case MS_SHAPE_BOOL: w_text(state->writer, *value ? "true" : "false"); return WRITTEN;
  case MS_SHAPE_UINT:
    if (shape->size == 8) w_uint(state->writer, ms_shape_read_unsigned(shape, value));
    else w_int(state->writer, (int64_t)ms_shape_read_unsigned(shape, value));
    return WRITTEN;
  case MS_SHAPE_INT: w_int(state->writer, ms_shape_read_signed(shape, value)); return WRITTEN;
  case MS_SHAPE_FLOAT:
    if (shape->size == 4) w_float(state->writer, (double)*AT(float, value), true);
    else w_float(state->writer, *AT(double, value), false);
    return WRITTEN;
  case MS_SHAPE_STRING: w_quoted(state->writer, ms_string_span(AT(MsString, value)), false); return WRITTEN;
  case MS_SHAPE_BYTES: {
    MsString b64 = ms_string_empty();
    encode_b64(AT(MsBytes, value), &b64);
    w_quoted(state->writer, ms_string_span(&b64), false);
    ms_string_release(&b64);
    return WRITTEN;
  }
  case MS_SHAPE_LIST: {
    const MsList *list = AT(MsList, value);
    const MsShape *el = ms_shape_at(state->table, shape->elem);
    const uint8_t *data = list->ptr;
    w_open(state->writer, '[');
    if ((el->flags & (MS_SHAPE_JSON_FORM | MS_SHAPE_BOXED)) == 0) {
      if (el->kind == MS_SHAPE_INT && el->size == 8) {
        const int64_t *vals = AT(int64_t, data);
        for (size_t i = 0; i < list->len; i++) { w_separate(state->writer); w_int(state->writer, vals[i]); }
        w_close(state->writer, ']');
        return WRITTEN;
      }
      if (el->kind == MS_SHAPE_FLOAT && el->size == 8) {
        const double *vals = AT(double, data);
        for (size_t i = 0; i < list->len; i++) { w_separate(state->writer); w_float(state->writer, vals[i], false); }
        w_close(state->writer, ']');
        return WRITTEN;
      }
      if (el->kind == MS_SHAPE_STRING) {
        const MsString *vals = AT(MsString, data);
        for (size_t i = 0; i < list->len; i++) { w_separate(state->writer); w_quoted(state->writer, ms_string_span(&vals[i]), false); }
        w_close(state->writer, ']');
        return WRITTEN;
      }
      if (el->kind == MS_SHAPE_BOOL) {
        for (size_t i = 0; i < list->len; i++) { w_separate(state->writer); w_text(state->writer, data[i] ? "true" : "false"); }
        w_close(state->writer, ']');
        return WRITTEN;
      }
    }
    for (size_t i = 0; i < list->len; i++) encode_item(state, shape->elem, data + i * el->size, depth);
    w_close(state->writer, ']');
    return WRITTEN;
  }
  case MS_SHAPE_SET: {
    const MsMap *map = AT(MsMap, value);
    const MsShape *k = ms_shape_at(state->table, shape->elem);
    const MsMapLayout lo = ms_map_layout_of(k->size, k->align, 0, 1);
    w_open(state->writer, '[');
    for (size_t i = 0; i < map->used; i++) {
      const uint8_t *e = map->slots + i * lo.stride;
      if ((*AT(uint64_t, e) & MS_MAP_LIVE) != 0) encode_item(state, shape->elem, e + lo.key_offset, depth);
    }
    w_close(state->writer, ']');
    return WRITTEN;
  }
  case MS_SHAPE_MAP: {
    const MsShape *k = ms_shape_at(state->table, shape->elem);
    const MsShape *v = ms_shape_at(state->table, shape->value);
    if (!keyable(state->table, k)) return no_form(state);
    const MsMap *map = AT(MsMap, value);
    const MsMapLayout lo = ms_map_layout_of(k->size, k->align, v->size, v->align);
    w_open(state->writer, '{');
    for (size_t i = 0; i < map->used; i++) {
      const uint8_t *e = map->slots + i * lo.stride;
      if ((*AT(uint64_t, e) & MS_MAP_LIVE) == 0) continue;
      if (k->kind == MS_SHAPE_STRING) w_key(state->writer, ms_string_span(AT(MsString, e + lo.key_offset)));
      else if (plain_alt(state->table, k)) {
        const MsShapeMember *which = ms_shape_active_case(state->table, k, ms_shape_resolve(k, e + lo.key_offset));
        w_key(state->writer, ms_span_of_text(ms_shape_text(state->table, which->name)));
      } else {
        MsString kn = ms_string_empty();
        ms_shape_text_at(state->table, shape->elem, e + lo.key_offset, false, &kn);
        w_key(state->writer, ms_string_span(&kn));
        ms_string_release(&kn);
      }
      if (encode(state, shape->value, e + lo.value_offset, depth + 1) == NO_FORM) w_undo(state->writer);
    }
    w_close(state->writer, '}');
    return WRITTEN;
  }
  case MS_SHAPE_OPTIONAL: {
    const uint8_t *payload = ms_shape_some(shape, value);
    if (payload == NULL) { w_text(state->writer, "null"); return WRITTEN; }
    return encode(state, shape->elem, payload, depth + 1);
  }
  case MS_SHAPE_RECORD:
    w_open(state->writer, '{');
    for (uint32_t i = 0; i < shape->count; i++) encode_member(state, ms_shape_member(state->table, shape->first + i), value, depth);
    w_close(state->writer, '}');
    return WRITTEN;
  case MS_SHAPE_ALTERNATIVE: {
    const MsShapeMember *which = ms_shape_active_case(state->table, shape, value);
    const MsSpan name = ms_span_of_text(ms_shape_text(state->table, which->name));
    if (which->count == 0) { w_quoted(state->writer, name, false); return WRITTEN; }
    w_open(state->writer, '{'); w_key(state->writer, name); w_open(state->writer, '{');
    for (uint32_t i = 0; i < which->count; i++) encode_member(state, ms_shape_member(state->table, which->first + i), value, depth);
    w_close(state->writer, '}'); w_close(state->writer, '}');
    return WRITTEN;
  }
  case MS_SHAPE_BIGINT:
  case MS_SHAPE_DECIMAL: {
    MsString digits = ms_string_empty();
    ms_shape_text_at(state->table, shape_idx, value, false, &digits);
    w_number_text(state->writer, &digits);
    ms_string_release(&digits);
    return WRITTEN;
  }
  case MS_SHAPE_OBJECT: {
    const MsObjectCodec *codec = ms_object_codec(ms_shape_text(state->table, shape->name));
    if (codec == NULL) return no_form(state);
    MsString txt = ms_string_empty();
    codec->text(*(const MsObj *const *)(const void *)value, &txt);
    w_quoted(state->writer, ms_string_span(&txt), false);
    ms_string_release(&txt);
    return WRITTEN;
  }
  default: return no_form(state);
  }
}

typedef struct EncodeCall { Encode *state; uint32_t shape_idx; const uint8_t *slot; int depth; int res; } EncodeCall;
static void encode_trampoline(void *arg) {
  EncodeCall *c = arg;
  c->res = encode_here(c->state, c->shape_idx, c->slot, c->depth);
}
static int encode(Encode *state, uint32_t shape_idx, const uint8_t *slot, int depth) {
  if (depth % STACK_CHECK_LEVELS != 0) return encode_here(state, shape_idx, slot, depth);
  EncodeCall c = {.state = state, .shape_idx = shape_idx, .slot = slot, .depth = depth};
  ms_stack_call(encode_trampoline, &c);
  return c.res;
}

uint8_t msstd_json_w_value(void *writer, const MsShapeTable *table, const void *slot) {
  Encode state = {.table = table, .writer = writer};
  return encode(&state, table->image->root, slot, 0) == WRITTEN ? 0 : 1;
}

uint8_t msstd_json_stringify(const MsShapeTable *table, const void *value, uint8_t has_max_bytes,
                             int64_t max_bytes, uint8_t has_indent, int64_t indent, uint8_t strict,
                             uint8_t html_safe, MsString *out) {
  JsonWriter w = {.levels = w.inline_levels, .level_capacity = JSON_INLINE_LEVELS, .html_safe = html_safe != 0};
  size_t limit = SIZE_MAX;
  if (has_max_bytes && max_bytes < 0) w.status = MS_STATUS_INVALID_INPUT;
  else if (has_max_bytes) limit = (uint64_t)max_bytes > SIZE_MAX ? SIZE_MAX : (size_t)max_bytes;
  if (has_indent && indent < 0) w_fail(&w, MS_STATUS_INVALID_INPUT);
  else if (has_indent) w.width = indent > JSON_INDENT_CEILING ? JSON_INDENT_CEILING : (size_t)indent;
  w.limit = limit < MS_STRING_MAX_LENGTH ? limit : MS_STRING_MAX_LENGTH;
  Encode state = {.table = table, .writer = &w};
  const int written = encode(&state, table->image->root, value, 0);
  uint8_t status = MS_STATUS_OK;
  if (written == NO_FORM || (strict != 0 && w.lost)) status = MS_STATUS_INVALID_DATA;
  else if (w.status != MS_STATUS_OK) status = w.status;
  else if (w.depth != 0) status = MS_STATUS_INVALID_DATA;
  else if (w.out.ptr == NULL) *out = ms_string_empty();
  else { *out = msrt_string_from_block(w.out.ptr, w.out.len); w.out = (MsList){0}; }
  ms_list_free(&w.out);
  if (w.levels != w.inline_levels) ms_free(w.levels);
  return status;
}
