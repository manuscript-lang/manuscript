/* compiler/own/borrows.c: borrow lifetime checking and owner-read tracking. */
#include "compiler/own/own_internal.h"
#include "compiler/check/properties.h"

typedef struct Borrow { uint32_t binding, root, parts; MsName name; MsPos at; bool mutable_, alias, loop, captured, method_value, stored, exclusive; const MsExpr *place; } Borrow;
typedef struct Change { uint32_t root, end, via_binding, node_end; MsPos pos, at; MsNode node, via_node, stmt; bool moved, assign, value_write, read; const MsExpr *place, *lambda, *through; } Change;
typedef struct Source { uint32_t root, parts; const MsExpr *place, *call; } Source;
typedef struct Keep { const MsExpr *kept; Source source; bool returned; } Keep;
typedef struct Local { uint32_t binding; const MsExpr *lambda; } Local;
typedef struct Candidate { size_t borrow_idx, change_idx; } Candidate;
MS_LIST_DEFINE(SourceList, source_list, Source)
MS_LIST_DEFINE(KeepList, keep_list, Keep)
MS_LIST_DEFINE(BorrowList, borrow_list, Borrow)
MS_LIST_DEFINE(ChangeList, change_list, Change)
MS_LIST_DEFINE(LocalList, local_list, Local)
MS_LIST_DEFINE(CandidateList, candidate_list, Candidate)
MS_LIST_DEFINE(LiveQueryList, live_query_list, MsLiveQuery)

typedef struct Borrows {
  MsCheckProgram *program; MsClassifier *classes; MsFacts *facts; MsSpan source;
  uint32_t module, lambdas; BorrowList borrows; ChangeList changes;
  MsBindIdList vars, outer_caps; MsExprPtrList kept;
  LocalList closures, view_vars; KeepList keeps; SourceList extra;
  const MsExpr *outer, *returned_match; MsNode stmt; bool ref_result;
} Borrows;

static const MsExpr *open_closure(const Borrows *p, const MsExpr *name) {
  uint32_t b = 0;
  return p->outer != NULL && ms_bind_of(p->facts, name->id, &b) && ms_bind_id_list_contains(&p->outer_caps, b) ? p->outer : NULL;
}

static void note_read(Borrows *p, const MsExpr *e) {
  const MsExpr *root = ms_own_member_root(e), *place = e; uint32_t b = 0;
  if ((e->kind != MS_E_NAME && e->kind != MS_E_MEMBER) || !ms_own_is_name(root) || !ms_bind_of(p->facts, root->id, &b)) return;
  const MsPos start = ms_expr_start(e);
  for (size_t i = p->changes.len; i > 0 && p->changes.ptr[i - 1].read; i--) {
    const Change *seen = &p->changes.ptr[i - 1];
    if (seen->root == b && seen->pos.offset <= start.offset && e->end.offset <= seen->node_end) return;
  }
  for (const MsRef *ref; place->kind == MS_E_MEMBER; place = place->u.member.left) {
    if ((ref = ms_facts_ref(p->facts, place->id)) != NULL && ref->kind == MS_REF_FIELD) break;
  }
  change_list_push(&p->changes, (Change){.root = b, .pos = start, .end = place->end.offset, .node = e->id, .at = start,
                                         .place = place, .read = true, .via_node = MS_NO_NODE, .node_end = e->end.offset,
                                         .stmt = p->stmt, .lambda = open_closure(p, root)});
}

static bool used_in_stmt(const Borrows *p, const Change *read, uint32_t b) {
  for (size_t i = 0; read->read && read->via_node == MS_NO_NODE && i < p->changes.len; i++) {
    if (p->changes.ptr[i].root == b && p->changes.ptr[i].stmt == read->stmt && p->changes.ptr[i].read) return true;
  }
  return false;
}

static bool origin_of_call(Borrows *p, const MsExpr *call, Source *out);

static bool origin_of_arg(Borrows *p, const MsExpr *arg, Source *out) {
  const MsExpr *at = ms_own_expr_root(arg, false);
  if (ms_own_is_name(at) && ms_class_owns_memory(p->facts, p->classes, arg)) {
    out->place = arg; out->call = NULL;
    return ms_bind_of(p->facts, at->id, &out->root);
  }
  if (ms_own_is_try(arg)) return origin_of_arg(p, arg->u.bin.left, out);
  if (ms_own_is_nullable_or(p->program, p->facts, arg)) return arg->u.bin.left->kind == MS_E_CALL && origin_of_arg(p, arg->u.bin.left, out);
  return at != NULL && at->kind == MS_E_CALL && origin_of_call(p, at, out);
}

static uint32_t result_parts(const Borrows *p, const MsCall *fact) {
  if (fact->callee.kind != MS_REF_METHOD && fact->callee.kind != MS_REF_NATIVE) return 0;
  const MsMethodEntry *e = ms_check_method_at(p->program, fact->callee.decl.module, fact->callee.decl.node);
  if (e == NULL || e->source == NULL || e->source->receiver_args.len < 2) return 0;
  uint32_t mask = 0;
  for (uint32_t i = 0; i < e->source->receiver_args.len && i < 32; i++) {
    if (ms_own_writes_name(e->source->func.result, e->source->receiver_args.ptr[i]->name)) mask |= UINT32_C(1) << i;
  }
  return mask == (UINT32_C(1) << e->source->receiver_args.len) - 1 ? 0 : mask;
}

static bool origin_of_call(Borrows *p, const MsExpr *call, Source *out) {
  const MsCall *fact = ms_facts_call(p->facts, call->id);
  const bool fn_val = fact != NULL && !ms_own_is_value_ref(fact->callee.kind) && ms_own_fn_returns_ref(&p->program->types, fact->callee_ty);
  if (fact == NULL || (!ms_own_is_value_ref(fact->callee.kind) && !fn_val) || !ms_class_owns_memory(p->facts, p->classes, call)) return false;
  const MsExpr *callee = call->u.call.callee;
  const bool recv = callee->kind == MS_E_MEMBER && !ms_ref_is_namespace_target(&fact->callee) && fact->callee.kind != MS_REF_CASE && !fn_val;
  if (recv && ms_own_takes_payload(p->program, p->facts, call) && callee->u.member.left->kind != MS_E_CALL) return false;
  bool found = false;
  for (uint32_t idx = recv ? 0 : 1; idx <= call->u.call.args.len; idx++) {
    const uint32_t pos = recv ? idx : idx - 1;
    const MsExpr *v = idx == 0 ? callee->u.member.left : call->u.call.args.ptr[idx - 1].value;
    Source origin = {0};
    if (!ms_own_call_borrows(p->program, fact, pos) || !origin_of_arg(p, v, &origin)) continue;
    if (origin.call == NULL) { origin.call = call; origin.parts = recv && idx == 0 ? result_parts(p, fact) : 0; }
    if (found) source_list_push(&p->extra, origin); else { *out = origin; found = true; }
  }
  return found;
}

static void push_borrow(Borrows *p, Borrow b, bool through_look, bool emit_direct) {
  const size_t n = p->borrows.len; bool derived_any = false;
  for (size_t i = 0; i < n; i++) {
    const Borrow prev = p->borrows.ptr[i];
    if (prev.binding == b.root && prev.root != b.binding) {
      Borrow d = b; d.root = prev.root; d.place = prev.place; d.parts = prev.parts;
      if (!b.stored) d.alias = false;
      borrow_list_push(&p->borrows, d); derived_any = true;
    }
  }
  if (emit_direct && (!through_look || !derived_any)) borrow_list_push(&p->borrows, b);
}

static bool answers_look_part(const Borrows *p, const MsExpr *call) {
  const MsCall *fact = call != NULL ? ms_facts_call(p->facts, call->id) : NULL;
  if (fact == NULL || fact->callee.kind != MS_REF_METHOD || call->u.call.callee->kind != MS_E_MEMBER) return false;
  const MsMethodEntry *e = ms_check_method_at(p->program, fact->callee.decl.module, fact->callee.decl.node);
  return e != NULL && !e->source->holding && ms_own_look_record(p->program, e->receiver) &&
         ms_own_result_is_borrowed(p->program, fact->callee.decl.module, fact->callee.decl.node);
}

static void kept_closures(const Borrows *p, const MsExpr *call, MsExprPtrList *out) {
  const MsCall *fact = ms_facts_call(p->facts, call->id);
  if (fact == NULL || !ms_own_is_fn_or_method(fact->callee.kind)) return;
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *v = call->u.call.args.ptr[i].value; uint32_t at = 0;
    if (v->kind == MS_E_LAMBDA && ms_facts_use(p->facts, v->id) == MS_USE_BORROW &&
        ms_own_call_arg_for(fact, v, &at) != NULL && (fact->args[at].flags & MS_PARAM_MOVE) != 0) ms_expr_ptr_list_push(out, v);
  }
}

typedef struct Captured { Borrows *p; MsBindIdList caps, done; const MsStmt *stmt; uint32_t binding; MsPos at; bool local; } Captured;
static void tie_capture(void *ctx, const MsExpr *e) {
  Captured *s = ctx; uint32_t decl = 0, root = 0;
  if (!ms_own_is_name(e) || !ms_bind_of(s->p->facts, e->id, &decl) || !ms_bind_id_list_contains(&s->caps, decl) ||
      ms_bind_id_list_contains(&s->done, decl) || !ms_bind_of(s->p->facts, e->id, &root) ||
      (!s->local && (!ms_class_owns_memory(s->p->facts, s->p->classes, e) || ms_check_holds_resource(s->p->program, ms_facts_type(s->p->facts, e->id))))) return;
  ms_bind_id_list_push(&s->done, decl);
  push_borrow(s->p, (Borrow){.binding = s->binding, .name = s->stmt->u.bind.pattern->u.name, .at = s->at, .root = root, .place = e, .captured = true}, false, true);
}

static void note_kept_captures(Borrows *p, const MsStmt *stmt) {
  const MsExpr *v = ms_own_strip_try(stmt->u.bind.value), *mv = ms_own_unwrap_callable(v);
  const MsPattern *pat = stmt->u.bind.pattern; uint32_t b = 0, root = 0;
  if (mv != NULL && pat != NULL && pat->kind == MS_P_NAME && ms_bind_of(p->facts, pat->id, &b) && ms_own_method_mutates(p->program, p->facts, mv, true)) {
    local_list_push(&p->closures, (Local){b, mv});
    if (ms_own_is_name(mv->u.member.left) && ms_bind_of(p->facts, mv->u.member.left->id, &root)) {
      change_list_push(&p->changes, (Change){.root = root, .pos = mv->u.member.left->pos, .end = mv->u.member.left->end.offset, .node = mv->id, .at = mv->pos, .lambda = mv, .via_node = MS_NO_NODE});
    }
    return;
  }
  if (v == NULL || (v->kind != MS_E_CALL && v->kind != MS_E_LAMBDA) || pat == NULL || pat->kind != MS_P_NAME || !ms_bind_of(p->facts, pat->id, &b)) return;
  MsExprPtrList cls = {0};
  const bool local = v->kind == MS_E_LAMBDA && ms_facts_use(p->facts, v->id) == MS_USE_BORROW;
  if (local) { local_list_push(&p->closures, (Local){b, v}); ms_expr_ptr_list_push(&cls, v); }
  else kept_closures(p, v, &cls);
  for (size_t i = 0; i < cls.len; i++) {
    Captured scan = {.p = p, .caps = ms_bind_captures(p->facts, cls.ptr[i]), .stmt = stmt, .binding = b, .at = pat->pos, .local = local};
    ms_walk_expr(&(MsVisitor){.ctx = &scan, .expr = tie_capture}, cls.ptr[i]);
    ms_bind_id_list_free(&scan.caps); ms_bind_id_list_free(&scan.done);
  }
  ms_expr_ptr_list_free(&cls);
}

static void note_keep(Borrows *p, const MsExpr *kept);

static bool declares_view(const Borrows *p, const MsExpr *v) {
  const MsCall *called = v != NULL && v->kind == MS_E_CALL ? ms_facts_call(p->facts, v->id) : NULL;
  if (called != NULL && ms_own_fn_returns_ref(&p->program->types, called->callee_ty)) return true;
  const MsFunc *d = called != NULL ? ms_own_find_func(p->program, &called->callee) : NULL;
  return d != NULL && ms_own_result_is_direct_ref(p->program, d->result);
}

static bool declared_view_call(Borrows *p, const MsExpr *v, bool written_only) {
  if (v != NULL && (ms_own_is_try(v) || (v->kind == MS_E_BINARY && v->op == MS_B_OR))) return declared_view_call(p, v->u.bin.left, written_only);
  const MsCall *called = v != NULL && v->kind == MS_E_CALL ? ms_facts_call(p->facts, v->id) : NULL;
  if (called == NULL) return false;
  if (declares_view(p, v)) return true;
  if (called->callee.kind != MS_REF_FUNCTION && v->u.call.callee->kind == MS_E_MEMBER && ms_own_is_value_ref(called->callee.kind) &&
      ms_own_call_borrows(p->program, called, 0) && declared_view_call(p, v->u.call.callee->u.member.left, written_only)) return true;
  return !written_only && ms_own_is_fn_or_method(called->callee.kind) && ms_own_result_is_borrowed(p->program, called->callee.decl.module, called->callee.decl.node);
}

static void push_source_borrows(Borrows *p, Borrow b, const Source *src) {
  push_borrow(p, b, answers_look_part(p, src->call), true);
  for (size_t i = 0; i < p->extra.len; i++) {
    b.root = p->extra.ptr[i].root; b.place = p->extra.ptr[i].place; b.parts = p->extra.ptr[i].parts;
    push_borrow(p, b, answers_look_part(p, p->extra.ptr[i].call), true);
  }
}

static void push_pattern_borrows(Borrows *p, const MsPattern *pat, const Source *src, bool mut, bool alias, const MsExpr *v) {
  uint32_t b = 0;
  if (pat->kind == MS_P_NAME && ms_bind_of(p->facts, pat->id, &b)) {
    push_source_borrows(p, (Borrow){.binding = b, .name = pat->u.name, .at = pat->pos, .mutable_ = mut,
                                    .exclusive = mut && ms_own_names_place(p->program, p->facts, v), .alias = alias,
                                    .root = src->root, .place = src->place, .parts = src->parts}, src);
    return;
  }
  for (uint32_t i = 0; !mut && pat->kind == MS_P_LIST && i < pat->u.list.len; i++) push_pattern_borrows(p, pat->u.list.ptr[i], src, false, false, NULL);
  for (uint32_t i = 0; !mut && pat->kind == MS_P_TYPE && i < pat->u.fields.len; i++) push_pattern_borrows(p, pat->u.fields.ptr[i].pattern, src, false, alias, NULL);
}

static void tie_stored(Borrows *p, uint32_t holder, MsName name, MsPos at, const MsExpr *v) {
  if (v->kind == MS_E_LIST) { for (uint32_t i = 0; i < v->u.list.len; i++) tie_stored(p, holder, name, at, v->u.list.ptr[i]); return; }
  if (v->kind == MS_E_MAP) { for (uint32_t i = 0; i < v->u.map.len; i++) { tie_stored(p, holder, name, at, v->u.map.ptr[i].key); tie_stored(p, holder, name, at, v->u.map.ptr[i].value); } return; }
  Source src = {0};
  const bool direct = ms_own_stored_borrow(p->facts, v);
  if (direct) {
    const MsExpr *root = ms_own_expr_root(v, false);
    if (ms_own_is_name(root) && ms_bind_of(p->facts, root->id, &src.root)) src.place = v;
  }
  source_list_clear(&p->extra);
  if (src.place == NULL && !origin_of_arg(p, v, &src)) return;
  Borrow b = {.binding = holder, .name = name, .at = at, .root = src.root, .place = src.place, .parts = src.parts, .stored = true};
  for (size_t next = 0; next <= p->extra.len; next++) {
    push_borrow(p, b, false, (direct || !ms_own_is_name(v)) && b.root != holder);
    if (next < p->extra.len) { b.root = p->extra.ptr[next].root; b.place = p->extra.ptr[next].place; b.parts = p->extra.ptr[next].parts; }
  }
}

static bool holder_of(const Borrows *p, const MsExpr *place, uint32_t *b, MsName *name) {
  const MsExpr *root = place != NULL ? ms_own_place_root(place, NULL) : NULL;
  if (!ms_own_is_name(root) || !ms_bind_of(p->facts, root->id, b)) return false;
  *name = root->u.sym;
  return true;
}

static bool changes_c_memory(const Borrows *p, const MsExpr *call, const MsExpr *v, bool is_recv) {
  return ms_own_is_name(v) && ms_ty_is(&p->program->types, ms_facts_type(p->facts, v->id), MS_BUILTIN_Ptr) &&
         (!is_recv || ms_span_is_text(ms_names_span(p->program->names, call->u.call.callee->u.member.name), "write"));
}

static const MsExpr *shared_borrow_in(const Borrows *p, const MsExpr *expr) {
  if (expr == NULL) return NULL;
  if (ms_facts_conversion_of(p->facts, expr->id, MS_CONV_SHARED_BORROW) != NULL) return expr;
  MsExpr *left = NULL, *idx = NULL;
  if (expr->kind == MS_E_MEMBER) return shared_borrow_in(p, expr->u.member.left);
  if (ms_expr_index(expr, &left, &idx)) return shared_borrow_in(p, left);
  if (expr->kind == MS_E_PROBE) return shared_borrow_in(p, expr->u.bin.left);
  if (expr->kind == MS_E_CALL) {
    const MsCall *fact = ms_facts_call(p->facts, expr->id);
    if (fact == NULL) return NULL;
    const MsExpr *recv = ms_own_call_receiver(expr);
    if (recv != NULL && ms_own_call_borrows(p->program, fact, 0)) {
      const MsExpr *hit = shared_borrow_in(p, recv);
      if (hit != NULL) return hit;
    }
    for (uint32_t at = 0; at < fact->arg_count; at++) {
      if (!ms_own_call_borrows(p->program, fact, at) || fact->args[at].source != MS_ARG_WRITTEN) continue;
      for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
        const MsExpr *arg = expr->u.call.args.ptr[i].value;
        if (arg->id != fact->args[at].node.node) continue;
        const MsExpr *hit = shared_borrow_in(p, arg);
        if (hit != NULL) return hit;
      }
    }
  }
  return NULL;
}

static void note_bind(Borrows *p, const MsStmt *stmt) {
  const MsPattern *pat = stmt->u.bind.pattern; const MsExpr *v = stmt->u.bind.value;
  Source src = {0}; uint32_t b = 0;
  source_list_clear(&p->extra);
  const MsExpr *mv = ms_own_unwrap_callable(v);
  if (pat != NULL && pat->kind == MS_P_NAME && ms_own_is_method_value(p->facts, mv) &&
      ms_bind_of(p->facts, pat->id, &b) && origin_of_arg(p, mv->u.member.left, &src)) {
    push_borrow(p, (Borrow){.binding = b, .name = pat->u.name, .at = v->pos, .method_value = true, .root = src.root, .place = src.place}, false, true);
    return;
  }
  const MsExpr *ptr = pat != NULL && v != NULL ? ms_own_c_read_pointer(p->program, p->facts, v) : NULL;
  if (ptr != NULL && ms_bind_of(p->facts, ptr->id, &src.root)) { src.place = ptr; push_pattern_borrows(p, pat, &src, stmt->u.bind.is_mutable, false, v); return; }
  if (pat != NULL && v != NULL && pat->kind == MS_P_NAME && (v->kind == MS_E_LIST || v->kind == MS_E_MAP) &&
      ms_own_holds_borrows(p->program, p->facts, v) && ms_bind_of(p->facts, pat->id, &b)) { tie_stored(p, b, pat->u.name, pat->pos, v); return; }
  if (pat != NULL && v != NULL && pat->kind == MS_P_NAME && v->kind == MS_E_MEMBER && ms_own_is_copy_expr(p->classes, p->facts, v)) return;
  const MsExpr *shared_through = stmt->u.bind.is_mutable && pat != NULL && v != NULL ? shared_borrow_in(p, v) : NULL;
  if (shared_through != NULL) {
    const MsSpan shared_place = ms_own_place_text(p->source, shared_through);
    ms_own_reportf(p->program, p->module, pat->pos, MS_CODE(3000, 24),
                   "cannot take a `var` borrow from `%S`: `%S` is shared, so direct access only reads; call `%S.edit()` first to modify a copy-on-write borrow",
                   ms_own_place_text(p->source, v), shared_place, shared_place);
    return;
  }
  if (pat == NULL || v == NULL || !origin_of_arg(p, v, &src)) return;
  if (pat->kind == MS_P_NAME && ms_bind_of(p->facts, pat->id, &b)) {
    if (stmt->u.bind.is_mutable && declared_view_call(p, v, true) && !declares_view(p, v)) note_keep(p, v);
    else if (stmt->u.bind.is_mutable && declared_view_call(p, v, false) && !ms_own_holds_borrows(p->program, p->facts, v)) {
      local_list_push(&p->view_vars, (Local){b, v});
    }
    if (v->kind == MS_E_MEMBER && (ms_check_holds_resource(p->program, ms_facts_type(p->facts, v->id)) || ms_facts_use(p->facts, v->id) == MS_USE_MOVE)) return;
  }
  push_pattern_borrows(p, pat, &src, stmt->u.bind.is_mutable, ms_own_is_name(v) && ms_facts_use(p->facts, v->id) == MS_USE_MOVE, v);
}

static void note_closure_call(Borrows *p, uint32_t b, MsPos at, MsNode call_node) {
  for (size_t i = 0; i < p->closures.len; i++) {
    if (p->closures.ptr[i].binding != b) continue;
    for (size_t c = 0, n = p->changes.len; c < n; c++) {
      Change d = p->changes.ptr[c];
      if (d.lambda != p->closures.ptr[i].lambda) continue;
      d.lambda = p->outer; d.via_binding = b; d.via_node = call_node; d.at = at;
      change_list_push(&p->changes, d);
    }
  }
}

static void note_change(Borrows *p, const MsExpr *place, bool assign, bool moved, MsNode change_node) {
  if (place == NULL) return;
  const MsExpr *at = place, *map_val = NULL;
  for (;;) {
    MsExpr *left = NULL, *idx = NULL;
    if (at->kind == MS_E_MEMBER) { at = at->u.member.left; map_val = NULL; }
    else if (ms_expr_index(at, &left, &idx)) { at = left; map_val = left; }
    else break;
  }
  const bool value_write = !assign && !moved && map_val != NULL && ms_ty_is(&p->program->types, ms_facts_type(p->facts, map_val->id), MS_BUILTIN_Map);
  uint32_t root = 0;
  if (!ms_own_is_name(at) || !ms_bind_of(p->facts, at->id, &root)) return;
  const bool in_place = place != at || (!assign && !moved);
  for (size_t i = 0; in_place && i < p->view_vars.len; i++) {
    const MsExpr *held = p->view_vars.ptr[i].lambda;
    if (p->view_vars.ptr[i].binding != root || ms_own_call_is_place(p->program, p->facts, held)) continue;
    const MsCall *fact = ms_facts_call(p->facts, held->id);
    const MsSpan call = ms_own_place_text(p->source, held);
    if (ms_own_is_wrap_ty(p->program, ms_facts_type(p->facts, ms_own_strip_try(held)->id))) {
      ms_own_reportf(p->program, p->module, ms_expr_start(place), MS_CODE(3000, 22),
                     "cannot change `%N` in place: `%S` hands back the part it borrows inside a nullable or a result, and `%N` is a value read out of that; change the part through its owner", at->u.sym, call, at->u.sym);
    } else if (fact != NULL && ms_own_is_fn_or_method(fact->callee.kind)) {
      ms_own_reportf(p->program, p->module, ms_expr_start(place), MS_CODE(3000, 22),
                     "cannot change `%N` in place: `%S` builds a view of what it borrows from, not a part of it; change the owner itself, or build a value of your own to change", at->u.sym, call);
    } else {
      ms_own_reportf(p->program, p->module, ms_expr_start(place), MS_CODE(3000, 22),
                     "cannot change `%N` in place: `%S` is not a call of a function or method by name, so its result is a value with no place behind it; call the function by name, or change the part through its owner", at->u.sym, call);
    }
    return;
  }
  const bool stored_field = assign && place->kind == MS_E_MEMBER;
  change_list_push(&p->changes, (Change){.root = root, .pos = ms_expr_start(place), .end = place->end.offset, .node = change_node,
                                         .moved = moved, .assign = assign && !stored_field, .at = stored_field ? place->pos : ms_expr_start(place),
                                         .place = place, .lambda = open_closure(p, at), .via_node = MS_NO_NODE, .value_write = value_write,
                                         .through = ms_own_through_stored_borrow(p->facts, place, !assign)});
}

static const MsExpr *kept_call(const MsExpr *e) { e = ms_own_strip_try(e); return e->kind == MS_E_CALL ? e : NULL; }
static bool rooted_at_self(const Borrows *p, const MsExpr *place) {
  place = ms_own_member_root(place);
  return ms_own_is_name(place) && ms_span_is_text(ms_names_span(p->program->names, place->u.sym), "self");
}

static bool borrows_temporary(Borrows *p, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(p->facts, call->id);
  const MsExpr *recv_e = ms_own_call_receiver(call);
  if (fact == NULL || !ms_own_is_value_ref(fact->callee.kind) || recv_e == NULL ||
      !ms_own_call_borrows(p->program, fact, 0) || ms_own_takes_payload(p->program, p->facts, call)) return false;
  const MsExpr *recv = kept_call(recv_e);
  const MsCall *made = recv != NULL ? ms_facts_call(p->facts, recv->id) : NULL;
  Source ignored = {0};
  return made != NULL && ms_own_is_value_ref(made->callee.kind) && ms_class_owns_memory(p->facts, p->classes, recv) && !origin_of_call(p, recv, &ignored);
}

static void note_keep_as(Borrows *p, const MsExpr *kept, bool as_addr) {
  if (kept == NULL) return;
  if (ms_own_is_optional_or(p->program, p->facts, kept)) { note_keep_as(p, kept->u.bin.left, as_addr); note_keep_as(p, kept->u.bin.right, as_addr); return; }
  if (kept->kind == MS_E_MATCH) { for (uint32_t i = 0; i < kept->u.match.arms.len; i++) note_keep_as(p, kept->u.match.arms.ptr[i]->value, as_addr); return; }
  if (!ms_class_owns_memory(p->facts, p->classes, kept) || (!as_addr && ms_own_look_record(p->program, ms_facts_type(p->facts, kept->id)))) return;
  const MsExpr *call = kept_call(kept);
  Keep keep = {.kept = call};
  if (call != NULL && origin_of_arg(p, call, &keep.source) && !rooted_at_self(p, keep.source.place)) keep_list_push(&p->keeps, keep);
  else if (call != NULL && ms_own_declared_ref_result(p->program, &ms_facts_call(p->facts, call->id)->callee) && borrows_temporary(p, call)) {
    ms_own_reportf(p->program, p->module, call->pos, MS_CHECK_TYPE,
                   "`%E` borrows a temporary value that is gone when this statement ends; bind the owner to a name first and borrow from that name, or build the value you keep directly", call);
  }
}
static void note_keep(Borrows *p, const MsExpr *kept) { note_keep_as(p, kept, false); }

static void note_call_keeps(Borrows *p, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(p->facts, call->id);
  const MsExpr *recv = ms_own_call_receiver(call);
  const bool ctor = ms_bind_is_constructor(p->facts, call);
  if (p->ref_result && fact != NULL && fact->callee.kind == MS_REF_CASE) return;
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *v = call->u.call.args.ptr[i].value; uint32_t at = 0;
    const MsCallArg *arg = fact != NULL ? ms_own_call_arg_for(fact, v, &at) : NULL;
    if (!(ctor && arg != NULL && ms_own_look_arg(p->program, fact, at)) && (ctor || (arg != NULL && (arg->flags & MS_PARAM_MOVE) != 0))) note_keep(p, v);
  }
  if (fact != NULL && fact->arg_count != 0 && recv != NULL && fact->args[0].source == MS_ARG_WRITTEN && fact->args[0].node.node == recv->id &&
      ((fact->args[0].flags & MS_PARAM_MOVE) != 0 || ms_own_consuming_method(p->program, &fact->callee)) &&
      !ms_own_result_is_borrowed(p->program, fact->callee.decl.module, fact->callee.decl.node)) note_keep(p, recv);
}

static bool match_names_places(const Borrows *p, const MsExpr *e) {
  bool yields = false;
  for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
    const MsArm *arm = e->u.match.arms.ptr[i];
    if (arm->value == NULL) { if (arm->body.len == 0 || arm->body.ptr[arm->body.len - 1]->kind != MS_S_RETURN) return false; continue; }
    const MsExprKind k = (MsExprKind)arm->value->kind;
    const bool lit = k == MS_E_TEXT && (arm->value->u.text.len == 0 || (arm->value->u.text.len == 1 && arm->value->u.text.ptr[0].expr == NULL));
    if (arm->body.len != 0 || (k != MS_E_NAME && k != MS_E_MEMBER && !lit) || ms_facts_use(p->facts, arm->value->id) == MS_USE_MOVE) return false;
    yields = true;
  }
  return yields;
}

static bool returned_view(const Borrows *p, const MsExpr *v, MsName *local) {
  const MsExpr *callee = v->kind == MS_E_CALL ? v->u.call.callee : NULL;
  const MsCall *fact = callee != NULL ? ms_facts_call(p->facts, v->id) : NULL;
  if (fact == NULL || callee->kind != MS_E_MEMBER) return false;
  if (ms_own_is_fn_or_method(fact->callee.kind)) {
    const MsFunc *d = ms_own_find_func(p->program, &fact->callee);
    if (d == NULL || d->result == NULL || !d->result->is_ref || d->result->args.len != 0 ||
        !(ms_own_type_named(p->program, d->result, "String") || ms_own_type_named(p->program, d->result, "Bytes"))) return false;
  }
  const MsTy ty = ms_facts_type(p->facts, v->id);
  if (!ms_own_declared_ref_result(p->program, &fact->callee) || ty == MS_TY_NONE ||
      (!ms_ty_is(&p->program->types, ty, MS_BUILTIN_Bytes) && !ms_ty_is(&p->program->types, ty, MS_BUILTIN_String))) return false;
  const MsExpr *root = ms_own_member_root(callee->u.member.left); uint32_t b = 0;
  if (!ms_own_is_name(root) || !ms_bind_of(p->facts, root->id, &b)) return false;
  *local = root->u.sym;
  return true;
}

static MsCode describe_returned(Borrows *p, const MsExpr *v, MsStrBuild *text) {
  MsName local = 0; const MsTy ty = ms_facts_type(p->facts, v->id);
  const MsNativeGet get = ty == MS_TY_NONE ? MS_NATIVE_GET_NONE : ms_own_native_get(p->program, p->facts, v);
  if (!p->ref_result && returned_view(p, v, &local)) {
    const MsSpan name = ms_names_span(p->program->names, local);
    ms_own_appendf(p->program, text, "cannot return a view of `%S`: a returned `%s` is owned and a view only borrows `%S`; return the owner itself (`move` it at its last use), build the result directly, or return the view with a `hold` parameter and `&` result so the caller borrows it too",
                   name, ms_ty_is(&p->program->types, ty, MS_BUILTIN_Bytes) ? "Bytes" : "String", name);
    return MS_CHECK_TYPE;
  }
  if (!p->ref_result && v->kind == MS_E_CALL && v->u.call.callee->kind == MS_E_MEMBER &&
      (ms_ty_is(&p->program->types, ty, MS_BUILTIN_Bytes) || ms_ty_is(&p->program->types, ty, MS_BUILTIN_String)) &&
      ms_own_declared_ref_result(p->program, &ms_facts_call(p->facts, v->id)->callee) && borrows_temporary(p, v)) {
    ms_own_appendf(p->program, text, "`%E` borrows a temporary value that is gone when this function returns; return the owner itself or build the result directly, or declare the result `&` with a `hold` parameter so the caller keeps the owner", v);
    return MS_CHECK_TYPE;
  }
  const bool ref_read = ms_own_call_receiver(v) != NULL && ms_facts_call(p->facts, v->id) != NULL && ms_own_declared_ref_result(p->program, &ms_facts_call(p->facts, v->id)->callee);
  const MsExpr *recv = get == MS_NATIVE_GET_NONE && !ref_read ? NULL : v->u.call.callee->u.member.left;
  if ((get == MS_NATIVE_GET_LIST || get == MS_NATIVE_GET_MAP || ref_read) && ms_check_holds_resource(p->program, ty)) {
    ms_own_appendf(p->program, text, "`%E` reads an element that `%E` keeps, and this position would close it a second time; use it in place", v, recv);
    return MS_CHECK_TYPE;
  }
  const bool null_or = ms_own_is_nullable_or(p->program, p->facts, v);
  if (null_or) recv = v->u.bin.left;
  if ((get == MS_NATIVE_GET_PAYLOAD || null_or) && recv->kind == MS_E_MEMBER && ms_own_is_move_ty(p->classes, ty) && !ms_check_property(p->program, ty, MS_PROPERTY_CLONABLE)) {
    ms_own_appendf(p->program, text, "cannot move `%E%s` out: it is read in place from `%E`, which keeps it; it has one owner and no `clone`, so use it in place or move `%E` itself",
                   null_or ? recv : v, null_or ? " or .." : "", recv, recv);
    return MS_CODE(3000, 11);
  }
  return 0;
}

static bool lends_collection(const Borrows *p, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(p->facts, call->id);
  if (fact == NULL || call->u.call.callee->kind != MS_E_MEMBER) return false;
  if (ms_own_is_fn_or_method(fact->callee.kind)) {
    const MsFunc *d = ms_own_find_func(p->program, &fact->callee);
    return d != NULL && d->result != NULL && !ms_own_result_is_direct_ref(p->program, d->result) && ms_own_declared_view_result(p->program, &fact->callee);
  }
  const MsSpan name = ms_names_span(p->program->names, call->u.call.callee->u.member.name);
  return ms_span_is_text(name, "keys") || ms_span_is_text(name, "values") || ms_span_is_text(name, "slice") ||
         ms_span_is_text(name, "split") || ms_span_is_text(name, "lines") || ms_span_is_text(name, "chars");
}

static bool has_view_var(const Borrows *p, uint32_t b) {
  for (size_t i = 0; i < p->view_vars.len; i++) if (p->view_vars.ptr[i].binding == b) return true;
  return false;
}

static void note_returned(void *ctx, const MsExpr *v) {
  Borrows *p = ctx;
  if (p->lambdas != 0) {
    MsName local = 0;
    const bool written_ref = p->outer != NULL && ((p->outer->u.lambda.result != NULL && p->outer->u.lambda.result->is_ref) ||
                                                  ms_ty_result_ref(&p->program->types, ms_facts_type(p->facts, p->outer->id)));
    if (!written_ref && returned_view(p, v, &local)) keep_list_push(&p->keeps, (Keep){.kept = v, .returned = true});
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  if (describe_returned(p, v, &text) != 0) keep_list_push(&p->keeps, (Keep){.kept = v, .returned = true});
  else { const MsExpr *call = kept_call(v); if (call != NULL && lends_collection(p, call)) note_keep_as(p, v, p->ref_result); }
  ms_strbuild_free(&text);
}

static void visit_stmt(void *ctx, const MsStmt *s) {
  Borrows *p = ctx; p->stmt = s->id;
  if (s->kind == MS_S_FOR && s->u.each.body.len != 0) {
    uint32_t lb = 0; Source src = {0}; source_list_clear(&p->extra);
    if (ms_bind_of(p->facts, s->id, &lb) && origin_of_arg(p, s->u.each.iter, &src)) {
      push_source_borrows(p, (Borrow){.binding = lb, .name = s->u.each.name, .at = s->pos, .root = src.root, .place = src.place, .parts = src.parts, .loop = true}, &src);
    }
  } else if (s->kind == MS_S_RETURN && s->u.expr != NULL) {
    if (s->u.expr->kind == MS_E_MATCH) p->returned_match = s->u.expr;
    ms_each_returned(s->u.expr, note_returned, p);
  } else if (s->kind == MS_S_IF && s->u.branch.binding != NULL) {
    const MsExpr *cond = s->u.branch.cond;
    if (s->u.branch.is_mutable && cond != NULL) {
      const MsExpr *shared_through = shared_borrow_in(p, cond);
      if (shared_through != NULL) {
        const MsSpan shared_place = ms_own_place_text(p->source, shared_through);
        ms_own_reportf(p->program, p->module, s->u.branch.binding->pos, MS_CODE(3000, 24),
                       "cannot take a `var` borrow from `%S`: `%S` is shared, so direct access only reads; call `%S.edit()` first to modify a copy-on-write borrow",
                       ms_own_place_text(p->source, cond), shared_place, shared_place);
      }
      const MsExpr *root = ms_own_place_root(cond, NULL);
      const MsRef *ref = ms_own_is_name(root) ? ms_facts_ref(p->facts, root->id) : NULL;
      if (cond->kind != MS_E_PROBE && cond->kind != MS_E_NAME && ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM)) {
        ms_own_note_if_var(p->program, p->module, s->u.branch.binding->pos, cond);
      }
    }
    if (cond != NULL) {
      Source src = {0}; source_list_clear(&p->extra); MsExpr *probe = NULL, *pk = NULL; uint32_t b = 0;
      const bool mut_probe = s->u.branch.is_mutable && ms_own_probe_parts(p->program, p->facts, s, &probe, &pk);
      if (origin_of_arg(p, cond, &src) || (mut_probe && origin_of_arg(p, probe, &src))) {
        if (s->u.branch.is_mutable && !mut_probe && s->u.branch.binding->kind == MS_P_NAME && declared_view_call(p, cond, false) &&
            !ms_own_holds_borrows(p->program, p->facts, cond) && ms_bind_of(p->facts, s->u.branch.binding->id, &b)) {
          local_list_push(&p->view_vars, (Local){b, cond});
        }
        push_pattern_borrows(p, s->u.branch.binding, &src, s->u.branch.is_mutable, ms_own_is_name(cond) && ms_facts_use(p->facts, cond->id) == MS_USE_MOVE, mut_probe ? probe : cond);
      }
    }
  } else if (s->kind == MS_S_BIND) {
    if (s->u.bind.is_mutable && s->u.bind.pattern != NULL && s->u.bind.pattern->kind == MS_P_NAME) ms_bind_id_list_push(&p->vars, s->u.bind.pattern->id);
    note_kept_captures(p, s); note_bind(p, s);
    const MsExpr *call = s->u.bind.value != NULL ? kept_call(s->u.bind.value) : NULL, *recv = ms_own_call_receiver(call);
    const MsCall *fact = call != NULL ? ms_facts_call(p->facts, call->id) : NULL;
    if (fact != NULL && recv != NULL && ms_own_declared_ref_result(p->program, &fact->callee) && borrows_temporary(p, call)) {
      const MsTy part = ms_facts_type(p->facts, call->id), owner = ms_facts_type(p->facts, recv->id);
      if (part != MS_TY_NONE && owner != MS_TY_NONE && part != owner &&
          ms_own_close_method(p->program, owner, ms_names_intern(p->program->names, ms_span_of_text("close"))) != NULL &&
          ms_check_holds_resource(p->program, part) && !ms_check_property(p->program, part, MS_PROPERTY_CLONABLE)) {
        ms_own_reportf(p->program, p->module, call->pos, MS_CHECK_TYPE, "`%E` borrows a part of a temporary that closes when this statement ends; bind the owner first and borrow from it", call);
      }
    }
  } else if (s->kind == MS_S_ASSIGN) {
    note_change(p, s->u.assign.target, true, false, s->id);
    uint32_t root = 0; MsName holder = 0;
    if (s->u.assign.value != NULL && ms_own_holds_borrows(p->program, p->facts, s->u.assign.value) &&
        (s->u.assign.member_target ? holder_of(p, s->u.assign.target, &root, &holder) : ms_bind_of(p->facts, s->id, &root))) {
      tie_stored(p, root, s->u.assign.member_target ? holder : s->u.assign.name, s->pos, s->u.assign.value);
    }
    if (!s->u.assign.has_compound && declared_view_call(p, s->u.assign.value, false) &&
        (s->u.assign.member_target || (ms_bind_of(p->facts, s->id, &root) && !has_view_var(p, root)))) note_keep(p, s->u.assign.value);
    if (!s->u.assign.member_target && ms_bind_of(p->facts, s->id, &root)) {
      const uint32_t len = (uint32_t)ms_names_span(p->program->names, s->u.assign.name).len;
      change_list_push(&p->changes, (Change){.root = root, .pos = s->pos, .end = s->pos.offset + len, .node = s->id, .assign = true, .at = s->pos, .via_node = MS_NO_NODE});
    }
  }
}

static void leave_expr(void *ctx, const MsExpr *e) {
  Borrows *p = ctx;
  if (e->kind == MS_E_LAMBDA && p->lambdas > 0 && --p->lambdas == 0) { p->outer = NULL; ms_bind_id_list_clear(&p->outer_caps); }
}

static void visit_expr(void *ctx, const MsExpr *e) {
  Borrows *p = ctx; uint32_t b = 0;
  if (e->kind == MS_E_LAMBDA && p->lambdas++ == 0) {
    p->outer = e; ms_bind_id_list_free(&p->outer_caps); p->outer_caps = ms_bind_captures(p->facts, e);
  }
  if (e->kind == MS_E_MATCH) {
    Source src = {0}; source_list_clear(&p->extra);
    if (e->u.match.scrutinee != NULL && origin_of_arg(p, e->u.match.scrutinee, &src)) {
      const bool alias = ms_own_is_name(e->u.match.scrutinee) && ms_facts_use(p->facts, e->u.match.scrutinee->id) == MS_USE_MOVE;
      for (uint32_t arm = 0; arm < e->u.match.arms.len; arm++) {
        const MsArm *one = e->u.match.arms.ptr[arm]; const MsRef *bound = ms_facts_ref(p->facts, one->id);
        for (uint32_t at = 0; bound != NULL && (bound->kind == MS_REF_CASE || bound->kind == MS_REF_TYPE) && at < one->bindings.len; at++) {
          push_source_borrows(p, (Borrow){.binding = one->bindings.ptr[at].id, .name = one->bindings.ptr[at].name, .at = one->bindings.ptr[at].pos, .alias = alias, .root = src.root, .place = src.place, .parts = src.parts}, &src);
        }
      }
    }
  }
  note_read(p, e);
  if (e->kind == MS_E_CALL) note_call_keeps(p, e);
  else if (e->kind == MS_E_LIST) for (uint32_t i = 0; i < e->u.list.len; i++) note_keep(p, e->u.list.ptr[i]);
  else if (e->kind == MS_E_MAP) for (uint32_t i = 0; i < e->u.map.len; i++) { note_keep(p, e->u.map.ptr[i].key); note_keep(p, e->u.map.ptr[i].value); }
  else if (e->kind == MS_E_MATCH && e != p->returned_match && ms_facts_type(p->facts, e->id) != MS_TY_NONE && !match_names_places(p, e)) {
    for (uint32_t i = 0; i < e->u.match.arms.len; i++) if (e->u.match.arms.ptr[i]->value != NULL) note_keep(p, e->u.match.arms.ptr[i]->value);
  }
  if (e->kind != MS_E_CALL) return;
  kept_closures(p, e, &p->kept);
  const MsCall *fact = ms_facts_call(p->facts, e->id);
  if (fact == NULL) return;
  if (ms_own_is_name(e->u.call.callee) && ms_bind_of(p->facts, e->u.call.callee->id, &b)) note_closure_call(p, b, e->u.call.callee->pos, e->id);
  for (uint32_t at = 0; at < e->u.call.args.len; at++) {
    const MsExpr *v = e->u.call.args.ptr[at].value, *mv = ms_own_unwrap_callable(v);
    if (ms_own_is_name(v) && ms_bind_of(p->facts, v->id, &b)) note_closure_call(p, b, v->pos, e->id);
    else if (ms_own_method_mutates(p->program, p->facts, mv, true)) note_change(p, mv->u.member.left, false, false, e->id);
  }
  for (uint32_t idx = 0; idx < fact->arg_count; idx++) {
    const MsCallArg *arg = &fact->args[idx]; bool is_recv = false;
    const MsExpr *v = ms_own_call_arg_expr(e, arg, &is_recv);
    if (v == NULL) continue;
    if ((arg->flags & MS_PARAM_MOVE) != 0 && !is_recv && ms_own_is_name(v) && !ms_own_stored_borrow(p->facts, v)) note_change(p, v, false, true, e->id);
    if ((arg->flags & MS_PARAM_VAR) != 0 || (fact->callee.kind != MS_REF_TYPE && changes_c_memory(p, e, v, is_recv))) note_change(p, v, false, false, e->id);
    uint32_t holder = 0; MsName name = 0;
    if ((arg->flags & MS_PARAM_VAR) == 0 || !ms_own_look_record(p->program, ms_facts_type(p->facts, v->id)) || !holder_of(p, v, &holder, &name)) continue;
    for (uint32_t other = 0; other < fact->arg_count; other++) {
      const MsExpr *given = other != idx ? ms_own_call_arg_expr(e, &fact->args[other], NULL) : NULL;
      if (given != NULL && (fact->args[other].flags & MS_PARAM_VAR) == 0 && (ms_own_holds_borrows(p->program, p->facts, given) || (fact->args[other].flags & MS_PARAM_HOLD) != 0)) {
        tie_stored(p, holder, name, e->pos, given);
      }
    }
  }
}

static MsName call_name(const MsExpr *call) {
  const MsExpr *c = call->u.call.callee;
  return c->kind == MS_E_MEMBER ? c->u.member.name : c->u.sym;
}

static void report_keep(Borrows *p, const Keep *keep) {
  if (keep->returned) {
    MsStrBuild text = ms_strbuild_new();
    const MsCode code = describe_returned(p, keep->kept, &text);
    if (code != 0) ms_check_report(p->program, p->module, keep->kept->pos, code, ms_strbuild_finish(&text));
    else ms_strbuild_free(&text);
    return;
  }
  if (!lends_collection(p, keep->source.call) && ms_own_native_get(p->program, p->facts, keep->kept) != MS_NATIVE_GET_NONE) {
    ms_own_reportf(p->program, p->module, keep->kept->pos, MS_CHECK_TYPE, "`%E` reads an element that `%E` keeps, and this position would own it too; use it in place, or `move` the owner instead",
                   keep->kept, keep->kept->u.call.callee->u.member.left);
    return;
  }
  const MsExpr *base = keep->source.call;
  const MsCall *fact = ms_facts_call(p->facts, base->id);
  const bool native = fact != NULL && !ms_own_is_fn_or_method(fact->callee.kind);
  ms_own_reportf(p->program, p->module, keep->kept->pos, MS_CHECK_TYPE,
                 native ? "`%N` borrows `%S`, which this position would keep; use it in place, or `move` the owner instead"
                        : "`%N` returns a reference into `%S`, which this position would keep; use it in place, or `move` the owner instead",
                 native ? call_name(base) : call_name(keep->kept), ms_own_place_text(p->source, keep->source.place));
}

static void report_conflict(Borrows *p, const Borrow *b, const Change *ch, MsPos at) {
  if (ch->end <= ch->pos.offset || ch->end > p->source.len) return;
  const char *verb = ch->read ? "read" : ch->assign ? "reassign" : ch->moved ? "move" : "change";
  const MsCode code = !ch->assign && ch->moved ? MS_CODE(3000, 11) : MS_CHECK_TYPE;
  const MsSpan written = {p->source.ptr + ch->pos.offset, ch->end - ch->pos.offset};
  if (b->loop) {
    ms_own_reportf(p->program, p->module, at, code, "cannot %s `%S` while the loop at %u:%u iterates it; apply the change after the loop, or loop over indexes (`for i in 0..xs.length()`)",
                   verb, written, b->at.line, b->at.column);
    return;
  }
  const char *role = b->captured ? "captures it (closure, at" : b->method_value ? "borrows it (method value, at"
                   : b->mutable_ ? "borrows it (mutable borrow, at" : "borrows it (binding of a part of it, at";
  ms_own_reportf(p->program, p->module, at, code, "cannot %s `%S` while `%N` %s %u:%u); finish using `%N` before this, or reorder so the %s comes after its last use",
                 verb, written, b->name, role, b->at.line, b->at.column, b->name, ch->read ? "read" : "change");
}

static bool places_overlap(const Borrows *p, const MsExpr *a, const MsExpr *b) {
  MsOwnPlace pa, pb;
  return !ms_own_place_of(p->facts, p->program->names, a, false, &pa) ||
         !ms_own_place_of(p->facts, p->program->names, b, false, &pb) || ms_own_places_overlap(&pa, &pb);
}

static void reach_owners(Borrows *p, size_t at) {
  const Change th = p->changes.ptr[at]; const size_t n = p->borrows.len;
  const MsExpr *fixed = NULL; bool known = false;
  for (size_t i = 0; i < n; i++) {
    const Borrow held = p->borrows.ptr[i];
    if (held.binding != th.root) continue;
    known = true;
    bool borrower = false;
    for (size_t j = 0; j < n && !borrower; j++) borrower = p->borrows.ptr[j].binding == held.root;
    if (!borrower && !ms_bind_id_list_contains(&p->vars, held.root)) fixed = held.place;
    Change r = th; r.root = held.root; r.place = held.place; r.through = NULL; r.via_binding = th.root; r.via_node = th.node;
    change_list_push(&p->changes, r);
  }
  if (th.end <= th.pos.offset || th.end > p->source.len) return;
  const MsSpan written = {p->source.ptr + th.pos.offset, th.end - th.pos.offset};
  if (ms_facts_conversion_of(p->facts, th.through->id, MS_CONV_SHARED_BORROW) != NULL) {
    const MsSpan shared_place = ms_own_place_text(p->source, th.through);
    ms_own_reportf(p->program, p->module, th.at, MS_CODE(3000, 24),
                   "cannot change `%S`: `%S` is shared, so direct access only reads; call `%S.edit()` first to modify a copy-on-write borrow",
                   written, shared_place, shared_place);
  } else if (!known) ms_own_reportf(p->program, p->module, th.at, MS_CODE(3000, 24), "cannot change `%S`: `%S` is a stored borrow of a value that is owned outside this function, so it only reads; change the value through its owner", written, ms_own_place_text(p->source, th.through));
  else if (fixed != NULL) ms_own_reportf(p->program, p->module, th.at, MS_CODE(3000, 24), "cannot change `%S`: `%S` is a stored borrow of `%S`, which is not declared `var`", written, ms_own_place_text(p->source, th.through), ms_own_place_text(p->source, ms_own_place_root(fixed, NULL)));
}

static void borrows_judge(Borrows *p, MsStmts body) {
  for (size_t i = 0; i < p->keeps.len; i++) report_keep(p, &p->keeps.ptr[i]);
  for (size_t i = 0, n = p->changes.len; i < n; i++) if (p->changes.ptr[i].through != NULL) reach_owners(p, i);
  for (size_t i = 0; i < p->changes.len; i++) {
    const Change *ch = &p->changes.ptr[i]; const MsExpr *root = ms_own_place_root(ch->place, NULL);
    const bool res = root != NULL && ms_check_holds_resource(p->program, ms_facts_type(p->facts, root->id));
    for (size_t at = 0; ch->lambda != NULL && at < p->kept.len; at++) {
      if (p->kept.ptr[at] == ch->lambda && !res && !ch->read && ch->end > ch->pos.offset && ch->end <= p->source.len) {
        const MsSpan span = {p->source.ptr + ch->pos.offset, ch->end - ch->pos.offset};
        ms_own_reportf(p->program, p->module, ch->at, MS_CHECK_TYPE,
                       "this closure is kept by the runtime (a promise), so it only reads what it captures, but it changes `%S`; send changes through a pipe to one owner, or build the changed value inside the closure and return it",
                       span);
        break;
      }
    }
  }
  CandidateList cands = {0}; LiveQueryList queries = {0};
  for (size_t at = 0; at < p->borrows.len; at++) {
    const Borrow *b = &p->borrows.ptr[at];
    for (size_t i = 0; i < p->changes.len; i++) {
      const Change *ch = &p->changes.ptr[i];
      if ((ch->read && (!b->exclusive || ch->at.offset <= b->at.offset)) || (ch->via_binding == b->binding && ch->via_node != MS_NO_NODE) ||
          (b->alias && !ch->moved) || (ch->value_write && b->parts != 0 && (b->parts & 2u) == 0) || ch->root != b->root ||
          (ch->place != NULL && b->place != NULL && !places_overlap(p, ch->place, b->place))) continue;
      const MsNode qn = ch->via_node != MS_NO_NODE ? ch->via_node : ch->node;
      if (qn == MS_NO_NODE) continue;
      candidate_list_push(&cands, (Candidate){at, i});
      live_query_list_push(&queries, (MsLiveQuery){.at = qn, .binding = b->binding});
    }
  }
  if (queries.len != 0 && body.len != 0) ms_live_compute_queries(p->facts, p->program->names, body, queries.ptr, queries.len);
  size_t reported_borrow = SIZE_MAX;
  for (size_t i = 0; i < cands.len; i++) {
    if (!queries.ptr[i].live_after) queries.ptr[i].live_after = used_in_stmt(p, &p->changes.ptr[cands.ptr[i].change_idx], queries.ptr[i].binding);
    if (!queries.ptr[i].live_after || cands.ptr[i].borrow_idx == reported_borrow) continue;
    const Borrow *b = &p->borrows.ptr[cands.ptr[i].borrow_idx];
    const Change *ch = &p->changes.ptr[cands.ptr[i].change_idx];
    if (b->stored && ch->at.offset < b->at.offset && !ms_own_loop_holds(body, ch->at.offset, b->at.offset, false)) { queries.ptr[i].live_after = false; continue; }
    bool said = false;
    for (size_t j = 0; j < i && !said; j++) {
      said = queries.ptr[j].live_after && p->borrows.ptr[cands.ptr[j].borrow_idx].binding == b->binding && p->changes.ptr[cands.ptr[j].change_idx].node == ch->node;
    }
    if (said) continue;
    report_conflict(p, b, ch, ch->at);
    if (ch->lambda != NULL) report_conflict(p, b, ch, ch->lambda->pos);
    reported_borrow = cands.ptr[i].borrow_idx;
  }
  candidate_list_free(&cands); live_query_list_free(&queries);
  borrow_list_clear(&p->borrows); change_list_clear(&p->changes); local_list_clear(&p->view_vars);
  ms_expr_ptr_list_clear(&p->kept); keep_list_clear(&p->keeps);
  local_list_clear(&p->closures); ms_bind_id_list_clear(&p->vars); ms_bind_id_list_clear(&p->outer_caps);
}

static void borrow_callable(void *ctx, const MsOwnCallable *c) {
  Borrows *p = ctx;
  p->ref_result = c->func != NULL && ms_own_result_is_borrowed(p->program, p->module, c->node);
  if (c->method != NULL && c->method->mutating) ms_bind_id_list_push(&p->vars, c->node);
  for (uint32_t i = 0; i < c->params.len; i++) if (c->params.ptr[i]->is_mutable) ms_bind_id_list_push(&p->vars, c->params.ptr[i]->id);
  ms_walk_callable(&(MsVisitor){.ctx = p, .stmt = visit_stmt, .expr = visit_expr, .leave_expr = leave_expr}, c->params, c->body);
  p->ref_result = false;
  borrows_judge(p, c->body);
}

void ms_own_borrows(MsCheckProgram *program, MsClassifier *classes, uint32_t m) {
  if (program->diagnostics.len != 0 || program->modules.len <= program->user_modules) return;
  Borrows p = {.program = program, .classes = classes, .module = m, .facts = &program->modules.ptr[m].facts, .source = program->modules.ptr[m].source};
  const MsModule *tree = program->modules.ptr[m].tree;
  const MsVisitor v = {.ctx = &p, .stmt = visit_stmt, .expr = visit_expr, .leave_expr = leave_expr};
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, borrow_callable, &p)) { ms_walk_decl(&v, tree->decls[i]); borrows_judge(&p, (MsStmts){0}); }
  }
  borrow_list_free(&p.borrows); change_list_free(&p.changes); local_list_free(&p.view_vars);
  ms_expr_ptr_list_free(&p.kept); keep_list_free(&p.keeps); local_list_free(&p.closures); source_list_free(&p.extra);
  ms_bind_id_list_free(&p.vars); ms_bind_id_list_free(&p.outer_caps);
}
