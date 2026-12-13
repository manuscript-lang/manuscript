/* driver/driver_internal.h: internal types, key hashing, object loop, and cross-file driver helpers. */
#ifndef MS_DRIVER_INTERNAL_H
#define MS_DRIVER_INTERNAL_H

#include "base/sha256.h"
#include "compiler/emit/emit.h"
#include "compiler/emit_cl/cl_emit.h"
#include "driver/pipeline.h"

/* ---- cache key hashing helpers ---- */

static inline void hash_u8(MsSha256 *ctx, uint8_t value) { ms_sha256_update(ctx, ms_span_of(&value, 1)); }
static inline void hash_bool(MsSha256 *ctx, bool value) { hash_u8(ctx, value ? 1 : 0); }

static inline void hash_u32(MsSha256 *ctx, uint32_t value) {
  uint8_t buf[4];
  for (unsigned i = 0; i < 4; i++) buf[i] = (uint8_t)(value >> (8 * i));
  ms_sha256_update(ctx, ms_span_of(buf, sizeof buf));
}

static inline void hash_u64(MsSha256 *ctx, uint64_t value) {
  uint8_t buf[8];
  for (unsigned i = 0; i < 8; i++) buf[i] = (uint8_t)(value >> (8 * i));
  ms_sha256_update(ctx, ms_span_of(buf, sizeof buf));
}

static inline void hash_span(MsSha256 *ctx, MsSpan span) {
  hash_u64(ctx, (uint64_t)span.len);
  if (span.len > 0) ms_sha256_update(ctx, span);
}

static inline void hash_text(MsSha256 *ctx, const char *text) { hash_span(ctx, ms_span_of_text(text)); }

static inline void finish_key(MsSha256 *ctx, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(ctx, full);
  __builtin_memcpy(out_key, full, MS_CACHE_KEY_LEN);
}

/* ---- object loop & backend helpers (backend.c) ---- */

typedef bool ObjectStep(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why);

typedef struct ObjectBackend {
  void *ctx;
  void (*key)(void *ctx, size_t worker, uint32_t u, uint8_t out_key[MS_CACHE_KEY_LEN]);
  bool (*begin)(void *ctx, MsStrBuild *why);
  ObjectStep *steps[4];
  bool writes_files;
} ObjectBackend;

MS_NODISCARD bool ms_objects_make(const ObjectBackend *backend, MsCache *cache, ObjectScratch *scratch,
                                  BackendUnit *units, uint32_t count, MsStrBuild *why);
void ms_objects_scratch_free(ObjectScratch *scratch);
bool ms_backend_passes(MirModule *module, const BackendOptions *options, MirData *data, MsStrBuild *why);
void ms_backend_advise_if_internal(MsStrBuild *why);
bool ms_backend_internal_unless(bool ok, MsStrBuild *detail, MsStrBuild *why);
void ms_backend_units_new(BackendProgram *out, uint32_t count);

/* ---- cache keys (cache_keys.c) ---- */

enum { MS_CANON_TY, MS_CANON_TYPE_DEF, MS_CANON_ALT, MS_CANON_IFACE, MS_CANON_KINDS };

typedef struct MsCanonKeyScratch {
  uint32_t gen;
  uint32_t *stamp[MS_CANON_KINDS];
  uint32_t *local[MS_CANON_KINDS];
  bool ready;
} MsCanonKeyScratch;

MsSpan ms_cli_backend_binary_id(bool is_cranelift, MsSpan path);
void ms_cli_canon_scratch_free(MsCanonKeyScratch *scratch);
MS_NONNULL void ms_cli_llvm_mir_cgu_key(MsSpan compiler_id, MsSpan llvm_id, MsSpan triple,
                                        const MirModule *module, const MirData *data, const MirCgu *cgu,
                                        bool multi, const EmitOptions *emit_opts, bool opt_vectorize,
                                        MsSpan cpu, MsSpan features, const uint8_t *func_pure, MsSpan module_source_name,
                                        MsCanonKeyScratch *scratch, uint8_t out_key[MS_CACHE_KEY_LEN]);
MS_NONNULL void ms_cli_cl_cgu_key(MsSpan compiler_id, MsSpan cranelift_id, MsSpan triple,
                                  const MirModule *module, const MirData *data, const MirCgu *cgu,
                                  bool multi, const ClOptions *options, MsCanonKeyScratch *scratch,
                                  uint8_t out_key[MS_CACHE_KEY_LEN]);
MS_NONNULL void ms_cli_tables_set_key(MsSpan compiler_id, MsSpan backend_id, MsSpan triple,
                                      const char *backend_tag, const MsSpan *table_symbols, uint32_t count,
                                      uint8_t out_key[MS_CACHE_KEY_LEN]);

/* ---- per-module Debug units (units.c) ---- */

MS_NODISCARD bool ms_units_compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options,
                                   BackendProgram *out, MsStrBuild *why);

#endif
