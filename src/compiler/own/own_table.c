/* compiler/own/own_table.c: one walk per body fills the ownership table; borrow conflicts and stored looks are judged on it. */
#include "compiler/own/own_table.h"

#include "base/alloc.h"
#include "base/sort.h"
#include "compiler/check/properties.h"

MS_LIST_DEFINE(OwnLiveQueryList, own_live_query_list, MsLiveQuery)
typedef struct OwnCandidate { size_t loan_idx, write_idx; } OwnCandidate;
MS_LIST_DEFINE(OwnCandidateList, own_candidate_list, OwnCandidate)

void own_hold(Own *own, unsigned tier, size_t from) {
  MsCheckDiagList *found = &own->program->diagnostics;
  for (size_t at = from; at < found->len; at++) ms_check_diag_list_push(own->held[tier], found->ptr[at]);
  found->len = from;
}

/* ---- origin: the one classifier of where a value comes from ---- */

static bool is_look(const Own *o, const MsExpr *expr) {
  const MsTy ty = ms_facts_type(o->facts, expr->id);
  return ty != MS_TY_NONE && ms_own_look_record(o->program, ty);
}

static const MsExpr *probe_root(const MsExpr *e) {
  for (;;) {
    e = ms_own_place_root(e, NULL);
    if (e != NULL && e->kind == MS_E_PROBE) e = e->u.bin.left;
    else return e;
  }
}

/* The positions of a method's result that the result borrows from, when the receiver is one of several type arguments. */
static uint32_t result_parts(const Own *o, const MsCall *fact) {
  if (fact->callee.kind != MS_REF_METHOD && fact->callee.kind != MS_REF_NATIVE) return 0;
  const MsMethodEntry *e = ms_check_method_at(o->program, fact->callee.decl.module, fact->callee.decl.node);
  if (e == NULL || e->source == NULL || e->source->receiver_args.len < 2) return 0;
  uint32_t mask = 0;
  for (uint32_t i = 0; i < e->source->receiver_args.len && i < 32; i++) {
    if (ms_own_writes_name(e->source->func.result, e->source->receiver_args.ptr[i]->name)) mask |= UINT32_C(1) << i;
  }
  return mask == (UINT32_C(1) << e->source->receiver_args.len) - 1 ? 0 : mask;
}

static void origin_of(Own *o, const MsExpr *e, bool borrow, bool look);

/* A call views the operands its callee borrows. The borrow lane numbers the receiver as position 0 for every callee
 * with one; the look lane only for methods, and only follows constructor operands that are looks. */
static void origin_of_call(Own *o, const MsExpr *call, bool borrow, bool look) {
  const MsCall *fact = ms_facts_call(o->facts, call->id);
  if (fact == NULL) return;
  const MsExpr *callee = call->u.call.callee;
  const bool fn_value = !ms_own_is_value_ref(fact->callee.kind) && ms_own_fn_returns_ref(&o->program->types, fact->callee_ty);
  const bool receiver = callee->kind == MS_E_MEMBER && fact->callee.kind != MS_REF_FUNCTION &&
                        fact->callee.kind != MS_REF_TYPE && !fn_value;
  if (borrow && ((!ms_own_is_value_ref(fact->callee.kind) && !fn_value) || !ms_class_owns_memory(o->facts, o->classes, call) ||
                 (receiver && ms_own_takes_payload(o->program, o->facts, call) && callee->u.member.left->kind != MS_E_CALL))) {
    borrow = false;
  }
  const bool constructor = ms_bind_is_constructor(o->facts, call);
  const bool look_receiver = !constructor && callee->kind == MS_E_MEMBER && fact->callee.kind == MS_REF_METHOD;
  for (uint32_t index = 0; index <= call->u.call.args.len; index++) {
    const MsExpr *value = index == 0 ? (callee->kind == MS_E_MEMBER ? callee->u.member.left : NULL)
                                     : call->u.call.args.ptr[index - 1].value;
    if (value == NULL) continue;
    bool by_borrow = false, by_look = false;
    if (index == 0) {
      by_borrow = borrow && receiver && ms_own_call_borrows(o->program, fact, 0);
      by_look = look && look_receiver && ms_own_call_borrows(o->program, fact, 0);
    } else {
      by_borrow = borrow && ms_own_call_borrows(o->program, fact, receiver ? index : index - 1);
      uint32_t at = 0;
      const MsCallArg *arg = constructor ? ms_own_call_arg_for(fact, value, &at) : NULL;
      by_look = look && (constructor ? (is_look(o, value) || (arg != NULL && ms_own_look_arg(o->program, fact, at)))
                                     : ms_own_call_borrows(o->program, fact, index - 1 + (look_receiver ? 1u : 0u)));
    }
    if (!by_borrow && !by_look) continue;
    const size_t from = o->leaves.len;
    origin_of(o, value, by_borrow, by_look);
    for (size_t i = from; i < o->leaves.len; i++) {
      OwnLeaf *leaf = &o->leaves.ptr[i];
      if (leaf->call == NULL) { leaf->call = call; leaf->parts = receiver && index == 0 ? result_parts(o, fact) : 0; }
    }
  }
}

/* Appends the leaves of `e` to `o->leaves`; `borrow` and `look` say which lanes reach `e` at all. */
static void origin_of(Own *o, const MsExpr *e, bool borrow, bool look) {
  if (e == NULL || (!borrow && !look)) return;
  const MsExpr *at = probe_root(e);
  if (ms_own_is_name(at)) {
    uint32_t root = 0;
    if (!ms_bind_of(o->facts, at->id, &root)) return;
    const bool owns = borrow && ms_class_owns_memory(o->facts, o->classes, e);
    if (owns || look) {
      own_leaf_list_push(&o->leaves, (OwnLeaf){.root = root, .place = e, .name = at,
                                              .lane = (uint8_t)((owns ? LANE_BORROW : 0) | (look ? LANE_LOOK : 0))});
    }
  } else if (ms_own_is_try(at)) {
    origin_of(o, at->u.bin.left, borrow && at == e, look);
  } else if (at->kind == MS_E_BINARY && at->op == MS_B_OR) {
    const MsExpr *left = at->u.bin.left;
    const bool nullable = ms_ty_is(&o->program->types, ms_facts_type(o->facts, left->id), MS_BUILTIN_Nullable);
    origin_of(o, left, borrow && at == e && nullable && left->kind == MS_E_CALL, look);
    origin_of(o, at->u.bin.right, false, look);
  } else if (at->kind == MS_E_MATCH) {
    for (uint32_t arm = 0; arm < at->u.match.arms.len; arm++) origin_of(o, at->u.match.arms.ptr[arm]->value, false, look);
  } else if (at->kind == MS_E_LIST) {
    for (uint32_t i = 0; i < at->u.list.len; i++) origin_of(o, at->u.list.ptr[i], false, look);
  } else if (at->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < at->u.map.len; i++) {
      origin_of(o, at->u.map.ptr[i].key, false, look);
      origin_of(o, at->u.map.ptr[i].value, false, look);
    }
  } else if (at->kind == MS_E_CALL) {
    origin_of_call(o, at, borrow && at == e, look);
  }
}

bool own_origin(Own *o, const MsExpr *arg, OwnLeaf *out) {
  const size_t base = o->leaves.len;
  origin_of(o, arg, true, false);
  bool found = false;
  for (size_t i = base; i < o->leaves.len; i++) {
    if (found) own_leaf_list_push(&o->extra, o->leaves.ptr[i]);
    else { *out = o->leaves.ptr[i]; found = true; }
  }
  o->leaves.len = base;
  return found;
}

/* ---- scopes, bindings and reads ---- */

static uint32_t push_scope(Own *o, uint32_t parent, uint32_t lo, uint32_t hi, bool is_loop) {
  const uint32_t id = (uint32_t)o->scopes.len + 1;
  const uint32_t loop_scope = is_loop ? id : (parent != 0 ? o->scopes.ptr[parent - 1].loop_scope : 0);
  own_scope_list_push(&o->scopes, (OwnScope){.parent = parent, .loop_scope = loop_scope, .lo = lo, .hi = hi});
  o->scope = id;
  return id;
}

static void pop_scope(Own *o, uint32_t saved) {
  const uint32_t hi = o->scope != 0 ? o->scopes.ptr[o->scope - 1].hi : 0;
  o->scope = saved;
  if (saved != 0 && hi > o->scopes.ptr[saved - 1].hi) o->scopes.ptr[saved - 1].hi = hi;
}

static void bind_site(Own *o, uint32_t binding, MsPos at, MsName name, MsNode ty_node, bool is_param) {
  if (binding >= o->bind_cap || o->bind_at[binding] >= 0) return;
  const MsTy ty = ms_facts_type(o->facts, ty_node);
  const uint32_t decl_index = o->scope != 0 ? o->scopes.ptr[o->scope - 1].decl_count++ : 0;
  o->bind_at[binding] = (int32_t)o->binds.len;
  ms_bind_id_list_push(&o->bound, binding);
  own_bind_list_push(&o->binds, (OwnBind){.scope = o->scope, .decl_index = decl_index, .at = at, .name = name,
                                          .is_closeable = ty != MS_TY_NONE && ms_check_holds_resource(o->program, ty),
                                          .is_param = is_param});
}

static void on_pattern(void *ctx, const MsPattern *name) {
  Own *o = ctx;
  uint32_t binding = 0;
  if (ms_bind_of(o->facts, name->id, &binding)) bind_site(o, binding, name->pos, name->u.name, name->id, false);
}

static void bind_params(Own *o, MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    uint32_t binding = 0;
    if (ms_bind_of(o->facts, params.ptr[i]->id, &binding)) {
      bind_site(o, binding, params.ptr[i]->pos, params.ptr[i]->name, params.ptr[i]->id, true);
    }
  }
}

static const OwnBind *bind_info(const Own *o, uint32_t binding) {
  return binding < o->bind_cap && o->bind_at[binding] >= 0 ? &o->binds.ptr[o->bind_at[binding]] : NULL;
}
static const OwnScope *scope_info(const Own *o, uint32_t id) { return id != 0 && id <= o->scopes.len ? &o->scopes.ptr[id - 1] : NULL; }
static bool scope_contains(const Own *o, uint32_t ancestor, uint32_t desc) {
  for (uint32_t cur = desc; cur != 0; cur = o->scopes.ptr[cur - 1].parent) if (cur == ancestor) return true;
  return false;
}

static bool param_binding(const Own *o, MsNode node, uint32_t binding) {
  if (ms_own_is_param(o->facts, node, NULL)) return true;
  const OwnBind *info = bind_info(o, binding);
  return info != NULL && info->is_param;
}

/* ---- loans (borrow lane) ---- */

static void push_loan(Own *o, OwnLoan loan, bool through_look) {
  const size_t count = o->loans.len;
  bool derived_any = false;
  for (size_t i = 0; i < count; i++) {
    const OwnLoan p = o->loans.ptr[i];
    if (p.binding == loan.root && p.root != loan.binding) {
      OwnLoan derived = loan;
      derived.root = p.root; derived.place = p.place; derived.parts = p.parts; derived.alias = false;
      own_loan_list_push(&o->loans, derived);
      derived_any = true;
    }
  }
  if (!through_look || !derived_any) own_loan_list_push(&o->loans, loan);
}

static bool answers_look_part(const Own *o, const MsExpr *call) {
  const MsCall *fact = call != NULL ? ms_facts_call(o->facts, call->id) : NULL;
  if (fact == NULL || fact->callee.kind != MS_REF_METHOD || call->u.call.callee->kind != MS_E_MEMBER) return false;
  const MsMethodEntry *entry = ms_check_method_at(o->program, fact->callee.decl.module, fact->callee.decl.node);
  return entry != NULL && !entry->source->holding && ms_own_look_record(o->program, entry->receiver) &&
         ms_own_result_is_borrowed(o->program, fact->callee.decl.module, fact->callee.decl.node);
}

static void push_source_loans(Own *o, OwnLoan loan, const OwnLeaf *source) {
  push_loan(o, loan, answers_look_part(o, source->call));
  for (size_t i = 0; i < o->extra.len; i++) {
    loan.root = o->extra.ptr[i].root; loan.place = o->extra.ptr[i].place; loan.parts = o->extra.ptr[i].parts;
    push_loan(o, loan, answers_look_part(o, o->extra.ptr[i].call));
  }
}

static void push_pattern_loans(Own *o, const MsPattern *pattern, const OwnLeaf *source, bool is_mutable, bool alias) {
  uint32_t binding = 0;
  if (pattern->kind == MS_P_NAME && ms_bind_of(o->facts, pattern->id, &binding)) {
    push_source_loans(o, (OwnLoan){.binding = binding, .name = pattern->u.name, .at = pattern->pos, .mutable_ = is_mutable,
                                   .alias = alias, .root = source->root, .place = source->place, .parts = source->parts},
                      source);
    return;
  }
  for (uint32_t at = 0; !is_mutable && pattern->kind == MS_P_LIST && at < pattern->u.list.len; at++) {
    push_pattern_loans(o, pattern->u.list.ptr[at], source, false, false);
  }
  for (uint32_t at = 0; !is_mutable && pattern->kind == MS_P_TYPE && at < pattern->u.fields.len; at++) {
    push_pattern_loans(o, pattern->u.fields.ptr[at].pattern, source, false, alias);
  }
}

/* `p` when `value` is `p.read()` of a C struct through a named `Ptr` or `ConstPtr`: the binding borrows C memory. */
static const MsExpr *c_read_pointer(const Own *o, const MsExpr *value) {
  const MsExpr *callee = value->kind == MS_E_CALL ? value->u.call.callee : NULL;
  if (callee == NULL || callee->kind != MS_E_MEMBER || !ms_own_is_name(callee->u.member.left) ||
      !ms_span_is_text(ms_names_span(o->program->names, callee->u.member.name), "read") ||
      ms_ty_kind(&o->program->types, ms_facts_type(o->facts, value->id)) != MS_TY_TYPE) {
    return NULL;
  }
  MsTy pointer = ms_facts_type(o->facts, callee->u.member.left->id);
  if (ms_ty_is(&o->program->types, pointer, MS_BUILTIN_Nullable)) pointer = ms_ty_args(&o->program->types, pointer)[0];
  return ms_ty_is(&o->program->types, pointer, MS_BUILTIN_Ptr) || ms_ty_is(&o->program->types, pointer, MS_BUILTIN_ConstPtr)
             ? callee->u.member.left : NULL;
}

/* Handing a `Ptr` to a call, or writing through it, may change or free the memory it points at. */
static bool changes_c_memory(const Own *o, const MsExpr *call, const MsExpr *value, bool is_recv) {
  if (!ms_own_is_name(value) || !ms_ty_is(&o->program->types, ms_facts_type(o->facts, value->id), MS_BUILTIN_Ptr)) return false;
  return !is_recv || ms_span_is_text(ms_names_span(o->program->names, call->u.call.callee->u.member.name), "write");
}

static void note_bind(Own *o, const MsStmt *stmt) {
  const MsPattern *pattern = stmt->u.bind.pattern;
  const MsExpr *value = stmt->u.bind.value;
  OwnLeaf source = {0};
  uint32_t binding = 0;
  own_leaf_list_clear(&o->extra);
  const MsExpr *mv = ms_own_unwrap_callable(value);
  if (pattern != NULL && pattern->kind == MS_P_NAME && ms_own_is_method_value(o->facts, mv) &&
      ms_bind_of(o->facts, pattern->id, &binding) && own_origin(o, mv->u.member.left, &source)) {
    push_loan(o, (OwnLoan){.binding = binding, .name = pattern->u.name, .at = value->pos, .method_value = true,
                           .root = source.root, .place = source.place}, false);
    return;
  }
  const MsExpr *pointer = pattern != NULL && value != NULL ? c_read_pointer(o, value) : NULL;
  if (pointer != NULL && ms_bind_of(o->facts, pointer->id, &source.root)) {
    source.place = pointer;
    push_pattern_loans(o, pattern, &source, stmt->u.bind.is_mutable, false);
    return;
  }
  if (pattern == NULL || value == NULL || !own_origin(o, value, &source)) return;
  if (pattern->kind == MS_P_NAME && ms_bind_of(o->facts, pattern->id, &binding)) {
    if (stmt->u.bind.is_mutable && own_declared_view_call(o, value, true) && !own_declares_view(o, value)) own_note_keep(o, value);
    else if (stmt->u.bind.is_mutable && own_declared_view_call(o, value, false)) ms_bind_id_list_push(&o->view_vars, binding);
    if (value->kind == MS_E_MEMBER && (ms_check_holds_resource(o->program, ms_facts_type(o->facts, value->id)) ||
                                       ms_facts_use(o->facts, value->id) == MS_USE_MOVE)) {
      return;
    }
  }
  push_pattern_loans(o, pattern, &source, stmt->u.bind.is_mutable,
                     ms_own_is_name(value) && ms_facts_use(o->facts, value->id) == MS_USE_MOVE);
}

static void note_if_bind(Own *o, const MsStmt *stmt) {
  const MsExpr *cond = stmt->u.branch.cond;
  if (cond == NULL) return;
  OwnLeaf source = {0};
  own_leaf_list_clear(&o->extra);
  MsExpr *probe = NULL, *probe_key = NULL;
  const bool mut_probe = stmt->u.branch.is_mutable && ms_own_probe_parts(o->program, o->facts, stmt, &probe, &probe_key);
  if (!own_origin(o, cond, &source) && (!mut_probe || !own_origin(o, probe, &source))) return;
  push_pattern_loans(o, stmt->u.branch.binding, &source, stmt->u.branch.is_mutable,
                     ms_own_is_name(cond) && ms_facts_use(o->facts, cond->id) == MS_USE_MOVE);
}

static void note_match_loans(Own *o, const MsExpr *expr) {
  OwnLeaf source = {0};
  own_leaf_list_clear(&o->extra);
  if (expr->u.match.scrutinee == NULL || !own_origin(o, expr->u.match.scrutinee, &source)) return;
  const bool alias = ms_own_is_name(expr->u.match.scrutinee) &&
                     ms_facts_use(o->facts, expr->u.match.scrutinee->id) == MS_USE_MOVE;
  for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) {
    const MsArm *one = expr->u.match.arms.ptr[arm];
    const MsRef *bound = ms_facts_ref(o->facts, one->id);
    for (uint32_t at = 0; bound != NULL && (bound->kind == MS_REF_CASE || bound->kind == MS_REF_TYPE) && at < one->bindings.len; at++) {
      push_source_loans(o, (OwnLoan){.binding = one->bindings.ptr[at].id, .name = one->bindings.ptr[at].name,
                                     .at = one->bindings.ptr[at].pos, .alias = alias, .root = source.root,
                                     .place = source.place, .parts = source.parts},
                        &source);
    }
  }
}

typedef struct Captured { Own *own; MsBindIdList captures, done; const MsStmt *stmt; uint32_t binding; MsPos at; bool local; } Captured;

static void tie_capture(void *ctx, const MsExpr *expr) {
  Captured *scan = ctx;
  Own *o = scan->own;
  uint32_t decl = 0, root = 0;
  if (!ms_own_is_name(expr) || !ms_bind_of(o->facts, expr->id, &decl) || !ms_bind_id_list_contains(&scan->captures, decl) ||
      ms_bind_id_list_contains(&scan->done, decl) || !ms_bind_of(o->facts, expr->id, &root) ||
      (!scan->local && (!ms_class_owns_memory(o->facts, o->classes, expr) ||
                        ms_check_holds_resource(o->program, ms_facts_type(o->facts, expr->id))))) {
    return;
  }
  ms_bind_id_list_push(&scan->done, decl);
  push_loan(o, (OwnLoan){.binding = scan->binding, .name = scan->stmt->u.bind.pattern->u.name, .at = scan->at, .root = root,
                         .place = expr, .captured = true}, false);
}

static bool method_mutates_name(Own *o, const MsExpr *mv) { return ms_own_method_mutates(o->program, o->facts, mv, true); }

static void note_kept_captures(Own *o, const MsStmt *stmt) {
  const MsExpr *value = ms_own_strip_try(stmt->u.bind.value), *mv = ms_own_unwrap_callable(value);
  const MsPattern *pattern = stmt->u.bind.pattern;
  uint32_t binding = 0;
  if (mv != NULL && pattern != NULL && pattern->kind == MS_P_NAME && ms_bind_of(o->facts, pattern->id, &binding) &&
      method_mutates_name(o, mv)) {
    own_local_list_push(&o->closures, (OwnLocal){.binding = binding, .lambda = mv});
    uint32_t root = 0;
    if (ms_own_is_name(mv->u.member.left) && ms_bind_of(o->facts, mv->u.member.left->id, &root)) {
      own_write_list_push(&o->writes, (OwnWrite){.root = root, .pos = mv->u.member.left->pos, .end = mv->u.member.left->end.offset,
                                                 .node = mv->id, .at = mv->pos, .lambda = mv, .via_node = MS_NO_NODE});
    }
    return;
  }
  if (value == NULL || (value->kind != MS_E_CALL && value->kind != MS_E_LAMBDA) || pattern == NULL ||
      pattern->kind != MS_P_NAME || !ms_bind_of(o->facts, pattern->id, &binding)) {
    return;
  }
  MsExprPtrList closures = {0};
  const bool local = value->kind == MS_E_LAMBDA && ms_facts_use(o->facts, value->id) == MS_USE_BORROW;
  if (local) { own_local_list_push(&o->closures, (OwnLocal){.binding = binding, .lambda = value}); ms_expr_ptr_list_push(&closures, value); }
  else own_kept_closures(o, value, &closures);
  for (size_t i = 0; i < closures.len; i++) {
    Captured scan = {.own = o, .captures = ms_bind_captures(o->facts, closures.ptr[i]), .stmt = stmt,
                     .binding = binding, .at = pattern->pos, .local = local};
    ms_walk_expr(&(MsVisitor){.ctx = &scan, .expr = tie_capture}, closures.ptr[i]);
    ms_bind_id_list_free(&scan.captures); ms_bind_id_list_free(&scan.done);
  }
  ms_expr_ptr_list_free(&closures);
}

/* ---- writes (borrow lane) ---- */

static void note_closure_call(Own *o, uint32_t binding, MsPos at, MsNode call_node) {
  for (size_t i = 0; i < o->closures.len; i++) {
    if (o->closures.ptr[i].binding != binding) continue;
    const size_t count = o->writes.len;
    for (size_t c = 0; c < count; c++) {
      OwnWrite derived = o->writes.ptr[c];
      if (derived.lambda != o->closures.ptr[i].lambda) continue;
      derived.lambda = o->outer; derived.via_binding = binding; derived.via_node = call_node; derived.at = at;
      own_write_list_push(&o->writes, derived);
    }
  }
}

static const MsExpr *captured_by_open_closure(const Own *o, const MsExpr *name) {
  uint32_t binding = 0;
  if (o->outer == NULL || !ms_bind_of(o->facts, name->id, &binding)) return NULL;
  MsBindIdList captures = ms_bind_captures(o->facts, o->outer);
  const bool captured = ms_bind_id_list_contains(&captures, binding);
  ms_bind_id_list_free(&captures);
  return captured ? o->outer : NULL;
}

static void note_write(Own *o, const MsExpr *place, bool assign, bool moved, MsNode node) {
  if (place == NULL) return;
  const MsExpr *at = place, *map_value = NULL;
  for (;;) {
    MsExpr *left = NULL, *index = NULL;
    if (at->kind == MS_E_MEMBER) { at = at->u.member.left; map_value = NULL; }
    else if (ms_expr_index(at, &left, &index)) { at = left; map_value = left; }
    else break;
  }
  const bool value_write = !assign && !moved && map_value != NULL &&
                           ms_ty_is(&o->program->types, ms_facts_type(o->facts, map_value->id), MS_BUILTIN_Map);
  uint32_t root = 0;
  if (ms_own_is_name(at) && ms_bind_of(o->facts, at->id, &root)) {
    const bool stored_field = assign && place->kind == MS_E_MEMBER;
    own_write_list_push(&o->writes, (OwnWrite){.root = root, .pos = ms_expr_start(place), .end = place->end.offset,
                                               .node = node, .moved = moved, .assign = assign && !stored_field,
                                               .at = stored_field ? place->pos : ms_expr_start(place), .place = place,
                                               .lambda = captured_by_open_closure(o, at), .via_node = MS_NO_NODE,
                                               .value_write = value_write});
  }
}

/* ---- links and stores (look lane) ---- */

static void add_link(OwnLinkList *list, uint32_t holder, uint32_t source) {
  for (size_t at = 0; at < list->len; at++) if (list->ptr[at].holder == holder && list->ptr[at].source == source) return;
  own_link_list_push(list, (OwnLink){holder, source});
}

/* The bindings whose lifetime `holder` depends on through `expr`: a holder that is itself a view passes on what it looks at. */
static void sources_of(Own *o, const MsExpr *expr, uint32_t holder) {
  const size_t base = o->leaves.len;
  origin_of(o, expr, false, true);
  for (size_t i = base; i < o->leaves.len; i++) {
    const OwnLeaf leaf = o->leaves.ptr[i];
    bool through = false;
    for (size_t at = 0; at < o->links.len; at++) {
      if (o->links.ptr[at].holder == leaf.root && o->links.ptr[at].source != holder) {
        add_link(&o->links, holder, o->links.ptr[at].source);
        through = true;
      }
    }
    if (!through && !is_look(o, leaf.name)) add_link(&o->links, holder, leaf.root);
  }
  o->leaves.len = base;
}

static void record_alias(Own *o, uint32_t holder, const MsExpr *expr) {
  if (expr == NULL) return;
  for (;;) {
    expr = ms_own_place_root(expr, NULL);
    if (expr != NULL && (expr->kind == MS_E_PROBE || ms_own_is_try(expr))) expr = expr->u.bin.left;
    else break;
  }
  uint32_t target = 0;
  if (ms_own_is_name(expr) && ms_bind_of(o->facts, expr->id, &target) && target != holder) {
    add_link(&o->aliases, holder, target);
    return;
  }
  const MsCall *fact = expr->kind == MS_E_CALL ? ms_facts_call(o->facts, expr->id) : NULL;
  const MsExpr *recv = ms_own_call_receiver(expr);
  if (fact != NULL && recv != NULL && ms_own_call_borrows(o->program, fact, 0)) record_alias(o, holder, recv);
}

/* A store into an alias of a `var` is a store into what it aliases. */
static void record_store_for(Own *o, uint32_t holder, bool holder_param, size_t begin, size_t end, uint32_t start,
                             uint32_t stop, MsPos at, MsBindIdList *visited) {
  if (ms_bind_id_list_contains(visited, holder)) return; /* an alias cycle */
  ms_bind_id_list_push(visited, holder);
  bool aliased = false;
  for (size_t i = 0; i < o->aliases.len; i++) {
    if (o->aliases.ptr[i].holder == holder && o->aliases.ptr[i].source != holder) {
      const uint32_t owner = o->aliases.ptr[i].source;
      const OwnBind *info = bind_info(o, owner);
      record_store_for(o, owner, info != NULL && info->is_param, begin, end, start, stop, at, visited);
      aliased = true;
    }
  }
  for (size_t i = begin; !aliased && i < end; i++) {
    own_store_list_push(&o->stores, (OwnStore){.holder = holder, .source = o->links.ptr[i].source, .start = start,
                                               .end = stop, .holder_param = holder_param, .at = at});
  }
  visited->len--;
}

static void note_store(Own *o, uint32_t holder, bool holder_param, const MsExpr *value, uint32_t start, uint32_t end, MsPos at) {
  const size_t before = o->links.len;
  sources_of(o, value, holder);
  MsBindIdList visited = {0};
  record_store_for(o, holder, holder_param, before, o->links.len, start, end, at, &visited);
  ms_bind_id_list_free(&visited);
}

static const MsExpr *root_name(const MsExpr *place) {
  for (;;) {
    place = ms_own_place_root(place, NULL);
    if (place != NULL && (place->kind == MS_E_PROBE || ms_own_is_try(place))) place = place->u.bin.left;
    else return place;
  }
}

typedef struct PatternSource { Own *own; const MsExpr *value; bool is_mutable, from_if; } PatternSource;

static void on_pattern_source(void *ctx, const MsPattern *pattern) {
  PatternSource *ps = ctx;
  Own *o = ps->own;
  uint32_t binding = 0;
  if (!ms_bind_of(o->facts, pattern->id, &binding)) return;
  const bool moved = ms_facts_use(o->facts, ps->value->id) == MS_USE_MOVE;
  if (ps->from_if || is_look(o, ps->value) || !moved) sources_of(o, ps->value, binding);
  if (ps->is_mutable && (ps->from_if || (!moved && !is_look(o, ps->value)))) record_alias(o, binding, ps->value);
}

static void look_stmt(Own *o, const MsStmt *stmt) {
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern != NULL && stmt->u.bind.value != NULL) {
    PatternSource ps = {o, stmt->u.bind.value, stmt->u.bind.is_mutable, false};
    ms_walk_pattern(stmt->u.bind.pattern, on_pattern_source, &ps);
  } else if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.value != NULL && is_look(o, stmt->u.assign.value)) {
    uint32_t holder = 0;
    MsNode node = stmt->id;
    if (stmt->u.assign.member_target) {
      const MsExpr *name = stmt->u.assign.target != NULL ? root_name(stmt->u.assign.target) : NULL;
      if (!ms_own_is_name(name)) return;
      node = name->id;
    }
    if (ms_bind_of(o->facts, node, &holder)) {
      note_store(o, holder, param_binding(o, node, holder), stmt->u.assign.value, stmt->pos.offset,
                 stmt->u.assign.value->end.offset, stmt->pos);
    }
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    PatternSource ps = {o, stmt->u.branch.cond, stmt->u.branch.is_mutable, true};
    ms_walk_pattern(stmt->u.branch.binding, on_pattern_source, &ps);
  } else if (stmt->kind == MS_S_FOR) sources_of(o, stmt->u.each.iter, stmt->id);
}

static void look_expr(Own *o, const MsExpr *expr) {
  uint32_t binding = 0;
  if (ms_own_is_name(expr) && ms_bind_of(o->facts, expr->id, &binding)) {
    own_read_list_push(&o->reads, (OwnRead){binding, expr->pos.offset});
  } else if (expr->kind == MS_E_CALL) {
    const MsCall *fact = ms_facts_call(o->facts, expr->id);
    if (fact == NULL || ms_bind_is_constructor(o->facts, expr)) return;
    for (uint32_t at = 0; at < fact->arg_count; at++) {
      if ((fact->args[at].flags & MS_PARAM_VAR) == 0) continue;
      const MsExpr *place = ms_own_call_arg_expr(expr, &fact->args[at], NULL);
      const MsExpr *name = place != NULL ? root_name(place) : NULL;
      uint32_t holder = 0;
      if (!ms_own_is_name(name) || !ms_bind_of(o->facts, name->id, &holder)) continue;
      for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
        const MsExpr *value = expr->u.call.args.ptr[i].value;
        const MsCallArg *arg = ms_own_call_arg_for(fact, value, NULL);
        if (arg != NULL && (arg->flags & MS_PARAM_MOVE) != 0 && is_look(o, value)) {
          note_store(o, holder, param_binding(o, name->id, holder), value, ms_expr_start(expr).offset, expr->end.offset, expr->pos);
        }
      }
    }
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t at = 0; at < expr->u.match.arms.len; at++) {
      const MsArm *arm = expr->u.match.arms.ptr[at];
      for (uint32_t b = 0; b < arm->bindings.len; b++) sources_of(o, expr->u.match.scrutinee, arm->bindings.ptr[b].id);
    }
  }
}

/* ---- the walk ---- */

static void borrow_stmt(Own *o, const MsStmt *stmt) {
  if (stmt->kind == MS_S_FOR && stmt->u.each.body.len != 0) {
    uint32_t loop_binding = 0;
    OwnLeaf source = {0};
    own_leaf_list_clear(&o->extra);
    if (ms_bind_of(o->facts, stmt->id, &loop_binding) && own_origin(o, stmt->u.each.iter, &source)) {
      push_source_loans(o, (OwnLoan){.binding = loop_binding, .name = stmt->u.each.name, .at = stmt->pos, .root = source.root,
                                     .place = source.place, .parts = source.parts, .loop = true}, &source);
    }
  }
  if (stmt->kind == MS_S_RETURN) own_note_return(o, stmt);
  if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    if (stmt->u.branch.is_mutable) {
      const MsExpr *cond = stmt->u.branch.cond, *root = ms_own_place_root(cond, NULL);
      const MsRef *ref = ms_own_is_name(root) ? ms_facts_ref(o->facts, root->id) : NULL;
      if (cond->kind != MS_E_PROBE && cond->kind != MS_E_NAME && ref != NULL &&
          (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM)) {
        const size_t from = o->program->diagnostics.len;
        ms_own_note_if_var(o->program, o->module, stmt->u.branch.binding->pos, cond);
        own_hold(o, OWN_TIER_BORROWS, from);
      }
    }
    note_if_bind(o, stmt);
  }
  if (stmt->kind == MS_S_BIND) {
    note_kept_captures(o, stmt);
    note_bind(o, stmt);
    own_note_borrowed_temporary(o, stmt);
  } else if (stmt->kind == MS_S_ASSIGN) {
    note_write(o, stmt->u.assign.target, true, false, stmt->id);
    uint32_t root = 0;
    if (!stmt->u.assign.has_compound && own_declared_view_call(o, stmt->u.assign.value, false) &&
        (stmt->u.assign.member_target ||
         (ms_bind_of(o->facts, stmt->id, &root) && !ms_bind_id_list_contains(&o->view_vars, root)))) {
      own_note_keep(o, stmt->u.assign.value);
    }
    if (!stmt->u.assign.member_target && ms_bind_of(o->facts, stmt->id, &root)) {
      const uint32_t len = (uint32_t)ms_names_span(o->program->names, stmt->u.assign.name).len;
      own_write_list_push(&o->writes, (OwnWrite){.root = root, .pos = stmt->pos, .end = stmt->pos.offset + len, .node = stmt->id,
                                                 .assign = true, .at = stmt->pos, .via_node = MS_NO_NODE});
    }
  }
}

static void borrow_expr(Own *o, const MsExpr *expr) {
  uint32_t binding = 0;
  if (expr->kind == MS_E_LAMBDA) o->outer = o->lambdas++ == 0 ? expr : o->outer;
  if (expr->kind == MS_E_MATCH) note_match_loans(o, expr);
  own_note_keeps(o, expr);
  if (expr->kind == MS_E_CALL) own_kept_closures(o, expr, &o->kept);
  const MsCall *fact = expr->kind == MS_E_CALL ? ms_facts_call(o->facts, expr->id) : NULL;
  if (fact != NULL && ms_own_is_name(expr->u.call.callee) && ms_bind_of(o->facts, expr->u.call.callee->id, &binding)) {
    note_closure_call(o, binding, expr->u.call.callee->pos, expr->id);
  }
  for (uint32_t at = 0; fact != NULL && at < expr->u.call.args.len; at++) {
    const MsExpr *v = expr->u.call.args.ptr[at].value, *mv = ms_own_unwrap_callable(v);
    if (ms_own_is_name(v) && ms_bind_of(o->facts, v->id, &binding)) note_closure_call(o, binding, v->pos, expr->id);
    else if (method_mutates_name(o, mv)) note_write(o, mv->u.member.left, false, false, expr->id);
  }
  for (uint32_t index = 0; fact != NULL && index < fact->arg_count; index++) {
    const MsCallArg *arg = &fact->args[index];
    bool is_recv = false;
    const MsExpr *value = ms_own_call_arg_expr(expr, arg, &is_recv);
    if (value == NULL) continue;
    if ((arg->flags & MS_PARAM_MOVE) != 0 && !is_recv && ms_own_is_name(value)) note_write(o, value, false, true, expr->id);
    if ((arg->flags & MS_PARAM_VAR) != 0 || (fact->callee.kind != MS_REF_TYPE && changes_c_memory(o, expr, value, is_recv))) {
      note_write(o, value, false, false, expr->id);
    }
  }
}

static void leave_lambda(Own *o) {
  if (o->lambdas > 0 && --o->lambdas == 0) o->outer = NULL;
}

static void extend_scope(Own *o, const MsExpr *expr) {
  if (o->scope != 0 && expr->end.offset > o->scopes.ptr[o->scope - 1].hi) o->scopes.ptr[o->scope - 1].hi = expr->end.offset;
}

static void on_stmt(void *ctx, const MsStmt *stmt) {
  Own *o = ctx;
  borrow_stmt(o, stmt);
  look_stmt(o, stmt);
}

static void on_expr(void *ctx, const MsExpr *expr) {
  Own *o = ctx;
  extend_scope(o, expr);
  borrow_expr(o, expr);
  look_expr(o, expr);
}

static bool enter_expr(void *ctx, const MsExpr *expr);
static bool enter_stmt(void *ctx, const MsStmt *stmt);

static MsVisitor visitor_of(Own *o) {
  return (MsVisitor){.ctx = o, .stmt = on_stmt, .expr = on_expr, .enter_stmt = enter_stmt, .enter_expr = enter_expr};
}

static bool enter_expr(void *ctx, const MsExpr *expr) {
  Own *o = ctx;
  const MsVisitor v = visitor_of(o);
  if (expr->kind == MS_E_LAMBDA) {
    const uint32_t saved = o->scope;
    (void)push_scope(o, saved, expr->pos.offset, expr->end.offset, false);
    bind_params(o, expr->u.lambda.params);
    ms_walk_block(&v, expr->u.lambda.body);
    pop_scope(o, saved);
    leave_lambda(o);
    return true;
  }
  if (expr->kind == MS_E_MATCH) {
    ms_walk_expr(&v, expr->u.match.scrutinee);
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      const MsArm *arm = expr->u.match.arms.ptr[i];
      const uint32_t saved = o->scope;
      (void)push_scope(o, saved, arm->pos.offset, arm->value != NULL ? arm->value->end.offset : 0, false);
      for (uint32_t at = 0; at < arm->bindings.len; at++) {
        bind_site(o, arm->bindings.ptr[at].id, arm->pos, arm->bindings.ptr[at].name, arm->bindings.ptr[at].id, false);
      }
      ms_walk_block(&v, arm->body);
      if (arm->value != NULL) ms_walk_expr(&v, arm->value);
      pop_scope(o, saved);
    }
    extend_scope(o, expr);
    return true;
  }
  return false;
}

static bool enter_stmt(void *ctx, const MsStmt *stmt) {
  Own *o = ctx;
  const MsVisitor v = visitor_of(o);
  if (stmt->kind == MS_S_BIND) {
    if (stmt->u.bind.value != NULL) ms_walk_expr(&v, stmt->u.bind.value);
    ms_walk_pattern(stmt->u.bind.pattern, on_pattern, o);
    return true;
  }
  if (stmt->kind == MS_S_IF) {
    ms_walk_expr(&v, stmt->u.branch.cond);
    const uint32_t saved = o->scope;
    (void)push_scope(o, saved, stmt->pos.offset, 0, false);
    ms_walk_pattern(stmt->u.branch.binding, on_pattern, o);
    ms_walk_block(&v, stmt->u.branch.body);
    pop_scope(o, saved);
    if (stmt->u.branch.else_body.len != 0) {
      const uint32_t outer = o->scope;
      (void)push_scope(o, outer, stmt->u.branch.else_body.ptr[0]->pos.offset, 0, false);
      ms_walk_block(&v, stmt->u.branch.else_body);
      pop_scope(o, outer);
    }
    return true;
  }
  if (stmt->kind == MS_S_WHILE || stmt->kind == MS_S_FOR) {
    ms_walk_expr(&v, stmt->kind == MS_S_WHILE ? stmt->u.loop.cond : stmt->u.each.iter);
    const uint32_t saved = o->scope;
    (void)push_scope(o, saved, stmt->pos.offset, 0, true);
    if (stmt->kind == MS_S_FOR) bind_site(o, stmt->id, stmt->pos, stmt->u.each.name, stmt->id, false);
    ms_walk_block(&v, stmt->kind == MS_S_WHILE ? stmt->u.loop.body : stmt->u.each.body);
    pop_scope(o, saved);
    return true;
  }
  return false;
}

/* ---- judging ---- */

static const char *write_verb(const OwnWrite *w) { return w->assign ? "reassign" : w->moved ? "move" : "change"; }

static void report_conflict(Own *o, const OwnLoan *loan, const OwnWrite *write, MsPos at) {
  if (write->end <= write->pos.offset || write->end > o->source.len) return;
  const MsSpan written = {o->source.ptr + write->pos.offset, write->end - write->pos.offset};
  if (loan->loop) {
    OWN_REPORT(o, OWN_TIER_BORROWS, at,
               "cannot %s `%S` while the loop at %u:%u iterates it; apply the change after the loop, or loop over indexes (`for i in 0..xs.length()`); a `.clone()` to loop over copies everything",
               write_verb(write), written, loan->at.line, loan->at.column);
    return;
  }
  const char *role = loan->captured ? "captures it (closure, at"
                     : loan->method_value ? "borrows it (method value, at"
                     : loan->mutable_ ? "borrows it (mutable borrow, at"
                                      : "borrows it (binding of a part of it, at";
  const char *tail = (loan->captured || loan->method_value) ? "" : "; end its initializer with `.clone()` only if it needs its own value";
  OWN_REPORT(o, OWN_TIER_BORROWS, at,
             "cannot %s `%S` while `%N` %s %u:%u); finish using `%N` before this, or reorder so the change comes after its last use%s",
             write_verb(write), written, loan->name, role, loan->at.line, loan->at.column, loan->name, tail);
}

static bool places_overlap(const Own *o, const MsExpr *a, const MsExpr *b) {
  MsOwnPlace pa, pb;
  return !ms_own_place_of(o->facts, o->program->names, a, false, &pa) ||
         !ms_own_place_of(o->facts, o->program->names, b, false, &pb) || ms_own_places_overlap(&pa, &pb);
}

/* A kept closure changes what it captures: the runtime runs it later, on its own. */
static void judge_kept_closures(Own *o) {
  for (size_t i = 0; i < o->writes.len; i++) {
    const OwnWrite *write = &o->writes.ptr[i];
    const MsExpr *root = ms_own_place_root(write->place, NULL);
    const bool res = root != NULL && ms_check_holds_resource(o->program, ms_facts_type(o->facts, root->id));
    for (size_t at = 0; write->lambda != NULL && at < o->kept.len; at++) {
      if (o->kept.ptr[at] == write->lambda && !res && write->end > write->pos.offset && write->end <= o->source.len) {
        const MsSpan span = {o->source.ptr + write->pos.offset, write->end - write->pos.offset};
        OWN_REPORT(o, OWN_TIER_BORROWS, write->at,
                   "this closure is kept by the runtime (a promise), so it only reads what it captures, but it changes `%S`; send changes through a pipe to one owner, or build the changed value inside the closure and return it",
                   span);
        break;
      }
    }
  }
}

static void judge_loans(Own *o, MsStmts body) {
  own_report_keeps(o);
  judge_kept_closures(o);
  OwnCandidateList candidates = {0};
  OwnLiveQueryList queries = {0};
  for (size_t at = 0; at < o->loans.len; at++) {
    const OwnLoan *loan = &o->loans.ptr[at];
    for (size_t i = 0; i < o->writes.len; i++) {
      const OwnWrite *write = &o->writes.ptr[i];
      if ((write->via_binding == loan->binding && write->via_node != MS_NO_NODE) ||
          (loan->alias && !write->moved) || (write->value_write && loan->parts != 0 && (loan->parts & 2u) == 0) ||
          write->root != loan->root ||
          (write->place != NULL && loan->place != NULL && !places_overlap(o, write->place, loan->place))) {
        continue;
      }
      const MsNode qn = write->via_node != MS_NO_NODE ? write->via_node : write->node;
      if (qn == MS_NO_NODE) continue;
      own_candidate_list_push(&candidates, (OwnCandidate){at, i});
      own_live_query_list_push(&queries, (MsLiveQuery){.at = qn, .binding = loan->binding});
    }
  }
  if (queries.len != 0 && body.len != 0) ms_live_compute_queries(o->facts, o->program->names, body, queries.ptr, queries.len);
  size_t reported = SIZE_MAX;
  for (size_t i = 0; i < candidates.len; i++) {
    if (!queries.ptr[i].live_after || candidates.ptr[i].loan_idx == reported) continue;
    const OwnLoan *loan = &o->loans.ptr[candidates.ptr[i].loan_idx];
    const OwnWrite *write = &o->writes.ptr[candidates.ptr[i].write_idx];
    report_conflict(o, loan, write, write->at);
    if (write->lambda != NULL) report_conflict(o, loan, write, write->lambda->pos);
    reported = candidates.ptr[i].loan_idx;
  }
  own_candidate_list_free(&candidates);
  own_live_query_list_free(&queries);
}

static bool outlives(const Own *o, const OwnStore *store, const OwnBind *source, const OwnBind *holder) {
  const OwnScope *source_scope = scope_info(o, source->scope);
  if (source_scope == NULL) return false;
  const uint32_t loop_id = source_scope->loop_scope;
  const OwnScope *loop_scope = loop_id != 0 ? scope_info(o, loop_id) : NULL;
  const bool holder_outside_loop = loop_scope != NULL && !scope_contains(o, loop_id, holder->scope);
  for (size_t at = 0; at < o->reads.len; at++) {
    const OwnRead *use = &o->reads.ptr[at];
    if (use->binding != store->holder || (use->offset >= store->start && use->offset < store->end)) continue;
    if (use->offset > source_scope->hi ||
        (holder_outside_loop && use->offset >= loop_scope->lo && use->offset <= loop_scope->hi &&
         store->start >= loop_scope->lo && store->start <= loop_scope->hi)) {
      return true;
    }
  }
  return false;
}

static void judge_stores(Own *o) {
  for (size_t at = 0; at < o->stores.len; at++) {
    const OwnStore *store = &o->stores.ptr[at];
    const OwnBind *source = bind_info(o, store->source);
    if (source == NULL || source->is_param || store->source == store->holder) continue;
    const OwnBind *holder = bind_info(o, store->holder);
    const bool drop_order = holder != NULL && holder->is_closeable && holder->scope == source->scope &&
                            holder->decl_index < source->decl_index;
    if (store->holder_param || (holder != NULL && outlives(o, store, source, holder))) {
      OWN_REPORT(o, OWN_TIER_STORES, store->at,
                 "this stores a value that looks at `%N` (bound at %u:%u) in a place that is used after `%N` ends; declare "
                 "the owner before the place that holds the view, or end the holder's use before the owner ends",
                 source->name, source->at.line, source->at.column, source->name);
    } else if (drop_order) {
      OWN_REPORT(o, OWN_TIER_STORES, store->at,
                 "this stores a value that looks at `%N` (bound at %u:%u) in a `Closeable` value declared earlier in the "
                 "same block, so `%N` would drop before `close()` runs; declare `%N` before the `Closeable` holder",
                 source->name, source->at.line, source->at.column, source->name, source->name);
    }
  }
}

static void body_done(Own *o, MsStmts body) {
  judge_loans(o, body);
  judge_stores(o);
  own_loan_list_clear(&o->loans); own_write_list_clear(&o->writes); ms_bind_id_list_clear(&o->view_vars);
  ms_expr_ptr_list_clear(&o->kept); own_keep_list_clear(&o->keeps); own_local_list_clear(&o->closures);
  own_scope_list_clear(&o->scopes); own_bind_list_clear(&o->binds);
  for (size_t i = 0; i < o->bound.len; i++) o->bind_at[o->bound.ptr[i]] = -1;
  o->bound.len = 0;
  own_link_list_clear(&o->links); own_link_list_clear(&o->aliases);
  own_read_list_clear(&o->reads); own_store_list_clear(&o->stores);
}

static void flow_callable(void *ctx, const MsOwnCallable *c) {
  Own *o = ctx;
  const MsVisitor v = visitor_of(o);
  o->ref_result = c->func != NULL && ms_own_result_is_borrowed(o->program, o->module, c->node);
  (void)push_scope(o, 0, c->method != NULL ? c->method->pos.offset : c->decl->pos.offset, 0, false);
  bind_params(o, c->params);
  for (uint32_t i = 0; i < c->params.len; i++) if (c->params.ptr[i]->def != NULL) ms_walk_expr(&v, c->params.ptr[i]->def);
  ms_walk_block(&v, c->body);
  o->scope = 0;
  o->ref_result = false;
  body_done(o, c->body);
}

/* Borrow conflicts and stored looks of one module, from one table per body. */
void ms_own_flow(MsCheckProgram *program, MsClassifier *classes, uint32_t m, MsCheckDiagList *borrow_tier,
                 MsCheckDiagList *store_tier) {
  if (program->diagnostics.len != 0 || program->modules.len <= program->user_modules) return;
  MsFacts *facts = &program->modules.ptr[m].facts;
  Own o = {.program = program, .classes = classes, .module = m, .facts = facts, .source = program->modules.ptr[m].source,
           .held = {borrow_tier, store_tier}, .bind_cap = facts->node_count};
  o.bind_at = ms_alloc(((size_t)facts->node_count + 1) * sizeof *o.bind_at);
  for (uint32_t n = 0; n <= facts->node_count; n++) o.bind_at[n] = -1;
  const MsModule *tree = program->modules.ptr[m].tree;
  const MsVisitor visitor = visitor_of(&o);
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, flow_callable, &o)) {
      ms_walk_decl(&visitor, tree->decls[i]);
      body_done(&o, (MsStmts){0});
    }
  }
  own_loan_list_free(&o.loans); own_write_list_free(&o.writes); ms_bind_id_list_free(&o.view_vars);
  ms_expr_ptr_list_free(&o.kept); own_keep_list_free(&o.keeps); own_local_list_free(&o.closures);
  own_leaf_list_free(&o.extra); own_leaf_list_free(&o.leaves);
  own_scope_list_free(&o.scopes); own_bind_list_free(&o.binds); ms_bind_id_list_free(&o.bound);
  own_read_list_free(&o.reads); own_link_list_free(&o.links); own_link_list_free(&o.aliases); own_store_list_free(&o.stores);
  ms_free(o.bind_at);
}
