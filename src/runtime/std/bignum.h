/* runtime/std/bignum.h: OpenSSL BIGNUM-backed BigInt and inline24 Decimal FFI bridge. */
#ifndef MS_RUNTIME_STD_BIGNUM_H
#define MS_RUNTIME_STD_BIGNUM_H

#include "abi/status.h"
#include "base/desc.h"
#include "base/string.h"

typedef struct MsBigCell MsBigCell;

typedef struct MsDecimal { uint64_t low; int64_t high; int64_t exponent; } MsDecimal;

const void *msstd_big_bn(const MsBigCell *a);
MsBigCell *msstd_big_wrap(void *bn);
void *msstd_bn_ctx(void);
void msstd_bn_must(int32_t ok);
uint8_t msstd_bn_is_no_inverse(void);
uint8_t msstd_bigint_equal(const MsBigCell *a, const MsBigCell *b);
void msrt_bigint_to_string(const MsBigCell *a, MsString *out);
uint64_t ms_bigint_hash(const MsBigCell *a);
uint8_t msstd_bigint_parse_dec(const MsString *text, MsBigCell **out);

void msstd_decimal_negate(const MsDecimal *a, MsDecimal *out);
uint8_t msstd_decimal_parse(const MsString *text, MsDecimal *out);
void msstd_decimal_from_int(int64_t n, MsDecimal *out);
void msstd_decimal_from_uint(int64_t n, MsDecimal *out);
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
