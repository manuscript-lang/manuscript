/* runtime/std/bignum.c: OpenSSL BIGNUM-backed BigInt (via MsRefBox) and inline24 Decimal FFI bridge. */
#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <string.h>
#include "abi/status.h"
#include "base/alloc.h"
#include "base/desc.h"
#include "base/hash.h"
#include "base/wide.h"
#include "runtime/core/alloc.h"
#include "runtime/core/fault.h"
#include "runtime/std/shape_text.h"

typedef struct MsDecimal {
  uint64_t low;
  int64_t high, exponent;
} MsDecimal;
const void *msstd_big_bn(const MsObj *a);
MsObj *msstd_big_wrap(void *bn);
void *msstd_bn_ctx(void);
void msstd_bn_must(int32_t ok);
uint8_t msstd_bn_is_no_inverse(void);
uint8_t msstd_bigint_equal(const MsObj *a, const MsObj *b);
void msrt_bigint_to_string(const MsObj *a, MsString *out);
uint64_t ms_bigint_hash(const MsObj *a);
uint8_t msstd_bigint_parse_dec(const MsString *text, MsObj **out);
void msstd_decimal_parts(const MsDecimal *d, uint64_t *lo, int64_t *hi, int64_t *exp);
void msstd_decimal_make(uint64_t lo, int64_t hi, int64_t exp, MsDecimal *out);
uint8_t msstd_decimal_parse(const MsString *text, MsDecimal *out);
void msstd_decimal_from_int(int64_t n, MsDecimal *out);
void msstd_decimal_from_uint(int64_t n, MsDecimal *out);
#define TO_DEC(n, f)                                   \
  void msrt_##n##_to_decimal(int64_t v, MsDecimal *o); \
  void msrt_##n##_to_decimal(int64_t v, MsDecimal *o) { f(v, o); }

static void bn_must(int ok) {
  if (ok != 0) return;
  const int reason = ERR_GET_REASON(ERR_peek_last_error());
  ERR_clear_error();
  ms_fault_text(reason == BN_R_BIGNUM_TOO_LONG ? MS_FAULT_KIND_OVERFLOW : MS_FAULT_KIND_OUT_OF_MEMORY,
                reason == BN_R_BIGNUM_TOO_LONG ? "bignum: result exceeds limit" : "bignum: out of memory");
}
static const BIGNUM *bn_of(const MsObj *a) { return msrt_refbox_ptr(a); }
static void cell_text(const void *c, MsString *out) { msrt_bigint_to_string(c, out); }
static uint8_t cell_equal(const void *a, const void *b) { return msstd_bigint_equal(a, b); }
static uint64_t cell_hash(const void *c) { return ms_bigint_hash(c); }
static const MsShapeBigIntOps big_ops = {cell_text, cell_equal, cell_hash};
static void bn_drop(void *p, void *c) {
  (void)c;
  if (p != NULL) BN_free((BIGNUM *)p);
}
const void *msstd_big_bn(const MsObj *a) { return bn_of(a); }
void msstd_bn_must(int32_t ok) { bn_must(ok); }
void *msstd_bn_ctx(void) {
  static _Thread_local BN_CTX *ctx;
  if (ctx == NULL) {
    ctx = BN_CTX_new();
    bn_must(ctx != NULL);
  }
  return ctx;
}
MsObj *msstd_big_wrap(void *p) {
  ms_shape_set_bigint(&big_ops);
  BIGNUM *bn = p;
  if (bn != NULL && BN_is_zero(bn)) {
    BN_free(bn);
    bn = NULL;
  }
  return msrt_refbox_new(bn, bn_drop);
}
uint8_t msstd_bn_is_no_inverse(void) {
  const bool none = ERR_GET_REASON(ERR_peek_last_error()) == BN_R_NO_INVERSE;
  ERR_clear_error();
  bn_must(none);
  return 1;
}
uint8_t msstd_bigint_equal(const MsObj *a, const MsObj *b) {
  const BIGNUM *x = bn_of(a), *y = bn_of(b);
  return (x == NULL || y == NULL) ? x == y : BN_cmp(x, y) == 0;
}
void msrt_bigint_to_string(const MsObj *a, MsString *out) {
  const BIGNUM *bn = bn_of(a);
  if (bn == NULL) {
    *out = ms_string_from_span(ms_span_of_text("0"));
    return;
  }
  char *s = BN_bn2dec(bn);
  bn_must(s != NULL);
  *out = ms_string_from_span(ms_span_of_text(s));
  OPENSSL_free(s);
}
uint64_t ms_bigint_hash(const MsObj *a) {
  const BIGNUM *bn = bn_of(a);
  const uint64_t sh = ms_hash_int((uint64_t)(bn == NULL ? 1 : (BN_is_negative(bn) ? 0 : 2)));
  if (bn == NULL) return ms_hash_combine(sh, ms_hash_int(0));
  const size_t n = (size_t)BN_num_bytes(bn);
  uint8_t stk[64], *buf = n <= sizeof stk ? stk : ms_alloc(n);
  (void)BN_bn2bin(bn, buf);
  const uint64_t h = ms_hash_combine(sh, ms_hash_span(ms_span_of(buf, n)));
  if (buf != stk) ms_free(buf);
  return h;
}
uint8_t msstd_bigint_parse_dec(const MsString *text, MsObj **out) {
  const MsSpan s = ms_string_span(text);
  const size_t i = s.len > 0 && (s.ptr[0] == '+' || s.ptr[0] == '-') ? 1 : 0;
  if (i == s.len) return MS_STATUS_INVALID_DATA;
  for (size_t k = i; k < s.len; k++)
    if (s.ptr[k] < '0' || s.ptr[k] > '9') return MS_STATUS_INVALID_DATA;
  char stk[128], *buf = s.len < sizeof stk ? stk : ms_alloc(s.len + 1);
  if (s.len > 0) memcpy(buf, s.ptr, s.len);
  buf[s.len] = '\0';
  BIGNUM *bn = NULL;
  bn_must(BN_dec2bn(&bn, s.ptr[0] == '+' ? buf + 1 : buf) != 0);
  if (buf != stk) ms_free(buf);
  *out = msstd_big_wrap(bn);
  return MS_STATUS_OK;
}
void msstd_decimal_parts(const MsDecimal *d, uint64_t *lo, int64_t *hi, int64_t *exp) {
  *lo = d->low;
  *hi = d->high;
  *exp = d->exponent;
}
void msstd_decimal_make(uint64_t lo, int64_t hi, int64_t exp, MsDecimal *out) {
  *out = (MsDecimal){lo, hi, (lo == 0 && hi == 0) ? 0 : exp};
}
static void from_int_u(uint64_t mag, bool neg, MsDecimal *out) {
  int64_t exp = 0;
  while (mag != 0 && mag % 10 == 0) {
    mag /= 10;
    exp++;
  }
  msstd_decimal_make(neg && mag != 0 ? 0 - mag : mag, neg && mag != 0 ? -1 : 0, exp, out);
}
void msstd_decimal_from_int(int64_t n, MsDecimal *out) {
  from_int_u(n < 0 ? 0 - (uint64_t)n : (uint64_t)n, n < 0, out);
}
void msstd_decimal_from_uint(int64_t n, MsDecimal *out) { from_int_u((uint64_t)n, false, out); }
TO_DEC(int, msstd_decimal_from_int)
TO_DEC(int8, msstd_decimal_from_int)
TO_DEC(int16, msstd_decimal_from_int)
TO_DEC(int32, msstd_decimal_from_int)
TO_DEC(int64, msstd_decimal_from_int)
TO_DEC(uint8, msstd_decimal_from_int)
TO_DEC(uint16, msstd_decimal_from_int)
TO_DEC(uint32, msstd_decimal_from_int)
TO_DEC(uint64, msstd_decimal_from_uint)
uint8_t msstd_decimal_parse(const MsString *text, MsDecimal *out) {
  const MsSpan sp = ms_string_span(text);
  size_t end = sp.len, i = 0, dot = sp.len, epos = sp.len;
  if (end > 0 && sp.ptr[end - 1] == 'd') end--;
  const bool neg = end > 0 && sp.ptr[0] == '-';
  if (end > 0 && (sp.ptr[0] == '-' || sp.ptr[0] == '+')) i = 1;
  const size_t ms = i;
  for (size_t k = ms; k < end && epos == sp.len; k++)
    if (sp.ptr[k] == 'e' || sp.ptr[k] == 'E') epos = k;
  const size_t me = epos == sp.len ? end : epos;
  if (me == ms) return MS_STATUS_INVALID_INPUT;
  size_t lz = 0, tz = 0, cnt = 0;
  bool nz = false;
  for (size_t k = ms; k < me; k++) {
    if (sp.ptr[k] == '.' && dot == sp.len) {
      dot = k;
      continue;
    }
    if (sp.ptr[k] < '0' || sp.ptr[k] > '9') return MS_STATUS_INVALID_INPUT;
    cnt++;
    if (sp.ptr[k] == '0' && !nz)
      lz++;
    else {
      nz = true;
      tz = sp.ptr[k] == '0' ? tz + 1 : 0;
    }
  }
  if (dot != sp.len && (dot == ms || dot == me - 1)) return MS_STATUS_INVALID_INPUT;
  int64_t exp = 0;
  bool eneg = false;
  size_t es = epos == sp.len ? end : epos + 1;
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
  if (lz == cnt) {
    *out = (MsDecimal){0, 0, 0};
    return MS_STATUS_OK;
  }
  const size_t frac = dot == sp.len ? 0 : me - dot - 1, width = cnt - lz - tz;
  const int64_t q = exp - (int64_t)frac + (int64_t)tz;
  if (width > 34 || q < -6176 || q + (int64_t)width - 1 > 6144) return MS_STATUS_INVALID_INPUT;
  MsU128 val = 0;
  size_t seen = 0;
  for (size_t k = ms; k < me; k++)
    if (sp.ptr[k] >= '0' && sp.ptr[k] <= '9') {
      if (seen >= lz && seen < cnt - tz) val = val * 10 + (MsU128)(sp.ptr[k] - '0');
      seen++;
    }
  const MsU128 b = neg ? (MsU128)0 - val : val;
  msstd_decimal_make((uint64_t)b, (int64_t)(uint64_t)(b >> 64), q, out);
  return MS_STATUS_OK;
}
