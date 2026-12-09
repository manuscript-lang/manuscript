/* abi/c_layout.h: how the fields of a C aggregate are placed, in one place for the checker (which sizes `extern type`
 * values for `c_size`) and the MIR (which lays out memory and passes C structs by value). Fields go in declaration
 * order at their natural alignment; a union overlays them; a packed struct has no padding. */
#ifndef MS_ABI_C_LAYOUT_H
#define MS_ABI_C_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>

typedef enum AbiCKind { ABI_C_STRUCT, ABI_C_PACKED, ABI_C_UNION } AbiCKind;

typedef struct AbiCAgg {
  AbiCKind kind;
  uint32_t size, align;
} AbiCAgg;

static inline AbiCAgg abi_c_agg(AbiCKind kind) { return (AbiCAgg){.kind = kind, .align = 1}; }

/* Places a field of `size` bytes aligned to `align` and returns its offset. */
static inline uint32_t abi_c_field(AbiCAgg *agg, uint32_t size, uint32_t align) {
  uint32_t offset = 0;
  if (agg->kind == ABI_C_PACKED) {
    offset = agg->size;
    agg->size += size;
    return offset;
  }
  if (agg->kind == ABI_C_STRUCT) offset = (agg->size + align - 1) / align * align;
  agg->size = agg->kind == ABI_C_UNION ? (size > agg->size ? size : agg->size) : offset + size;
  if (align > agg->align) agg->align = align;
  return offset;
}

/* The size of the whole: rounded up to the alignment, except for a packed struct. */
static inline uint32_t abi_c_size(const AbiCAgg *agg) {
  return agg->kind == ABI_C_PACKED ? agg->size : (agg->size + agg->align - 1) / agg->align * agg->align;
}

#endif
