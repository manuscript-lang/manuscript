/* runtime/std/random.c: the atomic version-7 UUID stamp sequence for @std/random. */
#include <stdatomic.h>

#include "runtime/std/random.h"

/* Bits of the sequence below the millisecond in a version-7 stamp, and of the seed that starts it. */
enum { STAMP_SEQUENCE_BITS = 12, SEED_MASK = 0x7ff };

/* The last stamp handed out: `(millis << 12) | sequence`. */
static _Atomic int64_t last_stamp;

/* The stamp of the next version-7 UUID made at `millis`. A new millisecond starts the sequence at `seed` (low
 * 11 bits, leaving room to count up); the same millisecond, or a clock that stepped back, continues from the
 * last stamp. Stamps are strictly increasing, and a full 12-bit sequence carries into the millisecond. */
int64_t msstd_random_v7_next(int64_t millis, int64_t seed) {
  const int64_t fresh = (int64_t)((uint64_t)millis << STAMP_SEQUENCE_BITS) | (seed & SEED_MASK);
  int64_t last = atomic_load_explicit(&last_stamp, memory_order_relaxed);
  int64_t next;
  do {
    next = fresh > last ? fresh : last + 1;
  } while (!atomic_compare_exchange_weak_explicit(&last_stamp, &last, next, memory_order_relaxed,
                                                  memory_order_relaxed));
  return next;
}
