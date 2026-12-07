/* Unit tests for base/sha256.h: the FIPS 180-4 vectors, and the portable rounds against the processor's. */
#include "base/sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool condition, const char *what) {
  if (!condition) {
    (void)fprintf(stderr, "sha256_unit failed: %s\n", what);
    exit(1);
  }
}

static void expect(const void *data, size_t len, const char *hex, const char *what) {
  uint8_t out[MS_SHA256_HEX_LEN];
  ms_sha256_hex(ms_span_of(data, len), out);
  check(ms_span_equal(ms_span_of(out, MS_SHA256_HEX_LEN), ms_span_of_text(hex)), what);
}

static void vectors(const char *mode) {
  char what[64];
  (void)snprintf(what, sizeof what, "empty (%s)", mode);
  expect("", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", what);
  (void)snprintf(what, sizeof what, "abc (%s)", mode);
  expect("abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", what);
  const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  (void)snprintf(what, sizeof what, "two blocks (%s)", mode);
  expect(two, ms_span_of_text(two).len, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", what);
  char *million = malloc(1000000);
  check(million != NULL, "allocation");
  memset(million, 'a', 1000000);
  (void)snprintf(what, sizeof what, "million a (%s)", mode);
  expect(million, 1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", what);
  free(million);
}

/* Every length around the block boundaries, fed whole and in odd pieces, must agree between the two implementations. */
static void same_digest(void) {
  uint8_t data[400];
  uint32_t seed = 12345;
  for (size_t i = 0; i < sizeof data; i++) {
    seed = seed * 1664525u + 1013904223u;
    data[i] = (uint8_t)(seed >> 24);
  }
  for (size_t len = 0; len <= sizeof data; len++) {
    uint8_t whole[2][MS_SHA256_HEX_LEN];
    uint8_t pieces[2][MS_SHA256_HEX_LEN];
    for (int portable = 0; portable < 2; portable++) {
      ms_sha256_set_portable(portable != 0);
      ms_sha256_hex(ms_span_of(data, len), whole[portable]);
      MsSha256 ctx;
      ms_sha256_init(&ctx);
      for (size_t at = 0, step = 1; at < len; at += step, step = step % 71 + 3) {
        const size_t take = step < len - at ? step : len - at;
        ms_sha256_update(&ctx, ms_span_of(data + at, take));
      }
      ms_sha256_finish_hex(&ctx, pieces[portable]);
    }
    check(
        ms_span_equal(ms_span_of(whole[0], MS_SHA256_HEX_LEN), ms_span_of(whole[1], MS_SHA256_HEX_LEN)),
        "hardware and portable digests differ");
    check(
        ms_span_equal(ms_span_of(whole[0], MS_SHA256_HEX_LEN), ms_span_of(pieces[0], MS_SHA256_HEX_LEN)),
        "piecewise digest differs");
    check(
        ms_span_equal(ms_span_of(pieces[0], MS_SHA256_HEX_LEN), ms_span_of(pieces[1], MS_SHA256_HEX_LEN)),
        "piecewise hardware and portable digests differ");
  }
  ms_sha256_set_portable(false);
}

int main(void) {
  ms_sha256_set_portable(true);
  vectors("portable");
  ms_sha256_set_portable(false);
  vectors("hardware where present");
  same_digest();
  return 0;
}
