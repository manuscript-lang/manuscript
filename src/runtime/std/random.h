/* runtime/std/random.h: atomic version-7 UUID stamp sequence for @std/random. */
#ifndef MS_RUNTIME_STD_RANDOM_H
#define MS_RUNTIME_STD_RANDOM_H

#include <stdint.h>

int64_t msstd_random_v7_next(int64_t millis, int64_t seed);

#endif
