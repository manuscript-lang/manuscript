/* Unit test of core/alloc.h: blocks round-trip through the default allocator. */
#include <stdio.h>

#include "base/alloc.h"
#include "base/string.h"
#include "runtime/core/alloc.h"

static int test_profile_runtime(void) {
  int failures = 0;
  const MsString outer_name = ms_string_static(ms_span_of_text("outer_fn"));
  const MsString inner_name = ms_string_static(ms_span_of_text("inner_fn"));

  msstd_core_profile_begin();
  const int64_t p0 = msrt_prof_enter(1, &outer_name);
  msrt_prof_ops(1, 50);
  void *a = ms_alloc(64);
  msrt_prof_clone();

  const int64_t p1 = msrt_prof_enter(2, &inner_name);
  msrt_prof_ops(2, 120);
  void *b = ms_alloc(256);
  msrt_prof_leave(p1);

  msrt_prof_ops(1, 10);
  msrt_prof_leave(p0);
  msstd_core_profile_end();

  ms_free(a);
  ms_free(b);

  MsString json = ms_string_empty();
  msstd_core_profile_json(1, &json);
  const MsSpan span = ms_string_span(&json);
  /* inner_fn has 120 mir_ops (> outer_fn's 60), so it must sort first. */
  const char *expected =
      "[{\"name\":\"inner_fn\",\"calls\":1,\"mir_ops\":120,\"allocations\":1,\"allocated_bytes\":256,\"clones\":0},"
      "{\"name\":\"outer_fn\",\"calls\":1,\"mir_ops\":60,\"allocations\":1,\"allocated_bytes\":64,\"clones\":1}]";
  if (!ms_span_is_text(span, expected)) {
    (void)fprintf(stderr, "profile json mismatch:\n  got:  %.*s\n  want: %s\n", (int)span.len, (const char *)span.ptr,
                  expected);
    failures++;
  }
  ms_string_release(&json);

  /* Second window resets counters cleanly and scales by operations. */
  msstd_core_profile_begin();
  const int64_t p2 = msrt_prof_enter(1, &outer_name);
  msrt_prof_ops(1, 40);
  msrt_prof_leave(p2);
  msstd_core_profile_end();

  MsString json2 = ms_string_empty();
  msstd_core_profile_json(10, &json2);
  const MsSpan span2 = ms_string_span(&json2);
  const char *expected2 =
      "[{\"name\":\"outer_fn\",\"calls\":0.1,\"mir_ops\":4,\"allocations\":0,\"allocated_bytes\":0,\"clones\":0}]";
  if (!ms_span_is_text(span2, expected2)) {
    (void)fprintf(stderr, "profile json2 mismatch:\n  got:  %.*s\n  want: %s\n", (int)span2.len,
                  (const char *)span2.ptr, expected2);
    failures++;
  }
  ms_string_release(&json2);
  return failures;
}

int main(void) {
  uint8_t *block = ms_alloc_zeroed(100);
  int failures = block[99] != 0;
  block[0] = 7;
  block = ms_realloc(block, 100000);
  failures += block[0] != 7;
  ms_free(block);
  ms_free(NULL);
  failures += test_profile_runtime();
  if (failures != 0) (void)fprintf(stderr, "core_alloc: %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
