/* compiler/check/body.h: checking the bodies of functions, methods, tests and constants. */
#ifndef MS_COMPILER_CHECK_BODY_H
#define MS_COMPILER_CHECK_BODY_H

#include "compiler/check/check_internal.h"

typedef struct MsLocal {
  MsName name;
  MsTy ty;
  MsRefKind kind;
  uint32_t id;
  bool is_var, written_fn, rejected;
  const MsParams *fn_params, *fn_names;
  uint32_t fn_module;
  MsNode site;
  MsTy narrowed;
  uint32_t shadowed;
} MsLocal;

MS_LIST_DEFINE(MsLocalList, ms_local_list, MsLocal)
MS_LIST_DEFINE(MsNodeJournal, ms_node_journal, MsNode)

typedef struct MsPendingTry { MsPos pos; MsTy operand; bool is_for_stream; } MsPendingTry;
MS_LIST_DEFINE(MsPendingTryList, ms_pending_try_list, MsPendingTry)

typedef struct BodyNarrow { size_t local; MsTy previous; } BodyNarrow;
MS_LIST_DEFINE(BodyNarrowList, body_narrow_list, BodyNarrow)

typedef struct Body {
  MsCheckProgram *program;
  uint32_t module;
  MsFacts *facts;
  Resolver resolver;
  MsLocalList locals;
  BodyNarrowList narrowed;
  MsNameIndex local_latest;
  uint32_t next_local;
  MsTy result, self_ty, hint, fixture_ty, returned;
  MsSpan source;
  bool quiet, defer_uninferred, saw_return, c_call_arg;
  bool settling; /* inside a closure whose result no return has settled yet: an uninferred call waits */
  uint32_t uninferred;
  const MsExpr *statement_match, *borrowing_probe, *returned_expr, *c_ptr_arg;
  MsPendingTryList pending_tries;
  const MsStmt *bench_last;
  MsNodeJournal typed;
  uint8_t const_depth;
} Body;

/* ---- bodies.c ---- */
void ms_check_bodies(MsCheckProgram *program, uint32_t module, MsSpan source);
void ms_check_deferred_body(MsCheckProgram *program, uint32_t module, const MsDecl *decl, const MsMethod *method);
void body_block(Body *body, MsStmts stmts);
void body_statements(Body *body, MsStmts stmts);
size_t body_scope_mark(const Body *body);
void body_scope_reset(Body *body, size_t mark);
void body_push_local(Body *body, MsLocal local);
MsLocal *body_declare(Body *body, MsName name, MsTy ty, MsRefKind kind, bool is_var, MsNode site, MsPos pos);
MsRef body_local_ref(const Body *body, const MsLocal *local);
const MsLocal *body_find_local(const Body *body, MsName name);
bool body_is_none_name(const Body *body, const MsExpr *expr);
const MsLocal *body_find_any_local(const Body *body, MsName name);
void body_set_type(Body *body, MsNode node, MsTy ty);
void body_set_ref(Body *body, MsNode node, MsRef ref);
MsTy body_primitive(Body *body, MsBuiltin builtin);
MsTy body_constant_type(const Body *body, const MsSymbol *symbol);

/* ---- exprs.c ---- */
MsTy body_expr(Body *body, const MsExpr *expr, MsTy expected);
const MsSymbol *body_find_symbol(const Body *body, MsName name);
bool body_find_namespace_member(Body *body, const MsExpr *ns_expr, MsName member, MsPos pos, bool report,
                                const MsSymbol **out);
const MsDef *body_def(const Body *body, MsTy ty);
bool body_field(Body *body, MsTy receiver, MsName name, MsTy *ty, uint32_t *index);
const MsTyCase *body_case_of(Body *body, MsTy owner, MsName name, uint32_t *index);
/* Reports `name` as an unknown binding at `pos` when the scope walk let it through only as a case name of some loaded
 * enum and no case resolved here; a name error already at `pos` (deferred, or an ambiguous case) stands instead. */
void body_report_unknown_binding(Body *body, MsPos pos, MsName name);
bool body_find_case(Body *body, MsName name, MsTy expected, const MsPos *at, MsTy *owner, uint32_t *index);
MsRef body_method_ref(const MsMethodMatch *match, MsTy receiver);
MsTy body_bound_method_type(Body *body, const MsMethodMatch *match, MsTy receiver);
const MsParams *body_function_names(Body *body, const MsExpr *value, MsTy ty);
const MsParams *body_function_params(Body *body, const MsExpr *value, MsTy ty, uint32_t *module);
MsTy body_lifted_function(Body *body, const MsExpr *value, MsTy ty);
MsRef body_symbol_ref(const Body *body, const MsSymbol *symbol);
MsTy body_std_type(Body *body, const char *name, const MsTy *args, size_t count);
void body_resolve_type_args(Body *body, MsTypeRef *const *refs, uint32_t count, MsTyList *out);
bool body_resolve_head_args(Body *body, const MsExpr *applied, const MsSymbol *symbol, MsTyList *out);
bool body_has_foreign_variable(const Body *body, MsTy ty);

/* ---- diagnose.c ---- */
bool body_expr_is_atomic(const MsExpr *expr);
bool body_is_none_type(const Body *body, MsTy ty);
void body_report_uninferred_none(Body *body, MsPos pos);
void body_report_empty_literal(Body *body, const MsExpr *expr);
/* Where a checked value sits, kept as data and rendered by `body_context_append` only when a mismatch is reported:
 * fixed `text`, argument `index` of `target`, the initializer of `name`, or literal entry `index` (`entry`). */
typedef struct Context { const char *text; const struct Target *target; size_t index; MsName name; bool entry; } Context;
#define CONTEXT_TEXT(literal) ((Context){.text = (literal)})
MsTy body_expect(Body *body, const MsExpr *expr, MsTy expected, Context context);
void body_check_assignable(Body *body, const MsExpr *expr, MsTy actual, MsTy expected, Context context);
void body_convert(Body *body, const MsExpr *expr, MsTy actual, MsTy expected);
bool body_report_operand_mismatch(Body *body, const MsExpr *expr, MsTy left, MsTy right);
bool body_report_type_member(Body *body, MsPos pos, MsTy owner, MsName name, bool call);
bool body_report_primitive_member(Body *body, const MsExpr *left, MsPos pos, MsName name, bool call);
void body_report_unknown_member(Body *body, const MsExpr *member, MsTy receiver);
void body_report_uninferred_case(Body *body, const MsExpr *expr, MsTy owner);
void body_report_unknown_case(Body *body, MsPos pos, MsName name, MsTy owner, bool call);

/* ---- match.c ---- */
MsTy body_match(Body *body, const MsExpr *expr, MsTy expected);
void body_check_try(Body *body, const MsExpr *expr, MsTy operand);
void body_check_for_stream(Body *body, MsPos pos, MsTy next_result);
void body_check_pending_try(Body *body, size_t start, MsTy result);
void body_check_call_statement(Body *body, const MsStmt *stmt, MsTy value);
bool body_opaque_deniedf(Body *body, MsPos pos, MsTy ty, MsCode code, const char *fmt, ...);
size_t body_narrow_mark(const Body *body);
void body_narrow_reset(Body *body, size_t mark);
void body_narrow(Body *body, const MsExpr *cond, bool truth);
bool body_block_exits(const Body *body, MsStmts stmts);
void body_note_narrowing(Body *body, const MsExpr *expr, MsTy read);
bool body_use_is_narrowed(const Body *body, const MsExpr *expr);

/* ---- calls.c / call_target.c / call_report.c ---- */
typedef struct Target {
  MsRef ref;
  MsTy sig, nominal;
  MsTyList vars, explicit_args, outer_vars, outer_args;
  const MsParams *ast, *names;
  const MsExpr *receiver;
  MsStrBuild name_text;
  MsSpan name;
  uint32_t ast_module;
  uint8_t receiver_flags;
  bool c_fn, constructor, builtin;
  size_t nargs, calls_mark, journal;
} Target;

typedef enum ArgState { ARG_MATCHED, ARG_EXTRA, ARG_UNKNOWN, ARG_DUPLICATE } ArgState;
typedef struct Matched { int32_t *slot; uint8_t *state; size_t count; const MsTy *bound; } Matched;
typedef struct MsInstance { MsTy ty; MsTyList args, unbound; MsString message; MsCode code; size_t conflict; } MsInstance;

MsTy body_call(Body *body, const MsExpr *expr, MsTy expected);
bool body_resolve_target(Body *body, const MsExpr *callee, MsTy expected, Target *target);
void body_target_free(Target *target);
MsTy body_call_function_type(Body *body, const MsTyParamList *params, MsTy result, bool result_ref);
void body_deny_opaque_build(Body *body, const MsExpr *call, const Target *target);
void ms_instance_free(MsInstance *instance);
MS_NODISCARD bool ms_check_instantiate(MsCheckProgram *program, MsTy callee, const MsTy *variables, size_t nvars,
                                       MsSpan name, const MsTy *explicit_args, size_t nexplicit,
                                       const MsTy *arg_tys, size_t nargs, const size_t *order, MsTy expected_result,
                                       MsInstance *out);
void ms_check_missing_message(MsCheckProgram *program, MsSpan name, const MsTy *vars, size_t count, const MsTy *bound, MsInstance *out);
MsName target_param_name(const Body *body, const Target *target, size_t index);
bool target_positional(const Body *body, const Target *target, size_t index);
void body_report_arguments(Body *body, const Target *target, const MsExpr *call, const Matched *matched);
bool body_param_omittable(const Body *body, const MsParam *param);
void body_context_append(Body *body, Context context, MsStrBuild *out);
bool body_only_callback_diagnostics(const MsCheckProgram *program, size_t before);
void body_report_own_variables(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance, size_t before);
void body_report_conflict(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance,
                          const MsTy *arg_tys, const Matched *matched, size_t before);
bool body_report_inference_failure(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance,
                                   const MsTy *written, const Matched *matched, MsTy expected,
                                   size_t diagnostics_before, MsTy *partial);
bool body_report_optional_some(Body *body, const MsExpr *call, const Target *target);
bool body_report_call_fallback(Body *body, const MsExpr *call, const Target *target);
bool body_redundant_or(Body *body, const MsExpr *expr);
void body_report_if_unwrap(Body *body, const MsStmt *stmt);

/* ---- exprs_ops.c ---- */
void body_report_decimal_literals(Body *body, const MsExpr *expr);
MsTy body_literal(Body *body, const MsExpr *expr, MsTy expected);
MsTy body_c_literal_type(Body *body, const MsExpr *expr);
MsTy body_unary(Body *body, const MsExpr *expr, MsTy expected);
MsTy body_binary(Body *body, const MsExpr *expr, MsTy expected);
/* exprs_simd.c: the operators of Simd, as the methods they stand for (NULL when an operator has none). */
MsTy body_simd_binary(Body *body, const MsExpr *expr, MsTy left, MsTy right);
MsTy body_simd_unary(Body *body, const MsExpr *expr, MsTy value);

void body_check_constant_index(Body *body, const MsExpr *expr, const MsExpr *list, const MsExpr *index);
MsTy body_subscript(Body *body, const MsExpr *index);

/* ---- externs.c ---- */
static inline bool body_is_raw_ptr(const MsTyTable *types, MsTy ty) {
  return (ms_ty_is(types, ty, MS_BUILTIN_Ptr) || ms_ty_is(types, ty, MS_BUILTIN_ConstPtr)) &&
         ms_ty_arg_count(types, ty) == 1;
}
void body_check_extern(Body *body, const MsDecl *decl, MsTy fn_ty);
void body_extend_variadic(Body *body, const MsExpr *call, Target *target);
void body_check_ptr_access(Body *body, const MsExpr *callee, MsTy receiver);
bool body_is_c_call(const Body *body, MsRef ref, bool c_fn);
const MsExpr *body_c_ptr_arg_root(const Body *body, MsRef ref, const MsExpr *expr, bool c_fn);
void body_check_c_call(Body *body, const MsExpr *expr, MsRef ref, MsTy result, const MsTy *arg_tys, size_t arg_count,
                       const MsTy *type_args, size_t type_arg_count);
bool body_is_c_function(const Body *body, const MsSymbol *symbol);
void body_report_c_value(Body *body, MsPos pos, MsSpan name);
void body_check_c_construct(Body *body, MsPos pos, MsTy ty);
void body_check_c_signature(Body *body, MsPos pos, const char *name, MsTy fn_ty);
bool body_is_c_struct(const Body *body, MsTy ty);
void body_check_c_struct(Body *body, const MsDecl *decl, const MsSymbol *symbol);
bool body_c_array_info(const Body *body, MsTy ty, uint32_t *len, MsTy *elem);
bool body_is_c_memory(const Body *body, MsTy ty);
MsTy body_c_array_list_literal(Body *body, const MsExpr *expr, MsTy expected);
bool body_c_array_call(Body *body, const MsExpr *call, MsTy *result);
bool body_array_fill(Body *body, const MsExpr *call, MsTy *result);

#endif
