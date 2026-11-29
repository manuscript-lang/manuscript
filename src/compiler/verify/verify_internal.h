/* compiler/verify/verify_internal.h: shared state between verify.c, verify_rules.c, and verify_smt.c. */
#ifndef MS_COMPILER_VERIFY_INTERNAL_H
#define MS_COMPILER_VERIFY_INTERNAL_H

#include "compiler/verify/verify.h"

typedef enum MsVerifyIntrinsic {
  MS_VI_NONE,
  MS_VI_GIVEN,
  MS_VI_REQUIRE,
  MS_VI_PROVE
} MsVerifyIntrinsic;

typedef struct MsTypeLaw {
  uint32_t def; /* MsDef index of the type */
  MsTy ty;
  const MsMethodEntry *invariant;  /* fn T.invariant() Bool, or NULL */
  const MsMethodEntry *transition; /* fn T.transition(next T) Bool, or NULL */
} MsTypeLaw;

MS_LIST_DEFINE(MsTypeLawList, ms_type_law_list, MsTypeLaw)
MS_LIST_DEFINE(MsVerifyFindingList, ms_verify_finding_list, MsVerifyFinding)
MS_LIST_DEFINE(MsVerifyNodeList, ms_verify_node_list, MsNodeRef)

typedef struct VerifyCtx {
  MsCheckProgram *program;
  const MsReach *reach;
  MsSpan z3_path;
  MsArena *arena;
  MsTypeLawList laws;
  MsVerifyFindingList findings;
  MsVerifyNodeList builders; /* functions and non-`var` methods that build a law-bearing value: verified too */
  uint32_t proved_count;
  uint32_t failed_count;
  uint32_t unverified_count;
  bool solver_available;
  bool has_work; /* true when at least one verify block, invariant, transition, or require exists */
} VerifyCtx;

/* Classifies a call target as `given`, `require`, or `prove` from `@std/test/verify.ms`. */
MsVerifyIntrinsic ms_verify_intrinsic(const MsCheckProgram *program, const MsRef *callee);

/* Finds the law entry for nominal type definition `def`, or NULL. */
const MsTypeLaw *ms_verify_law_for_def(const VerifyCtx *ctx, uint32_t def);

/* Finds the law entry for type `ty`, or NULL. */
const MsTypeLaw *ms_verify_law_for_ty(const VerifyCtx *ctx, MsTy ty);

/* Whether `ty` can be represented symbolically by `given[T]()` and SMT. */
bool ms_verify_is_symbolic_ty(const MsCheckProgram *program, MsTy ty, uint32_t depth);

/* Appends a verification diagnostic. */
void ms_verify_add(VerifyCtx *ctx, const char *code, MsName file, MsPos pos, MsSpan message, bool is_error);

/* Collects type laws and runs all pure-C structural and purity checks (verify_rules.c). */
void ms_verify_check_rules(VerifyCtx *ctx);

/* Encodes VCs to SMT-LIB2 and discharges them via child Z3 (verify_smt.c). */
void ms_verify_run_smt(VerifyCtx *ctx);

#endif
