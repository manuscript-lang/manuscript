/* runtime/core/num_sized.h: the receiver operations of the sized number types (num_sized.c), named
 * `msrt_<type>_<operation>` as lowering names a bodiless standard operation. Integers travel as an int64 holding
 * the value (UInt64 as its bit pattern); an operation that can have no result returns a presence flag and writes
 * the value through `out`. */
#ifndef MS_RUNTIME_CORE_NUM_SIZED_H
#define MS_RUNTIME_CORE_NUM_SIZED_H

#include "base/string.h"

#define DECLARE_HEX_BIN(name)                                                                                    \
  void msrt_##name##_to_hex(int64_t v, MsString *out);                                                           \
  void msrt_##name##_to_binary(int64_t v, MsString *out);
#define DECLARE_RADIX(name)                                                                                      \
  uint8_t msrt_##name##_to_string_radix(int64_t v, int64_t radix, MsString *out);                                \
  DECLARE_HEX_BIN(name)

DECLARE_HEX_BIN(int)
DECLARE_RADIX(int8)
DECLARE_RADIX(int16)
DECLARE_RADIX(int32)
DECLARE_RADIX(int64)
DECLARE_RADIX(uint8)
DECLARE_RADIX(uint16)
DECLARE_RADIX(uint32)
DECLARE_RADIX(uint64)

#undef DECLARE_RADIX
#undef DECLARE_HEX_BIN

/* The natives above, as the signature table reads them. */
/* ms-op: msrt_int8_compare icompare */
/* ms-op: msrt_int16_compare icompare */
/* ms-op: msrt_int32_compare icompare */
/* ms-op: msrt_int64_compare icompare */
/* ms-op: msrt_uint8_compare icompare */
/* ms-op: msrt_uint16_compare icompare */
/* ms-op: msrt_uint32_compare icompare */
/* ms-op: msrt_uint64_compare icompare */
/* ms-op: msrt_int_sign isign */
/* ms-op: msrt_int8_sign isign */
/* ms-op: msrt_int16_sign isign */
/* ms-op: msrt_int32_sign isign */
/* ms-op: msrt_int64_sign isign */
/* ms-op: msrt_int_abs iabs */
/* ms-op: msrt_int64_abs iabs */
/* ms-op: msrt_int8_abs sized_abs */
/* ms-op: msrt_int16_abs sized_abs */
/* ms-op: msrt_int32_abs sized_abs */
/* ms-op: msrt_int_to_float to_float */
/* ms-op: msrt_int_to_float32 to_float */
/* ms-op: msrt_int8_to_float to_float */
/* ms-op: msrt_int8_to_float32 to_float */
/* ms-op: msrt_int16_to_float to_float */
/* ms-op: msrt_int16_to_float32 to_float */
/* ms-op: msrt_int32_to_float to_float */
/* ms-op: msrt_int32_to_float32 to_float */
/* ms-op: msrt_int64_to_float to_float */
/* ms-op: msrt_int64_to_float32 to_float */
/* ms-op: msrt_uint8_to_float to_float */
/* ms-op: msrt_uint8_to_float32 to_float */
/* ms-op: msrt_uint16_to_float to_float */
/* ms-op: msrt_uint16_to_float32 to_float */
/* ms-op: msrt_uint32_to_float to_float */
/* ms-op: msrt_uint32_to_float32 to_float */
/* ms-op: msrt_uint64_to_float uint_to_float */
/* ms-op: msrt_uint64_to_float32 uint_to_float */
/* ms-op: msrt_int8_to_int16 widen */
/* ms-op: msrt_int8_to_int32 widen */
/* ms-op: msrt_int8_to_int64 widen */
/* ms-op: msrt_int8_to_int widen */
/* ms-op: msrt_int16_to_int64 widen */
/* ms-op: msrt_int16_to_int widen */
/* ms-op: msrt_int32_to_int64 widen */
/* ms-op: msrt_int32_to_int widen */
/* ms-op: msrt_uint8_to_int widen */
/* ms-op: msrt_uint16_to_int widen */
/* ms-op: msrt_uint32_to_int64 widen */
/* ms-op: msrt_uint32_to_int widen */
/* ms-op: msrt_int_to_int64 widen */
/* ms-op: msrt_float32_is_nan fis_nan */
/* ms-op: msrt_float32_is_finite fis_finite */
/* ms-op: msrt_float32_compare fcompare */
/* ms-op: msrt_float32_abs fabs */
/* ms-op: msrt_float32_sign fsign */
/* ms-op: msrt_float32_to_float float_widen */
/* ms-op: msrt_float32_to_float64 float_widen */
/* ms-op: msrt_float_abs fabs */
/* ms-op: msrt_float_sign fsign */
/* ms-op: msrt_int16_to_int8 narrow */
/* ms-op: msrt_int32_to_int8 narrow */
/* ms-op: msrt_int32_to_int16 narrow */
/* ms-op: msrt_uint16_to_uint8 narrow */
/* ms-op: msrt_uint32_to_int32 narrow */
/* ms-op: msrt_int_to_int8 narrow */
/* ms-op: msrt_int_to_int16 narrow */
/* ms-op: msrt_int_to_int32 narrow */
/* ms-op: msrt_int_to_uint8 narrow */
/* ms-op: msrt_int_to_uint16 narrow */
/* ms-op: msrt_int_to_uint32 narrow */
/* ms-op: msrt_int_to_uint64 narrow */
/* ms-op: msrt_uint64_to_int narrow */
/* ms-op: msrt_uint64_to_uint8 narrow */
/* ms-op: msrt_uint64_to_uint32 narrow */
/* ms-sig: msrt_int8_to_string_radix(v: i64, radix: i64, out: *mut StrVal) -> u8 @end */
/* ms-sig: msrt_int16_to_string_radix(v: i64, radix: i64, out: *mut StrVal) -> u8 @end */
/* ms-sig: msrt_int32_to_string_radix(v: i64, radix: i64, out: *mut StrVal) -> u8 @end */
/* ms-sig: msrt_int64_to_string_radix(v: i64, radix: i64, out: *mut StrVal) -> u8 @end */
/* ms-sig: msrt_uint8_to_string_radix(v: i64, radix: i64, out: *mut StrVal) -> u8 @end */
/* ms-sig: msrt_uint16_to_string_radix(v: i64, radix: i64, out: *mut StrVal) -> u8 @end */
/* ms-sig: msrt_uint32_to_string_radix(v: i64, radix: i64, out: *mut StrVal) -> u8 @end */
/* ms-sig: msrt_uint64_to_string_radix(v: i64, radix: i64, out: *mut StrVal) -> u8 @end */
/* ms-op: msrt_float32_truncate_to_int ftruncate_int */

#endif
