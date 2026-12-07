/* @std/math natives: libm for the functions of Float, and 128-bit arithmetic for the wide-word helpers. */
#include <limits.h>
#include <math.h>
#include <stdint.h>

#include "abi/status.h"
#include "base/bytes.h"
#include "base/wide.h"
#include "runtime/std/stdmath.h"

enum { MAX_SAFE_INTEGER_BITS = 53 };

typedef unsigned __int128 WideWord;

/* ---- functions of one Float ---- */

double msstd_math_ceil(double v) {
  return ceil(v);
}
double msstd_math_floor(double v) {
  return floor(v);
}
double msstd_math_sqrt(double v) {
  return sqrt(v);
}
double msstd_math_truncate(double v) {
  return trunc(v);
}

/* Ties toward positive infinity, signed zero kept: `round(-0.2)` is -0. */
double msstd_math_round(double v) {
  if (!isfinite(v) || v == 0.0) {
    return v;
  }
  double rounded = floor(v);
  if (v - rounded >= 0.5) {
    rounded += 1.0;
  }
  return rounded == 0.0 ? copysign(0.0, v) : rounded;
}

/* A beyond-int exponent overflows or underflows every nonzero finite value, so clamping keeps every result.
 */
double msstd_math_ldexp(double fraction, int64_t exponent) {
  int64_t clamped = exponent;
  if (clamped < INT_MIN) {
    clamped = INT_MIN;
  }
  if (clamped > INT_MAX) {
    clamped = INT_MAX;
  }
  return ldexp(fraction, (int)clamped);
}

void msstd_math_frexp(double value, MsBinaryFloatParts *out) {
  int exponent = 0;
  out->fraction =
      isfinite(value) ? frexp(value, &exponent) : value; /* the exponent of infinity and NaN is unspecified */
  out->exponent = exponent;
}

void msstd_math_modf(double value, MsFloatParts *out) {
  double integer = 0.0;
  out->fraction = modf(value, &integer);
  out->integer = integer;
}

uint8_t msstd_math_is_integer(double v) {
  return isfinite(v) && v == trunc(v);
}
uint8_t msstd_math_is_safe_integer(double v) {
  return msstd_math_is_integer(v) && fabs(v) <= (double)((INT64_C(1) << MAX_SAFE_INTEGER_BITS) - 1);
}
uint8_t msstd_math_sign_bit(double value) {
  return signbit(value) != 0;
}

/* ---- wide words ---- */

void msstd_math_add_with_carry(uint64_t left, uint64_t right, uint8_t carry, MsWordSum *out) {
  const WideWord total = (WideWord)left + right + (carry != 0);
  out->sum = (uint64_t)total;
  out->carry = (uint8_t)(total >> 64);
}

void msstd_math_subtract_with_borrow(uint64_t left, uint64_t right, uint8_t borrow, MsWordDifference *out) {
  const WideWord taken = (WideWord)right + (borrow != 0);
  out->difference = (uint64_t)((WideWord)left - taken);
  out->borrow = left < taken;
}

void msstd_math_multiply_wide(uint64_t left, uint64_t right, MsWideProduct *out) {
  const WideWord product = (WideWord)left * right;
  out->high = (uint64_t)(product >> 64);
  out->low = (uint64_t)product;
}

uint8_t msstd_math_divide_wide(uint64_t high, uint64_t low, uint64_t divisor, MsWordDivision *out) {
  if (divisor == 0) {
    return MS_STATUS_INVALID_INPUT;
  }
  if (high >= divisor) {
    return MS_STATUS_OUT_OF_RANGE;
  }
  out->quotient = ms_wide_divide(high, low, divisor, &out->remainder);
  return MS_STATUS_OK;
}

uint8_t msstd_math_remainder_wide(uint64_t high, uint64_t low, uint64_t divisor, uint64_t *out) {
  if (divisor == 0) {
    return MS_STATUS_INVALID_INPUT;
  }
  (void)ms_wide_divide(high % divisor, low, divisor, out);
  return MS_STATUS_OK;
}
