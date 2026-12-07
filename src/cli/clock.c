/* Owns the clock of clock.h. */
#define _POSIX_C_SOURCE 200809L /* libuv's headers need the POSIX types under -std=c17 */
#include "cli/clock.h"

#include <uv.h>

enum { MS_PER_SECOND = 1000 };

uint64_t clock_now_ms(void) {
  uv_timeval64_t now;
  (void)uv_gettimeofday(&now);
  return (uint64_t)now.tv_sec * MS_PER_SECOND + (uint64_t)now.tv_usec / MS_PER_SECOND;
}
