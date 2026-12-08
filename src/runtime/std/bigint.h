/* runtime/std/bigint.h: Slim OpenSSL BIGNUM-backed BigInt object and C/Manuscript ABI primitives. */
#ifndef MS_RUNTIME_STD_BIGINT_H
#define MS_RUNTIME_STD_BIGINT_H

#include "abi/status.h"
#include "base/desc.h"
#include "base/string.h"

typedef struct MsBigCell MsBigCell;
/* ms-repr: BigInt value */

MsBigCell *msstd_bigint_from_int(int64_t value);
MsBigCell *msstd_bigint_from_u64(int64_t value);
MsBigCell *msstd_bigint_from_seconds_nanos(int64_t seconds, int64_t nanoseconds);
MsBigCell *msstd_bigint_add(const MsBigCell *a, const MsBigCell *b);
MsBigCell *msstd_bigint_subtract(const MsBigCell *a, const MsBigCell *b);
MsBigCell *msstd_bigint_multiply(const MsBigCell *a, const MsBigCell *b);
MsBigCell *msstd_bigint_quotient(const MsBigCell *a, const MsBigCell *b);
MsBigCell *msstd_bigint_modulo(const MsBigCell *a, const MsBigCell *b);
int64_t msstd_bigint_compare(const MsBigCell *a, const MsBigCell *b);
uint8_t msstd_bigint_equal(const MsBigCell *a, const MsBigCell *b);
MsBigCell *msstd_bigint_negate(const MsBigCell *a);
MsBigCell *msstd_bigint_gcd(const MsBigCell *a, const MsBigCell *b);
uint8_t msstd_bigint_pow_mod(const MsBigCell *a, const MsBigCell *exp, const MsBigCell *mod, MsBigCell **out);
uint8_t msstd_bigint_inverse_mod(const MsBigCell *a, const MsBigCell *mod, MsBigCell **out);
void msrt_bigint_to_string(const MsBigCell *a, MsString *out);
uint64_t ms_bigint_hash(const MsBigCell *a);
uint8_t ms_bigint_parse_dec(const MsString *text, MsBigCell **out);

int64_t msstd_big_sign(const MsBigCell *a);
int64_t msstd_big_bits(const MsBigCell *a);
MsBigCell *msstd_big_abs(const MsBigCell *a);
uint8_t msstd_big_is_pow2(const MsBigCell *a);
MsBigCell *msstd_big_lshift(const MsBigCell *a, int64_t count);
MsBigCell *msstd_big_rshift_mag(const MsBigCell *a, int64_t count);
int64_t msstd_big_to_le(const MsBigCell *a, uint8_t *dst, int64_t len);
MsBigCell *msstd_big_from_le(uint8_t neg, const uint8_t *src, int64_t len);

#endif
