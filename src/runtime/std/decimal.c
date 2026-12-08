/* runtime/std/decimal.c: Decimal parsing, scalar conversions, negate, and BigInt split/pack. */
#include <openssl/bn.h>

#include "base/wide.h"
#include "runtime/std/bigint.h"
#include "runtime/std/decimal.h"

enum { DEC_DIGITS = 34, DEC_MIN_Q = -6176, DEC_MAX_E = 6144 };

static MsU128 dec_pow10(unsigned e) {
  static const uint64_t w[20] = {1ULL, 10ULL, 100ULL, 1000ULL, 10000ULL, 100000ULL, 1000000ULL, 10000000ULL,
      100000000ULL, 1000000000ULL, 10000000000ULL, 100000000000ULL, 1000000000000ULL, 10000000000000ULL,
      100000000000000ULL, 1000000000000000ULL, 10000000000000000ULL, 100000000000000000ULL,
      1000000000000000000ULL, 10000000000000000000ULL};
  return e <= 19 ? w[e] : (MsU128)w[19] * w[e - 19];
}

static unsigned dec_digits(MsU128 v) {
  if (v == 0) return 1;
  const unsigned long long hi = (unsigned long long)(v >> 64);
  const unsigned bits = hi ? 128 - (unsigned)__builtin_clzll(hi) : 64 - (unsigned)__builtin_clzll((unsigned long long)v);
  const unsigned g = (bits * 1233) >> 12;
  return g + 1 - (v < dec_pow10(g) ? 1 : 0);
}

static MsI128 coeff_of(const MsDecimal *d) { return (MsI128)(((MsU128)(uint64_t)d->high << 64) | d->low); }
static bool dec_zero(const MsDecimal *d) { return d->low == 0 && d->high == 0; }
static MsU128 mag_of(MsI128 v) { return v < 0 ? (MsU128)0 - (MsU128)v : (MsU128)v; }
static MsDecimal dec_pack(MsI128 c, int64_t e) {
  const MsU128 b = (MsU128)c;
  return (MsDecimal){.low = (uint64_t)b, .high = (int64_t)(uint64_t)(b >> 64), .exponent = c == 0 ? 0 : e};
}

static void dec_norm(MsU128 *m, int64_t *e) {
  while (*m >> 64) {
    const MsU128 t = ms_u128_div(*m, 10);
    if (*m != t * 10) return;
    *m = t; (*e)++;
  }
  uint64_t n = (uint64_t)*m;
  while (n && n % 10 == 0) { n /= 10; (*e)++; }
  *m = n;
}

static void u128_to_le(MsU128 m, uint8_t le[16]) { for (int i = 0; i < 16; i++) { le[i] = (uint8_t)m; m >>= 8; } }
static bool bn_to_u128(const BIGNUM *bn, MsU128 *out) {
  if (BN_num_bits(bn) > 128) return false;
  uint8_t le[16];
  msstd_bn_must(BN_bn2lebinpad(bn, le, 16) >= 0);
  MsU128 m = 0;
  for (int i = 15; i >= 0; i--) m = (m << 8) | le[i];
  *out = m;
  return true;
}

void msstd_decimal_negate(const MsDecimal *a, MsDecimal *out) { *out = dec_pack(-coeff_of(a), a->exponent); }

static void from_int_u(uint64_t mag, bool neg, MsDecimal *out) {
  int64_t exp = 0; MsU128 v = mag; dec_norm(&v, &exp);
  *out = dec_pack(neg ? -(MsI128)v : (MsI128)v, exp);
}
void msstd_decimal_from_int(int64_t n, MsDecimal *out) { from_int_u(n < 0 ? 0 - (uint64_t)n : (uint64_t)n, n < 0, out); }
void msstd_decimal_from_uint(int64_t n, MsDecimal *out) { from_int_u((uint64_t)n, false, out); }

uint8_t msstd_decimal_parse(const MsString *text, MsDecimal *out) {
  const MsSpan sp = ms_string_span(text);
  size_t end = sp.len, i = 0, dot = sp.len, epos = sp.len;
  if (end > 0 && sp.ptr[end - 1] == 'd') end--;
  const bool neg = end > 0 && sp.ptr[0] == '-';
  if (end > 0 && (sp.ptr[0] == '-' || sp.ptr[0] == '+')) i = 1;
  const size_t ms = i;
  for (size_t k = ms; k < end && epos == sp.len; k++) if (sp.ptr[k] == 'e' || sp.ptr[k] == 'E') epos = k;
  const size_t me = epos == sp.len ? end : epos;
  if (me == ms) return MS_STATUS_INVALID_INPUT;
  size_t lz = 0, tz = 0, cnt = 0; bool nz = false;
  for (size_t k = ms; k < me; k++) {
    if (sp.ptr[k] == '.' && dot == sp.len) { dot = k; continue; }
    if (sp.ptr[k] < '0' || sp.ptr[k] > '9') return MS_STATUS_INVALID_INPUT;
    cnt++;
    if (sp.ptr[k] == '0' && !nz) lz++; else { nz = true; tz = sp.ptr[k] == '0' ? tz + 1 : 0; }
  }
  if (dot != sp.len && (dot == ms || dot == me - 1)) return MS_STATUS_INVALID_INPUT;
  int64_t exp = 0; bool eneg = false; size_t es = epos == sp.len ? end : epos + 1;
  if (epos != sp.len) {
    if (es < end && (sp.ptr[es] == '-' || sp.ptr[es] == '+')) eneg = sp.ptr[es++] == '-';
    if (es == end) return MS_STATUS_INVALID_INPUT;
    for (size_t k = es; k < end; k++) {
      if (sp.ptr[k] < '0' || sp.ptr[k] > '9') return MS_STATUS_INVALID_INPUT;
      exp = exp * 10 + (sp.ptr[k] - '0');
      if (exp > (int64_t)INT32_MAX + 1) return MS_STATUS_INVALID_INPUT;
    }
    if (exp > INT32_MAX && !(eneg && exp == (int64_t)INT32_MAX + 1)) return MS_STATUS_INVALID_INPUT;
    if (eneg) exp = -exp;
  }
  if (lz == cnt) { *out = dec_pack(0, 0); return MS_STATUS_OK; }
  const size_t frac = dot == sp.len ? 0 : me - dot - 1, width = cnt - lz - tz;
  const int64_t q = exp - (int64_t)frac + (int64_t)tz;
  if (width > DEC_DIGITS || q < DEC_MIN_Q || q + (int64_t)width - 1 > DEC_MAX_E) return MS_STATUS_INVALID_INPUT;
  MsU128 val = 0; size_t seen = 0;
  for (size_t k = ms; k < me; k++) if (sp.ptr[k] >= '0' && sp.ptr[k] <= '9') {
    if (seen >= lz && seen < cnt - tz) val = val * 10 + (MsU128)(sp.ptr[k] - '0');
    seen++;
  }
  *out = dec_pack(neg ? -(MsI128)val : (MsI128)val, q);
  return MS_STATUS_OK;
}

MsBigCell *msstd_decimal_split(const MsDecimal *d, int64_t *exp_out) {
  *exp_out = d->exponent;
  if (dec_zero(d)) return msstd_big_wrap(NULL);
  const MsI128 c = coeff_of(d);
  uint8_t le[16];
  u128_to_le(mag_of(c), le);
  BIGNUM *bn = BN_lebin2bn(le, 16, NULL);
  msstd_bn_must(bn != NULL);
  if (c < 0) BN_set_negative(bn, 1);
  return msstd_big_wrap(bn);
}

uint8_t msstd_decimal_from_big(const MsBigCell *coeff, int64_t exp, MsDecimal *out) {
  BIGNUM *bn = ms_big_bn_dup(coeff);
  if (BN_is_zero(bn)) { BN_free(bn); *out = dec_pack(0, 0); return MS_STATUS_OK; }
  const bool neg = BN_is_negative(bn);
  BN_set_negative(bn, 0);
  MsU128 m = 0;
  if (!bn_to_u128(bn, &m)) {
    while (BN_num_bits(bn) > 128) {
      const BN_ULONG r = BN_div_word(bn, 10);
      if (r == (BN_ULONG)-1) msstd_bn_must(0);
      if (r != 0) { BN_free(bn); return MS_STATUS_OUT_OF_RANGE; }
      exp++;
    }
    if (!bn_to_u128(bn, &m)) { BN_free(bn); return MS_STATUS_OUT_OF_RANGE; }
  }
  BN_free(bn);
  dec_norm(&m, &exp);
  const int64_t digs = (int64_t)dec_digits(m);
  if (digs > DEC_DIGITS || exp < DEC_MIN_Q || exp + digs - 1 > DEC_MAX_E) return MS_STATUS_OUT_OF_RANGE;
  *out = dec_pack(neg ? -(MsI128)m : (MsI128)m, exp);
  return MS_STATUS_OK;
}

#define TO_DEC(n, f) void msrt_##n##_to_decimal(int64_t v, MsDecimal *o) { f(v, o); }
TO_DEC(int, msstd_decimal_from_int) TO_DEC(int8, msstd_decimal_from_int) TO_DEC(int16, msstd_decimal_from_int)
TO_DEC(int32, msstd_decimal_from_int) TO_DEC(int64, msstd_decimal_from_int) TO_DEC(uint8, msstd_decimal_from_int)
TO_DEC(uint16, msstd_decimal_from_int) TO_DEC(uint32, msstd_decimal_from_int) TO_DEC(uint64, msstd_decimal_from_uint)
