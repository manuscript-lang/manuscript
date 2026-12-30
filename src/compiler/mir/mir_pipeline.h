/* compiler/mirpass/mir_pipeline.h: the passes between lowering and the emitter, in the order they run, over the
 * in-memory module (no text between passes).
 *
 *   prepare: drop elaboration, then verify
 *   finish:  count ops (profiling), unwind, cancel edges, depth guard, list checks and growth expanded, glue
 *            made and expanded, ownership ops lowered to plain calls, static data built; each step verifies when asked
 *
 * The optimizer runs between prepare and finish. */
#ifndef MS_COMPILER_MIR_MIR_PIPELINE_H
#define MS_COMPILER_MIR_MIR_PIPELINE_H

#include "base/strbuild.h"
#include "compiler/mir/mir_data.h"

typedef struct MirPipelineOptions {
  bool verify;       /* verify after every pass */
  bool verify_final; /* verify once, after the last pass that changes the module */
  bool count_ops;    /* `--ops` builds */
  bool profile;      /* `--profile` builds: per-function calls, MIR ops, allocs, bytes, clones */
  bool checks;       /* keep list bounds checks */
} MirPipelineOptions;

/* Runs right after lowering. On failure `error` names the function and the reason. */
bool mir_pipeline_prepare(MirModule *module, const MirPipelineOptions *options, MsStrBuild *error);

/* The last MIR steps before the emitter. Fills `data`, which the caller frees with mir_data_free. */
bool mir_pipeline_finish(MirModule *module, const MirPipelineOptions *options, MirData *data, MsStrBuild *error);

#endif
