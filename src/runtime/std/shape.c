/* runtime/std/shape.c: shape-driven text formatting, structural equality, and hashing. */
#include <stdatomic.h>
#include <string.h>

#include "base/alloc.h"
#include "base/hash.h"
#include "base/map.h"
#include "base/strbuild.h"
#include "runtime/core/num.h"
#include "runtime/core/string_text.h"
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

/* ---- text formatting ---- */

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

static bool field_before(const MsShapeTable *table, uint32_t first, uint32_t a, uint32_t b) {
  const MsSpan l = ms_span_of_text(ms_shape_text(table, ms_shape_member(table, first + a)->name));
  const MsSpan r = ms_span_of_text(ms_shape_text(table, ms_shape_member(table, first + b)->name));
  const int cmp = ms_span_compare(l, r);
  return cmp < 0 || (cmp == 0 && a < b);
}

static void emit_fields(Text *t, uint32_t first, uint32_t count, const uint8_t *base, bool labeled, int depth) {
  ms_strbuild_append_byte(&t->out, '(');
  uint32_t stack_order[32];
  uint32_t *order = NULL;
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
    const uint32_t idx = order != NULL ? order[pos] : pos;
    const MsShapeMember *field = ms_shape_member(t->table, first + idx);
    if (labeled) {
      ms_strbuild_append_text(&t->out, ms_shape_text(t->table, field->name));
      ms_strbuild_append_text(&t->out, ": ");
    }
    emit_element(t, field->shape, ms_shape_member_at(base, field), depth);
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
    if (shape->kind == MS_SHAPE_UINT) msrt_uint_to_string((int64_t)ms_shape_read_unsigned(shape, slot), &piece);
    else if (shape->kind == MS_SHAPE_INT) msrt_int_to_string(ms_shape_read_signed(shape, slot), &piece);
    else if (shape->size == 4) msrt_float32_to_string((double)*AT(float, slot), &piece);
    else msrt_float_to_string(*AT(double, slot), &piece);
    append_owned(t, &piece);
    return;
  }
  case MS_SHAPE_STRING: {
    const MsString *s = AT(MsString, slot);
    if (t->repr) {
      MsString q = ms_string_empty();
      msrt_string_quote(s, &q);
      append_owned(t, &q);
    } else if (nested && ms_string_length(s) == 0) {
      ms_strbuild_append_text(&t->out, "\"\"");
    } else {
      ms_strbuild_append_string(&t->out, s);
    }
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
    const MsShape *elem = ms_shape_at(t->table, shape->elem);
    ms_strbuild_append_byte(&t->out, '[');
    for (size_t i = 0; i < list->len; i++) {
      if (i > 0) ms_strbuild_append_text(&t->out, ", ");
      emit_element(t, shape->elem, (const uint8_t *)list->ptr + i * elem->size, depth);
    }
    ms_strbuild_append_byte(&t->out, ']');
    return;
  }
  case MS_SHAPE_BYTES: {
    const MsList *bytes = AT(MsList, value);
    ms_strbuild_append_text(&t->out, t->repr ? "Bytes([" : "Bytes(");
    const uint8_t *data = bytes->ptr;
    for (size_t i = 0; i < bytes->len; i++) {
      if (i > 0) ms_strbuild_append_text(&t->out, ", ");
      ms_strbuild_append_u64(&t->out, data[i]);
    }
    ms_strbuild_append_text(&t->out, t->repr ? "])" : ")");
    return;
  }
  case MS_SHAPE_MAP:
  case MS_SHAPE_SET: {
    const bool is_map = shape->kind == MS_SHAPE_MAP;
    const MsMap *map = AT(MsMap, value);
    const MsShape *key = ms_shape_at(t->table, shape->elem);
    const MsShape *val = is_map ? ms_shape_at(t->table, shape->value) : NULL;
    const MsMapLayout layout = ms_map_layout_of(key->size, key->align, is_map ? val->size : 0, is_map ? val->align : 1);
    ms_strbuild_append_text(&t->out, is_map ? "Map(" : "Set(");
    bool first = true;
    for (size_t i = 0; i < map->used; i++) {
      const uint8_t *entry = map->slots + i * layout.stride;
      if ((*AT(uint64_t, entry) & MS_MAP_LIVE) == 0) continue;
      if (!first) ms_strbuild_append_text(&t->out, ", ");
      first = false;
      emit_element(t, shape->elem, entry + layout.key_offset, depth);
      if (is_map) {
        ms_strbuild_append_text(&t->out, ": ");
        emit_element(t, shape->value, entry + layout.value_offset, depth);
      }
    }
    ms_strbuild_append_byte(&t->out, ')');
    return;
  }
  case MS_SHAPE_OPTIONAL: {
    const uint8_t *payload = ms_shape_some(shape, value);
    if (payload == NULL) {
      ms_strbuild_append_text(&t->out, "null");
      return;
    }
    ms_strbuild_append_text(&t->out, "some(");
    emit_element(t, shape->elem, payload, depth);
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
    const MsSpan nm = ms_span_of_text(tname);
    const MsSpan res = ms_span_of_text("Result");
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
  default:
    ms_strbuild_append_text(&t->out, ms_shape_text(t->table, shape->name));
    return;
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
void msstd_test_repr(const MsShapeTable *table, const void *value, MsString *out) { ms_shape_text_of(table, value, true, out); }
void msstd_value_text(const MsShapeTable *table, const void *value, MsString *out) { ms_shape_text_of(table, value, false, out); }
void msstd_value_to_string(const MsShapeTable *table, const void *value, MsString *out) { ms_shape_text_of(table, value, false, out); }

/* ---- structural equality & hashing ---- */

static bool same_bytes(const uint8_t *a, const uint8_t *b, size_t n) { return n == 0 || __builtin_memcmp(a, b, n) == 0; }

static MsMapLayout map_layout(const MsShapeTable *table, const MsShape *shape) {
  const MsShape *k = ms_shape_at(table, shape->elem);
  const MsShape *v = shape->kind == MS_SHAPE_MAP ? ms_shape_at(table, shape->value) : NULL;
  return ms_map_layout_of(k->size, k->align, v != NULL ? v->size : 0, v != NULL ? v->align : 1);
}

static bool equal_at(const MsShapeTable *table, uint32_t shape_idx, const uint8_t *a, const uint8_t *b, int depth);

static const uint8_t *find_entry(const MsShapeTable *table, const MsShape *shape, const MsMap *map,
                                 const MsMapLayout *layout, const uint8_t *key, uint64_t hash, int depth) {
  if (map->index != NULL) {
    for (size_t pos = ms_table_home(map, hash);; pos = (pos + 1) & map->mask) {
      const uint64_t word = map->index[pos];
      if (word == 0) return NULL;
      if (word != MS_MAP_INDEX_REMOVED && ((word ^ hash) >> 32) == 0) {
        const uint8_t *entry = ms_table_entry(map, layout, (size_t)((uint32_t)word - 1U));
        if (ms_table_entry_hash(entry) == hash && equal_at(table, shape->elem, entry + layout->key_offset, key, depth + 1)) {
          return entry;
        }
      }
    }
  }
  for (size_t i = 0; i < map->used; i++) {
    const uint8_t *entry = map->slots + i * layout->stride;
    if ((*AT(uint64_t, entry) & MS_MAP_LIVE) != 0 && equal_at(table, shape->elem, entry + layout->key_offset, key, depth + 1)) {
      return entry;
    }
  }
  return NULL;
}

static bool equal_fields(const MsShapeTable *table, uint32_t first, uint32_t count, const uint8_t *a, const uint8_t *b, int depth) {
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
  const uint8_t *left = ms_shape_resolve(shape, a);
  const uint8_t *right = ms_shape_resolve(shape, b);
  switch (shape->kind) {
  case MS_SHAPE_BYTES: {
    const MsList *x = AT(MsList, left), *y = AT(MsList, right);
    return x->len == y->len && same_bytes(x->ptr, y->ptr, x->len);
  }
  case MS_SHAPE_LIST: {
    const MsList *x = AT(MsList, left), *y = AT(MsList, right);
    const MsShape *el = ms_shape_at(table, shape->elem);
    if (x->len != y->len) return false;
    for (size_t i = 0; i < x->len; i++) {
      if (!equal_at(table, shape->elem, (const uint8_t *)x->ptr + i * el->size, (const uint8_t *)y->ptr + i * el->size, depth + 1)) {
        return false;
      }
    }
    return true;
  }
  case MS_SHAPE_MAP:
  case MS_SHAPE_SET: {
    const bool is_map = shape->kind == MS_SHAPE_MAP;
    const MsMap *x = AT(MsMap, left), *y = AT(MsMap, right);
    if (x->len != y->len) return false;
    const MsMapLayout layout = map_layout(table, shape);
    for (size_t i = 0; i < x->used; i++) {
      const uint8_t *e = x->slots + i * layout.stride;
      const uint64_t h = ms_table_entry_hash(e);
      if ((h & MS_MAP_LIVE) == 0) continue;
      const uint8_t *other = find_entry(table, shape, y, &layout, e + layout.key_offset, h, depth);
      if (other == NULL || (is_map && !equal_at(table, shape->value, e + layout.value_offset, other + layout.value_offset, depth + 1))) {
        return false;
      }
    }
    return true;
  }
  case MS_SHAPE_OPTIONAL: {
    const uint8_t *x = ms_shape_some(shape, left), *y = ms_shape_some(shape, right);
    return (x == NULL || y == NULL) ? x == y : equal_at(table, shape->elem, x, y, depth + 1);
  }
  case MS_SHAPE_RECORD:
    return equal_fields(table, shape->first, shape->count, left, right, depth);
  case MS_SHAPE_ALTERNATIVE: {
    const MsShapeMember *x = ms_shape_active_case(table, shape, left);
    const MsShapeMember *y = ms_shape_active_case(table, shape, right);
    return x == y && equal_fields(table, x->first, x->count, left, right, depth);
  }
  case MS_SHAPE_DECIMAL:
    return same_bytes(left, right, shape->size);
  case MS_SHAPE_BIGINT: {
    const MsShapeBigIntOps *ops = atomic_load_explicit(&g_bigint_ops, memory_order_acquire);
    const void *ca = *AT(MsConstPtr, left), *cb = *AT(MsConstPtr, right);
    return ops != NULL && ops->equal != NULL ? ops->equal(ca, cb) != 0 : ca == cb;
  }
  default: return left == right;
  }
}

uint8_t msstd_value_equals(const MsShapeTable *table, const void *a, const void *b) {
  return equal_at(table, table->image->root, a, b, 0) ? 1 : 0;
}

static uint64_t hash_at(const MsShapeTable *table, uint32_t shape_idx, const uint8_t *value, int depth);

static uint64_t hash_fields(const MsShapeTable *table, uint32_t first, uint32_t count, const uint8_t *value, uint64_t h, int depth) {
  for (uint32_t i = 0; i < count; i++) {
    const MsShapeMember *f = ms_shape_member(table, first + i);
    h = ms_hash_combine(h, hash_at(table, f->shape, ms_shape_member_at(value, f), depth + 1));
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
    const double number = shape->size == 4 ? (double)*AT(float, value) : *AT(double, value);
    const double canonical = number == 0 ? 0.0 : number;
    uint64_t bits = 0;
    __builtin_memcpy(&bits, &canonical, sizeof bits);
    return ms_hash_int(bits);
  }
  case MS_SHAPE_STRING: return ms_string_hash(AT(MsString, value));
  default: break;
  }
  const uint8_t *resolved = ms_shape_resolve(shape, value);
  switch (shape->kind) {
  case MS_SHAPE_BYTES: {
    const MsList *b = AT(MsList, resolved);
    return ms_hash_span(ms_span_of(b->ptr, b->len));
  }
  case MS_SHAPE_LIST: {
    const MsList *list = AT(MsList, resolved);
    const MsShape *el = ms_shape_at(table, shape->elem);
    uint64_t h = ms_hash_int(list->len);
    for (size_t i = 0; i < list->len; i++) {
      h = ms_hash_combine(h, hash_at(table, shape->elem, (const uint8_t *)list->ptr + i * el->size, depth + 1));
    }
    return h;
  }
  case MS_SHAPE_MAP:
  case MS_SHAPE_SET: {
    const bool is_map = shape->kind == MS_SHAPE_MAP;
    const MsMap *map = AT(MsMap, resolved);
    const MsMapLayout layout = map_layout(table, shape);
    uint64_t sum = 0;
    for (size_t i = 0; i < map->used; i++) {
      const uint8_t *e = map->slots + i * layout.stride;
      if ((*AT(uint64_t, e) & MS_MAP_LIVE) == 0) continue;
      uint64_t one = hash_at(table, shape->elem, e + layout.key_offset, depth + 1);
      if (is_map) one = ms_hash_combine(one, hash_at(table, shape->value, e + layout.value_offset, depth + 1));
      sum += one;
    }
    return ms_hash_combine(ms_hash_int(map->len), sum);
  }
  case MS_SHAPE_OPTIONAL: {
    const uint8_t *some = ms_shape_some(shape, resolved);
    return some == NULL ? 0 : ms_hash_combine(1, hash_at(table, shape->elem, some, depth + 1));
  }
  case MS_SHAPE_RECORD:
    return hash_fields(table, shape->first, shape->count, resolved, 0, depth);
  case MS_SHAPE_ALTERNATIVE: {
    const MsShapeMember *act = ms_shape_active_case(table, shape, resolved);
    return hash_fields(table, act->first, act->count, resolved, ms_hash_int((uint64_t)(act - ms_shape_member(table, 0))), depth);
  }
  case MS_SHAPE_DECIMAL:
    return ms_hash_span(ms_span_of(resolved, shape->size));
  case MS_SHAPE_BIGINT: {
    const MsShapeBigIntOps *ops = atomic_load_explicit(&g_bigint_ops, memory_order_acquire);
    return ops != NULL && ops->hash != NULL ? ops->hash(*AT(MsConstPtr, resolved)) : 0;
  }
  default: return ms_hash_int((uint64_t)(uintptr_t)resolved);
  }
}

int64_t msstd_value_hash(const MsShapeTable *table, const void *value) {
  return (int64_t)hash_at(table, table->image->root, value, 0);
}
