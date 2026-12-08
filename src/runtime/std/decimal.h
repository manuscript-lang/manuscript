/* runtime/std/decimal.h: Decimal (inline24) compiler/shape ABI and OpenSSL split/pack helpers. */
#ifndef MS_RUNTIME_STD_DECIMAL_H
#define MS_RUNTIME_STD_DECIMAL_H

#include "abi/status.h"
#include "base/string.h"

typedef struct MsBigCell MsBigCell;

typedef struct MsDecimal {
  uint64_t low;
  int64_t high;
  int64_t exponent;
} MsDecimal;
/* ms-repr: Decimal inline24 */

void msstd_decimal_add(const MsDecimal *a, const MsDecimal *b, MsDecimal *out);
void msstd_decimal_subtract(const MsDecimal *a, const MsDecimal *b, MsDecimal *out);
void msstd_decimal_multiply(const MsDecimal *a, const MsDecimal *b, MsDecimal *out);
void msstd_decimal_divide(const MsDecimal *a, const MsDecimal *b, MsDecimal *out);
void msstd_decimal_negate(const MsDecimal *a, MsDecimal *out);
int64_t msstd_decimal_compare(const MsDecimal *a, const MsDecimal *b);
uint8_t msstd_decimal_parse(const MsString *text, MsDecimal *out);
void msstd_decimal_from_int(int64_t n, MsDecimal *out);
void msstd_decimal_from_uint(int64_t n, MsDecimal *out);
double msstd_decimal_to_float(const MsDecimal *a);
void msstd_decimal_to_string(const MsDecimal *a, MsString *out);
MsBigCell *msstd_decimal_split(const MsDecimal *d, int64_t *exp_out);
uint8_t msstd_decimal_from_big(const MsBigCell *coeff, int64_t exp, MsDecimal *out);

void msrt_int_to_decimal(int64_t v, MsDecimal *out);
void msrt_int8_to_decimal(int64_t v, MsDecimal *out);
void msrt_int16_to_decimal(int64_t v, MsDecimal *out);
void msrt_int32_to_decimal(int64_t v, MsDecimal *out);
void msrt_int64_to_decimal(int64_t v, MsDecimal *out);
void msrt_uint8_to_decimal(int64_t v, MsDecimal *out);
void msrt_uint16_to_decimal(int64_t v, MsDecimal *out);
void msrt_uint32_to_decimal(int64_t v, MsDecimal *out);
void msrt_uint64_to_decimal(int64_t v, MsDecimal *out);

#endif
