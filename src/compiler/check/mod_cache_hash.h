/* compiler/check/mod_cache_hash.h: streaming SHA-256 helpers and AST hashing for the `.msmod` cache keys. */
#ifndef MS_COMPILER_CHECK_MOD_CACHE_HASH_H
#define MS_COMPILER_CHECK_MOD_CACHE_HASH_H

#include "base/sha256.h"
#include "compiler/check/program.h"


static inline void hash_u8(MsSha256 *h, uint8_t v) { ms_sha256_update(h, ms_span_of(&v, 1)); }

static inline void hash_u32(MsSha256 *h, uint32_t v) {
  const uint8_t raw[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  ms_sha256_update(h, ms_span_of(raw, 4));
}

static inline void hash_span(MsSha256 *h, MsSpan s) {
  hash_u32(h, (uint32_t)s.len);
  if (s.len > 0) ms_sha256_update(h, s);
}

static inline void hash_name(MsSha256 *h, const MsNames *names, MsName n) {
  if (n == MS_NAME_EMPTY) {
    hash_u32(h, 0);
    return;
  }
  hash_span(h, ms_names_span(names, n));
}


/* Hashes the default-value expressions of `params` (never fn bodies); `*overflow` is set when the tree is too deep. */
void ms_mod_hash_params_defaults(MsSha256 *h, const MsNames *names, MsParams params, bool *overflow);

void ms_mod_hash_type_ref_ast(MsSha256 *h, const MsNames *names, const MsTypeRef *tr, uint32_t depth, bool *overflow);
void ms_mod_hash_expr_ast(MsSha256 *h, const MsNames *names, const MsExpr *e, uint32_t depth, bool *overflow);

#endif
