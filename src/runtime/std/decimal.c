/* runtime/std/decimal.c: Decimal arithmetic, parsing, and formatting via MsU128 + OpenSSL BIGNUM. */
#include <stdio.h>
#include <stdlib.h>

#include "base/strbuild.h"
#include "base/wide.h"
#include "runtime/core/fault.h"
#include "runtime/std/bigint_bn.h"
#include "runtime/std/decimal.h"

enum { DEC_DIGITS = 34, DEC_WIDE = 38, DEC_MIN_Q = -6176, DEC_MAX_E = 6144, DEC_RENDER = 48 };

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
  ms_bn_must(BN_bn2lebinpad(bn, le, 16) >= 0);
  MsU128 m = 0;
  for (int i = 15; i >= 0; i--) m = (m << 8) | le[i];
  *out = m;
  return true;
}

static void bn_from_dec(BIGNUM *dst, const MsDecimal *d) {
  const MsI128 c = coeff_of(d);
  uint8_t le[16];
  u128_to_le(mag_of(c), le);
  ms_bn_must(BN_lebin2bn(le, 16, dst) != NULL);
  if (c < 0) BN_set_negative(dst, 1);
}

static void bn_pow10(BIGNUM *out, int64_t exp, BN_CTX *ctx) {
  if (exp <= DEC_WIDE) {
    uint8_t le[16];
    u128_to_le(dec_pow10((unsigned)exp), le);
    ms_bn_must(BN_lebin2bn(le, 16, out) != NULL);
    return;
  }
  BIGNUM *ten = BN_CTX_get(ctx), *ev = BN_CTX_get(ctx);
  uint8_t le[8];
  uint64_t u = (uint64_t)exp;
  for (int i = 0; i < 8; i++) { le[i] = (uint8_t)u; u >>= 8; }
  ms_bn_must(ev != NULL && BN_set_word(ten, 10) && BN_lebin2bn(le, 8, ev) != NULL && BN_exp(out, ten, ev, ctx));
}

static int64_t bn_digits(const BIGNUM *a, BN_CTX *ctx) {
  MsU128 m = 0;
  if (bn_to_u128(a, &m)) return (int64_t)dec_digits(m);
  size_t d = ((size_t)BN_num_bits(a) - 1) * 1233 / 4096 + 1;
  BIGNUM *p = BN_CTX_get(ctx);
  ms_bn_must(p != NULL);
  for (;;) { bn_pow10(p, (int64_t)d, ctx); if (BN_ucmp(a, p) < 0) return (int64_t)d; d++; }
}

static bool round_wide(MsU128 m, bool neg, int64_t exp, MsDecimal *out) {
  if (m == 0) { *out = dec_pack(0, 0); return true; }
  const int64_t q = exp + (int64_t)dec_digits(m) - DEC_DIGITS;
  const int64_t quantum = q > DEC_MIN_Q ? q : DEC_MIN_Q;
  const int64_t drop = quantum - exp;
  if (drop > 0) {
    exp = quantum;
    if (drop > DEC_WIDE) m = 0;
    else {
      const MsU128 unit = dec_pow10((unsigned)drop), rem = ms_u128_mod(m, unit), comp = unit - rem;
      m = ms_u128_div(m, unit);
      if (rem > comp || (rem == comp && (m & 1) != 0)) m++;
    }
  }
  dec_norm(&m, &exp);
  if (m != 0 && exp + (int64_t)dec_digits(m) - 1 > DEC_MAX_E) return false;
  *out = dec_pack(neg ? -(MsI128)m : (MsI128)m, exp);
  return true;
}

static bool bn_round_dec(const BIGNUM *c, int64_t exp, MsDecimal *out, BN_CTX *ctx) {
  if (BN_is_zero(c)) { *out = dec_pack(0, 0); return true; }
  MsU128 m = 0;
  const bool neg = BN_is_negative(c);
  if (bn_to_u128(c, &m)) return round_wide(m, neg, exp, out);
  const int64_t q = exp + bn_digits(c, ctx) - DEC_DIGITS;
  const int64_t quantum = q > DEC_MIN_Q ? q : DEC_MIN_Q, drop = quantum - exp;
  BIGNUM *kept = BN_CTX_get(ctx), *den = BN_CTX_get(ctx), *rem = BN_CTX_get(ctx), *tw = BN_CTX_get(ctx);
  ms_bn_must(tw != NULL && BN_copy(kept, c) != NULL);
  BN_set_negative(kept, 0);
  if (drop > 0) {
    bn_pow10(den, drop, ctx);
    ms_bn_must(BN_div(kept, rem, kept, den, ctx) && BN_lshift1(tw, rem));
    const int cmp = BN_cmp(tw, den);
    if (cmp > 0 || (cmp == 0 && BN_is_odd(kept))) ms_bn_must(BN_add_word(kept, 1));
    exp = quantum;
  }
  if (!bn_to_u128(kept, &m)) ms_fault_text(MS_FAULT_KIND_FAULT, "Decimal: coefficient wider than 128 bits");
  dec_norm(&m, &exp);
  if (m != 0 && exp + (int64_t)dec_digits(m) - 1 > DEC_MAX_E) return false;
  *out = dec_pack(neg ? -(MsI128)m : (MsI128)m, exp);
  return true;
}

static void render_into(const MsDecimal *d, MsStrBuild *t) {
  if (dec_zero(d)) { ms_strbuild_append_byte(t, '0'); return; }
  const MsI128 c = coeff_of(d);
  uint8_t dig[DEC_RENDER] = {0};
  size_t n = 0;
  for (MsU128 m = mag_of(c); m != 0; m = ms_u128_div(m, 10)) dig[n++] = (uint8_t)('0' + (int)ms_u128_mod(m, 10));
  for (size_t i = 0; i < n / 2; i++) { uint8_t s = dig[i]; dig[i] = dig[n - 1 - i]; dig[n - 1 - i] = s; }
  const int64_t exp = d->exponent + (int64_t)n - 1;
  while (n > 1 && dig[n - 1] == '0') n--;
  if (c < 0) ms_strbuild_append_byte(t, '-');
  if (exp >= -6 && exp <= 20) {
    const int64_t pt = exp + 1;
    if (pt <= 0) {
      ms_strbuild_append_text(t, "0.");
      for (int64_t i = 0; i < -pt; i++) ms_strbuild_append_byte(t, '0');
      ms_strbuild_append(t, ms_span_of(dig, n));
    } else if ((size_t)pt >= n) {
      ms_strbuild_append(t, ms_span_of(dig, n));
      for (size_t i = n; i < (size_t)pt; i++) ms_strbuild_append_byte(t, '0');
    } else {
      ms_strbuild_append(t, ms_span_of(dig, (size_t)pt));
      ms_strbuild_append_byte(t, '.');
      ms_strbuild_append(t, ms_span_of(dig + pt, n - (size_t)pt));
    }
    return;
  }
  ms_strbuild_append_byte(t, dig[0]);
  if (n > 1) { ms_strbuild_append_byte(t, '.'); ms_strbuild_append(t, ms_span_of(dig + 1, n - 1)); }
  ms_strbuild_printf(t, "e%s%lld", exp >= 0 ? "+" : "", (long long)exp);
}

static void ov_fault(const char *op, const MsDecimal *l, const MsDecimal *r) {
  MsStrBuild lt = ms_strbuild_new(), rt = ms_strbuild_new(), msg = ms_strbuild_new();
  render_into(l, &lt); render_into(r, &rt);
  ms_strbuild_printf(&msg,
      "Decimal.%s: overflow; found left %.*s and right %.*s; rounded magnitude must be at "
      "most 9.999999999999999999999999999999999e6144 (34 significant digits)",
      op, (int)ms_strbuild_length(&lt), (const char *)ms_strbuild_span(&lt).ptr,
      (int)ms_strbuild_length(&rt), (const char *)ms_strbuild_span(&rt).ptr);
  ms_strbuild_free(&lt); ms_strbuild_free(&rt);
  ms_fault_post_built(MS_FAULT_KIND_OVERFLOW, &msg);
}

static void combine(const MsDecimal *a, const MsDecimal *b, bool sub, MsDecimal *out) {
  if (dec_zero(b)) { *out = *a; return; }
  if (dec_zero(a)) { if (sub) msstd_decimal_negate(b, out); else *out = *b; return; }
  const int64_t exp = a->exponent < b->exponent ? a->exponent : b->exponent;
  MsU128 lv = 0, rv = 0, mag = 0;
  const int64_t sa = a->exponent - exp, sb = b->exponent - exp;
  if (sa <= DEC_WIDE && sb <= DEC_WIDE &&
      !__builtin_mul_overflow(mag_of(coeff_of(a)), dec_pow10((unsigned)sa), &lv) &&
      !__builtin_mul_overflow(mag_of(coeff_of(b)), dec_pow10((unsigned)sb), &rv)) {
    const bool ln = coeff_of(a) < 0, rn = (coeff_of(b) < 0) != sub;
    bool neg = ln;
    if (ln == rn) {
      if (!__builtin_add_overflow(lv, rv, &mag)) {
        if (!round_wide(mag, neg, exp, out)) ov_fault(sub ? "-" : "+", a, b);
        return;
      }
    } else {
      mag = lv >= rv ? lv - rv : (neg = rn, rv - lv);
      if (!round_wide(mag, neg, exp, out)) ov_fault(sub ? "-" : "+", a, b);
      return;
    }
  }
  BN_CTX *ctx = ms_bn_ctx(); BN_CTX_start(ctx);
  BIGNUM *l = BN_CTX_get(ctx), *r = BN_CTX_get(ctx), *sc = BN_CTX_get(ctx);
  bn_from_dec(l, a); bn_from_dec(r, b);
  bn_pow10(sc, sa, ctx); ms_bn_must(BN_mul(l, l, sc, ctx));
  bn_pow10(sc, sb, ctx); ms_bn_must(BN_mul(r, r, sc, ctx));
  ms_bn_must(sub ? BN_sub(l, l, r) : BN_add(l, l, r));
  if (!bn_round_dec(l, exp, out, ctx)) ov_fault(sub ? "-" : "+", a, b);
  BN_CTX_end(ctx);
}

void msstd_decimal_add(const MsDecimal *a, const MsDecimal *b, MsDecimal *out) { combine(a, b, false, out); }
void msstd_decimal_subtract(const MsDecimal *a, const MsDecimal *b, MsDecimal *out) { combine(a, b, true, out); }

void msstd_decimal_multiply(const MsDecimal *a, const MsDecimal *b, MsDecimal *out) {
  MsU128 p = 0;
  const bool neg = (coeff_of(a) < 0) != (coeff_of(b) < 0);
  if (!__builtin_mul_overflow(mag_of(coeff_of(a)), mag_of(coeff_of(b)), &p)) {
    if (!round_wide(p, neg, a->exponent + b->exponent, out)) ov_fault("*", a, b);
    return;
  }
  BN_CTX *ctx = ms_bn_ctx(); BN_CTX_start(ctx);
  BIGNUM *l = BN_CTX_get(ctx), *r = BN_CTX_get(ctx);
  bn_from_dec(l, a); bn_from_dec(r, b);
  ms_bn_must(BN_mul(l, l, r, ctx));
  if (!bn_round_dec(l, a->exponent + b->exponent, out, ctx)) ov_fault("*", a, b);
  BN_CTX_end(ctx);
}

void msstd_decimal_divide(const MsDecimal *a, const MsDecimal *b, MsDecimal *out) {
  if (dec_zero(b)) { ms_fault_post_text(MS_FAULT_KIND_DIVISION_BY_ZERO, "Decimal./: division by zero; right must be nonzero, found 0"); return; }
  if (dec_zero(a)) { *out = dec_pack(0, 0); return; }
  const bool neg = (coeff_of(a) < 0) != (coeff_of(b) < 0);
  BN_CTX *ctx = ms_bn_ctx(); BN_CTX_start(ctx);
  BIGNUM *dd = BN_CTX_get(ctx), *dv = BN_CTX_get(ctx), *sc = BN_CTX_get(ctx), *rem = BN_CTX_get(ctx);
  bn_from_dec(dd, a); bn_from_dec(dv, b);
  BN_set_negative(dd, 0); BN_set_negative(dv, 0);
  int64_t sh = DEC_DIGITS + 2 + bn_digits(dv, ctx) - bn_digits(dd, ctx);
  sh = sh > 0 ? sh : 0;
  int64_t exp = a->exponent - b->exponent - sh;
  bn_pow10(sc, sh, ctx);
  ms_bn_must(BN_mul(dd, dd, sc, ctx) && BN_div(dd, rem, dd, dv, ctx));
  if (!BN_is_zero(rem)) { ms_bn_must(BN_mul_word(dd, 10) && BN_add_word(dd, 1)); exp--; }
  if (neg) BN_set_negative(dd, 1);
  if (!bn_round_dec(dd, exp, out, ctx)) ov_fault("/", a, b);
  BN_CTX_end(ctx);
}

void msstd_decimal_negate(const MsDecimal *a, MsDecimal *out) { *out = dec_pack(-coeff_of(a), a->exponent); }

int64_t msstd_decimal_compare(const MsDecimal *a, const MsDecimal *b) {
  const MsI128 x = coeff_of(a), y = coeff_of(b);
  if (a->exponent == b->exponent || (x < 0) != (y < 0) || x == 0 || y == 0) return (x > y) - (x < y);
  const MsU128 ax = mag_of(x), ay = mag_of(y);
  const unsigned ad = dec_digits(ax) - 1, bd = dec_digits(ay) - 1;
  const MsI128 al = (MsI128)a->exponent + (MsI128)ad, bl = (MsI128)b->exponent + (MsI128)bd;
  if (al != bl) return x < 0 ? (al < bl ? 1 : -1) : (al < bl ? -1 : 1);
  MsU128 sc = 0;
  int cmp = ad < bd ? (__builtin_mul_overflow(ax, dec_pow10(bd - ad), &sc) ? 1 : (sc > ay) - (sc < ay))
                    : (__builtin_mul_overflow(ay, dec_pow10(ad - bd), &sc) ? -1 : (ax > sc) - (ax < sc));
  return x < 0 ? -cmp : cmp;
}

static void from_int_u(uint64_t mag, bool neg, MsDecimal *out) {
  int64_t exp = 0; MsU128 v = mag; dec_norm(&v, &exp);
  *out = dec_pack(neg ? -(MsI128)v : (MsI128)v, exp);
}
void msstd_decimal_from_int(int64_t n, MsDecimal *out) { from_int_u(n < 0 ? 0 - (uint64_t)n : (uint64_t)n, n < 0, out); }
void msstd_decimal_from_uint(int64_t n, MsDecimal *out) { from_int_u((uint64_t)n, false, out); }
void msstd_decimal_to_string(const MsDecimal *a, MsString *out) { MsStrBuild t = ms_strbuild_new(); render_into(a, &t); *out = ms_strbuild_finish(&t); ms_strbuild_free(&t); }

double msstd_decimal_to_float(const MsDecimal *a) {
  if (dec_zero(a)) return 0.0;
  char dig[DEC_RENDER], txt[DEC_RENDER + 16];
  const MsI128 c = coeff_of(a);
  size_t s = sizeof dig;
  for (MsU128 m = mag_of(c); m != 0; m = ms_u128_div(m, 10)) dig[--s] = (char)('0' + (int)ms_u128_mod(m, 10));
  const int n = snprintf(txt, sizeof txt, "%s%.*se%lld", c < 0 ? "-" : "", (int)(sizeof dig - s), dig + s, (long long)a->exponent);
  return n > 0 ? strtod(txt, NULL) : 0.0;
}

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
  if (dec_zero(d)) return ms_big_from_bn(NULL);
  BIGNUM *bn = BN_new();
  ms_bn_must(bn != NULL);
  bn_from_dec(bn, d);
  return ms_big_from_bn(bn);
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
      if (r == (BN_ULONG)-1) ms_bn_must(0);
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
