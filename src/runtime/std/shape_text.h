/* ms_rt/shape_text.h: shape-driven text formatting, structural equality, and hashing. */
#ifndef MS_RUNTIME_STD_SHAPE_TEXT_H
#define MS_RUNTIME_STD_SHAPE_TEXT_H

#include "abi/shape.h"
#include "base/alloc.h"

void ms_shape_text_of(const MsShapeTable *table, const void *value, bool repr, MsString *out);
void ms_shape_text_at(const MsShapeTable *table, uint32_t shape, const void *value, bool repr, MsString *out);

typedef struct MsShapeBigIntOps {
  void (*text)(const void *cell, MsString *out);
  uint8_t (*equal)(const void *a, const void *b);
  uint64_t (*hash)(const void *cell);
} MsShapeBigIntOps;
void ms_shape_set_bigint(const MsShapeBigIntOps *ops);

/* ms-sig: msstd_test_repr(shape: *const ShapeTable, value: *const u8, out: *mut StrVal) @end */
void msstd_test_repr(const MsShapeTable *table, const void *value, MsString *out);
void msstd_value_text(const MsShapeTable *table, const void *value, MsString *out);
void msstd_value_to_string(const MsShapeTable *table, const void *value, MsString *out);
uint8_t msstd_value_equals(const MsShapeTable *table, const void *a, const void *b);
int64_t msstd_value_hash(const MsShapeTable *table, const void *value);

static inline int64_t ms_shape_read_signed(const MsShape *s, const uint8_t *p) {
  return s->size == 1 ? *(const int8_t *)(const void *)p
       : s->size == 2 ? *(const int16_t *)(const void *)p
       : s->size == 4 ? *(const int32_t *)(const void *)p
                      : *(const int64_t *)(const void *)p;
}
static inline uint64_t ms_shape_read_unsigned(const MsShape *s, const uint8_t *p) {
  return s->size == 1 ? *(const uint8_t *)(const void *)p
       : s->size == 2 ? *(const uint16_t *)(const void *)p
       : s->size == 4 ? *(const uint32_t *)(const void *)p
                      : *(const uint64_t *)(const void *)p;
}

typedef struct MsOwnSlot { uint8_t inline_buf[64], *heap, *buf; } MsOwnSlot;

static inline const uint8_t *ms_own_gather(MsOwnSlot *own, const MsShapeTable *table, const MsShape *shape,
                                           const uint8_t *slot) {
  own->heap = NULL; own->buf = NULL;
  if ((shape->flags & MS_SHAPE_EMBEDDED) == 0) return slot;
  own->heap = shape->size > sizeof own->inline_buf ? ms_alloc_zeroed(shape->size) : NULL;
  own->buf = own->heap != NULL ? own->heap : own->inline_buf;
  if (own->heap == NULL && shape->size > 0) __builtin_memset(own->inline_buf, 0, shape->size);
  uint32_t count = 0;
  const MsShapeMember *leaves = ms_shape_leaves(table, shape, &count);
  for (uint32_t at = 0; at < count; at++) {
    __builtin_memcpy(own->buf + leaves[at].tag, ms_shape_member_at(slot, &leaves[at]), leaves[at].count);
  }
  return own->buf;
}
static inline void ms_own_done(MsOwnSlot *own) { ms_free(own->heap); own->heap = own->buf = NULL; }

typedef struct MsObjectCodec {
  const char *name;
  void (*text)(const MsObj *object, MsString *out);
  uint8_t (*parse)(const MsString *text, MsObj **out);
} MsObjectCodec;
typedef const MsObjectCodec *(*MsObjectCodecFn)(const char *name);
void ms_shape_set_object_codec(MsObjectCodecFn fn);

uint8_t msstd_json_w_value(void *writer, const MsShapeTable *table, const void *slot);
uint8_t msstd_json_stringify(const MsShapeTable *table, const void *value, uint8_t has_max_bytes,
                             int64_t max_bytes, uint8_t has_indent, int64_t indent, uint8_t strict,
                             uint8_t html_safe, MsString *out, MsString *err);
uint8_t msstd_json_decode(const MsShapeTable *table, const MsString *text, uint8_t has_max_bytes,
                          int64_t max_bytes, uint8_t has_max_depth, int64_t max_depth, uint8_t has_max_values,
                          int64_t max_values, uint8_t ignore_unknown_fields, void *out, MsString *err);
typedef int64_t (*JsonCtorFn)(int64_t kind, uint8_t *payload, uint8_t *out);
uint8_t msstd_json_parse_tree(const MsString *text, uint8_t has_max_bytes, int64_t max_bytes,
                              uint8_t has_max_depth, int64_t max_depth, uint8_t has_max_values,
                              int64_t max_values, const MsTypeDesc *desc, JsonCtorFn ctor, uint8_t *out,
                              MsString *err);

#endif
