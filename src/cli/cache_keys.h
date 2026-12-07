/* cli/cache_keys.h: sound, order-independent content-addressed keys for per-file CGU objects. */
#ifndef MS_CLI_CACHE_KEYS_H
#define MS_CLI_CACHE_KEYS_H

#include "base/cache.h"
#include "cli/backend.h"
#include "compiler/emit/object.h"
#include "compiler/emit_cl/cl_emit.h"
#include "compiler/mir/mir_cgu.h"
#include "compiler/project/project.h"

/* Computes the 32-hex cache key for one LLVM CGU object (`link_generate` + `link_finish`).
 * Includes compiler ID, libLLVM build ID, target triple, optimization/debug flags, CGU table symbol,
 * unit-local fault-table inputs, and CGU IR text — zero dependence on unrelated `.ms` files. */
MS_NONNULL void ms_cli_llvm_cgu_key(MsSpan compiler_id, MsSpan llvm_path, MsSpan triple,
                                    const ObjectOptions *options, const MirCgu *cgu, MsSpan ir,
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

/* Computes the 32-hex key of a whole program build: everything that decides which objects the pipeline makes, taken
 * before checking, so a build that matches a stored link manifest (`ms_cache_link_lookup`) skips checking, lowering,
 * optimization and emission. It hashes the compiler and back-end library builds, the target, the back-end options
 * (the unit split included), and the loaded graph: the manifest text and, in graph order, every module's paths, full
 * source text (a generated `[embed]` module included), imports and missing flag, and every package's prefix, spec,
 * effects and member flag. `--link`, `-o` and `--static` only reach the linker, so they stay out. */
MS_NONNULL void ms_cli_program_key(MsSpan compiler_id, MsSpan backend_path, const char *backend_tag, MsSpan triple,
                                   const BackendOptions *backend, const MsGraph *graph,
                                   uint8_t out_key[MS_CACHE_KEY_LEN]);

#endif
