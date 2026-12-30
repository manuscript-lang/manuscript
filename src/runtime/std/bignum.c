/* runtime/std/bignum.c: OpenSSL BIGNUM-backed BigInt (via MsRefBox) and inline24 Decimal FFI bridge. */
#include <stdatomic.h>
#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <string.h>
#include "abi/status.h"
#include "base/alloc.h"
#include "base/decimal_parse.h"
#include "base/desc.h"
#include "base/hash.h"
#include "base/wide.h"
#include "runtime/core/alloc.h"
#include "runtime/core/fault.h"
#include "runtime/std/shape_text.h"

#define TO_DEC(n, f)                                   \
  void msrt_##n##_to_decimal(int64_t v, MsDecimal *o); \
  void msrt_##n##_to_decimal(int64_t v, MsDecimal *o) { f(v, o); }

typedef struct {
  MsObj header;
  BIGNUM *bn;
  _Atomic uint32_t refs;
} MsBignum;

static MsObj *bn_zero_clone(MsObj *o) { return o; }
static void bn_zero_drop(MsObj *o) { (void)o; }
static MsBignum bn_zero_singleton = {.header = {.clone = bn_zero_clone, .drop = bn_zero_drop}, .bn = NULL};

static MsObj *bn_clone(MsObj *o) {
  atomic_fetch_add_explicit(&((MsBignum *)o)->refs, 1, memory_order_relaxed);
  return o;
}

static void bn_drop(MsObj *o) {
  MsBignum *b = (MsBignum *)o;
  if (atomic_fetch_sub_explicit(&b->refs, 1, memory_order_acq_rel) != 1) return;
  if (b->bn != NULL) BN_free(b->bn);
  ms_free(b);
}

static void bn_must(int ok) {
  if (ok != 0) return;
  const int reason = ERR_GET_REASON(ERR_peek_last_error());
  ERR_clear_error();
  ms_fault_text(reason == BN_R_BIGNUM_TOO_LONG ? MS_FAULT_KIND_OVERFLOW : MS_FAULT_KIND_OUT_OF_MEMORY,
                reason == BN_R_BIGNUM_TOO_LONG ? "bignum: result exceeds limit" : "bignum: out of memory");
}
static const BIGNUM *bn_of(const MsObj *a) { return ((const MsBignum *)a)->bn; }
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
static void cell_text(const void *c, MsString *out) { msrt_bigint_to_string(c, out); }
static const MsShapeBigIntOps big_ops = {cell_text};
const void *msstd_big_bn(const MsObj *a) { return bn_of(a); }
void msstd_bn_must(int32_t ok) { bn_must(ok); }
static _Thread_local BN_CTX *bn_ctx;
static _Atomic bool bn_ctx_hook_registered;

static void bn_ctx_teardown(void) {
  if (bn_ctx != NULL) {
    BN_CTX_free(bn_ctx);
    bn_ctx = NULL;
  }
}

void *msstd_bn_ctx(void) {
  if (bn_ctx == NULL) {
    if (!atomic_exchange_explicit(&bn_ctx_hook_registered, true, memory_order_acq_rel)) {
      ms_quiesce_at_thread_exit(bn_ctx_teardown);
      ms_release_at_exit(bn_ctx_teardown);
    }
    bn_ctx = BN_CTX_new();
    bn_must(bn_ctx != NULL);
  }
  return bn_ctx;
}
static _Atomic bool big_ops_registered;

MsObj *msstd_big_wrap(void *p) {
  if (!atomic_load_explicit(&big_ops_registered, memory_order_relaxed)) {
    ms_shape_set_bigint(&big_ops);
    atomic_store_explicit(&big_ops_registered, true, memory_order_relaxed);
  }
  BIGNUM *bn = p;
  if (bn != NULL && BN_is_zero(bn)) {
    BN_free(bn);
    bn = NULL;
  }
  if (bn == NULL) return &bn_zero_singleton.header;
  MsBignum *b = ms_alloc(sizeof *b);
  *b = (MsBignum){.header = {.clone = bn_clone, .drop = bn_drop}, .bn = bn, .refs = 1};
  return &b->header;
}

MsObj *msstd_big_from_i64(int64_t value) {
  if (value == 0) return msstd_big_wrap(NULL);
  BIGNUM *bn = BN_new();
  bn_must(bn != NULL);
  const uint64_t mag = value < 0 ? 0 - (uint64_t)value : (uint64_t)value;
  bn_must(BN_set_word(bn, mag) != 0);
  if (value < 0) BN_set_negative(bn, 1);
  return msstd_big_wrap(bn);
}

uint64_t msstd_big_get_u64(const MsObj *a) {
  const BIGNUM *bn = bn_of(a);
  return bn == NULL ? 0 : (uint64_t)BN_get_word(bn);
}

uint8_t msstd_big_is_odd(const MsObj *a) {
  const BIGNUM *bn = bn_of(a);
  return bn != NULL && BN_is_odd(bn) ? 1 : 0;
}

int64_t msstd_big_ctz(const MsObj *a) {
  const BIGNUM *bn = bn_of(a);
  if (bn == NULL || BN_is_zero(bn)) return 0;
  int64_t count = 0;
  while (!BN_is_bit_set(bn, (int)count)) count++;
  return count;
}

MsObj *msstd_big_from_u128(uint64_t lo, uint64_t hi, uint8_t neg) {
  if (lo == 0 && hi == 0) return msstd_big_wrap(NULL);
  uint8_t le[16];
  memcpy(le, &lo, 8);
  memcpy(le + 8, &hi, 8);
  BIGNUM *bn = BN_lebin2bn(le, 16, NULL);
  bn_must(bn != NULL);
  if (neg != 0) BN_set_negative(bn, 1);
  return msstd_big_wrap(bn);
}

void msstd_big_to_u128(const MsObj *a, uint64_t *lo, int64_t *hi) {
  const BIGNUM *bn = bn_of(a);
  if (bn == NULL) {
    *lo = 0;
    *hi = 0;
    return;
  }
  uint8_t le[16];
  bn_must(BN_bn2lebinpad(bn, le, 16) >= 0);
  uint64_t ulo = 0, uhi = 0;
  memcpy(&ulo, le, 8);
  memcpy(&uhi, le + 8, 8);
  *lo = ulo;
  *hi = (int64_t)uhi;
}
void msstd_bn_is_no_inverse(void) {
  const bool none = ERR_GET_REASON(ERR_peek_last_error()) == BN_R_NO_INVERSE;
  ERR_clear_error();
  bn_must(none);
}
uint8_t msstd_big_mod_sqrt(const MsObj *a, const MsObj *p, MsObj **out, MsErr *err) {
  if (err != NULL) *err = (MsErr){0};
  const BIGNUM *bn_a = bn_of(a), *bn_p = bn_of(p);
  if (bn_p == NULL) return MS_STATUS_INVALID_INPUT;
  if (bn_a == NULL) {
    *out = &bn_zero_singleton.header;
    return MS_STATUS_OK;
  }
  BIGNUM *r = BN_mod_sqrt(NULL, bn_a, bn_p, (BN_CTX *)msstd_bn_ctx());
  if (r != NULL) {
    *out = msstd_big_wrap(r);
    return MS_STATUS_OK;
  }
  const int reason = ERR_GET_REASON(ERR_peek_last_error());
  ERR_clear_error();
  if (reason == BN_R_NOT_A_SQUARE) return MS_STATUS_NONE;
  if (reason == BN_R_P_IS_NOT_PRIME || reason == BN_R_TOO_MANY_ITERATIONS) return MS_STATUS_INVALID_INPUT;
  bn_must(0);
  return MS_STATUS_INVALID_INPUT;
}
uint8_t msstd_bigint_equal(const MsObj *a, const MsObj *b) {
  const BIGNUM *x = bn_of(a), *y = bn_of(b);
  return (x == NULL || y == NULL) ? x == y : BN_cmp(x, y) == 0;
}
uint64_t msstd_bigint_hash(const MsObj *a) {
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
uint8_t msstd_big_parse_dec(const MsString *text, MsObj **out, MsErr *err) {
  (void)err;
  return msstd_bigint_parse_dec(text, out);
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
TO_DEC(uint8, msstd_decimal_from_int)
TO_DEC(uint16, msstd_decimal_from_int)
TO_DEC(uint32, msstd_decimal_from_int)
TO_DEC(uint64, msstd_decimal_from_uint)
uint8_t msstd_decimal_parse(const MsString *text, MsDecimal *out) {
  return ms_decimal_parse(ms_string_span(text), out) ? 1 : 0;
}
/* The same parse into an erased slot of a decoded value (the JSON shape walker holds no typed Decimal). */
uint8_t msstd_decimal_parse_slot(const MsString *text, void *slot) {
  return msstd_decimal_parse(text, (MsDecimal *)slot);
}
