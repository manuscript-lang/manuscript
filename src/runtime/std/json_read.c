/* runtime/std/json_read.c: JSON scanner, tree builder, scalar/base64 decoders, and shape deserializer. */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "abi/shape.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/array.h"
#include "base/bytes.h"
#include "base/chars.h"
#include "base/desc.h"
#include "base/fatal.h"
#include "base/list.h"
#include "base/map.h"
#include "base/safe.h"
#include "base/utf8.h"
#include "runtime/core/map.h"
#include "runtime/core/obj.h"
#include "runtime/core/task.h"
#include "runtime/std/bigint.h"
#include "runtime/std/decimal.h"
#include "runtime/std/shape_json.h"
#include "runtime/std/shape_text.h"

enum {
  JSON_DEPTH_CEILING = 100000, MAX_DECODE_DEPTH = 2048, STACK_CHECK_LEVELS = 16,
  KIND_NULL = 0, KIND_BOOL = 1, KIND_NUMBER = 2, KIND_STRING = 3, KIND_ARRAY = 4, KIND_OBJECT = 5,
  WHY_TYPE = 0, WHY_KIND = 1, WHY_MISSING = 2, WHY_UNKNOWN = 3, WHY_VARIANT = 4
};
#define JSON_DECODED ((size_t)SIZE_MAX)
#define BYTES_LOW UINT64_C(0x0101010101010101)
#define BYTES_HIGH UINT64_C(0x8080808080808080)
typedef uint8_t JsonByteVec __attribute__((vector_size(16)));
typedef uint8_t JsonByteVecLoad __attribute__((vector_size(16), aligned(1), may_alias));

typedef struct JsonText { MsSpan bytes; size_t source_offset; } JsonText;
typedef struct JsonLimits { size_t max_depth; size_t max_values; } JsonLimits;
typedef struct JsonStop { size_t at; bool duplicate; } JsonStop;
typedef struct JsonBuf { MsList bytes; size_t limit; } JsonBuf;
typedef struct JsonSinkOps {
  uint8_t (*null)(void *s);
  uint8_t (*boolean)(void *s, bool v);
  uint8_t (*number)(void *s, JsonText t);
  uint8_t (*string)(void *s, JsonText t);
  uint8_t (*key)(void *s, JsonText t);
  uint8_t (*open)(void *s, bool arr);
  uint8_t (*close)(void *s, bool arr);
} JsonSinkOps;

static bool jbuf_append(JsonBuf *b, MsSpan s) {
  size_t need = 0;
  if (!ms_size_add(b->bytes.len, s.len, &need) || need > b->limit) return false;
  ms_list_reserve(&b->bytes, 1, s.len);
  if (s.len != 0) memcpy(b->bytes.ptr + b->bytes.len, s.ptr, s.len);
  b->bytes.len = need;
  return true;
}

static bool parse_budget(uint8_t has, int64_t val, size_t *out) {
  *out = SIZE_MAX;
  if (!has) return true;
  if (val < 0 || (uint64_t)val > SIZE_MAX) return false;
  *out = (size_t)val;
  return true;
}

static uint8_t json_limits(size_t len, uint8_t has_b, int64_t max_b, uint8_t has_d, int64_t max_d,
                           uint8_t has_v, int64_t max_v, JsonLimits *out) {
  size_t bytes = 0;
  JsonLimits lim = {0};
  if (!parse_budget(has_b, max_b, &bytes) || !parse_budget(has_d, max_d, &lim.max_depth) ||
      !parse_budget(has_v, max_v, &lim.max_values)) return MS_STATUS_INVALID_INPUT;
  if (len > bytes || len > MS_STRING_MAX_LENGTH) return MS_STATUS_LIMIT_EXCEEDED;
  if (lim.max_depth > JSON_DEPTH_CEILING) lim.max_depth = JSON_DEPTH_CEILING;
  *out = lim;
  return MS_STATUS_OK;
}

/* ---- RFC 8259 scanner ---- */

typedef struct Scanner {
  MsSpan text; size_t pos; size_t count; JsonLimits limits; bool limit_hit; bool duplicate;
  const JsonSinkOps *ops; void *sink; JsonBuf scratch; uint8_t *open; size_t open_len; size_t open_cap;
} Scanner;

static inline bool find_special(MsSpan t, size_t from, size_t *at) {
  const uint8_t *const p = t.ptr; const size_t n = t.len; size_t i = from;
  if (n - i >= 16) {
    const JsonByteVec zero = {0}, v_c = zero + 0x20u, v_q = zero + (uint8_t)'"', v_b = zero + (uint8_t)'\\';
    for (; i + 16 <= n; i += 16) {
      const JsonByteVec v = *(const JsonByteVecLoad *)(p + i), hit = (v < v_c) | (v == v_q) | (v == v_b);
      uint64_t h[2]; __builtin_memcpy(h, &hit, 16);
      if ((h[0] | h[1]) != 0) {
        *at = h[0] != 0 ? i + (size_t)__builtin_ctzll(h[0]) / 8 : i + 8 + (size_t)__builtin_ctzll(h[1]) / 8;
        return true;
      }
    }
  }
  for (; i < n; i++) if (p[i] < 0x20 || p[i] == '"' || p[i] == '\\') { *at = i; return true; }
  return false;
}

static inline size_t swar_run(uint64_t cond_high_bits) {
  return cond_high_bits == 0 ? 8 : (size_t)__builtin_ctzll(cond_high_bits) / 8;
}

static void skip_space_run(Scanner *sc) {
  const uint8_t *t = sc->text.ptr; const size_t len = sc->text.len; size_t p = sc->pos;
  for (;;) {
    while (p < len && (t[p] == '\n' || t[p] == '\r' || t[p] == '\t')) p++;
    size_t run = 0;
    do {
      if (p + 8 <= len) {
        const uint64_t d = ms_load64(t + p) ^ (BYTES_LOW * ' ');
        run = swar_run((((d & ~BYTES_HIGH) + ~BYTES_HIGH) | d) & BYTES_HIGH);
      } else { run = 0; while (p + run < len && t[p + run] == ' ') run++; }
      p += run;
    } while (run == 8);
    if (p >= len || (t[p] != '\n' && t[p] != '\r' && t[p] != '\t')) break;
  }
  sc->pos = p;
}

static inline void skip_space(Scanner *sc) {
  const size_t p = sc->pos, len = sc->text.len;
  if (p < len) {
    const uint8_t c = sc->text.ptr[p];
    if (c > ' ') return;
    if (c == ' ' && p + 1 < len && sc->text.ptr[p + 1] > ' ') { sc->pos = p + 1; return; }
  }
  skip_space_run(sc);
}

static inline bool scan_digits(MsSpan t, size_t *pos) {
  const size_t start = *pos; size_t i = start;
  while (i + 8 <= t.len) {
    const uint64_t sh = ms_load64(t.ptr + i) ^ (BYTES_LOW * 0x30);
    const size_t run = swar_run(((sh + BYTES_LOW * 0x76) | sh) & BYTES_HIGH);
    i += run;
    if (run < 8) { *pos = i; return i > start; }
  }
  while (i < t.len && ms_ascii_is_digit(t.ptr[i])) i++;
  *pos = i;
  return i > start;
}

static inline bool scan_number(MsSpan t, size_t *pos) {
  if (*pos < t.len && t.ptr[*pos] == '-') (*pos)++;
  if (*pos >= t.len) return false;
  if (t.ptr[*pos] == '0') (*pos)++; else if (!scan_digits(t, pos)) return false;
  if (*pos < t.len && t.ptr[*pos] == '.') { (*pos)++; if (!scan_digits(t, pos)) return false; }
  if (*pos < t.len && (t.ptr[*pos] == 'e' || t.ptr[*pos] == 'E')) {
    (*pos)++; if (*pos < t.len && (t.ptr[*pos] == '+' || t.ptr[*pos] == '-')) (*pos)++;
    if (!scan_digits(t, pos)) return false;
  }
  return true;
}

static bool hex4(MsSpan t, size_t at, uint32_t *out) {
  size_t end = 0; if (!ms_size_add(at, 4, &end) || end > t.len) return false;
  uint32_t v = 0;
  for (size_t i = at; i < end; i++) { uint32_t d = 0; if (!ms_hex_digit_value(t.ptr[i], &d)) return false; v = (v << 4) | d; }
  *out = v; return true;
}
static bool is_hi(uint32_t u) { return u >= 0xD800 && u <= 0xDBFF; }
static bool is_lo(uint32_t u) { return u >= 0xDC00 && u <= 0xDFFF; }

static bool decode_u_escape(MsSpan t, size_t *pos, uint32_t *out) {
  uint32_t u = 0, lo = 0;
  if (!hex4(t, *pos + 1, &u) || is_lo(u)) return false;
  *pos += 4;
  if (is_hi(u)) {
    if (*pos + 2 >= t.len || t.ptr[*pos + 1] != '\\' || t.ptr[*pos + 2] != 'u' ||
        !hex4(t, *pos + 3, &lo) || !is_lo(lo)) return false;
    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
    *pos += 6;
  }
  *out = u; return true;
}

static bool read_string(Scanner *sc, JsonText *out) {
  const size_t start = sc->pos + 1; size_t end = 0;
  if (!find_special(sc->text, start, &end)) return false;
  if (sc->text.ptr[end] == '"') {
    sc->pos = end + 1; *out = (JsonText){ms_span_of(sc->text.ptr + start, end - start), start}; return true;
  }
  sc->scratch.bytes.len = 0;
  if (!jbuf_append(&sc->scratch, ms_span_of(sc->text.ptr + start, end - start))) return false;
  size_t at = end;
  for (;;) {
    const uint8_t ch = sc->text.ptr[at];
    if (ch == '"') { sc->pos = at + 1; *out = (JsonText){ms_span_of(sc->scratch.bytes.ptr, sc->scratch.bytes.len), JSON_DECODED}; return true; }
    if (ch != '\\') return false;
    sc->pos = at + 1; if (sc->pos >= sc->text.len) return false;
    const uint8_t e = sc->text.ptr[sc->pos];
    const uint8_t s = e=='"'||e=='\\'||e=='/' ? e : e=='b'?'\b' : e=='f'?'\f' : e=='n'?'\n' : e=='r'?'\r' : e=='t'?'\t' : 0;
    if (s != 0) {
      sc->pos++; if (!jbuf_append(&sc->scratch, ms_span_of(&s, 1))) return false;
    } else {
      uint32_t u = 0; if (e != 'u' || !decode_u_escape(sc->text, &sc->pos, &u)) return false;
      uint8_t enc[4] = {0}; const size_t w = ms_utf8_encode(u, enc); sc->pos++;
      if (!jbuf_append(&sc->scratch, ms_span_of(enc, w))) return false;
    }
    at = sc->pos; size_t next = 0;
    if (!find_special(sc->text, at, &next) || !jbuf_append(&sc->scratch, ms_span_of(sc->text.ptr + at, next - at))) return false;
    at = next;
  }
}

static uint8_t member_key(Scanner *sc) {
  skip_space(sc); JsonText k = {0};
  if (sc->pos >= sc->text.len || sc->text.ptr[sc->pos] != '"' || !read_string(sc, &k)) return MS_STATUS_INVALID_DATA;
  skip_space(sc);
  if (sc->pos >= sc->text.len || sc->text.ptr[sc->pos] != ':') return MS_STATUS_INVALID_DATA;
  sc->pos++; return sc->ops->key(sc->sink, k);
}

static bool unicode_valid(MsSpan t) {
  bool in_s = false;
  for (size_t i = 0; i < t.len; i++) {
    const uint8_t c = t.ptr[i];
    if (c == '"') in_s = !in_s;
    else if (in_s && c == '\\') {
      if (++i >= t.len) return false;
      uint32_t u = 0;
      if (t.ptr[i] == 'u' && !decode_u_escape(t, &i, &u)) return false;
    }
  }
  return true;
}

static uint8_t scan_doc(Scanner *sc) {
  for (;;) {
    if (++sc->count > sc->limits.max_values) { sc->limit_hit = true; return MS_STATUS_LIMIT_EXCEEDED; }
    skip_space(sc);
    if (sc->pos >= sc->text.len) return MS_STATUS_INVALID_DATA;
    const uint8_t c = sc->text.ptr[sc->pos]; uint8_t st = MS_STATUS_INVALID_DATA;
    if (c == '[' || c == '{') {
      if (sc->open_len + 1 > sc->limits.max_depth) { sc->limit_hit = true; return MS_STATUS_LIMIT_EXCEEDED; }
      sc->pos++; skip_space(sc);
      const bool arr = c == '[';
      if ((st = sc->ops->open(sc->sink, arr)) != MS_STATUS_OK) return st;
      if (sc->pos < sc->text.len && sc->text.ptr[sc->pos] == (arr ? ']' : '}')) {
        sc->pos++; st = sc->ops->close(sc->sink, arr);
      } else {
        if (!arr && (st = member_key(sc)) != MS_STATUS_OK) return st;
        void *items = sc->open;
        if (!ms_array_reserve(&items, &sc->open_cap, sc->open_len + 1, 1)) return MS_STATUS_LIMIT_EXCEEDED;
        sc->open = items; sc->open[sc->open_len++] = c; continue;
      }
    } else if (c == 'n' || c == 't' || c == 'f') {
      const MsSpan pref = ms_span_of_text(c == 'n' ? "null" : c == 't' ? "true" : "false");
      if (ms_span_starts_with(ms_span_of(sc->text.ptr + sc->pos, sc->text.len - sc->pos), pref)) {
        sc->pos += pref.len; st = c == 'n' ? sc->ops->null(sc->sink) : sc->ops->boolean(sc->sink, c == 't');
      }
    } else if (c == '"') {
      JsonText str = {0}; if (read_string(sc, &str)) st = sc->ops->string(sc->sink, str);
    } else if (c == '-' || (c >= '0' && c <= '9')) {
      const size_t s = sc->pos;
      if (scan_number(sc->text, &sc->pos)) st = sc->ops->number(sc->sink, (JsonText){ms_span_of(sc->text.ptr + s, sc->pos - s), s});
    }
    if (st != MS_STATUS_OK) return st;
    while (sc->open_len > 0) {
      const uint8_t opener = sc->open[sc->open_len - 1]; skip_space(sc);
      if (sc->pos >= sc->text.len) return MS_STATUS_INVALID_DATA;
      const uint8_t sep = sc->text.ptr[sc->pos++];
      if (sep == (opener == '[' ? ']' : '}')) {
        sc->open_len--; st = sc->ops->close(sc->sink, opener == '[');
        sc->duplicate = st == MS_STATUS_INVALID_DATA;
        if (st != MS_STATUS_OK) return st; continue;
      }
      if (sep != ',') return MS_STATUS_INVALID_DATA;
      if (opener == '{' && (st = member_key(sc)) != MS_STATUS_OK) return st;
      break;
    }
    if (sc->open_len == 0 && (sc->pos == 0 || (sc->text.ptr[sc->pos - 1] != ',' && sc->text.ptr[sc->pos - 1] != ':'))) return MS_STATUS_OK;
  }
}

static uint8_t json_scan(MsSpan text, JsonLimits lim, const JsonSinkOps *ops, void *sink, JsonStop *stop) {
  Scanner sc = {.text = text, .limits = lim, .ops = ops, .sink = sink, .scratch = {.limit = MS_STRING_MAX_LENGTH}};
  uint8_t st = scan_doc(&sc);
  if (st == MS_STATUS_OK) { skip_space(&sc); st = sc.pos == text.len ? MS_STATUS_OK : MS_STATUS_INVALID_DATA; }
  ms_list_free(&sc.scratch.bytes); ms_free(sc.open);
  *stop = (JsonStop){sc.pos, sc.duplicate};
  if (st == MS_STATUS_OK) return MS_STATUS_OK;
  return (sc.limit_hit || st == MS_STATUS_LIMIT_EXCEEDED) && unicode_valid(text) ? MS_STATUS_LIMIT_EXCEEDED : MS_STATUS_INVALID_DATA;
}

static void json_explain(MsSpan text, JsonStop stop, MsString *out) {
  size_t at = stop.at < text.len ? stop.at : text.len;
  while (at > 0 && at < text.len && ms_utf8_is_continuation(text.ptr[at])) at--;
  size_t nl = 0, ls = 0;
  for (size_t i = 0; i < at; i++) if (text.ptr[i] == '\n') { nl++; ls = i + 1; }
  const size_t line = nl + 1, col = ms_utf8_count(text.ptr + ls, at - ls) + 1;
  char msg[128]; int len = 0;
  if (stop.duplicate) len = snprintf(msg, sizeof msg, "line %zu, column %zu: duplicate object key", line, col);
  else if (at == text.len) len = snprintf(msg, sizeof msg, "line %zu, column %zu: unexpected end of input", line, col);
  else {
    const MsRune r = ms_utf8_decode(text.ptr + at, text.len - at);
    len = (r.rune < 0x20 || (r.rune >= 0x7F && r.rune <= 0x9F))
        ? snprintf(msg, sizeof msg, "line %zu, column %zu: unexpected character U+%04X", line, col, (unsigned)r.rune)
        : snprintf(msg, sizeof msg, "line %zu, column %zu: unexpected character `%.*s`", line, col, (int)r.width, (const char *)text.ptr + at);
  }
  *out = ms_string_from_span(ms_span_of((const uint8_t *)msg, len > 0 ? (size_t)len : 0));
}

/* ---- tree builder (JsonValue) ---- */

typedef struct Mark { size_t values; size_t keys; } Mark;
typedef struct TreeBuilder {
  const MsTypeDesc *desc; JsonCtorFn ctor; size_t size;
  uint8_t *values; size_t v_len, v_cap;
  MsString *keys; size_t k_len, k_cap;
  Mark *marks; size_t m_len, m_cap;
} TreeBuilder;

static uint8_t tree_push_val(TreeBuilder *b, int64_t kind, uint8_t *pay) {
  void *v = b->values;
  if (!ms_array_reserve(&v, &b->v_cap, b->v_len + 1, b->size)) return MS_STATUS_LIMIT_EXCEEDED;
  b->values = v; (void)b->ctor(kind, pay, b->values + b->v_len * b->size); b->v_len++; return MS_STATUS_OK;
}
static uint8_t tree_null(void *s) { return tree_push_val(s, KIND_NULL, NULL); }
static uint8_t tree_bool(void *s, bool v) { uint8_t b = v ? 1 : 0; return tree_push_val(s, KIND_BOOL, &b); }
static uint8_t tree_num(void *s, JsonText t) { MsString str = ms_string_from_span(t.bytes); return tree_push_val(s, KIND_NUMBER, (uint8_t *)&str); }
static uint8_t tree_str(void *s, JsonText t) { MsString str = ms_string_from_span(t.bytes); return tree_push_val(s, KIND_STRING, (uint8_t *)&str); }
static uint8_t tree_key(void *s, JsonText t) {
  TreeBuilder *b = s; void *k = b->keys;
  if (!ms_array_reserve(&k, &b->k_cap, b->k_len + 1, sizeof *b->keys)) return MS_STATUS_LIMIT_EXCEEDED;
  b->keys = k; b->keys[b->k_len++] = ms_string_from_span(t.bytes); return MS_STATUS_OK;
}
static uint8_t tree_open(void *s, bool arr) {
  TreeBuilder *b = s; void *m = b->marks; (void)arr;
  if (!ms_array_reserve(&m, &b->m_cap, b->m_len + 1, sizeof *b->marks)) return MS_STATUS_LIMIT_EXCEEDED;
  b->marks = m; b->marks[b->m_len++] = (Mark){b->v_len, b->k_len}; return MS_STATUS_OK;
}
static uint8_t tree_close(void *s, bool arr) {
  TreeBuilder *b = s; const Mark mk = b->marks[--b->m_len];
  if (arr) {
    const size_t n = b->v_len - mk.values; MsList list = {0}; size_t bytes = 0;
    if (n > 0) {
      if (!ms_size_mul(n, b->size, &bytes)) return MS_STATUS_LIMIT_EXCEEDED;
      list.ptr = ms_alloc(bytes); memcpy(list.ptr, b->values + mk.values * b->size, bytes); list.len = list.cap = n;
    }
    b->v_len = mk.values; return tree_push_val(b, KIND_ARRAY, (uint8_t *)&list);
  }
  const size_t n = b->k_len - mk.keys; MsMap map = {0}; uint8_t st = MS_STATUS_OK;
  msrt_map_new(&map); msrt_map_stamp(&map, &ms_desc_string);
  if (n > 0) msrt_map_reserve(&map, &ms_desc_string, b->desc, (int64_t)n);
  for (size_t i = 0; i < n && st == MS_STATUS_OK; i++) {
    if (!ms_map_insert_if_absent(&map, &ms_desc_string, b->desc, (uint8_t *)&b->keys[mk.keys + i],
                                 b->values + (mk.values + i) * b->size)) {
      for (size_t j = i; j < n; j++) {
        ms_slot_drop(&ms_desc_string, (uint8_t *)&b->keys[mk.keys + j]);
        ms_slot_drop(b->desc, b->values + (mk.values + j) * b->size);
      }
      msrt_map_drop(&map, &ms_desc_string, b->desc); st = MS_STATUS_INVALID_DATA;
    }
  }
  b->k_len = mk.keys; b->v_len = mk.values;
  return st == MS_STATUS_OK ? tree_push_val(b, KIND_OBJECT, (uint8_t *)&map) : st;
}
static const JsonSinkOps tree_ops = {tree_null, tree_bool, tree_num, tree_str, tree_key, tree_open, tree_close};

static void tree_free(TreeBuilder *b) {
  for (size_t i = 0; i < b->v_len; i++) ms_slot_drop(b->desc, b->values + i * b->size);
  for (size_t i = 0; i < b->k_len; i++) ms_slot_drop(&ms_desc_string, (uint8_t *)&b->keys[i]);
  ms_free(b->values); ms_free(b->keys); ms_free(b->marks);
}

uint8_t msstd_json_parse_tree(const MsString *text, uint8_t has_b, int64_t max_b, uint8_t has_d, int64_t max_d,
                              uint8_t has_v, int64_t max_v, const MsTypeDesc *desc, JsonCtorFn ctor, uint8_t *out,
                              MsString *err) {
  if (err != NULL) *err = ms_string_empty();
  const MsSpan src = ms_string_span(text); JsonLimits lim = {0};
  const uint8_t ls = json_limits(src.len, has_b, max_b, has_d, max_d, has_v, max_v, &lim);
  if (ls != MS_STATUS_OK) return ls;
  if (desc->align > 8 || desc->size % 8 != 0 || desc->size == 0) return MS_STATUS_FAILED;
  TreeBuilder b = {.desc = desc, .ctor = ctor, .size = desc->size}; JsonStop stop = {0};
  const uint8_t st = json_scan(src, lim, &tree_ops, &b, &stop);
  if (st == MS_STATUS_OK && b.v_len == 1 && b.m_len == 0) { memcpy(out, b.values, b.size); b.v_len = 0; tree_free(&b); return MS_STATUS_OK; }
  tree_free(&b);
  if (st == MS_STATUS_OK) return MS_STATUS_FAILED;
  if (st == MS_STATUS_INVALID_DATA && err != NULL) json_explain(src, stop, err);
  return st;
}

/* ---- arena document for typed decode ---- */

typedef struct JsonNode { uint8_t kind; uint32_t first; uint32_t count; } JsonNode;
typedef struct JsonMember { uint32_t k_off; uint32_t k_len; uint32_t val; } JsonMember;
typedef struct Frame { bool arr; size_t start; } Frame;
typedef struct JsonDoc {
  JsonBuf text;
  JsonNode *nodes; size_t nodes_len, nodes_cap;
  uint32_t *items; size_t items_len, items_cap;
  JsonMember *members; size_t members_len, members_cap;
  bool has_err; uint32_t err_node; uint8_t err_code; MsString err_text;
  uint32_t *pending; size_t pending_len, pending_cap;
  JsonMember *open_m; size_t open_m_len, open_m_cap;
  Frame *frames; size_t frames_len, frames_cap;
  uint32_t root;
} JsonDoc;

#define DOC_PUSH(d, f, v) \
  (ms_array_reserve((void **)&(d)->f, &(d)->f##_cap, (d)->f##_len + 1, sizeof *(d)->f) ? ((d)->f[(d)->f##_len++] = (v), true) : false)

static uint8_t doc_add(JsonDoc *d, JsonNode node) {
  if (!ms_array_reserve((void **)&d->nodes, &d->nodes_cap, d->nodes_len + 1, sizeof *d->nodes) || d->nodes_len >= UINT32_MAX) return MS_STATUS_LIMIT_EXCEEDED;
  const uint32_t id = (uint32_t)d->nodes_len; d->nodes[d->nodes_len++] = node;
  if (d->frames_len == 0) { d->root = id; return MS_STATUS_OK; }
  if (d->frames[d->frames_len - 1].arr) return DOC_PUSH(d, pending, id) ? MS_STATUS_OK : MS_STATUS_LIMIT_EXCEEDED;
  d->open_m[d->open_m_len - 1].val = id; return MS_STATUS_OK;
}
static bool doc_span(JsonDoc *d, JsonText t, uint32_t *off) {
  if (t.source_offset != JSON_DECODED) { *off = (uint32_t)t.source_offset; return true; }
  if (d->text.bytes.len > UINT32_MAX || !jbuf_append(&d->text, t.bytes)) return false;
  *off = (uint32_t)(d->text.bytes.len - t.bytes.len); return true;
}
static uint8_t doc_null(void *s) { return doc_add(s, (JsonNode){.kind = KIND_NULL}); }
static uint8_t doc_bool(void *s, bool v) { return doc_add(s, (JsonNode){.kind = KIND_BOOL, .first = v}); }
static uint8_t doc_text(void *s, uint8_t k, JsonText t) {
  uint32_t off = 0; if (!doc_span(s, t, &off) || t.bytes.len > UINT32_MAX) return MS_STATUS_LIMIT_EXCEEDED;
  return doc_add(s, (JsonNode){k, off, (uint32_t)t.bytes.len});
}
static uint8_t doc_num(void *s, JsonText t) { return doc_text(s, KIND_NUMBER, t); }
static uint8_t doc_str(void *s, JsonText t) { return doc_text(s, KIND_STRING, t); }
static uint8_t doc_key(void *s, JsonText t) {
  uint32_t off = 0; if (!doc_span(s, t, &off) || t.bytes.len > UINT32_MAX) return MS_STATUS_LIMIT_EXCEEDED;
  return DOC_PUSH((JsonDoc *)s, open_m, ((JsonMember){off, (uint32_t)t.bytes.len, 0})) ? MS_STATUS_OK : MS_STATUS_LIMIT_EXCEEDED;
}
static uint8_t doc_open(void *s, bool arr) {
  JsonDoc *d = s; return DOC_PUSH(d, frames, ((Frame){arr, arr ? d->pending_len : d->open_m_len})) ? MS_STATUS_OK : MS_STATUS_LIMIT_EXCEEDED;
}

static bool k_eq(const JsonDoc *d, const JsonMember *a, const JsonMember *b) {
  return ms_span_equal(ms_span_of(d->text.bytes.ptr + a->k_off, a->k_len), ms_span_of(d->text.bytes.ptr + b->k_off, b->k_len));
}
static uint64_t k_hash(const JsonDoc *d, const JsonMember *m) {
  const uint8_t *k = d->text.bytes.ptr + m->k_off; const size_t n = m->k_len; uint64_t f = 0, l = 0;
  if (n >= 8) { f = ms_load64(k); l = ms_load64(k + n - 8); }
  else if (n >= 4) { f = ms_load32(k); l = ms_load32(k + n - 4); }
  else if (n > 0) { f = k[0]; l = (uint64_t)k[n - 1] | ((uint64_t)k[n / 2] << 8); }
  const uint64_t mix = (f ^ ((l << 29) | (l >> 35)) ^ n) * UINT64_C(0x9E3779B97F4A7C15);
  return mix ^ (mix >> 32);
}

static bool has_dup(const JsonDoc *d, const JsonMember *ms, size_t n) {
  if (n <= 4) {
    for (size_t i = 1; i < n; i++) for (size_t j = 0; j < i; j++) if (k_eq(d, &ms[i], &ms[j])) return true;
    return false;
  }
  size_t sz = 4; while (sz < n * 2) sz *= 2;
  uint32_t stk[128], *tbl = sz > 128 ? ms_alloc_zeroed(sz * sizeof *tbl) : stk;
  if (tbl == stk) memset(stk, 0, sz * sizeof *tbl);
  bool dup = false;
  for (size_t i = 0; i < n && !dup; i++) {
    size_t sl = (size_t)k_hash(d, &ms[i]) & (sz - 1);
    while (tbl[sl] != 0) { if (k_eq(d, &ms[tbl[sl] - 1], &ms[i])) { dup = true; break; } sl = (sl + 1) & (sz - 1); }
    tbl[sl] = (uint32_t)i + 1;
  }
  if (tbl != stk) ms_free(tbl);
  return dup;
}

static uint8_t doc_close(void *s, bool arr) {
  JsonDoc *d = s; const Frame fr = d->frames[--d->frames_len];
  JsonNode node = {.kind = arr ? KIND_ARRAY : KIND_OBJECT};
  if (arr) {
    const size_t n = d->pending_len - fr.start;
    if (!ms_array_reserve((void **)&d->items, &d->items_cap, d->items_len + n, sizeof *d->items)) return MS_STATUS_LIMIT_EXCEEDED;
    node.first = (uint32_t)d->items_len; node.count = (uint32_t)n;
    if (n > 0) memcpy(d->items + d->items_len, d->pending + fr.start, n * sizeof *d->items);
    d->items_len += n; d->pending_len = fr.start;
  } else {
    const size_t n = d->open_m_len - fr.start; const JsonMember *ms = d->open_m + fr.start;
    if (has_dup(d, ms, n)) return MS_STATUS_INVALID_DATA;
    if (!ms_array_reserve((void **)&d->members, &d->members_cap, d->members_len + n, sizeof *d->members)) return MS_STATUS_LIMIT_EXCEEDED;
    node.first = (uint32_t)d->members_len; node.count = (uint32_t)n;
    if (n > 0) memcpy(d->members + d->members_len, ms, n * sizeof *d->members);
    d->members_len += n; d->open_m_len = fr.start;
  }
  return doc_add(d, node);
}
static const JsonSinkOps doc_ops = {doc_null, doc_bool, doc_num, doc_str, doc_key, doc_open, doc_close};

static void doc_free(JsonDoc *d) {
  ms_list_free(&d->text.bytes);
  ms_free(d->nodes); ms_free(d->items); ms_free(d->members);
  ms_free(d->pending); ms_free(d->open_m); ms_free(d->frames);
  if (d->has_err) ms_string_release(&d->err_text);
}

static inline MsSpan doc_text_span(const JsonDoc *d, uint32_t id) {
  const JsonNode *nd = &d->nodes[id];
  return (nd->kind == KIND_NUMBER || nd->kind == KIND_STRING) ? ms_span_of(d->text.bytes.ptr + nd->first, nd->count) : ms_span_of(NULL, 0);
}
static inline MsSpan doc_key_span(const JsonDoc *d, uint32_t id, uint32_t idx) {
  const JsonMember *m = &d->members[d->nodes[id].first + idx];
  return ms_span_of(d->text.bytes.ptr + m->k_off, m->k_len);
}
static inline uint32_t doc_child(const JsonDoc *d, uint32_t id, uint32_t idx) {
  const JsonNode *nd = &d->nodes[id];
  return nd->kind == KIND_ARRAY ? d->items[nd->first + idx] : d->members[nd->first + idx].val;
}

typedef struct DocShim { MsObj header; const JsonDoc *doc; } DocShim;
static const char *kind_word(uint8_t k) {
  static const char *const w[] = {"null", "boolean", "number", "string", "array", "object"};
  return k <= KIND_OBJECT ? w[k] : "value";
}

static void format_mismatch(const JsonDoc *d, MsString *out) {
  typedef struct Pf { uint32_t nd; uint32_t next; } Pf;
  Pf *stk = NULL; size_t dep = 0, cap = 0; bool found = d->root == d->err_node;
  if (!found && ms_array_reserve((void **)&stk, &cap, 1, sizeof *stk)) stk[dep++] = (Pf){d->root, 0};
  while (!found && dep > 0) {
    Pf *top = &stk[dep - 1]; const JsonNode *nd = &d->nodes[top->nd];
    const uint32_t cnt = (nd->kind == KIND_ARRAY || nd->kind == KIND_OBJECT) ? nd->count : 0;
    if (top->next >= cnt) { dep--; continue; }
    const uint32_t child = doc_child(d, top->nd, top->next++);
    if (!ms_array_reserve((void **)&stk, &cap, dep + 1, sizeof *stk)) break;
    stk[dep++] = (Pf){child, 0}; found = child == d->err_node;
  }
  JsonBuf msg = {.limit = MS_STRING_MAX_LENGTH};
  bool ok = d->has_err && found && jbuf_append(&msg, ms_span_of_text("invalid data: at $"));
  for (size_t lv = 0; ok && lv + 1 < dep; lv++) {
    const Pf *fr = &stk[lv];
    if (d->nodes[fr->nd].kind == KIND_ARRAY) {
      char buf[32]; int n = snprintf(buf, sizeof buf, "[%u]", fr->next - 1);
      ok = jbuf_append(&msg, ms_span_of((const uint8_t *)buf, n > 0 ? (size_t)n : 0));
    } else ok = jbuf_append(&msg, ms_span_of((const uint8_t *)".", 1)) && jbuf_append(&msg, doc_key_span(d, fr->nd, fr->next - 1));
  }
  ms_free(stk);
  if (ok) {
    const MsSpan det = ms_string_span(&d->err_text); const char *fnd = kind_word(d->nodes[d->err_node].kind);
    ok = jbuf_append(&msg, ms_span_of_text(": "));
    if (d->err_code == WHY_TYPE) ok = ok && jbuf_append(&msg, ms_span_of_text(fnd)) && jbuf_append(&msg, ms_span_of_text(" does not fit ")) && jbuf_append(&msg, det);
    else if (d->err_code == WHY_KIND) ok = ok && jbuf_append(&msg, ms_span_of_text("expected ")) && jbuf_append(&msg, det) && jbuf_append(&msg, ms_span_of_text(", found ")) && jbuf_append(&msg, ms_span_of_text(fnd));
    else if (d->err_code == WHY_MISSING) ok = ok && jbuf_append(&msg, ms_span_of_text("missing field \"")) && jbuf_append(&msg, det) && jbuf_append(&msg, ms_span_of_text("\""));
    else if (d->err_code == WHY_UNKNOWN) ok = ok && jbuf_append(&msg, ms_span_of_text("unknown field"));
    else ok = ok && jbuf_append(&msg, ms_span_of_text(fnd)) && jbuf_append(&msg, ms_span_of_text(" is not a known variant"));
  }
  *out = ok ? ms_string_from_span(ms_span_of(msg.bytes.ptr, msg.bytes.len)) : ms_string_static(ms_span_of_text("invalid data"));
  ms_list_free(&msg.bytes);
}

/* ---- typed deserializer ---- */

typedef struct Decode { const MsShapeTable *table; JsonDoc *doc; bool strict; } Decode;
static bool decode(Decode *st, uint32_t shape_idx, uint32_t id, uint8_t *slot, int depth);

static bool mismatch(const Decode *st, uint32_t id, uint8_t code, const char *txt) {
  JsonDoc *d = st->doc; if (d->has_err) ms_string_release(&d->err_text);
  d->has_err = true; d->err_node = id; d->err_code = code; d->err_text = ms_string_from_span(ms_span_of_text(txt));
  return false;
}
static const char *type_name(const Decode *st, const MsShape *s) {
  if (s->name != MS_SHAPE_NONE) return ms_shape_text(st->table, s->name);
  switch (s->kind) {
  case MS_SHAPE_BOOL: return "Bool"; case MS_SHAPE_INT: return "Int"; case MS_SHAPE_UINT: return "UInt";
  case MS_SHAPE_FLOAT: return "Float"; case MS_SHAPE_STRING: return "String"; case MS_SHAPE_BYTES: return "Bytes";
  case MS_SHAPE_LIST: return "List"; case MS_SHAPE_MAP: return "Map"; case MS_SHAPE_SET: return "Set";
  default: return "value";
  }
}
static bool misfit(const Decode *st, uint32_t id, const MsShape *s) { return mismatch(st, id, WHY_TYPE, type_name(st, s)); }
static bool expect_kind(const Decode *st, uint32_t id, uint8_t k) { return st->doc->nodes[id].kind == k || mismatch(st, id, WHY_KIND, kind_word(k)); }

static const MsTypeDesc pod_1 = {.size = 1, .align = 1, .kind = MS_KIND_POD};
static const MsTypeDesc pod_2 = {.size = 2, .align = 2, .kind = MS_KIND_POD};
static const MsTypeDesc pod_4 = {.size = 4, .align = 4, .kind = MS_KIND_POD};

static const MsTypeDesc *desc_of(const Decode *st, uint32_t shape_idx) {
  const MsShapeHook *hk = ms_shape_hook(st->table, shape_idx);
  if (hk != NULL && hk->desc != NULL) return hk->desc;
  const MsShape *s = ms_shape_at(st->table, shape_idx);
  switch (s->kind) {
  case MS_SHAPE_BOOL: return &ms_desc_bool;
  case MS_SHAPE_INT:
  case MS_SHAPE_UINT: return s->size == 8 ? &ms_desc_int : s->size == 4 ? &pod_4 : s->size == 2 ? &pod_2 : &pod_1;
  case MS_SHAPE_FLOAT: return s->size == 4 ? &ms_desc_float32 : &ms_desc_float;
  case MS_SHAPE_STRING: return &ms_desc_string;
  case MS_SHAPE_BYTES: return &ms_desc_bytes;
  default: ms_fatal(MS_FATAL_INVARIANT, "a shape table lacks a type descriptor");
  }
}

static void drop_slot(const Decode *st, uint32_t shape_idx, uint8_t *slot) {
  const MsShape *s = ms_shape_at(st->table, shape_idx);
  if (s->kind == MS_SHAPE_VOID) return;
  MsOwnSlot own; const uint8_t *val = ms_own_gather(&own, st->table, s, slot);
  ms_slot_drop(desc_of(st, shape_idx), (uint8_t *)(uintptr_t)val); ms_own_done(&own);
}

static bool parse_u64_span(MsSpan s, bool *neg, uint64_t *mag) {
  size_t i = 0; *neg = false;
  if (i < s.len && (s.ptr[i] == '+' || s.ptr[i] == '-')) { *neg = s.ptr[i] == '-'; i++; }
  if (i == s.len) return false;
  uint64_t v = 0;
  for (; i < s.len; i++) { if (!ms_ascii_is_digit(s.ptr[i]) || v > (UINT64_MAX - (uint64_t)(s.ptr[i] - '0')) / 10) return false; v = v * 10 + (uint64_t)(s.ptr[i] - '0'); }
  *mag = v; return true;
}
static bool parse_i64_span(MsSpan s, int64_t *out) {
  bool neg = false; uint64_t mag = 0; if (!parse_u64_span(s, &neg, &mag)) return false;
  if (mag > (neg ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX)) return false;
  *out = neg ? (int64_t)(0 - mag) : (int64_t)mag; return true;
}
static void store_i64(const MsShape *s, uint8_t *slot, int64_t v) {
  if (s->size == 1) { int8_t n = (int8_t)v; memcpy(slot, &n, 1); }
  else if (s->size == 2) { int16_t n = (int16_t)v; memcpy(slot, &n, 2); }
  else if (s->size == 4) { int32_t n = (int32_t)v; memcpy(slot, &n, 4); }
  else memcpy(slot, &v, 8);
}

static bool parse_float_span(MsSpan s, bool single, double *out) {
  size_t i = 0, w = 0, f = 0;
  if (i < s.len && (s.ptr[i] == '+' || s.ptr[i] == '-')) i++;
  while (i < s.len && ms_ascii_is_digit(s.ptr[i])) { i++; w++; }
  if (i < s.len && s.ptr[i] == '.') { i++; while (i < s.len && ms_ascii_is_digit(s.ptr[i])) { i++; f++; } }
  if (w + f == 0) return false;
  if (i < s.len && (s.ptr[i] == 'e' || s.ptr[i] == 'E')) {
    i++; if (i < s.len && (s.ptr[i] == '+' || s.ptr[i] == '-')) i++;
    size_t e = 0; while (i < s.len && ms_ascii_is_digit(s.ptr[i])) { i++; e++; }
    if (e == 0) return false;
  }
  if (i != s.len) return false;
  char stk[64], *cp = s.len < sizeof stk ? stk : ms_alloc(s.len + 1);
  memcpy(cp, s.ptr, s.len); cp[s.len] = '\0';
  const double val = single ? (double)strtof(cp, NULL) : strtod(cp, NULL); /* NOLINT(cert-err34-c) */
  if (cp != stk) ms_free(cp);
  if (!isfinite(val)) return false;
  *out = val; return true;
}

static int b64_val(uint8_t c) {
  return (c >= 'A' && c <= 'Z') ? c - 'A' : (c >= 'a' && c <= 'z') ? c - 'a' + 26
       : (c >= '0' && c <= '9') ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
}

static bool decode_b64(MsSpan in, MsBytes *out) {
  *out = (MsBytes){0}; size_t pad = 0;
  while (pad < in.len && in.ptr[in.len - 1 - pad] == '=') pad++;
  if (pad > 2 || in.len % 4 != 0) return false;
  const size_t n = in.len - pad, dlen = (in.len / 4) * 3 - pad;
  if (dlen == 0) return true;
  uint8_t *dst = ms_alloc(dlen); size_t i = 0, w = 0;
  for (; i + 4 <= n; i += 4, w += 3) {
    const int a = b64_val(in.ptr[i]), b = b64_val(in.ptr[i + 1]), c = b64_val(in.ptr[i + 2]), d = b64_val(in.ptr[i + 3]);
    if (a < 0 || b < 0 || c < 0 || d < 0) { ms_free(dst); return false; }
    const uint32_t g = ((uint32_t)a << 18) | ((uint32_t)b << 12) | ((uint32_t)c << 6) | (uint32_t)d;
    dst[w] = (uint8_t)(g >> 16); dst[w + 1] = (uint8_t)(g >> 8); dst[w + 2] = (uint8_t)g;
  }
  const size_t rem = n - i;
  if (rem == 2) {
    const int a = b64_val(in.ptr[i]), b = b64_val(in.ptr[i + 1]);
    if (a < 0 || b < 0 || (b & 0x0f) != 0) { ms_free(dst); return false; }
    dst[w] = (uint8_t)((a << 2) | (b >> 4));
  } else if (rem == 3) {
    const int a = b64_val(in.ptr[i]), b = b64_val(in.ptr[i + 1]), c = b64_val(in.ptr[i + 2]);
    if (a < 0 || b < 0 || c < 0 || (c & 0x03) != 0) { ms_free(dst); return false; }
    dst[w] = (uint8_t)((a << 2) | (b >> 4)); dst[w + 1] = (uint8_t)((b << 4) | (c >> 2));
  }
  out->ptr = dst; out->len = out->cap = dlen; return true;
}

static void write_alt_tag(const MsShape *s, uint8_t *base, uint32_t tag) {
  if ((s->flags & MS_SHAPE_BYTE_TAG) != 0) *(base + s->extra) = (uint8_t)tag;
  else { int64_t t = (int64_t)tag; memcpy(base + s->extra, &t, sizeof t); }
}

static int64_t find_member(const MsShapeTable *tbl, uint32_t first, uint32_t cnt, MsSpan name) {
  for (uint32_t i = 0; i < cnt; i++) {
    if (ms_span_equal(ms_span_of_text(ms_shape_text(tbl, ms_shape_member(tbl, first + i)->name)), name)) return (int64_t)i;
  }
  return -1;
}

static bool decode_fields(Decode *st, uint32_t first, uint32_t cnt, uint32_t id, uint8_t *base, int depth) {
  const JsonNode *nd = &st->doc->nodes[id];
  if (st->strict) {
    for (uint32_t i = 0; i < nd->count; i++) {
      if (find_member(st->table, first, cnt, doc_key_span(st->doc, id, i)) < 0) return mismatch(st, id, WHY_UNKNOWN, "");
    }
  }
  for (uint32_t i = 0; i < cnt; i++) {
    const MsShapeMember *f = ms_shape_member(st->table, first + i);
    const MsShape *fs = ms_shape_at(st->table, f->shape);
    uint8_t *slot = base + (int32_t)f->offset;
    const MsSpan fname = ms_span_of_text(ms_shape_text(st->table, f->name));
    int64_t found = -1;
    for (uint32_t j = 0; j < nd->count; j++) if (ms_span_equal(doc_key_span(st->doc, id, j), fname)) { found = (int64_t)j; break; }
    bool built = true;
    if (found >= 0) built = decode(st, f->shape, doc_child(st->doc, id, (uint32_t)found), slot, depth + 1);
    else if ((f->flags & MS_SHAPE_MEMBER_DEFAULT) != 0 && st->table->defaults != NULL) st->table->defaults[first + i](slot, base);
    else if (fs->kind != MS_SHAPE_OPTIONAL && fs->kind != MS_SHAPE_VOID) built = mismatch(st, id, WHY_MISSING, ms_shape_text(st->table, f->name));
    if (!built) {
      for (uint32_t done = 0; done < i; done++) {
        const MsShapeMember *e = ms_shape_member(st->table, first + done);
        drop_slot(st, e->shape, base + (int32_t)e->offset);
      }
      return false;
    }
  }
  return true;
}

static uint32_t json_to_tree(TreeBuilder *b, const JsonDoc *doc, uint32_t id) {
  const JsonNode *nd = &doc->nodes[id];
  if (nd->kind == KIND_NULL) return tree_null(b);
  if (nd->kind == KIND_BOOL) return tree_bool(b, nd->first != 0);
  if (nd->kind == KIND_NUMBER || nd->kind == KIND_STRING) {
    const JsonText view = {.bytes = doc_text_span(doc, id)};
    return nd->kind == KIND_NUMBER ? tree_num(b, view) : tree_str(b, view);
  }
  const bool arr = nd->kind == KIND_ARRAY; uint8_t res = tree_open(b, arr);
  for (uint32_t i = 0; i < nd->count && res == MS_STATUS_OK; i++) {
    if (!arr) res = tree_key(b, (JsonText){.bytes = doc_key_span(doc, id, i)});
    if (res == MS_STATUS_OK) res = (uint8_t)json_to_tree(b, doc, doc_child(doc, id, i));
  }
  return res == MS_STATUS_OK ? tree_close(b, arr) : res;
}

typedef struct DecodeCall { Decode *st; uint32_t shape_idx; uint32_t id; uint8_t *slot; int depth; bool res; } DecodeCall;
static bool decode_here(Decode *st, uint32_t shape_idx, uint32_t id, uint8_t *slot, int depth);
static void decode_trampoline(void *arg) { DecodeCall *c = arg; c->res = decode_here(c->st, c->shape_idx, c->id, c->slot, c->depth); }
static bool decode(Decode *st, uint32_t shape_idx, uint32_t id, uint8_t *slot, int depth) {
  if (depth == 0 || depth % STACK_CHECK_LEVELS != 0) return decode_here(st, shape_idx, id, slot, depth);
  DecodeCall c = {st, shape_idx, id, slot, depth, false}; ms_stack_call(decode_trampoline, &c); return c.res;
}

static bool decode_map(Decode *st, const MsShape *s, uint32_t id, uint8_t *slot, int depth) {
  if (!expect_kind(st, id, KIND_OBJECT)) return false;
  const MsTypeDesc *kd = desc_of(st, s->elem), *vd = desc_of(st, s->value);
  const MsShape *ks = ms_shape_at(st->table, s->elem);
  const uint32_t cnt = st->doc->nodes[id].count;
  MsMap map = {0}; ms_map_reserve(&map, kd, vd, cnt);
  uint8_t *k_sl = ms_alloc_zeroed(kd->size > 0 ? kd->size : 1);
  uint8_t *v_sl = ms_alloc_zeroed(vd->size > 0 ? vd->size : 1);
  bool ok = true;
  for (uint32_t i = 0; i < cnt && ok; i++) {
    const MsSpan kn = doc_key_span(st->doc, id, i); memset(k_sl, 0, kd->size); bool named = false;
    if (ks->kind == MS_SHAPE_STRING) { const MsString kstr = ms_string_from_span(kn); memcpy(k_sl, &kstr, sizeof kstr); named = true; }
    else if (ks->kind == MS_SHAPE_INT) { int64_t kv = 0; if (parse_i64_span(kn, &kv)) { store_i64(ks, k_sl, kv); named = true; } }
    else if (ks->kind == MS_SHAPE_BOOL && (ms_span_is_text(kn, "true") || ms_span_is_text(kn, "false"))) { *k_sl = ms_span_is_text(kn, "true") ? 1 : 0; named = true; }
    else if (ks->kind == MS_SHAPE_ALTERNATIVE) {
      const int64_t idx = find_member(st->table, ks->first, ks->count, kn);
      if (idx >= 0) { const MsShapeMember *wh = ms_shape_member(st->table, ks->first + (uint32_t)idx); if (wh->count == 0) { write_alt_tag(ks, k_sl, wh->tag); named = true; } }
    }
    if (!named) { ok = misfit(st, id, s); break; }
    memset(v_sl, 0, vd->size);
    if (!decode(st, s->value, doc_child(st->doc, id, i), v_sl, depth + 1)) { drop_slot(st, s->elem, k_sl); ok = false; }
    else if (!ms_map_insert_if_absent(&map, kd, vd, k_sl, v_sl)) { drop_slot(st, s->elem, k_sl); drop_slot(st, s->value, v_sl); ok = misfit(st, id, s); }
  }
  ms_free(k_sl); ms_free(v_sl);
  if (!ok) { ms_map_drop(&map, kd, vd); return false; }
  memcpy(slot, &map, sizeof map); return true;
}

static bool decode_here(Decode *st, uint32_t shape_idx, uint32_t id, uint8_t *slot, int depth) {
  const MsShape *s = ms_shape_at(st->table, shape_idx);
  if (depth >= MAX_DECODE_DEPTH) return misfit(st, id, s);
  const MsShapeHook *hk = ms_shape_hook(st->table, shape_idx);
  if ((s->flags & MS_SHAPE_JSON_FORM) != 0 && hk != NULL && hk->json_decode != NULL) {
    MsOwnSlot own; uint8_t *target = ms_own_target(&own, s, slot); const DocShim shim = {.doc = st->doc};
    const bool ok = hk->json_decode(&shim, id, target) == 0;
    if (ok) ms_own_scatter(&own, st->table, s, slot); ms_own_done(&own); return ok || misfit(st, id, s);
  }
  if ((s->flags & MS_SHAPE_JSON_TREE) != 0 && hk != NULL && hk->tree_ctor != NULL && hk->desc != NULL) {
    if (hk->desc->align > 8 || hk->desc->size % 8 != 0 || hk->desc->size == 0) return misfit(st, id, s);
    TreeBuilder tb = {.desc = hk->desc, .ctor = hk->tree_ctor, .size = hk->desc->size};
    const bool ok = json_to_tree(&tb, st->doc, id) == MS_STATUS_OK && tb.v_len == 1 && tb.m_len == 0;
    if (ok) { memcpy(slot, tb.values, tb.size); tb.v_len = 0; }
    tree_free(&tb); return ok || misfit(st, id, s);
  }
  switch (s->kind) {
  case MS_SHAPE_BOOL:
    if (!expect_kind(st, id, KIND_BOOL)) return false;
    *slot = st->doc->nodes[id].first != 0 ? 1 : 0; return true;
  case MS_SHAPE_INT:
  case MS_SHAPE_UINT: {
    if (!expect_kind(st, id, KIND_NUMBER)) return false;
    const MsSpan sp = doc_text_span(st->doc, id);
    if (s->kind == MS_SHAPE_UINT && s->size == 8) {
      bool neg = false; uint64_t mag = 0;
      if ((sp.len > 0 && sp.ptr[0] == '-') || !parse_u64_span(sp, &neg, &mag)) return misfit(st, id, s);
      store_i64(s, slot, (int64_t)mag); return true;
    }
    int64_t v = 0; if (!parse_i64_span(sp, &v)) return misfit(st, id, s);
    if (s->size < 8) {
      const int bits = (int)s->size * 8;
      const int64_t lo = s->kind == MS_SHAPE_UINT ? 0 : -((int64_t)1 << (bits - 1));
      const int64_t hi = s->kind == MS_SHAPE_UINT ? ((int64_t)1 << bits) - 1 : ((int64_t)1 << (bits - 1)) - 1;
      if (v < lo || v > hi) return misfit(st, id, s);
    }
    store_i64(s, slot, v); return true;
  }
  case MS_SHAPE_FLOAT: {
    if (!expect_kind(st, id, KIND_NUMBER)) return false;
    double v = 0; if (!parse_float_span(doc_text_span(st->doc, id), s->size == 4, &v)) return misfit(st, id, s);
    if (s->size == 4) { float n = (float)v; memcpy(slot, &n, 4); } else memcpy(slot, &v, 8);
    return true;
  }
  case MS_SHAPE_STRING: {
    if (!expect_kind(st, id, KIND_STRING)) return false;
    const MsString str = ms_string_from_span(doc_text_span(st->doc, id)); memcpy(slot, &str, sizeof str); return true;
  }
  case MS_SHAPE_BYTES: {
    if (!expect_kind(st, id, KIND_STRING)) return false;
    MsBytes bytes = {0}; if (!decode_b64(doc_text_span(st->doc, id), &bytes)) return misfit(st, id, s);
    memcpy(slot, &bytes, sizeof bytes); return true;
  }
  case MS_SHAPE_LIST: {
    if (!expect_kind(st, id, KIND_ARRAY)) return false;
    const MsTypeDesc *el = desc_of(st, s->elem); const uint32_t cnt = st->doc->nodes[id].count;
    MsList list = {0}; ms_list_reserve(&list, el->size, cnt);
    for (uint32_t i = 0; i < cnt; i++) {
      uint8_t *item = ms_list_slot(&list, el, i); memset(item, 0, el->size);
      if (!decode(st, s->elem, doc_child(st->doc, id, i), item, depth + 1)) { ms_list_drop_desc(&list, el); return false; }
      list.len = i + 1;
    }
    memcpy(slot, &list, sizeof list); return true;
  }
  case MS_SHAPE_SET: {
    if (!expect_kind(st, id, KIND_ARRAY)) return false;
    const MsTypeDesc *key = desc_of(st, s->elem); const uint32_t cnt = st->doc->nodes[id].count;
    MsMap map = {0}; ms_map_reserve(&map, key, NULL, cnt); uint8_t *item = ms_alloc_zeroed(key->size > 0 ? key->size : 1);
    for (uint32_t i = 0; i < cnt; i++) {
      memset(item, 0, key->size);
      if (!decode(st, s->elem, doc_child(st->doc, id, i), item, depth + 1)) { ms_map_drop(&map, key, NULL); ms_free(item); return false; }
      ms_map_insert(&map, key, NULL, item, NULL);
    }
    ms_free(item); memcpy(slot, &map, sizeof map); return true;
  }
  case MS_SHAPE_MAP: return decode_map(st, s, id, slot, depth);
  case MS_SHAPE_OPTIONAL: {
    if (st->doc->nodes[id].kind == KIND_NULL) return true;
    const bool nullable = (s->flags & MS_SHAPE_NULLABLE) != 0;
    if ((s->flags & MS_SHAPE_HEAP_PAYLOAD) != 0) {
      uint8_t *blk = ms_alloc_zeroed(ms_shape_at(st->table, s->elem)->size);
      if (!decode(st, s->elem, id, blk, depth + 1)) { ms_free(blk); return false; }
      memcpy(slot, &blk, sizeof blk); return true;
    }
    if (!decode(st, s->elem, id, nullable ? slot : slot + (int32_t)s->extra, depth + 1)) return false;
    if (!nullable) *slot = 1; return true;
  }
  case MS_SHAPE_RECORD:
  case MS_SHAPE_ALTERNATIVE: {
    const bool boxed = (s->flags & MS_SHAPE_BOXED) != 0;
    uint8_t *base = boxed ? ms_alloc_zeroed(s->value > 0 ? s->value : 1) : slot; bool ok = false;
    if (s->kind == MS_SHAPE_RECORD) ok = expect_kind(st, id, KIND_OBJECT) && decode_fields(st, s->first, s->count, id, base, depth);
    else {
      const uint8_t kd = st->doc->nodes[id].kind; int64_t idx = -1; uint32_t pay = 0; bool has_pay = false;
      if (kd == KIND_STRING) idx = find_member(st->table, s->first, s->count, doc_text_span(st->doc, id));
      else if (kd == KIND_OBJECT && st->doc->nodes[id].count == 1) { pay = doc_child(st->doc, id, 0); has_pay = true; idx = find_member(st->table, s->first, s->count, doc_key_span(st->doc, id, 0)); }
      if (idx < 0) ok = mismatch(st, id, WHY_VARIANT, "");
      else {
        const MsShapeMember *wh = ms_shape_member(st->table, s->first + (uint32_t)idx);
        if ((wh->count == 0) == has_pay) ok = misfit(st, id, s);
        else if (!has_pay || (expect_kind(st, pay, KIND_OBJECT) && decode_fields(st, wh->first, wh->count, pay, base, depth))) { write_alt_tag(s, base, wh->tag); ok = true; }
      }
    }
    if (!boxed) return ok;
    if (!ok) { ms_free(base); return false; }
    memcpy(slot, &base, sizeof base); return true;
  }
  case MS_SHAPE_DECIMAL:
  case MS_SHAPE_BIGINT: {
    if (!expect_kind(st, id, KIND_NUMBER)) return false;
    const MsString txt = ms_string_view(doc_text_span(st->doc, id)); uint8_t res = MS_STATUS_OK;
    if (s->kind == MS_SHAPE_DECIMAL) res = msstd_decimal_parse(&txt, (MsDecimal *)(void *)slot);
    else { MsBigCell *big = NULL; res = ms_bigint_parse_dec(&txt, &big); if (res == MS_STATUS_OK) memcpy(slot, &big, sizeof big); }
    return res == MS_STATUS_OK || misfit(st, id, s);
  }
  case MS_SHAPE_OBJECT: {
    const MsObjectCodec *codec = ms_object_codec(ms_shape_text(st->table, s->name));
    if (codec == NULL) return misfit(st, id, s);
    if (!expect_kind(st, id, KIND_STRING)) return false;
    const MsString txt = ms_string_from_span(doc_text_span(st->doc, id)); MsObj *obj = NULL;
    const uint8_t res = codec->parse(&txt, &obj); ms_string_release((MsString *)(uintptr_t)&txt);
    if (res != MS_STATUS_OK) return misfit(st, id, s);
    memcpy(slot, &obj, sizeof obj); return true;
  }
  default: return misfit(st, id, s);
  }
}

uint8_t msstd_json_decode(const MsShapeTable *table, const MsString *text, uint8_t has_b, int64_t max_b,
                          uint8_t has_d, int64_t max_d, uint8_t has_v, int64_t max_v, uint8_t ignore_unknown,
                          void *out, MsString *err) {
  if (err != NULL) *err = ms_string_empty();
  const MsSpan src = ms_string_span(text); JsonLimits lim = {0};
  const uint8_t ls = json_limits(src.len, has_b, max_b, has_d, max_d, has_v, max_v, &lim);
  if (ls != MS_STATUS_OK) return ls;
  JsonDoc doc = {.text = {.limit = MS_STRING_MAX_LENGTH}}; JsonStop stop = {0};
  uint8_t st = jbuf_append(&doc.text, src) ? json_scan(src, lim, &doc_ops, &doc, &stop) : MS_STATUS_LIMIT_EXCEEDED;
  if (st != MS_STATUS_OK) { if (st == MS_STATUS_INVALID_DATA && err != NULL) json_explain(src, stop, err); doc_free(&doc); return st; }
  memset(out, 0, ms_shape_at(table, table->image->root)->size);
  Decode dec = {.table = table, .doc = &doc, .strict = ignore_unknown == 0};
  if (!decode(&dec, table->image->root, doc.root, out, 0)) { if (err != NULL) format_mismatch(&doc, err); st = MS_STATUS_INVALID_DATA; }
  doc_free(&doc); return st;
}
