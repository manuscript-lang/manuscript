/* compiler/own/own_internal.h: package-internal declarations for ownership passes. */
#ifndef MS_COMPILER_OWN_OWN_INTERNAL_H
#define MS_COMPILER_OWN_OWN_INTERNAL_H

#include "base/arena.h"
#include "base/intern.h"
#include "base/list.h"
#include "base/map.h"
#include "base/strbuild.h"
#include "compiler/check/facts.h"
#include "compiler/check/program.h"
#include "compiler/own/own.h"
#include "compiler/syntax/ast.h"
#include "compiler/syntax/walk.h"

/* ---- value classes ---- */

typedef enum MsClass { MS_CLASS_COPY, MS_CLASS_MOVE } MsClass;

MS_LIST_DEFINE(MsClassMemo, ms_class_memo, uint8_t)

typedef struct MsClassifier {
  MsCheckProgram *program;
  MsClassMemo memo; /* owned: by type; 0 unknown, 1 + class, MS_CLASS_ACTIVE while computing */
  uint32_t depth;   /* nesting of class computations in progress */
  uint32_t cuts;    /* recursion cuts so far */
} MsClassifier;

MsClassifier ms_class_new(MsCheckProgram *program);
void ms_class_free(MsClassifier *classifier);
MsClass ms_class_of(MsClassifier *classifier, MsTy ty);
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

bool ms_bind_of(const MsFacts *facts, MsNode node, uint32_t *binding);
bool ms_bind_is_constructor(const MsFacts *facts, const MsExpr *call);
MsBindIdList ms_bind_captures(const MsFacts *facts, const MsExpr *lambda);

const MsExpr *ms_own_unwrap_callable(const MsExpr *expr);
bool ms_own_is_method_value(const MsFacts *facts, const MsExpr *expr);
bool ms_own_method_mutates(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr, bool include_consuming);

bool ms_own_fresh_value(const MsFacts *facts, const MsExpr *value);

void ms_own_expr_text(MsStrBuild *out, const MsNames *names, const MsExpr *expr);
void ms_own_appendf(const MsCheckProgram *program, MsStrBuild *out, const char *fmt, ...);
void ms_own_reportf(MsCheckProgram *program, uint32_t module, MsPos pos, const char *fmt, ...);

const MsExpr *ms_own_member_root(const MsExpr *expr);
const MsExpr *ms_own_place_root(const MsExpr *expr, bool *indexed);
const MsExpr *ms_own_call_arg_expr(const MsExpr *call, const MsCallArg *arg, bool *is_receiver);
const MsCallArg *ms_own_call_arg_for(const MsCall *fact, const MsExpr *value, uint32_t *index);
uint64_t ms_own_moving_mask(const MsFacts *facts, MsParams params, bool consuming);

enum {
  MS_OWN_CALL_TESTS = 1u << 0,
  MS_OWN_CALL_DEFERRED = 1u << 1,
};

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

/* ---- borrows & internal state ---- */

void ms_own_borrows(MsCheckProgram *program, MsClassifier *classes);

typedef struct Borrow {
  uint32_t binding; /* the borrowing binding */
  MsName name;
  MsPos at;       /* where it is bound */
  uint32_t after; /* the offset its initializer ends at */
  bool mutable_;
  bool alias;        /* bound from a bare name the binding takes (`b := s`, `s` not read again) */
  bool loop;         /* the variable of a `for`: the loop keeps the source frozen for its whole body */
  bool captured;     /* a closure or promise reads it through a capture */
  bool method_value; /* a method read as a value (`f := xs.any`): keeps its receiver until last called */
  uint32_t root;     /* the binding it borrows from */
  const MsExpr *place; /* the part of it that is borrowed */
  uint32_t parts;    /* bit i: the view covers storage of type argument i of its receiver; 0 for all */
} Borrow;

typedef struct Change {
  uint32_t root;
  MsPos pos;
  uint32_t end;
  MsNode node;
  bool moved;
  bool assign;
  MsPos at;
  const MsExpr *place;
  const MsExpr *lambda;
  uint32_t via_binding;
  MsNode via_node;
  bool value_write;
} Change;

typedef struct ViewVar {
  uint32_t binding;
} ViewVar;

typedef struct Source {
  uint32_t root;
  const MsExpr *place;
  const MsExpr *call;
  uint32_t parts;
} Source;

typedef struct Keep {
  const MsExpr *kept;
  Source source;
  bool returned;
} Keep;

typedef struct Local {
  uint32_t binding;
  const MsExpr *lambda;
} Local;

MS_LIST_DEFINE(LambdaList, lambda_list, const MsExpr *)
MS_LIST_DEFINE(SourceList, source_list, Source)
MS_LIST_DEFINE(KeepList, keep_list, Keep)
MS_LIST_DEFINE(BorrowList, borrow_list, Borrow)
MS_LIST_DEFINE(ChangeList, change_list, Change)
MS_LIST_DEFINE(ViewVarList, view_var_list, ViewVar)
MS_LIST_DEFINE(LocalList, local_list, Local)

typedef struct Borrows {
  MsCheckProgram *program;
  MsClassifier *classes;
  uint32_t module;
  MsFacts *facts;
  MsSpan source;
  BorrowList borrows;
  ChangeList changes;
  ViewVarList view_vars;
  LocalList closures;
  LambdaList kept;
  KeepList keeps;
  SourceList extra;
  bool ref_result;
  uint32_t lambdas;
  const MsExpr *outer;
} Borrows;

bool ms_borrows_describe_returned(Borrows *pass, const MsExpr *value, MsStrBuild *text);
bool ms_borrows_lends_collection(const Borrows *pass, const MsExpr *call);
void ms_borrows_note_if_var(Borrows *pass, const MsStmt *stmt);
void ms_borrows_judge(Borrows *pass, MsStmts body);

/* ---- backward liveness ---- */

typedef struct MsUseLive {
  MsNode next;
  bool last;
  bool stored;
} MsUseLive;

MS_MAP_DEFINE(MsLiveMap, ms_live_map, uint64_t, MsUseLive, ms_hash_u64_key, ms_equal_u64_key)

typedef struct MsLiveness {
  MsLiveMap uses;
} MsLiveness;

static inline uint64_t ms_live_key(MsNode node, uint32_t binding) {
  return ((uint64_t)node << 32) | binding;
}

typedef struct MsLiveQuery {
  MsNode at;
  uint32_t binding;
  bool live_after;
} MsLiveQuery;

MsLiveness ms_live_compute(const MsFacts *facts, const MsNames *names, MsArena *arena, MsStmts body);
void ms_live_compute_queries(const MsFacts *facts, const MsNames *names, MsStmts body, MsLiveQuery *queries,
                             size_t query_count);
void ms_liveness_free(MsLiveness *liveness);

/* ---- ownership subpasses ---- */

void ms_own_changes(MsCheckProgram *program);
void ms_own_escapes(MsCheckProgram *program);
void ms_own_look_stores(MsCheckProgram *program);
void ms_own_overlaps(MsCheckProgram *program, MsClassifier *classes);
void ms_own_relays(MsCheckProgram *program, MsClassifier *classes);
void ms_own_module_error_holds(const MsCheckProgram *program, uint32_t module, uint8_t *out_bits, uint32_t node_count);
void ms_own_unused(MsCheckProgram *program);
void ms_own_closers(MsCheckProgram *program, MsClassifier *classes);
void ms_own_moves(MsCheckProgram *program, MsClassifier *classes);
void ms_own_result_borrows(MsCheckProgram *program);
void ms_own_mixed_returns(MsCheckProgram *program, MsClassifier *classes);
bool ms_own_taken(MsCheckProgram *program);
void ms_own_taken_report(MsCheckProgram *program);

typedef struct MsUsesSeen MsUsesSeen;
void ms_own_uses(MsCheckProgram *program, MsClassifier *classes, MsUsesSeen **seen);
void ms_own_uses_seen_free(MsUsesSeen *seen);
void ms_own_uses_report(MsCheckProgram *program, MsClassifier *classes);
bool ms_own_consuming_method(const MsCheckProgram *program, const MsRef *callee);

#endif
