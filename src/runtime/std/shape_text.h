/* ms_rt/shape_text.h: the text form of a value, read through its shape table (abi/shape.h). `repr` is the
 * quoted form test failures print: strings in quotes, record fields in declaration order, case names bare.
 * The plain form is what interpolation shows: strings raw (an empty string nested in a container shows as
 * `""`), record fields by name, other cases as `Type.Case`. Nesting past 64 levels shows `...`. */
#ifndef MS_RUNTIME_STD_SHAPE_TEXT_H
#define MS_RUNTIME_STD_SHAPE_TEXT_H

#include "abi/shape.h"
#include "base/alloc.h"

/* The text form of the value at `value`, of the table's root shape. */
void ms_shape_text_of(const MsShapeTable *table, const void *value, bool repr, MsString *out);

/* The same for the value of shape `shape` of the table, such as a map key. */
void ms_shape_text_at(const MsShapeTable *table, uint32_t shape, const void *value, bool repr, MsString *out);

/* Operations on BigInt handles registered once the BigInt natives construct a handle, keeping ms_std_text decoupled from ms_std_bignum. */
typedef struct MsShapeBigIntOps {
  void (*text)(const void *cell, MsString *out);
  uint8_t (*equal)(const void *a, const void *b);
  uint64_t (*hash)(const void *cell);
} MsShapeBigIntOps;
void ms_shape_set_bigint(const MsShapeBigIntOps *ops);

/* ms-sig: msstd_test_repr(shape: *const ShapeTable, value: *const u8, out: *mut StrVal) @end */
void msstd_test_repr(const MsShapeTable *table, const void *value, MsString *out);

/* ms-sig: msstd_value_text(shape: *const ShapeTable, value: *const u8, out: *mut StrVal) @end */
void msstd_value_text(const MsShapeTable *table, const void *value, MsString *out);

/* ms-sig: msstd_value_to_string(shape: *const ShapeTable, value: *const u8, out: *mut StrVal) @end */
void msstd_value_to_string(const MsShapeTable *table, const void *value, MsString *out);

/* ms-sig: msstd_value_equals(shape: *const ShapeTable, a: *const u8, b: *const u8) -> bool @end */
uint8_t msstd_value_equals(const MsShapeTable *table, const void *a, const void *b);
/* ms-sig: msstd_value_hash(shape: *const ShapeTable, value: *const u8) -> i64 @end */
int64_t msstd_value_hash(const MsShapeTable *table, const void *value);

static inline int64_t ms_shape_read_signed(const MsShape *shape, const uint8_t *slot) {
  switch (shape->size) {
  case 1: return *(const int8_t *)(const void *)slot;
  case 2: return *(const int16_t *)(const void *)slot;
  case 4: return *(const int32_t *)(const void *)slot;
  default: return *(const int64_t *)(const void *)slot;
  }
}

static inline uint64_t ms_shape_read_unsigned(const MsShape *shape, const uint8_t *slot) {
  switch (shape->size) {
  case 1: return *(const uint8_t *)(const void *)slot;
  case 2: return *(const uint16_t *)(const void *)slot;
  case 4: return *(const uint32_t *)(const void *)slot;
  default: return *(const uint64_t *)(const void *)slot;
  }
}

typedef struct MsOwnSlot {
  uint8_t inline_buf[64];
  uint8_t *heap;
  uint8_t *buf;
} MsOwnSlot;

static inline uint8_t *ms_own_buf(MsOwnSlot *own, const MsShape *shape) {
  own->heap = shape->size > sizeof own->inline_buf ? ms_alloc_zeroed(shape->size) : NULL;
  own->buf = own->heap != NULL ? own->heap : own->inline_buf;
  if (own->heap == NULL && shape->size > 0) __builtin_memset(own->inline_buf, 0, shape->size);
  return own->buf;
}

static inline const uint8_t *ms_own_gather(MsOwnSlot *own, const MsShapeTable *table, const MsShape *shape,
                                           const uint8_t *slot) {
  own->heap = NULL;
  own->buf = NULL;
  if ((shape->flags & MS_SHAPE_EMBEDDED) == 0) return slot;
  uint8_t *bytes = ms_own_buf(own, shape);
  uint32_t count = 0;
  const MsShapeMember *leaves = ms_shape_leaves(table, shape, &count);
  for (uint32_t at = 0; at < count; at++) {
    __builtin_memcpy(bytes + leaves[at].tag, ms_shape_member_at(slot, &leaves[at]), leaves[at].count);
  }
  return bytes;
}

static inline uint8_t *ms_own_target(MsOwnSlot *own, const MsShape *shape, uint8_t *slot) {
  own->heap = NULL;
  own->buf = NULL;
  return (shape->flags & MS_SHAPE_EMBEDDED) == 0 ? slot : ms_own_buf(own, shape);
}

static inline void ms_own_scatter(const MsOwnSlot *own, const MsShapeTable *table, const MsShape *shape,
                                  uint8_t *slot) {
  if ((shape->flags & MS_SHAPE_EMBEDDED) == 0 || own->buf == NULL) return;
  uint32_t count = 0;
  const MsShapeMember *leaves = ms_shape_leaves(table, shape, &count);
  for (uint32_t at = 0; at < count; at++) {
    __builtin_memcpy((uint8_t *)(uintptr_t)ms_shape_member_at(slot, &leaves[at]), own->buf + leaves[at].tag,
                     leaves[at].count);
  }
}

static inline void ms_own_done(MsOwnSlot *own) {
  if (own->heap != NULL) ms_free(own->heap);
  own->heap = NULL;
  own->buf = NULL;
}

#endif
