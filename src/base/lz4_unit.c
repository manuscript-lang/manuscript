/* Unit tests for base/lz4.h: roundtrips, ratios, RLE overlaps, and hostile/corrupt inputs. */
#include "base/lz4.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/alloc.h"

static void check(bool condition, const char *what) {
  if (!condition) {
    (void)fprintf(stderr, "lz4_unit failed: %s\n", what);
    exit(1);
  }
}

static void check_roundtrip(MsSpan input, const char *label, bool expect_shrink) {
  MsStrBuild comp = ms_strbuild_new();
  ms_lz4_compress(input, &comp);
  const MsSpan cspan = ms_strbuild_span(&comp);
  check(ms_lz4_is_framed(cspan), label);
  if (expect_shrink) {
    check(cspan.len < input.len, label);
  }
  MsStrBuild dec = ms_strbuild_new();
  check(ms_lz4_decompress(cspan, &dec), label);
  check(ms_span_equal(ms_strbuild_span(&dec), input), label);
  ms_strbuild_free(&dec);
  ms_strbuild_free(&comp);
}

static void test_basic_roundtrips(void) {
  check_roundtrip(ms_span_of(NULL, 0), "empty", false);
  check_roundtrip(ms_span_of_text("a"), "1 byte", false);
  check_roundtrip(ms_span_of_text("hello world!"), "12 bytes", false);
  check_roundtrip(ms_span_of_text("abcdefghijklmnopqrstuvwxyz0123456789"), "incompressible short", false);

  /* Repetitive RLE patterns (offset 1, 2, 3, 4) and long matches > 255. */
  const size_t n = 4096;
  uint8_t *buf = ms_alloc(n);
  __builtin_memset(buf, 0xAA, n);
  check_roundtrip(ms_span_of(buf, n), "all same byte", true);

  for (size_t stride = 2; stride <= 5; stride++) {
    for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)('A' + (i % stride));
    check_roundtrip(ms_span_of(buf, n), "small stride RLE", true);
  }

  /* Pseudo-random incompressible buffer falls back to raw cleanly. */
  uint32_t rng = 0x12345678u;
  for (size_t i = 0; i < n; i++) {
    rng = rng * UINT32_C(1664525) + UINT32_C(1013904223);
    buf[i] = (uint8_t)(rng >> 24);
  }
  check_roundtrip(ms_span_of(buf, n), "pseudo-random", false);
  ms_free(buf);
}

static void test_large_structured(void) {
  const size_t n = 256 * 1024;
  uint8_t *buf = ms_alloc(n);
  for (size_t i = 0; i < n; i++) {
    if ((i % 64) < 20) {
      buf[i] = (uint8_t)("MSMD_RECORD_HEADER::"[i % 64]);
    } else if ((i % 64) < 40) {
      buf[i] = 0;
    } else {
      buf[i] = (uint8_t)((i * 7 + (i >> 8)) & 0xffu);
    }
  }
  check_roundtrip(ms_span_of(buf, n), "large structured 256KB", true);
  ms_free(buf);
}

static void test_corrupt_inputs(void) {
  MsStrBuild out = ms_strbuild_new();
  check(!ms_lz4_decompress(ms_span_of_text(""), &out), "reject empty");
  check(!ms_lz4_decompress(ms_span_of_text("BAD!12345"), &out), "reject bad magic");

  /* Raw flag with length mismatch. */
  const uint8_t bad_raw[] = {'M', 'S', 'Z', '1', 10, 0, 0, 0, 0, 'a', 'b'};
  check(!ms_lz4_decompress(ms_span_of(bad_raw, sizeof bad_raw), &out), "reject truncated raw");

  /* Unknown flags byte. */
  const uint8_t bad_flag[] = {'M', 'S', 'Z', '1', 2, 0, 0, 0, 7, 'a', 'b'};
  check(!ms_lz4_decompress(ms_span_of(bad_flag, sizeof bad_flag), &out), "reject bad flag");

  /* Absurd raw length (bomb). */
  const uint8_t bomb[] = {'M', 'S', 'Z', '1', 0xff, 0xff, 0xff, 0x0f, 1, 0x10, 'a'};
  check(!ms_lz4_decompress(ms_span_of(bomb, sizeof bomb), &out), "reject huge raw_len");

  /* Zero match offset. */
  const uint8_t zero_off[] = {'M', 'S', 'Z', '1', 8, 0, 0, 0, 1, 0x40, 'a', 'b', 'c', 'd', 0, 0};
  check(!ms_lz4_decompress(ms_span_of(zero_off, sizeof zero_off), &out), "reject zero offset");

  /* Out-of-bounds match offset. */
  const uint8_t oob_off[] = {'M', 'S', 'Z', '1', 8, 0, 0, 0, 1, 0x40, 'a', 'b', 'c', 'd', 10, 0};
  check(!ms_lz4_decompress(ms_span_of(oob_off, sizeof oob_off), &out), "reject oob offset");

  /* Verify `out` was not polluted on failures. */
  check(ms_strbuild_length(&out) == 0, "failed decodes leave out empty");
  ms_strbuild_free(&out);
}

int main(void) {
  test_basic_roundtrips();
  test_large_structured();
  test_corrupt_inputs();
  return 0;
}
