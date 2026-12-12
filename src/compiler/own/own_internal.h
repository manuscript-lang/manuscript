/* compiler/own/own_internal.h: package-internal declarations for ownership passes. */
#ifndef MS_COMPILER_OWN_OWN_INTERNAL_H
#define MS_COMPILER_OWN_OWN_INTERNAL_H

#include "base/arena.h"
#include "base/intern.h"
#include "base/list.h"
#include "base/map.h"
#include "base/strbuild.h"
#include "compiler/check/facts.h"
#include "compiler/check/methods.h"
#include "compiler/check/program.h"
#include "compiler/own/own.h"
#include "compiler/syntax/ast.h"
#include "compiler/syntax/walk.h"

/* ---- value classes ---- */

typedef enum MsClass { MS_CLASS_COPY, MS_CLASS_MOVE } MsClass;

MS_LIST_DEFINE(MsClassMemo, ms_class_memo, uint8_t)
MS_LIST_DEFINE(MsExprPtrList, ms_expr_ptr_list, const MsExpr *)

typedef struct MsClassifier {
  MsCheckProgram *program;
  MsClassMemo memo; /* owned: by type; 0 unknown, 1 + class, MS_CLASS_ACTIVE while computing */
  uint32_t depth;   /* nesting of class computations in progress */
  uint32_t cuts;    /* recursion cuts so far */
} MsClassifier;

MsClassifier ms_class_new(MsCheckProgram *program);
void ms_class_free(MsClassifier *classifier);
MsClass ms_class_of(MsClassifier *classifier, MsTy ty);
void ms_own_report_plain_borrows(MsCheckProgram *program, MsClassifier *classes, uint32_t module);
bool ms_class_owns_memory(const MsFacts *facts, MsClassifier *classifier, const MsExpr *expr);
bool ms_class_holds_memory(MsClassifier *classifier, MsTy ty);

/* No node: node ids start at 0, so the sentinel is the largest id. */
#define MS_NO_NODE ((MsNode)UINT32_MAX)

/* ---- bindings & shared ownership helpers ---- */

MS_LIST_DEFINE(MsBindIdList, ms_bind_id_list, uint32_t)

static inline bool ms_bind_id_list_contains(const MsBindIdList *list, uint32_t binding) {
  for (size_t index = 0; index < list->len; index++) {
    if (list->ptr[index] == binding) {
      return true;
    }
  }
  return false;
}

static inline bool ms_bind_of(const MsFacts *facts, MsNode node, uint32_t *binding) {
  const MsRef *ref = ms_facts_ref(facts, node);
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM)) return false;
  *binding = ref->decl.node;
  return true;
}
bool ms_bind_is_constructor(const MsFacts *facts, const MsExpr *call);
MsBindIdList ms_bind_captures(const MsFacts *facts, const MsExpr *lambda);

static inline bool ms_own_is_try(const MsExpr *e) { return e != NULL && e->kind == MS_E_UNARY && e->op == MS_U_TRY; }
static inline const MsExpr *ms_own_strip_try(const MsExpr *e) {
  while (ms_own_is_try(e)) e = e->u.bin.left;
  return e;
}
static inline bool ms_own_is_name(const MsExpr *e) { return e != NULL && e->kind == MS_E_NAME; }
static inline bool ms_own_type_named(const MsCheckProgram *p, const MsTypeRef *t, const char *s) {
  return t != NULL && t->kind == MS_TYPE_NAMED && ms_span_is_text(ms_names_span(p->names, t->name), s);
}
static inline bool ms_own_is_local(const MsFacts *f, MsNode n, uint32_t *out) {
  const MsRef *r = ms_facts_ref(f, n);
  if (r == NULL || r->kind != MS_REF_LOCAL) return false;
  if (out != NULL) *out = r->local;
  return true;
}
static inline bool ms_own_is_param(const MsFacts *f, MsNode n, uint32_t *out) {
  const MsRef *r = ms_facts_ref(f, n);
  if (r == NULL || r->kind != MS_REF_PARAM) return false;
  if (out != NULL) *out = r->local;
  return true;
}
static inline bool ms_own_is_last(const MsFacts *f, const MsExpr *e) {
  return ms_own_is_name(e) && f->last != NULL && e->id < f->node_count && f->last[e->id] != 0;
}
static inline bool ms_own_bit(uint64_t mask, uint32_t idx) { return idx < 64 && ((mask >> idx) & UINT64_C(1)) != 0; }
static inline bool ms_own_is_fn_or_method(MsRefKind k) { return k == MS_REF_FUNCTION || k == MS_REF_METHOD; }
static inline bool ms_own_is_value_ref(MsRefKind k) {
  return ms_own_is_fn_or_method(k) || k == MS_REF_NATIVE || k == MS_REF_OPERATION || k == MS_REF_TYPE;
}
static inline bool ms_own_fn_returns_ref(const MsTyTable *t, MsTy ty) {
  return ty != MS_TY_NONE && ms_ty_kind(t, ty) == MS_TY_FUNCTION && ms_ty_result_ref(t, ty);
}
static inline bool ms_own_look_arg(const MsCheckProgram *p, const MsCall *c, uint32_t i) {
  return ms_own_look_field(p, c, i) || ms_own_look_carrier(p, c, i);
}
static inline const MsExpr *ms_own_call_receiver(const MsExpr *call) {
  return call != NULL && call->kind == MS_E_CALL && call->u.call.callee->kind == MS_E_MEMBER
             ? call->u.call.callee->u.member.left
             : NULL;
}
static inline bool ms_own_is_move_ty(MsClassifier *c, MsTy ty) { return ty != MS_TY_NONE && ms_class_of(c, ty) != MS_CLASS_COPY; }
static inline bool ms_own_is_copy_expr(MsClassifier *c, const MsFacts *f, const MsExpr *e) {
  return !ms_own_is_move_ty(c, ms_facts_type(f, e->id));
}
static inline const MsExpr *ms_own_unwrap_callable(const MsExpr *expr) {
  return expr != NULL && expr->kind == MS_E_APPLY ? expr->u.apply.left : expr;
}
bool ms_own_is_method_value(const MsFacts *facts, const MsExpr *expr);
bool ms_own_method_mutates(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr, bool include_consuming);
static inline bool ms_own_consuming_method(const MsCheckProgram *program, const MsRef *callee) {
  const MsMethodEntry *entry = callee->kind == MS_REF_METHOD ? ms_check_method_at(program, callee->decl.module, callee->decl.node) : NULL;
  return entry != NULL && entry->source->consuming;
}
bool ms_own_fresh_value(const MsFacts *facts, const MsExpr *value);
void ms_own_expr_text(MsStrBuild *out, const MsNames *names, const MsExpr *expr);
void ms_own_appendf_(const MsCheckProgram *program, MsStrBuild *out, const char *fmt, ...);
#define ms_own_appendf(program, out, ...) ms_own_appendf_((program), (out), MS_FMT_ARGS(__VA_ARGS__))
void ms_own_reportf_(MsCheckProgram *program, uint32_t module, MsPos pos, MsCode code, const char *fmt, ...);
#define ms_own_reportf(program, module, pos, code, ...) ms_own_reportf_((program), (module), (pos), (code), MS_FMT_ARGS(__VA_ARGS__))

static inline const MsExpr *ms_own_member_root(const MsExpr *expr) {
  while (expr != NULL && expr->kind == MS_E_MEMBER) expr = expr->u.member.left;
  return expr;
}
const MsExpr *ms_own_place_root(const MsExpr *expr, bool *indexed);
const MsExpr *ms_own_call_arg_expr(const MsExpr *call, const MsCallArg *arg, bool *is_receiver);
const MsCallArg *ms_own_call_arg_for(const MsCall *fact, const MsExpr *value, uint32_t *index);
uint64_t ms_own_moving_mask(const MsFacts *facts, MsParams params, bool consuming);

enum { MS_OWN_CALL_TESTS = 1u << 0, MS_OWN_CALL_DEFERRED = 1u << 1 };

typedef struct MsOwnCallable {
  const MsDecl *decl;     /* owning declaration (fn, test, or impl) */
  const MsFunc *func;     /* NULL for MS_D_TEST */
  const MsMethod *method; /* non-NULL only for MS_D_IMPL methods */
  MsNode node;
  MsParams params;
  MsStmts body;
  bool consuming;
} MsOwnCallable;

typedef void (*MsOwnCallableFn)(void *ctx, const MsOwnCallable *callable);
bool ms_own_decl_callables(const MsDecl *decl, unsigned flags, MsOwnCallableFn fn, void *ctx);
void ms_own_module_callables(const MsModule *tree, unsigned flags, MsOwnCallableFn fn, void *ctx);

/* ---- places & shared ownership helpers ---- */

typedef enum MsOwnStepKind { MS_STEP_FIELD, MS_STEP_ELEMENT, MS_STEP_INDEX } MsOwnStepKind;
typedef struct MsOwnStep { MsOwnStepKind kind; MsName name; uint64_t index; } MsOwnStep;
typedef struct MsOwnPlace {
  uint32_t root;
  MsOwnStep steps[32];
  uint8_t count;
  bool overflow;
} MsOwnPlace;

bool ms_own_place_of(const MsFacts *facts, const MsNames *names, const MsExpr *expr, bool track_indices, MsOwnPlace *out);
bool ms_own_places_overlap(const MsOwnPlace *a, const MsOwnPlace *b);
/* `p` when `value` is `p.read()` of a C struct through a named `Ptr` or `ConstPtr`: the binding borrows C memory. */
const MsExpr *ms_own_c_read_pointer(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *value);
/* Whether `value` names a place (a name, field, element, or a call returning a part's address) rather than building a
 * new value that may hold borrows (`text.split(",")`). */
bool ms_own_names_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *value);
static inline MsSpan ms_own_place_text(MsSpan source, const MsExpr *expr) {
  const MsPos start = ms_expr_start(expr);
  return (MsSpan){source.ptr + start.offset, expr->end.offset - start.offset};
}
static inline bool ms_own_is_optional_or(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *value) {
  return value->kind == MS_E_BINARY && value->op == MS_B_OR &&
         ms_ty_is(&program->types, ms_facts_type(facts, value->u.bin.left->id), MS_BUILTIN_Nullable) &&
         !ms_ty_is(&program->types, ms_facts_type(facts, value->u.bin.right->id), MS_BUILTIN_Never);
}
bool ms_own_takes_payload(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call);
void ms_own_note_if_var(MsCheckProgram *program, uint32_t module, MsPos pos, const MsExpr *cond);
const MsMethodEntry *ms_own_close_method(MsCheckProgram *program, MsTy ty, MsName close_name);
bool ms_own_writes_name(const MsTypeRef *t, MsName name);

/* ---- backward liveness ---- */

typedef struct MsUseLive { MsNode next; bool last, stored; } MsUseLive;
MS_MAP_DEFINE(MsLiveMap, ms_live_map, uint64_t, MsUseLive, ms_hash_u64_key, ms_equal_u64_key)
typedef struct MsLiveness { MsLiveMap uses; } MsLiveness;
static inline uint64_t ms_live_key(MsNode node, uint32_t binding) { return ((uint64_t)node << 32) | binding; }
typedef struct MsLiveQuery { MsNode at; uint32_t binding; bool live_after; } MsLiveQuery;

MsLiveness ms_live_compute(const MsFacts *facts, const MsNames *names, MsStmts body);
void ms_live_compute_queries(const MsFacts *facts, const MsNames *names, MsStmts body, MsLiveQuery *queries, size_t query_count);
void ms_liveness_free(MsLiveness *liveness);

/* ---- one run of the ownership check, module by module ---- */

/* A module's ownership is decided from its own checked bodies and the signatures of what it calls, so modules run in
 * any order. `ms_own_end` reports what they found. */
typedef struct MsOwnRun MsOwnRun;
MsOwnRun *ms_own_begin(MsCheckProgram *program);
void ms_own_module(MsOwnRun *run, uint32_t module);
void ms_own_end(MsOwnRun *run);

/* ---- ownership subpasses ---- */

/* Inference returns the nodes its skip tests read; the report, which runs the same tests, takes and frees them. */
typedef struct MsUsesSkips MsUsesSkips;
MsUsesSkips *ms_own_uses_infer(MsCheckProgram *program, MsClassifier *classes, uint32_t module);
void ms_own_uses_taken(MsCheckProgram *program, uint32_t module);
void ms_own_uses_report(MsCheckProgram *program, MsClassifier *classes, uint32_t module, MsUsesSkips *skips);
void ms_own_escapes(MsCheckProgram *program, uint32_t module);
/* The declared result borrows of every module, from signatures alone; returns the written types the mixed check reads. */
MsTy **ms_own_declared_borrows(MsCheckProgram *program);
void ms_own_declared_free(MsCheckProgram *program, MsTy **written);
void ms_own_result_mixed(MsCheckProgram *program, MsClassifier *classes, MsTy **written, uint32_t module);
void ms_own_changes(MsCheckProgram *program, uint32_t module);
void ms_own_held_changes(MsCheckProgram *program, uint32_t module);
void ms_own_borrows(MsCheckProgram *program, MsClassifier *classes, uint32_t module);
void ms_own_overlaps(MsCheckProgram *program, MsClassifier *classes, uint32_t module);
void ms_own_look_stores(MsCheckProgram *program, uint32_t module);
const MsExpr *ms_own_through_stored_borrow(const MsFacts *facts, const MsExpr *place, bool whole);
/* Does one loop in `body` hold both source offsets, `from` before `to`? */
bool ms_own_loop_holds(MsStmts body, uint32_t from, uint32_t to);
void ms_own_closers(MsCheckProgram *program, MsClassifier *classes, uint32_t module);
void ms_own_moves(MsCheckProgram *program, MsClassifier *classes, uint32_t module);
void ms_own_relays(MsCheckProgram *program, MsClassifier *classes, uint32_t module);
void ms_own_unused(MsCheckProgram *program, uint32_t module);

#endif
