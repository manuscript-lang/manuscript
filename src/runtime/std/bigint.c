/* runtime/std/bigint.c: OpenSSL BIGNUM-backed MsBigCell lifecycle, thin FFI bridge, and shape hooks. */
#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <stdatomic.h>
#include <string.h>

#include "base/alloc.h"
#include "base/hash.h"
#include "runtime/core/fault.h"
#include "runtime/std/bigint.h"
#include "runtime/std/shape_text.h"

struct MsBigCell {
  MsObj header;
  BIGNUM *bn; /* NULL iff zero */
  _Atomic uint32_t refs;
};

static void ms_bn_must(int ok) {
  if (ok != 0) return;
  const int reason = ERR_GET_REASON(ERR_peek_last_error());
  ERR_clear_error();
  ms_fault_text(reason == BN_R_BIGNUM_TOO_LONG ? MS_FAULT_KIND_OVERFLOW : MS_FAULT_KIND_OUT_OF_MEMORY,
                reason == BN_R_BIGNUM_TOO_LONG ? "bignum: result exceeds limit" : "bignum: out of memory");
}

static BN_CTX *ms_bn_ctx(void) {
  static _Thread_local BN_CTX *ctx;
  if (ctx == NULL) {
    ctx = BN_CTX_new();
    ms_bn_must(ctx != NULL);
  }
  return ctx;
}

static void cell_text(const void *c, MsString *out) { msrt_bigint_to_string((const MsBigCell *)c, out); }
static uint8_t cell_equal(const void *a, const void *b) { return msstd_bigint_equal((const MsBigCell *)a, (const MsBigCell *)b); }
static uint64_t cell_hash(const void *c) { return ms_bigint_hash((const MsBigCell *)c); }
static const MsShapeBigIntOps big_ops = {cell_text, cell_equal, cell_hash};

static MsObj *cell_clone(MsObj *o) { atomic_fetch_add_explicit(&((MsBigCell *)o)->refs, 1, memory_order_relaxed); return o; }
static void cell_drop(MsObj *o) {
  MsBigCell *c = (MsBigCell *)o;
  if (atomic_fetch_sub_explicit(&c->refs, 1, memory_order_acq_rel) != 1) return;
  if (c->bn != NULL) BN_free(c->bn);
  ms_free(c);
}

static MsBigCell *ms_big_from_bn(BIGNUM *bn) {
  ms_shape_set_bigint(&big_ops);
  if (bn != NULL && BN_is_zero(bn)) { BN_free(bn); bn = NULL; }
  MsBigCell *c = ms_alloc(sizeof *c);
  *c = (MsBigCell){.header = {.clone = cell_clone, .drop = cell_drop}, .bn = bn, .refs = 1};
  return c;
}

void *ms_big_bn_dup(const MsBigCell *a) {
  BIGNUM *bn = a->bn != NULL ? BN_dup(a->bn) : BN_new();
  ms_bn_must(bn != NULL);
  return bn;
}

const void *msstd_big_bn(const MsBigCell *a) { return a->bn; }
MsBigCell *msstd_big_wrap(void *bn) { return ms_big_from_bn((BIGNUM *)bn); }
void *msstd_bn_ctx(void) { return ms_bn_ctx(); }
void msstd_bn_must(int32_t ok) { ms_bn_must(ok); }

uint8_t msstd_bn_is_no_inverse(void) {
  const bool none = ERR_GET_REASON(ERR_peek_last_error()) == BN_R_NO_INVERSE;
  ERR_clear_error();
  ms_bn_must(none);
  return 1;
}

uint8_t msstd_bigint_equal(const MsBigCell *a, const MsBigCell *b) {
  if (a->bn == NULL && b->bn == NULL) return 1;
  if (a->bn == NULL || b->bn == NULL) return 0;
  return BN_cmp(a->bn, b->bn) == 0;
}

void msrt_bigint_to_string(const MsBigCell *a, MsString *out) {
  if (a->bn == NULL) { *out = ms_string_from_span(ms_span_of_text("0")); return; }
  char *s = BN_bn2dec(a->bn);
  ms_bn_must(s != NULL);
  *out = ms_string_from_span(ms_span_of_text(s));
  OPENSSL_free(s);
}

uint64_t ms_bigint_hash(const MsBigCell *a) {
  const int sign = a->bn == NULL ? 0 : (BN_is_negative(a->bn) ? -1 : 1);
  const uint64_t sh = ms_hash_int((uint64_t)(sign + 1));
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
