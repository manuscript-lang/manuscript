/* runtime/std/json_write.c: thin C-ABI bridge for JSON serialization implemented in @std/internal/json_write. */
#include <stdatomic.h>
#include <string.h>

#include "abi/status.h"
#include "base/bytes.h"
#include "base/list.h"
#include "base/map.h"
#include "base/string.h"
#include "runtime/std/shape_json.h"
#include "runtime/std/shape_text.h"

_Static_assert(sizeof(MsShape) == 32 && sizeof(MsShapeMember) == 32, "shape 8xu32");

typedef uint8_t (*JsonWriteCb)(const void *table, const void *value, uint8_t has_max, int64_t max_bytes,
                               uint8_t has_indent, int64_t indent, int64_t base_depth, uint8_t strict,
                               uint8_t html_safe, uint8_t *lost_out, uint8_t *written_out, void *out_str);

static atomic_uintptr_t g_json_write_cb;

typedef struct JsonHookCtx {
  int64_t limit;
  int64_t width;
  int64_t base_depth;
  uint8_t html_safe;
  uint8_t status;
  uint8_t lost;
  MsString out;
} JsonHookCtx;

int32_t msstd_json_write_ready(void);
void msstd_json_write_register(JsonWriteCb cb);
int64_t msstd_sh_root(const void *table);
void msstd_sh_shape(const void *table, int64_t idx, uint32_t *out8);
void msstd_sh_member(const void *table, int64_t idx, uint32_t *out8);
void msstd_sh_str_at(const void *table, int64_t name_off, MsString *out);
const void *msstd_sh_resolve(const void *table, int64_t idx, const void *slot);
const void *msstd_sh_some(const void *table, int64_t idx, const void *value);
int64_t msstd_sh_active_case(const void *table, int64_t idx, const void *base);
const void *msstd_sh_ptr_add(const void *base, int64_t off);
int64_t msstd_sh_read_i64(const void *table, int64_t idx, const void *value);
uint64_t msstd_sh_read_u64(const void *table, int64_t idx, const void *value);
double msstd_sh_read_f32(const void *value);
double msstd_sh_read_f64(const void *value);
uint8_t msstd_sh_read_u8(const void *value);
void msstd_sh_read_str(const void *value, MsString *out);
void msstd_sh_read_bytes(const void *value, MsBytes *out);
const void *msstd_sh_list_view(const void *value, int64_t *len_out);
const void *msstd_sh_map_view(const void *table, int64_t idx, const void *value, int64_t *out4);
int32_t msstd_sh_map_live(const void *entry);
void msstd_sh_text_at(const void *table, int64_t idx, const void *value, MsString *out);
void msstd_sh_object_text(const void *table, int64_t idx, const void *value, int32_t *found, MsString *out);
void msstd_sh_json_hook(const void *table, int64_t idx, const void *slot, int64_t limit, int64_t width,
                        int64_t base_depth, uint8_t html_safe, int32_t *rc_out, uint8_t *status_out,
                        uint8_t *lost_out, MsString *out);
void msstd_sh_set_u8(uint8_t *dst, uint8_t v);
void msstd_sh_set_str(void *dst, const MsString *s);

int32_t msstd_json_write_ready(void) { return atomic_load_explicit(&g_json_write_cb, memory_order_acquire) != 0 ? 1 : 0; }
void msstd_json_write_register(JsonWriteCb cb) { atomic_store_explicit(&g_json_write_cb, (uintptr_t)cb, memory_order_release); }

int64_t msstd_sh_root(const void *table) { return (int64_t)((const MsShapeTable *)table)->image->root; }
void msstd_sh_shape(const void *table, int64_t idx, uint32_t *out8) {
  __builtin_memcpy(out8, ms_shape_at((const MsShapeTable *)table, (uint32_t)idx), 32);
}
void msstd_sh_member(const void *table, int64_t idx, uint32_t *out8) {
  __builtin_memcpy(out8, ms_shape_member((const MsShapeTable *)table, (uint32_t)idx), 32);
}
void msstd_sh_str_at(const void *table, int64_t name_off, MsString *out) {
  *out = ms_string_from_span(ms_span_of_text(ms_shape_text((const MsShapeTable *)table, (uint32_t)name_off)));
}
const void *msstd_sh_resolve(const void *table, int64_t idx, const void *slot) {
  return ms_shape_resolve(ms_shape_at((const MsShapeTable *)table, (uint32_t)idx), slot);
}
const void *msstd_sh_some(const void *table, int64_t idx, const void *value) {
  return ms_shape_some(ms_shape_at((const MsShapeTable *)table, (uint32_t)idx), value);
}
int64_t msstd_sh_active_case(const void *table, int64_t idx, const void *base) {
  const MsShapeTable *t = table;
  return (int64_t)(ms_shape_active_case(t, ms_shape_at(t, (uint32_t)idx), base) - ms_shape_member(t, 0));
}
const void *msstd_sh_ptr_add(const void *base, int64_t off) { return (const uint8_t *)base + off; }
int64_t msstd_sh_read_i64(const void *table, int64_t idx, const void *value) {
  return ms_shape_read_signed(ms_shape_at((const MsShapeTable *)table, (uint32_t)idx), value);
}
uint64_t msstd_sh_read_u64(const void *table, int64_t idx, const void *value) {
  return ms_shape_read_unsigned(ms_shape_at((const MsShapeTable *)table, (uint32_t)idx), value);
}
double msstd_sh_read_f32(const void *value) { return (double)*(const float *)value; }
double msstd_sh_read_f64(const void *value) { return *(const double *)value; }
uint8_t msstd_sh_read_u8(const void *value) { return *(const uint8_t *)value; }
void msstd_sh_read_str(const void *value, MsString *out) { *out = ms_string_clone((const MsString *)value); }
void msstd_sh_read_bytes(const void *value, MsBytes *out) { *out = ms_bytes_from_span(ms_bytes_span((const MsBytes *)value)); }
const void *msstd_sh_list_view(const void *value, int64_t *len_out) {
  const MsList *l = value;
  *len_out = (int64_t)l->len;
  return l->ptr;
}
const void *msstd_sh_map_view(const void *table, int64_t idx, const void *value, int64_t *out4) {
  const MsShapeTable *t = table;
  const MsShape *s = ms_shape_at(t, (uint32_t)idx), *k = ms_shape_at(t, s->elem);
  const MsShape *v = s->kind == MS_SHAPE_MAP ? ms_shape_at(t, s->value) : NULL;
  const MsMap *m = value;
  const MsMapLayout lo = ms_map_layout_of(k->size, k->align, v != NULL ? v->size : 0, v != NULL ? v->align : 1);
  out4[0] = (int64_t)m->used; out4[1] = (int64_t)lo.stride;
  out4[2] = (int64_t)lo.key_offset; out4[3] = (int64_t)lo.value_offset;
  return m->slots;
}
int32_t msstd_sh_map_live(const void *entry) { return (*(const uint64_t *)entry & MS_MAP_LIVE) != 0 ? 1 : 0; }
void msstd_sh_text_at(const void *table, int64_t idx, const void *value, MsString *out) {
  *out = ms_string_empty();
  ms_shape_text_at((const MsShapeTable *)table, (uint32_t)idx, value, false, out);
}
void msstd_sh_object_text(const void *table, int64_t idx, const void *value, int32_t *found, MsString *out) {
  const MsShapeTable *t = table;
  const MsObjectCodec *codec = ms_object_codec(ms_shape_text(t, ms_shape_at(t, (uint32_t)idx)->name));
  *out = ms_string_empty();
  if (codec == NULL) { *found = 0; return; }
  *found = 1;
  codec->text(*(const MsObj *const *)value, out);
}
void msstd_sh_json_hook(const void *table, int64_t idx, const void *slot, int64_t limit, int64_t width,
                        int64_t base_depth, uint8_t html_safe, int32_t *rc_out, uint8_t *status_out,
                        uint8_t *lost_out, MsString *out) {
  const MsShapeTable *t = table;
  const MsShape *s = ms_shape_at(t, (uint32_t)idx);
  const MsShapeHook *hook = ms_shape_hook(t, (uint32_t)idx);
  if (hook == NULL || hook->json_encode == NULL) {
    *rc_out = -1; *status_out = 0; *lost_out = 0; *out = ms_string_empty(); return;
  }
  JsonHookCtx ctx = {.limit = limit, .width = width, .base_depth = base_depth, .html_safe = html_safe, .out = ms_string_empty()};
  MsOwnSlot own;
  const uint8_t rc = hook->json_encode(ms_own_gather(&own, t, s, slot), &ctx);
  ms_own_done(&own);
  *rc_out = (int32_t)rc; *status_out = ctx.status; *lost_out = ctx.lost; *out = ctx.out;
}
void msstd_sh_set_u8(uint8_t *dst, uint8_t v) { *dst = v; }
void msstd_sh_set_str(void *dst, const MsString *s) { *(MsString *)dst = ms_string_clone(s); }

uint8_t msstd_json_w_value(void *writer, const MsShapeTable *table, const void *slot) {
  JsonHookCtx *ctx = writer;
  const JsonWriteCb cb = (JsonWriteCb)atomic_load_explicit(&g_json_write_cb, memory_order_acquire);
  if (cb == NULL) return 1;
  uint8_t written_ok = 0;
  ctx->status = cb(table, slot, 1, ctx->limit, ctx->width > 0 ? 1 : 0, ctx->width, ctx->base_depth, 0,
                   ctx->html_safe, &ctx->lost, &written_ok, &ctx->out);
  return written_ok != 0 ? 0 : 1;
}
uint8_t msstd_json_stringify(const MsShapeTable *table, const void *value, uint8_t has_max_bytes,
                             int64_t max_bytes, uint8_t has_indent, int64_t indent, uint8_t strict,
                             uint8_t html_safe, MsString *out, MsString *err) {
  if (err != NULL) *err = ms_string_empty();
  const JsonWriteCb cb = (JsonWriteCb)atomic_load_explicit(&g_json_write_cb, memory_order_acquire);
  if (cb == NULL) return MS_STATUS_FAILED;
  uint8_t lost = 0, written_ok = 0;
  return cb(table, value, has_max_bytes, max_bytes, has_indent, indent, 0, strict, html_safe, &lost, &written_ok, out);
}
