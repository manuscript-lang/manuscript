/* runtime/std/bigint.h: Slim OpenSSL BIGNUM-backed BigInt cell and FFI bridge. */
#ifndef MS_RUNTIME_STD_BIGINT_H
#define MS_RUNTIME_STD_BIGINT_H

#include "abi/status.h"
#include "base/desc.h"
#include "base/string.h"

typedef struct MsBigCell MsBigCell;
/* ms-repr: BigInt value */

void *ms_big_bn_dup(const MsBigCell *a);

const void *msstd_big_bn(const MsBigCell *a);
MsBigCell *msstd_big_wrap(void *bn);
void *msstd_bn_ctx(void);
void msstd_bn_must(int32_t ok);
uint8_t msstd_bn_is_no_inverse(void);

uint8_t msstd_bigint_equal(const MsBigCell *a, const MsBigCell *b);
void msrt_bigint_to_string(const MsBigCell *a, MsString *out);
uint64_t ms_bigint_hash(const MsBigCell *a);
uint8_t ms_bigint_parse_dec(const MsString *text, MsBigCell **out);

#endif
