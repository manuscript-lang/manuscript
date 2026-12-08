/* cli/cache_keys.h: sound, order-independent, thread-safe content-addressed keys for per-file CGU objects. */
#ifndef MS_CLI_CACHE_KEYS_H
#define MS_CLI_CACHE_KEYS_H

#include "base/cache.h"
#include "compiler/emit/emit.h"
#include "compiler/emit/object.h"
#include "compiler/emit_cl/cl_emit.h"
#include "compiler/mir/mir_cgu.h"

/* Resolves and caches a backend shared library's 16-hex build ID (call on the main thread before parallel CGU
 * hashing). */
MsSpan ms_cli_backend_binary_id(bool is_cranelift, MsSpan path);

/* Reusable per-worker generation-stamped scratch tables for O(CGU_size) canonical MIR key hashing. */
typedef struct MsCanonKeyScratch {
  uint32_t gen;
  uint32_t *ty_stamp;
  uint32_t *ty_local;
  uint32_t *type_def_stamp;
  uint32_t *type_def_local;
  uint32_t *alt_stamp;
  uint32_t *alt_local;
  uint32_t *iface_stamp;
  uint32_t *iface_local;
  bool ready;
} MsCanonKeyScratch;

void ms_cli_canon_scratch_free(MsCanonKeyScratch *scratch);

/* Computes the 32-hex cache key for one LLVM CGU object directly from canonicalized MIR BEFORE LLVM IR emission,
 * so unchanged CGUs skip both `emit_cgu` and LLVM object compilation. Thread-safe when each worker passes its own
 * `scratch` and pre-resolved `llvm_id`. */
MS_NONNULL void ms_cli_llvm_mir_cgu_key(MsSpan compiler_id, MsSpan llvm_id, MsSpan triple,
                                        const MirModule *module, const MirData *data, const MirGlue *glue,
                                        const MirCgu *cgu, bool multi, const EmitOptions *emit_opts,
                                        bool opt_speed, bool opt_vectorize, bool opt_verify,
                                        const uint8_t *func_pure, MsSpan module_source_name,
                                        MsCanonKeyScratch *scratch, uint8_t out_key[MS_CACHE_KEY_LEN]);

/* Computes the 32-hex cache key for one Cranelift Debug CGU object (`clx_emit_cgu`).
 * Thread-safe when each worker passes its own `scratch` and pre-resolved `cranelift_id`. */
MS_NONNULL void ms_cli_cl_cgu_key(MsSpan compiler_id, MsSpan cranelift_id, MsSpan triple,
                                  const MirModule *module, const MirData *data, const MirGlue *glue,
                                  const MirCgu *cgu, bool multi, const ClOptions *options,
                                  MsCanonKeyScratch *scratch, uint8_t out_key[MS_CACHE_KEY_LEN]);

/* Computes the 32-hex cache key for the synthetic `tables_set.o` object (`MsTableSet` ABI 4). */
MS_NONNULL void ms_cli_tables_set_key(MsSpan compiler_id, MsSpan backend_id, MsSpan triple,
                                      const char *backend_tag, const MsSpan *table_symbols, uint32_t count,
                                      uint8_t out_key[MS_CACHE_KEY_LEN]);

#endif
