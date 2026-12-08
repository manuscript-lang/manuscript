/* runtime/std/json_bridge.c: C-ABI bridge for JSON read/write in @std/internal/json_{read,write}. */
#include <stdatomic.h>
#include <string.h>

#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/fatal.h"
#include "base/list.h"
#include "base/map.h"
#include "base/string.h"
#include "runtime/core/map.h"
#include "runtime/std/shape_json.h"
#include "runtime/std/shape_text.h"

_Static_assert(sizeof(MsShape) == 32 && offsetof(MsShape, elem) == 20 && offsetof(MsShape, value) == 24 &&
                   offsetof(MsShape, extra) == 28,
               "shape layout");
_Static_assert(sizeof(MsShapeMember) == 32 && offsetof(MsShapeMember, tag) == 12, "member layout");
_Static_assert(sizeof(MsShapeTable) == 24 && offsetof(MsShapeTable, image) == 0 &&
                   offsetof(MsShapeTable, hooks) == 8 && offsetof(MsShapeTable, defaults) == 16,
               "table layout");
_Static_assert(sizeof(MsShapeImage) == 32 && offsetof(MsShapeImage, shapes_at) == 4 &&
                   offsetof(MsShapeImage, members_at) == 12 && offsetof(MsShapeImage, strings_at) == 20 &&
                   offsetof(MsShapeImage, root) == 28,
               "image layout");
_Static_assert(sizeof(MsShapeHook) == 40 && offsetof(MsShapeHook, desc) == 0 &&
                   offsetof(MsShapeHook, tree_ctor) == 32,
               "hook layout");
_Static_assert(sizeof(MsList) == 24 && offsetof(MsList, ptr) == 0 && offsetof(MsList, len) == 8, "list layout");
_Static_assert(sizeof(MsTypeDesc) == 64 && offsetof(MsTypeDesc, size) == 0 && offsetof(MsTypeDesc, align) == 4,
               "desc layout");
_Static_assert(offsetof(MsMap, slots) == 0 && offsetof(MsMap, used) == 24 && MS_MAP_LIVE == (UINT64_C(1) << 63),
               "map layout");

typedef uint8_t (*JsonWriteCb)(const void *table, const void *value, uint8_t has_max, int64_t max_bytes,
                               uint8_t has_indent, int64_t indent, int64_t base_depth, uint8_t strict,
                               uint8_t html_safe, uint8_t *lost_out, uint8_t *written_out, void *out_str);
typedef uint8_t (*JsonTreeCb)(const void *text, uint8_t has_b, int64_t max_b, uint8_t has_d, int64_t max_d,
                              uint8_t has_v, int64_t max_v, const void *desc, const void *ctor, void *out,
                              void *err);
typedef uint8_t (*JsonDecodeCb)(const void *table, const void *text, uint8_t has_b, int64_t max_b,
                                uint8_t has_d, int64_t max_d, uint8_t has_v, int64_t max_v,
                                uint8_t ignore_unknown, void *out, void *err);
typedef struct JsonHookCtx {
  int64_t limit, width, base_depth;
  uint8_t html_safe, status, lost;
  MsString out;
} JsonHookCtx;

static atomic_uintptr_t g_w_cb, g_tree_cb, g_dec_cb;
static const MsTypeDesc pod_1 = {.size = 1, .align = 1, .kind = MS_KIND_POD};
static const MsTypeDesc pod_2 = {.size = 2, .align = 2, .kind = MS_KIND_POD};
static const MsTypeDesc pod_4 = {.size = 4, .align = 4, .kind = MS_KIND_POD};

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
                        int64_t base_depth, uint8_t html_safe, int32_t *rc_out, uint8_t *status_out,
                        uint8_t *lost_out, MsString *out);
int32_t msstd_jr_parse_object(const void *table, int64_t idx, int32_t is_str, const MsString *s, void *slot);
int32_t msstd_jr_run_default(const void *table, int64_t mem_idx, void *slot, const void *base);
void msstd_jr_drop_slot(const void *table, int64_t idx, void *slot);
void msstd_jr_list_op(int32_t op, void *slot, const void *table, int64_t elem_idx, int64_t count,
                      int64_t *elem_sz_out);
int32_t msstd_jr_map_op(int32_t op, void *slot, const void *table, int64_t k_idx, int64_t v_idx,
                        int64_t count, void *a, void *b);
void msstd_jr_ctor_prim(const void *ctor, int64_t kind, uint8_t b, const MsString *s, void *out);
void *msstd_jr_tree_arr_op(int32_t op, void *list_slot, const void *arg, int64_t a, int64_t b, void *out);
void *msstd_jr_tree_map_op(int32_t op, void *map_slot, const void *desc, const MsString *key, int64_t count,
                           void *arg);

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
void msstd_json_read_register(JsonTreeCb tree_cb, JsonDecodeCb decode_cb) {
  atomic_store_explicit(&g_tree_cb, (uintptr_t)tree_cb, memory_order_release);
  atomic_store_explicit(&g_dec_cb, (uintptr_t)decode_cb, memory_order_release);
}

void *msstd_sh_add(const void *base, int64_t off) { return (uint8_t *)(uintptr_t)base + off; }
void msstd_sh_read_str(const void *v, MsString *o) { *o = ms_string_clone(v); }
void msstd_sh_read_bytes(const void *v, MsBytes *o) { *o = ms_bytes_from_span(ms_bytes_span(v)); }
void msstd_sh_set_str(void *d, const MsString *s) { const MsString c = ms_string_clone(s); memcpy(d, &c, sizeof c); }
void msstd_sh_set_bytes(void *d, const MsBytes *b) {
  const MsBytes c = ms_bytes_from_span(ms_bytes_span(b));
  memcpy(d, &c, sizeof c);
}
void msstd_sh_text_at(const void *t, int64_t idx, const void *val, MsString *out) {
  *out = ms_string_empty();
  ms_shape_text_at(t, (uint32_t)idx, val, false, out);
}
void msstd_sh_object_text(const void *t, int64_t idx, const void *val, int32_t *found, MsString *out) {
  const MsObjectCodec *codec = ms_object_codec(ms_shape_text(t, ms_shape_at(t, (uint32_t)idx)->name));
  *out = ms_string_empty();
  if (codec == NULL) { *found = 0; return; }
  *found = 1;
  codec->text(*(const MsObj *const *)val, out);
}
void msstd_sh_json_hook(const void *t, int64_t idx, const void *slot, int64_t limit, int64_t width,
                        int64_t base_depth, uint8_t html_safe, int32_t *rc_out, uint8_t *st_out,
                        uint8_t *lost_out, MsString *out) {
  const MsShapeHook *hk = ms_shape_hook(t, (uint32_t)idx);
  if (hk == NULL || hk->json_encode == NULL) {
    *rc_out = -1; *st_out = 0; *lost_out = 0; *out = ms_string_empty(); return;
  }
  JsonHookCtx ctx = {.limit = limit, .width = width, .base_depth = base_depth, .html_safe = html_safe, .out = ms_string_empty()};
  MsOwnSlot own;
  *rc_out = (int32_t)hk->json_encode(ms_own_gather(&own, t, ms_shape_at(t, (uint32_t)idx), slot), &ctx);
  ms_own_done(&own);
  *st_out = ctx.status; *lost_out = ctx.lost; *out = ctx.out;
}

int32_t msstd_jr_parse_object(const void *t, int64_t idx, int32_t is_str, const MsString *s, void *slot) {
  const MsObjectCodec *codec = ms_object_codec(ms_shape_text(t, ms_shape_at(t, (uint32_t)idx)->name));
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
void msstd_jr_list_op(int32_t op, void *slot, const void *t, int64_t elem_idx, int64_t count,
                      int64_t *elem_sz_out) {
  const MsTypeDesc *el = desc_of(t, (uint32_t)elem_idx);
  if (op == 0) {
    MsList list = {0};
    ms_list_reserve(&list, el->size, (size_t)count);
    memcpy(slot, &list, sizeof list);
    *elem_sz_out = (int64_t)el->size;
  } else {
    ms_list_drop_desc(slot, el);
  }
}
int32_t msstd_jr_map_op(int32_t op, void *slot, const void *t, int64_t ki, int64_t vi, int64_t count,
                        void *a, void *b) {
  const MsTypeDesc *k = desc_of(t, (uint32_t)ki), *v = vi >= 0 ? desc_of(t, (uint32_t)vi) : NULL;
  if (op == 0) {
    MsMap map = {0};
    ms_map_reserve(&map, k, v, (size_t)count);
    memcpy(slot, &map, sizeof map);
    return 1;
  }
  if (op == 2) { ms_map_drop(slot, k, v); return 1; }
  if (v == NULL) { ms_map_insert(slot, k, NULL, a, NULL); return 1; }
  if (ms_map_insert_if_absent(slot, k, v, a, b)) return 1;
  ms_slot_drop(k, a); ms_slot_drop(v, b);
  return 0;
}
void msstd_jr_ctor_prim(const void *ctor, int64_t kind, uint8_t b, const MsString *s, void *out) {
  const JsonCtorFn fn = (JsonCtorFn)(uintptr_t)ctor;
  if (kind == 0) { (void)fn(0, NULL, out); return; }
  if (kind == 1) { (void)fn(1, &b, out); return; }
  MsString str = ms_string_clone(s);
  (void)fn(kind, (uint8_t *)&str, out);
}
void *msstd_jr_tree_arr_op(int32_t op, void *list_slot, const void *arg, int64_t a, int64_t b, void *out) {
  if (op == 0) {
    MsList *l = ms_alloc_zeroed(sizeof *l);
    if (b > 0) { l->ptr = ms_alloc_zeroed((size_t)b * (size_t)a); l->cap = (size_t)b; }
    return l;
  }
  MsList *l = list_slot;
  if (op == 1) {
    l->len = (size_t)a;
    ((JsonCtorFn)(uintptr_t)arg)(4, (uint8_t *)l, out);
    ms_free(l);
  } else {
    const MsTypeDesc *d = arg;
    for (int64_t i = 0; i < a; i++) ms_slot_drop(d, l->ptr + (size_t)i * d->size);
    ms_free(l->ptr);
    ms_free(l);
  }
  return NULL;
}
void *msstd_jr_tree_map_op(int32_t op, void *map_slot, const void *d, const MsString *key, int64_t count,
                           void *arg) {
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
    ms_string_release(&k); ms_slot_drop(d, arg);
    return NULL;
  }
  if (op == 2) ((JsonCtorFn)(uintptr_t)d)(5, map_slot, arg);
  else msrt_map_drop(map_slot, &ms_desc_string, d);
  ms_free(map_slot);
  return NULL;
}

uint8_t msstd_json_w_value(void *writer, const MsShapeTable *table, const void *slot) {
  JsonHookCtx *ctx = writer;
  const JsonWriteCb cb = (JsonWriteCb)atomic_load_explicit(&g_w_cb, memory_order_acquire);
  if (cb == NULL) return 1;
  uint8_t ok_w = 0;
  ctx->status = cb(table, slot, 1, ctx->limit, ctx->width > 0 ? 1 : 0, ctx->width, ctx->base_depth, 0,
                   ctx->html_safe, &ctx->lost, &ok_w, &ctx->out);
  return ok_w != 0 ? 0 : 1;
}
uint8_t msstd_json_stringify(const MsShapeTable *table, const void *value, uint8_t has_max_bytes,
                             int64_t max_bytes, uint8_t has_indent, int64_t indent, uint8_t strict,
                             uint8_t html_safe, MsString *out, MsString *err) {
  if (err != NULL) *err = ms_string_empty();
  const JsonWriteCb cb = (JsonWriteCb)atomic_load_explicit(&g_w_cb, memory_order_acquire);
  if (cb == NULL) return MS_STATUS_FAILED;
  uint8_t lost = 0, ok_w = 0;
  return cb(table, value, has_max_bytes, max_bytes, has_indent, indent, 0, strict, html_safe, &lost, &ok_w, out);
}
uint8_t msstd_json_parse_tree(const MsString *text, uint8_t has_b, int64_t max_b, uint8_t has_d, int64_t max_d,
                              uint8_t has_v, int64_t max_v, const MsTypeDesc *desc, JsonCtorFn ctor,
                              uint8_t *out, MsString *err) {
  if (err != NULL) *err = ms_string_empty();
  const JsonTreeCb cb = (JsonTreeCb)atomic_load_explicit(&g_tree_cb, memory_order_acquire);
  return cb == NULL ? MS_STATUS_FAILED
                    : cb(text, has_b, max_b, has_d, max_d, has_v, max_v, desc,
                         (const void *)(uintptr_t)ctor, out, err);
}
uint8_t msstd_json_decode(const MsShapeTable *table, const MsString *text, uint8_t has_b, int64_t max_b,
                          uint8_t has_d, int64_t max_d, uint8_t has_v, int64_t max_v, uint8_t ignore_unknown,
                          void *out, MsString *err) {
  if (err != NULL) *err = ms_string_empty();
  const MsShape *root = ms_shape_at(table, table->image->root);
  const MsShapeHook *hook = ms_shape_hook(table, table->image->root);
  if ((root->flags & MS_SHAPE_JSON_TREE) != 0 && root->kind == MS_SHAPE_ALTERNATIVE && hook != NULL &&
      hook->tree_ctor != NULL && hook->desc != NULL) {
    return msstd_json_parse_tree(text, has_b, max_b, has_d, max_d, has_v, max_v, hook->desc, hook->tree_ctor, out, err);
  }
  const JsonDecodeCb cb = (JsonDecodeCb)atomic_load_explicit(&g_dec_cb, memory_order_acquire);
  return cb == NULL ? MS_STATUS_FAILED
                    : cb(table, text, has_b, max_b, has_d, max_d, has_v, max_v, ignore_unknown, out, err);
}
