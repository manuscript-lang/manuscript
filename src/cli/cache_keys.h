/* cli/cache_keys.h: sound content-addressed keys for LLVM unit objects and Cranelift Debug objects. */
#ifndef MS_CLI_CACHE_KEYS_H
#define MS_CLI_CACHE_KEYS_H

#include "base/cache.h"
#include "compiler/emit/object.h"
#include "compiler/emit_cl/cl_emit.h"

/* Computes the 32-hex cache key for one LLVM object unit (`link_generate` + `link_finish`).
 * Includes compiler ID, libLLVM build ID, target triple, optimization/debug flags, unit/units,
 * fault-table inputs (module files, function names/locs, display names, scopes), and IR text. */
MS_NONNULL void ms_cli_llvm_unit_key(MsSpan compiler_id, MsSpan llvm_path, MsSpan triple,
                                     const ObjectOptions *options, MsSpan ir,
                                     uint8_t out_key[MS_CACHE_KEY_LEN]);

/* Computes the 32-hex cache key for one Cranelift Debug object (`clx_emit_module`).
 * Includes compiler ID, libcranelift build ID, target triple, ClOptions, and the full
 * MirModule, MirData, MirGlue, and MirTableInfo inputs. */
MS_NONNULL void ms_cli_cl_module_key(MsSpan compiler_id, MsSpan cranelift_path, MsSpan triple,
                                     const MirModule *module, const MirData *data, const MirGlue *glue,
                                     const ClOptions *options, uint8_t out_key[MS_CACHE_KEY_LEN]);

#endif
