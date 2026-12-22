/* Unit tests for base/progress.h formatting and lifecycle. */
#include "base/cstr.h"
#include "base/progress.h"

#include <stdio.h>
#include <stdlib.h>

static void expect_format(const char *label, uint32_t done, uint32_t total, uint32_t cached, const char *want) {
  char buf[128];
  const size_t n = ms_progress_format(buf, sizeof buf, label, done, total, cached);
  const size_t want_len = ms_span_of_text(want).len;
  if (n != want_len || !ms_cstr_equal(buf, want)) {
    (void)fprintf(stderr, "FAIL: expected \"%s\" (len %zu), got \"%s\" (len %zu)\n", want, want_len, buf, n);
    exit(1);
  }
}

int main(void) {
  expect_format("Checking", 0, 0, 0, "Checking...");
  expect_format("Linking", 0, 1, 0, "Linking...");
  expect_format("Compiling", 3, 12, 0, "Compiling 3/12 units...");
  expect_format("Compiling", 3, 12, 5, "Compiling 3/12 units (5 cached)...");
  expect_format("Compiling", 1, 1, 4, "Compiling (4 cached)...");

  char custom[128];
  const size_t mn = ms_progress_format_items(custom, sizeof custom, "Checking", "modules", 7, 24, 0);
  if (mn != ms_span_of_text("Checking 7/24 modules...").len || !ms_cstr_equal(custom, "Checking 7/24 modules...")) {
    (void)fprintf(stderr, "FAIL: custom noun formatting got \"%s\"\n", custom);
    return 1;
  }

  /* Truncation and edge cases must stay NUL-terminated and safe. */
  char small[8];
  const size_t cut = ms_progress_format(small, sizeof small, "Optimizing", 0, 0, 0);
  if (cut != sizeof small - 1 || small[sizeof small - 1] != '\0') {
    (void)fprintf(stderr, "FAIL: truncated buffer not properly terminated\n");
    return 1;
  }
  if (ms_progress_format(NULL, 10, "Linking", 0, 0, 0) != 0 || ms_progress_format(small, 0, "Linking", 0, 0, 0) != 0) {
    (void)fprintf(stderr, "FAIL: invalid buffer args did not return 0\n");
    return 1;
  }

  /* JSON mode must stay silent and safe across phase/unit/end transitions. */
  ms_progress_begin(true);
  ms_progress_phase("Checking");
  ms_progress_units("Compiling", 1, 4, 0);
  ms_progress_end();
  /* Extra ms_progress_end calls when inactive must be a no-op. */
  ms_progress_end();

  return 0;
}
