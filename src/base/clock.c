#define _POSIX_C_SOURCE 200809L /* clock_gettime under -std=c17 */
#include "base/clock.h"

#include <stdio.h>

#include "base/env.h"
#include "base/string.h"

#if defined(_WIN32)
#include <stdatomic.h>
#include <windows.h>

int64_t ms_clock_ns(void) {
  static _Atomic int64_t frequency_cache;
  int64_t freq = atomic_load_explicit(&frequency_cache, memory_order_relaxed);
  if (freq == 0) {
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    freq = frequency.QuadPart;
    atomic_store_explicit(&frequency_cache, freq, memory_order_relaxed);
  }
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  const int64_t seconds = now.QuadPart / freq;
  const int64_t rest = now.QuadPart % freq;
  return seconds * 1000000000 + rest * 1000000000 / freq;
}
#else
#include <time.h>

int64_t ms_clock_ns(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}
#endif

bool ms_build_times_enabled(void) {
  MsString value = ms_string_empty();
  const bool set = ms_env_get("MS_BUILD_TIMES", &value) && !ms_span_is_text(ms_string_span(&value), "0");
  ms_string_release(&value);
  return set;
}

void ms_build_time_step(bool report, const char *step, int64_t *mark) {
  const int64_t now = ms_clock_ns();
  if (report) {
    (void)fprintf(stderr, "ms build: %-8s %7.1f ms\n", step, (double)(now - *mark) / 1e6);
  }
  *mark = now;
}
