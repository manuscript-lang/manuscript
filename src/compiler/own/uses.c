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
static void note_extent(void *ctx, const MsExpr *e) { uint32_t *end = ctx; if (e->end.offset > *end) *end = e->end.offset; }
typedef struct Enclosing { uint32_t at; bool inside; } Enclosing;
static void note_enclosing(void *ctx, const MsStmt *st) {
  Enclosing *s = ctx;
  const MsStmts body = st->kind == MS_S_WHILE ? st->u.loop.body : st->kind == MS_S_FOR ? st->u.each.body : (MsStmts){0};
  if (s->inside || body.len == 0 || st->pos.offset >= s->at) return;
  uint32_t end = 0; ms_walk_block(&(MsVisitor){.ctx = &end, .expr = note_extent}, body);
  s->inside = end > s->at;
}
static bool last_use_outside_loops(const Uses *p, MsParams params, MsStmts body, const MsStmt *loop, const MsExpr *iter) {
  uint32_t local = 0; (void)ms_own_is_local(p->facts, iter->id, &local);
  LastRead reads = {.p = p, .local = local};
  ms_walk_callable(&(MsVisitor){.ctx = &reads, .expr = note_last_read}, params, body);
  if (reads.last != ms_expr_start(iter).offset) return false;
  Enclosing enc = {.at = loop->pos.offset};
  ms_walk_callable(&(MsVisitor){.ctx = &enc, .stmt = note_enclosing}, params, body);
  return !enc.inside;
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
         ms_class_owns_memory(p->facts, p->classes, v) && !ms_own_is_copy_expr(p->classes, p->facts, v) &&
         !ms_check_holds_resource(p->program, ms_facts_type(p->facts, v->id));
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
  return a->kind == MS_E_MEMBER && ms_span_equal(ms_names_span(p->names, a->u.member.name), ms_names_span(p->names, b->u.member.name)) &&
         same_place(p, a->u.member.left, b->u.member.left);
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
      if (ms_bind_id_list_contains(&p->moved, bound->local + at)) set_use(p, e->u.match.scrutinee->id, MS_USE_MOVE);
    }
  }
}
typedef struct Moved { const Uses *p; uint32_t local; bool found; } Moved;
static void find_moved_loop_name(void *ctx, const MsExpr *e) {
  Moved *m = ctx; uint32_t local = 0;
  m->found = m->found || (ms_own_is_name(e) && ms_own_is_local(m->p->facts, e->id, &local) && local == m->local && m->p->facts->uses[e->id] == MS_USE_MOVE);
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
  Moved moved = {.p = p, .local = local};
  ms_walk_block(&(MsVisitor){.ctx = &moved, .expr = find_moved_loop_name}, s->u.each.body);
  const bool res = ms_check_holds_resource(p->program, ms_ty_args(&p->program->types, list)[0]);
  if ((moved.found && (res || ms_own_is_local(p->facts, iter->id, NULL))) || (res && last_use_outside_loops(p, p->params, p->body, s, iter))) {
    set_use(p, iter->id, MS_USE_MOVE);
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
