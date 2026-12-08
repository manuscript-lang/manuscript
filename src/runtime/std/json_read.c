/* runtime/std/json_read.c: thin C-ABI bridge for JSON parsing and shape decoding in @std/internal/json_read. */
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "abi/shape.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/fatal.h"
#include "base/list.h"
#include "base/map.h"
#include "base/string.h"
#include "runtime/core/map.h"
#include "runtime/std/bigint.h"
#include "runtime/std/decimal.h"
#include "runtime/std/shape_json.h"
#include "runtime/std/shape_text.h"

typedef uint8_t (*JsonParseTreeCb)(const void *text, uint8_t has_b, int64_t max_b, uint8_t has_d, int64_t max_d,
                                   uint8_t has_v, int64_t max_v, const void *desc, const void *ctor, void *out,
                                   void *err);
typedef uint8_t (*JsonDecodeCb)(const void *table, const void *text, uint8_t has_b, int64_t max_b, uint8_t has_d,
                                int64_t max_d, uint8_t has_v, int64_t max_v, uint8_t ignore_unknown, void *out,
                                void *err);

static atomic_uintptr_t g_tree_cb;
static atomic_uintptr_t g_decode_cb;
static const MsTypeDesc pod_1 = {.size = 1, .align = 1, .kind = MS_KIND_POD};
static const MsTypeDesc pod_2 = {.size = 2, .align = 2, .kind = MS_KIND_POD};
static const MsTypeDesc pod_4 = {.size = 4, .align = 4, .kind = MS_KIND_POD};

int32_t msstd_json_read_ready(void);
void msstd_json_read_register(JsonParseTreeCb tree_cb, JsonDecodeCb decode_cb);
void *msstd_jr_alloc(int64_t size);
void msstd_jr_free(void *ptr);
void msstd_jr_zero(void *ptr, int64_t size);
void *msstd_jr_ptr_add(void *base, int64_t off);
void msstd_jr_write_ptr(void *slot, void *ptr);
void msstd_jr_write_u8(void *slot, uint8_t v);
void msstd_jr_write_int(const void *table, int64_t idx, void *slot, int64_t v);
void msstd_jr_write_u64(void *slot, uint64_t v);
void msstd_jr_write_float(void *slot, int32_t is_f32, double v);
int32_t msstd_jr_parse_float(const MsString *s, int32_t is_f32, double *out);
void msstd_jr_write_str(void *slot, const MsString *s);
void msstd_jr_write_bytes(void *slot, const MsBytes *b);
void msstd_jr_write_alt_tag(const void *table, int64_t idx, void *base, uint32_t tag);
int32_t msstd_jr_parse_bigint(const MsString *s, void *slot);
int32_t msstd_jr_parse_decimal(const MsString *s, void *slot);
int32_t msstd_jr_parse_object(const void *table, int64_t idx, int32_t is_str, const MsString *s, void *slot);
int32_t msstd_jr_run_default(const void *table, int64_t mem_idx, void *slot, const void *base);
void msstd_jr_drop_slot(const void *table, int64_t idx, void *slot);
void msstd_jr_list_init(void *slot, const void *table, int64_t elem_idx, int64_t count, int64_t *elem_size_out);
void *msstd_jr_list_slot(void *slot, int64_t elem_size, int64_t index);
void msstd_jr_list_set_len(void *slot, int64_t len);
void msstd_jr_list_drop(void *slot, const void *table, int64_t elem_idx);
void msstd_jr_map_init(void *slot, const void *table, int64_t k_idx, int64_t v_idx, int64_t count, int64_t *sizes2);
int32_t msstd_jr_map_insert(void *slot, const void *table, int64_t k_idx, int64_t v_idx, void *k_sl, void *v_sl);
void msstd_jr_map_drop(void *slot, const void *table, int64_t k_idx, int64_t v_idx);
int32_t msstd_jr_tree_hook(const void *table, int64_t idx, const void **desc_out, const void **ctor_out);
int32_t msstd_jr_desc_valid(const void *desc);
int64_t msstd_jr_desc_size(const void *desc);
void msstd_jr_ctor_prim(const void *ctor, int64_t kind, uint8_t b, const MsString *s, void *out);
void *msstd_jr_tree_arr_open(int64_t elem_size, int64_t count);
void *msstd_jr_tree_arr_item(void *list_slot, int64_t elem_size, int64_t index);
void msstd_jr_tree_arr_finish(const void *ctor, void *list_slot, int64_t count, void *out);
void msstd_jr_tree_arr_abort(void *list_slot, const void *desc, int64_t built);
void *msstd_jr_tree_map_open(const void *desc, int64_t count);
int32_t msstd_jr_tree_map_put(void *map_slot, const void *desc, const MsString *key, void *val_slot);
void msstd_jr_tree_map_finish(const void *ctor, void *map_slot, void *out);
void msstd_jr_tree_map_abort(void *map_slot, const void *desc);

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

int32_t msstd_json_read_ready(void) {
  return atomic_load_explicit(&g_tree_cb, memory_order_acquire) != 0 &&
         atomic_load_explicit(&g_decode_cb, memory_order_acquire) != 0 ? 1 : 0;
}
void msstd_json_read_register(JsonParseTreeCb tree_cb, JsonDecodeCb decode_cb) {
  atomic_store_explicit(&g_tree_cb, (uintptr_t)tree_cb, memory_order_release);
  atomic_store_explicit(&g_decode_cb, (uintptr_t)decode_cb, memory_order_release);
}
void *msstd_jr_alloc(int64_t size) { return ms_alloc_zeroed(size > 0 ? (size_t)size : 1); }
void msstd_jr_free(void *ptr) { ms_free(ptr); }
void msstd_jr_zero(void *ptr, int64_t size) { if (size > 0) memset(ptr, 0, (size_t)size); }
void *msstd_jr_ptr_add(void *base, int64_t off) { return (uint8_t *)base + off; }
void msstd_jr_write_ptr(void *slot, void *ptr) { memcpy(slot, &ptr, sizeof ptr); }
void msstd_jr_write_u8(void *slot, uint8_t v) { *(uint8_t *)slot = v; }
void msstd_jr_write_int(const void *table, int64_t idx, void *slot, int64_t v) {
  const uint32_t sz = ms_shape_at(table, (uint32_t)idx)->size;
  if (sz == 1) { int8_t n = (int8_t)v; memcpy(slot, &n, 1); }
  else if (sz == 2) { int16_t n = (int16_t)v; memcpy(slot, &n, 2); }
  else if (sz == 4) { int32_t n = (int32_t)v; memcpy(slot, &n, 4); }
  else memcpy(slot, &v, 8);
}
void msstd_jr_write_u64(void *slot, uint64_t v) { memcpy(slot, &v, sizeof v); }
void msstd_jr_write_float(void *slot, int32_t is_f32, double v) {
  if (is_f32 != 0) { float n = (float)v; memcpy(slot, &n, 4); } else memcpy(slot, &v, 8);
}
int32_t msstd_jr_parse_float(const MsString *s, int32_t is_f32, double *out) {
  const MsSpan sp = ms_string_span(s);
  char stk[64], *cp = sp.len < sizeof stk ? stk : ms_alloc(sp.len + 1);
  if (sp.len > 0) memcpy(cp, sp.ptr, sp.len);
  cp[sp.len] = '\0';
  const double val = is_f32 != 0 ? (double)strtof(cp, NULL) : strtod(cp, NULL); /* NOLINT(cert-err34-c) */
  if (cp != stk) ms_free(cp);
  if (!isfinite(val)) return 0;
  *out = val;
  return 1;
}
void msstd_jr_write_str(void *slot, const MsString *s) {
  const MsString c = ms_string_clone(s); memcpy(slot, &c, sizeof c);
}
void msstd_jr_write_bytes(void *slot, const MsBytes *b) {
  const MsBytes c = ms_bytes_from_span(ms_bytes_span(b)); memcpy(slot, &c, sizeof c);
}
void msstd_jr_write_alt_tag(const void *table, int64_t idx, void *base, uint32_t tag) {
  const MsShape *s = ms_shape_at(table, (uint32_t)idx);
  if ((s->flags & MS_SHAPE_BYTE_TAG) != 0) *((uint8_t *)base + s->extra) = (uint8_t)tag;
  else { int64_t t = (int64_t)tag; memcpy((uint8_t *)base + s->extra, &t, sizeof t); }
}
int32_t msstd_jr_parse_bigint(const MsString *s, void *slot) {
  MsBigCell *big = NULL;
  if (ms_bigint_parse_dec(s, &big) != MS_STATUS_OK) return 0;
  memcpy(slot, &big, sizeof big); return 1;
}
int32_t msstd_jr_parse_decimal(const MsString *s, void *slot) {
  return msstd_decimal_parse(s, slot) == MS_STATUS_OK ? 1 : 0;
}
int32_t msstd_jr_parse_object(const void *table, int64_t idx, int32_t is_str, const MsString *s, void *slot) {
  const MsShapeTable *t = table;
  const MsObjectCodec *codec = ms_object_codec(ms_shape_text(t, ms_shape_at(t, (uint32_t)idx)->name));
  if (codec == NULL) return -1;
  if (is_str == 0) return -2;
  MsObj *obj = NULL;
  if (codec->parse(s, &obj) != MS_STATUS_OK) return -1;
  memcpy(slot, &obj, sizeof obj); return 1;
}
int32_t msstd_jr_run_default(const void *table, int64_t mem_idx, void *slot, const void *base) {
  const MsShapeTable *t = table;
  if (t->defaults == NULL) return 0;
  t->defaults[mem_idx](slot, base); return 1;
}
void msstd_jr_drop_slot(const void *table, int64_t idx, void *slot) {
  const MsShapeTable *t = table; const MsShape *s = ms_shape_at(t, (uint32_t)idx);
  if (s->kind == MS_SHAPE_VOID) return;
  MsOwnSlot own; const uint8_t *val = ms_own_gather(&own, t, s, slot);
  ms_slot_drop(desc_of(t, (uint32_t)idx), (uint8_t *)(uintptr_t)val); ms_own_done(&own);
}
void msstd_jr_list_init(void *slot, const void *table, int64_t elem_idx, int64_t count, int64_t *elem_size_out) {
  const MsTypeDesc *el = desc_of(table, (uint32_t)elem_idx);
  MsList list = {0}; ms_list_reserve(&list, el->size, (size_t)count);
  memcpy(slot, &list, sizeof list); *elem_size_out = (int64_t)el->size;
}
void *msstd_jr_list_slot(void *slot, int64_t elem_size, int64_t index) {
  uint8_t *p = ((MsList *)slot)->ptr + (size_t)index * (size_t)elem_size;
  if (elem_size > 0) memset(p, 0, (size_t)elem_size);
  return p;
}
void msstd_jr_list_set_len(void *slot, int64_t len) { ((MsList *)slot)->len = (size_t)len; }
void msstd_jr_list_drop(void *slot, const void *table, int64_t elem_idx) {
  ms_list_drop_desc(slot, desc_of(table, (uint32_t)elem_idx));
}
void msstd_jr_map_init(void *slot, const void *table, int64_t k_idx, int64_t v_idx, int64_t count, int64_t *sizes2) {
  const MsTypeDesc *k = desc_of(table, (uint32_t)k_idx), *v = v_idx >= 0 ? desc_of(table, (uint32_t)v_idx) : NULL;
  MsMap map = {0}; ms_map_reserve(&map, k, v, (size_t)count);
  memcpy(slot, &map, sizeof map); sizes2[0] = (int64_t)k->size; sizes2[1] = v != NULL ? (int64_t)v->size : 0;
}
int32_t msstd_jr_map_insert(void *slot, const void *table, int64_t k_idx, int64_t v_idx, void *k_sl, void *v_sl) {
  const MsTypeDesc *k = desc_of(table, (uint32_t)k_idx), *v = v_idx >= 0 ? desc_of(table, (uint32_t)v_idx) : NULL;
  if (v == NULL) { ms_map_insert(slot, k, NULL, k_sl, NULL); return 1; }
  if (ms_map_insert_if_absent(slot, k, v, k_sl, v_sl)) return 1;
  ms_slot_drop(k, k_sl); ms_slot_drop(v, v_sl); return 0;
}
void msstd_jr_map_drop(void *slot, const void *table, int64_t k_idx, int64_t v_idx) {
  ms_map_drop(slot, desc_of(table, (uint32_t)k_idx), v_idx >= 0 ? desc_of(table, (uint32_t)v_idx) : NULL);
}
int32_t msstd_jr_tree_hook(const void *table, int64_t idx, const void **desc_out, const void **ctor_out) {
  const MsShapeHook *hk = ms_shape_hook(table, (uint32_t)idx);
  if (hk == NULL || hk->tree_ctor == NULL || hk->desc == NULL) return 0;
  *desc_out = hk->desc; *ctor_out = (const void *)(uintptr_t)hk->tree_ctor; return 1;
}
int32_t msstd_jr_desc_valid(const void *desc) {
  const MsTypeDesc *d = desc;
  return (d != NULL && d->align <= 8 && d->size % 8 == 0 && d->size > 0) ? 1 : 0;
}
int64_t msstd_jr_desc_size(const void *desc) { return (int64_t)((const MsTypeDesc *)desc)->size; }
void msstd_jr_ctor_prim(const void *ctor, int64_t kind, uint8_t b, const MsString *s, void *out) {
  const JsonCtorFn fn = (JsonCtorFn)(uintptr_t)ctor;
  if (kind == 0) { (void)fn(0, NULL, out); return; }
  if (kind == 1) { (void)fn(1, &b, out); return; }
  MsString str = ms_string_clone(s); (void)fn(kind, (uint8_t *)&str, out);
}
void *msstd_jr_tree_arr_open(int64_t elem_size, int64_t count) {
  MsList *l = ms_alloc_zeroed(sizeof *l);
  if (count > 0) { l->ptr = ms_alloc_zeroed((size_t)count * (size_t)elem_size); l->cap = (size_t)count; }
  return l;
}
void *msstd_jr_tree_arr_item(void *list_slot, int64_t elem_size, int64_t index) {
  return ((MsList *)list_slot)->ptr + (size_t)index * (size_t)elem_size;
}
void msstd_jr_tree_arr_finish(const void *ctor, void *list_slot, int64_t count, void *out) {
  MsList *l = list_slot; l->len = (size_t)count; ((JsonCtorFn)(uintptr_t)ctor)(4, (uint8_t *)l, out); ms_free(l);
}
void msstd_jr_tree_arr_abort(void *list_slot, const void *desc, int64_t built) {
  MsList *l = list_slot; const MsTypeDesc *d = desc;
  for (int64_t i = 0; i < built; i++) ms_slot_drop(d, l->ptr + (size_t)i * d->size);
  ms_free(l->ptr); ms_free(l);
}
void *msstd_jr_tree_map_open(const void *desc, int64_t count) {
  MsMap *m = ms_alloc_zeroed(sizeof *m); msrt_map_new(m); msrt_map_stamp(m, &ms_desc_string);
  if (count > 0) msrt_map_reserve(m, &ms_desc_string, desc, count);
  return m;
}
int32_t msstd_jr_tree_map_put(void *map_slot, const void *desc, const MsString *key, void *val_slot) {
  MsString k = ms_string_clone(key);
  if (ms_map_insert_if_absent(map_slot, &ms_desc_string, desc, (uint8_t *)&k, val_slot)) return 1;
  ms_string_release(&k); ms_slot_drop(desc, val_slot); return 0;
}
void msstd_jr_tree_map_finish(const void *ctor, void *map_slot, void *out) {
  ((JsonCtorFn)(uintptr_t)ctor)(5, map_slot, out); ms_free(map_slot);
}
void msstd_jr_tree_map_abort(void *map_slot, const void *desc) {
  msrt_map_drop(map_slot, &ms_desc_string, desc); ms_free(map_slot);
}

uint8_t msstd_json_parse_tree(const MsString *text, uint8_t has_b, int64_t max_b, uint8_t has_d, int64_t max_d,
                              uint8_t has_v, int64_t max_v, const MsTypeDesc *desc, JsonCtorFn ctor, uint8_t *out,
                              MsString *err) {
  if (err != NULL) *err = ms_string_empty();
  const JsonParseTreeCb cb = (JsonParseTreeCb)atomic_load_explicit(&g_tree_cb, memory_order_acquire);
  if (cb == NULL) return MS_STATUS_FAILED;
  return cb(text, has_b, max_b, has_d, max_d, has_v, max_v, desc, (const void *)(uintptr_t)ctor, out, err);
}
uint8_t msstd_json_decode(const MsShapeTable *table, const MsString *text, uint8_t has_b, int64_t max_b,
                          uint8_t has_d, int64_t max_d, uint8_t has_v, int64_t max_v, uint8_t ignore_unknown,
                          void *out, MsString *err) {
  if (err != NULL) *err = ms_string_empty();
  const MsShape *root = ms_shape_at(table, table->image->root);
  const MsShapeHook *hook = ms_shape_hook(table, table->image->root);
  if ((root->flags & MS_SHAPE_JSON_TREE) != 0 && root->kind == MS_SHAPE_ALTERNATIVE && hook != NULL &&
      hook->tree_ctor != NULL && hook->desc != NULL) {
    /* The untyped tree is built straight from the text through its constructor, not read through a shape. */
    return msstd_json_parse_tree(text, has_b, max_b, has_d, max_d, has_v, max_v, hook->desc, hook->tree_ctor, out, err);
  }
  const JsonDecodeCb cb = (JsonDecodeCb)atomic_load_explicit(&g_decode_cb, memory_order_acquire);
  if (cb == NULL) return MS_STATUS_FAILED;
  return cb(table, text, has_b, max_b, has_d, max_d, has_v, max_v, ignore_unknown, out, err);
}
