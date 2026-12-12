/* compiler/own/uses.c: marks each use as a borrow, move or clone from callee signatures, and checks that a body
 * keeps only the parameters its own signature marks `move` (see own_internal.h). */
#include "compiler/own/own_internal.h"

#include "base/alloc.h"
#include "base/fatal.h"
#include "compiler/check/properties.h"

/* ---- uses marking ---- */

enum { SWAP_LOCAL = 1, SWAP_PLACE = 2, SWAP_PENDING = 3 };
typedef struct SwapCand { const MsExpr *expr; uint32_t key; uint8_t state; } SwapCand;
MS_LIST_DEFINE(SwapCandList, swap_cand_list, SwapCand)

/* The calls and members of each callable of a module, in the order the pass meets its callables; `ends[i]` is where
 * callable i's run stops. The first run fills it. The two skip tests of later runs read only these nodes, so they scan
 * the run and do not walk the tree. */
typedef struct SkipNodes { MsExprPtrList nodes; MsWordList ends; } SkipNodes;
struct MsUsesSkips { SkipNodes module; };

typedef struct Uses {
  SkipNodes *skips;  /* this module's skip-test nodes */
  bool first;        /* the first run, which fills `skips` and marks every callable */
  uint32_t callable; /* how many callables of the module the run has met */
  bool dirty;        /* the callable being scanned reads what the skip test looks for */
  MsCheckProgram *program;
  uint32_t module;
  bool report; /* reporting pass: reports moves out of a borrowed call result, discards markings */
  MsClassifier *classes;
  MsFacts *facts;
  const MsNames *names;
  MsParams params;
  MsStmts body;
  uint64_t moving;
  SwapCandList swaps;
  MsBindIdList swapped;
  MsBindIdList moved;
  MsBindIdList arms;
  uint32_t assigned;
  MsBindIdList vars; /* the callable's `var` bindings: its `var` parameters, a `var` receiver and `var` locals */
  bool ref_payload; /* the callable's written result is `&T!`: a case built around a place views it */
  bool ref_result; /* the callable's written result is `&T`: a returned place is a part of a held argument and moves nothing */
} Uses;

static bool place_root(const Uses *pass, const MsExpr *expr) {
  const MsExpr *at = ms_own_member_root(expr);
  uint32_t binding = 0;
  return ms_own_is_name(at) && ms_bind_of(pass->facts, at->id, &binding);
}

static bool fresh_scrutinee(const MsExpr *e) {
  return e->kind == MS_E_CALL || (ms_own_is_try(e) && e->u.bin.left->kind == MS_E_CALL);
}

static bool owned_name(const Uses *pass, const MsExpr *s) {
  if (fresh_scrutinee(s)) return true;
  uint32_t local = 0;
  return ms_own_is_name(s) && (ms_own_is_local(pass->facts, s->id, NULL) ||
                               (ms_own_is_param(pass->facts, s->id, &local) && ms_own_bit(pass->moving, local)));
}

static bool is_view(const Uses *pass, const MsExpr *expr) {
  const MsExpr *root = ms_own_member_root(expr);
  uint32_t local = 0;
  return ms_own_is_local(pass->facts, root->id, &local) && ms_bind_id_list_contains(&pass->arms, local);
}

static bool fresh_call(const Uses *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (!pass->report || fact == NULL || !ms_own_is_fn_or_method(fact->callee.kind)) return false;
  const MsFunc *func = ms_own_find_func(pass->program, &fact->callee);
  if (func == NULL || func->bodiless || func->external) return false;
  for (uint32_t i = 0; i < fact->arg_count; i++) if (ms_own_call_borrows(pass->program, fact, i)) return false;
  return true;
}

static bool part_of_fresh_call(const Uses *pass, const MsExpr *expr) {
  const MsExpr *at = ms_own_member_root(expr);
  if (at != expr && at->kind == MS_E_BINARY && at->op == MS_B_OR) {
    return ms_own_is_name(at->u.bin.left) && place_root(pass, at->u.bin.left) &&
           ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, at->u.bin.left->id), MS_BUILTIN_Nullable);
  }
  return at != expr && at->kind == MS_E_CALL && fresh_call(pass, at);
}

static bool stored_param(const Uses *pass, const MsExpr *expr) {
  if (!ms_own_is_name(expr) || !ms_own_is_param(pass->facts, expr->id, NULL)) return false;
  const MsTy ty = ms_facts_type(pass->facts, expr->id);
  return ty != MS_TY_NONE && ms_ty_kind(&pass->program->types, ty) == MS_TY_VARIABLE;
}

static bool call_field_owner(const Uses *pass, const MsExpr *expr, const MsCall **out_fact, const MsExpr **out_owner) {
  const MsExpr *root = ms_own_member_root(expr);
  if (expr->kind != MS_E_MEMBER || root->kind != MS_E_CALL) return false;
  const MsCall *fact = ms_facts_call(pass->facts, root->id);
  if (fact == NULL || !ms_own_is_fn_or_method(fact->callee.kind) || ms_own_is_copy_expr(pass->classes, pass->facts, expr)) {
    return false;
  }
  *out_fact = fact;
  const MsExpr *recv = ms_own_call_receiver(root);
  *out_owner = recv != NULL && fact->callee.kind == MS_REF_METHOD
                   ? recv
                   : (root->u.call.args.len != 0 ? root->u.call.args.ptr[0].value : NULL);
  return true;
}

static bool moves_out_of_borrowed_result(const Uses *pass, const MsExpr *expr) {
  const MsCall *fact = NULL;
  const MsExpr *owner = NULL;
  if (!call_field_owner(pass, expr, &fact, &owner) ||
      !ms_own_result_is_borrowed(pass->program, fact->callee.decl.module, fact->callee.decl.node)) {
    return false;
  }
  if (owner != NULL && owner->kind == MS_E_CALL) return false;
  uint32_t local = 0;
  if (ms_own_is_name(owner) && ms_own_is_local(pass->facts, owner->id, &local) && local == pass->assigned) return false;
  ms_own_reportf(pass->program, pass->module, expr->pos, MS_CHECK_TYPE,
                 "this field belongs to a borrowed call result, which keeps owning it; use the field in place, bind "
                 "the whole result and read the field from that, or `move` the owner");
  return true;
}

static bool field_of_assigned_owner(const Uses *pass, const MsExpr *expr) {
  const MsCall *fact = NULL;
  const MsExpr *owner = NULL;
  uint32_t local = 0;
  return pass->assigned != UINT32_MAX && call_field_owner(pass, expr, &fact, &owner) && ms_own_is_name(owner) &&
         ms_own_is_local(pass->facts, owner->id, &local) && local == pass->assigned;
}

static void set_use(Uses *pass, MsNode id, uint8_t use) {
  if (!pass->report && id < pass->facts->node_count) pass->facts->uses[id] = use;
}

static bool payload_of_owner(Uses *pass, const MsExpr *expr) {
  if (expr->kind != MS_E_CALL || ms_own_native_get(pass->program, pass->facts, expr) != MS_NATIVE_GET_PAYLOAD) return false;
  const MsExpr *receiver = expr->u.call.callee->u.member.left;
  if (!ms_own_is_name(receiver) || !place_root(pass, receiver) || ms_own_is_copy_expr(pass->classes, pass->facts, expr)) {
    return false;
  }
  set_use(pass, expr->id, MS_USE_MOVE);
  return true;
}

static void mark_move(Uses *pass, const MsExpr *expr) {
  if (expr == NULL || ms_facts_conversion_of(pass->facts, expr->id, MS_CONV_REF) != NULL) return; /* stored as a borrow: nothing moves */
  if (ms_own_is_try(expr)) {
    if (ms_own_is_name(expr->u.bin.left) && place_root(pass, expr->u.bin.left)) set_use(pass, expr->id, MS_USE_MOVE);
    return;
  }
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR) {
    const MsExpr *named = expr->u.bin.left;
    if (named->kind == MS_E_CALL) { (void)payload_of_owner(pass, named); return; }
    if (ms_own_is_name(named) && place_root(pass, named) && !ms_own_is_copy_expr(pass->classes, pass->facts, expr) &&
        ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, named->id), MS_BUILTIN_Nullable)) {
      set_use(pass, expr->id, MS_USE_MOVE);
      set_use(pass, named->id, MS_USE_MOVE);
    }
    return;
  }
  if (expr->kind == MS_E_MATCH) {
    for (uint32_t at = 0; at < expr->u.match.arms.len; at++) {
      if (expr->u.match.arms.ptr[at]->from_if && expr->u.match.arms.ptr[at]->value != NULL) {
        mark_move(pass, expr->u.match.arms.ptr[at]->value);
      }
    }
    return;
  }
  if (pass->report && moves_out_of_borrowed_result(pass, expr)) return; /* the marking run reports nothing */
  if (field_of_assigned_owner(pass, expr)) { set_use(pass, expr->id, MS_USE_MOVE); return; }
  const bool temporary = expr->kind == MS_E_MEMBER && part_of_fresh_call(pass, expr);
  if (!temporary && ((expr->kind != MS_E_NAME && expr->kind != MS_E_MEMBER) || !place_root(pass, expr) || is_view(pass, expr))) {
    return;
  }
  if (!ms_own_is_copy_expr(pass->classes, pass->facts, expr)) set_use(pass, expr->id, MS_USE_MOVE);
}

static bool arms_view_borrowed_params(const Uses *pass, const MsExpr *expr) {
  bool yields = false;
  for (uint32_t at = 0; at < expr->u.match.arms.len; at++) {
    const MsExpr *value = expr->u.match.arms.ptr[at]->value;
    if (value == NULL) continue;
    uint32_t local = 0;
    if (!ms_own_is_name(value) || !ms_own_is_param(pass->facts, value->id, &local) || ms_own_bit(pass->moving, local)) {
      return false;
    }
    yields = true;
  }
  return yields;
}

/* The written place of a call argument that a `var` interface parameter would hold a copy of, or NULL. */
static const MsExpr *var_interface_arg(const Uses *pass, const MsCall *fact, const MsExpr *call, uint32_t at) {
  if (fact == NULL || (fact->args[at].flags & MS_PARAM_VAR) == 0) return NULL;
  const MsExpr *value = ms_own_call_arg_expr(call, &fact->args[at], &(bool){false});
  if (value == NULL || (value->kind != MS_E_NAME && value->kind != MS_E_MEMBER)) return NULL;
  return ms_facts_conversion_of(pass->facts, value->id, MS_CONV_INTERFACE_VIEW) != NULL ? value : NULL;
}

static bool var_interface_place(const Uses *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  for (uint32_t at = 0; fact != NULL && at < fact->arg_count; at++) if (var_interface_arg(pass, fact, call, at) != NULL) return true;
  return false;
}

static void visit_call(Uses *pass, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (call->u.call.args.len == 0 && callee->kind == MS_E_MEMBER &&
      ms_span_is_text(ms_names_span(pass->names, callee->u.member.name), "clone")) {
    const MsExpr *receiver = callee->u.member.left;
    /* A `clone` that answers a value with no borrow in it copied what the borrows point at. */
    if (pass->report && ms_own_look_record(pass->program, ms_facts_type(pass->facts, receiver->id)) &&
        ms_own_look_record(pass->program, ms_facts_type(pass->facts, call->id))) {
      ms_own_reportf(pass->program, pass->module, call->pos, MS_CHECK_TYPE,
                     "a value with a `&` field looks at another value, so it has no copy of its own; "
                     "read its parts in place, or copy only the part you need, such as its items");
    }
    if ((receiver->kind == MS_E_NAME || receiver->kind == MS_E_MEMBER) && place_root(pass, receiver)) {
      set_use(pass, receiver->id, MS_USE_CLONE);
    }
    return;
  }
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  const bool constructor = ms_bind_is_constructor(pass->facts, call);
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *value = call->u.call.args.ptr[i].value;
    uint32_t arg_idx = 0;
    const MsCallArg *arg = fact == NULL ? NULL : ms_own_call_arg_for(fact, value, &arg_idx);
    if (pass->report && arg != NULL && var_interface_arg(pass, fact, call, arg_idx) != NULL) {
      ms_own_reportf(pass->program, pass->module, value->pos, MS_CHECK_TYPE,
                     "an interface holds a copy of a concrete value, so a `var` interface parameter cannot change this place; "
                     "pass a value that already has the interface type, or take the parameter without `var`");
    }
    if (constructor && stored_param(pass, value)) set_use(pass, value->id, MS_USE_MOVE);
    if (arg != NULL && ms_own_look_field(pass->program, fact, arg_idx)) continue;
    /* `ok(self.data)` in a `&T!` function builds the result around a part of a held argument: it moves nothing, as a returned place does. */
    const bool part = (pass->ref_result || pass->ref_payload) && fact != NULL && fact->callee.kind == MS_REF_CASE && (value->kind == MS_E_NAME || value->kind == MS_E_MEMBER);
    if (!part && (constructor || (arg != NULL && (arg->flags & MS_PARAM_MOVE) != 0))) {
      mark_move(pass, value);
    }
  }
  if (fact != NULL && fact->arg_count != 0 && callee->kind == MS_E_MEMBER && fact->args[0].source == MS_ARG_WRITTEN &&
      fact->args[0].node.node == callee->u.member.left->id &&
      ((fact->args[0].flags & MS_PARAM_MOVE) != 0 || ms_own_consuming_method(pass->program, &fact->callee))) {
    mark_move(pass, callee->u.member.left);
  }
}

static void visit_expr(void *ctx, const MsExpr *expr) {
  Uses *pass = ctx;
  switch ((MsExprKind)expr->kind) {
  case MS_E_LIST:
    for (uint32_t i = 0; i < expr->u.list.len; i++) mark_move(pass, expr->u.list.ptr[i]);
    return;
  case MS_E_MAP:
    for (uint32_t i = 0; i < expr->u.map.len; i++) { mark_move(pass, expr->u.map.ptr[i].key); mark_move(pass, expr->u.map.ptr[i].value); }
    return;
  case MS_E_CALL: visit_call(pass, expr); return;
  case MS_E_MATCH:
    for (uint32_t arm = 0; fresh_scrutinee(expr->u.match.scrutinee) && arm < expr->u.match.arms.len; arm++) {
      mark_move(pass, expr->u.match.arms.ptr[arm]->value);
    }
    return;
  case MS_E_MEMBER: {
    const MsTy rty = ms_facts_type(pass->facts, expr->u.member.left->id);
    if (ms_own_is_method_value(pass->facts, expr) && ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE &&
        (ms_check_holds_resource(pass->program, rty) || ms_class_holds_memory(pass->classes, rty))) {
      mark_move(pass, expr->u.member.left);
    }
    return;
  }
  case MS_E_NAME: case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: case MS_E_TEXT:
  case MS_E_APPLY: case MS_E_INDEX: case MS_E_PROBE: case MS_E_UNARY: case MS_E_BINARY: case MS_E_LAMBDA:
    return;
  }
}

static bool owns_place(const Uses *pass, const MsExpr *cond) {
  const MsRef *ref = ms_own_is_name(cond) ? ms_facts_ref(pass->facts, cond->id) : NULL;
  if (ref != NULL && ref->kind == MS_REF_PARAM && !(ref->local < 32 && (pass->moving >> ref->local & 1u) != 0)) {
    return false;
  }
  if (ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, cond->id))) return true;
  return ref != NULL && (ref->kind == MS_REF_LOCAL || (ref->kind == MS_REF_PARAM && ref->local < 32 &&
                                                       (pass->moving >> ref->local & 1u) != 0));
}

static const MsExpr *bound_local_source(const Uses *pass, const MsExpr *value) {
  if (ms_own_is_name(value)) return value;
  const MsExpr *callee = value->kind == MS_E_CALL ? value->u.call.callee : NULL;
  if (callee == NULL || value->u.call.args.len != 0 || callee->kind != MS_E_MEMBER ||
      !ms_own_is_name(callee->u.member.left) || !ms_span_is_text(ms_names_span(pass->names, callee->u.member.name), "get")) {
    return NULL;
  }
  return callee->u.member.left;
}

static bool binds_assigned_local(const Uses *pass, const MsExpr *expr) {
  const MsExpr *source = expr->kind == MS_E_MEMBER ? expr : bound_local_source(pass, expr);
  return source != NULL && ms_bind_id_list_contains(&pass->swapped, source->id);
}

static bool last_use_outside_loops(const Uses *pass, MsParams params, MsStmts body, const MsStmt *loop, const MsExpr *iter);

static bool hands_payload_on(const Uses *pass, const MsStmt *stmt) {
  const MsExpr *cond = stmt->u.branch.cond;
  if (ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, cond->id))) return true;
  return !ms_own_is_name(cond) || !ms_own_is_local(pass->facts, cond->id, NULL) ||
         last_use_outside_loops(pass, pass->params, pass->body, stmt, cond);
}

static bool hands_whole_value(const Uses *pass, const MsStmt *stmt) {
  return stmt->u.bind.pattern->kind == MS_P_TYPE && ms_own_is_name(stmt->u.bind.value) &&
         (!stmt->u.bind.is_mutable ||
          ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, stmt->u.bind.value->id)));
}

/* A returned value, or each arm value of a returned `match`: `return value` moves what it names. */
static void mark_returned(Uses *pass, const MsExpr *value) {
  if (value != NULL && value->kind == MS_E_MATCH) {
    for (uint32_t at = 0; at < value->u.match.arms.len; at++) mark_returned(pass, value->u.match.arms.ptr[at]->value);
    return;
  }
  const bool part = pass->ref_result && value != NULL && (value->kind == MS_E_NAME || value->kind == MS_E_MEMBER);
  if (!part) mark_move(pass, value);
  (void)(value != NULL && payload_of_owner(pass, value));
}

static bool borrows_var_field(const Uses *pass, const MsStmt *stmt);

static void visit_stmt(void *ctx, const MsStmt *stmt) {
  Uses *pass = ctx;
  if (stmt->kind == MS_S_RETURN) {
    mark_returned(pass, stmt->u.expr);
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME && borrows_var_field(pass, stmt)) {
    set_use(pass, stmt->u.bind.value->id, MS_USE_BORROW);
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME &&
             (stmt->u.bind.is_mutable || binds_assigned_local(pass, stmt->u.bind.value))) {
    mark_move(pass, stmt->u.bind.is_mutable ? stmt->u.bind.value
                                            : (stmt->u.bind.value->kind == MS_E_MEMBER
                                                   ? stmt->u.bind.value
                                                   : bound_local_source(pass, stmt->u.bind.value)));
  } else if (stmt->kind == MS_S_BIND && hands_whole_value(pass, stmt)) {
    mark_move(pass, stmt->u.bind.value);
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME &&
             (stmt->u.bind.value->kind == MS_E_MATCH ||
              (stmt->u.bind.value->kind == MS_E_BINARY && stmt->u.bind.value->op == MS_B_OR))) {
    if (stmt->u.bind.value->kind != MS_E_MATCH || !arms_view_borrowed_params(pass, stmt->u.bind.value)) {
      mark_move(pass, stmt->u.bind.value);
    }
  } else if (stmt->kind == MS_S_ASSIGN && !stmt->u.assign.has_compound) {
    uint32_t local = 0;
    pass->assigned = !stmt->u.assign.member_target && ms_own_is_local(pass->facts, stmt->id, &local) ? local : UINT32_MAX;
    mark_move(pass, stmt->u.assign.value);
    pass->assigned = UINT32_MAX;
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.binding->kind == MS_P_NAME &&
             !stmt->u.branch.is_mutable && owns_place(pass, stmt->u.branch.cond) && hands_payload_on(pass, stmt)) {
    mark_move(pass, stmt->u.branch.cond);
  }
}

static void add_view_name(void *ctx, const MsPattern *name) {
  Uses *pass = ctx;
  uint32_t local = 0;
  if (ms_own_is_local(pass->facts, name->id, &local)) ms_bind_id_list_push(&pass->arms, local);
}

static void collect_views(void *ctx, const MsStmt *stmt) {
  Uses *pass = ctx;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME && ms_own_is_try(stmt->u.bind.value) &&
      ms_own_is_name(stmt->u.bind.value->u.bin.left) && !owns_place(pass, stmt->u.bind.value->u.bin.left)) {
    ms_walk_pattern(stmt->u.bind.pattern, add_view_name, pass);
  }
  const bool handed = stmt->kind == MS_S_BIND && hands_whole_value(pass, stmt) && place_root(pass, stmt->u.bind.value) &&
                      !is_view(pass, stmt->u.bind.value) && !ms_own_is_copy_expr(pass->classes, pass->facts, stmt->u.bind.value);
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind != MS_P_NAME && !handed &&
      (stmt->u.bind.value->kind == MS_E_NAME || stmt->u.bind.value->kind == MS_E_MEMBER)) {
    ms_walk_pattern(stmt->u.bind.pattern, add_view_name, pass);
  }
  if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.binding->kind == MS_P_NAME &&
      !stmt->u.branch.is_mutable && ms_own_is_name(stmt->u.branch.cond) && owns_place(pass, stmt->u.branch.cond) &&
      !hands_payload_on(pass, stmt)) {
    ms_walk_pattern(stmt->u.branch.binding, add_view_name, pass);
  }
}

static void borrow_expr(void *ctx, const MsExpr *expr) {
  Uses *pass = ctx;
  uint32_t binding = 0;
  if (ms_own_is_name(expr) && ms_bind_of(pass->facts, expr->id, &binding)) set_use(pass, expr->id, MS_USE_BORROW);
  for (uint32_t arm = 0; expr->kind == MS_E_MATCH && !owned_name(pass, expr->u.match.scrutinee) &&
                         arm < expr->u.match.arms.len;
       arm++) {
    const MsArm *one = expr->u.match.arms.ptr[arm];
    const MsRef *bound = ms_facts_ref(pass->facts, one->id);
    for (uint32_t at = 0; bound != NULL && bound->kind == MS_REF_CASE && at < one->bindings.len; at++) {
      ms_bind_id_list_push(&pass->arms, bound->local + at);
    }
  }
}

static void note_moved_names(void *ctx, const MsExpr *expr) {
  Uses *pass = ctx;
  uint32_t local = 0;
  if (ms_own_is_name(expr) && ms_own_is_local(pass->facts, expr->id, &local) && pass->facts->uses[expr->id] == MS_USE_MOVE) {
    ms_bind_id_list_push(&pass->moved, local);
  }
}

static void consume_scrutinees(void *ctx, const MsExpr *expr) {
  Uses *pass = ctx;
  if (expr->kind != MS_E_MATCH || !ms_own_is_name(expr->u.match.scrutinee) || !owned_name(pass, expr->u.match.scrutinee)) {
    return;
  }
  for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) {
    const MsArm *one = expr->u.match.arms.ptr[arm];
    const MsRef *bound = ms_facts_ref(pass->facts, one->id);
    for (uint32_t at = 0; bound != NULL && bound->kind == MS_REF_CASE && at < one->bindings.len; at++) {
      if (ms_bind_id_list_contains(&pass->moved, bound->local + at)) set_use(pass, expr->u.match.scrutinee->id, MS_USE_MOVE);
    }
  }
}

static bool same_place(const Uses *pass, const MsExpr *a, const MsExpr *b) {
  if (a->kind != b->kind) return false;
  if (a->kind == MS_E_NAME) {
    const MsRef *left = ms_facts_ref(pass->facts, a->id), *right = ms_facts_ref(pass->facts, b->id);
    return left != NULL && right != NULL && left->kind == right->kind && left->local == right->local;
  }
  return a->kind == MS_E_MEMBER &&
         ms_span_equal(ms_names_span(pass->names, a->u.member.name), ms_names_span(pass->names, b->u.member.name)) &&
         same_place(pass, a->u.member.left, b->u.member.left);
}

static uint32_t swap_key(const MsRef *ref) {
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM)) return UINT32_MAX;
  return ref->kind == MS_REF_PARAM ? ref->local | UINT32_C(0x40000000) : ref->local;
}

static void note_swap_stmt(void *ctx, const MsStmt *stmt) {
  Uses *pass = ctx;
  if (stmt->kind == MS_S_BIND && !stmt->u.bind.is_mutable && stmt->u.bind.pattern->kind == MS_P_NAME) {
    if (stmt->u.bind.value->kind == MS_E_MEMBER && place_root(pass, stmt->u.bind.value)) {
      swap_cand_list_push(&pass->swaps, (SwapCand){stmt->u.bind.value, swap_key(ms_facts_ref(pass->facts, stmt->u.bind.pattern->id)), SWAP_PLACE});
      return;
    }
    const MsExpr *src = bound_local_source(pass, stmt->u.bind.value);
    const uint32_t k = src == NULL ? UINT32_MAX : swap_key(ms_facts_ref(pass->facts, src->id));
    if (k != UINT32_MAX) swap_cand_list_push(&pass->swaps, (SwapCand){src, k, SWAP_LOCAL});
    return;
  }
  if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.member_target && !stmt->u.assign.has_compound) {
    for (size_t i = 0; i < pass->swaps.len; i++) {
      if (pass->swaps.ptr[i].state == SWAP_PLACE && same_place(pass, pass->swaps.ptr[i].expr, stmt->u.assign.target)) {
        pass->swaps.ptr[i].state = SWAP_PENDING;
      }
    }
    return;
  }
  if (stmt->kind != MS_S_ASSIGN || stmt->u.assign.member_target || stmt->u.assign.has_compound) return;
  const uint32_t k = swap_key(ms_facts_ref(pass->facts, stmt->id));
  for (size_t i = 0; k != UINT32_MAX && i < pass->swaps.len; i++) {
    if (pass->swaps.ptr[i].state == SWAP_LOCAL && pass->swaps.ptr[i].key == k) {
      ms_bind_id_list_push(&pass->swapped, pass->swaps.ptr[i].expr->id);
      pass->swaps.ptr[i].state = 0;
    }
  }
}

static void note_swap_expr(void *ctx, const MsExpr *expr) {
  Uses *pass = ctx;
  for (size_t i = 0; expr->kind == MS_E_MEMBER && i < pass->swaps.len; i++) {
    if (pass->swaps.ptr[i].state == SWAP_PLACE && pass->swaps.ptr[i].expr != expr &&
        same_place(pass, pass->swaps.ptr[i].expr, expr)) {
      pass->swaps.ptr[i].state = 0;
    }
  }
  const uint32_t k = ms_own_is_name(expr) ? swap_key(ms_facts_ref(pass->facts, expr->id)) : UINT32_MAX;
  for (size_t i = 0; k != UINT32_MAX && i < pass->swaps.len; i++) {
    SwapCand *c = &pass->swaps.ptr[i];
    if (c->key != k) continue;
    if (c->state == SWAP_PENDING) { ms_bind_id_list_push(&pass->swapped, c->expr->id); c->state = 0; }
    else if (c->state == SWAP_LOCAL && c->expr->id != expr->id) c->state = 0;
  }
}

typedef struct Moved { const Uses *pass; uint32_t local; bool found; } Moved;

static void find_moved_loop_name(void *ctx, const MsExpr *expr) {
  Moved *moved = ctx;
  uint32_t local = 0;
  moved->found = moved->found || (ms_own_is_name(expr) && ms_own_is_local(moved->pass->facts, expr->id, &local) &&
                                  local == moved->local && moved->pass->facts->uses[expr->id] == MS_USE_MOVE);
}

typedef struct LastRead { const Uses *pass; uint32_t local, last; } LastRead;

static void note_last_read(void *ctx, const MsExpr *expr) {
  LastRead *scan = ctx;
  uint32_t local = 0;
  if (ms_own_is_name(expr) && ms_own_is_local(scan->pass->facts, expr->id, &local) && local == scan->local &&
      ms_expr_start(expr).offset >= scan->last) {
    scan->last = ms_expr_start(expr).offset;
  }
}

static void note_extent(void *ctx, const MsExpr *expr) {
  uint32_t *end = ctx;
  if (expr->end.offset > *end) *end = expr->end.offset;
}

typedef struct Enclosing { uint32_t at; bool inside; } Enclosing;

static void note_enclosing(void *ctx, const MsStmt *stmt) {
  Enclosing *scan = ctx;
  const MsStmts body = stmt->kind == MS_S_WHILE ? stmt->u.loop.body : stmt->kind == MS_S_FOR ? stmt->u.each.body : (MsStmts){0};
  if (scan->inside || body.len == 0 || stmt->pos.offset >= scan->at) return;
  uint32_t end = 0;
  ms_walk_block(&(MsVisitor){.ctx = &end, .expr = note_extent}, body);
  scan->inside = end > scan->at;
}

static bool last_use_outside_loops(const Uses *pass, MsParams params, MsStmts body, const MsStmt *loop, const MsExpr *iter) {
  uint32_t local = 0;
  (void)ms_own_is_local(pass->facts, iter->id, &local);
  LastRead reads = {.pass = pass, .local = local};
  ms_walk_callable(&(MsVisitor){.ctx = &reads, .expr = note_last_read}, params, body);
  if (reads.last != ms_expr_start(iter).offset) return false;
  Enclosing enclosing = {.at = loop->pos.offset};
  ms_walk_callable(&(MsVisitor){.ctx = &enclosing, .stmt = note_enclosing}, params, body);
  return !enclosing.inside;
}

static void consume_loops(void *ctx, const MsStmt *stmt) {
  Uses *pass = ctx;
  const MsExpr *iter = stmt->kind == MS_S_FOR ? stmt->u.each.iter : NULL;
  uint32_t local = 0;
  if (iter == NULL || !ms_own_is_local(pass->facts, stmt->id, &local) || !ms_own_is_name(iter) || !place_root(pass, iter)) {
    return;
  }
  const MsTyTable *types = &pass->program->types;
  const MsTy list = ms_facts_type(pass->facts, iter->id);
  if (list == MS_TY_NONE || !ms_ty_is(types, list, MS_BUILTIN_List) || ms_ty_arg_count(types, list) != 1 ||
      ms_class_of(pass->classes, ms_ty_args(types, list)[0]) == MS_CLASS_COPY) {
    return;
  }
  Moved moved = {.pass = pass, .local = local};
  ms_walk_block(&(MsVisitor){.ctx = &moved, .expr = find_moved_loop_name}, stmt->u.each.body);
  const bool resource = ms_check_holds_resource(pass->program, ms_ty_args(types, list)[0]);
  const bool owned = resource || ms_own_is_local(pass->facts, iter->id, NULL);
  if ((moved.found && owned) || (resource && last_use_outside_loops(pass, pass->params, pass->body, stmt, iter))) {
    set_use(pass, iter->id, MS_USE_MOVE);
  }
}

static void prep_stmt(void *ctx, const MsStmt *stmt) {
  Uses *pass = ctx;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.is_mutable && stmt->u.bind.pattern->kind == MS_P_NAME) ms_bind_id_list_push(&pass->vars, stmt->u.bind.pattern->id);
  collect_views(ctx, stmt); note_swap_stmt(ctx, stmt);
}

/* `var x = a.b`, a field path of a `var` binding that owns memory and holds no resource: `x` borrows the field
 * exclusively and names it in place, so nothing moves out of `a`. */
static bool borrows_var_field(const Uses *pass, const MsStmt *stmt) {
  const MsExpr *value = stmt->u.bind.value, *at = value;
  if (!stmt->u.bind.is_mutable || value->kind != MS_E_MEMBER) return false;
  for (; at->kind == MS_E_MEMBER; at = at->u.member.left) {
    const MsRef *ref = ms_facts_ref(pass->facts, at->id);
    if (ref == NULL || ref->kind != MS_REF_FIELD) return false;
  }
  uint32_t binding = 0;
  return ms_own_is_name(at) && ms_bind_of(pass->facts, at->id, &binding) && ms_bind_id_list_contains(&pass->vars, binding) &&
         ms_class_owns_memory(pass->facts, pass->classes, value) && !ms_own_is_copy_expr(pass->classes, pass->facts, value) &&
         !ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, value->id));
}
static void prep_expr(void *ctx, const MsExpr *expr) { borrow_expr(ctx, expr); note_swap_expr(ctx, expr); }
/* The first run's `prep_expr` for a callable, which also records the nodes its skip tests read. */
static void prep_first_expr(void *ctx, const MsExpr *expr) {
  Uses *pass = ctx;
  if (expr->kind == MS_E_CALL || expr->kind == MS_E_MEMBER) {
    ms_expr_ptr_list_push(&pass->skips->nodes, expr);
  }
  prep_expr(ctx, expr);
}

/* Whether `expr` reads what the escape pass decided after the first run: a method value that escapes, which takes
 * its receiver with it. A callable with none is marked the same as before. */
static void note_escape_input(void *ctx, const MsExpr *expr) {
  Uses *pass = ctx;
  pass->dirty = pass->dirty || (expr->kind == MS_E_MEMBER && ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE &&
                                ms_own_is_method_value(pass->facts, expr));
}

static bool consume_enter_stmt(void *ctx, const MsStmt *stmt) {
  if (stmt->kind != MS_S_FOR) return false;
  const MsVisitor v = {.ctx = ctx, .expr = consume_scrutinees, .enter_stmt = consume_enter_stmt};
  ms_walk_expr(&v, stmt->u.each.iter);
  ms_walk_block(&v, stmt->u.each.body);
  consume_loops(ctx, stmt);
  return true;
}

/* Whether `expr` meets what the reporting pass needs before it can report it: a field of a call whose result is
 * borrowed, or `.clone()` of a value that looks at another. Most callables have neither, so the reporting pass skips
 * them after this one light walk. */
static void note_reportable(void *ctx, const MsExpr *expr) {
  Uses *pass = ctx;
  const MsCall *fact = NULL;
  const MsExpr *owner = NULL;
  if (expr->kind == MS_E_MEMBER && call_field_owner(pass, expr, &fact, &owner) &&
      ms_own_result_is_borrowed(pass->program, fact->callee.decl.module, fact->callee.decl.node)) {
    pass->dirty = true;
  }
  const MsExpr *callee = expr->kind == MS_E_CALL ? expr->u.call.callee : NULL;
  if (callee != NULL && var_interface_place(pass, expr)) pass->dirty = true;
  if (callee != NULL && expr->u.call.args.len == 0 && callee->kind == MS_E_MEMBER &&
      ms_span_is_text(ms_names_span(pass->names, callee->u.member.name), "clone") &&
      ms_own_look_record(pass->program, ms_facts_type(pass->facts, callee->u.member.left->id)) &&
      ms_own_look_record(pass->program, ms_facts_type(pass->facts, expr->id))) {
    pass->dirty = true;
  }
}

static void mark_callable(void *ctx, const MsOwnCallable *c) {
  Uses *pass = ctx;
  const uint32_t at = pass->callable++;
  if (!pass->first) {
    const SkipNodes *skips = pass->skips;
    /* every run enumerates the callables the first run recorded, in the same order */
    if (at >= skips->ends.len) ms_fatal(MS_FATAL_INVARIANT, "a uses run met a callable the first run did not record");
    pass->dirty = false;
    for (uint32_t i = at == 0 ? 0 : skips->ends.ptr[at - 1]; i < skips->ends.ptr[at]; i++) {
      if (pass->report) note_reportable(pass, skips->nodes.ptr[i]);
      else note_escape_input(pass, skips->nodes.ptr[i]);
    }
    if (!pass->dirty) return;
  }
  pass->params = c->params;
  pass->body = c->body;
  pass->ref_result = c->func != NULL && c->func->result != NULL && c->func->result->is_ref;
  pass->ref_payload = c->func != NULL && c->func->result != NULL && c->func->result->kind == MS_TYPE_NAMED && c->func->result->args.len == 1 &&
                      c->func->result->args.ptr[0]->is_ref;
  pass->vars.len = 0;
  if (c->method != NULL && c->method->mutating) ms_bind_id_list_push(&pass->vars, c->node);
  for (uint32_t i = 0; i < c->params.len; i++) if (c->params.ptr[i]->is_mutable) ms_bind_id_list_push(&pass->vars, c->params.ptr[i]->id);
  pass->arms.len = 0; pass->moved.len = 0; pass->swapped.len = 0; pass->swaps.len = 0;
  pass->moving = ms_own_moving_mask(pass->facts, c->params, c->consuming);
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = prep_stmt, .expr = pass->first ? prep_first_expr : prep_expr},
                   c->params, c->body);
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = visit_stmt, .expr = visit_expr,
                                .leave_expr = pass->report ? NULL : note_moved_names},
                   c->params, c->body);
  if (!pass->report) {
    ms_walk_callable(&(MsVisitor){.ctx = pass, .expr = consume_scrutinees, .enter_stmt = consume_enter_stmt}, c->params, c->body);
  }
  if (pass->first) ms_word_list_push(&pass->skips->ends, (uint32_t)pass->skips->nodes.len);
}

static void run_uses(MsCheckProgram *program, MsClassifier *classes, uint32_t module, bool report, bool first, MsUsesSkips *skips) {
  Uses pass = {.program = program, .module = module, .report = report, .classes = classes,
               .skips = &skips->module, .first = first,
               .facts = &program->modules.ptr[module].facts, .names = program->names, .assigned = UINT32_MAX};
  if (pass.facts->uses == NULL) return;
  const MsModule *tree = program->modules.ptr[module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, mark_callable, &pass)) {
      ms_walk_decl(&(MsVisitor){.ctx = &pass, .stmt = prep_stmt, .expr = prep_expr}, tree->decls[i]);
      ms_walk_decl(&(MsVisitor){.ctx = &pass, .stmt = visit_stmt, .expr = visit_expr}, tree->decls[i]);
    }
  }
  ms_bind_id_list_free(&pass.arms); ms_bind_id_list_free(&pass.vars); ms_bind_id_list_free(&pass.moved);
  ms_bind_id_list_free(&pass.swapped); swap_cand_list_free(&pass.swaps);
}

/* ---- parameters a body keeps ---- */

typedef struct TakenScan {
  const MsFacts *facts;
  MsNode param_nodes[64];
  uint32_t count;
  uint64_t closed_eligible, open_eligible, found;
} TakenScan;

static uint64_t param_bit(const TakenScan *scan, const MsExpr *expr) {
  const MsRef *ref = ms_own_is_name(expr) ? ms_facts_ref(scan->facts, expr->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_PARAM) return 0;
  for (uint32_t i = 0; i < scan->count; i++) if (scan->param_nodes[i] == ref->decl.node) return UINT64_C(1) << i;
  return 0;
}

static void taken_scan_expr(void *ctx, const MsExpr *expr) {
  TakenScan *scan = ctx;
  const uint64_t all = scan->closed_eligible | scan->open_eligible;
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE) {
    scan->found |= param_bit(scan, expr->u.bin.left) & all;
  }
  if (expr->kind == MS_E_CALL && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE && expr->u.call.callee->kind == MS_E_MEMBER) {
    scan->found |= param_bit(scan, expr->u.call.callee->u.member.left) & all;
  }
  if (scan->closed_eligible != 0 && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE) {
    scan->found |= param_bit(scan, expr) & scan->closed_eligible;
    if (expr->kind == MS_E_MEMBER) scan->found |= param_bit(scan, ms_own_member_root(expr->u.member.left)) & scan->closed_eligible;
  }
  if (scan->open_eligible != 0 && expr->kind == MS_E_CALL) {
    const MsRef *callee = ms_facts_ref(scan->facts, expr->u.call.callee->id);
    for (uint32_t i = 0; callee != NULL && (callee->kind == MS_REF_TYPE || callee->kind == MS_REF_CASE) &&
                         i < expr->u.call.args.len; i++) {
      scan->found |= param_bit(scan, expr->u.call.args.ptr[i].value) & scan->open_eligible;
    }
  }
}

static void taken_scan_stmt(void *ctx, const MsStmt *stmt) {
  TakenScan *scan = ctx;
  const MsExpr *value = stmt->kind == MS_S_BIND ? stmt->u.bind.value : stmt->kind == MS_S_ASSIGN ? stmt->u.assign.value : NULL;
  scan->found |= param_bit(scan, value) & scan->closed_eligible;
}

/* The parameters the body keeps although the signature does not say `move`: a resource or a generic value it returns,
 * binds, stores or hands to a `move` parameter. A `var` parameter and a callback have their own checks. */
static uint64_t mask_of(MsCheckProgram *program, const MsFacts *facts, MsParams params, MsStmts body) {
  TakenScan scan = {.facts = facts, .count = params.len < 64 ? params.len : 64};
  for (uint32_t i = 0; i < scan.count; i++) {
    const MsParam *param = params.ptr[i];
    scan.param_nodes[i] = param->id;
    const MsTy ty = ms_facts_type(facts, param->id);
    if (param->moving || param->is_mutable || !ms_own_is_param(facts, param->id, NULL) || ty == MS_TY_NONE ||
        ms_ty_kind(&program->types, ty) == MS_TY_FUNCTION ||
        (ms_ty_kind(&program->types, ty) != MS_TY_VARIABLE && !ms_ty_has_variable(&program->types, ty) &&
         !ms_check_holds_resource(program, ty))) {
      continue;
    }
    const bool open = ms_ty_kind(&program->types, ty) == MS_TY_VARIABLE ||
                      (ms_ty_has_variable(&program->types, ty) && !ms_check_holds_resource(program, ty));
    if (open) scan.open_eligible |= UINT64_C(1) << i;
    else scan.closed_eligible |= UINT64_C(1) << i;
  }
  if (scan.closed_eligible == 0 && scan.open_eligible == 0) return 0;
  ms_walk_callable(&(MsVisitor){.ctx = &scan, .stmt = scan.closed_eligible != 0 ? taken_scan_stmt : NULL, .expr = taken_scan_expr},
                   params, body);
  return scan.found;
}

typedef struct TakenCtx { MsCheckProgram *program; uint32_t module; } TakenCtx;

static void report_taken_callable(void *ctx, const MsOwnCallable *c) {
  const TakenCtx *tc = ctx;
  const MsFacts *facts = &tc->program->modules.ptr[tc->module].facts;
  if (c->method != NULL || !c->func->external) {
    for (uint32_t i = 0; i < c->params.len; i++) {
      const MsParam *p = c->params.ptr[i];
      const MsTy ty = ms_facts_type(facts, p->id);
      if (p->holding && ty != MS_TY_NONE && ms_ty_kind(&tc->program->types, ty) == MS_TY_FUNCTION) {
        ms_own_reportf(tc->program, tc->module, p->pos, MS_CHECK_TYPE,
                       "`&fn` does not exist, so `%N` takes no `hold`; write `%N fn(...) Type` (or `move` if the body keeps it)",
                       p->name, p->name);
      }
    }
  }
  const uint64_t mask = mask_of(tc->program, facts, c->params, c->body);
  for (uint32_t i = 0; mask != 0 && i < c->params.len && i < 64; i++) {
    const MsParam *p = c->params.ptr[i];
    if (!ms_own_bit(mask, i)) continue;
    ms_own_reportf(tc->program, tc->module, p->pos, MS_CHECK_TYPE,
                   "the body keeps `%N`, so the signature must say so: write `move %N Type` so the caller hands it over at its last use",
                   p->name, p->name);
  }
}

/* ---- public entry points ---- */

MsUsesSkips *ms_own_uses_infer(MsCheckProgram *program, MsClassifier *classes, uint32_t module) {
  MsUsesSkips *skips = ms_alloc_zeroed(sizeof *skips);
  run_uses(program, classes, module, false, true, skips);
  ms_own_escapes(program, module);
  run_uses(program, classes, module, false, false, skips);
  return skips;
}

void ms_own_uses_taken(MsCheckProgram *program, uint32_t module) {
  TakenCtx tc = {.program = program, .module = module};
  ms_own_module_callables(program->modules.ptr[module].tree, MS_OWN_CALL_DEFERRED, report_taken_callable, &tc);
}

void ms_own_uses_report(MsCheckProgram *program, MsClassifier *classes, uint32_t module, MsUsesSkips *skips) {
  run_uses(program, classes, module, true, false, skips);
  ms_expr_ptr_list_free(&skips->module.nodes);
  ms_word_list_free(&skips->module.ends);
  ms_free(skips);
}
