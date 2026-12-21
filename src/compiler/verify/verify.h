/* compiler/verify/verify.h: Lean 4 formal verification rules, MIR-to-Lean exporter, and Lean runner.
 *
 * Ownership: findings and strings returned in `MsVerifyResult` live in the caller-provided arena;
 * `program` must outlive the result. */
#ifndef MS_COMPILER_VERIFY_H
#define MS_COMPILER_VERIFY_H

#include <stdbool.h>
#include <stdint.h>

#include "base/arena.h"
#include "base/strbuild.h"
#include "compiler/check/program.h"

typedef struct MsVerifyFinding {
  const char *code; /* MSV001..MSV010 */
  MsSpan file;
  MsPos pos;
  MsSpan message;
  bool is_error;
} MsVerifyFinding;

typedef struct MsVerifyResult {
  const MsVerifyFinding *findings;
  uint32_t finding_count;
  uint32_t proven_count;
  uint32_t assumed_count;
  uint32_t failed_count;
  uint32_t unverified_count;
  bool lean_available;
} MsVerifyResult;

/* Checks structural, purity, and law-encapsulation rules (`MSV001`..`MSV010`) over a checked program.
 * Returns true when no error findings were emitted. */
bool ms_verify_check_rules(MsCheckProgram *program, MsArena *arena, MsVerifyResult *out);

/* Lowers the checked program (plus `verify` blocks, `invariant()`, `transition(next)`, and user functions)
 * to MIR, optimizes it, and emits a standalone Lean 4 verification module importing `Manuscript`.
 * `only_filter` (when non-empty) filters emitted proof obligations to functions whose source path contains it. */
bool ms_verify_emit_lean(MsCheckProgram *program, uint32_t entry_module, MsSpan only_filter,
                         MsStrBuild *out, MsStrBuild *why);

/* Runs structural verification rules, emits the Lean 4 verification module, and (when `lean`/`lake` and
 * the `Manuscript` Lean library are available) runs `lake env lean` to prove all obligations.
 * Writes a human-readable summary into `report` when non-NULL. */
bool ms_verify_run_lean(MsCheckProgram *program, uint32_t entry_module, MsSpan only_filter,
                        MsArena *arena, MsVerifyResult *out, MsStrBuild *report, MsStrBuild *why);

#endif
