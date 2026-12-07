/* base/sha256_hw.h: SHA-256 compression with the processor's own instructions, where it has them. */
#ifndef MS_BASE_SHA256_HW_H
#define MS_BASE_SHA256_HW_H

#include "base/safe.h"

/* The 64 round constants (FIPS 180-4), shared by the portable and the hardware rounds. */
extern const uint32_t ms_sha256_rounds[64];

/* The compression of `count` whole 64-byte blocks into `state`, or NULL when this processor (or build) has no SHA-256
 * instructions. */
typedef void (*MsSha256Compress)(uint32_t state[8], const uint8_t *blocks, size_t count);

MsSha256Compress ms_sha256_hw_compress(void);

#endif
