/* runtime/core/bits.h: the integer bit operations of @std/math (bits.c). Generated code inlines the ones that
 * carry an `@op`; the others are calls. */
#ifndef MS_RUNTIME_CORE_BITS_H
#define MS_RUNTIME_CORE_BITS_H

#include "base/safe.h"

int64_t msrt_bits_rotate_left(int64_t value, int64_t count);
int64_t msrt_bits_rotate_right(int64_t value, int64_t count);
int64_t msrt_bits_count_ones(int64_t value);
int64_t msrt_bits_leading_zeros(int64_t value);
int64_t msrt_bits_trailing_zeros(int64_t value);
int64_t msrt_bits_wrapping_add(int64_t left, int64_t right);
int64_t msrt_bits_wrapping_subtract(int64_t left, int64_t right);
int64_t msrt_bits_wrapping_multiply(int64_t left, int64_t right);

#endif
