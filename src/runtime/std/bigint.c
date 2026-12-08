/* runtime/std/bigint.c: OpenSSL BIGNUM-backed MsBigCell ops and FFI primitives. */
#include <limits.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <stdatomic.h>
#include <string.h>

#include "base/alloc.h"
#include "base/hash.h"
#include "runtime/core/fault.h"
#include "runtime/std/bigint_bn.h"
#include "runtime/std/shape_text.h"

struct MsBigCell {
  MsObj header;
  BIGNUM *bn; /* NULL iff zero */
  _Atomic uint32_t refs;
};

void ms_bn_must(int ok) {
  if (ok != 0) return;
  const int reason = ERR_GET_REASON(ERR_peek_last_error());
  ERR_clear_error();
  ms_fault_text(reason == BN_R_BIGNUM_TOO_LONG ? MS_FAULT_KIND_OVERFLOW : MS_FAULT_KIND_OUT_OF_MEMORY,
                reason == BN_R_BIGNUM_TOO_LONG ? "bignum: result exceeds limit" : "bignum: out of memory");
}

BN_CTX *ms_bn_ctx(void) {
  static _Thread_local BN_CTX *ctx;
  if (ctx == NULL) {
    ctx = BN_CTX_new();
    ms_bn_must(ctx != NULL);
  }
  return ctx;
}

static void cell_text(const void *c, MsString *out) { msrt_bigint_to_string((const MsBigCell *)c, out); }
static uint8_t cell_equal(const void *a, const void *b) {
  return msstd_bigint_equal((const MsBigCell *)a, (const MsBigCell *)b);
}
static uint64_t cell_hash(const void *c) { return ms_bigint_hash((const MsBigCell *)c); }
static const MsShapeBigIntOps big_ops = {cell_text, cell_equal, cell_hash};

static MsObj *cell_clone(MsObj *o) {
  atomic_fetch_add_explicit(&((MsBigCell *)o)->refs, 1, memory_order_relaxed);
  return o;
}
static void cell_drop(MsObj *o) {
  MsBigCell *c = (MsBigCell *)o;
  if (atomic_fetch_sub_explicit(&c->refs, 1, memory_order_acq_rel) != 1) return;
  if (c->bn != NULL) BN_free(c->bn);
  ms_free(c);
}

MsBigCell *ms_big_from_bn(BIGNUM *bn) {
  ms_shape_set_bigint(&big_ops);
  if (bn != NULL && BN_is_zero(bn)) { BN_free(bn); bn = NULL; }
  MsBigCell *c = ms_alloc(sizeof *c);
  *c = (MsBigCell){.header = {.clone = cell_clone, .drop = cell_drop}, .bn = bn, .refs = 1};
  return c;
}

static MsBigCell *clone_cell(const MsBigCell *a) { return (MsBigCell *)cell_clone((MsObj *)(uintptr_t)a); }

static BIGNUM *bn_u64(uint64_t v) {
  if (v == 0) return NULL;
  uint8_t le[8];
  for (int i = 0; i < 8; i++) le[i] = (uint8_t)(v >> (i * 8));
  BIGNUM *bn = BN_lebin2bn(le, 8, NULL);
  ms_bn_must(bn != NULL);
  return bn;
}

BIGNUM *ms_big_bn_dup(const MsBigCell *a) {
  BIGNUM *bn = a->bn != NULL ? BN_dup(a->bn) : BN_new();
  ms_bn_must(bn != NULL);
  return bn;
}

MsBigCell *msstd_bigint_from_int(int64_t v) {
  BIGNUM *bn = bn_u64(v < 0 ? 0 - (uint64_t)v : (uint64_t)v);
  if (bn != NULL && v < 0) BN_set_negative(bn, 1);
  return ms_big_from_bn(bn);
}

MsBigCell *msstd_bigint_from_u64(int64_t v) { return ms_big_from_bn(bn_u64((uint64_t)v)); }

MsBigCell *msstd_bigint_from_seconds_nanos(int64_t sec, int64_t ns) {
  if (sec == 0) return msstd_bigint_from_int(ns);
  BIGNUM *a = bn_u64(sec < 0 ? 0 - (uint64_t)sec : (uint64_t)sec);
  if (sec < 0) BN_set_negative(a, 1);
  ms_bn_must(BN_mul_word(a, 1000000000ULL));
  if (ns != 0) {
    BIGNUM *b = bn_u64(ns < 0 ? 0 - (uint64_t)ns : (uint64_t)ns);
    if (ns < 0) BN_set_negative(b, 1);
    ms_bn_must(BN_add(a, a, b));
    BN_free(b);
  }
  return ms_big_from_bn(a);
}

MsBigCell *msstd_bigint_add(const MsBigCell *a, const MsBigCell *b) {
  if (a->bn == NULL) return clone_cell(b);
  if (b->bn == NULL) return clone_cell(a);
  BIGNUM *r = BN_new();
  ms_bn_must(r != NULL && BN_add(r, a->bn, b->bn));
  return ms_big_from_bn(r);
}

MsBigCell *msstd_bigint_subtract(const MsBigCell *a, const MsBigCell *b) {
  if (b->bn == NULL) return clone_cell(a);
  if (a->bn == NULL) return msstd_bigint_negate(b);
  BIGNUM *r = BN_new();
  ms_bn_must(r != NULL && BN_sub(r, a->bn, b->bn));
  return ms_big_from_bn(r);
}

MsBigCell *msstd_bigint_multiply(const MsBigCell *a, const MsBigCell *b) {
  if (a->bn == NULL || b->bn == NULL) return ms_big_from_bn(NULL);
  BIGNUM *r = BN_new();
  ms_bn_must(r != NULL && BN_mul(r, a->bn, b->bn, ms_bn_ctx()));
  return ms_big_from_bn(r);
}

MsBigCell *msstd_bigint_quotient(const MsBigCell *a, const MsBigCell *b) {
  if (b->bn == NULL) { ms_fault_post_text(MS_FAULT_KIND_DIVISION_BY_ZERO, "BigInt./: division by zero; right must be nonzero, found 0"); return NULL; }
  if (a->bn == NULL) return ms_big_from_bn(NULL);
  BIGNUM *q = BN_new();
  ms_bn_must(q != NULL && BN_div(q, NULL, a->bn, b->bn, ms_bn_ctx()));
  return ms_big_from_bn(q);
}

MsBigCell *msstd_bigint_modulo(const MsBigCell *a, const MsBigCell *b) {
  if (b->bn == NULL) { ms_fault_post_text(MS_FAULT_KIND_DIVISION_BY_ZERO, "BigInt.%: division by zero; right must be nonzero, found 0"); return NULL; }
  if (a->bn == NULL) return ms_big_from_bn(NULL);
  BIGNUM *rem = BN_new();
  ms_bn_must(rem != NULL && BN_div(NULL, rem, a->bn, b->bn, ms_bn_ctx()));
  return ms_big_from_bn(rem);
}

int64_t msstd_bigint_compare(const MsBigCell *a, const MsBigCell *b) {
  if (a->bn == NULL && b->bn == NULL) return 0;
  if (a->bn == NULL) return BN_is_negative(b->bn) ? 1 : -1;
  if (b->bn == NULL) return BN_is_negative(a->bn) ? -1 : 1;
  return BN_cmp(a->bn, b->bn);
}

uint8_t msstd_bigint_equal(const MsBigCell *a, const MsBigCell *b) { return msstd_bigint_compare(a, b) == 0; }

MsBigCell *msstd_bigint_negate(const MsBigCell *a) {
  if (a->bn == NULL) return clone_cell(a);
  BIGNUM *r = BN_dup(a->bn);
  ms_bn_must(r != NULL);
  BN_set_negative(r, !BN_is_negative(a->bn));
  return ms_big_from_bn(r);
}

MsBigCell *msstd_bigint_gcd(const MsBigCell *a, const MsBigCell *b) {
  if (a->bn == NULL && b->bn == NULL) return ms_big_from_bn(NULL);
  BN_CTX *ctx = ms_bn_ctx();
  BIGNUM *l = ms_big_bn_dup(a), *s = ms_big_bn_dup(b), *r = BN_new();
  ms_bn_must(r != NULL);
  BN_set_negative(l, 0);
  BN_set_negative(s, 0);
  while (!BN_is_zero(s)) { ms_bn_must(BN_mod(r, l, s, ctx)); BIGNUM *t = l; l = s; s = r; r = t; }
  BN_free(s); BN_free(r);
  return ms_big_from_bn(l);
}

uint8_t msstd_bigint_pow_mod(const MsBigCell *a, const MsBigCell *exp, const MsBigCell *mod, MsBigCell **out) {
  if ((exp->bn != NULL && BN_is_negative(exp->bn)) || mod->bn == NULL || BN_is_negative(mod->bn))
    return MS_STATUS_INVALID_INPUT;
  BN_CTX *ctx = ms_bn_ctx();
  BIGNUM *base = BN_new(), *res = BN_new(), *av = ms_big_bn_dup(a), *ev = ms_big_bn_dup(exp);
  ms_bn_must(base != NULL && res != NULL);
  ms_bn_must(BN_nnmod(base, av, mod->bn, ctx) && BN_mod_exp(res, base, ev, mod->bn, ctx));
  BN_free(av); BN_free(ev); BN_free(base);
  *out = ms_big_from_bn(res);
  return MS_STATUS_OK;
}

uint8_t msstd_bigint_inverse_mod(const MsBigCell *a, const MsBigCell *mod, MsBigCell **out) {
  if (mod->bn == NULL || BN_is_negative(mod->bn)) return 0;
  if (BN_is_one(mod->bn)) { *out = ms_big_from_bn(NULL); return 1; }
  BN_CTX *ctx = ms_bn_ctx();
  BIGNUM *base = BN_new(), *av = ms_big_bn_dup(a);
  ms_bn_must(base != NULL && BN_nnmod(base, av, mod->bn, ctx));
  BN_free(av);
  BIGNUM *res = BN_mod_inverse(NULL, base, mod->bn, ctx);
  BN_free(base);
  if (res == NULL) {
    bool none = ERR_GET_REASON(ERR_peek_last_error()) == BN_R_NO_INVERSE;
    ERR_clear_error();
    ms_bn_must(none);
    return 0;
  }
  *out = ms_big_from_bn(res);
  return 1;
}

void msrt_bigint_to_string(const MsBigCell *a, MsString *out) {
  if (a->bn == NULL) { *out = ms_string_from_span(ms_span_of_text("0")); return; }
  char *s = BN_bn2dec(a->bn);
  ms_bn_must(s != NULL);
  *out = ms_string_from_span(ms_span_of_text(s));
  OPENSSL_free(s);
}

uint64_t ms_bigint_hash(const MsBigCell *a) {
  const uint64_t sh = ms_hash_int((uint64_t)(msstd_big_sign(a) + 1));
  if (a->bn == NULL) return ms_hash_combine(sh, ms_hash_int(0));
  const size_t n = (size_t)BN_num_bytes(a->bn);
  uint8_t stk[64], *buf = n <= sizeof stk ? stk : ms_alloc(n);
  (void)BN_bn2bin(a->bn, buf);
  const uint64_t h = ms_hash_combine(sh, ms_hash_span(ms_span_of(buf, n)));
  if (buf != stk) ms_free(buf);
  return h;
}

uint8_t ms_bigint_parse_dec(const MsString *text, MsBigCell **out) {
  const MsSpan s = ms_string_span(text);
  const size_t i = s.len > 0 && (s.ptr[0] == '+' || s.ptr[0] == '-') ? 1 : 0;
  if (i == s.len) return MS_STATUS_INVALID_DATA;
  for (size_t k = i; k < s.len; k++) if (s.ptr[k] < '0' || s.ptr[k] > '9') return MS_STATUS_INVALID_DATA;
  char stk[128], *buf = s.len < sizeof stk ? stk : ms_alloc(s.len + 1);
  if (s.len > 0) memcpy(buf, s.ptr, s.len);
  buf[s.len] = '\0';
  BIGNUM *bn = NULL;
  ms_bn_must(BN_dec2bn(&bn, s.ptr[0] == '+' ? buf + 1 : buf) != 0);
  if (buf != stk) ms_free(buf);
  *out = ms_big_from_bn(bn);
  return MS_STATUS_OK;
}

int64_t msstd_big_sign(const MsBigCell *a) { return a->bn == NULL ? 0 : (BN_is_negative(a->bn) ? -1 : 1); }
int64_t msstd_big_bits(const MsBigCell *a) { return a->bn == NULL ? 0 : BN_num_bits(a->bn); }

MsBigCell *msstd_big_abs(const MsBigCell *a) {
  if (a->bn == NULL || !BN_is_negative(a->bn)) return clone_cell(a);
  return msstd_bigint_negate(a);
}

uint8_t msstd_big_is_pow2(const MsBigCell *a) {
  if (a->bn == NULL) return 0;
  int b = BN_num_bits(a->bn);
  if (b < 2) return 0;
  BIGNUM *t = BN_dup(a->bn);
  ms_bn_must(t != NULL && BN_clear_bit(t, b - 1));
  uint8_t yes = (uint8_t)BN_is_zero(t);
  BN_free(t);
  return yes;
}

MsBigCell *msstd_big_lshift(const MsBigCell *a, int64_t count) {
  if (a->bn == NULL) return ms_big_from_bn(NULL);
  if (count == 0) return clone_cell(a);
  BIGNUM *r = BN_new();
  ms_bn_must(r != NULL && BN_lshift(r, a->bn, (int)count));
  return ms_big_from_bn(r);
}

MsBigCell *msstd_big_rshift_mag(const MsBigCell *a, int64_t count) {
  if (a->bn == NULL || count >= BN_num_bits(a->bn)) return ms_big_from_bn(NULL);
  BIGNUM *r = BN_new();
  ms_bn_must(r != NULL && BN_rshift(r, a->bn, (int)count));
  BN_set_negative(r, 0);
  return ms_big_from_bn(r);
}

int64_t msstd_big_to_le(const MsBigCell *a, uint8_t *dst, int64_t len) {
  if (len <= 0) return 0;
  if (a->bn == NULL) { memset(dst, 0, (size_t)len); return 0; }
  ms_bn_must(BN_bn2lebinpad(a->bn, dst, (int)len) >= 0);
  return (int64_t)BN_num_bytes(a->bn);
}

MsBigCell *msstd_big_from_le(uint8_t neg, const uint8_t *src, int64_t len) {
  if (len <= 0) return ms_big_from_bn(NULL);
  BIGNUM *bn = BN_lebin2bn(src, (int)len, NULL);
  ms_bn_must(bn != NULL);
  if (BN_is_zero(bn)) { BN_free(bn); return ms_big_from_bn(NULL); }
  if (neg != 0) BN_set_negative(bn, 1);
  return ms_big_from_bn(bn);
}
