/* compiler/own/borrows.c: borrow tracking and reporting (see own_internal.h). */
#include "compiler/own/own_internal.h"

#include "compiler/check/methods.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"

typedef struct Borrow {
  uint32_t binding;
  MsName name;
  MsPos at;
  uint32_t after;
  bool mutable_, alias, loop, captured, method_value;
  uint32_t root;
  const MsExpr *place;
  uint32_t parts;
} Borrow;

typedef struct Change {
  uint32_t root;
  MsPos pos, at;
  uint32_t end;
  MsNode node, via_node;
  bool moved, assign, value_write;
  const MsExpr *place, *lambda;
  uint32_t via_binding;
} Change;

typedef struct Source { uint32_t root; const MsExpr *place, *call; uint32_t parts; } Source;
typedef struct Keep { const MsExpr *kept; Source source; bool returned; } Keep;
typedef struct Local { uint32_t binding; const MsExpr *lambda; } Local;
typedef struct Candidate { size_t borrow_idx, change_idx; } Candidate;

MS_LIST_DEFINE(LambdaList, lambda_list, const MsExpr *)
MS_LIST_DEFINE(SourceList, source_list, Source)
MS_LIST_DEFINE(KeepList, keep_list, Keep)
MS_LIST_DEFINE(BorrowList, borrow_list, Borrow)
MS_LIST_DEFINE(ChangeList, change_list, Change)
MS_LIST_DEFINE(ViewVarList, view_var_list, uint32_t)
MS_LIST_DEFINE(LocalList, local_list, Local)
MS_LIST_DEFINE(CandidateList, candidate_list, Candidate)
MS_LIST_DEFINE(LiveQueryList, live_query_list, MsLiveQuery)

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

static bool is_value_ref(MsRefKind k) {
  return k == MS_REF_FUNCTION || k == MS_REF_METHOD || k == MS_REF_NATIVE || k == MS_REF_OPERATION || k == MS_REF_TYPE;
}

static bool origin_of_call(Borrows *pass, const MsExpr *call, Source *out);

static bool origin_of_arg(Borrows *pass, const MsExpr *arg, Source *out) {
  const MsExpr *at = arg;
  for (;;) {
    at = ms_own_place_root(at, NULL);
    if (at != NULL && at->kind == MS_E_PROBE) at = at->u.bin.left;
    else break;
  }
  if (at->kind == MS_E_NAME && ms_class_owns_memory(pass->facts, pass->classes, arg)) {
    out->place = arg;
    out->call = NULL;
    return ms_bind_of(pass->facts, at->id, &out->root);
  }
  if (arg->kind == MS_E_UNARY && arg->op == MS_U_TRY) return origin_of_arg(pass, arg->u.bin.left, out);
  if (arg->kind == MS_E_BINARY && arg->op == MS_B_OR &&
      ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, arg->u.bin.left->id), MS_BUILTIN_Nullable)) {
    return arg->u.bin.left->kind == MS_E_CALL && origin_of_arg(pass, arg->u.bin.left, out);
  }
  return arg->kind == MS_E_CALL && origin_of_call(pass, arg, out);
}

static uint32_t result_parts(const Borrows *pass, const MsCall *fact) {
  if (fact->callee.kind != MS_REF_METHOD && fact->callee.kind != MS_REF_NATIVE) return 0;
  const MsMethodEntry *e = ms_check_method_at(pass->program, fact->callee.decl.module, fact->callee.decl.node);
  if (e == NULL || e->source == NULL || e->source->receiver_args.len < 2) return 0;
  uint32_t mask = 0;
  for (uint32_t i = 0; i < e->source->receiver_args.len && i < 32; i++) {
    if (ms_own_writes_name(e->source->func.result, e->source->receiver_args.ptr[i]->name)) mask |= UINT32_C(1) << i;
  }
  return mask == (UINT32_C(1) << e->source->receiver_args.len) - 1 ? 0 : mask;
}

static bool origin_of_call(Borrows *pass, const MsExpr *call, Source *out) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  const MsTyTable *types = &pass->program->types;
  const bool fn_value = fact != NULL && !is_value_ref(fact->callee.kind) && fact->callee_ty != MS_TY_NONE &&
                        ms_ty_kind(types, fact->callee_ty) == MS_TY_FUNCTION && ms_ty_result_ref(types, fact->callee_ty);
  if (fact == NULL || (!is_value_ref(fact->callee.kind) && !fn_value) || !ms_class_owns_memory(pass->facts, pass->classes, call)) {
    return false;
  }
  const MsExpr *callee = call->u.call.callee;
  const bool receiver = callee->kind == MS_E_MEMBER && fact->callee.kind != MS_REF_FUNCTION && fact->callee.kind != MS_REF_TYPE && !fn_value;
  if (receiver && ms_own_takes_payload(pass->program, pass->facts, call) && callee->u.member.left->kind != MS_E_CALL) {
    return false;
  }
  bool found = false;
  const uint32_t first = receiver ? 0 : 1;
  for (uint32_t index = first; index <= call->u.call.args.len; index++) {
    const uint32_t position = receiver ? index : index - 1;
    const MsExpr *value = index == 0 ? callee->u.member.left : call->u.call.args.ptr[index - 1].value;
    Source origin = {0};
    if (!ms_own_call_borrows(pass->program, fact, position) || !origin_of_arg(pass, value, &origin)) continue;
    if (origin.call == NULL) {
      origin.call = call;
      origin.parts = receiver && index == 0 ? result_parts(pass, fact) : 0;
    }
    if (found) source_list_push(&pass->extra, origin);
    else { *out = origin; found = true; }
  }
  return found;
}

static void push_borrow(Borrows *pass, Borrow borrow, bool through_look) {
  const size_t count = pass->borrows.len;
  bool derived_any = false;
  for (size_t index = 0; index < count; index++) {
    const Borrow parent = pass->borrows.ptr[index];
    if (parent.binding == borrow.root && parent.root != borrow.binding) {
      Borrow derived = borrow;
      derived.root = parent.root;
      derived.place = parent.place;
      derived.parts = parent.parts;
      derived.alias = false;
      borrow_list_push(&pass->borrows, derived);
      derived_any = true;
    }
  }
  if (!through_look || !derived_any) borrow_list_push(&pass->borrows, borrow);
}

static bool answers_look_part(const Borrows *pass, const MsExpr *call) {
  const MsCall *fact = call != NULL ? ms_facts_call(pass->facts, call->id) : NULL;
  if (fact == NULL || fact->callee.kind != MS_REF_METHOD || call->u.call.callee->kind != MS_E_MEMBER) return false;
  const MsMethodEntry *entry = ms_check_method_at(pass->program, fact->callee.decl.module, fact->callee.decl.node);
  return entry != NULL && !entry->source->holding && ms_own_look_record(pass->program, entry->receiver) &&
         ms_own_result_is_borrowed(pass->program, fact->callee.decl.module, fact->callee.decl.node);
}

static void kept_closures(const Borrows *pass, const MsExpr *call, LambdaList *out) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || (fact->callee.kind != MS_REF_FUNCTION && fact->callee.kind != MS_REF_METHOD)) return;
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *value = call->u.call.args.ptr[i].value;
    uint32_t at = 0;
    if (value->kind == MS_E_LAMBDA && ms_facts_use(pass->facts, value->id) == MS_USE_BORROW &&
        ms_own_call_arg_for(fact, value, &at) != NULL && ms_own_call_takes(pass->program, fact, at)) {
      lambda_list_push(out, value);
    }
  }
}

typedef struct Captured {
  Borrows *pass;
  MsBindIdList captures, done;
  const MsStmt *stmt;
  uint32_t binding, after;
  MsPos at;
  bool local;
} Captured;

static void tie_capture(void *ctx, const MsExpr *expr) {
  Captured *scan = ctx;
  uint32_t decl = 0, root = 0;
  if (expr->kind != MS_E_NAME || !ms_bind_of(scan->pass->facts, expr->id, &decl) ||
      !ms_bind_id_list_contains(&scan->captures, decl) || ms_bind_id_list_contains(&scan->done, decl) ||
      !ms_bind_of(scan->pass->facts, expr->id, &root) ||
      (!scan->local && (!ms_class_owns_memory(scan->pass->facts, scan->pass->classes, expr) ||
                        ms_check_holds_resource(scan->pass->program, ms_facts_type(scan->pass->facts, expr->id))))) {
    return;
  }
  ms_bind_id_list_push(&scan->done, decl);
  push_borrow(scan->pass, (Borrow){.binding = scan->binding, .name = scan->stmt->u.bind.pattern->u.name, .at = scan->at,
                                   .after = scan->after, .root = root, .place = expr, .captured = true}, false);
}

static void note_kept_captures(Borrows *pass, const MsStmt *stmt) {
  const MsExpr *value = stmt->u.bind.value;
  const MsPattern *pattern = stmt->u.bind.pattern;
  uint32_t binding = 0;
  while (value != NULL && value->kind == MS_E_UNARY && value->op == MS_U_TRY) value = value->u.bin.left;
  const MsExpr *mv = ms_own_unwrap_callable(value);
  if (mv != NULL && pattern != NULL && pattern->kind == MS_P_NAME && ms_bind_of(pass->facts, pattern->id, &binding) &&
      ms_own_method_mutates(pass->program, pass->facts, mv, true)) {
    local_list_push(&pass->closures, (Local){.binding = binding, .lambda = mv});
    uint32_t root = 0;
    if (mv->u.member.left->kind == MS_E_NAME && ms_bind_of(pass->facts, mv->u.member.left->id, &root)) {
      change_list_push(&pass->changes, (Change){.root = root, .pos = mv->u.member.left->pos,
                                                .end = mv->u.member.left->end.offset, .node = mv->id, .at = mv->pos,
                                                .lambda = mv, .via_node = MS_NO_NODE});
    }
    return;
  }
  if (value == NULL || (value->kind != MS_E_CALL && value->kind != MS_E_LAMBDA) || pattern == NULL ||
      pattern->kind != MS_P_NAME || !ms_bind_of(pass->facts, pattern->id, &binding)) {
    return;
  }
  LambdaList closures = {0};
  const bool local = value->kind == MS_E_LAMBDA && ms_facts_use(pass->facts, value->id) == MS_USE_BORROW;
  if (local) {
    local_list_push(&pass->closures, (Local){.binding = binding, .lambda = value});
    lambda_list_push(&closures, value);
  } else {
    kept_closures(pass, value, &closures);
  }
  for (size_t i = 0; i < closures.len; i++) {
    Captured scan = {.pass = pass, .captures = ms_bind_captures(pass->facts, closures.ptr[i]), .stmt = stmt,
                     .binding = binding, .at = pattern->pos, .after = stmt->u.bind.value->end.offset, .local = local};
    ms_walk_expr(&(MsVisitor){.ctx = &scan, .expr = tie_capture}, closures.ptr[i]);
    ms_bind_id_list_free(&scan.captures);
    ms_bind_id_list_free(&scan.done);
  }
  lambda_list_free(&closures);
}

static void note_keep(Borrows *pass, const MsExpr *kept);

static bool declares_view(const Borrows *pass, const MsExpr *value) {
  const MsCall *called = value != NULL && value->kind == MS_E_CALL ? ms_facts_call(pass->facts, value->id) : NULL;
  if (called != NULL && called->callee_ty != MS_TY_NONE &&
      ms_ty_kind(&pass->program->types, called->callee_ty) == MS_TY_FUNCTION &&
      ms_ty_result_ref(&pass->program->types, called->callee_ty)) {
    return true;
  }
  const MsFunc *declared = called != NULL ? ms_own_find_func(pass->program, &called->callee) : NULL;
  const MsSpan result_name = declared != NULL && declared->result != NULL ? ms_names_span(pass->program->names, declared->result->name)
                                                                          : ms_span_of_text("");
  return declared != NULL && declared->result != NULL &&
         (declared->result->is_ref ||
          ((ms_span_is_text(result_name, "Result") || ms_span_is_text(result_name, "Nullable")) &&
           ms_own_written_ok_is_ref(pass->program, declared->result)));
}

static bool declared_view_call(Borrows *pass, const MsExpr *value, bool written_only) {
  if (value != NULL && ((value->kind == MS_E_UNARY && value->op == MS_U_TRY) ||
                        (value->kind == MS_E_BINARY && value->op == MS_B_OR))) {
    return declared_view_call(pass, value->u.bin.left, written_only);
  }
  const MsCall *called = value != NULL && value->kind == MS_E_CALL ? ms_facts_call(pass->facts, value->id) : NULL;
  if (called == NULL) return false;
  if (declares_view(pass, value)) return true;
  if (called->callee.kind != MS_REF_FUNCTION && value->u.call.callee->kind == MS_E_MEMBER &&
      is_value_ref(called->callee.kind) && ms_own_call_borrows(pass->program, called, 0) &&
      declared_view_call(pass, value->u.call.callee->u.member.left, written_only)) {
    return true;
  }
  return !written_only && (called->callee.kind == MS_REF_FUNCTION || called->callee.kind == MS_REF_METHOD) &&
         ms_own_result_is_borrowed(pass->program, called->callee.decl.module, called->callee.decl.node);
}

static bool holds_view(const Borrows *pass, uint32_t binding) {
  for (size_t i = 0; i < pass->view_vars.len; i++) if (pass->view_vars.ptr[i] == binding) return true;
  return false;
}

static void push_source_borrows(Borrows *pass, Borrow borrow, const Source *source) {
  push_borrow(pass, borrow, answers_look_part(pass, source->call));
  for (size_t i = 0; i < pass->extra.len; i++) {
    borrow.root = pass->extra.ptr[i].root;
    borrow.place = pass->extra.ptr[i].place;
    borrow.parts = pass->extra.ptr[i].parts;
    push_borrow(pass, borrow, answers_look_part(pass, pass->extra.ptr[i].call));
  }
}

static void push_pattern_borrows(Borrows *pass, const MsPattern *pattern, const Source *source, uint32_t after,
                                 bool is_mutable, bool alias) {
  uint32_t binding = 0;
  if (pattern->kind == MS_P_NAME && ms_bind_of(pass->facts, pattern->id, &binding)) {
    push_source_borrows(pass, (Borrow){.binding = binding, .name = pattern->u.name, .at = pattern->pos,
                                       .after = after, .mutable_ = is_mutable, .alias = alias,
                                       .root = source->root, .place = source->place, .parts = source->parts}, source);
    return;
  }
  for (uint32_t at = 0; !is_mutable && pattern->kind == MS_P_LIST && at < pattern->u.list.len; at++) {
    push_pattern_borrows(pass, pattern->u.list.ptr[at], source, after, false, false);
  }
  for (uint32_t at = 0; !is_mutable && pattern->kind == MS_P_TYPE && at < pattern->u.fields.len; at++) {
    push_pattern_borrows(pass, pattern->u.fields.ptr[at].pattern, source, after, false, alias);
  }
}

static void note_bind(Borrows *pass, const MsStmt *stmt) {
  const MsPattern *pattern = stmt->u.bind.pattern;
  const MsExpr *value = stmt->u.bind.value;
  Source source = {0};
  uint32_t binding = 0;
  source_list_clear(&pass->extra);
  const MsExpr *mv = ms_own_unwrap_callable(value);
  if (pattern != NULL && pattern->kind == MS_P_NAME && ms_own_is_method_value(pass->facts, mv) &&
      ms_bind_of(pass->facts, pattern->id, &binding) && origin_of_arg(pass, mv->u.member.left, &source)) {
    push_borrow(pass, (Borrow){.binding = binding, .name = pattern->u.name, .at = value->pos, .after = value->end.offset,
                               .method_value = true, .root = source.root, .place = source.place}, false);
    return;
  }
  if (pattern == NULL || value == NULL || !origin_of_arg(pass, value, &source)) return;
  if (pattern->kind == MS_P_NAME && ms_bind_of(pass->facts, pattern->id, &binding)) {
    if (stmt->u.bind.is_mutable && declared_view_call(pass, value, true) && !declares_view(pass, value)) {
      note_keep(pass, value);
    } else if (stmt->u.bind.is_mutable && declared_view_call(pass, value, false)) {
      view_var_list_push(&pass->view_vars, binding);
    }
    if (value->kind == MS_E_MEMBER && (ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, value->id)) ||
                                       ms_facts_use(pass->facts, value->id) == MS_USE_MOVE)) {
      return;
    }
  }
  push_pattern_borrows(pass, pattern, &source, value->end.offset, stmt->u.bind.is_mutable,
                       value->kind == MS_E_NAME && ms_facts_use(pass->facts, value->id) == MS_USE_MOVE);
}

static void note_closure_call(Borrows *pass, uint32_t binding, MsPos at, MsNode call_node) {
  for (size_t i = 0; i < pass->closures.len; i++) {
    if (pass->closures.ptr[i].binding != binding) continue;
    const size_t count = pass->changes.len;
    for (size_t c = 0; c < count; c++) {
      Change derived = pass->changes.ptr[c];
      if (derived.lambda != pass->closures.ptr[i].lambda) continue;
      derived.lambda = pass->outer;
      derived.via_binding = binding;
      derived.via_node = call_node;
      derived.at = at;
      change_list_push(&pass->changes, derived);
    }
  }
}

static const MsExpr *captured_by_open_closure(const Borrows *pass, const MsExpr *name) {
  uint32_t binding = 0;
  if (pass->outer == NULL || !ms_bind_of(pass->facts, name->id, &binding)) return NULL;
  MsBindIdList captures = ms_bind_captures(pass->facts, pass->outer);
  const bool captured = ms_bind_id_list_contains(&captures, binding);
  ms_bind_id_list_free(&captures);
  return captured ? pass->outer : NULL;
}

static void note_change(Borrows *pass, const MsExpr *place, bool assign, bool moved, MsNode change_node) {
  if (place == NULL) return;
  const MsExpr *at = place, *map_value = NULL;
  for (;;) {
    MsExpr *left = NULL, *index = NULL;
    if (at->kind == MS_E_MEMBER) { at = at->u.member.left; map_value = NULL; }
    else if (ms_expr_index(at, &left, &index)) { at = left; map_value = left; }
    else break;
  }
  const bool value_write = !assign && !moved && map_value != NULL &&
                           ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, map_value->id), MS_BUILTIN_Map);
  uint32_t root = 0;
  if (at->kind == MS_E_NAME && ms_bind_of(pass->facts, at->id, &root)) {
    const bool stored_field = assign && place->kind == MS_E_MEMBER;
    change_list_push(&pass->changes, (Change){.root = root, .pos = ms_expr_start(place), .end = place->end.offset,
                                              .node = change_node, .moved = moved, .assign = assign && !stored_field,
                                              .at = stored_field ? place->pos : ms_expr_start(place), .place = place,
                                              .lambda = captured_by_open_closure(pass, at), .via_node = MS_NO_NODE,
                                              .value_write = value_write});
  }
}

static const MsExpr *kept_call(const MsExpr *expr) {
  while (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY) expr = expr->u.bin.left;
  return expr->kind == MS_E_CALL ? expr : NULL;
}

static bool rooted_at_self(const Borrows *pass, const MsExpr *place) {
  while (place != NULL && place->kind == MS_E_MEMBER) place = place->u.member.left;
  return place != NULL && place->kind == MS_E_NAME &&
         ms_span_is_text(ms_names_span(pass->program->names, place->u.sym), "self");
}

static bool borrows_temporary(Borrows *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  const MsExpr *callee = call->u.call.callee;
  if (fact == NULL || !is_value_ref(fact->callee.kind) || callee->kind != MS_E_MEMBER ||
      !ms_own_call_borrows(pass->program, fact, 0) || ms_own_takes_payload(pass->program, pass->facts, call)) {
    return false;
  }
  const MsExpr *receiver = kept_call(callee->u.member.left);
  const MsCall *made = receiver != NULL ? ms_facts_call(pass->facts, receiver->id) : NULL;
  Source ignored = {0};
  return made != NULL && is_value_ref(made->callee.kind) && ms_class_owns_memory(pass->facts, pass->classes, receiver) &&
         !origin_of_call(pass, receiver, &ignored);
}

static void note_keep(Borrows *pass, const MsExpr *kept) {
  if (kept == NULL) return;
  if (ms_own_is_optional_or(pass->program, pass->facts, kept)) {
    note_keep(pass, kept->u.bin.left);
    note_keep(pass, kept->u.bin.right);
    return;
  }
  if (kept->kind == MS_E_MATCH) {
    for (uint32_t arm = 0; arm < kept->u.match.arms.len; arm++) note_keep(pass, kept->u.match.arms.ptr[arm]->value);
    return;
  }
  if (!ms_class_owns_memory(pass->facts, pass->classes, kept) ||
      ms_own_look_record(pass->program, ms_facts_type(pass->facts, kept->id))) {
    return;
  }
  const MsExpr *call = kept_call(kept);
  Keep keep = {.kept = call};
  if (call != NULL && origin_of_arg(pass, call, &keep.source) && !rooted_at_self(pass, keep.source.place)) {
    keep_list_push(&pass->keeps, keep);
  } else if (call != NULL && ms_own_declared_ref_result(pass->program, &ms_facts_call(pass->facts, call->id)->callee) &&
             borrows_temporary(pass, call)) {
    ms_own_reportf(pass->program, pass->module, call->pos,
                   "`%E` borrows a temporary value that is gone when this statement ends; bind the owner to a name first and borrow from that name, or build the value you keep directly",
                   call);
  }
}

static void note_call_keeps(Borrows *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  const MsExpr *callee = call->u.call.callee;
  const bool constructor = ms_bind_is_constructor(pass->facts, call);
  if (pass->ref_result && fact != NULL && fact->callee.kind == MS_REF_CASE) return;
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *value = call->u.call.args.ptr[i].value;
    uint32_t at = 0;
    const MsCallArg *arg = fact != NULL ? ms_own_call_arg_for(fact, value, &at) : NULL;
    const bool skip = constructor && arg != NULL &&
                      (ms_own_look_field(pass->program, fact, at) || ms_own_look_carrier(pass->program, fact, at));
    if (!skip && (constructor || (arg != NULL && (arg->flags & MS_PARAM_MOVE) != 0))) note_keep(pass, value);
  }
  if (fact != NULL && fact->arg_count != 0 && callee->kind == MS_E_MEMBER && fact->args[0].source == MS_ARG_WRITTEN &&
      fact->args[0].node.node == callee->u.member.left->id &&
      ((fact->args[0].flags & MS_PARAM_MOVE) != 0 || ms_own_consuming_method(pass->program, &fact->callee)) &&
      !ms_own_result_is_borrowed(pass->program, fact->callee.decl.module, fact->callee.decl.node)) {
    note_keep(pass, callee->u.member.left);
  }
}

static bool match_names_places(const Borrows *pass, const MsExpr *expr) {
  bool yields = false;
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    if (arm->value == NULL) {
      if (arm->body.len == 0 || arm->body.ptr[arm->body.len - 1]->kind != MS_S_RETURN) return false;
      continue;
    }
    const MsExprKind k = (MsExprKind)arm->value->kind;
    const bool lit = k == MS_E_TEXT && (arm->value->u.text.len == 0 || (arm->value->u.text.len == 1 && arm->value->u.text.ptr[0].expr == NULL));
    if (arm->body.len != 0 || (k != MS_E_NAME && k != MS_E_MEMBER && !lit) || ms_facts_use(pass->facts, arm->value->id) == MS_USE_MOVE) {
      return false;
    }
    yields = true;
  }
  return yields;
}

static void note_keeps(Borrows *pass, const MsExpr *expr) {
  if (expr->kind == MS_E_CALL) note_call_keeps(pass, expr);
  else if (expr->kind == MS_E_LIST) {
    for (uint32_t i = 0; i < expr->u.list.len; i++) note_keep(pass, expr->u.list.ptr[i]);
  } else if (expr->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < expr->u.map.len; i++) { note_keep(pass, expr->u.map.ptr[i].key); note_keep(pass, expr->u.map.ptr[i].value); }
  } else if (expr->kind == MS_E_MATCH && ms_facts_type(pass->facts, expr->id) != MS_TY_NONE && !match_names_places(pass, expr)) {
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      if (expr->u.match.arms.ptr[i]->value != NULL) note_keep(pass, expr->u.match.arms.ptr[i]->value);
    }
  }
}

static bool returned_view(const Borrows *pass, const MsExpr *value, MsName *local) {
  const MsExpr *callee = value->kind == MS_E_CALL ? value->u.call.callee : NULL;
  const MsCall *fact = callee != NULL ? ms_facts_call(pass->facts, value->id) : NULL;
  if (fact == NULL || callee->kind != MS_E_MEMBER || fact->callee.kind == MS_REF_METHOD || fact->callee.kind == MS_REF_FUNCTION) {
    return false;
  }
  const MsTyTable *types = &pass->program->types;
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  if (!ms_own_declared_ref_result(pass->program, &fact->callee) || ty == MS_TY_NONE ||
      (!ms_ty_is(types, ty, MS_BUILTIN_Bytes) && !ms_ty_is(types, ty, MS_BUILTIN_String))) {
    return false;
  }
  const MsExpr *root = callee->u.member.left;
  uint32_t binding = 0;
  while (root->kind == MS_E_MEMBER) root = root->u.member.left;
  if (root->kind != MS_E_NAME || !ms_bind_of(pass->facts, root->id, &binding)) return false;
  *local = root->u.sym;
  return true;
}

static bool describe_returned(Borrows *pass, const MsExpr *value, MsStrBuild *text) {
  MsName local = 0;
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  const MsNativeGet get = ty == MS_TY_NONE ? MS_NATIVE_GET_NONE : ms_own_native_get(pass->program, pass->facts, value);
  if (!pass->ref_result && returned_view(pass, value, &local)) {
    const MsSpan name = ms_names_span(pass->program->names, local);
    ms_own_appendf(pass->program, text,
                   "cannot return a view of `%S`: a returned `%s` is owned and a view only borrows `%S`; return the owner itself (`move` it at its last use), build the result directly, or return the view with a `hold` parameter and `&` result so the caller borrows it too",
                   name, ms_ty_is(&pass->program->types, ty, MS_BUILTIN_Bytes) ? "Bytes" : "String", name);
    return true;
  }
  if (!pass->ref_result && value->kind == MS_E_CALL && value->u.call.callee->kind == MS_E_MEMBER &&
      (ms_ty_is(&pass->program->types, ty, MS_BUILTIN_Bytes) || ms_ty_is(&pass->program->types, ty, MS_BUILTIN_String)) &&
      ms_own_declared_ref_result(pass->program, &ms_facts_call(pass->facts, value->id)->callee) && borrows_temporary(pass, value)) {
    ms_own_appendf(pass->program, text,
                   "`%E` borrows a temporary value that is gone when this function returns; return the owner itself or build the result directly, or declare the result `&` with a `hold` parameter so the caller keeps the owner",
                   value);
    return true;
  }
  const bool ref_read = value->kind == MS_E_CALL && value->u.call.callee->kind == MS_E_MEMBER &&
                        ms_facts_call(pass->facts, value->id) != NULL &&
                        ms_own_declared_ref_result(pass->program, &ms_facts_call(pass->facts, value->id)->callee);
  const MsExpr *receiver = get == MS_NATIVE_GET_NONE && !ref_read ? NULL : value->u.call.callee->u.member.left;
  if ((get == MS_NATIVE_GET_LIST || get == MS_NATIVE_GET_MAP || ref_read) && ms_check_holds_resource(pass->program, ty)) {
    ms_own_appendf(pass->program, text,
                   "`%E` reads an element that `%E` keeps, and this position would close it a second time; use it in place",
                   value, receiver);
    return true;
  }
  const bool nullable_or = value->kind == MS_E_BINARY && value->op == MS_B_OR &&
                           ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, value->u.bin.left->id), MS_BUILTIN_Nullable);
  if (nullable_or) receiver = value->u.bin.left;
  if ((get == MS_NATIVE_GET_PAYLOAD || nullable_or) && receiver->kind == MS_E_MEMBER &&
      ms_class_of(pass->classes, ty) != MS_CLASS_COPY && !ms_check_property(pass->program, ty, MS_PROPERTY_CLONABLE)) {
    ms_own_appendf(pass->program, text,
                   "cannot move `%E%s` out: it is read in place from `%E`, which keeps it; it has one owner and no `clone`, so use it in place or move `%E` itself",
                   nullable_or ? receiver : value, nullable_or ? " or .." : "", receiver, receiver);
    return true;
  }
  return false;
}

static bool lends_collection(const Borrows *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  const MsExpr *callee = call->u.call.callee;
  if (fact == NULL || callee->kind != MS_E_MEMBER || fact->callee.kind == MS_REF_METHOD || fact->callee.kind == MS_REF_FUNCTION) {
    return false;
  }
  const MsSpan name = ms_names_span(pass->program->names, callee->u.member.name);
  return ms_span_is_text(name, "keys") || ms_span_is_text(name, "values") || ms_span_is_text(name, "slice") ||
         ms_span_is_text(name, "split") || ms_span_is_text(name, "lines") || ms_span_is_text(name, "chars");
}

static void note_return(Borrows *pass, const MsStmt *stmt) {
  if (stmt->u.expr == NULL) return;
  if (pass->lambdas != 0) {
    MsName local = 0;
    const bool written_ref =
        pass->outer != NULL &&
        ((pass->outer->u.lambda.result != NULL && pass->outer->u.lambda.result->is_ref) ||
         ms_ty_result_ref(&pass->program->types, ms_facts_type(pass->facts, pass->outer->id)));
    if (!written_ref && returned_view(pass, stmt->u.expr, &local)) {
      keep_list_push(&pass->keeps, (Keep){.kept = stmt->u.expr, .returned = true});
    }
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  if (describe_returned(pass, stmt->u.expr, &text)) {
    keep_list_push(&pass->keeps, (Keep){.kept = stmt->u.expr, .returned = true});
  } else {
    const MsExpr *call = kept_call(stmt->u.expr);
    if (call != NULL && lends_collection(pass, call)) note_keep(pass, stmt->u.expr);
  }
  ms_strbuild_free(&text);
}

static void note_loop(Borrows *pass, const MsStmt *stmt) {
  const MsExpr *iter = stmt->u.each.iter;
  uint32_t loop_binding = 0;
  Source source = {0};
  source_list_clear(&pass->extra);
  if (stmt->u.each.body.len == 0 || !ms_bind_of(pass->facts, stmt->id, &loop_binding) || !origin_of_arg(pass, iter, &source)) {
    return;
  }
  push_source_borrows(pass, (Borrow){.binding = loop_binding, .name = stmt->u.each.name, .at = stmt->pos,
                                     .after = iter->end.offset, .root = source.root, .place = source.place,
                                     .parts = source.parts, .loop = true}, &source);
}

static void note_part_of_closing_temporary(Borrows *pass, const MsStmt *stmt) {
  const MsExpr *call = stmt->u.bind.value != NULL ? kept_call(stmt->u.bind.value) : NULL;
  const MsCall *fact = call != NULL ? ms_facts_call(pass->facts, call->id) : NULL;
  const MsExpr *callee = call != NULL ? call->u.call.callee : NULL;
  if (fact == NULL || callee->kind != MS_E_MEMBER || !ms_own_declared_ref_result(pass->program, &fact->callee) ||
      !borrows_temporary(pass, call)) {
    return;
  }
  const MsTy part = ms_facts_type(pass->facts, call->id), owner = ms_facts_type(pass->facts, callee->u.member.left->id);
  const MsName close = ms_names_intern(pass->program->names, ms_span_of_text("close"));
  if (part == MS_TY_NONE || owner == MS_TY_NONE || part == owner || ms_own_close_method(pass->program, owner, close) == NULL ||
      !ms_check_holds_resource(pass->program, part) || ms_check_property(pass->program, part, MS_PROPERTY_CLONABLE)) {
    return;
  }
  ms_own_reportf(pass->program, pass->module, call->pos,
                 "`%E` borrows a part of a temporary that closes when this statement ends; bind the owner first and borrow from it",
                 call);
}

static void note_if_bind(Borrows *pass, const MsStmt *stmt) {
  const MsExpr *cond = stmt->u.branch.cond;
  if (cond == NULL) return;
  Source source = {0};
  source_list_clear(&pass->extra);
  MsExpr *probe = NULL, *probe_key = NULL;
  const bool mut_probe = stmt->u.branch.is_mutable && ms_own_probe_parts(pass->program, pass->facts, stmt, &probe, &probe_key);
  if (!origin_of_arg(pass, cond, &source) && (!mut_probe || !origin_of_arg(pass, probe, &source))) return;
  push_pattern_borrows(pass, stmt->u.branch.binding, &source, cond->end.offset, stmt->u.branch.is_mutable,
                       cond->kind == MS_E_NAME && ms_facts_use(pass->facts, cond->id) == MS_USE_MOVE);
}

static void note_match_borrows(Borrows *pass, const MsExpr *expr) {
  Source source = {0};
  source_list_clear(&pass->extra);
  if (expr->u.match.scrutinee == NULL || !origin_of_arg(pass, expr->u.match.scrutinee, &source)) return;
  const bool alias = expr->u.match.scrutinee->kind == MS_E_NAME &&
                     ms_facts_use(pass->facts, expr->u.match.scrutinee->id) == MS_USE_MOVE;
  for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) {
    const MsArm *one = expr->u.match.arms.ptr[arm];
    const MsRef *bound = ms_facts_ref(pass->facts, one->id);
    for (uint32_t at = 0; bound != NULL && (bound->kind == MS_REF_CASE || bound->kind == MS_REF_TYPE) && at < one->bindings.len; at++) {
      push_source_borrows(pass, (Borrow){.binding = one->bindings.ptr[at].id, .name = one->bindings.ptr[at].name,
                                         .at = one->bindings.ptr[at].pos, .after = one->pos.offset, .alias = alias,
                                         .root = source.root, .place = source.place, .parts = source.parts}, &source);
    }
  }
}

static void visit_stmt(void *ctx, const MsStmt *stmt) {
  Borrows *pass = ctx;
  if (stmt->kind == MS_S_FOR) note_loop(pass, stmt);
  if (stmt->kind == MS_S_RETURN) note_return(pass, stmt);
  if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    if (stmt->u.branch.is_mutable) {
      const MsExpr *cond = stmt->u.branch.cond;
      const MsExpr *root = ms_own_place_root(cond, NULL);
      const MsRef *ref = root->kind == MS_E_NAME ? ms_facts_ref(pass->facts, root->id) : NULL;
      if (cond->kind != MS_E_PROBE && cond->kind != MS_E_NAME && ref != NULL &&
          (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM)) {
        ms_own_note_if_var(pass->program, pass->module, stmt->u.branch.binding->pos, cond);
      }
    }
    note_if_bind(pass, stmt);
  }
  if (stmt->kind == MS_S_BIND) {
    note_kept_captures(pass, stmt);
    note_bind(pass, stmt);
    note_part_of_closing_temporary(pass, stmt);
  } else if (stmt->kind == MS_S_ASSIGN) {
    note_change(pass, stmt->u.assign.target, true, false, stmt->id);
    uint32_t root = 0;
    if (!stmt->u.assign.has_compound && declared_view_call(pass, stmt->u.assign.value, false) &&
        (stmt->u.assign.member_target || (ms_bind_of(pass->facts, stmt->id, &root) && !holds_view(pass, root)))) {
      note_keep(pass, stmt->u.assign.value);
    }
    if (!stmt->u.assign.member_target && ms_bind_of(pass->facts, stmt->id, &root)) {
      const uint32_t length = (uint32_t)ms_names_span(pass->program->names, stmt->u.assign.name).len;
      change_list_push(&pass->changes, (Change){.root = root, .pos = stmt->pos, .end = stmt->pos.offset + length,
                                                .node = stmt->id, .assign = true, .at = stmt->pos, .via_node = MS_NO_NODE});
    }
  }
}

static void leave_expr(void *ctx, const MsExpr *expr) {
  Borrows *pass = ctx;
  if (expr->kind == MS_E_LAMBDA && pass->lambdas > 0 && --pass->lambdas == 0) pass->outer = NULL;
}

static void visit_expr(void *ctx, const MsExpr *expr) {
  Borrows *pass = ctx;
  uint32_t binding = 0;
  if (expr->kind == MS_E_LAMBDA) pass->outer = pass->lambdas++ == 0 ? expr : pass->outer;
  if (expr->kind == MS_E_MATCH) note_match_borrows(pass, expr);
  note_keeps(pass, expr);
  if (expr->kind == MS_E_CALL) kept_closures(pass, expr, &pass->kept);
  const MsCall *fact = expr->kind == MS_E_CALL ? ms_facts_call(pass->facts, expr->id) : NULL;
  if (fact != NULL && expr->u.call.callee->kind == MS_E_NAME &&
      ms_bind_of(pass->facts, expr->u.call.callee->id, &binding)) {
    note_closure_call(pass, binding, expr->u.call.callee->pos, expr->id);
  }
  for (uint32_t at = 0; fact != NULL && at < expr->u.call.args.len; at++) {
    const MsExpr *v = expr->u.call.args.ptr[at].value, *mv = ms_own_unwrap_callable(v);
    if (v->kind == MS_E_NAME && ms_bind_of(pass->facts, v->id, &binding)) note_closure_call(pass, binding, v->pos, expr->id);
    else if (ms_own_method_mutates(pass->program, pass->facts, mv, true)) note_change(pass, mv->u.member.left, false, false, expr->id);
  }
  for (uint32_t index = 0; fact != NULL && index < fact->arg_count; index++) {
    const MsCallArg *arg = &fact->args[index];
    bool is_recv = false;
    const MsExpr *value = ms_own_call_arg_expr(expr, arg, &is_recv);
    if (value == NULL) continue;
    if ((arg->flags & MS_PARAM_MOVE) != 0 && !is_recv && value->kind == MS_E_NAME) note_change(pass, value, false, true, expr->id);
    if ((arg->flags & MS_PARAM_VAR) != 0) note_change(pass, value, false, false, expr->id);
  }
}

static MsName call_name(const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  return callee->kind == MS_E_MEMBER ? callee->u.member.name : callee->u.sym;
}

static void report_keep(Borrows *pass, const Keep *keep) {
  if (keep->returned) {
    MsStrBuild text = ms_strbuild_new();
    if (describe_returned(pass, keep->kept, &text)) ms_check_report(pass->program, pass->module, keep->kept->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    else ms_strbuild_free(&text);
    return;
  }
  if (!lends_collection(pass, keep->source.call) && ms_own_native_get(pass->program, pass->facts, keep->kept) != MS_NATIVE_GET_NONE) {
    ms_own_reportf(pass->program, pass->module, keep->kept->pos,
                   "`%E` reads an element that `%E` keeps, and this position would own it too; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort",
                   keep->kept, keep->kept->u.call.callee->u.member.left);
    return;
  }
  const MsExpr *base = keep->source.call;
  const MsCall *fact = ms_facts_call(pass->facts, base->id);
  const bool native = fact != NULL && fact->callee.kind != MS_REF_METHOD && fact->callee.kind != MS_REF_FUNCTION;
  ms_own_reportf(pass->program, pass->module, keep->kept->pos,
                 native ? "`%N` borrows `%S`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort"
                        : "`%N` returns a reference into `%S`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort",
                 native ? call_name(base) : call_name(keep->kept), ms_own_place_text(pass->source, keep->source.place));
}

static void report(Borrows *pass, const Borrow *borrow, const Change *change, MsPos at) {
  const MsPos start = change->pos;
  if (change->end <= start.offset || change->end > pass->source.len) return;
  const char *verb = change->assign ? "reassign" : change->moved ? "move" : "change";
  const MsSpan written = {pass->source.ptr + start.offset, change->end - start.offset};
  if (borrow->loop) {
    ms_own_reportf(pass->program, pass->module, at,
                   "cannot %s `%S` while the loop at %u:%u iterates it; apply the change after the loop, or loop over indexes (`for i in 0..xs.length()`); a `.clone()` to loop over copies everything",
                   verb, written, borrow->at.line, borrow->at.column);
    return;
  }
  const char *role = borrow->captured ? "captures it (closure, at"
                     : borrow->method_value ? "borrows it (method value, at"
                     : borrow->mutable_ ? "borrows it (mutable borrow, at"
                                        : "borrows it (binding of a part of it, at";
  const char *tail = (borrow->captured || borrow->method_value) ? "" : "; end its initializer with `.clone()` only if it needs its own value";
  ms_own_reportf(pass->program, pass->module, at,
                 "cannot %s `%S` while `%N` %s %u:%u); finish using `%N` before this, or reorder so the change comes after its last use%s",
                 verb, written, borrow->name, role, borrow->at.line, borrow->at.column, borrow->name, tail);
}

static bool places_overlap(const Borrows *pass, const MsExpr *a, const MsExpr *b) {
  MsOwnPlace pa, pb;
  return !ms_own_place_of(pass->facts, pass->program->names, a, false, &pa) ||
         !ms_own_place_of(pass->facts, pass->program->names, b, false, &pb) || ms_own_places_overlap(&pa, &pb);
}

static void borrows_judge(Borrows *pass, MsStmts body) {
  for (size_t i = 0; i < pass->keeps.len; i++) report_keep(pass, &pass->keeps.ptr[i]);
  for (size_t i = 0; i < pass->changes.len; i++) {
    const Change *change = &pass->changes.ptr[i];
    const MsExpr *root = ms_own_place_root(change->place, NULL);
    const bool res = root != NULL && ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, root->id));
    for (size_t at = 0; change->lambda != NULL && at < pass->kept.len; at++) {
      if (pass->kept.ptr[at] == change->lambda && !res && change->end > change->pos.offset && change->end <= pass->source.len) {
        const MsSpan span = {pass->source.ptr + change->pos.offset, change->end - change->pos.offset};
        ms_own_reportf(pass->program, pass->module, change->at,
                       "this closure is kept by the runtime (a promise), so it only reads what it captures, but it changes `%S`; send changes through a pipe to one owner, or build the changed value inside the closure and return it",
                       span);
        break;
      }
    }
  }
  CandidateList candidates = {0};
  LiveQueryList queries = {0};
  for (size_t at = 0; at < pass->borrows.len; at++) {
    const Borrow *borrow = &pass->borrows.ptr[at];
    for (size_t i = 0; i < pass->changes.len; i++) {
      const Change *change = &pass->changes.ptr[i];
      if ((change->via_binding == borrow->binding && change->via_node != MS_NO_NODE) ||
          (borrow->alias && !change->moved) ||
          (change->value_write && borrow->parts != 0 && (borrow->parts & 2u) == 0) ||
          change->root != borrow->root ||
          (change->place != NULL && borrow->place != NULL && !places_overlap(pass, change->place, borrow->place))) {
        continue;
      }
      const MsNode query_node = change->via_node != MS_NO_NODE ? change->via_node : change->node;
      if (query_node == MS_NO_NODE) continue;
      candidate_list_push(&candidates, (Candidate){at, i});
      live_query_list_push(&queries, (MsLiveQuery){.at = query_node, .binding = borrow->binding});
    }
  }
  if (queries.len != 0 && body.len != 0) ms_live_compute_queries(pass->facts, pass->program->names, body, queries.ptr, queries.len);
  size_t reported_borrow = SIZE_MAX;
  for (size_t i = 0; i < candidates.len; i++) {
    if (!queries.ptr[i].live_after || candidates.ptr[i].borrow_idx == reported_borrow) continue;
    const Borrow *borrow = &pass->borrows.ptr[candidates.ptr[i].borrow_idx];
    const Change *change = &pass->changes.ptr[candidates.ptr[i].change_idx];
    report(pass, borrow, change, change->at);
    if (change->lambda != NULL) report(pass, borrow, change, change->lambda->pos);
    reported_borrow = candidates.ptr[i].borrow_idx;
  }
  candidate_list_free(&candidates);
  live_query_list_free(&queries);
  borrow_list_clear(&pass->borrows); change_list_clear(&pass->changes);
  view_var_list_clear(&pass->view_vars); lambda_list_clear(&pass->kept);
  keep_list_clear(&pass->keeps); local_list_clear(&pass->closures);
}

static void borrow_callable(void *ctx, const MsOwnCallable *c) {
  Borrows *pass = ctx;
  pass->ref_result = c->func != NULL && ms_own_result_is_borrowed(pass->program, pass->module, c->node);
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = visit_stmt, .expr = visit_expr, .leave_expr = leave_expr}, c->params, c->body);
  pass->ref_result = false;
  borrows_judge(pass, c->body);
}

void ms_own_borrows(MsCheckProgram *program, MsClassifier *classes) {
  if (program->diagnostics.len != 0 || program->modules.len <= program->user_modules) return;
  for (uint32_t module = 0; module < (uint32_t)program->modules.len; module++) {
    if (program->modules.ptr[module].own_cached) continue;
    Borrows pass = {.program = program, .classes = classes, .module = module,
                    .facts = &program->modules.ptr[module].facts, .source = program->modules.ptr[module].source};
    const MsModule *tree = program->modules.ptr[module].tree;
    const MsVisitor visitor = {.ctx = &pass, .stmt = visit_stmt, .expr = visit_expr, .leave_expr = leave_expr};
    for (uint32_t i = 0; i < tree->ndecls; i++) {
      if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, borrow_callable, &pass)) {
        ms_walk_decl(&visitor, tree->decls[i]);
        borrows_judge(&pass, (MsStmts){0});
      }
    }
    borrow_list_free(&pass.borrows); change_list_free(&pass.changes);
    view_var_list_free(&pass.view_vars); lambda_list_free(&pass.kept);
    keep_list_free(&pass.keeps); local_list_free(&pass.closures); source_list_free(&pass.extra);
  }
}
