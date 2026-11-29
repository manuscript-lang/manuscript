/* compiler/verify/verify.h: static verification of `verify` blocks, type invariants (`fn T.invariant() Bool`),
 * state-machine transition laws (`fn T.transition(next T) Bool`), and `@std/test/verify.ms` (`given`, `require`,
 * `prove`).
 *
 * Ownership: every finding and string lives in the arena passed by the caller; `program` and `reach` must outlive
 * the result. */
#ifndef MS_COMPILER_VERIFY_H
#define MS_COMPILER_VERIFY_H

#include "base/arena.h"
#include "base/strbuild.h"
#include "compiler/check/effects_reach.h"
#include "compiler/check/program.h"

typedef struct MsVerifyFinding {
  const char *code; /* MSV001..MSV009 */
  MsSpan file;
  MsPos pos;
  MsSpan message;
  bool is_error;
} MsVerifyFinding;

typedef struct MsVerifyResult {
  const MsVerifyFinding *findings;
  uint32_t finding_count;
  uint32_t proved_count;
  uint32_t failed_count;
  uint32_t unverified_count;
  bool solver_available;
} MsVerifyResult;

/* Runs structural/purity verification rules and SMT discharge using `z3_path` (bundled `<prefix>/lib/ms/bin/z3`,
 * `MS_Z3`, or `"z3"` in a dev build tree) when VCs exist. */
MsVerifyResult ms_verify_program(const MsCheckProgram *program, const MsReach *reach, MsSpan z3_path, MsArena *arena);

/* Emits a compact human-auditable specification summary (`ms map --view spec`): effects, invariants, transitions,
 * preconditions, and `verify` blocks. */
void ms_verify_spec_summary(const MsCheckProgram *program, const MsReach *reach, MsArena *arena, MsStrBuild *out);

#endif
