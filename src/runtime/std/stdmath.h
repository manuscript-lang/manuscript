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

void msstd_math_add_with_carry(uint64_t left, uint64_t right, uint8_t carry, MsWordSum *out);
/* ms-op: msstd_math_ceil fceil */
double msstd_math_ceil(double v);
uint8_t msstd_math_divide_wide(uint64_t high, uint64_t low, uint64_t divisor, MsWordDivision *out);
/* ms-op: msstd_math_floor ffloor */
double msstd_math_floor(double v);
void msstd_math_frexp(double value, MsBinaryFloatParts *out);
uint8_t msstd_math_is_integer(double v);
uint8_t msstd_math_is_safe_integer(double v);
double msstd_math_ldexp(double fraction, int64_t exponent);
void msstd_math_modf(double value, MsFloatParts *out);
void msstd_math_multiply_wide(uint64_t left, uint64_t right, MsWideProduct *out);
uint8_t msstd_math_remainder_wide(uint64_t high, uint64_t low, uint64_t divisor, uint64_t *out);
double msstd_math_round(double v);
uint8_t msstd_math_sign_bit(double value);
/* ms-op: msstd_math_sqrt fsqrt */
double msstd_math_sqrt(double v);
void msstd_math_subtract_with_borrow(uint64_t left, uint64_t right, uint8_t borrow, MsWordDifference *out);
/* ms-op: msstd_math_truncate ftrunc */
double msstd_math_truncate(double v);

#endif
