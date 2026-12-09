/* runtime/std/shape.c: shape-driven text formatting, equality, hashing, JSON ABI bridge, and PCRE2 refbox wrapper. */
#ifndef PCRE2_CODE_UNIT_WIDTH
#define PCRE2_CODE_UNIT_WIDTH 8
#endif
#include <pcre2.h>
#include <stdatomic.h>
#include <string.h>
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/fatal.h"
#include "base/hash.h"
#include "base/list.h"
#include "base/map.h"
#include "base/strbuild.h"
#include "runtime/core/alloc.h"
#include "runtime/core/map.h"
#include "runtime/core/string.h"
#include "runtime/std/shape_text.h"

enum { MAX_TEXT_DEPTH = 64, MAX_EQ_DEPTH = 256 };
#define AT(type, address) ((const type *)(const void *)(address))
typedef const void *MsConstPtr;
typedef struct Text {
  const MsShapeTable *table;
  MsStrBuild out;
  bool repr;
} Text;

static _Atomic(const MsShapeBigIntOps *) g_bigint_ops;
void ms_shape_set_bigint(const MsShapeBigIntOps *ops) {
  atomic_store_explicit(&g_bigint_ops, ops, memory_order_release);
}
static void emit(Text *t, uint32_t shape_idx, const uint8_t *slot, int depth, bool nested);
static void append_owned(Text *t, MsString *piece) {
  ms_strbuild_append_string(&t->out, piece);
  ms_string_release(piece);
}
static void emit_element(Text *t, uint32_t shape_idx, const uint8_t *slot, int depth) {
  if (depth + 1 >= MAX_TEXT_DEPTH) {
    ms_strbuild_append_text(&t->out, "...");
    return;
  }
  emit(t, shape_idx, slot, depth + 1, true);
}
static MsMapLayout map_layout(const MsShapeTable *table, const MsShape *shape) {
  const MsShape *k = ms_shape_at(table, shape->elem),
                *v = shape->kind == MS_SHAPE_MAP ? ms_shape_at(table, shape->value) : NULL;
  return ms_map_layout_of(k->size, k->align, v != NULL ? v->size : 0, v != NULL ? v->align : 1);
}
static bool field_before(const MsShapeTable *table, uint32_t first, uint32_t a, uint32_t b) {
  const int cmp = ms_span_compare(ms_span_of_text(ms_shape_text(table, ms_shape_member(table, first + a)->name)),
                                  ms_span_of_text(ms_shape_text(table, ms_shape_member(table, first + b)->name)));
  return cmp < 0 || (cmp == 0 && a < b);
}
static void emit_fields(Text *t, uint32_t first, uint32_t count, const uint8_t *base, bool labeled, int depth) {
  ms_strbuild_append_byte(&t->out, '(');
  uint32_t stack_order[32], *order = NULL;
  if (!t->repr && count > 1) {
    order = count <= MS_COUNT_OF(stack_order) ? stack_order : ms_alloc((size_t)count * sizeof *order);
    for (uint32_t i = 0; i < count; i++) order[i] = i;
    for (uint32_t i = 1; i < count; i++) {
      const uint32_t key = order[i];
      uint32_t j = i;
      while (j > 0 && field_before(t->table, first, key, order[j - 1])) {
        order[j] = order[j - 1];
        j--;
      }
      order[j] = key;
    }
  }
  for (uint32_t pos = 0; pos < count; pos++) {
    if (pos > 0) ms_strbuild_append_text(&t->out, ", ");
    const MsShapeMember *f = ms_shape_member(t->table, first + (order != NULL ? order[pos] : pos));
    if (labeled) {
      ms_strbuild_append_text(&t->out, ms_shape_text(t->table, f->name));
      ms_strbuild_append_text(&t->out, ": ");
    }
    emit_element(t, f->shape, ms_shape_member_at(base, f), depth);
  }
  if (order != NULL && order != stack_order) ms_free(order);
  ms_strbuild_append_byte(&t->out, ')');
}
static void emit(Text *t, uint32_t shape_idx, const uint8_t *slot, int depth, bool nested) {
  const MsShape *shape = ms_shape_at(t->table, shape_idx);
  const MsShapeHook *hook = ms_shape_hook(t->table, shape_idx);
  switch (shape->kind) {
    case MS_SHAPE_VOID: ms_strbuild_append_text(&t->out, "void"); return;
    case MS_SHAPE_BOOL: ms_strbuild_append_text(&t->out, *slot != 0 ? "true" : "false"); return;
    case MS_SHAPE_INT:
    case MS_SHAPE_UINT:
    case MS_SHAPE_FLOAT: {
      MsString piece = ms_string_empty();
      if (shape->kind == MS_SHAPE_UINT)
        msrt_uint_to_string((int64_t)ms_shape_read_unsigned(shape, slot), &piece);
      else if (shape->kind == MS_SHAPE_INT)
        msrt_int_to_string(ms_shape_read_signed(shape, slot), &piece);
      else if (shape->size == 4)
        msrt_float32_to_string((double)*AT(float, slot), &piece);
      else
        msrt_float_to_string(*AT(double, slot), &piece);
      append_owned(t, &piece);
      return;
    }
    case MS_SHAPE_STRING: {
      const MsString *s = AT(MsString, slot);
      if (t->repr) {
        MsString q = ms_string_empty();
        msrt_string_quote(s, &q);
        append_owned(t, &q);
      } else if (nested && ms_string_length(s) == 0)
        ms_strbuild_append_text(&t->out, "\"\"");
      else
        ms_strbuild_append_string(&t->out, s);
      return;
    }
    case MS_SHAPE_FUNCTION: ms_strbuild_append_text(&t->out, "[function]"); return;
    case MS_SHAPE_OBJECT: ms_strbuild_append_text(&t->out, "[object]"); return;
    default: break;
  }
  const uint8_t *value = ms_shape_resolve(shape, slot);
  if ((shape->flags & MS_SHAPE_TEXT_FORM) != 0 && hook != NULL && hook->to_text != NULL) {
    MsString piece = ms_string_empty();
    MsOwnSlot own;
    hook->to_text(ms_own_gather(&own, t->table, shape, slot), &piece);
    ms_own_done(&own);
    append_owned(t, &piece);
    return;
  }
  if ((shape->flags & MS_SHAPE_NAME_ONLY) != 0) {
    ms_strbuild_append_text(&t->out, ms_shape_text(t->table, shape->name));
    return;
  }
  switch (shape->kind) {
    case MS_SHAPE_LIST: {
      const MsList *list = AT(MsList, value);
      const MsShape *el = ms_shape_at(t->table, shape->elem);
      ms_strbuild_append_byte(&t->out, '[');
      for (size_t i = 0; i < list->len; i++) {
        if (i > 0) ms_strbuild_append_text(&t->out, ", ");
        emit_element(t, shape->elem, (const uint8_t *)list->ptr + i * el->size, depth);
      }
      ms_strbuild_append_byte(&t->out, ']');
      return;
    }
    case MS_SHAPE_BYTES: {
      const MsList *b = AT(MsList, value);
      const uint8_t *d = b->ptr;
      ms_strbuild_append_text(&t->out, t->repr ? "Bytes([" : "Bytes(");
      for (size_t i = 0; i < b->len; i++) {
        if (i > 0) ms_strbuild_append_text(&t->out, ", ");
        ms_strbuild_append_u64(&t->out, d[i]);
      }
      ms_strbuild_append_text(&t->out, t->repr ? "])" : ")");
      return;
    }
    case MS_SHAPE_MAP:
    case MS_SHAPE_SET: {
      const bool is_map = shape->kind == MS_SHAPE_MAP;
      const MsMap *map = AT(MsMap, value);
      const MsMapLayout lo = map_layout(t->table, shape);
      ms_strbuild_append_text(&t->out, is_map ? "Map(" : "Set(");
      bool first = true;
      for (size_t i = 0; i < map->used; i++) {
        const uint8_t *e = map->slots + i * lo.stride;
        if ((*AT(uint64_t, e) & MS_MAP_LIVE) == 0) continue;
        if (!first) ms_strbuild_append_text(&t->out, ", ");
        first = false;
        emit_element(t, shape->elem, e + lo.key_offset, depth);
        if (is_map) {
          ms_strbuild_append_text(&t->out, ": ");
          emit_element(t, shape->value, e + lo.value_offset, depth);
        }
      }
      ms_strbuild_append_byte(&t->out, ')');
      return;
    }
    case MS_SHAPE_OPTIONAL: {
      const uint8_t *p = ms_shape_some(shape, value);
      if (p == NULL) {
        ms_strbuild_append_text(&t->out, "null");
        return;
      }
      ms_strbuild_append_text(&t->out, "some(");
      emit_element(t, shape->elem, p, depth);
      ms_strbuild_append_byte(&t->out, ')');
      return;
    }
    case MS_SHAPE_RECORD:
      ms_strbuild_append_text(&t->out, ms_shape_text(t->table, shape->name));
      emit_fields(t, shape->first, shape->count, value, true, depth);
      return;
    case MS_SHAPE_ALTERNATIVE: {
      const MsShapeMember *which = ms_shape_active_case(t->table, shape, value);
      const char *tname = ms_shape_text(t->table, shape->name);
      const MsSpan nm = ms_span_of_text(tname), res = ms_span_of_text("Result");
      const bool is_result = nm.len >= res.len && __builtin_memcmp(nm.ptr, res.ptr, res.len) == 0 &&
                             (nm.len == res.len || nm.ptr[res.len] == '[');
      if (!t->repr && !is_result) {
        ms_strbuild_append_text(&t->out, tname);
        ms_strbuild_append_byte(&t->out, '.');
      }
      ms_strbuild_append_text(&t->out, ms_shape_text(t->table, which->name));
      if (which->count > 0) emit_fields(t, which->first, which->count, value, t->repr, depth);
      return;
    }
    case MS_SHAPE_BIGINT: {
      const MsShapeBigIntOps *ops = atomic_load_explicit(&g_bigint_ops, memory_order_acquire);
      MsString digits = ms_string_empty();
      if (ops != NULL && ops->text != NULL) ops->text(*AT(MsConstPtr, slot), &digits);
      append_owned(t, &digits);
      return;
    }
    default: ms_strbuild_append_text(&t->out, ms_shape_text(t->table, shape->name)); return;
  }
}
void ms_shape_text_at(const MsShapeTable *table, uint32_t shape, const void *value, bool repr, MsString *out) {
  Text t = {.table = table, .out = ms_strbuild_new(), .repr = repr};
  emit(&t, shape, value, 0, false);
  *out = ms_strbuild_finish(&t.out);
  ms_strbuild_free(&t.out);
}
void ms_shape_text_of(const MsShapeTable *table, const void *value, bool repr, MsString *out) {
  ms_shape_text_at(table, table->image->root, value, repr, out);
}
void msstd_test_repr(const MsShapeTable *table, const void *value, MsString *out) {
  ms_shape_text_of(table, value, true, out);
}
void msstd_value_text(const MsShapeTable *table, const void *value, MsString *out) {
  ms_shape_text_of(table, value, false, out);
}
void msstd_value_to_string(const MsShapeTable *table, const void *value, MsString *out) {
  ms_shape_text_of(table, value, false, out);
}

static bool same_bytes(const uint8_t *a, const uint8_t *b, size_t n) {
  return n == 0 || __builtin_memcmp(a, b, n) == 0;
}
static bool equal_at(const MsShapeTable *table, uint32_t shape_idx, const uint8_t *a, const uint8_t *b, int depth);
static const uint8_t *find_entry(const MsShapeTable *table, const MsShape *shape, const MsMap *map,
                                 const MsMapLayout *lo, const uint8_t *key, uint64_t hash, int depth) {
  if (map->index != NULL) {
    for (size_t pos = ms_table_home(map, hash);; pos = (pos + 1) & map->mask) {
      const uint64_t w = map->index[pos];
      if (w == 0) return NULL;
      if (w != MS_MAP_INDEX_REMOVED && ((w ^ hash) >> 32) == 0) {
        const uint8_t *e = ms_table_entry(map, lo, (size_t)((uint32_t)w - 1U));
        if (ms_table_entry_hash(e) == hash && equal_at(table, shape->elem, e + lo->key_offset, key, depth + 1))
          return e;
      }
    }
  }
  for (size_t i = 0; i < map->used; i++) {
    const uint8_t *e = map->slots + i * lo->stride;
    if ((*AT(uint64_t, e) & MS_MAP_LIVE) != 0 && equal_at(table, shape->elem, e + lo->key_offset, key, depth + 1))
      return e;
  }
  return NULL;
}
static bool equal_fields(const MsShapeTable *table, uint32_t first, uint32_t count, const uint8_t *a, const uint8_t *b,
                         int depth) {
  for (uint32_t i = 0; i < count; i++) {
    const MsShapeMember *f = ms_shape_member(table, first + i);
    if (!equal_at(table, f->shape, ms_shape_member_at(a, f), ms_shape_member_at(b, f), depth + 1)) return false;
  }
  return true;
}
static bool equal_at(const MsShapeTable *table, uint32_t shape_idx, const uint8_t *a, const uint8_t *b, int depth) {
  const MsShape *shape = ms_shape_at(table, shape_idx);
  if (depth > MAX_EQ_DEPTH) return false;
  switch (shape->kind) {
    case MS_SHAPE_VOID: return true;
    case MS_SHAPE_BOOL:
    case MS_SHAPE_INT:
    case MS_SHAPE_UINT: return same_bytes(a, b, shape->size);
    case MS_SHAPE_FLOAT: return shape->size == 4 ? *AT(float, a) == *AT(float, b) : *AT(double, a) == *AT(double, b);
    case MS_SHAPE_STRING: return ms_span_equal(ms_string_span(AT(MsString, a)), ms_string_span(AT(MsString, b)));
    default: break;
  }
  const uint8_t *l = ms_shape_resolve(shape, a), *r = ms_shape_resolve(shape, b);
  switch (shape->kind) {
    case MS_SHAPE_BYTES: {
      const MsList *x = AT(MsList, l), *y = AT(MsList, r);
      return x->len == y->len && same_bytes(x->ptr, y->ptr, x->len);
    }
    case MS_SHAPE_LIST: {
      const MsList *x = AT(MsList, l), *y = AT(MsList, r);
      const MsShape *el = ms_shape_at(table, shape->elem);
      if (x->len != y->len) return false;
      for (size_t i = 0; i < x->len; i++)
        if (!equal_at(table, shape->elem, (const uint8_t *)x->ptr + i * el->size,
                      (const uint8_t *)y->ptr + i * el->size, depth + 1))
          return false;
      return true;
    }
    case MS_SHAPE_MAP:
    case MS_SHAPE_SET: {
      const bool is_map = shape->kind == MS_SHAPE_MAP;
      const MsMap *x = AT(MsMap, l), *y = AT(MsMap, r);
      if (x->len != y->len) return false;
      const MsMapLayout lo = map_layout(table, shape);
      for (size_t i = 0; i < x->used; i++) {
        const uint8_t *e = x->slots + i * lo.stride;
        const uint64_t h = ms_table_entry_hash(e);
        if ((h & MS_MAP_LIVE) == 0) continue;
        const uint8_t *o = find_entry(table, shape, y, &lo, e + lo.key_offset, h, depth);
        if (o == NULL ||
            (is_map && !equal_at(table, shape->value, e + lo.value_offset, o + lo.value_offset, depth + 1)))
          return false;
      }
      return true;
    }
    case MS_SHAPE_OPTIONAL: {
      const uint8_t *x = ms_shape_some(shape, l), *y = ms_shape_some(shape, r);
      return (x == NULL || y == NULL) ? x == y : equal_at(table, shape->elem, x, y, depth + 1);
    }
    case MS_SHAPE_RECORD: return equal_fields(table, shape->first, shape->count, l, r, depth);
    case MS_SHAPE_ALTERNATIVE: {
      const MsShapeMember *x = ms_shape_active_case(table, shape, l), *y = ms_shape_active_case(table, shape, r);
      return x == y && equal_fields(table, x->first, x->count, l, r, depth);
    }
    case MS_SHAPE_DECIMAL: return same_bytes(l, r, shape->size);
    case MS_SHAPE_BIGINT: {
      const MsShapeBigIntOps *ops = atomic_load_explicit(&g_bigint_ops, memory_order_acquire);
      const void *ca = *AT(MsConstPtr, l), *cb = *AT(MsConstPtr, r);
      return ops != NULL && ops->equal != NULL ? ops->equal(ca, cb) != 0 : ca == cb;
    }
    default: return l == r;
  }
}
uint8_t msstd_value_equals(const MsShapeTable *table, const void *a, const void *b) {
  return equal_at(table, table->image->root, a, b, 0) ? 1 : 0;
}

static uint64_t hash_at(const MsShapeTable *table, uint32_t shape_idx, const uint8_t *value, int depth);
static uint64_t hash_fields(const MsShapeTable *table, uint32_t first, uint32_t count, const uint8_t *v, uint64_t h,
                            int depth) {
  for (uint32_t i = 0; i < count; i++) {
    const MsShapeMember *f = ms_shape_member(table, first + i);
    h = ms_hash_combine(h, hash_at(table, f->shape, ms_shape_member_at(v, f), depth + 1));
  }
  return h;
}
static uint64_t hash_at(const MsShapeTable *table, uint32_t shape_idx, const uint8_t *value, int depth) {
  const MsShape *shape = ms_shape_at(table, shape_idx);
  if (depth > MAX_EQ_DEPTH) return 0;
  switch (shape->kind) {
    case MS_SHAPE_VOID: return 0;
    case MS_SHAPE_BOOL:
    case MS_SHAPE_INT:
    case MS_SHAPE_UINT: return ms_hash_span(ms_span_of(value, shape->size));
    case MS_SHAPE_FLOAT: {
      const double num = shape->size == 4 ? (double)*AT(float, value) : *AT(double, value), can = num == 0 ? 0.0 : num;
      uint64_t bits = 0;
      __builtin_memcpy(&bits, &can, sizeof bits);
      return ms_hash_int(bits);
    }
    case MS_SHAPE_STRING: return ms_string_hash(AT(MsString, value));
    default: break;
  }
  const uint8_t *res = ms_shape_resolve(shape, value);
  switch (shape->kind) {
    case MS_SHAPE_BYTES: {
      const MsList *b = AT(MsList, res);
      return ms_hash_span(ms_span_of(b->ptr, b->len));
    }
    case MS_SHAPE_LIST: {
      const MsList *list = AT(MsList, res);
      const MsShape *el = ms_shape_at(table, shape->elem);
      uint64_t h = ms_hash_int(list->len);
      for (size_t i = 0; i < list->len; i++)
        h = ms_hash_combine(h, hash_at(table, shape->elem, (const uint8_t *)list->ptr + i * el->size, depth + 1));
      return h;
    }
    case MS_SHAPE_MAP:
    case MS_SHAPE_SET: {
      const bool is_map = shape->kind == MS_SHAPE_MAP;
      const MsMap *map = AT(MsMap, res);
      const MsMapLayout lo = map_layout(table, shape);
      uint64_t sum = 0;
      for (size_t i = 0; i < map->used; i++) {
        const uint8_t *e = map->slots + i * lo.stride;
        if ((*AT(uint64_t, e) & MS_MAP_LIVE) == 0) continue;
        uint64_t one = hash_at(table, shape->elem, e + lo.key_offset, depth + 1);
        if (is_map) one = ms_hash_combine(one, hash_at(table, shape->value, e + lo.value_offset, depth + 1));
        sum += one;
      }
      return ms_hash_combine(ms_hash_int(map->len), sum);
    }
    case MS_SHAPE_OPTIONAL: {
      const uint8_t *s = ms_shape_some(shape, res);
      return s == NULL ? 0 : ms_hash_combine(1, hash_at(table, shape->elem, s, depth + 1));
    }
    case MS_SHAPE_RECORD: return hash_fields(table, shape->first, shape->count, res, 0, depth);
    case MS_SHAPE_ALTERNATIVE: {
      const MsShapeMember *act = ms_shape_active_case(table, shape, res);
      return hash_fields(table, act->first, act->count, res, ms_hash_int((uint64_t)(act - ms_shape_member(table, 0))),
                         depth);
    }
    case MS_SHAPE_DECIMAL: return ms_hash_span(ms_span_of(res, shape->size));
    case MS_SHAPE_BIGINT: {
      const MsShapeBigIntOps *ops = atomic_load_explicit(&g_bigint_ops, memory_order_acquire);
      return ops != NULL && ops->hash != NULL ? ops->hash(*AT(MsConstPtr, res)) : 0;
    }
    default: return ms_hash_int((uint64_t)(uintptr_t)res);
  }
}
int64_t msstd_value_hash(const MsShapeTable *table, const void *value) {
  return (int64_t)hash_at(table, table->image->root, value, 0);
}

typedef struct {
  void *gen, *code, *ctx;
  int64_t slots;
} ReState;
static void *re_alloc(PCRE2_SIZE n, void *u) {
  (void)u;
  return ms_alloc(n);
}
static void re_free(void *p, void *u) {
  (void)u;
  ms_free(p);
}
static void re_drop(void *p, void *c) {
  ReState *s = p;
  if (c != NULL) pcre2_match_data_free((pcre2_match_data *)c);
  pcre2_match_context_free((pcre2_match_context *)s->ctx);
  pcre2_code_free((pcre2_code *)s->code);
  pcre2_general_context_free((pcre2_general_context *)s->gen);
  ms_free(s);
}
void *msstd_re_gen(void);
void *msstd_re_gen(void) { return pcre2_general_context_create(re_alloc, re_free, NULL); }
MsObj *msstd_re_wrap(void *gen, void *code, void *ctx, int64_t slots);
MsObj *msstd_re_wrap(void *gen, void *code, void *ctx, int64_t slots) {
  ReState *s = ms_alloc(sizeof *s);
  *s = (ReState){gen, code, ctx, slots};
  return msrt_refbox_new(s, re_drop);
}

_Static_assert(sizeof(MsShape) == 32 && offsetof(MsShape, elem) == 20 && offsetof(MsShape, value) == 24 &&
                   offsetof(MsShape, extra) == 28,
               "shape");
_Static_assert(sizeof(MsShapeMember) == 32 && offsetof(MsShapeMember, tag) == 12, "member");
_Static_assert(sizeof(MsShapeTable) == 24 && offsetof(MsShapeTable, image) == 0 && offsetof(MsShapeTable, hooks) == 8 &&
                   offsetof(MsShapeTable, defaults) == 16,
               "table");
_Static_assert(sizeof(MsShapeImage) == 32 && offsetof(MsShapeImage, shapes_at) == 4 &&
                   offsetof(MsShapeImage, members_at) == 12 && offsetof(MsShapeImage, strings_at) == 20 &&
                   offsetof(MsShapeImage, root) == 28,
               "image");
_Static_assert(sizeof(MsShapeHook) == 40 && offsetof(MsShapeHook, desc) == 0 && offsetof(MsShapeHook, tree_ctor) == 32,
               "hook");
_Static_assert(sizeof(MsList) == 24 && offsetof(MsList, ptr) == 0 && offsetof(MsList, len) == 8, "list");
_Static_assert(sizeof(MsTypeDesc) == 64 && offsetof(MsTypeDesc, size) == 0 && offsetof(MsTypeDesc, align) == 4, "desc");
_Static_assert(offsetof(MsMap, slots) == 0 && offsetof(MsMap, used) == 24 && MS_MAP_LIVE == (UINT64_C(1) << 63), "map");

// Each Manuscript JSON callback takes one request struct, so the C ABI stays a single
// pointer. Every field is an 8-byte slot; the stdlib mirrors the offsets.
typedef struct JsonWriteReq {
  const void *table, *value;
  int64_t has_max, max_bytes, has_indent, indent, base_depth, strict, html_safe;
  uint8_t *lost_out, *written_out;
  void *out;
} JsonWriteReq;
typedef struct JsonReadReq {
  const void *text;
  int64_t has_b, max_b, has_d, max_d, has_v, max_v;
  const void *table, *desc, *ctor;
  int64_t ignore_unknown;
  void *out, *err;
} JsonReadReq;
_Static_assert(sizeof(JsonWriteReq) == 96 && offsetof(JsonWriteReq, max_bytes) == 24 &&
                   offsetof(JsonWriteReq, indent) == 40 && offsetof(JsonWriteReq, base_depth) == 48 &&
                   offsetof(JsonWriteReq, strict) == 56 && offsetof(JsonWriteReq, html_safe) == 64 &&
                   offsetof(JsonWriteReq, lost_out) == 72 && offsetof(JsonWriteReq, written_out) == 80 &&
                   offsetof(JsonWriteReq, out) == 88,
               "write req");
_Static_assert(sizeof(JsonReadReq) == 104 && offsetof(JsonReadReq, has_b) == 8 && offsetof(JsonReadReq, max_v) == 48 &&
                   offsetof(JsonReadReq, table) == 56 && offsetof(JsonReadReq, desc) == 64 &&
                   offsetof(JsonReadReq, ctor) == 72 && offsetof(JsonReadReq, ignore_unknown) == 80 &&
                   offsetof(JsonReadReq, out) == 88 && offsetof(JsonReadReq, err) == 96,
               "read req");
typedef uint8_t (*JsonWriteCb)(const JsonWriteReq *);
typedef uint8_t (*JsonReadCb)(const JsonReadReq *);
typedef JsonReadCb JsonTreeCb;
typedef JsonReadCb JsonDecodeCb;
typedef struct JsonHookCtx {
  int64_t limit, width, base_depth;
  uint8_t html_safe, status, lost;
  MsString out;
} JsonHookCtx;
static atomic_uintptr_t g_w_cb, g_tree_cb, g_dec_cb, g_obj_codec;
static const MsTypeDesc pod_1 = {.size = 1, .align = 1, .kind = MS_KIND_POD},
                        pod_2 = {.size = 2, .align = 2, .kind = MS_KIND_POD},
                        pod_4 = {.size = 4, .align = 4, .kind = MS_KIND_POD};
void ms_shape_set_object_codec(MsObjectCodecFn fn) {
  atomic_store_explicit(&g_obj_codec, (uintptr_t)fn, memory_order_release);
}
static const MsObjectCodec *find_codec(const void *t, int64_t idx) {
  const MsObjectCodecFn fn = (MsObjectCodecFn)atomic_load_explicit(&g_obj_codec, memory_order_acquire);
  return fn != NULL ? fn(ms_shape_text(t, ms_shape_at(t, (uint32_t)idx)->name)) : NULL;
}
int32_t msstd_json_write_ready(void);
void msstd_json_write_register(JsonWriteCb cb);
int32_t msstd_json_read_ready(void);
void msstd_json_read_register(JsonTreeCb tree_cb, JsonDecodeCb decode_cb);
void *msstd_sh_add(const void *base, int64_t off);
void msstd_sh_read_str(const void *value, MsString *out);
void msstd_sh_read_bytes(const void *value, MsBytes *out);
void msstd_sh_set_str(void *dst, const MsString *s);
void msstd_sh_set_bytes(void *dst, const MsBytes *b);
void msstd_sh_text_at(const void *table, int64_t idx, const void *value, MsString *out);
void msstd_sh_object_text(const void *table, int64_t idx, const void *value, int32_t *found, MsString *out);
void msstd_sh_json_hook(const void *table, int64_t idx, const void *slot, int64_t limit, int64_t width,
                        int64_t base_depth, uint8_t html_safe, int32_t *rc_out, uint8_t *status_out, uint8_t *lost_out,
                        MsString *out);
int32_t msstd_jr_parse_object(const void *table, int64_t idx, int32_t is_str, const MsString *s, void *slot);
int32_t msstd_jr_run_default(const void *table, int64_t mem_idx, void *slot, const void *base);
void msstd_jr_drop_slot(const void *table, int64_t idx, void *slot);
void msstd_jr_list_op(int32_t op, void *slot, const void *table, int64_t elem_idx, int64_t count, int64_t *elem_sz_out);
int32_t msstd_jr_map_op(int32_t op, void *slot, const void *table, int64_t k_idx, int64_t v_idx, int64_t count, void *a,
                        void *b);
void msstd_jr_ctor_prim(const void *ctor, int64_t kind, uint8_t b, const MsString *s, void *out);
void *msstd_jr_tree_arr_op(int32_t op, void *list_slot, const void *arg, int64_t a, int64_t b, void *out);
void *msstd_jr_tree_map_op(int32_t op, void *map_slot, const void *desc, const MsString *key, int64_t count, void *arg);

static const MsTypeDesc *desc_of(const MsShapeTable *t, uint32_t idx) {
  const MsShapeHook *hk = ms_shape_hook(t, idx);
  if (hk != NULL && hk->desc != NULL) return hk->desc;
  const MsShape *s = ms_shape_at(t, idx);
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
int32_t msstd_json_write_ready(void) { return atomic_load_explicit(&g_w_cb, memory_order_acquire) != 0; }
void msstd_json_write_register(JsonWriteCb cb) { atomic_store_explicit(&g_w_cb, (uintptr_t)cb, memory_order_release); }
int32_t msstd_json_read_ready(void) {
  return atomic_load_explicit(&g_tree_cb, memory_order_acquire) != 0 &&
         atomic_load_explicit(&g_dec_cb, memory_order_acquire) != 0;
}
void msstd_json_read_register(JsonTreeCb tcb, JsonDecodeCb dcb) {
  atomic_store_explicit(&g_tree_cb, (uintptr_t)tcb, memory_order_release);
  atomic_store_explicit(&g_dec_cb, (uintptr_t)dcb, memory_order_release);
}
void *msstd_sh_add(const void *base, int64_t off) { return (uint8_t *)(uintptr_t)base + off; }
void msstd_sh_read_str(const void *v, MsString *o) { *o = ms_string_clone(v); }
void msstd_sh_read_bytes(const void *v, MsBytes *o) { *o = ms_bytes_from_span(ms_bytes_span(v)); }
void msstd_sh_set_str(void *d, const MsString *s) {
  const MsString c = ms_string_clone(s);
  memcpy(d, &c, sizeof c);
}
void msstd_sh_set_bytes(void *d, const MsBytes *b) {
  const MsBytes c = ms_bytes_from_span(ms_bytes_span(b));
  memcpy(d, &c, sizeof c);
}
void msstd_sh_text_at(const void *t, int64_t idx, const void *val, MsString *out) {
  *out = ms_string_empty();
  ms_shape_text_at(t, (uint32_t)idx, val, false, out);
}
void msstd_sh_object_text(const void *t, int64_t idx, const void *val, int32_t *found, MsString *out) {
  const MsObjectCodec *codec = find_codec(t, idx);
  *out = ms_string_empty();
  *found = codec != NULL ? 1 : 0;
  if (codec != NULL) codec->text(*(const MsObj *const *)val, out);
}
void msstd_sh_json_hook(const void *t, int64_t idx, const void *slot, int64_t limit, int64_t width, int64_t base_depth,
                        uint8_t html_safe, int32_t *rc_out, uint8_t *st_out, uint8_t *lost_out, MsString *out) {
  const MsShapeHook *hk = ms_shape_hook(t, (uint32_t)idx);
  if (hk == NULL || hk->json_encode == NULL) {
    *rc_out = -1;
    *st_out = 0;
    *lost_out = 0;
    *out = ms_string_empty();
    return;
  }
  JsonHookCtx ctx = {
      .limit = limit, .width = width, .base_depth = base_depth, .html_safe = html_safe, .out = ms_string_empty()};
  MsOwnSlot own;
  *rc_out = (int32_t)hk->json_encode(ms_own_gather(&own, t, ms_shape_at(t, (uint32_t)idx), slot), &ctx);
  ms_own_done(&own);
  *st_out = ctx.status;
  *lost_out = ctx.lost;
  *out = ctx.out;
}
int32_t msstd_jr_parse_object(const void *t, int64_t idx, int32_t is_str, const MsString *s, void *slot) {
  const MsObjectCodec *codec = find_codec(t, idx);
  if (codec == NULL) return -1;
  if (is_str == 0) return -2;
  MsObj *obj = NULL;
  if (codec->parse(s, &obj) != MS_STATUS_OK) return -1;
  memcpy(slot, &obj, sizeof obj);
  return 1;
}
int32_t msstd_jr_run_default(const void *t, int64_t mem_idx, void *slot, const void *base) {
  const MsShapeTable *tb = t;
  if (tb->defaults == NULL) return 0;
  tb->defaults[mem_idx](slot, base);
  return 1;
}
void msstd_jr_drop_slot(const void *t, int64_t idx, void *slot) {
  const MsShape *s = ms_shape_at(t, (uint32_t)idx);
  if (s->kind == MS_SHAPE_VOID) return;
  MsOwnSlot own;
  ms_slot_drop(desc_of(t, (uint32_t)idx), (uint8_t *)(uintptr_t)ms_own_gather(&own, t, s, slot));
  ms_own_done(&own);
}
void msstd_jr_list_op(int32_t op, void *slot, const void *t, int64_t elem_idx, int64_t count, int64_t *elem_sz_out) {
  const MsTypeDesc *el = desc_of(t, (uint32_t)elem_idx);
  if (op == 0) {
    MsList list = {0};
    ms_list_reserve(&list, el->size, (size_t)count);
    memcpy(slot, &list, sizeof list);
    *elem_sz_out = (int64_t)el->size;
  } else
    ms_list_drop_desc(slot, el);
}
int32_t msstd_jr_map_op(int32_t op, void *slot, const void *t, int64_t ki, int64_t vi, int64_t count, void *a,
                        void *b) {
  const MsTypeDesc *k = desc_of(t, (uint32_t)ki), *v = vi >= 0 ? desc_of(t, (uint32_t)vi) : NULL;
  if (op == 0) {
    MsMap map = {0};
    ms_map_reserve(&map, k, v, (size_t)count);
    memcpy(slot, &map, sizeof map);
    return 1;
  }
  if (op == 2) {
    ms_map_drop(slot, k, v);
    return 1;
  }
  if (v == NULL) {
    ms_map_insert(slot, k, NULL, a, NULL);
    return 1;
  }
  if (ms_map_insert_if_absent(slot, k, v, a, b)) return 1;
  ms_slot_drop(k, a);
  ms_slot_drop(v, b);
  return 0;
}
void msstd_jr_ctor_prim(const void *ctor, int64_t kind, uint8_t b, const MsString *s, void *out) {
  const JsonCtorFn fn = (JsonCtorFn)(uintptr_t)ctor;
  if (kind == 0) {
    (void)fn(0, NULL, out);
    return;
  }
  if (kind == 1) {
    (void)fn(1, &b, out);
    return;
  }
  MsString str = ms_string_clone(s);
  (void)fn(kind, (uint8_t *)&str, out);
}
void *msstd_jr_tree_arr_op(int32_t op, void *list_slot, const void *arg, int64_t a, int64_t b, void *out) {
  if (op == 0) {
    MsList *l = ms_alloc_zeroed(sizeof *l);
    if (b > 0) {
      l->ptr = ms_alloc_zeroed((size_t)b * (size_t)a);
      l->cap = (size_t)b;
    }
    return l;
  }
  MsList *l = list_slot;
  if (op == 1) {
    l->len = (size_t)a;
    ((JsonCtorFn)(uintptr_t)arg)(4, (uint8_t *)l, out);
  } else {
    const MsTypeDesc *d = arg;
    for (int64_t i = 0; i < a; i++) ms_slot_drop(d, l->ptr + (size_t)i * d->size);
    ms_free(l->ptr);
  }
  ms_free(l);
  return NULL;
}
void *msstd_jr_tree_map_op(int32_t op, void *map_slot, const void *d, const MsString *key, int64_t count, void *arg) {
  if (op == 0) {
    MsMap *m = ms_alloc_zeroed(sizeof *m);
    msrt_map_new(m);
    msrt_map_stamp(m, &ms_desc_string);
    if (count > 0) msrt_map_reserve(m, &ms_desc_string, d, count);
    return m;
  }
  if (op == 1) {
    MsString k = ms_string_clone(key);
    if (ms_map_insert_if_absent(map_slot, &ms_desc_string, d, (uint8_t *)&k, arg)) return (void *)(uintptr_t)1;
    ms_string_release(&k);
    ms_slot_drop(d, arg);
    return NULL;
  }
  if (op == 2)
    ((JsonCtorFn)(uintptr_t)d)(5, map_slot, arg);
  else
    msrt_map_drop(map_slot, &ms_desc_string, d);
  ms_free(map_slot);
  return NULL;
}
uint8_t msstd_json_w_value(void *writer, const MsShapeTable *table, const void *slot) {
  JsonHookCtx *ctx = writer;
  const JsonWriteCb cb = (JsonWriteCb)atomic_load_explicit(&g_w_cb, memory_order_acquire);
  if (cb == NULL) return 1;
  uint8_t ok_w = 0;
  const JsonWriteReq req = {.table = table,
                            .value = slot,
                            .has_max = 1,
                            .max_bytes = ctx->limit,
                            .has_indent = ctx->width > 0,
                            .indent = ctx->width,
                            .base_depth = ctx->base_depth,
                            .html_safe = ctx->html_safe,
                            .lost_out = &ctx->lost,
                            .written_out = &ok_w,
                            .out = &ctx->out};
  ctx->status = cb(&req);
  return ok_w != 0 ? 0 : 1;
}
uint8_t msstd_json_stringify(const MsShapeTable *table, const void *value, uint8_t has_max_bytes, int64_t max_bytes,
                             uint8_t has_indent, int64_t indent, uint8_t strict, uint8_t html_safe, MsString *out,
                             MsString *err) {
  if (err != NULL) *err = ms_string_empty();
  const JsonWriteCb cb = (JsonWriteCb)atomic_load_explicit(&g_w_cb, memory_order_acquire);
  if (cb == NULL) return MS_STATUS_FAILED;
  uint8_t lost = 0, ok_w = 0;
  const JsonWriteReq req = {.table = table,
                            .value = value,
                            .has_max = has_max_bytes,
                            .max_bytes = max_bytes,
                            .has_indent = has_indent,
                            .indent = indent,
                            .strict = strict,
                            .html_safe = html_safe,
                            .lost_out = &lost,
                            .written_out = &ok_w,
                            .out = out};
  return cb(&req);
}
uint8_t msstd_json_parse_tree(const MsString *text, uint8_t has_b, int64_t max_b, uint8_t has_d, int64_t max_d,
                              uint8_t has_v, int64_t max_v, const MsTypeDesc *desc, JsonCtorFn ctor, uint8_t *out,
                              MsString *err) {
  if (err != NULL) *err = ms_string_empty();
  const JsonTreeCb cb = (JsonTreeCb)atomic_load_explicit(&g_tree_cb, memory_order_acquire);
  if (cb == NULL) return MS_STATUS_FAILED;
  const JsonReadReq req = {.text = text,
                           .has_b = has_b,
                           .max_b = max_b,
                           .has_d = has_d,
                           .max_d = max_d,
                           .has_v = has_v,
                           .max_v = max_v,
                           .desc = desc,
                           .ctor = (const void *)(uintptr_t)ctor,
                           .out = out,
                           .err = err};
  return cb(&req);
}
uint8_t msstd_json_decode(const MsShapeTable *table, const MsString *text, uint8_t has_b, int64_t max_b, uint8_t has_d,
                          int64_t max_d, uint8_t has_v, int64_t max_v, uint8_t ignore_unknown, void *out,
                          MsString *err) {
  if (err != NULL) *err = ms_string_empty();
  const MsShape *root = ms_shape_at(table, table->image->root);
  const MsShapeHook *hook = ms_shape_hook(table, table->image->root);
  if ((root->flags & MS_SHAPE_JSON_TREE) != 0 && root->kind == MS_SHAPE_ALTERNATIVE && hook != NULL &&
      hook->tree_ctor != NULL && hook->desc != NULL)
    return msstd_json_parse_tree(text, has_b, max_b, has_d, max_d, has_v, max_v, hook->desc, hook->tree_ctor, out, err);
  const JsonDecodeCb cb = (JsonDecodeCb)atomic_load_explicit(&g_dec_cb, memory_order_acquire);
  if (cb == NULL) return MS_STATUS_FAILED;
  const JsonReadReq req = {.text = text,
                           .has_b = has_b,
                           .max_b = max_b,
                           .has_d = has_d,
                           .max_d = max_d,
                           .has_v = has_v,
                           .max_v = max_v,
                           .table = table,
                           .ignore_unknown = ignore_unknown,
                           .out = out,
                           .err = err};
  return cb(&req);
}
