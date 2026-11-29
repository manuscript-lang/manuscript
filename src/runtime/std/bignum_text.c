/* Text of the bignum in any radix 2..36: digit values, parsing and digit generation (bignum.h). */
#include <openssl/bn.h>

#include "base/alloc.h"
#include "runtime/std/bignum_internal.h"

enum { BITS_PER_BYTE = 8 };

uint8_t ms_big_digit_value(uint8_t byte) {
  if (byte >= '0' && byte <= '9') {
    return (uint8_t)(byte - '0');
  }
  if (byte >= 'a' && byte <= 'z') {
    return (uint8_t)(byte - 'a' + 10);
  }
  if (byte >= 'A' && byte <= 'Z') {
    return (uint8_t)(byte - 'A' + 10);
  }
  return 255;
}

/* The digits per BN_ULONG chunk of a radix: the largest k with radix^k in a
 * BN_ULONG, and that power. */
static size_t chunk_of(unsigned radix, uint64_t *power) {
  size_t digits = 0;
  uint64_t p = 1;
  while (p <= (uint64_t)(BN_ULONG)-1 / radix) {
    p *= radix;
    digits++;
  }
  *power = p;
  return digits;
}

/* Digits of a power-of-two radix packed straight into the little-endian bytes
 * of the value. */
static void parse_digits_by_bits(MsBig *out, MsSpan digits, unsigned radix) {
  unsigned bits_per_digit = 1;
  while ((1u << bits_per_digit) < radix) {
    bits_per_digit++;
  }
  const size_t bytes = (digits.len * bits_per_digit + BITS_PER_BYTE - 1) / BITS_PER_BYTE;
  uint8_t *const magnitude = ms_alloc_zeroed(bytes + 1);
  for (size_t i = 0; i < digits.len; i++) {
    const unsigned value = ms_big_digit_value(digits.ptr[digits.len - 1 - i]);
    for (unsigned k = 0; k < bits_per_digit; k++) {
      const size_t bit = i * bits_per_digit + k;
      magnitude[bit / BITS_PER_BYTE] |= (uint8_t)(((value >> k) & 1u) << (bit % BITS_PER_BYTE));
    }
  }
  BIGNUM *const result = ms_big_new_bn();
  ms_big_must(BN_lebin2bn(magnitude, (int)bytes, result) != NULL);
  ms_free(magnitude);
  ms_big_result_end(out, result);
}

enum {
  DC_PARSE_MIN_DIGITS = 1024,
  DC_FORMAT_MIN_BITS = 4096,
  DC_MAX_LEVELS = 32,
};

static void parse_digits_linear(BIGNUM *result, MsSpan digits, unsigned radix, size_t chunk, uint64_t chunk_power) {
  BN_zero(result);
  size_t at = 0;
  while (at < digits.len) {
    const size_t take = digits.len - at < chunk ? digits.len - at : chunk;
    uint64_t word = 0;
    uint64_t scale = 1;
    for (size_t i = 0; i < take; i++) {
      word = word * radix + ms_big_digit_value(digits.ptr[at + i]);
      scale *= radix;
    }
    ms_big_must(BN_mul_word(result, (BN_ULONG)(take == chunk ? chunk_power : scale)));
    ms_big_must(BN_add_word(result, (BN_ULONG)word));
    at += take;
  }
}

/* Divide-and-conquer parsing: splits `digits` at `chunk << level` so each half multiplies by
 * `powers[level] = radix^(chunk << level)` via `ms_big_bn_mul`. */
static void parse_digits_dc(BIGNUM *out, MsSpan digits, unsigned radix, size_t chunk, uint64_t chunk_power,
                            BIGNUM *const *powers, size_t max_level, BN_CTX *ctx) {
  if (digits.len <= DC_PARSE_MIN_DIGITS) {
    parse_digits_linear(out, digits, radix, chunk, chunk_power);
    return;
  }
  size_t level = 0;
  while (level + 1 < max_level && (chunk << (level + 1)) < digits.len) {
    level++;
  }
  const size_t lo_len = chunk << level;
  if (lo_len >= digits.len) {
    parse_digits_linear(out, digits, radix, chunk, chunk_power);
    return;
  }
  const size_t hi_len = digits.len - lo_len;
  BIGNUM *const hi = ms_big_new_bn();
  BIGNUM *const lo = ms_big_new_bn();
  parse_digits_dc(hi, ms_span_of(digits.ptr, hi_len), radix, chunk, chunk_power, powers, level, ctx);
  parse_digits_dc(lo, ms_span_of(digits.ptr + hi_len, lo_len), radix, chunk, chunk_power, powers, level, ctx);
  ms_big_bn_mul(out, hi, powers[level], ctx);
  ms_big_must(BN_add(out, out, lo));
  ms_big_release_bn(lo);
  ms_big_release_bn(hi);
}

void ms_big_parse_digits(MsBig *out, MsSpan digits, unsigned radix) {
  if ((radix & (radix - 1)) == 0) {
    parse_digits_by_bits(out, digits, radix);
    return;
  }
  BIGNUM *const result = ms_big_new_bn();
  uint64_t chunk_power;
  const size_t chunk = chunk_of(radix, &chunk_power);
  if (digits.len <= DC_PARSE_MIN_DIGITS) {
    parse_digits_linear(result, digits, radix, chunk, chunk_power);
    ms_big_result_end(out, result);
    return;
  }
  BN_CTX *const ctx = ms_big_ctx();
  BIGNUM *powers[DC_MAX_LEVELS] = {0};
  size_t nlevels = 0;
  powers[0] = ms_big_new_bn();
  ms_big_must(BN_set_word(powers[0], (BN_ULONG)chunk_power));
  nlevels = 1;
  while (nlevels < DC_MAX_LEVELS && (chunk << nlevels) < digits.len) {
    powers[nlevels] = ms_big_new_bn();
    ms_big_bn_mul(powers[nlevels], powers[nlevels - 1], powers[nlevels - 1], ctx);
    nlevels++;
  }
  parse_digits_dc(result, digits, radix, chunk, chunk_power, powers, nlevels, ctx);
  for (size_t i = 0; i < nlevels; i++) {
    ms_big_release_bn(powers[i]);
  }
  ms_big_result_end(out, result);
}

/* Appends `a`'s digits (most significant first) into `out` at `*pos`. When `pad` is non-zero,
 * writes exactly `pad` digits, left-padding with zeros. */
static void format_linear(const BIGNUM *a, unsigned radix, size_t chunk, uint64_t chunk_power, size_t pad,
                          uint8_t *out, size_t *pos) {
  BIGNUM *const work = BN_dup(a);
  ms_big_must(work != NULL);
  BN_set_negative(work, 0);
  const size_t start = *pos;
  while (!BN_is_zero(work)) {
    BN_ULONG rest = BN_div_word(work, (BN_ULONG)chunk_power);
    ms_big_must(rest != (BN_ULONG)-1);
    for (size_t i = 0; i < chunk && (rest != 0 || !BN_is_zero(work)); i++) {
      out[(*pos)++] = (uint8_t)(rest % radix);
      rest /= radix;
    }
  }
  ms_big_release_bn(work);
  if (pad > 0) {
    while (*pos - start < pad) {
      out[(*pos)++] = 0;
    }
  } else if (*pos == start) {
    out[(*pos)++] = 0;
  }
  const size_t written = *pos - start;
  for (size_t i = 0; i < written / 2; i++) {
    const uint8_t swap = out[start + i];
    out[start + i] = out[start + written - 1 - i];
    out[start + written - 1 - i] = swap;
  }
}

/* Divide-and-conquer formatting: splits `a` by `powers[level] = radix^(chunk << level)` using
 * `ms_big_bn_divmod` and writes big-endian digit values directly into `out`. */
static void format_dc(const BIGNUM *a, unsigned radix, size_t chunk, uint64_t chunk_power, BIGNUM *const *powers,
                      size_t level, size_t pad, uint8_t *out, size_t *pos, BN_CTX *ctx) {
  if (BN_num_bits(a) <= DC_FORMAT_MIN_BITS || level == 0) {
    format_linear(a, radix, chunk, chunk_power, pad, out, pos);
    return;
  }
  const size_t lo_digits = chunk << (level - 1);
  if (BN_ucmp(a, powers[level - 1]) < 0) {
    if (pad > lo_digits) {
      const size_t zeros = pad - lo_digits;
      __builtin_memset(out + *pos, 0, zeros);
      *pos += zeros;
      format_dc(a, radix, chunk, chunk_power, powers, level - 1, lo_digits, out, pos, ctx);
    } else {
      format_dc(a, radix, chunk, chunk_power, powers, level - 1, pad, out, pos, ctx);
    }
    return;
  }
  BIGNUM *const q = ms_big_new_bn();
  BIGNUM *const r = ms_big_new_bn();
  ms_big_bn_divmod(q, r, a, powers[level - 1], ctx);
  const size_t hi_pad = pad > lo_digits ? pad - lo_digits : 0;
  format_dc(q, radix, chunk, chunk_power, powers, level - 1, hi_pad, out, pos, ctx);
  format_dc(r, radix, chunk, chunk_power, powers, level - 1, lo_digits, out, pos, ctx);
  ms_big_release_bn(r);
  ms_big_release_bn(q);
}

/* Digits of `radix` of the magnitude, most significant first. */
static uint8_t *digits_by_division(const BIGNUM *a, unsigned radix, size_t *length) {
  uint64_t chunk_power;
  const size_t chunk = chunk_of(radix, &chunk_power);
  const size_t capacity = (size_t)BN_num_bits(a) + 1; /* at most one digit per bit */
  uint8_t *const digits = ms_alloc(capacity + chunk);
  size_t count = 0;
  if (BN_num_bits(a) <= DC_FORMAT_MIN_BITS) {
    format_linear(a, radix, chunk, chunk_power, 0, digits, &count);
    *length = count;
    return digits;
  }
  BN_CTX *const ctx = ms_big_ctx();
  BIGNUM *const abs_a = BN_dup(a);
  ms_big_must(abs_a != NULL);
  BN_set_negative(abs_a, 0);
  BIGNUM *powers[DC_MAX_LEVELS] = {0};
  size_t nlevels = 0;
  powers[0] = ms_big_new_bn();
  ms_big_must(BN_set_word(powers[0], (BN_ULONG)chunk_power));
  nlevels = 1;
  while (nlevels < DC_MAX_LEVELS && BN_ucmp(powers[nlevels - 1], abs_a) <= 0) {
    powers[nlevels] = ms_big_new_bn();
    ms_big_bn_mul(powers[nlevels], powers[nlevels - 1], powers[nlevels - 1], ctx);
    nlevels++;
  }
  format_dc(abs_a, radix, chunk, chunk_power, powers, nlevels, 0, digits, &count, ctx);
  for (size_t i = 0; i < nlevels; i++) {
    ms_big_release_bn(powers[i]);
  }
  ms_big_release_bn(abs_a);
  *length = count;
  return digits;
}

/* Digits of a power-of-two radix of the magnitude, most significant first,
 * read straight from its bits. */
static uint8_t *digits_by_bits(const BIGNUM *a, unsigned radix, size_t *length) {
  unsigned bits_per_digit = 1; /* radix is at least 2 */
  while ((1u << bits_per_digit) < radix) {
    bits_per_digit++;
  }
  const size_t bits = (size_t)BN_num_bits(a);
  const size_t count = bits == 0 ? 1 : (bits + bits_per_digit - 1) / bits_per_digit;
  const size_t bytes = (count * bits_per_digit) / BITS_PER_BYTE + 1; /* zero padded past the top digit */
  uint8_t *const magnitude = ms_alloc(bytes);
  ms_big_must(BN_bn2lebinpad(a, magnitude, (int)bytes) >= 0);
  uint8_t *const digits = ms_alloc(count);
  for (size_t i = 0; i < count; i++) {
    unsigned digit = 0;
    for (unsigned k = 0; k < bits_per_digit; k++) {
      const size_t bit = i * bits_per_digit + k;
      digit |= (unsigned)((magnitude[bit / BITS_PER_BYTE] >> (bit % BITS_PER_BYTE)) & 1u) << k;
    }
    digits[count - 1 - i] = (uint8_t)digit;
  }
  ms_free(magnitude);
  *length = count;
  return digits;
}

static bool is_power_of_two_radix(unsigned radix) {
  return (radix & (radix - 1)) == 0;
}

uint8_t *ms_big_digits_new(const MsBig *a, unsigned radix, size_t *length) {
  uint8_t *const digits = is_power_of_two_radix(radix)
                              ? digits_by_bits(ms_big_value_of(a), radix, length)
                              : digits_by_division(ms_big_value_of(a), radix, length);
  for (size_t i = 0; i < *length; i++) {
    digits[i] = (uint8_t) "0123456789abcdefghijklmnopqrstuvwxyz"[digits[i]];
  }
  return digits;
}
