/* runtime/core/num.c: number conversions, parsing, and formatting. */
#include "runtime/core/num.h"

#include "abi/status.h"
#include "base/chars.h"
#include "base/float_parse.h"
#include "base/fmt.h"
#include "base/strbuild.h"
#include "runtime/core/fault.h"
#include "runtime/core/string.h"

#define MS_RADIX_MAX 36

uint8_t msrt_float_to_float32(double v, float *out) {
  float narrowed = (float)v;
  bool finite = v == v && v - v == 0.0;
  if (finite && (narrowed > 3.4028234663852886e38f || narrowed < -3.4028234663852886e38f)) return 0;
  *out = narrowed;
  return 1;
}

static uint32_t digit_value(uint8_t c) {
  if (ms_ascii_is_digit(c)) return (uint32_t)(c - '0');
  if (ms_ascii_is_alpha(c)) return (uint32_t)(ms_ascii_to_lower(c) - 'a') + 10;
  return MS_RADIX_MAX;
}

static uint32_t prefix_radix(MsSpan digits) {
  if (digits.len < 2 || digits.ptr[0] != '0') return 0;
  switch (ms_ascii_to_lower(digits.ptr[1])) {
  case 'x': return 16;
  case 'o': return 8;
  case 'b': return 2;
  default: return 0;
  }
}

uint8_t msrt_numbers_parse_int(const MsString *text, int64_t radix, int64_t *out) {
  if (radix != 0 && (radix < 2 || radix > MS_RADIX_MAX)) return MS_STATUS_INVALID_INPUT;
  MsSpan digits = msrt_text(text);
  const bool negative = digits.len > 0 && digits.ptr[0] == '-';
  const bool signed_text = negative || (digits.len > 0 && digits.ptr[0] == '+');
  digits = ms_span_of(digits.ptr + (signed_text ? 1 : 0), digits.len - (signed_text ? 1 : 0));
  uint32_t base = (uint32_t)radix;
  if (radix == 0) {
    base = prefix_radix(digits);
    digits = ms_span_of(digits.ptr + (base != 0 ? 2 : 0), digits.len - (base != 0 ? 2 : 0));
    base = base != 0 ? base : 10;
  }
  if (digits.len == 0) return MS_STATUS_INVALID_DATA;
  for (size_t i = 0; i < digits.len; i++) {
    if (digit_value(digits.ptr[i]) >= base) return MS_STATUS_INVALID_DATA;
  }
  const uint64_t limit = negative ? UINT64_C(1) << 63 : (UINT64_C(1) << 63) - 1;
  uint64_t magnitude = 0;
  for (size_t i = 0; i < digits.len; i++) {
    if (__builtin_mul_overflow(magnitude, (uint64_t)base, &magnitude) ||
        __builtin_add_overflow(magnitude, (uint64_t)digit_value(digits.ptr[i]), &magnitude) || magnitude > limit) {
      return MS_STATUS_OUT_OF_RANGE;
    }
  }
  *out = negative ? (int64_t)(UINT64_C(0) - magnitude) : (int64_t)magnitude;
  return MS_STATUS_OK;
}

uint8_t msrt_string_parse_int(const MsString *s, int64_t *out) {
  MsSpan d = msrt_text(s);
  if (d.len == 0) return 0;
  const bool neg = d.ptr[0] == '-';
  if (neg || d.ptr[0] == '+') { d.ptr++; d.len--; if (d.len == 0) return 0; }
  if (d.len <= 18) {
    uint64_t mag = 0;
    for (size_t i = 0; i < d.len; i++) {
      const uint32_t c = (uint32_t)d.ptr[i] - '0';
      if (c > 9) return 0;
      mag = mag * 10 + c;
    }
    *out = neg ? (int64_t)(UINT64_C(0) - mag) : (int64_t)mag;
    return 1;
  }
  return msrt_numbers_parse_int(s, 10, out) == MS_STATUS_OK;
}

uint8_t msrt_numbers_parse_float(const MsString *text, double *out) {
  switch (ms_parse_float(msrt_text(text), out)) {
  case MS_PARSE_FLOAT_OK: return MS_STATUS_OK;
  case MS_PARSE_FLOAT_INVALID: return MS_STATUS_INVALID_DATA;
  case MS_PARSE_FLOAT_OUT_OF_RANGE: return MS_STATUS_OUT_OF_RANGE;
  }
  return MS_STATUS_INVALID_DATA;
}

uint8_t msrt_string_parse_float(const MsString *s, double *out) {
  return msrt_numbers_parse_float(s, out) == MS_STATUS_OK;
}

static void put_formatted(bool fitted, const uint8_t *buffer, size_t length, MsString *out) {
  if (!fitted) { ms_fault_post_text(MS_FAULT_KIND_FAULT, "to_string: the text does not fit its buffer"); return; }
  *out = msrt_string_make(ms_span_of(buffer, length));
  msrt_string_mark_ascii(out);
}

void msrt_int_to_string(int64_t v, MsString *out) {
  uint8_t buffer[MS_FMT_INTEGER_CAPACITY];
  *out = msrt_string_make(ms_span_of(buffer, ms_fmt_i64_fixed(v, buffer)));
  msrt_string_mark_ascii(out);
}

void msrt_uint_to_string(int64_t v, MsString *out) {
  uint8_t buffer[MS_FMT_INTEGER_CAPACITY];
  size_t length = 0;
  put_formatted(ms_fmt_u64((uint64_t)v, buffer, sizeof buffer, &length), buffer, length, out);
}

uint8_t msrt_int_to_string_radix(int64_t v, int64_t radix, MsString *out) {
  if (radix < 2 || radix > MS_RADIX_MAX) return 0;
  uint8_t buffer[MS_FMT_RADIX_CAPACITY];
  size_t length = 0;
  const uint64_t magnitude = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
  put_formatted(ms_fmt_radix(magnitude, (uint32_t)radix, v < 0, buffer, sizeof buffer, &length), buffer, length, out);
  return 1;
}

uint8_t msrt_uint_to_string_radix(int64_t v, int64_t radix, MsString *out) {
  if (radix < 2 || radix > MS_RADIX_MAX) return 0;
  uint8_t buffer[MS_FMT_RADIX_CAPACITY];
  size_t length = 0;
  put_formatted(ms_fmt_radix((uint64_t)v, (uint32_t)radix, false, buffer, sizeof buffer, &length), buffer, length, out);
  return 1;
}

void msrt_float_to_string(double v, MsString *out) {
  uint8_t buffer[MS_FMT_FLOAT_CAPACITY];
  size_t length = 0;
  put_formatted(ms_fmt_float(v, buffer, sizeof buffer, &length), buffer, length, out);
}

void msrt_float32_to_string(double v, MsString *out) {
  uint8_t buffer[MS_FMT_FLOAT_CAPACITY];
  size_t length = 0;
  put_formatted(ms_fmt_float32(v, buffer, sizeof buffer, &length), buffer, length, out);
}

void msrt_bool_to_string(uint8_t v, MsString *out) {
  *out = msrt_string_make(ms_span_of_text(v != 0 ? "true" : "false"));
}

static void precision_out(double v, uint8_t format, int64_t digits, int64_t minimum, const char *name,
                          MsString *out) {
  MsStrBuild message = ms_strbuild_new();
  if (digits < minimum || digits > 100) {
    ms_strbuild_append_text(&message, name);
    ms_strbuild_append_text(&message, ": digits must be at least ");
    ms_strbuild_append_i64(&message, minimum);
    ms_strbuild_append_text(&message, " and at most 100, found ");
    ms_strbuild_append_i64(&message, digits);
    ms_fault_post_built(MS_FAULT_KIND_FAULT, &message);
    return;
  }
  uint8_t buffer[MS_FMT_PRECISION_CAPACITY];
  size_t length = 0;
  if (!ms_fmt_float_precision(v, format, digits, buffer, sizeof buffer, &length)) {
    ms_strbuild_append_text(&message, name);
    ms_strbuild_append_text(&message, ": formatting buffer too small");
    ms_fault_post_built(MS_FAULT_KIND_FAULT, &message);
    return;
  }
  *out = msrt_string_make(ms_span_of(buffer, length));
}

void msrt_float_to_precision(double v, int64_t digits, MsString *out) { precision_out(v, 'g', digits, 1, "to_precision", out); }
void msrt_float_to_exponential(double v, int64_t digits, MsString *out) { precision_out(v, 'e', digits, 0, "to_exponential", out); }
void msrt_float_to_fixed(double v, int64_t digits, MsString *out) { precision_out(v, 'f', digits, 0, "to_fixed", out); }
