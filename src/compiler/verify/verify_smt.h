/* compiler/verify/verify_smt.h: shared SMT-LIB2 encoder types and interfaces across verify_smt*.c and verify_z3.c. */
#ifndef MS_COMPILER_VERIFY_SMT_H
#define MS_COMPILER_VERIFY_SMT_H

#include "compiler/verify/verify_internal.h"

typedef struct MsVerifyModelVar {
  MsSpan label;   /* source name like `self.captured_cents` or `amount` */
  MsSpan smt_sym; /* SMT constant name like `v_3` */
  MsTy ty;        /* Manuscript type (for formatting enum case names) */
} MsVerifyModelVar;

typedef struct MsVerifyVc {
  uint32_t id;
  MsName file;
  MsPos pos;
  MsSpan label;
  bool expect_sat; /* true for vacuity checks, false for proof obligations (must be unsat) */
  const MsVerifyModelVar *models;
  uint32_t model_count;
} MsVerifyVc;

typedef struct SVal SVal;
struct SVal {
  bool valid;
  MsTy ty;
  MsSpan atom;    /* scalar/enum/string/float/seq/array-vals SMT expression */
  MsSpan present; /* Optional: is_some; Result: is_ok; Map: (Array K Bool) presence map */
  MsSpan size;    /* Map/Set: Int cardinality (>= 0) */
  SVal *inner;    /* Optional/Result payload */
  SVal *fields;   /* type struct fields */
  uint32_t field_count;
};

typedef struct Binding {
  MsName name;
  SVal val;
} Binding;

MS_LIST_DEFINE(BindingList, binding_list, Binding)
MS_LIST_DEFINE(ModelList, model_list, MsVerifyModelVar)
MS_LIST_DEFINE(VcList, vc_list, MsVerifyVc)

typedef struct SmtEnv {
  VerifyCtx *ctx;
  MsStrBuild script;
  VcList vcs;
  ModelList models; /* symbolic variables in current scope for counterexamples */
  BindingList locals;
  uint32_t module;
  uint32_t sym_id;
  uint32_t call_depth;
  MsSpan pc;       /* current path condition (Bool SMT expr) */
  MsSpan returned; /* Bool SMT expr: true on paths that already hit `return` */
  MsSpan broke;    /* Bool SMT expr: true on paths that hit `break` in current loop */
  MsSpan cont;     /* Bool SMT expr: true on paths that hit `continue` in current iteration */
  SVal ret_val;    /* accumulated return value */
  MsTy ret_ty;     /* current function's return type */
  bool has_ret;
  bool in_verify;
  bool check_requires; /* true when inlining a callee: `require` is a caller proof obligation */
  bool incomplete;     /* true when an unsupported construct was hit: never claim a false proof */
  MsSpan verify_name;
} SmtEnv;

/* verify_smt_val.c */
MsSpan smt_lit(const char *s);
MsSpan smt_and(SmtEnv *e, MsSpan a, MsSpan b);
MsSpan smt_or(SmtEnv *e, MsSpan a, MsSpan b);
MsSpan smt_not(SmtEnv *e, MsSpan a);
MsSpan smt_active(SmtEnv *e);
MsSpan smt_fresh_sym(SmtEnv *e, const char *sort, MsSpan label, MsTy ty, bool track);
MsSpan smt_fresh_sym_span(SmtEnv *e, MsSpan sort, MsSpan label, MsTy ty, bool track);
MsSpan smt_sort_of(SmtEnv *e, MsTy ty);
bool smt_int_bounds(MsBuiltin b, const char **lo, const char **hi);
bool smt_is_float_ty(const MsCheckProgram *p, MsTy ty);
MsSpan smt_escape_string(SmtEnv *e, MsSpan text);
MsSpan smt_trunc_div(SmtEnv *e, MsSpan a, MsSpan b);
MsSpan smt_trunc_rem(SmtEnv *e, MsSpan a, MsSpan b);
bool smt_parse_int_lit(SmtEnv *e, MsSpan raw, MsSpan *out);
bool smt_parse_float_lit(SmtEnv *e, MsSpan raw, MsTy ty, MsSpan *out);
SVal sval_fresh(SmtEnv *e, MsTy ty, MsSpan prefix, bool track, uint32_t depth);
SVal sval_ite(SmtEnv *e, MsSpan cond, SVal a, SVal b);
MsSpan sval_eq(SmtEnv *e, SVal a, SVal b);
void smt_report_unverified(SmtEnv *e, MsName file, MsPos pos, MsSpan label);
void smt_emit_vc(SmtEnv *e, MsName file, MsPos pos, MsSpan label, MsSpan cond, bool expect_sat);
int32_t smt_field_index(const MsCheckProgram *p, MsTy ty, MsName field_name);
Binding *smt_find_local(SmtEnv *e, MsName name);
void smt_bind_local(SmtEnv *e, MsName name, SVal val);

/* verify_smt_expr.c */
SVal smt_eval_expr(SmtEnv *e, const MsExpr *expr);
bool smt_update_place(SmtEnv *e, const MsExpr *place, SVal next);

/* verify_smt.c */
void smt_exec_stmts(SmtEnv *e, MsStmts stmts);
void smt_bind_pattern(SmtEnv *e, const MsPattern *pat, SVal val);
SVal smt_invoke_inline(SmtEnv *e, uint32_t callee_mod, const MsFunc *fn, SVal *self_io, bool mutating_self,
                       bool check_requires, const SVal *args, uint32_t arg_count, MsTy ret_ty);

/* verify_z3.c */
void ms_verify_execute_z3(VerifyCtx *ctx, MsSpan script, const MsVerifyVc *vcs, uint32_t vc_count);

#endif
