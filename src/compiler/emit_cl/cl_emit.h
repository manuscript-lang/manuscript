/* compiler/emit_cl/cl_emit.h: MIR to a Cranelift object, the Debug back end.
 *
 * The lowering reads a finished MirModule and has the Cranelift library (cranelift_inproc.h, loaded first) write one
 * object file. A function it cannot lower is reported by name and reason in `why`; the build then falls back to the
 * LLVM route. Symbols, calling convention and the runtime interface are those of compiler/emit, so the object links
 * with the runtime the same way. */
#ifndef MS_COMPILER_EMIT_CL_CL_EMIT_H
#define MS_COMPILER_EMIT_CL_CL_EMIT_H

#include "base/strbuild.h"
#include "compiler/mir/mir.h"
#include "compiler/mirdata/mir_cgu.h"
#include "compiler/mirdata/mir_data.h"

typedef struct ClOptions {
  bool export_all; /* every function gets an external symbol (needed when fault tables name them) */
  bool per_file;   /* per-file independent object: only ML_EXPORT/entry are CL_EXPORT; internal funcs & data are CL_LOCAL */
  uint32_t threads; /* Cranelift worker threads for a single-unit build; 0 keeps its default */
  uint32_t wide_leaves; /* a value of more leaves than this lives in a stack cell; 0 for never */
  bool places;     /* record each instruction's source line (DWARF line table and ranges for the fault tables) */
  const MirTableInfo *tables; /* when set, the object defines `ms_tables` for the runtime (needs `places`) */
} ClOptions;

/* Lowers one self-contained CGU `cgu` (using `"threads"="1"` when `multi` is true) into `object`. */
bool clx_emit_cgu(const MirModule *module, const MirData *data, const MirCgu *cgu, bool multi,
                  const ClOptions *options, MsStrBuild *object, MsStrBuild *why);

/* Emits a tiny object file defining `ms_tables` (`MsTableSet` ABI 4) referencing every CGU table symbol. */
bool clx_emit_tables_set(const MsSpan *table_symbols, uint32_t count, MsStrBuild *object, MsStrBuild *why);

#endif
