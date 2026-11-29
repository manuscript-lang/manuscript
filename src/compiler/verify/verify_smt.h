/* compiler/verify/verify_smt.h: shared VC types between verify_smt.c and verify_z3.c. */
#ifndef MS_COMPILER_VERIFY_SMT_H
#define MS_COMPILER_VERIFY_SMT_H

#include "compiler/verify/verify_internal.h"

typedef struct MsVerifyModelVar {
  MsSpan label;   /* human-readable Manuscript name, e.g. `cost` or `self.balance` */
  MsSpan smt_sym; /* SMT symbol name */
  MsTy ty;        /* Manuscript type (for decoding enum tags) */
} MsVerifyModelVar;

typedef struct MsVerifyVc {
  MsName file;
  MsPos pos;
  MsSpan label; /* e.g. `prove(...) in verify "charging tokens"` or `PaymentHold.invariant() on exit of PaymentHold.capture` */
  bool expect_sat; /* true for vacuity checks, false for safety proofs */
  const MsVerifyModelVar *models;
  uint32_t model_count;
} MsVerifyVc;

/* Runs Z3 on `script` and reports findings into `ctx`. */
void ms_verify_execute_z3(VerifyCtx *ctx, MsSpan script, const MsVerifyVc *vcs, uint32_t vc_count);

#endif
