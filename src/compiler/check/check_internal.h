/* compiler/check/check_internal.h: package-internal declarations for checker passes and body checking. */
#ifndef MS_COMPILER_CHECK_CHECK_INTERNAL_H
#define MS_COMPILER_CHECK_CHECK_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "base/arena.h"
#include "base/cache.h"
#include "base/intern.h"
#include "base/map.h"
#include "base/safe.h"
#include "base/sha256.h"
#include "base/strbuild.h"
#include "base/string.h"
#include "compiler/check/facts.h"
#include "compiler/check/methods.h"
#include "compiler/check/program.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/ast.h"

MsTy ms_ty_function(MsTyTable *table, MsNames *names, const MsTyParam *params, uint32_t param_count, MsTy result, bool result_ref);

static inline MsSpan ms_check_span(const MsCheckProgram *p, MsName n) { return ms_names_span(p->names, n); }
static inline bool ms_check_name_is(const MsCheckProgram *p, MsName n, const char *lit) { return ms_span_is_text(ms_names_span(p->names, n), lit); }
static inline MsName ms_check_intern(MsCheckProgram *p, const char *lit) { return ms_names_intern(p->names, ms_span_of_text(lit)); }
static inline MsPos ms_pos_advance(MsPos pos, size_t bytes) {
  return (MsPos){pos.offset + (uint32_t)bytes, pos.line, pos.column + (uint32_t)bytes};
}

static inline size_t ms_method_key_lower_bound(const MsMethodKeyList *keys, uint64_t key) {
  size_t low = 0, high = keys->len;
  while (low < high) {
    const size_t mid = low + (high - low) / 2;
    if (keys->ptr[mid].key < key) low = mid + 1;
    else high = mid;
  }
  return low;
}

static inline const MsDef *ms_check_contract_def(const MsCheckProgram *program, MsTy contract) {
  const MsTyRow *row = ms_ty_row(&program->types, contract);
  return row->kind == MS_TY_CONTRACT && row->def != 0 ? ms_defs_get(&program->defs, row->def) : NULL;
}

/* ---- implements.c / declare.c / resolve.c / check.c / imports.c / diagnose.c ---- */
MS_NODISCARD bool ms_check_bounds_hold_with(MsCheckProgram *program, MsTy variable, MsTy arg, const MsTy *vars,
                                            const MsTy *args, size_t count, const char *alternative, MsString *why, MsCode *code);
void ms_check_report_bounds(MsCheckProgram *program, uint32_t module, MsPos pos, const MsTy *vars, const MsTy *args,
                            size_t count);
MsPos ms_check_import_point(MsSpan source);
MsCode ms_check_unsatisfied_message(MsCheckProgram *program, MsTy ty, MsTy bound, const char *alternative, MsStrBuild *out);
void ms_check_constants(MsCheckProgram *program, uint32_t module);
void ms_check_exports(MsCheckProgram *program, uint32_t module);
const char *ms_symbol_description(uint32_t module, const MsSymbol *symbol);

MS_LIST_DEFINE(MsNameList, ms_name_list, MsName)

typedef struct Resolver {
  MsCheckProgram *program;
  uint32_t module;
  bool report, allow_type_set, allow_c_array, stored;
  uint32_t arg_depth;
  MsNameList names;
  MsTyList types;
  MsTy self;
} Resolver;

void resolver_init(Resolver *resolver, MsCheckProgram *program, uint32_t module);
void resolver_free(Resolver *resolver);
void resolver_enter_symbol(Resolver *resolver, const MsSymbol *symbol);
MsTy resolver_type(Resolver *resolver, const MsTypeRef *type);
MsTy resolver_function(Resolver *resolver, MsParams params, const MsTypeRef *result);
MsSymbolId resolver_prelude_symbol(const MsCheckProgram *program, MsName name);
MsTy resolver_apply(MsCheckProgram *program, MsTy base, const MsTy *args, size_t count);
void ms_check_flush_pending_bounds(MsCheckProgram *program);

const MsModule *ms_check_clone_for_deferral(MsCheckProgram *program, const MsModule *tree);
void ms_check_lazy_std_free(MsCheckProgram *program);
void ms_check_fallthrough_stmts(MsCheckProgram *program, uint32_t module, MsStmts stmts, MsPos pos, MsTy result);
bool ms_std_exporter(MsCheckProgram *program, MsSpan name, bool types_only, MsStrBuild *out);
bool ms_suggest_closest(MsSpan name, const MsSpanList *candidates, MsSpan *best);
bool ms_suggest_did_you_mean(MsStrBuild *out, MsSpan name, const MsSpanList *candidates);
void ms_suggest_list(MsStrBuild *out, const MsSpanList *names, size_t limit);

/* ---- body checking state (formerly body.h) ---- */

typedef struct MsLocal {
  MsName name;
  MsTy ty, narrowed;
  MsRefKind kind;
  uint32_t id, fn_module, depth, shadowed;
  bool is_var, written_fn, rejected;
  const MsParams *fn_params, *fn_names;
  MsNode site;
  MsPos decl;
} MsLocal;

MS_LIST_DEFINE(MsLocalList, ms_local_list, MsLocal)
MS_LIST_DEFINE(MsNodeJournal, ms_node_journal, MsNode)
typedef struct MsPendingTry { MsPos pos; MsTy operand; bool is_for_stream; } MsPendingTry;
MS_LIST_DEFINE(MsPendingTryList, ms_pending_try_list, MsPendingTry)
typedef struct BodyNarrow { size_t local; MsTy previous; } BodyNarrow;
MS_LIST_DEFINE(BodyNarrowList, body_narrow_list, BodyNarrow)
typedef struct BodyTypeRefine { MsTy var; MsTy refined; MsTy added_bound; } BodyTypeRefine;
MS_LIST_DEFINE(BodyTypeRefineList, body_type_refine_list, BodyTypeRefine)

typedef struct Body {
  MsCheckProgram *program;
  uint32_t module, next_local, depth, uninferred;
  MsFacts *facts;
  Resolver resolver;
  MsLocalList locals;
  BodyNarrowList narrowed;
  BodyTypeRefineList type_refines;
  MsNameIndex local_latest;
  MsTy result, self_ty, hint, fixture_ty, returned;
  MsSpan source;
  bool quiet, defer_uninferred, saw_return, c_call_arg, settling;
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
void body_report_if_unwrap(Body *body, const MsStmt *stmt);

/* ---- exprs.c ---- */
MsTy body_expr(Body *body, const MsExpr *expr, MsTy expected);
const MsSymbol *body_find_symbol(const Body *body, MsName name);
bool body_find_namespace_member(Body *body, const MsExpr *ns_expr, MsName member, MsPos pos, bool report, const MsSymbol **out);
const MsDef *body_def(const Body *body, MsTy ty);
bool body_field(Body *body, MsTy receiver, MsName name, MsTy *ty, uint32_t *index);
const MsTyCase *body_case_of(Body *body, MsTy owner, MsName name, uint32_t *index);
void body_report_unknown_binding(Body *body, MsPos pos, MsName name, bool allow_special);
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
typedef struct Context { const char *text; const struct Target *target; size_t index; MsName name; bool entry; } Context;
#define CONTEXT_TEXT(literal) ((Context){.text = (literal)})
bool body_is_none_type(const Body *body, MsTy ty);
void body_report_uninferred_none(Body *body, MsPos pos);
void body_report_empty_literal(Body *body, const MsExpr *expr);
MsTy body_expect(Body *body, const MsExpr *expr, MsTy expected, Context context);
MsTy body_expect_var(Body *body, const MsExpr *expr, MsTy expected, Context context);
void body_check_assignable(Body *body, const MsExpr *expr, MsTy actual, MsTy expected, Context context);
void body_check_var_assignable(Body *body, const MsExpr *expr, MsTy actual, MsTy expected, Context context);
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
bool body_is_opaque_here(const Body *body, MsTy ty);
bool body_opaque_deniedf(Body *body, MsPos pos, MsTy ty, MsCode code, const char *fmt, ...);
size_t body_narrow_mark(const Body *body);
void body_narrow_reset(Body *body, size_t mark);
void body_narrow(Body *body, const MsExpr *cond, bool truth);
bool body_block_exits(const Body *body, MsStmts stmts);
void body_note_narrowing(Body *body, const MsExpr *expr, MsTy read);
bool body_use_is_narrowed(const Body *body, const MsExpr *expr);

/* ---- calls.c / call_report.c ---- */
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
bool body_mentions_vars(const MsTyTable *types, MsTy ty, const MsTyList *vars);
void body_deny_opaque_build(Body *body, const MsExpr *call, const Target *target);
void ms_instance_free(MsInstance *instance);
void ms_check_missing_message(MsCheckProgram *program, MsSpan name, const MsTy *vars, size_t count, const MsTy *bound, MsInstance *out);
bool body_report_callback_arity(Body *body, const Target *target, const MsExpr *value, MsTy param, MsTy actual);
bool body_report_shape_mismatch(Body *body, const Target *target, const MsExpr *value, MsTy param, MsTy actual);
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
                                   const MsTy *written, const Matched *matched, MsTy expected, size_t diagnostics_before, MsTy *partial);
bool body_report_optional_some(Body *body, const MsExpr *call, const Target *target);
bool body_report_call_fallback(Body *body, const MsExpr *call, const Target *target);

/* ---- exprs_ops.c ---- */
void body_report_decimal_literals(Body *body, const MsExpr *expr);
MsTy body_literal(Body *body, const MsExpr *expr, MsTy expected);
MsTy body_c_literal_type(Body *body, const MsExpr *expr);
MsTy body_unary(Body *body, const MsExpr *expr, MsTy expected);
MsTy body_binary(Body *body, const MsExpr *expr, MsTy expected);
void body_check_constant_index(Body *body, const MsExpr *expr, const MsExpr *list, const MsExpr *index);
MsTy body_subscript(Body *body, const MsExpr *index);
bool body_redundant_or(Body *body, const MsExpr *expr);

/* ---- externs.c ---- */
#define body_reportf(b, pos, code, ...) ms_check_reportf((b)->program, (b)->module, (pos), (code), __VA_ARGS__)
static inline MsTy body_quiet_expr(Body *body, const MsExpr *expr, MsTy expected) {
  const bool saved = body->quiet; body->quiet = true;
  const MsTy ty = body_expr(body, expr, expected);
  body->quiet = saved; return ty;
}
static inline bool body_is_raw_ptr(const MsTyTable *types, MsTy ty) {
  return (ms_ty_is(types, ty, MS_BUILTIN_Ptr) || ms_ty_is(types, ty, MS_BUILTIN_ConstPtr)) && ms_ty_arg_count(types, ty) == 1;
}
static inline bool body_c_array_info(const Body *body, MsTy ty, uint32_t *len, MsTy *elem) {
  return ms_ty_array(&body->program->types, ty, len, elem);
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
bool body_is_c_memory(const Body *body, MsTy ty);
MsTy body_c_array_list_literal(Body *body, const MsExpr *expr, MsTy expected);
bool body_c_array_call(Body *body, const MsExpr *call, MsTy *result);
bool body_array_fill(Body *body, const MsExpr *call, MsTy *result);

/* ---- meta.c ---- */
bool ms_ty_is_meta_non_escapable(const MsTyTable *t, MsTy ty);
bool ms_ty_contains_meta_non_escapable(const MsTyTable *t, MsTy ty);
void body_push_type_refine(Body *body, MsTy var, MsTy refined);
void body_push_bound_refine(Body *body, MsTy var, MsTy bound);
void body_pop_type_refine(Body *body);
MsTy body_apply_refine(Body *body, MsTy ty);
bool body_meta_is_typeinfo_match(const Body *body, MsTy scrutinee);
bool body_meta_field_is_type_arg(const Body *body, const MsTyCase *kase, uint32_t at);
MsTy body_meta_bind_type_arg(Body *body, MsTy scrutinee, const MsTyCase *kase, uint32_t at, MsArmBinding ab);
void body_meta_refine_arm(Body *body, MsTy scrutinee, const MsTyCase *kase, const MsTy *type_args, uint32_t ntype_args);
void body_narrow_meta_cond(Body *body, const MsExpr *cond, bool truth);
MsTy body_meta_for_enter(Body *body, const MsStmt *stmt, MsTy iterable);
void body_check_meta_construct(Body *body, MsPos pos, MsTy ty);
void body_check_meta_call(Body *body, const MsExpr *call, const Target *tgt, const MsTy *bound, size_t nvars);
void body_check_meta_escape_decl(Body *body, const MsDecl *decl);
void body_check_meta_escape_method(Body *body, const MsMethod *method);
void ms_check_meta_container_at(MsCheckProgram *program, uint32_t module, MsPos pos, MsTy ty);
void body_check_meta_container(Body *body, MsPos pos, MsTy ty);

#endif
