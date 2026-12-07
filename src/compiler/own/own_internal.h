/* compiler/own/own_internal.h: package-internal declarations for ownership passes. */
#ifndef MS_COMPILER_OWN_OWN_INTERNAL_H
#define MS_COMPILER_OWN_OWN_INTERNAL_H

#include "base/list.h"
#include "compiler/check/facts.h"
#include "base/arena.h"
#include "compiler/syntax/ast.h"
#include "compiler/check/program.h"
#include "compiler/own/class.h"
#include "base/strbuild.h"
#include "compiler/own/result_borrows.h"
#include "compiler/syntax/walk.h"
#include "base/map.h"
#include "base/intern.h"

/* ---- live_set.h ---- */
/* compiler/own/live_set.h: the set of places live after a point of a function body.
 *
 * Each entry is a place (a binding and a path of field names) with the earliest later use of it. Entries
 * sit in one array sorted by binding, so a query or a kill touches only the entries of one binding and a
 * copy at a branch is one allocation. A store to a place is recorded with the marker step
 * MS_LIVE_STORE as the last step of its path; a "stored again" mark for a binding uses the binding's key
 * with MS_LIVE_STORED_BIT set.
 *
 * Ownership: the set owns its array; paths are borrowed from the arena that built them. */


/* No node: node ids start at 0, so the sentinel is the largest id. */
#define MS_NO_NODE ((MsNode)UINT32_MAX)
#define MS_LIVE_STORE ((MsName)UINT32_MAX)
#define MS_LIVE_STORED_BIT (UINT64_C(1) << 32)

typedef struct MsLivePath {
  const MsName *names;
  uint32_t len;
} MsLivePath;

typedef struct MsLiveEntry {
  uint64_t key; /* the binding id, or the id with MS_LIVE_STORED_BIT */
  MsLivePath path;
  MsNode node;
} MsLiveEntry;

MS_LIST_DEFINE(MsLiveSet, ms_live_set, MsLiveEntry)

MsLiveSet ms_live_clone(const MsLiveSet *set);

/* The node of the entry for exactly this place, or MS_NO_NODE. */
MsNode ms_live_get(const MsLiveSet *set, uint64_t key, MsLivePath path);

/* Records the place with `node`, replacing an earlier use of it. */
void ms_live_insert(MsLiveSet *set, uint64_t key, MsLivePath path, MsNode node);

/* Adds the entries of `from`, keeping the earlier use of a place both hold. */
void ms_live_join(MsLiveSet *into, const MsLiveSet *from);

/* Removes every entry of `key`. */
void ms_live_kill(MsLiveSet *set, uint64_t key);

/* Removes the entries of `key` whose path starts with `prefix`. */
void ms_live_remove_prefix(MsLiveSet *set, uint64_t key, MsLivePath prefix);

/* The earliest later use of `key` at a place related to `path` (one a prefix of the other), or MS_NO_NODE. A store
 * counts for the whole binding but not for a place: overwriting `b.f` does not read what an earlier move
 * took from `b.f`. */
MsNode ms_live_next_use(const MsLiveSet *set, uint64_t key, MsLivePath path);
/* Whether the set holds a store to a field of the binding `key`. */
bool ms_live_stored_later(const MsLiveSet *set, uint64_t key);

/* ---- bind.h ---- */
/* compiler/own/bind.h: bindings as the ownership pass reads them from the checker's facts.
 *
 * A binding is a local or a parameter; its id is the node id of its binding site, which is unique per module.
 * A name use, a binding site and an assignment to a name all carry a MS_REF_LOCAL or MS_REF_PARAM reference
 * whose `decl` is the binding site. */


MS_LIST_DEFINE(MsBindIdList, ms_bind_id_list, uint32_t)

/* Whether the list holds `binding`. */
static inline bool ms_bind_id_list_contains(const MsBindIdList *list, uint32_t binding) {
  for (size_t index = 0; index < list->len; index++) {
    if (list->ptr[index] == binding) {
      return true;
    }
  }
  return false;
}

/* The binding `node` names; false when it resolves to anything but a local or a parameter. */
bool ms_bind_of(const MsFacts *facts, MsNode node, uint32_t *binding);

/* A chain of member reads on a local name (`b.f.g`): the root name, its binding and the field path. False for
 * a bare name or any other expression. */
bool ms_bind_field_chain(const MsFacts *facts, MsArena *arena, const MsExpr *expr, const MsExpr **root,
                         uint32_t *binding, MsLivePath *path);

/* The bindings a lambda uses that are bound outside it, in order of first use. Owned by the caller. */
/* Whether the call builds a value: its callee is a type or an enum case, maybe with type arguments applied. */
bool ms_bind_is_constructor(const MsFacts *facts, const MsExpr *call);

MsBindIdList ms_bind_captures(const MsFacts *facts, const MsExpr *lambda);

/* ---- borrows.h ---- */
/* compiler/own/borrows.h: reports a value changed while a binding that borrows it is still used.
 *
 * A call result borrows what it was computed from unless the callee's signature says `move` before the result
 * type. A binding initialised with such a borrow keeps its source alive and unchanged until its last use: a
 * change of the source (a reassignment, or a call that takes it as `var`) before that use is rejected. Runs
 * when checking found nothing else. */


void ms_own_borrows(MsCheckProgram *program, MsClassifier *classes);

/* ---- expr_text.h ---- */
/* compiler/own/expr_text.h: how a diagnostic names an expression: a name, a field path, a call as `f(..)`, an element as
 * `xs[..]`, and `this value` for anything else. */


void ms_own_expr_text(MsStrBuild *out, const MsNames *names, const MsExpr *expr);
/* Formats a diagnostic (%s, %S, %N, %T, %u, %zu, %llu, %E, %%) and reports it under MS_CHECK_TYPE. */
void ms_own_appendf(const MsCheckProgram *program, MsStrBuild *out, const char *fmt, ...);
void ms_own_reportf(MsCheckProgram *program, uint32_t module, MsPos pos, const char *fmt, ...);

/* ---- borrows_internal.h ---- */
/* compiler/own/borrows_internal.h: the state the borrow pass shares between collecting borrows and judging them. */


typedef struct Borrow {
  uint32_t binding; /* the borrowing binding */
  MsName name;
  MsPos at; /* where it is bound */
  uint32_t after; /* the offset its initializer ends at */
  bool mutable_;
  bool alias; /* bound from a bare name the binding takes (`b := s`, `s` not read again): the source only gives way to a move */
  bool loop; /* the variable of a `for`: the loop keeps the source frozen for its whole body */
  bool captured;     /* a closure or promise reads it through a capture */
  bool method_value; /* a method read as a value (`f := xs.any`): it keeps its receiver until it is last called */
  uint32_t root; /* the binding it borrows from */
  const MsExpr *place; /* the part of it that is borrowed */
  uint32_t parts; /* bit i: the view covers the storage of type argument i of its receiver; 0 when it covers all of it */
} Borrow;

typedef struct Change {
  uint32_t root;
  MsPos pos;     /* where the changed place starts */
  uint32_t end;  /* the offset it ends at (for diagnostic source slicing) */
  MsNode node;   /* AST node where the change takes effect (call, assign stmt, or method value) */
  bool moved;    /* a whole name goes to a `move` parameter */
  bool assign;   /* a whole name is assigned: a field or element store is a change of the name */
  MsPos at;      /* where the diagnostic points: a stored field's own name, else where the place starts */
  const MsExpr *place; /* the changed place; NULL when it is the whole binding */
  const MsExpr *lambda; /* the outermost open closure that captured the root and changes it, or NULL */
  uint32_t via_binding; /* the closure binding whose call runs this change; 0 for a change written in place */
  MsNode via_node;      /* the call node where that closure runs; MS_NO_NODE for a change written in place */
  bool value_write; /* a `var` argument or receiver that is a value of a map (`m[k]`): changes the value in place, never the keys */
} Change;

typedef struct ViewVar {
  uint32_t binding;
} ViewVar;

/* What a borrowing expression was computed from: the place it reads and the innermost call applied to it. */
typedef struct Source {
  uint32_t root;
  const MsExpr *place;
  const MsExpr *call;
  uint32_t parts; /* see Borrow */
} Source;

/* A borrowing call in a position that keeps its result. */
typedef struct Keep {
  const MsExpr *kept;
  Source source;
  bool returned; /* a value the function hands back that it only reads in place: no borrow origin, see report_returned */
} Keep;

/* A name bound to a closure: calling it runs the closure's changes. */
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
  ViewVarList view_vars; /* the `var`s that hold a view: a later store replaces the reference */
  LocalList closures; /* the names bound to a closure that stays in the function */
  LambdaList kept; /* closures handed to a function the runtime keeps them in (a started promise) */
  KeepList keeps;
  SourceList extra; /* the origins after the first that the last origin_of_* query found */
  bool ref_result; /* the callable being walked answers a `&` result: `ok(part)` wraps a view, it keeps nothing */
  uint32_t lambdas; /* open closures: what they return is theirs */
  const MsExpr *outer; /* the outermost open closure */
} Borrows;

/* Describes a value a function hands back that it only reads in place; false when nothing is wrong. */
bool ms_borrows_describe_returned(Borrows *pass, const MsExpr *value, MsStrBuild *text);
/* Whether `call` lends a whole collection rather than an element. */
bool ms_borrows_lends_collection(const Borrows *pass, const MsExpr *call);
/* Rejects `if var` when its condition is a place other than an entry probe or local name. */
void ms_borrows_note_if_var(Borrows *pass, const MsStmt *stmt);
/* Reports every change of a source made while a borrow of it is still live in `body`, then clears the lists. */
void ms_borrows_judge(Borrows *pass, MsStmts body);

/* ---- callable.h ---- */
/* compiler/own/callable.h: shared classification of bound method values (`obj.m`, `obj.m[T]`) across ownership passes. */


/* Unwraps a type-application node (`obj.m[T]`) to its underlying callable expression. */
const MsExpr *ms_own_unwrap_callable(const MsExpr *expr);

/* True when `expr` (after unwrapping `MS_E_APPLY`) is a bound method, native method, or interface operation value. */
bool ms_own_is_method_value(const MsFacts *facts, const MsExpr *expr);

/* True when a bound method value mutates (or, when `include_consuming` is true, consumes) its receiver. */
bool ms_own_method_mutates(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr, bool include_consuming);

/* ---- changes.h ---- */
/* compiler/own/changes.h: reports a value changed through a binding that is not `var`.
 *
 * A call whose receiver or argument is a `var` position changes the place it names; a place rooted at a
 * parameter that is not `var`, a `:=` binding or a loop variable cannot be changed. Runs when checking found
 * nothing else. */


void ms_own_changes(MsCheckProgram *program);

/* ---- escapes.h ---- */
/* compiler/own/escapes.h: which closures outlive the statement that makes them.
 *
 * A closure is non-escaping when it is only called, or passed to a parameter its callee does not keep (a
 * parameter not declared `move` whose function only calls it or hands it to such parameters); then it borrows
 * what it captures. Any other closure (returned, stored, passed to a keeping parameter, started as a promise)
 * escapes and owns its captures. The result is the `uses` column of the lambda: MS_USE_MOVE when it escapes,
 * MS_USE_BORROW when it does not. Runs over every module after ms_own_uses. */


void ms_own_escapes(MsCheckProgram *program);

/* ---- fresh.h ---- */
/* compiler/own/fresh.h: whether an expression makes a value of its own, which the name or loop it feeds then owns. */


/* A call, a literal, `null` or a unit case, a call's result unwrapped, or a `match` or `if` whose arms all do. */
bool ms_own_fresh_value(const MsFacts *facts, const MsExpr *value);

/* ---- live.h ---- */
/* compiler/own/live.h: backward liveness of local bindings, which uses are the last on every path.
 *
 * The ownership walk asks whether a move is the final use of a binding. A use is last when no later use of
 * the same value can run on any path: reassigning a binding ends the old value's life, a loop keeps reads
 * alive until the final iteration, and a closure's captured variables stay live to the end of the closure.
 * Liveness is kept per place, a binding and a path of fields: `uses` answers for the whole binding and
 * `places` for the place a field-path read names (is it, a prefix of it or an extension of it used later).
 *
 * Bindings are identified by the node id of their binding site (the `decl` of a MsRef). Results are keyed by
 * ms_live_key(node, binding).
 *
 * Ownership: MsLiveness owns its maps (ms_liveness_free); path arrays live in the arena given to compute. */


typedef struct MsUseLive {
  MsNode next; /* the earliest later use, or MS_NO_NODE */
  bool last;   /* no later use of the value can run */
  bool stored; /* a later store to one of its fields can run: the binding still holds a value there */
} MsUseLive;

MS_MAP_DEFINE(MsLiveMap, ms_live_map, uint64_t, MsUseLive, ms_hash_u64_key, ms_equal_u64_key)
MS_MAP_DEFINE(MsNodeMap, ms_node_map, uint64_t, MsNode, ms_hash_u64_key, ms_equal_u64_key)

typedef struct MsLiveness {
  MsLiveMap uses;   /* name uses, and lambda creations for captures, by (node, binding) */
  MsLiveMap places; /* field-path reads by the outermost member node and the root binding */
  /* Lambda creations (node, captured binding) after which the binding is assigned again on some path, with
   * the node of the assigned value. */
  MsNodeMap assigned_after;
} MsLiveness;

static inline uint64_t ms_live_key(MsNode node, uint32_t binding) {
  return ((uint64_t)node << 32) | binding;
}

typedef struct MsLiveQuery {
  MsNode at;        /* AST node where liveness-after is queried (call/expr/assign stmt) */
  uint32_t binding; /* binding to test */
  bool live_after;  /* true when `binding` is live after `at` on any path */
} MsLiveQuery;

/* The liveness of a callable body. */
MsLiveness ms_live_compute(const MsFacts *facts, const MsNames *names, MsArena *arena, MsStmts body);

/* Answers point-liveness queries over `body` in one backward pass (borrow-checker mode: keeps `for` iterators
 * and `if var` bindings live through their bodies, and propagates outer live sets into non-escaping closures). */
void ms_live_compute_queries(const MsFacts *facts, const MsNames *names, MsStmts body, MsLiveQuery *queries,
                             size_t query_count);

void ms_liveness_free(MsLiveness *liveness);

/* ---- live_pass.h ---- */
/* compiler/own/live_pass.h: the state of one backward liveness walk, shared by its statement and expression
 * halves. */


MS_LIST_DEFINE(MsLiveStack, ms_live_stack, MsLiveSet)

typedef struct MsLivePass {
  const MsFacts *facts;
  MsArena *arena;
  const MsNames *names;
  MsLiveness *out;       /* NULL when running query-only mode */
  MsLiveQuery *queries;  /* optional point queries answered during the walk */
  uint32_t *query_order; /* indices into `queries` sorted by `at` */
  size_t query_count;
  bool borrow_mode;      /* keeps `for` and `if var` bindings live through their bodies and outer live sets in lambdas */
  MsLiveStack breaks;    /* owned: what is live after each enclosing loop */
  MsLiveStack continues; /* owned: what is live at the head of each enclosing loop */
  MsLiveSet exit;        /* owned: live at `return`: captured variables inside a lambda */
} MsLivePass;

/* Walks a statement list backwards; takes and returns the live set. */
MsLiveSet ms_live_block(MsLivePass *pass, MsStmts body, MsLiveSet live);

/* Walks an expression backwards, updating the live set in place. */
void ms_live_expr(MsLivePass *pass, const MsExpr *expr, MsLiveSet *live);

/* Records a use of a place below `binding`: `node` keys the binding's own entry and `place_node` the place's. */
void ms_live_record(MsLivePass *pass, MsNode node, MsNode place_node, uint32_t binding, MsLivePath path,
                    MsLiveSet *live);

/* Answers any point queries registered at AST node `at` against the current live set. */
void ms_live_answer(MsLivePass *pass, MsNode at, const MsLiveSet *live);

/* ---- look_stores.h ---- */
/* compiler/own/look_stores.h: reports a look stored where it outlives the value it looks at.
 *
 * A record with a `&` field is tied to its owner, and the owner's block ends when it ends. A look assigned to, or
 * passed to a `move` parameter of a call that changes, a place that is read after that block ends (or on a later round
 * of a loop that declares the owner anew) would read freed memory, so it is rejected. Runs when checking found nothing
 * else. */


void ms_own_look_stores(MsCheckProgram *program);

/* ---- overlaps.h ---- */
/* compiler/own/overlaps.h: reports a call whose operands overlap one another.
 *
 * The receiver, the called value and the arguments of one call are all in use while it runs. An operand that moves
 * or changes a place in place (a `var` or `move` argument, a receiver a callback changes, a nested assignment or
 * `var` call that runs while the others are held) may not overlap a place another operand reads or changes. Runs
 * when checking found nothing else. */


void ms_own_overlaps(MsCheckProgram *program, MsClassifier *classes);

/* ---- places.h ---- */
/* compiler/own/places.h: places, a local binding and a path of projections below it.
 *
 * A place names part of a binding's value (`b`, `b.items`, `b.xs[0]`). Two places overlap when they share
 * storage: same root and one path is a prefix of the other, where distinct fields and distinct literal
 * list indexes are disjoint and any other pair of element steps may alias.
 *
 * Ownership: a place's step array is borrowed from the arena it was built in. */


typedef enum MsStepKind {
  MS_STEP_FIELD,   /* a type field: `name` */
  MS_STEP_ELEMENT, /* some element of a collection */
  MS_STEP_INDEX    /* the list element at a literal index: `index` */
} MsStepKind;

typedef struct MsStep {
  MsStepKind kind;
  MsName name;
  uint64_t index;
} MsStep;

typedef struct MsPlace {
  uint32_t root; /* the binding's id */
  const MsStep *steps;
  uint32_t count;
} MsPlace;

MsPlace ms_place_local(uint32_t root);

/* The place followed by one more step, allocated in `arena`. */
MsPlace ms_place_then(MsArena *arena, MsPlace place, MsStep step);

/* Whether the two places can share storage. */
bool ms_place_overlaps(const MsPlace *a, const MsPlace *b);

/* ---- relays.h ---- */
/* compiler/own/relays.h: borrowed results that would leave as owned ones.
 *
 * `.clone()` is the only copy. A `?` that relays the error of a borrowed `Result` hands out an owner of memory the
 * borrow does not own, and so does a function that returns a borrow of its arguments used as a function value whose result
 * is owned. Both must say `.clone()` (or start from an owner). Runs when checking found nothing else. */


void ms_own_relays(MsCheckProgram *program, MsClassifier *classes);

/* ---- scopes.h ---- */
/* compiler/own/scopes.h: lexical scope tree and declaration order for ownership checks.
 *
 * Collects every lexical block, branch, match arm, loop body, and binding declaration in a top-level
 * declaration (including all pattern forms: MS_P_NAME, MS_P_LIST, MS_P_TYPE, match arm payloads,
 * `for` variables, and `if` bindings).
 *
 * Ownership: caller owns MsOwnScopes and frees it with ms_own_scopes_free. */


typedef struct MsOwnScope {
  uint32_t parent;     /* 0 for a callable's root scope, else 1-based scope id */
  uint32_t loop_scope; /* nearest enclosing loop scope (including self), else 0 */
  uint32_t lo;         /* start offset of the scope/loop */
  uint32_t hi;         /* furthest expression end offset inside this scope */
  bool is_loop;
} MsOwnScope;

typedef struct MsOwnBinding {
  uint32_t binding;     /* node id of the binding site */
  uint32_t scope;       /* 1-based scope id */
  uint32_t decl_index;  /* sequential declaration order inside `scope` */
  uint32_t decl_offset; /* source offset of the binding */
  MsPos at;
  MsName name;
  bool is_closeable; /* holds a Closeable resource */
  bool is_param;     /* callable parameter: outlives every local of the callable */
} MsOwnBinding;

MS_LIST_DEFINE(MsOwnScopeList, ms_own_scope_list, MsOwnScope)
MS_LIST_DEFINE(MsOwnBindingList, ms_own_binding_list, MsOwnBinding)
MS_MAP_DEFINE(MsOwnBindMap, ms_own_bind_map, uint32_t, uint32_t, ms_hash_u32_key, ms_equal_u32_key)

typedef struct MsOwnScopes {
  MsOwnScopeList scopes;
  MsOwnBindingList bindings;
  MsOwnBindMap by_binding;
} MsOwnScopes;

void ms_own_scopes_collect(MsOwnScopes *out, MsCheckProgram *program, const MsFacts *facts, const MsDecl *decl);
void ms_own_scopes_clear(MsOwnScopes *scopes);
void ms_own_scopes_free(MsOwnScopes *scopes);

const MsOwnBinding *ms_own_scopes_binding(const MsOwnScopes *scopes, uint32_t binding);
const MsOwnScope *ms_own_scopes_scope(const MsOwnScopes *scopes, uint32_t scope_id);
/* Whether `ancestor` equals `descendant` or lexically encloses it. */
bool ms_own_scopes_contains(const MsOwnScopes *scopes, uint32_t ancestor, uint32_t descendant);

/* ---- unused.h ---- */
/* compiler/own/unused.h: local and match-payload bindings that are never read.
 *
 * Runs only on a program with no other diagnostics, as the oracle does. A name starting with `_` is exempt. A
 * read inside the right-hand side of an assignment to the same binding (`total = total + 2`) only feeds that
 * binding's next value and does not count; the message says so. */


void ms_own_unused(MsCheckProgram *program);

/* ---- uses.h ---- */
/* compiler/own/uses.h: the `uses` fact column, which uses of a local move, borrow or clone it.
 *
 * A use of a local is the NAME node; a field of a local that moves out alone is the MEMBER node (a partial move,
 * the root NAME stays a borrow). A use is MOVE only where the language hands the value to a new owner and the
 * value is not Copy: the operand of `return`, of `var x = ...` and of a store, an argument for a `move`
 * parameter, an element of a list or map, an argument of a record or case constructor. `.clone()` on a local
 * marks its receiver CLONE. Every other use of a local is BORROW. Whether a move is the last use, and
 * conditional drops, are decided by lowering. */


/* What the last uses run saw: each module's `uses` and `taken` columns as they stood after it. */
typedef struct MsUsesSeen MsUsesSeen;

/* Fills the `uses` column of each user module whose facts the checker produced. The first run (`*seen` NULL) marks
 * every callable; a later one marks only callables that call a callable whose taken mask changed, or hold a lambda
 * whose use changed, since the run before: the rest would mark the same. `*seen` is refreshed; free it with
 * ms_own_uses_seen_free. */
void ms_own_uses(MsCheckProgram *program, MsClassifier *classes, MsUsesSeen **seen);
void ms_own_uses_seen_free(MsUsesSeen *seen);

/* Reports a field moved out of a borrowed call result, once the result masks exist; changes no marking. */
void ms_own_uses_report(MsCheckProgram *program, MsClassifier *classes);

/* Whether the callee is a method declared `move fn`, which takes its receiver. */
bool ms_own_consuming_method(const MsCheckProgram *program, const MsRef *callee);

#endif
