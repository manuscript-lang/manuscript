/* cli/cache_keys.h: sound, order-independent content-addressed keys for per-file CGU objects. */
#ifndef MS_CLI_CACHE_KEYS_H
#define MS_CLI_CACHE_KEYS_H

#include "base/cache.h"
#include "compiler/emit/emit.h"
#include "compiler/emit/object.h"
#include "compiler/emit_cl/cl_emit.h"
#include "compiler/mir/mir_cgu.h"
#include "compiler/project/project.h"

/* Computes the 32-hex cache key for one LLVM CGU object directly from canonicalized MIR BEFORE LLVM IR emission,
 * so unchanged CGUs skip both `emit_cgu` and LLVM object compilation. */
MS_NONNULL void ms_cli_llvm_mir_cgu_key(MsSpan compiler_id, MsSpan llvm_path, MsSpan triple,
                                        const MirModule *module, const MirData *data, const MirGlue *glue,
                                        const MirCgu *cgu, bool multi, const EmitOptions *emit_opts,
                                        bool opt_speed, bool opt_debug, bool opt_vectorize, bool opt_verify,
                                        const uint8_t *func_pure, MsSpan module_source_name,
                                        uint8_t out_key[MS_CACHE_KEY_LEN]);

/* Computes the 32-hex cache key for one Cranelift Debug CGU object (`clx_emit_cgu`).
 * Canonicalizes every global MIR ID (types, type_defs, alts, ifaces, funcs, externs, data symbols,
 * strings, blobs, list_consts, vtables, files) so edits in unrelated `.ms` files never bust this CGU. */
MS_NONNULL void ms_cli_cl_cgu_key(MsSpan compiler_id, MsSpan cranelift_path, MsSpan triple,
                                  const MirModule *module, const MirData *data, const MirGlue *glue,
                                  const MirCgu *cgu, bool multi, const ClOptions *options,
                                  uint8_t out_key[MS_CACHE_KEY_LEN]);

/* Computes the 32-hex cache key for the synthetic `tables_set.o` object (`MsTableSet` ABI 4). */
MS_NONNULL void ms_cli_tables_set_key(MsSpan compiler_id, MsSpan backend_path, MsSpan triple,
                                      const char *backend_tag, const MsSpan *table_symbols, uint32_t count,
                                      uint8_t out_key[MS_CACHE_KEY_LEN]);

typedef struct MsLinkKeyOptions {
  const MsGraph *graph;
  MsSpan compiler_id;
  MsSpan backend_path;
  MsSpan triple;
  uint32_t build_type;
  bool is_cranelift;
  bool tests;
  bool bench;
  bool count_ops;
  uint32_t wide_leaves;
  bool wide_hide;
  bool poison_slots;
  uint32_t units;
  uint64_t unit_bytes;
} MsLinkKeyOptions;

/* Computes the 32-hex program link manifest key over the loaded project graph, build flags, and tool IDs. */
MS_NONNULL void ms_cli_link_manifest_key(const MsLinkKeyOptions *opts, uint8_t out_key[MS_CACHE_KEY_LEN]);

/* Encodes an ordered list of 32-hex object keys into a versioned `.mslink` manifest payload. */
void ms_cli_encode_link_manifest(const uint8_t (*obj_keys)[MS_CACHE_KEY_LEN], uint32_t count, MsStrBuild *out);

/* Decodes a `.mslink` manifest payload into a newly allocated array of 32-hex object keys (caller frees with
 * `ms_free`). Returns false on any malformed or empty payload. */
MS_NODISCARD bool ms_cli_decode_link_manifest(MsSpan bytes, uint8_t (**out_keys)[MS_CACHE_KEY_LEN],
                                              uint32_t *out_count);

#endif
