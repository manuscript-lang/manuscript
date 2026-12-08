/* runtime/core/num.h: the number natives (num.c, num_text.c): comparison, bit casts, conversions, parsing,
 * to_string of the scalar types and the precision forms of Float. */
#ifndef MS_RUNTIME_CORE_NUM_H
#define MS_RUNTIME_CORE_NUM_H

#include "base/string.h"

/* ms-op: msrt_float_from_bits bits_float */
/* ms-op: msrt_float_to_bits float_bits */
/* ms-op: msrt_float32_from_bits float32_bits_float */
/* ms-op: msrt_float32_to_bits float32_bits */
/* ms-op: msrt_float_truncate_to_int ftruncate_int */
/* ms-op: msstd_math_ceil fceil */
/* ms-op: msstd_math_floor ffloor */
/* ms-op: msstd_math_sqrt fsqrt */
/* ms-op: msstd_math_truncate ftrunc */
uint8_t msrt_float_to_float32(double v, float *out);
void msrt_float_to_precision(double v, int64_t digits, MsString *out);
void msrt_float_to_exponential(double v, int64_t digits, MsString *out);
void msrt_float_to_fixed(double v, int64_t digits, MsString *out);
uint8_t msrt_numbers_parse_int(const MsString *text, int64_t radix, int64_t *out);
uint8_t msrt_numbers_parse_float(const MsString *text, double *out);
uint8_t msrt_string_parse_int(const MsString *s, int64_t *out);
uint8_t msrt_string_parse_float(const MsString *s, double *out);
void msrt_int_to_string(int64_t v, MsString *out);
void msrt_uint_to_string(int64_t v, MsString *out);
/* ms-sig: msrt_int_to_string_radix(v: i64, radix: i64, out: *mut StrVal) -> u8 @end */
uint8_t msrt_int_to_string_radix(int64_t v, int64_t radix, MsString *out);
/* ms-sig: msrt_uint_to_string_radix(v: i64, radix: i64, out: *mut StrVal) -> u8 */
uint8_t msrt_uint_to_string_radix(int64_t v, int64_t radix, MsString *out);
void msrt_float_to_string(double v, MsString *out);
void msrt_float32_to_string(double v, MsString *out);
void msrt_bool_to_string(uint8_t v, MsString *out);

#endif
