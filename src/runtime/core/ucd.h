/* runtime/core/ucd.h: readers for the embedded Unicode 17.0.0 tables (ucd.bin via EmbedBlob.cmake): the
 * normalization and case records of a scalar. */
#ifndef MS_RUNTIME_CORE_UCD_H
#define MS_RUNTIME_CORE_UCD_H

#include "base/safe.h"

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "ucd.bin assumes a little-endian host");

#define MS_UCD_VERSION "17.0.0"
#define MS_UCD_MID_BITS 9
#define MS_UCD_LEAF_BITS 4
#define MS_UCD_COMP_COUNT 961

enum {
  MS_UCD_OFF_COMP_KEY = 0,
  MS_UCD_OFF_COMP_VALUE = 7688,
  MS_UCD_OFF_CASE_RECORD = 11532,
  MS_UCD_OFF_NORM_MID = 14952,
  MS_UCD_OFF_NORM_LEAF = 19752,
  MS_UCD_OFF_NORM_RECORD = 40200,
  MS_UCD_OFF_POOL = 63558,
  MS_UCD_OFF_CASE_MID = 77542,
  MS_UCD_OFF_CASE_LEAF = 81702,
  MS_UCD_OFF_CASE_POOL = 92230,
  MS_UCD_OFF_NORM_TOP = 92550,
  MS_UCD_OFF_CASE_TOP = 94726,
};

extern const uint8_t ms_ucd[];
extern const size_t ms_ucd_size;

/* Normalization record of a scalar: [info, pool offset, lengths]. `info` holds the combining class in bits
 * 0..7 and the flags below it in bits 8 and up. The low four bits of `lengths` count the UTF-16 units of the
 * canonical decomposition, the rest those of the compatibility one when it differs (zero: the canonical one,
 * or none). Canonical units sit at the offset, the compatibility ones after them. */
enum {
  MS_UCD_NFD_NOT_YES = 1u << 8,
  MS_UCD_NFKD_NOT_YES = 1u << 9,
  MS_UCD_NFC_NOT_YES = 1u << 10,
  MS_UCD_NFKC_NOT_YES = 1u << 11,
  MS_UCD_COMP_FIRST = 1u << 12,
  MS_UCD_COMP_SECOND = 1u << 13,
  MS_UCD_CASED = 1,
  MS_UCD_CASE_IGNORABLE = 2,
  MS_UCD_CASE_SPECIAL = 1 << 30
};

typedef struct MsUcdNorm {
  uint16_t info;
  uint16_t offset;
  uint16_t lengths;
} MsUcdNorm;

typedef struct MsUcdCase {
  int32_t lower;
  int32_t upper;
  int32_t flags;
} MsUcdCase;

static inline uint16_t ms_ucd_u16(size_t offset, size_t index) {
  uint16_t v;
  __builtin_memcpy(&v, ms_ucd + offset + index * sizeof v, sizeof v);
  return v;
}

static inline uint32_t ms_ucd_u32(size_t offset, size_t index) {
  uint32_t v;
  __builtin_memcpy(&v, ms_ucd + offset + index * sizeof v, sizeof v);
  return v;
}

static inline int32_t ms_ucd_i32(size_t offset, size_t index) {
  int32_t v;
  __builtin_memcpy(&v, ms_ucd + offset + index * sizeof v, sizeof v);
  return v;
}

static inline uint64_t ms_ucd_u64(size_t offset, size_t index) {
  uint64_t v;
  __builtin_memcpy(&v, ms_ucd + offset + index * sizeof v, sizeof v);
  return v;
}

static inline size_t ms_ucd_lookup(size_t top_off, size_t mid_off, size_t leaf_off, uint32_t scalar) {
  const uint32_t mid_blocks = 1u << (MS_UCD_MID_BITS - MS_UCD_LEAF_BITS);
  const size_t mid_at = (size_t)ms_ucd[top_off + (scalar >> MS_UCD_MID_BITS)] * mid_blocks +
                        ((scalar >> MS_UCD_LEAF_BITS) & (mid_blocks - 1u));
  const size_t leaf_at = (size_t)ms_ucd_u16(mid_off, mid_at) * (1u << MS_UCD_LEAF_BITS) +
                         (scalar & ((1u << MS_UCD_LEAF_BITS) - 1u));
  return (size_t)ms_ucd_u16(leaf_off, leaf_at);
}

/* The normalization record of a scalar (at most 0x10FFFF). */
static inline MsUcdNorm ms_ucd_norm_of(uint32_t scalar) {
  const size_t idx = ms_ucd_lookup(MS_UCD_OFF_NORM_TOP, MS_UCD_OFF_NORM_MID, MS_UCD_OFF_NORM_LEAF, scalar);
  return (MsUcdNorm){
      .info = ms_ucd_u16(MS_UCD_OFF_NORM_RECORD, 3u * idx),
      .offset = ms_ucd_u16(MS_UCD_OFF_NORM_RECORD, 3u * idx + 1u),
      .lengths = ms_ucd_u16(MS_UCD_OFF_NORM_RECORD, 3u * idx + 2u),
  };
}

/* The case record of a scalar: [lowercase field, uppercase field, Cased and Case_Ignorable bits]. A field
 * below MS_UCD_CASE_SPECIAL is the signed distance to the one-scalar mapping; otherwise bits 16..29 count the
 * UTF-16 units of the mapping and bits 0..15 are their offset in the case pool. */
static inline MsUcdCase ms_ucd_case_of(uint32_t scalar) {
  const size_t idx = ms_ucd_lookup(MS_UCD_OFF_CASE_TOP, MS_UCD_OFF_CASE_MID, MS_UCD_OFF_CASE_LEAF, scalar);
  return (MsUcdCase){
      .lower = ms_ucd_i32(MS_UCD_OFF_CASE_RECORD, 3u * idx),
      .upper = ms_ucd_i32(MS_UCD_OFF_CASE_RECORD, 3u * idx + 1u),
      .flags = ms_ucd_i32(MS_UCD_OFF_CASE_RECORD, 3u * idx + 2u),
  };
}

static inline uint16_t ms_ucd_pool_at(size_t index) {
  return ms_ucd_u16(MS_UCD_OFF_POOL, index);
}

static inline uint16_t ms_ucd_case_pool_at(size_t index) {
  return ms_ucd_u16(MS_UCD_OFF_CASE_POOL, index);
}

static inline uint64_t ms_ucd_comp_key_at(size_t index) {
  return ms_ucd_u64(MS_UCD_OFF_COMP_KEY, index);
}

static inline uint32_t ms_ucd_comp_value_at(size_t index) {
  return ms_ucd_u32(MS_UCD_OFF_COMP_VALUE, index);
}

#endif
