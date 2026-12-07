/* ms_rt/stdmath.h: the @std/math natives that are not a bare libm call (src/runtime/std/stdmath.c). The libm
 * functions of Float are bound directly in src/stdlib/internal/math.ms; the four that lowering turns into
 * instructions (`ceil`, `floor`, `sqrt`, `truncate`), `round` (ties toward positive infinity), the integer tests
 * and the wide-word helpers stay here. The wide-word helpers return their pair through `out`. */
#ifndef MS_RUNTIME_STD_STDMATH_H
#define MS_RUNTIME_STD_STDMATH_H

#include "abi/status.h"
#include "base/bytes.h"

/* `WordSum`, `WordDifference`, `WideProduct`, `WordDivision`, `BinaryFloatParts` and `FloatParts`, in
 * declaration order. */
typedef struct MsWordSum {
  uint64_t sum;
  uint8_t carry;
} MsWordSum;
typedef struct MsWordDifference {
  uint64_t difference;
  uint8_t borrow;
} MsWordDifference;
typedef struct MsWideProduct {
  uint64_t high, low;
} MsWideProduct;
typedef struct MsWordDivision {
  uint64_t quotient, remainder;
} MsWordDivision;
typedef struct MsBinaryFloatParts {
  double fraction;
  int64_t exponent;
} MsBinaryFloatParts;
typedef struct MsFloatParts {
  double integer, fraction;
} MsFloatParts;

/* ms-sig: msstd_math_add_with_carry(left: u64, right: u64, carry: u8, out: *mut WordSumOut) @domain=number
 * */
void msstd_math_add_with_carry(uint64_t left, uint64_t right, uint8_t carry, MsWordSum *out);
/* ms-op: msstd_math_ceil fceil */
double msstd_math_ceil(double v);
/* ms-sig: msstd_math_divide_wide(high: u64, low: u64, divisor: u64, out: *mut WordDivisionOut) -> u8
 * @domain=number @end */
uint8_t msstd_math_divide_wide(uint64_t high, uint64_t low, uint64_t divisor, MsWordDivision *out);
/* ms-op: msstd_math_floor ffloor */
double msstd_math_floor(double v);
/* ms-sig: msstd_math_frexp(value: f64, out: *mut BinaryFloatPartsOut) @domain=number @end */
void msstd_math_frexp(double value, MsBinaryFloatParts *out);
/* ms-sig: msstd_math_is_integer(v: f64) -> u8 @domain=number @end */
uint8_t msstd_math_is_integer(double v);
/* ms-sig: msstd_math_is_safe_integer(v: f64) -> u8 @domain=number @end */
uint8_t msstd_math_is_safe_integer(double v);
/* ms-sig: msstd_math_ldexp(fraction: f64, exponent: i64) -> f64 @domain=number @end */
double msstd_math_ldexp(double fraction, int64_t exponent);
/* ms-sig: msstd_math_modf(value: f64, out: *mut FloatPartsOut) @domain=number @end */
void msstd_math_modf(double value, MsFloatParts *out);
/* ms-sig: msstd_math_multiply_wide(left: u64, right: u64, out: *mut WideProductOut) @domain=number @end */
void msstd_math_multiply_wide(uint64_t left, uint64_t right, MsWideProduct *out);
/* ms-sig: msstd_math_remainder_wide(high: u64, low: u64, divisor: u64, out: *mut u64) -> u8 @domain=number
 * */
uint8_t msstd_math_remainder_wide(uint64_t high, uint64_t low, uint64_t divisor, uint64_t *out);
/* ms-sig: msstd_math_round(v: f64) -> f64 @domain=number @end */
double msstd_math_round(double v);
/* ms-sig: msstd_math_sign_bit(value: f64) -> u8 @domain=number @end */
uint8_t msstd_math_sign_bit(double value);
/* ms-op: msstd_math_sqrt fsqrt */
double msstd_math_sqrt(double v);
/* ms-sig: msstd_math_subtract_with_borrow(left: u64, right: u64, borrow: u8, out: *mut WordDifferenceOut)
 * @domain=number @end */
void msstd_math_subtract_with_borrow(uint64_t left, uint64_t right, uint8_t borrow, MsWordDifference *out);
/* ms-op: msstd_math_truncate ftrunc */
double msstd_math_truncate(double v);

#endif
