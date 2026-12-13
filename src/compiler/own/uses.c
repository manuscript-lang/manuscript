/* compiler/own/uses.c: marks each use as a borrow, move or clone from callee signatures, and checks that a body
 * keeps only the parameters its own signature marks `move`. */
#include "compiler/own/own_internal.h"
#include "compiler/check/properties.h"

enum { SWAP_LOCAL = 1, SWAP_PLACE = 2, SWAP_PENDING = 3 };
typedef struct SwapCand { const MsExpr *expr; uint32_t key; uint8_t state; } SwapCand;
MS_LIST_DEFINE(SwapCandList, swap_cand_list, SwapCand)

typedef struct Uses {
  MsCheckProgram *program; uint32_t module, assigned;
  bool report, ref_payload, ref_result;
  MsClassifier *classes; MsFacts *facts; const MsNames *names;
  MsParams params; MsStmts body; uint64_t moving;
  SwapCandList swaps; MsBindIdList swapped, moved, arms, vars;
} Uses;

static bool place_root(const Uses *p, const MsExpr *e) {
  const MsExpr *at = ms_own_member_root(e); uint32_t b = 0;
  return ms_own_is_name(at) && ms_bind_of(p->facts, at->id, &b);
}
static bool fresh_scrutinee(const MsExpr *e) { return e->kind == MS_E_CALL || (ms_own_is_try(e) && e->u.bin.left->kind == MS_E_CALL); }
static bool owned_name(const Uses *p, const MsExpr *s) {
  if (fresh_scrutinee(s)) return true;
  uint32_t local = 0;
  return ms_own_is_name(s) && (ms_own_is_local(p->facts, s->id, NULL) || (ms_own_is_param(p->facts, s->id, &local) && ms_own_bit(p->moving, local)));
}
static bool is_view(const Uses *p, const MsExpr *e) {
  uint32_t local = 0;
  return ms_own_is_local(p->facts, ms_own_member_root(e)->id, &local) && ms_bind_id_list_contains(&p->arms, local);
}
static bool part_of_fresh_call(const Uses *p, const MsExpr *e) {
  const MsExpr *at = ms_own_member_root(e);
  return at != e && ms_own_is_nullable_or(p->program, p->facts, at) && ms_own_is_name(at->u.bin.left) && place_root(p, at->u.bin.left);
}
static bool stored_param(const Uses *p, const MsExpr *e) {
  const MsTy ty = ms_own_is_name(e) && ms_own_is_param(p->facts, e->id, NULL) ? ms_facts_type(p->facts, e->id) : MS_TY_NONE;
  return ty != MS_TY_NONE && ms_ty_kind(&p->program->types, ty) == MS_TY_VARIABLE;
}
static bool call_field_owner(const Uses *p, const MsExpr *e, const MsCall **out_fact, const MsExpr **out_owner) {
  const MsExpr *root = ms_own_member_root(e);
  if (e->kind != MS_E_MEMBER || root->kind != MS_E_CALL) return false;
  const MsCall *fact = ms_facts_call(p->facts, root->id);
  if (fact == NULL || !ms_own_is_fn_or_method(fact->callee.kind) || ms_own_is_copy_expr(p->classes, p->facts, e)) return false;
  *out_fact = fact;
  const MsExpr *recv = ms_own_call_receiver(root);
  *out_owner = recv != NULL && fact->callee.kind == MS_REF_METHOD ? recv : (root->u.call.args.len != 0 ? root->u.call.args.ptr[0].value : NULL);
  return true;
}
static bool moves_out_of_borrowed_result(const Uses *p, const MsExpr *e) {
  const MsCall *fact = NULL; const MsExpr *owner = NULL; uint32_t local = 0;
  if (!call_field_owner(p, e, &fact, &owner) || !ms_own_result_is_borrowed(p->program, fact->callee.decl.module, fact->callee.decl.node)) return false;
  if ((owner != NULL && owner->kind == MS_E_CALL) || (ms_own_is_name(owner) && ms_own_is_local(p->facts, owner->id, &local) && local == p->assigned)) return false;
  ms_own_reportf(p->program, p->module, e->pos, MS_CHECK_TYPE,
                 "this field belongs to a borrowed call result, which keeps owning it; use the field in place, bind the whole result and read the field from that, or `move` the owner");
  return true;
}
static bool field_of_assigned_owner(const Uses *p, const MsExpr *e) {
  const MsCall *fact = NULL; const MsExpr *owner = NULL; uint32_t local = 0;
  return p->assigned != UINT32_MAX && call_field_owner(p, e, &fact, &owner) && ms_own_is_name(owner) && ms_own_is_local(p->facts, owner->id, &local) && local == p->assigned;
}
static void set_use(Uses *p, MsNode id, uint8_t use) { if (id < p->facts->node_count) p->facts->uses[id] = use; }

static bool payload_of_owner(Uses *p, const MsExpr *e) {
  if (e->kind != MS_E_CALL || ms_own_native_get(p->program, p->facts, e) != MS_NATIVE_GET_PAYLOAD) return false;
  const MsExpr *recv = e->u.call.callee->u.member.left;
  if (!ms_own_is_name(recv) || !place_root(p, recv) || ms_own_is_copy_expr(p->classes, p->facts, e)) return false;
  set_use(p, e->id, MS_USE_MOVE);
  return true;
}

static void mark_move(Uses *p, const MsExpr *e) {
  if (e == NULL || ms_own_stored_borrow(p->facts, e)) return;
  if (ms_own_is_try(e)) { if (ms_own_is_name(e->u.bin.left) && place_root(p, e->u.bin.left)) set_use(p, e->id, MS_USE_MOVE); return; }
  if (e->kind == MS_E_BINARY && e->op == MS_B_OR) {
    const MsExpr *named = e->u.bin.left;
    if (named->kind == MS_E_CALL) { (void)payload_of_owner(p, named); return; }
    if (ms_own_is_name(named) && place_root(p, named) && !ms_own_is_copy_expr(p->classes, p->facts, e) &&
        ms_ty_is(&p->program->types, ms_facts_type(p->facts, named->id), MS_BUILTIN_Nullable)) { set_use(p, e->id, MS_USE_MOVE); set_use(p, named->id, MS_USE_MOVE); }
    return;
  }
  if (e->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < e->u.match.arms.len; i++) if (e->u.match.arms.ptr[i]->from_if && e->u.match.arms.ptr[i]->value != NULL) mark_move(p, e->u.match.arms.ptr[i]->value);
    return;
  }
  if (p->report) (void)moves_out_of_borrowed_result(p, e);
  if (field_of_assigned_owner(p, e)) { set_use(p, e->id, MS_USE_MOVE); return; }
  if (!(e->kind == MS_E_MEMBER && part_of_fresh_call(p, e)) && ((e->kind != MS_E_NAME && e->kind != MS_E_MEMBER) || !place_root(p, e) || is_view(p, e))) return;
  if (!ms_own_is_copy_expr(p->classes, p->facts, e)) set_use(p, e->id, MS_USE_MOVE);
}

static bool arms_view_borrowed_params(const Uses *p, const MsExpr *e) {
  bool yields = false;
  for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
    const MsExpr *v = e->u.match.arms.ptr[i]->value; uint32_t local = 0;
    if (v == NULL) continue;
    if (!ms_own_is_name(v) || !ms_own_is_param(p->facts, v->id, &local) || ms_own_bit(p->moving, local)) return false;
    yields = true;
  }
  return yields;
}

static void visit_call(Uses *p, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (call->u.call.args.len == 0 && callee->kind == MS_E_MEMBER && ms_span_is_text(ms_names_span(p->names, callee->u.member.name), "clone")) {
    const MsExpr *recv = callee->u.member.left;
    if (p->report && ms_own_look_record(p->program, ms_facts_type(p->facts, recv->id)) && ms_own_look_record(p->program, ms_facts_type(p->facts, call->id))) {
      ms_own_reportf(p->program, p->module, call->pos, MS_CHECK_TYPE,
                     "a value with a `&` field looks at another value, so it has no copy of its own; read its parts in place, or copy only the part you need, such as its items");
    }
    if ((recv->kind == MS_E_NAME || recv->kind == MS_E_MEMBER) && place_root(p, recv)) set_use(p, recv->id, MS_USE_CLONE);
    return;
  }
  const MsCall *fact = ms_facts_call(p->facts, call->id);
  const bool ctor = ms_bind_is_constructor(p->facts, call);
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *v = call->u.call.args.ptr[i].value; uint32_t arg_idx = 0;
    const MsCallArg *arg = fact == NULL ? NULL : ms_own_call_arg_for(fact, v, &arg_idx);
    if (p->report && arg != NULL && (arg->flags & MS_PARAM_VAR) != 0 && (v->kind == MS_E_NAME || v->kind == MS_E_MEMBER) &&
        ms_facts_conversion_of(p->facts, v->id, MS_CONV_INTERFACE_VIEW) != NULL) {
      ms_own_reportf(p->program, p->module, v->pos, MS_CHECK_TYPE,
                     "an interface holds a copy of a concrete value, so a `var` interface parameter cannot change this place; pass a value that already has the interface type, or take the parameter without `var`");
    }
    if (ctor && stored_param(p, v)) set_use(p, v->id, MS_USE_MOVE);
    if (arg != NULL && ms_own_look_field(p->program, fact, arg_idx)) continue;
    const bool part = (p->ref_result || p->ref_payload) && fact != NULL && fact->callee.kind == MS_REF_CASE && (v->kind == MS_E_NAME || v->kind == MS_E_MEMBER);
    if (!part && (ctor || (arg != NULL && (arg->flags & MS_PARAM_MOVE) != 0))) mark_move(p, v);
  }
  if (fact != NULL && fact->arg_count != 0 && callee->kind == MS_E_MEMBER && fact->args[0].source == MS_ARG_WRITTEN &&
      fact->args[0].node.node == callee->u.member.left->id &&
      ((fact->args[0].flags & MS_PARAM_MOVE) != 0 || ms_own_consuming_method(p->program, &fact->callee))) {
    mark_move(p, callee->u.member.left);
  }
}

static void visit_expr(void *ctx, const MsExpr *e) {
  Uses *p = ctx;
  switch ((MsExprKind)e->kind) {
  case MS_E_LIST: for (uint32_t i = 0; i < e->u.list.len; i++) mark_move(p, e->u.list.ptr[i]); return;
  case MS_E_MAP: for (uint32_t i = 0; i < e->u.map.len; i++) { mark_move(p, e->u.map.ptr[i].key); mark_move(p, e->u.map.ptr[i].value); } return;
  case MS_E_CALL: visit_call(p, e); return;
  case MS_E_MATCH: for (uint32_t i = 0; fresh_scrutinee(e->u.match.scrutinee) && i < e->u.match.arms.len; i++) mark_move(p, e->u.match.arms.ptr[i]->value); return;
  case MS_E_MEMBER: {
    const MsTy rty = ms_facts_type(p->facts, e->u.member.left->id);
    if (ms_own_is_method_value(p->facts, e) && ms_facts_use(p->facts, e->id) == MS_USE_MOVE &&
        (ms_check_holds_resource(p->program, rty) || ms_class_holds_memory(p->classes, rty))) {
      if (!p->report) (void)moves_out_of_borrowed_result(p, e->u.member.left);
      mark_move(p, e->u.member.left);
    }
    return;
  }
  default: return;
  }
}

static bool owns_place(const Uses *p, const MsExpr *cond) {
  const MsRef *ref = ms_own_is_name(cond) ? ms_facts_ref(p->facts, cond->id) : NULL;
  if (ref != NULL && ref->kind == MS_REF_PARAM && !(ref->local < 32 && (p->moving >> ref->local & 1u) != 0)) return false;
  if (ms_check_holds_resource(p->program, ms_facts_type(p->facts, cond->id))) return true;
  return ref != NULL && (ref->kind == MS_REF_LOCAL || (ref->kind == MS_REF_PARAM && ref->local < 32 && (p->moving >> ref->local & 1u) != 0));
}
static const MsExpr *bound_local_source(const Uses *p, const MsExpr *v) {
  if (ms_own_is_name(v)) return v;
  const MsExpr *callee = v->kind == MS_E_CALL ? v->u.call.callee : NULL;
  return callee != NULL && v->u.call.args.len == 0 && callee->kind == MS_E_MEMBER && ms_own_is_name(callee->u.member.left) &&
                 ms_span_is_text(ms_names_span(p->names, callee->u.member.name), "get") ? callee->u.member.left : NULL;
}
static bool binds_assigned_local(const Uses *p, const MsExpr *e) {
  const MsExpr *src = e->kind == MS_E_MEMBER ? e : bound_local_source(p, e);
  return src != NULL && ms_bind_id_list_contains(&p->swapped, src->id);
}

typedef struct LastRead { const Uses *p; uint32_t local, last; } LastRead;
static void note_last_read(void *ctx, const MsExpr *e) {
  LastRead *s = ctx; uint32_t local = 0;
  if (ms_own_is_name(e) && ms_own_is_local(s->p->facts, e->id, &local) && local == s->local && ms_expr_start(e).offset >= s->last) s->last = ms_expr_start(e).offset;
}
static bool last_use_outside_loops(const Uses *p, MsParams params, MsStmts body, const MsStmt *loop, const MsExpr *iter) {
  uint32_t local = 0; (void)ms_own_is_local(p->facts, iter->id, &local);
  LastRead reads = {.p = p, .local = local};
  ms_walk_callable(&(MsVisitor){.ctx = &reads, .expr = note_last_read}, params, body);
  return reads.last == ms_expr_start(iter).offset && !ms_own_loop_holds(body, loop->pos.offset, loop->pos.offset, true);
}

static bool hands_payload_on(const Uses *p, const MsStmt *s) {
  const MsExpr *cond = s->u.branch.cond;
  return ms_check_holds_resource(p->program, ms_facts_type(p->facts, cond->id)) || !ms_own_is_name(cond) ||
         !ms_own_is_local(p->facts, cond->id, NULL) || last_use_outside_loops(p, p->params, p->body, s, cond);
}
static bool hands_whole_value(const Uses *p, const MsStmt *s) {
  return s->u.bind.pattern->kind == MS_P_TYPE && ms_own_is_name(s->u.bind.value) &&
         (!s->u.bind.is_mutable || ms_check_holds_resource(p->program, ms_facts_type(p->facts, s->u.bind.value->id)));
}
static void mark_returned(void *ctx, const MsExpr *v) {
  Uses *p = ctx;
  if (!(p->ref_result && (v->kind == MS_E_NAME || v->kind == MS_E_MEMBER))) mark_move(p, v);
  (void)payload_of_owner(p, v);
}
static bool borrows_var_field(const Uses *p, const MsStmt *s) {
  const MsExpr *v = s->u.bind.value, *at = v;
  if (!s->u.bind.is_mutable || v->kind != MS_E_MEMBER) return false;
  for (; at->kind == MS_E_MEMBER; at = at->u.member.left) {
    const MsRef *ref = ms_facts_ref(p->facts, at->id);
    if (ref == NULL || ref->kind != MS_REF_FIELD) return false;
  }
  uint32_t b = 0;
  return ms_own_is_name(at) && ms_bind_of(p->facts, at->id, &b) && ms_bind_id_list_contains(&p->vars, b) &&
         !ms_own_is_copy_expr(p->classes, p->facts, v) && !ms_check_holds_resource(p->program, ms_facts_type(p->facts, v->id));
}

static void visit_stmt(void *ctx, const MsStmt *s) {
  Uses *p = ctx;
  if (s->kind == MS_S_RETURN) ms_each_returned(s->u.expr, mark_returned, p);
  else if (s->kind == MS_S_BIND && s->u.bind.pattern->kind == MS_P_NAME && borrows_var_field(p, s)) set_use(p, s->u.bind.value->id, MS_USE_BORROW);
  else if (s->kind == MS_S_BIND && s->u.bind.pattern->kind == MS_P_NAME && (s->u.bind.is_mutable || binds_assigned_local(p, s->u.bind.value))) {
    mark_move(p, s->u.bind.is_mutable ? s->u.bind.value : (s->u.bind.value->kind == MS_E_MEMBER ? s->u.bind.value : bound_local_source(p, s->u.bind.value)));
  } else if (s->kind == MS_S_BIND && hands_whole_value(p, s)) mark_move(p, s->u.bind.value);
  else if (s->kind == MS_S_BIND && s->u.bind.pattern->kind == MS_P_NAME &&
           (s->u.bind.value->kind == MS_E_MATCH || (s->u.bind.value->kind == MS_E_BINARY && s->u.bind.value->op == MS_B_OR))) {
    if (s->u.bind.value->kind != MS_E_MATCH || !arms_view_borrowed_params(p, s->u.bind.value)) mark_move(p, s->u.bind.value);
  } else if (s->kind == MS_S_ASSIGN && !s->u.assign.has_compound) {
    uint32_t local = 0;
    p->assigned = !s->u.assign.member_target && ms_own_is_local(p->facts, s->id, &local) ? local : UINT32_MAX;
    mark_move(p, s->u.assign.value);
    p->assigned = UINT32_MAX;
  } else if (s->kind == MS_S_IF && s->u.branch.binding != NULL && s->u.branch.binding->kind == MS_P_NAME &&
             !s->u.branch.is_mutable && owns_place(p, s->u.branch.cond) && hands_payload_on(p, s)) {
    mark_move(p, s->u.branch.cond);
  }
}

static void add_view_name(void *ctx, const MsPattern *n) {
  Uses *p = ctx; uint32_t local = 0;
  if (ms_own_is_local(p->facts, n->id, &local)) ms_bind_id_list_push(&p->arms, local);
}
static bool same_place(const Uses *p, const MsExpr *a, const MsExpr *b) {
  if (a->kind != b->kind) return false;
  if (a->kind == MS_E_NAME) {
    const MsRef *l = ms_facts_ref(p->facts, a->id), *r = ms_facts_ref(p->facts, b->id);
    return l != NULL && r != NULL && l->kind == r->kind && l->local == r->local;
  }
  return a->kind == MS_E_MEMBER && a->u.member.name == b->u.member.name && same_place(p, a->u.member.left, b->u.member.left);
}
static uint32_t swap_key(const MsRef *ref) {
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM)) return UINT32_MAX;
  return ref->kind == MS_REF_PARAM ? ref->local | UINT32_C(0x40000000) : ref->local;
}

static void prep_stmt(void *ctx, const MsStmt *s) {
  Uses *p = ctx;
  if (s->kind == MS_S_BIND) {
    if (s->u.bind.is_mutable && s->u.bind.pattern->kind == MS_P_NAME) ms_bind_id_list_push(&p->vars, s->u.bind.pattern->id);
    if (s->u.bind.pattern->kind == MS_P_NAME && ms_own_is_try(s->u.bind.value) && ms_own_is_name(s->u.bind.value->u.bin.left) && !owns_place(p, s->u.bind.value->u.bin.left)) {
      ms_walk_pattern(s->u.bind.pattern, add_view_name, p);
    }
    const bool handed = hands_whole_value(p, s) && place_root(p, s->u.bind.value) && !is_view(p, s->u.bind.value) && !ms_own_is_copy_expr(p->classes, p->facts, s->u.bind.value);
    if (s->u.bind.pattern->kind != MS_P_NAME && !handed && (s->u.bind.value->kind == MS_E_NAME || s->u.bind.value->kind == MS_E_MEMBER)) {
      ms_walk_pattern(s->u.bind.pattern, add_view_name, p);
    }
    if (!s->u.bind.is_mutable && s->u.bind.pattern->kind == MS_P_NAME) {
      if (s->u.bind.value->kind == MS_E_MEMBER && place_root(p, s->u.bind.value)) {
        swap_cand_list_push(&p->swaps, (SwapCand){s->u.bind.value, swap_key(ms_facts_ref(p->facts, s->u.bind.pattern->id)), SWAP_PLACE});
      } else {
        const MsExpr *src = bound_local_source(p, s->u.bind.value);
        const uint32_t k = src == NULL ? UINT32_MAX : swap_key(ms_facts_ref(p->facts, src->id));
        if (k != UINT32_MAX) swap_cand_list_push(&p->swaps, (SwapCand){src, k, SWAP_LOCAL});
      }
    }
  } else if (s->kind == MS_S_IF && s->u.branch.binding != NULL && s->u.branch.binding->kind == MS_P_NAME &&
             !s->u.branch.is_mutable && ms_own_is_name(s->u.branch.cond) && owns_place(p, s->u.branch.cond) && !hands_payload_on(p, s)) {
    ms_walk_pattern(s->u.branch.binding, add_view_name, p);
  } else if (s->kind == MS_S_ASSIGN && !s->u.assign.has_compound) {
    if (s->u.assign.member_target) {
      for (size_t i = 0; i < p->swaps.len; i++) if (p->swaps.ptr[i].state == SWAP_PLACE && same_place(p, p->swaps.ptr[i].expr, s->u.assign.target)) p->swaps.ptr[i].state = SWAP_PENDING;
    } else {
      const uint32_t k = swap_key(ms_facts_ref(p->facts, s->id));
      for (size_t i = 0; k != UINT32_MAX && i < p->swaps.len; i++) if (p->swaps.ptr[i].state == SWAP_LOCAL && p->swaps.ptr[i].key == k) { ms_bind_id_list_push(&p->swapped, p->swaps.ptr[i].expr->id); p->swaps.ptr[i].state = 0; }
    }
  }
}

static void prep_expr(void *ctx, const MsExpr *e) {
  Uses *p = ctx; uint32_t b = 0;
  if (ms_own_is_name(e) && ms_bind_of(p->facts, e->id, &b)) set_use(p, e->id, MS_USE_BORROW);
  for (uint32_t arm = 0; e->kind == MS_E_MATCH && !owned_name(p, e->u.match.scrutinee) && arm < e->u.match.arms.len; arm++) {
    const MsArm *one = e->u.match.arms.ptr[arm]; const MsRef *bound = ms_facts_ref(p->facts, one->id);
    for (uint32_t at = 0; bound != NULL && bound->kind == MS_REF_CASE && at < one->bindings.len; at++) ms_bind_id_list_push(&p->arms, bound->local + at);
  }
  for (size_t i = 0; e->kind == MS_E_MEMBER && i < p->swaps.len; i++) {
    if (p->swaps.ptr[i].state == SWAP_PLACE && p->swaps.ptr[i].expr != e && same_place(p, p->swaps.ptr[i].expr, e)) p->swaps.ptr[i].state = 0;
  }
  const uint32_t k = ms_own_is_name(e) ? swap_key(ms_facts_ref(p->facts, e->id)) : UINT32_MAX;
  for (size_t i = 0; k != UINT32_MAX && i < p->swaps.len; i++) {
    SwapCand *c = &p->swaps.ptr[i];
    if (c->key != k) continue;
    if (c->state == SWAP_PENDING) { ms_bind_id_list_push(&p->swapped, c->expr->id); c->state = 0; }
    else if (c->state == SWAP_LOCAL && c->expr->id != e->id) c->state = 0;
  }
}

static void note_moved_names(void *ctx, const MsExpr *e) {
  Uses *p = ctx; uint32_t local = 0;
  if (ms_own_is_name(e) && ms_own_is_local(p->facts, e->id, &local) && p->facts->uses[e->id] == MS_USE_MOVE) ms_bind_id_list_push(&p->moved, local);
}
static void consume_scrutinees(void *ctx, const MsExpr *e) {
  Uses *p = ctx;
  if (e->kind != MS_E_MATCH || !ms_own_is_name(e->u.match.scrutinee) || !owned_name(p, e->u.match.scrutinee)) return;
  for (uint32_t arm = 0; arm < e->u.match.arms.len; arm++) {
    const MsArm *one = e->u.match.arms.ptr[arm]; const MsRef *bound = ms_facts_ref(p->facts, one->id);
    for (uint32_t at = 0; bound != NULL && bound->kind == MS_REF_CASE && at < one->bindings.len; at++) {
      if (ms_bind_id_list_contains(&p->moved, bound->local + at)) {
        set_use(p, e->u.match.scrutinee->id, MS_USE_MOVE);
        uint32_t sl = 0;
        if (ms_own_is_local(p->facts, e->u.match.scrutinee->id, &sl)) ms_bind_id_list_push(&p->moved, sl);
      }
    }
  }
}
static bool consume_enter_stmt(void *ctx, const MsStmt *s) {
  if (s->kind != MS_S_FOR) return false;
  Uses *p = ctx;
  const MsVisitor v = {.ctx = ctx, .expr = consume_scrutinees, .enter_stmt = consume_enter_stmt};
  ms_walk_expr(&v, s->u.each.iter); ms_walk_block(&v, s->u.each.body);
  const MsExpr *iter = s->u.each.iter; uint32_t local = 0;
  if (iter == NULL || !ms_own_is_local(p->facts, s->id, &local) || !ms_own_is_name(iter) || !place_root(p, iter)) return true;
  const MsTy list = ms_facts_type(p->facts, iter->id);
  if (list == MS_TY_NONE || !ms_ty_is(&p->program->types, list, MS_BUILTIN_List) || ms_ty_arg_count(&p->program->types, list) != 1 ||
      ms_class_of(p->classes, ms_ty_args(&p->program->types, list)[0]) == MS_CLASS_COPY) return true;
  const bool res = ms_check_holds_resource(p->program, ms_ty_args(&p->program->types, list)[0]);
  if ((ms_bind_id_list_contains(&p->moved, local) && (res || ms_own_is_local(p->facts, iter->id, NULL))) ||
      (res && last_use_outside_loops(p, p->params, p->body, s, iter))) {
    set_use(p, iter->id, MS_USE_MOVE);
    uint32_t il = 0;
    if (ms_own_is_local(p->facts, iter->id, &il)) ms_bind_id_list_push(&p->moved, il);
  }
  return true;
}

static void mark_callable(void *ctx, const MsOwnCallable *c) {
  Uses *p = ctx;
  p->params = c->params; p->body = c->body;
  p->ref_result = c->func != NULL && c->func->result != NULL && c->func->result->is_ref;
  p->ref_payload = c->func != NULL && c->func->result != NULL && c->func->result->kind == MS_TYPE_NAMED && c->func->result->args.len == 1 && c->func->result->args.ptr[0]->is_ref;
  p->vars.len = p->arms.len = p->moved.len = p->swapped.len = p->swaps.len = 0;
  if (c->method != NULL && c->method->mutating) ms_bind_id_list_push(&p->vars, c->node);
  for (uint32_t i = 0; i < c->params.len; i++) if (c->params.ptr[i]->is_mutable) ms_bind_id_list_push(&p->vars, c->params.ptr[i]->id);
  p->moving = ms_own_moving_mask(p->facts, c->params, c->consuming);
  ms_walk_callable(&(MsVisitor){.ctx = p, .stmt = prep_stmt, .expr = prep_expr}, c->params, c->body);
  ms_walk_callable(&(MsVisitor){.ctx = p, .stmt = visit_stmt, .expr = visit_expr, .leave_expr = note_moved_names}, c->params, c->body);
  ms_walk_callable(&(MsVisitor){.ctx = p, .expr = consume_scrutinees, .enter_stmt = consume_enter_stmt}, c->params, c->body);
}

void ms_own_uses(MsCheckProgram *program, MsClassifier *classes, uint32_t module, bool report) {
  Uses p = {.program = program, .module = module, .report = report, .classes = classes,
            .facts = &program->modules.ptr[module].facts, .names = program->names, .assigned = UINT32_MAX};
  if (p.facts->uses == NULL) return;
  const MsModule *tree = program->modules.ptr[module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, mark_callable, &p)) {
      ms_walk_decl(&(MsVisitor){.ctx = &p, .stmt = prep_stmt, .expr = prep_expr}, tree->decls[i]);
      ms_walk_decl(&(MsVisitor){.ctx = &p, .stmt = visit_stmt, .expr = visit_expr}, tree->decls[i]);
    }
  }
  ms_bind_id_list_free(&p.arms); ms_bind_id_list_free(&p.vars); ms_bind_id_list_free(&p.moved);
  ms_bind_id_list_free(&p.swapped); swap_cand_list_free(&p.swaps);
}

/* ---- parameters a body keeps ---- */

typedef struct TakenScan { const MsFacts *facts; MsNode param_nodes[64]; uint32_t count; uint64_t closed, open, found; } TakenScan;
static uint64_t param_bit(const TakenScan *s, const MsExpr *e) {
  const MsRef *ref = ms_own_is_name(e) ? ms_facts_ref(s->facts, e->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_PARAM) return 0;
  for (uint32_t i = 0; i < s->count; i++) if (s->param_nodes[i] == ref->decl.node) return UINT64_C(1) << i;
  return 0;
}
static void taken_scan_expr(void *ctx, const MsExpr *e) {
  TakenScan *s = ctx; const uint64_t all = s->closed | s->open;
  if (e->kind == MS_E_BINARY && e->op == MS_B_OR && ms_facts_use(s->facts, e->id) == MS_USE_MOVE) s->found |= param_bit(s, e->u.bin.left) & all;
  if (e->kind == MS_E_CALL && ms_facts_use(s->facts, e->id) == MS_USE_MOVE && e->u.call.callee->kind == MS_E_MEMBER) s->found |= param_bit(s, e->u.call.callee->u.member.left) & all;
  if (s->closed != 0 && ms_facts_use(s->facts, e->id) == MS_USE_MOVE) {
    s->found |= param_bit(s, e) & s->closed;
    if (e->kind == MS_E_MEMBER) s->found |= param_bit(s, ms_own_member_root(e->u.member.left)) & s->closed;
  }
  if (s->open != 0 && e->kind == MS_E_CALL) {
    const MsRef *callee = ms_facts_ref(s->facts, e->u.call.callee->id);
    for (uint32_t i = 0; callee != NULL && (callee->kind == MS_REF_TYPE || callee->kind == MS_REF_CASE) && i < e->u.call.args.len; i++) {
      s->found |= param_bit(s, e->u.call.args.ptr[i].value) & s->open;
    }
  }
}
static void taken_scan_stmt(void *ctx, const MsStmt *st) {
  TakenScan *s = ctx;
  const MsExpr *v = st->kind == MS_S_BIND ? st->u.bind.value : st->kind == MS_S_ASSIGN ? st->u.assign.value : NULL;
  s->found |= param_bit(s, v) & s->closed;
}
typedef struct TakenCtx { MsCheckProgram *program; uint32_t module; } TakenCtx;
static void report_taken_callable(void *ctx, const MsOwnCallable *c) {
  const TakenCtx *tc = ctx; const MsFacts *facts = &tc->program->modules.ptr[tc->module].facts;
  if (c->method != NULL || !c->func->external) {
    for (uint32_t i = 0; i < c->params.len; i++) {
      const MsParam *p = c->params.ptr[i]; const MsTy ty = ms_facts_type(facts, p->id);
      if (p->holding && ty != MS_TY_NONE && ms_ty_kind(&tc->program->types, ty) == MS_TY_FUNCTION) {
        ms_own_reportf(tc->program, tc->module, p->pos, MS_CHECK_TYPE, "`&fn` does not exist, so `%N` takes no `hold`; write `%N fn(...) Type` (or `move` if the body keeps it)", p->name, p->name);
      }
    }
  }
  TakenScan scan = {.facts = facts, .count = c->params.len < 64 ? c->params.len : 64};
  for (uint32_t i = 0; i < scan.count; i++) {
    const MsParam *p = c->params.ptr[i]; scan.param_nodes[i] = p->id;
    const MsTy ty = ms_facts_type(facts, p->id);
    if (p->moving || p->is_mutable || !ms_own_is_param(facts, p->id, NULL) || ty == MS_TY_NONE ||
        ms_ty_kind(&tc->program->types, ty) == MS_TY_FUNCTION ||
        (ms_ty_kind(&tc->program->types, ty) != MS_TY_VARIABLE && !ms_ty_has_variable(&tc->program->types, ty) && !ms_check_holds_resource(tc->program, ty))) continue;
    const bool open = ms_ty_kind(&tc->program->types, ty) == MS_TY_VARIABLE || (ms_ty_has_variable(&tc->program->types, ty) && !ms_check_holds_resource(tc->program, ty));
    if (open) scan.open |= UINT64_C(1) << i; else scan.closed |= UINT64_C(1) << i;
  }
  if (scan.closed != 0 || scan.open != 0) {
    ms_walk_callable(&(MsVisitor){.ctx = &scan, .stmt = scan.closed != 0 ? taken_scan_stmt : NULL, .expr = taken_scan_expr}, c->params, c->body);
  }
  for (uint32_t i = 0; scan.found != 0 && i < scan.count; i++) {
    if (ms_own_bit(scan.found, i)) {
      ms_own_reportf(tc->program, tc->module, c->params.ptr[i]->pos, MS_CHECK_TYPE,
                     "the body keeps `%N`, so the signature must say so: write `move %N Type` so the caller hands it over at its last use", c->params.ptr[i]->name, c->params.ptr[i]->name);
    }
  }
}
void ms_own_uses_taken(MsCheckProgram *program, uint32_t module) {
  TakenCtx tc = {program, module};
  ms_own_module_callables(program->modules.ptr[module].tree, MS_OWN_CALL_DEFERRED, report_taken_callable, &tc);
}

/* ---- borrowed error relays and overlapping call operands ---- */

/* ---- borrowed error relays & function value escapes ---- */

typedef struct Relays {
  MsCheckProgram *program; MsClassifier *classes; uint32_t module;
  const MsFacts *facts; const MsExpr *callee, *applied;
  MsBindIdList views; uint64_t moving; bool ref_result;
} Relays;

static bool is_borrowed_param_place(const Relays *p, const MsExpr *place) {
  const MsExpr *root = ms_own_member_root(place);
  const MsRef *ref = ms_own_is_name(root) ? ms_facts_ref(p->facts, root->id) : NULL;
  if (ref == NULL) return false;
  if (ref->kind == MS_REF_LOCAL) { uint32_t b = 0; return ms_bind_of(p->facts, root->id, &b) && ms_bind_id_list_contains(&p->views, b); }
  return ref->kind == MS_REF_PARAM && !ms_own_bit(p->moving, ref->local);
}

static bool ty_reaches(MsCheckProgram *p, MsTy from, MsTy target, MsTyList *seen) {
  const MsTyTable *t = &p->types;
  if (from == MS_TY_NONE) return false;
  if (from == target) return true;
  const MsTyKind k = ms_ty_kind(t, from);
  if (k == MS_TY_VARIABLE || k == MS_TY_CONTRACT || k == MS_TY_FUNCTION) return true;
  for (size_t i = 0; i < seen->len; i++) if (seen->ptr[i] == from) return false;
  ms_ty_list_push(seen, from);
  for (size_t i = 0; i < ms_ty_arg_count(t, from); i++) if (ty_reaches(p, ms_ty_args(t, from)[i], target, seen)) return true;
  const MsDef *def = k == MS_TY_TYPE || k == MS_TY_ALTERNATIVE ? ms_check_def_of(p, from) : NULL;
  for (size_t i = 0; def != NULL && i < def->fields.len; i++) if (ty_reaches(p, ms_check_part_type(p, from, def, def->fields.ptr[i].ty), target, seen)) return true;
  for (size_t i = 0; def != NULL && i < def->cases.len; i++)
    for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) if (ty_reaches(p, ms_check_part_type(p, from, def, def->cases.ptr[i].fields.ptr[at].ty), target, seen)) return true;
  return false;
}

static bool borrows_a_place(const Relays *p, const MsExpr *call_e, MsTy error) {
  const MsCall *call = ms_facts_call(p->facts, call_e->id); MsExpr *left = NULL, *at = NULL;
  const MsFunc *fn = call != NULL && call->callee.kind == MS_REF_FUNCTION ? ms_own_find_func(p->program, &call->callee) : NULL;
  if (fn == NULL || fn->external || fn->bodiless || !ms_own_result_is_borrowed(p->program, call->callee.decl.module, call->callee.decl.node)) return false;
  const uint64_t mask = ms_own_result_borrow_mask(p->program, call->callee.decl.module, call->callee.decl.node);
  for (uint32_t i = 0; i < call->arg_count && i < 63; i++) {
    bool is_recv = false;
    const MsExpr *w = ms_own_bit(mask, i) ? ms_own_call_arg_expr(call_e, &call->args[i], &is_recv) : NULL;
    if (w == NULL || is_recv || !(is_borrowed_param_place(p, w) || w->kind == MS_E_NAME || w->kind == MS_E_MEMBER || ms_expr_index(w, &left, &at))) continue;
    MsTyList seen = {0}; const bool ok = ty_reaches(p->program, ms_facts_type(p->facts, w->id), error, &seen);
    ms_ty_list_free(&seen);
    if (ok) return true;
  }
  return false;
}

static bool relays_borrowed_error(const Relays *p, const MsExpr *op) {
  const MsTy ty = ms_facts_type(p->facts, op->id);
  const MsDef *def = ty != MS_TY_NONE && ms_ty_is(&p->program->types, ty, MS_BUILTIN_Result) ? ms_check_def_of(p->program, ty) : NULL;
  const MsTy error = def != NULL && def->cases.len == 2 && def->cases.ptr[1].fields.len == 1 ? def->cases.ptr[1].fields.ptr[0].ty : MS_TY_NONE;
  if (error == MS_TY_NONE) return false;
  return op->kind == MS_E_CALL ? borrows_a_place(p, op, error) : is_borrowed_param_place(p, op);
}

static bool fn_holds_arg(const Relays *p, MsTy ty, bool need_var_look) {
  const MsTyTable *t = &p->program->types;
  if (ty == MS_TY_NONE || ms_ty_kind(t, ty) != MS_TY_FUNCTION) return false;
  bool holds = false, keeps = !need_var_look;
  for (size_t i = 0; i < ms_ty_param_count(t, ty); i++) {
    const MsTyParam *pm = &ms_ty_params(t, ty)[i];
    holds = holds || ((pm->flags & MS_PARAM_HOLD) != 0 && (pm->flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) == 0);
    keeps = keeps || ((pm->flags & MS_PARAM_VAR) != 0 && ms_own_look_record(p->program, pm->ty));
  }
  return holds && keeps;
}

static void check_function_value(Relays *p, const MsExpr *name, const MsExpr *val) {
  const MsRef *ref = ms_facts_ref(p->facts, name->id); const MsTy ty = ms_facts_type(p->facts, val->id);
  if (ref == NULL || ref->kind != MS_REF_FUNCTION || ty == MS_TY_NONE || ms_ty_kind(&p->program->types, ty) != MS_TY_FUNCTION) return;
  if (fn_holds_arg(p, ty, true)) {
    ms_own_reportf(p->program, p->module, name->pos, MS_CHECK_TYPE, "`%E` stores a borrow of a `hold` argument in a `var` argument, and a function value cannot say that to its caller; call it directly", name);
  } else if (ms_own_result_is_borrowed(p->program, ref->decl.module, ref->decl.node) && !ms_ty_result_ref(&p->program->types, ty) &&
             ms_own_is_move_ty(p->classes, ms_ty_result(&p->program->types, ty))) {
    ms_own_reportf(p->program, p->module, name->pos, MS_CHECK_TYPE, "`%E` returns a borrow of its arguments, so as a function value its result would be a hidden copy; call it directly, or use it in place in a closure that reads the result without keeping it", name);
  }
}

static void relay_visit_stmt(void *ctx, const MsStmt *s) {
  Relays *p = ctx; uint32_t b = 0;
  if (s->kind == MS_S_BIND && !s->u.bind.is_mutable && s->u.bind.pattern->kind == MS_P_NAME && s->u.bind.value != NULL &&
      (s->u.bind.value->kind == MS_E_NAME || s->u.bind.value->kind == MS_E_MEMBER) &&
      is_borrowed_param_place(p, s->u.bind.value) && ms_bind_of(p->facts, s->u.bind.pattern->id, &b)) ms_bind_id_list_push(&p->views, b);
}

static void relay_visit_expr(void *ctx, const MsExpr *e) {
  Relays *p = ctx;
  if (e->kind == MS_E_CALL) p->callee = ms_own_unwrap_callable(e->u.call.callee);
  if (ms_own_is_try(e) && !p->ref_result && relays_borrowed_error(p, e->u.bin.left)) {
    ms_own_reportf(p->program, p->module, e->pos, MS_CODE(3000, 11),
                   e->u.bin.left->kind == MS_E_CALL
                       ? "the result of `%E` is a borrow of its arguments, so `?` cannot move its error out; take the error from an owner you can move, or handle it in place with `match`"
                       : "`%E` is a borrow, so `?` cannot move its error out; take the error from an owner you can move, or handle it in place with `match`", e->u.bin.left);
  }
  if (e->kind == MS_E_APPLY && ms_own_is_name(e->u.apply.left) && e->u.apply.left != p->callee) { p->applied = e->u.apply.left; check_function_value(p, e->u.apply.left, e); }
  if (ms_own_is_name(e) && e != p->callee && e != p->applied) check_function_value(p, e, e);
  if (e->kind == MS_E_MEMBER && e != p->callee && ms_own_is_method_value(p->facts, e) &&
      ms_own_method_mutates(p->program, p->facts, e, false) && fn_holds_arg(p, ms_facts_type(p->facts, e->id), false) &&
      ms_own_look_record(p->program, ms_facts_type(p->facts, e->u.member.left->id))) {
    ms_own_reportf(p->program, p->module, e->pos, MS_CHECK_TYPE, "`%E` stores a borrow of a `hold` argument in `%E`, and a function value cannot say that to its caller; call it directly", e, e->u.member.left);
  }
}

static void relay_callable(void *ctx, const MsOwnCallable *c) {
  Relays *p = ctx;
  p->ref_result = c->func != NULL && ms_own_result_is_borrowed(p->program, p->module, c->node);
  p->moving = c->func != NULL ? ms_own_moving_mask(p->facts, c->params, c->consuming) : 0;
  ms_walk_callable(&(MsVisitor){.ctx = p, .expr = relay_visit_expr, .stmt = relay_visit_stmt}, c->params, c->body);
  p->ref_result = false; p->moving = 0;
}

void ms_own_relays(MsCheckProgram *program, MsClassifier *classes, uint32_t m) {
  if (m >= program->user_modules || !ms_check_is_user_module(program, m)) return;
  Relays p = {.program = program, .classes = classes, .module = m, .facts = &program->modules.ptr[m].facts};
  ms_own_walk_module(program->modules.ptr[m].tree, MS_OWN_CALL_TESTS, relay_callable,
                     &(MsVisitor){.ctx = &p, .expr = relay_visit_expr, .stmt = relay_visit_stmt}, &p);
  ms_bind_id_list_free(&p.views);
}

/* ---- overlapping call operands ---- */

typedef enum Mode { MODE_BORROW, MODE_MOVE, MODE_MUTATE } Mode;
typedef enum OperandKind { OP_RECEIVER, OP_CALLEE, OP_ARGUMENT } OperandKind;
typedef struct Held { MsOwnPlace place; bool write; } Held;
typedef struct BoundFn { uint32_t binding; const MsExpr *value; } BoundFn;
MS_LIST_DEFINE(HeldList, held_list, Held)
MS_LIST_DEFINE(PlaceList, place_list, MsOwnPlace)
MS_LIST_DEFINE(BoundFnList, bound_fn_list, BoundFn)
typedef struct Operand { OperandKind kind; const MsExpr *expr; HeldList held; PlaceList passing; } Operand;
MS_LIST_DEFINE(OperandList, operand_list, Operand)
typedef struct Overlaps { MsCheckProgram *program; MsClassifier *classes; uint32_t module; const MsFacts *facts; BoundFnList bound_fns; } Overlaps;

static void selecting_keys(Overlaps *p, const MsExpr *e, HeldList *out) {
  MsExpr *left = NULL, *idx = NULL;
  if (e->kind == MS_E_MEMBER) selecting_keys(p, e->u.member.left, out);
  else if (ms_expr_index(e, &left, &idx)) {
    selecting_keys(p, left, out);
    MsOwnPlace key;
    if (!ms_own_is_copy_expr(p->classes, p->facts, idx) && ms_own_place_of(p->facts, p->program->names, idx, true, &key)) held_list_push(out, (Held){key, false});
  }
}
static void held_of(Overlaps *p, const MsExpr *e, Mode mode, HeldList *out) {
  MsOwnPlace pl;
  if (e->kind != MS_E_LAMBDA && (mode == MODE_MUTATE || !ms_own_is_copy_expr(p->classes, p->facts, e)) &&
      ms_own_place_of(p->facts, p->program->names, e, true, &pl)) { held_list_push(out, (Held){pl, mode != MODE_BORROW}); selecting_keys(p, e, out); }
}
static Mode mode_of_flags(uint8_t fl) { return (fl & MS_PARAM_VAR) != 0 ? MODE_MUTATE : (fl & MS_PARAM_MOVE) != 0 ? MODE_MOVE : MODE_BORROW; }
static Mode receiver_mode(Overlaps *p, const MsExpr *call, const MsCallArg *arg) {
  const Mode d = mode_of_flags(arg->flags);
  if (d != MODE_BORROW) return d;
  const MsTyTable *t = &p->program->types;
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsTy ty = ms_facts_type(p->facts, call->u.call.args.ptr[i].value->id);
    if (ty == MS_TY_NONE || ms_ty_kind(t, ty) != MS_TY_FUNCTION) continue;
    for (size_t k = 0; k < ms_ty_param_count(t, ty); k++) if ((ms_ty_params(t, ty)[k].flags & MS_PARAM_VAR) != 0) return MODE_MUTATE;
  }
  return MODE_BORROW;
}

typedef struct Collect { Overlaps *p; PlaceList *out; uint32_t lambdas; } Collect;
static void collect_stmt(void *ctx, const MsStmt *s) {
  Collect *c = ctx; MsOwnPlace pl;
  if (c->lambdas != 0 || s->kind != MS_S_ASSIGN) return;
  if (s->u.assign.member_target) { if (ms_own_place_of(c->p->facts, c->p->program->names, s->u.assign.target, true, &pl)) place_list_push(c->out, pl); return; }
  const MsRef *ref = ms_facts_ref(c->p->facts, s->id);
  if (ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM)) place_list_push(c->out, (MsOwnPlace){.root = ref->decl.node});
}
static void collect_expr(void *ctx, const MsExpr *e) {
  Collect *c = ctx;
  if (e->kind == MS_E_LAMBDA) { c->lambdas++; return; }
  if (c->lambdas != 0 || e->kind != MS_E_CALL) return;
  const MsCall *fact = ms_facts_call(c->p->facts, e->id);
  if (fact == NULL || fact->constructor) return;
  for (uint32_t i = 0; i < fact->arg_count; i++) {
    bool is_recv = false; const MsExpr *v = ms_own_call_arg_expr(e, &fact->args[i], &is_recv);
    if (v == NULL) continue;
    const Mode m = is_recv ? receiver_mode(c->p, e, &fact->args[i]) : mode_of_flags(fact->args[i].flags);
    MsOwnPlace pl;
    if (m != MODE_BORROW && (m == MODE_MUTATE || !ms_own_is_copy_expr(c->p->classes, c->p->facts, v)) && ms_own_place_of(c->p->facts, c->p->program->names, v, true, &pl)) place_list_push(c->out, pl);
  }
}
static void collect_leave(void *ctx, const MsExpr *e) { if (e->kind == MS_E_LAMBDA && ((Collect *)ctx)->lambdas > 0) ((Collect *)ctx)->lambdas--; }

static void lambda_held(Overlaps *p, const MsExpr *lam, HeldList *out) {
  PlaceList writes = {0}; Collect col = {p, &writes, 0};
  ms_walk_block(&(MsVisitor){.ctx = &col, .stmt = collect_stmt, .expr = collect_expr, .leave_expr = collect_leave}, lam->u.lambda.body);
  MsBindIdList caps = ms_bind_captures(p->facts, lam);
  for (size_t i = 0; i < caps.len; i++) {
    bool written = false;
    for (size_t at = 0; at < writes.len; at++) if (writes.ptr[at].root == caps.ptr[i]) { held_list_push(out, (Held){writes.ptr[at], true}); written = true; }
    if (!written && ms_own_is_move_ty(p->classes, ms_facts_type(p->facts, caps.ptr[i]))) held_list_push(out, (Held){{.root = caps.ptr[i]}, false});
  }
  ms_bind_id_list_free(&caps); place_list_free(&writes);
}
static bool callable_held(Overlaps *p, const MsExpr *e, HeldList *out, uint32_t depth) {
  const MsExpr *in = ms_own_unwrap_callable(e);
  if (in == NULL) return false;
  if (in->kind == MS_E_LAMBDA) { lambda_held(p, in, out); return true; }
  if (ms_own_is_method_value(p->facts, in)) {
    MsOwnPlace recv;
    if (ms_own_place_of(p->facts, p->program->names, in->u.member.left, true, &recv)) {
      const bool w = ms_own_method_mutates(p->program, p->facts, in, true);
      if (w || !ms_own_is_copy_expr(p->classes, p->facts, in->u.member.left)) { held_list_push(out, (Held){recv, w}); selecting_keys(p, in->u.member.left, out); }
    }
    return true;
  }
  uint32_t b = 0;
  if (ms_own_is_name(in) && depth < 8 && ms_bind_of(p->facts, in->id, &b)) {
    for (size_t i = 0; i < p->bound_fns.len; i++) if (p->bound_fns.ptr[i].binding == b) (void)callable_held(p, p->bound_fns.ptr[i].value, out, depth + 1);
  }
  return false;
}
static void collect_bound_stmt(void *ctx, const MsStmt *s) {
  Overlaps *p = ctx; uint32_t b = 0; const MsExpr *rhs = NULL;
  if (s->kind == MS_S_BIND && s->u.bind.pattern->kind == MS_P_NAME && s->u.bind.value != NULL) { b = s->u.bind.pattern->id; rhs = s->u.bind.value; }
  else if (s->kind == MS_S_ASSIGN && !s->u.assign.member_target && s->u.assign.value != NULL && ms_bind_of(p->facts, s->id, &b)) rhs = s->u.assign.value;
  const MsExpr *in = ms_own_unwrap_callable(rhs);
  if (in != NULL && (in->kind == MS_E_LAMBDA || ms_own_is_method_value(p->facts, in) ||
      (ms_own_is_name(in) && ms_facts_type(p->facts, in->id) != MS_TY_NONE && ms_ty_kind(&p->program->types, ms_facts_type(p->facts, in->id)) == MS_TY_FUNCTION))) {
    bound_fn_list_push(&p->bound_fns, (BoundFn){b, rhs});
  }
}
static void append_operand(const Overlaps *p, MsStrBuild *out, const Operand *op) {
  if (op->expr->kind == MS_E_LAMBDA) ms_own_appendf(p->program, out, "the closure at %u:%u", op->expr->pos.line, op->expr->pos.column);
  else ms_own_appendf(p->program, out, "%s%E`", op->kind == OP_RECEIVER ? "the receiver `" : op->kind == OP_CALLEE ? "the called value `" : "argument `", op->expr);
}
static bool clashes(const OperandList *ops, size_t first, const MsOwnPlace *pl, bool held, size_t *other) {
  for (size_t i = 0; i < ops->len; i++) {
    if (i == first) continue;
    for (size_t at = 0; at < ops->ptr[i].held.len; at++) {
      const Held *e = &ops->ptr[i].held.ptr[at];
      if (ms_own_places_overlap(&e->place, pl) && (held || !e->write || e->place.count != 0)) { *other = i; return true; }
    }
  }
  return false;
}
static Operand *add_operand(OperandList *ops, OperandKind kind, const MsExpr *e) {
  operand_list_push(ops, (Operand){.kind = kind, .expr = e});
  return &ops->ptr[ops->len - 1];
}
static void ov_visit_expr(void *ctx, const MsExpr *call) {
  if (call->kind != MS_E_CALL) return;
  Overlaps *p = ctx; const MsCall *fact = ms_facts_call(p->facts, call->id);
  if (fact == NULL || fact->constructor) return;
  const MsExpr *callee = call->u.call.callee; OperandList ops = {0};
  if (ms_own_is_name(callee)) {
    uint32_t b = 0; MsOwnPlace pl;
    if (ms_bind_of(p->facts, callee->id, &b) && ms_own_place_of(p->facts, p->program->names, callee, true, &pl)) {
      Operand *op = add_operand(&ops, OP_CALLEE, callee); held_list_push(&op->held, (Held){pl, false}); (void)callable_held(p, callee, &op->held, 0);
    }
  } else if (callee->kind == MS_E_LAMBDA) lambda_held(p, callee, &add_operand(&ops, OP_CALLEE, callee)->held);
  const bool store = callee->kind == MS_E_MEMBER && ms_span_is_text(ms_names_span(p->program->names, callee->u.member.name), MS_INDEX_SET);
  bool first_arg = true;
  for (uint32_t i = 0; i < fact->arg_count; i++) {
    bool is_recv = false; const MsExpr *v = ms_own_call_arg_expr(call, &fact->args[i], &is_recv);
    if (v == NULL) continue;
    if (is_recv) {
      if (callee->kind == MS_E_MEMBER) held_of(p, v, receiver_mode(p, call, &fact->args[i]), &add_operand(&ops, OP_RECEIVER, v)->held);
      continue;
    }
    Operand *op = add_operand(&ops, OP_ARGUMENT, v);
    if (!callable_held(p, v, &op->held, 0)) { held_of(p, v, mode_of_flags(fact->args[i].flags), &op->held); if (store && first_arg) held_of(p, v, MODE_BORROW, &op->held); }
    first_arg = false;
  }
  bool any = false;
  for (size_t i = 0; i < ops.len; i++) any = any || ops.ptr[i].held.len != 0;
  if (any) {
    const MsSpan context = callee->kind == MS_E_MEMBER ? ms_names_span(p->program->names, callee->u.member.name)
                         : ms_own_is_name(callee) ? ms_names_span(p->program->names, callee->u.sym) : ms_span_of_text("the callee");
    for (size_t i = 0; i < ops.len; i++) {
      Collect col = {p, &ops.ptr[i].passing, 0};
      ms_walk_expr(&(MsVisitor){.ctx = &col, .stmt = collect_stmt, .expr = collect_expr, .leave_expr = collect_leave}, ops.ptr[i].expr);
    }
    for (size_t i = 0; i < ops.len; i++) {
      const Operand *op = &ops.ptr[i]; size_t other = 0; bool found = false;
      for (size_t at = 0; !found && at < op->held.len; at++) found = op->held.ptr[at].write && clashes(&ops, i, &op->held.ptr[at].place, true, &other);
      for (size_t at = 0; !found && at < op->passing.len; at++) found = clashes(&ops, i, &op->passing.ptr[at], false, &other);
      if (!found) continue;
      MsStrBuild text = ms_strbuild_new();
      append_operand(p, &text, op); ms_own_appendf(p->program, &text, " of `%S` is moved or changed in place but overlaps ", context);
      append_operand(p, &text, &ops.ptr[other]);
      ms_strbuild_append_text(&text, "; a moved or changed value cannot also be read or changed through another operand, so pass distinct variables, or finish with one operand before using the other");
      ms_check_report(p->program, p->module, call->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
      break;
    }
  }
  for (size_t i = 0; i < ops.len; i++) { held_list_free(&ops.ptr[i].held); place_list_free(&ops.ptr[i].passing); }
  operand_list_free(&ops);
}
void ms_own_overlaps(MsCheckProgram *program, MsClassifier *classes, uint32_t m) {
  Overlaps p = {.program = program, .classes = classes, .module = m, .facts = &program->modules.ptr[m].facts};
  const MsModule *tree = program->modules.ptr[m].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    p.bound_fns.len = 0;
    ms_walk_decl(&(MsVisitor){.ctx = &p, .stmt = collect_bound_stmt}, tree->decls[i]);
    ms_walk_decl(&(MsVisitor){.ctx = &p, .expr = ov_visit_expr}, tree->decls[i]);
  }
  bound_fn_list_free(&p.bound_fns);
}
