/* runtime/std/bigint_bn.h: OpenSSL BIGNUM sharing between bigint.c and decimal.c. */
#ifndef MS_RUNTIME_STD_BIGINT_BN_H
#define MS_RUNTIME_STD_BIGINT_BN_H

#include <openssl/bn.h>
#include "runtime/std/bigint.h"

BN_CTX *ms_bn_ctx(void);
void ms_bn_must(int ok);
BIGNUM *ms_big_bn_dup(const MsBigCell *a);
MsBigCell *ms_big_from_bn(BIGNUM *bn);

#endif
