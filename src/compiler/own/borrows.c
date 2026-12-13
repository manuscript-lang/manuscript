/* compiler/own/borrows.c: borrow lifetime checking and owner-read tracking (see own_internal.h). */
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
  uint32_t module, lambdas;
  BorrowList borrows; ChangeList changes;
  MsBindIdList view_vars, vars; MsExprPtrList view_calls, kept;
  LocalList closures; KeepList keeps; SourceList extra;
  const MsExpr *outer, *returned_match; MsNode stmt; bool ref_result;
} Borrows;

static const MsExpr *ms_borrows_open_closure(const Borrows *pass, const MsExpr *name) {
  uint32_t binding = 0;
  if (pass->outer == NULL || !ms_bind_of(pass->facts, name->id, &binding)) return NULL;
  MsBindIdList captures = ms_bind_captures(pass->facts, pass->outer);
  const bool captured = ms_bind_id_list_contains(&captures, binding);
  ms_bind_id_list_free(&captures);
  return captured ? pass->outer : NULL;
}

static void ms_borrows_note_read(Borrows *pass, const MsExpr *expr) {
  const MsExpr *root = ms_own_member_root(expr), *place = expr;
  uint32_t binding = 0;
  if ((expr->kind != MS_E_NAME && expr->kind != MS_E_MEMBER) || !ms_own_is_name(root) || !ms_bind_of(pass->facts, root->id, &binding)) return;
  const MsPos start = ms_expr_start(expr);
  for (size_t i = pass->changes.len; i > 0 && pass->changes.ptr[i - 1].read; i--) {
    const Change *seen = &pass->changes.ptr[i - 1];
    if (seen->root == binding && seen->pos.offset <= start.offset && expr->end.offset <= seen->node_end) return;
  }
  for (const MsRef *ref; place->kind == MS_E_MEMBER; place = place->u.member.left) {
    if ((ref = ms_facts_ref(pass->facts, place->id)) != NULL && ref->kind == MS_REF_FIELD) break;
  }
  change_list_push(&pass->changes, (Change){.root = binding, .pos = start, .end = place->end.offset, .node = expr->id, .at = start,
                                            .place = place, .read = true, .via_node = MS_NO_NODE, .node_end = expr->end.offset,
                                            .stmt = pass->stmt, .lambda = ms_borrows_open_closure(pass, root)});
}

static bool ms_borrows_used_in_statement(const Borrows *pass, const Change *read, uint32_t binding) {
  for (size_t i = 0; read->read && read->via_node == MS_NO_NODE && i < pass->changes.len; i++) {
    if (pass->changes.ptr[i].root == binding && pass->changes.ptr[i].stmt == read->stmt && pass->changes.ptr[i].read) return true;
  }
  return false;
}

static bool origin_of_call(Borrows *pass, const MsExpr *call, Source *out);

static bool origin_of_arg(Borrows *pass, const MsExpr *arg, Source *out) {
  const MsExpr *at = arg;
  for (;;) {
    at = ms_own_place_root(at, NULL);
    if (at != NULL && at->kind == MS_E_PROBE) at = at->u.bin.left;
    else break;
  }
  if (ms_own_is_name(at) && ms_class_owns_memory(pass->facts, pass->classes, arg)) {
    out->place = arg;
    out->call = NULL;
    return ms_bind_of(pass->facts, at->id, &out->root);
  }
  if (ms_own_is_try(arg)) return origin_of_arg(pass, arg->u.bin.left, out);
  if (arg->kind == MS_E_BINARY && arg->op == MS_B_OR &&
      ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, arg->u.bin.left->id), MS_BUILTIN_Nullable)) {
    return arg->u.bin.left->kind == MS_E_CALL && origin_of_arg(pass, arg->u.bin.left, out);
  }
  /* A part of what a call answers borrows what the call's answer borrows. */
  return at != NULL && at->kind == MS_E_CALL && origin_of_call(pass, at, out);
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
  const bool fn_value = fact != NULL && !ms_own_is_value_ref(fact->callee.kind) &&
                        ms_own_fn_returns_ref(&pass->program->types, fact->callee_ty);
  if (fact == NULL || (!ms_own_is_value_ref(fact->callee.kind) && !fn_value) ||
      !ms_class_owns_memory(pass->facts, pass->classes, call)) {
    return false;
  }
  const MsExpr *callee = call->u.call.callee;
  const bool receiver = callee->kind == MS_E_MEMBER && !ms_ref_is_namespace_target(&fact->callee) &&
                        fact->callee.kind != MS_REF_CASE && !fn_value;
  if (receiver && ms_own_takes_payload(pass->program, pass->facts, call) && callee->u.member.left->kind != MS_E_CALL) {
    return false;
  }
  bool found = false;
  for (uint32_t index = receiver ? 0 : 1; index <= call->u.call.args.len; index++) {
    const uint32_t position = receiver ? index : index - 1;
    const MsExpr *value = index == 0 ? callee->u.member.left : call->u.call.args.ptr[index - 1].value;
    Source origin = {0};
    if (!ms_own_call_borrows(pass->program, fact, position) || !origin_of_arg(pass, value, &origin)) continue;
    if (origin.call == NULL) { origin.call = call; origin.parts = receiver && index == 0 ? result_parts(pass, fact) : 0; }
    if (found) source_list_push(&pass->extra, origin);
    else { *out = origin; found = true; }
  }
  return found;
}

static void push_borrow(Borrows *pass, Borrow borrow, bool through_look) {
  const size_t count = pass->borrows.len;
  bool derived_any = false;
  for (size_t i = 0; i < count; i++) {
    const Borrow p = pass->borrows.ptr[i];
    if (p.binding == borrow.root && p.root != borrow.binding) {
      Borrow derived = borrow;
      derived.root = p.root; derived.place = p.place; derived.parts = p.parts; derived.alias = false;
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

static void kept_closures(const Borrows *pass, const MsExpr *call, MsExprPtrList *out) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || !ms_own_is_fn_or_method(fact->callee.kind)) return;
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *value = call->u.call.args.ptr[i].value;
    uint32_t at = 0;
    if (value->kind == MS_E_LAMBDA && ms_facts_use(pass->facts, value->id) == MS_USE_BORROW &&
        ms_own_call_arg_for(fact, value, &at) != NULL && (fact->args[at].flags & MS_PARAM_MOVE) != 0) {
      ms_expr_ptr_list_push(out, value);
    }
  }
}

typedef struct Captured {
  Borrows *pass;
  MsBindIdList captures, done;
  const MsStmt *stmt;
  uint32_t binding;
  MsPos at;
  bool local;
} Captured;

static void tie_capture(void *ctx, const MsExpr *expr) {
  Captured *scan = ctx;
  uint32_t decl = 0, root = 0;
  if (!ms_own_is_name(expr) || !ms_bind_of(scan->pass->facts, expr->id, &decl) ||
      !ms_bind_id_list_contains(&scan->captures, decl) || ms_bind_id_list_contains(&scan->done, decl) ||
      !ms_bind_of(scan->pass->facts, expr->id, &root) ||
      (!scan->local && (!ms_class_owns_memory(scan->pass->facts, scan->pass->classes, expr) ||
                        ms_check_holds_resource(scan->pass->program, ms_facts_type(scan->pass->facts, expr->id))))) {
    return;
  }
  ms_bind_id_list_push(&scan->done, decl);
  push_borrow(scan->pass, (Borrow){.binding = scan->binding, .name = scan->stmt->u.bind.pattern->u.name,
                                   .at = scan->at, .root = root, .place = expr, .captured = true},
              false);
}

static void note_kept_captures(Borrows *pass, const MsStmt *stmt) {
  const MsExpr *value = ms_own_strip_try(stmt->u.bind.value), *mv = ms_own_unwrap_callable(value);
  const MsPattern *pattern = stmt->u.bind.pattern;
  uint32_t binding = 0;
  if (mv != NULL && pattern != NULL && pattern->kind == MS_P_NAME && ms_bind_of(pass->facts, pattern->id, &binding) &&
      ms_own_method_mutates(pass->program, pass->facts, mv, true)) {
    local_list_push(&pass->closures, (Local){.binding = binding, .lambda = mv});
    uint32_t root = 0;
    if (ms_own_is_name(mv->u.member.left) && ms_bind_of(pass->facts, mv->u.member.left->id, &root)) {
      change_list_push(&pass->changes, (Change){.root = root, .pos = mv->u.member.left->pos,
                                                .end = mv->u.member.left->end.offset, .node = mv->id,
                                                .at = mv->pos, .lambda = mv, .via_node = MS_NO_NODE});
    }
    return;
  }
  if (value == NULL || (value->kind != MS_E_CALL && value->kind != MS_E_LAMBDA) || pattern == NULL ||
      pattern->kind != MS_P_NAME || !ms_bind_of(pass->facts, pattern->id, &binding)) {
    return;
  }
  MsExprPtrList closures = {0};
  const bool local = value->kind == MS_E_LAMBDA && ms_facts_use(pass->facts, value->id) == MS_USE_BORROW;
  if (local) { local_list_push(&pass->closures, (Local){.binding = binding, .lambda = value}); ms_expr_ptr_list_push(&closures, value); }
  else kept_closures(pass, value, &closures);
  for (size_t i = 0; i < closures.len; i++) {
    Captured scan = {.pass = pass, .captures = ms_bind_captures(pass->facts, closures.ptr[i]), .stmt = stmt,
                     .binding = binding, .at = pattern->pos, .local = local};
    ms_walk_expr(&(MsVisitor){.ctx = &scan, .expr = tie_capture}, closures.ptr[i]);
    ms_bind_id_list_free(&scan.captures); ms_bind_id_list_free(&scan.done);
  }
  ms_expr_ptr_list_free(&closures);
}

static void note_keep(Borrows *pass, const MsExpr *kept);

static bool declares_view(const Borrows *pass, const MsExpr *value) {
  const MsCall *called = value != NULL && value->kind == MS_E_CALL ? ms_facts_call(pass->facts, value->id) : NULL;
  if (called != NULL && ms_own_fn_returns_ref(&pass->program->types, called->callee_ty)) return true;
  const MsFunc *declared = called != NULL ? ms_own_find_func(pass->program, &called->callee) : NULL;
  return declared != NULL && declared->result != NULL &&
         (declared->result->is_ref ||
          ((ms_own_type_named(pass->program, declared->result, "Result") ||
            ms_own_type_named(pass->program, declared->result, "Nullable")) &&
           ms_own_written_ok_is_ref(pass->program, declared->result)));
}

static bool declared_view_call(Borrows *pass, const MsExpr *value, bool written_only) {
  if (value != NULL && (ms_own_is_try(value) || (value->kind == MS_E_BINARY && value->op == MS_B_OR))) {
    return declared_view_call(pass, value->u.bin.left, written_only);
  }
  const MsCall *called = value != NULL && value->kind == MS_E_CALL ? ms_facts_call(pass->facts, value->id) : NULL;
  if (called == NULL) return false;
  if (declares_view(pass, value)) return true;
  if (called->callee.kind != MS_REF_FUNCTION && value->u.call.callee->kind == MS_E_MEMBER &&
      ms_own_is_value_ref(called->callee.kind) && ms_own_call_borrows(pass->program, called, 0) &&
      declared_view_call(pass, value->u.call.callee->u.member.left, written_only)) {
    return true;
  }
  return !written_only && ms_own_is_fn_or_method(called->callee.kind) &&
         ms_own_result_is_borrowed(pass->program, called->callee.decl.module, called->callee.decl.node);
}

static void push_source_borrows(Borrows *pass, Borrow borrow, const Source *source) {
  push_borrow(pass, borrow, answers_look_part(pass, source->call));
  for (size_t i = 0; i < pass->extra.len; i++) {
    borrow.root = pass->extra.ptr[i].root; borrow.place = pass->extra.ptr[i].place; borrow.parts = pass->extra.ptr[i].parts;
    push_borrow(pass, borrow, answers_look_part(pass, pass->extra.ptr[i].call));
  }
}

static void push_pattern_borrows(Borrows *pass, const MsPattern *pattern, const Source *source, bool is_mutable, bool alias,
                                 const MsExpr *value) {
  uint32_t binding = 0;
  if (pattern->kind == MS_P_NAME && ms_bind_of(pass->facts, pattern->id, &binding)) {
    push_source_borrows(pass, (Borrow){.binding = binding, .name = pattern->u.name, .at = pattern->pos,
                                       .mutable_ = is_mutable, .exclusive = is_mutable && ms_own_names_place(pass->program, pass->facts, value),
                                       .alias = alias, .root = source->root,
                                       .place = source->place, .parts = source->parts},
                        source);
    return;
  }
  for (uint32_t at = 0; !is_mutable && pattern->kind == MS_P_LIST && at < pattern->u.list.len; at++) {
    push_pattern_borrows(pass, pattern->u.list.ptr[at], source, false, false, NULL);
  }
  for (uint32_t at = 0; !is_mutable && pattern->kind == MS_P_TYPE && at < pattern->u.fields.len; at++) {
    push_pattern_borrows(pass, pattern->u.fields.ptr[at].pattern, source, false, alias, NULL);
  }
}

static bool stored_as_borrow(const Borrows *pass, const MsExpr *value) {
  return ms_facts_conversion_of(pass->facts, value->id, MS_CONV_REF) != NULL;
}

/* The holder `holder` stores `value`, which is stored as a borrow or holds borrows itself: from here the holder
 * borrows what `value` borrows, so that cannot change while the holder is in use. */
static void tie_stored(Borrows *pass, uint32_t holder, MsName name, MsPos at, const MsExpr *value) {
  if (value->kind == MS_E_LIST) {
    for (uint32_t i = 0; i < value->u.list.len; i++) tie_stored(pass, holder, name, at, value->u.list.ptr[i]);
    return;
  }
  if (value->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < value->u.map.len; i++) {
      tie_stored(pass, holder, name, at, value->u.map.ptr[i].key); tie_stored(pass, holder, name, at, value->u.map.ptr[i].value);
    }
    return;
  }
  Source source = {0};
  const bool direct = stored_as_borrow(pass, value);
  if (direct) {
    const MsExpr *root = value;
    for (;;) {
      root = ms_own_place_root(root, NULL);
      if (root != NULL && root->kind == MS_E_PROBE) root = root->u.bin.left;
      else break;
    }
    if (ms_own_is_name(root) && ms_bind_of(pass->facts, root->id, &source.root)) source.place = value;
  }
  source_list_clear(&pass->extra);
  if (source.place == NULL && !origin_of_arg(pass, value, &source)) return;
  Borrow borrow = {.binding = holder, .name = name, .at = at, .root = source.root, .place = source.place, .parts = source.parts, .stored = true};
  for (size_t next = 0; next <= pass->extra.len; next++) {
    /* A name for a value that holds borrows is not borrowed itself: the holder borrows what that value borrows. */
    const size_t count = pass->borrows.len;
    for (size_t i = 0; i < count; i++) {
      const Borrow p = pass->borrows.ptr[i];
      if (p.binding != borrow.root || p.root == holder) continue;
      Borrow derived = borrow;
      derived.root = p.root; derived.place = p.place; derived.parts = p.parts;
      borrow_list_push(&pass->borrows, derived);
    }
    if ((direct || !ms_own_is_name(value)) && borrow.root != holder) borrow_list_push(&pass->borrows, borrow);
    if (next < pass->extra.len) { borrow.root = pass->extra.ptr[next].root; borrow.place = pass->extra.ptr[next].place; borrow.parts = pass->extra.ptr[next].parts; }
  }
}

/* The local a place is rooted at, when it is one. */
static bool holder_of(const Borrows *pass, const MsExpr *place, uint32_t *binding, MsName *name) {
  const MsExpr *root = place != NULL ? ms_own_place_root(place, NULL) : NULL;
  if (!ms_own_is_name(root) || !ms_bind_of(pass->facts, root->id, binding)) return false;
  *name = root->u.sym;
  return true;
}

static bool holds_borrows(const Borrows *pass, const MsExpr *value) {
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  return stored_as_borrow(pass, value) || (ty != MS_TY_NONE && ms_own_look_record(pass->program, ty));
}

/* Handing a `Ptr` to a call, or writing through it, may change or free the memory it points at. */
static bool changes_c_memory(const Borrows *pass, const MsExpr *call, const MsExpr *value, bool is_recv) {
  if (!ms_own_is_name(value) || !ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, value->id), MS_BUILTIN_Ptr)) return false;
  return !is_recv || ms_span_is_text(ms_names_span(pass->program->names, call->u.call.callee->u.member.name), "write");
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
    push_borrow(pass, (Borrow){.binding = binding, .name = pattern->u.name, .at = value->pos,
                               .method_value = true, .root = source.root, .place = source.place}, false);
    return;
  }
  const MsExpr *pointer = pattern != NULL && value != NULL ? ms_own_c_read_pointer(pass->program, pass->facts, value) : NULL;
  if (pointer != NULL && ms_bind_of(pass->facts, pointer->id, &source.root)) {
    source.place = pointer;
    push_pattern_borrows(pass, pattern, &source, stmt->u.bind.is_mutable, false, value);
    return;
  }
  if (pattern != NULL && value != NULL && pattern->kind == MS_P_NAME && (value->kind == MS_E_LIST || value->kind == MS_E_MAP) &&
      holds_borrows(pass, value) && ms_bind_of(pass->facts, pattern->id, &binding)) {
    tie_stored(pass, binding, pattern->u.name, pattern->pos, value);
    return;
  }
  /* A field read of a plain value (a number, a Bool) copies it: the name holds no reference into the place it came from. */
  if (pattern != NULL && value != NULL && pattern->kind == MS_P_NAME && value->kind == MS_E_MEMBER &&
      ms_own_is_copy_expr(pass->classes, pass->facts, value)) {
    return;
  }
  if (pattern == NULL || value == NULL || !origin_of_arg(pass, value, &source)) return;
  if (pattern->kind == MS_P_NAME && ms_bind_of(pass->facts, pattern->id, &binding)) {
    if (stmt->u.bind.is_mutable && declared_view_call(pass, value, true) && !declares_view(pass, value)) note_keep(pass, value);
    else if (stmt->u.bind.is_mutable && declared_view_call(pass, value, false) && !holds_borrows(pass, value)) {
      ms_bind_id_list_push(&pass->view_vars, binding); ms_expr_ptr_list_push(&pass->view_calls, value);
    }
    if (value->kind == MS_E_MEMBER && (ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, value->id)) ||
                                       ms_facts_use(pass->facts, value->id) == MS_USE_MOVE)) {
      return;
    }
  }
  push_pattern_borrows(pass, pattern, &source, stmt->u.bind.is_mutable,
                       ms_own_is_name(value) && ms_facts_use(pass->facts, value->id) == MS_USE_MOVE, value);
}

static void note_closure_call(Borrows *pass, uint32_t binding, MsPos at, MsNode call_node) {
  for (size_t i = 0; i < pass->closures.len; i++) {
    if (pass->closures.ptr[i].binding != binding) continue;
    const size_t count = pass->changes.len;
    for (size_t c = 0; c < count; c++) {
      Change derived = pass->changes.ptr[c];
      if (derived.lambda != pass->closures.ptr[i].lambda) continue;
      derived.lambda = pass->outer; derived.via_binding = binding; derived.via_node = call_node; derived.at = at;
      change_list_push(&pass->changes, derived);
    }
  }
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
  if (ms_own_is_name(at) && ms_bind_of(pass->facts, at->id, &root)) {
    /* A `var` that holds a borrowed result can change it in place only when the call returns the address of the
     * part (places.c). A view that an extern builds, or the result of a call through a function value or an
     * interface, is a value with no place behind it. */
    const bool in_place = place != at || (!assign && !moved);
    for (size_t i = 0; in_place && i < pass->view_vars.len; i++) {
      const MsExpr *held = pass->view_calls.ptr[i];
      if (pass->view_vars.ptr[i] != root || ms_own_call_is_place(pass->program, pass->facts, held)) continue;
      const MsCall *fact = ms_facts_call(pass->facts, held->id);
      const MsSpan call = ms_own_place_text(pass->source, held);
      const MsTy made = ms_facts_type(pass->facts, ms_own_strip_try(held)->id);
      if (made != MS_TY_NONE && (ms_ty_is(&pass->program->types, made, MS_BUILTIN_Nullable) || ms_ty_is(&pass->program->types, made, MS_BUILTIN_Result))) {
        ms_own_reportf(pass->program, pass->module, ms_expr_start(place), MS_CODE(3000, 22),
                       "cannot change `%N` in place: `%S` hands back the part it borrows inside a nullable or a result, and "
                       "`%N` is a value read out of that; change the part through its owner", at->u.sym, call, at->u.sym);
      } else if (fact != NULL && ms_own_is_fn_or_method(fact->callee.kind)) {
        ms_own_reportf(pass->program, pass->module, ms_expr_start(place), MS_CODE(3000, 22),
                       "cannot change `%N` in place: `%S` builds a view of what it borrows from, not a part of it; "
                       "change the owner itself, or build a value of your own to change", at->u.sym, call);
      } else {
        ms_own_reportf(pass->program, pass->module, ms_expr_start(place), MS_CODE(3000, 22),
                       "cannot change `%N` in place: `%S` is not a call of a function or method by name, so its result "
                       "is a value with no place behind it; call the function by name, or change the part through its owner",
                       at->u.sym, call);
      }
      return;
    }
    const bool stored_field = assign && place->kind == MS_E_MEMBER;
    change_list_push(&pass->changes, (Change){.root = root, .pos = ms_expr_start(place), .end = place->end.offset,
                                              .node = change_node, .moved = moved, .assign = assign && !stored_field,
                                              .at = stored_field ? place->pos : ms_expr_start(place), .place = place,
                                              .lambda = ms_borrows_open_closure(pass, at), .via_node = MS_NO_NODE,
                                              .value_write = value_write,
                                              .through = ms_own_through_stored_borrow(pass->facts, place, !assign)});
  }
}

static const MsExpr *kept_call(const MsExpr *expr) {
  expr = ms_own_strip_try(expr);
  return expr->kind == MS_E_CALL ? expr : NULL;
}

static bool rooted_at_self(const Borrows *pass, const MsExpr *place) {
  place = ms_own_member_root(place);
  return ms_own_is_name(place) && ms_span_is_text(ms_names_span(pass->program->names, place->u.sym), "self");
}

static bool borrows_temporary(Borrows *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  const MsExpr *recv_expr = ms_own_call_receiver(call);
  if (fact == NULL || !ms_own_is_value_ref(fact->callee.kind) || recv_expr == NULL ||
      !ms_own_call_borrows(pass->program, fact, 0) || ms_own_takes_payload(pass->program, pass->facts, call)) {
    return false;
  }
  const MsExpr *receiver = kept_call(recv_expr);
  const MsCall *made = receiver != NULL ? ms_facts_call(pass->facts, receiver->id) : NULL;
  Source ignored = {0};
  return made != NULL && ms_own_is_value_ref(made->callee.kind) && ms_class_owns_memory(pass->facts, pass->classes, receiver) &&
         !origin_of_call(pass, receiver, &ignored);
}

/* `as_address`: the position takes the address of what `kept` names, so a value that holds borrows is kept too. */
static void note_keep_as(Borrows *pass, const MsExpr *kept, bool as_address) {
  if (kept == NULL) return;
  if (ms_own_is_optional_or(pass->program, pass->facts, kept)) {
    note_keep_as(pass, kept->u.bin.left, as_address); note_keep_as(pass, kept->u.bin.right, as_address);
    return;
  }
  if (kept->kind == MS_E_MATCH) {
    for (uint32_t arm = 0; arm < kept->u.match.arms.len; arm++) note_keep_as(pass, kept->u.match.arms.ptr[arm]->value, as_address);
    return;
  }
  if (!ms_class_owns_memory(pass->facts, pass->classes, kept) ||
      (!as_address && ms_own_look_record(pass->program, ms_facts_type(pass->facts, kept->id)))) {
    return;
  }
  const MsExpr *call = kept_call(kept);
  Keep keep = {.kept = call};
  if (call != NULL && origin_of_arg(pass, call, &keep.source) && !rooted_at_self(pass, keep.source.place)) {
    keep_list_push(&pass->keeps, keep);
  } else if (call != NULL && ms_own_declared_ref_result(pass->program, &ms_facts_call(pass->facts, call->id)->callee) &&
             borrows_temporary(pass, call)) {
    ms_own_reportf(pass->program, pass->module, call->pos, MS_CHECK_TYPE,
                   "`%E` borrows a temporary value that is gone when this statement ends; bind the owner to a name first and borrow from that name, or build the value you keep directly",
                   call);
  }
}

static void note_keep(Borrows *pass, const MsExpr *kept) { note_keep_as(pass, kept, false); }

static void note_call_keeps(Borrows *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  const MsExpr *recv = ms_own_call_receiver(call);
  const bool constructor = ms_bind_is_constructor(pass->facts, call);
  if (pass->ref_result && fact != NULL && fact->callee.kind == MS_REF_CASE) return;
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *value = call->u.call.args.ptr[i].value;
    uint32_t at = 0;
    const MsCallArg *arg = fact != NULL ? ms_own_call_arg_for(fact, value, &at) : NULL;
    if (!(constructor && arg != NULL && ms_own_look_arg(pass->program, fact, at)) &&
        (constructor || (arg != NULL && (arg->flags & MS_PARAM_MOVE) != 0))) {
      note_keep(pass, value);
    }
  }
  if (fact != NULL && fact->arg_count != 0 && recv != NULL && fact->args[0].source == MS_ARG_WRITTEN &&
      fact->args[0].node.node == recv->id &&
      ((fact->args[0].flags & MS_PARAM_MOVE) != 0 || ms_own_consuming_method(pass->program, &fact->callee)) &&
      !ms_own_result_is_borrowed(pass->program, fact->callee.decl.module, fact->callee.decl.node)) {
    note_keep(pass, recv);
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
  else if (expr->kind == MS_E_LIST) for (uint32_t i = 0; i < expr->u.list.len; i++) note_keep(pass, expr->u.list.ptr[i]);
  else if (expr->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < expr->u.map.len; i++) { note_keep(pass, expr->u.map.ptr[i].key); note_keep(pass, expr->u.map.ptr[i].value); }
  } else if (expr->kind == MS_E_MATCH && expr != pass->returned_match && ms_facts_type(pass->facts, expr->id) != MS_TY_NONE &&
             !match_names_places(pass, expr)) {
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      if (expr->u.match.arms.ptr[i]->value != NULL) note_keep(pass, expr->u.match.arms.ptr[i]->value);
    }
  }
}

static bool returned_view(const Borrows *pass, const MsExpr *value, MsName *local) {
  const MsExpr *callee = value->kind == MS_E_CALL ? value->u.call.callee : NULL;
  const MsCall *fact = callee != NULL ? ms_facts_call(pass->facts, value->id) : NULL;
  if (fact == NULL || callee->kind != MS_E_MEMBER) return false;
  if (ms_own_is_fn_or_method(fact->callee.kind)) { /* a Manuscript method is a view only when it declares a `&String` or `&Bytes` result itself */
    const MsFunc *declared = ms_own_find_func(pass->program, &fact->callee);
    if (declared == NULL || declared->result == NULL || !declared->result->is_ref || declared->result->args.len != 0 ||
        !(ms_own_type_named(pass->program, declared->result, "String") || ms_own_type_named(pass->program, declared->result, "Bytes"))) {
      return false;
    }
  }
  const MsTyTable *types = &pass->program->types;
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  if (!ms_own_declared_ref_result(pass->program, &fact->callee) || ty == MS_TY_NONE ||
      (!ms_ty_is(types, ty, MS_BUILTIN_Bytes) && !ms_ty_is(types, ty, MS_BUILTIN_String))) {
    return false;
  }
  const MsExpr *root = ms_own_member_root(callee->u.member.left);
  uint32_t binding = 0;
  if (!ms_own_is_name(root) || !ms_bind_of(pass->facts, root->id, &binding)) return false;
  *local = root->u.sym;
  return true;
}

/* Appends why returning `value` is refused and returns the diagnostic's code, or 0 when it is allowed. */
static MsCode describe_returned(Borrows *pass, const MsExpr *value, MsStrBuild *text) {
  MsName local = 0;
  const MsTy ty = ms_facts_type(pass->facts, value->id);
  const MsNativeGet get = ty == MS_TY_NONE ? MS_NATIVE_GET_NONE : ms_own_native_get(pass->program, pass->facts, value);
  if (!pass->ref_result && returned_view(pass, value, &local)) {
    const MsSpan name = ms_names_span(pass->program->names, local);
    ms_own_appendf(pass->program, text,
                   "cannot return a view of `%S`: a returned `%s` is owned and a view only borrows `%S`; return the owner itself (`move` it at its last use), build the result directly, or return the view with a `hold` parameter and `&` result so the caller borrows it too",
                   name, ms_ty_is(&pass->program->types, ty, MS_BUILTIN_Bytes) ? "Bytes" : "String", name);
    return MS_CHECK_TYPE;
  }
  if (!pass->ref_result && value->kind == MS_E_CALL && value->u.call.callee->kind == MS_E_MEMBER &&
      (ms_ty_is(&pass->program->types, ty, MS_BUILTIN_Bytes) || ms_ty_is(&pass->program->types, ty, MS_BUILTIN_String)) &&
      ms_own_declared_ref_result(pass->program, &ms_facts_call(pass->facts, value->id)->callee) && borrows_temporary(pass, value)) {
    ms_own_appendf(pass->program, text,
                   "`%E` borrows a temporary value that is gone when this function returns; return the owner itself or build the result directly, or declare the result `&` with a `hold` parameter so the caller keeps the owner",
                   value);
    return MS_CHECK_TYPE;
  }
  const bool ref_read = ms_own_call_receiver(value) != NULL && ms_facts_call(pass->facts, value->id) != NULL &&
                        ms_own_declared_ref_result(pass->program, &ms_facts_call(pass->facts, value->id)->callee);
  const MsExpr *receiver = get == MS_NATIVE_GET_NONE && !ref_read ? NULL : value->u.call.callee->u.member.left;
  if ((get == MS_NATIVE_GET_LIST || get == MS_NATIVE_GET_MAP || ref_read) && ms_check_holds_resource(pass->program, ty)) {
    ms_own_appendf(pass->program, text,
                   "`%E` reads an element that `%E` keeps, and this position would close it a second time; use it in place",
                   value, receiver);
    return MS_CHECK_TYPE;
  }
  const bool nullable_or = value->kind == MS_E_BINARY && value->op == MS_B_OR &&
                           ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, value->u.bin.left->id), MS_BUILTIN_Nullable);
  if (nullable_or) receiver = value->u.bin.left;
  if ((get == MS_NATIVE_GET_PAYLOAD || nullable_or) && receiver->kind == MS_E_MEMBER &&
      ms_own_is_move_ty(pass->classes, ty) && !ms_check_property(pass->program, ty, MS_PROPERTY_CLONABLE)) {
    ms_own_appendf(pass->program, text,
                   "cannot move `%E%s` out: it is read in place from `%E`, which keeps it; it has one owner and no `clone`, so use it in place or move `%E` itself",
                   nullable_or ? receiver : value, nullable_or ? " or .." : "", receiver, receiver);
    return MS_CODE(3000, 11);
  }
  return 0;
}

static bool lends_collection(const Borrows *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || call->u.call.callee->kind != MS_E_MEMBER) return false;
  /* A function or method says so in its signature: a new collection whose elements are written as borrows. */
  if (ms_own_is_fn_or_method(fact->callee.kind)) {
    const MsFunc *declared = ms_own_find_func(pass->program, &fact->callee);
    if (declared == NULL || declared->result == NULL || declared->result->is_ref) return false;
    const bool wraps = ms_own_type_named(pass->program, declared->result, "Result") || ms_own_type_named(pass->program, declared->result, "Nullable");
    return !(wraps && ms_own_written_ok_is_ref(pass->program, declared->result)) && ms_own_declared_view_result(pass->program, &fact->callee);
  }
  const MsSpan name = ms_names_span(pass->program->names, call->u.call.callee->u.member.name);
  return ms_span_is_text(name, "keys") || ms_span_is_text(name, "values") || ms_span_is_text(name, "slice") ||
         ms_span_is_text(name, "split") || ms_span_is_text(name, "lines") || ms_span_is_text(name, "chars");
}

/* A returned value, or each arm value of a returned `match`, as `return` would take it. */
static void note_returned(void *ctx, const MsExpr *value) {
  Borrows *pass = ctx;
  if (pass->lambdas != 0) {
    MsName local = 0;
    const bool written_ref = pass->outer != NULL &&
                             ((pass->outer->u.lambda.result != NULL && pass->outer->u.lambda.result->is_ref) ||
                              ms_ty_result_ref(&pass->program->types, ms_facts_type(pass->facts, pass->outer->id)));
    if (!written_ref && returned_view(pass, value, &local)) keep_list_push(&pass->keeps, (Keep){.kept = value, .returned = true});
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  if (describe_returned(pass, value, &text) != 0) keep_list_push(&pass->keeps, (Keep){.kept = value, .returned = true});
  else {
    const MsExpr *call = kept_call(value);
    if (call != NULL && lends_collection(pass, call)) note_keep_as(pass, value, pass->ref_result);
  }
  ms_strbuild_free(&text);
}

static void note_return(Borrows *pass, const MsStmt *stmt) {
  if (stmt->u.expr == NULL) return;
  if (stmt->u.expr->kind == MS_E_MATCH) pass->returned_match = stmt->u.expr;
  ms_each_returned(stmt->u.expr, note_returned, pass);
}

static void note_if_bind(Borrows *pass, const MsStmt *stmt) {
  const MsExpr *cond = stmt->u.branch.cond;
  if (cond == NULL) return;
  Source source = {0};
  source_list_clear(&pass->extra);
  MsExpr *probe = NULL, *probe_key = NULL;
  const bool mut_probe = stmt->u.branch.is_mutable && ms_own_probe_parts(pass->program, pass->facts, stmt, &probe, &probe_key);
  if (!origin_of_arg(pass, cond, &source) && (!mut_probe || !origin_of_arg(pass, probe, &source))) return;
  uint32_t binding = 0;
  if (stmt->u.branch.is_mutable && !mut_probe && stmt->u.branch.binding->kind == MS_P_NAME && declared_view_call(pass, cond, false) && !holds_borrows(pass, cond) &&
      ms_bind_of(pass->facts, stmt->u.branch.binding->id, &binding)) {
    ms_bind_id_list_push(&pass->view_vars, binding); ms_expr_ptr_list_push(&pass->view_calls, cond);
  }
  push_pattern_borrows(pass, stmt->u.branch.binding, &source, stmt->u.branch.is_mutable,
                       ms_own_is_name(cond) && ms_facts_use(pass->facts, cond->id) == MS_USE_MOVE, mut_probe ? probe : cond);
}

static void note_match_borrows(Borrows *pass, const MsExpr *expr) {
  Source source = {0};
  source_list_clear(&pass->extra);
  if (expr->u.match.scrutinee == NULL || !origin_of_arg(pass, expr->u.match.scrutinee, &source)) return;
  const bool alias = ms_own_is_name(expr->u.match.scrutinee) &&
                     ms_facts_use(pass->facts, expr->u.match.scrutinee->id) == MS_USE_MOVE;
  for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) {
    const MsArm *one = expr->u.match.arms.ptr[arm];
    const MsRef *bound = ms_facts_ref(pass->facts, one->id);
    for (uint32_t at = 0; bound != NULL && (bound->kind == MS_REF_CASE || bound->kind == MS_REF_TYPE) && at < one->bindings.len; at++) {
      push_source_borrows(pass, (Borrow){.binding = one->bindings.ptr[at].id, .name = one->bindings.ptr[at].name,
                                         .at = one->bindings.ptr[at].pos, .alias = alias, .root = source.root,
                                         .place = source.place, .parts = source.parts},
                          &source);
    }
  }
}

static void visit_stmt(void *ctx, const MsStmt *stmt) {
  Borrows *pass = ctx;
  pass->stmt = stmt->id;
  if (stmt->kind == MS_S_FOR && stmt->u.each.body.len != 0) {
    uint32_t loop_binding = 0;
    Source source = {0};
    source_list_clear(&pass->extra);
    if (ms_bind_of(pass->facts, stmt->id, &loop_binding) && origin_of_arg(pass, stmt->u.each.iter, &source)) {
      push_source_borrows(pass, (Borrow){.binding = loop_binding, .name = stmt->u.each.name, .at = stmt->pos,
                                         .root = source.root, .place = source.place, .parts = source.parts, .loop = true},
                          &source);
    }
  }
  if (stmt->kind == MS_S_RETURN) note_return(pass, stmt);
  if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    if (stmt->u.branch.is_mutable) {
      const MsExpr *cond = stmt->u.branch.cond, *root = ms_own_place_root(cond, NULL);
      const MsRef *ref = ms_own_is_name(root) ? ms_facts_ref(pass->facts, root->id) : NULL;
      if (cond->kind != MS_E_PROBE && cond->kind != MS_E_NAME && ref != NULL &&
          (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM)) {
        ms_own_note_if_var(pass->program, pass->module, stmt->u.branch.binding->pos, cond);
      }
    }
    note_if_bind(pass, stmt);
  }
  if (stmt->kind == MS_S_BIND && stmt->u.bind.is_mutable && stmt->u.bind.pattern != NULL && stmt->u.bind.pattern->kind == MS_P_NAME) {
    ms_bind_id_list_push(&pass->vars, stmt->u.bind.pattern->id);
  }
  if (stmt->kind == MS_S_BIND) {
    note_kept_captures(pass, stmt);
    note_bind(pass, stmt);
    const MsExpr *call = stmt->u.bind.value != NULL ? kept_call(stmt->u.bind.value) : NULL;
    const MsCall *fact = call != NULL ? ms_facts_call(pass->facts, call->id) : NULL;
    const MsExpr *recv = ms_own_call_receiver(call);
    if (fact != NULL && recv != NULL && ms_own_declared_ref_result(pass->program, &fact->callee) && borrows_temporary(pass, call)) {
      const MsTy part = ms_facts_type(pass->facts, call->id), owner = ms_facts_type(pass->facts, recv->id);
      const MsName close = ms_names_intern(pass->program->names, ms_span_of_text("close"));
      if (part != MS_TY_NONE && owner != MS_TY_NONE && part != owner &&
          ms_own_close_method(pass->program, owner, close) != NULL &&
          ms_check_holds_resource(pass->program, part) && !ms_check_property(pass->program, part, MS_PROPERTY_CLONABLE)) {
        ms_own_reportf(pass->program, pass->module, call->pos, MS_CHECK_TYPE,
                       "`%E` borrows a part of a temporary that closes when this statement ends; bind the owner first and borrow from it",
                       call);
      }
    }
  } else if (stmt->kind == MS_S_ASSIGN) {
    note_change(pass, stmt->u.assign.target, true, false, stmt->id);
    uint32_t root = 0;
    MsName holder = 0;
    if (stmt->u.assign.value != NULL && holds_borrows(pass, stmt->u.assign.value) &&
        (stmt->u.assign.member_target ? holder_of(pass, stmt->u.assign.target, &root, &holder) : ms_bind_of(pass->facts, stmt->id, &root))) {
      tie_stored(pass, root, stmt->u.assign.member_target ? holder : stmt->u.assign.name, stmt->pos, stmt->u.assign.value);
    }
    if (!stmt->u.assign.has_compound && declared_view_call(pass, stmt->u.assign.value, false) &&
        (stmt->u.assign.member_target ||
         (ms_bind_of(pass->facts, stmt->id, &root) && !ms_bind_id_list_contains(&pass->view_vars, root)))) {
      note_keep(pass, stmt->u.assign.value);
    }
    if (!stmt->u.assign.member_target && ms_bind_of(pass->facts, stmt->id, &root)) {
      const uint32_t len = (uint32_t)ms_names_span(pass->program->names, stmt->u.assign.name).len;
      change_list_push(&pass->changes, (Change){.root = root, .pos = stmt->pos, .end = stmt->pos.offset + len,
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
  ms_borrows_note_read(pass, expr);
  note_keeps(pass, expr);
  if (expr->kind == MS_E_CALL) kept_closures(pass, expr, &pass->kept);
  const MsCall *fact = expr->kind == MS_E_CALL ? ms_facts_call(pass->facts, expr->id) : NULL;
  if (fact != NULL && ms_own_is_name(expr->u.call.callee) && ms_bind_of(pass->facts, expr->u.call.callee->id, &binding)) {
    note_closure_call(pass, binding, expr->u.call.callee->pos, expr->id);
  }
  for (uint32_t at = 0; fact != NULL && at < expr->u.call.args.len; at++) {
    const MsExpr *v = expr->u.call.args.ptr[at].value, *mv = ms_own_unwrap_callable(v);
    if (ms_own_is_name(v) && ms_bind_of(pass->facts, v->id, &binding)) note_closure_call(pass, binding, v->pos, expr->id);
    else if (ms_own_method_mutates(pass->program, pass->facts, mv, true)) note_change(pass, mv->u.member.left, false, false, expr->id);
  }
  for (uint32_t index = 0; fact != NULL && index < fact->arg_count; index++) {
    const MsCallArg *arg = &fact->args[index];
    bool is_recv = false;
    const MsExpr *value = ms_own_call_arg_expr(expr, arg, &is_recv);
    if (value == NULL) continue;
    /* An argument stored as a borrow is borrowed again, not moved. */
    if ((arg->flags & MS_PARAM_MOVE) != 0 && !is_recv && ms_own_is_name(value) &&
        ms_facts_conversion_of(pass->facts, value->id, MS_CONV_REF) == NULL) note_change(pass, value, false, true, expr->id);
    if ((arg->flags & MS_PARAM_VAR) != 0 || (fact->callee.kind != MS_REF_TYPE && changes_c_memory(pass, expr, value, is_recv))) {
      note_change(pass, value, false, false, expr->id);
    }
    /* A `var` argument that can hold borrows keeps the ones this call hands it: an argument stored as a borrow,
     * one that holds borrows, or one the callee declares `hold`. */
    uint32_t holder = 0;
    MsName name = 0;
    if ((arg->flags & MS_PARAM_VAR) == 0 || !ms_own_look_record(pass->program, ms_facts_type(pass->facts, value->id)) ||
        !holder_of(pass, value, &holder, &name)) continue;
    for (uint32_t other = 0; other < fact->arg_count; other++) {
      const MsExpr *given = other != index ? ms_own_call_arg_expr(expr, &fact->args[other], NULL) : NULL;
      if (given != NULL && (fact->args[other].flags & MS_PARAM_VAR) == 0 &&
          (holds_borrows(pass, given) || (fact->args[other].flags & MS_PARAM_HOLD) != 0)) {
        tie_stored(pass, holder, name, expr->pos, given);
      }
    }
  }
}

static MsName call_name(const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  return callee->kind == MS_E_MEMBER ? callee->u.member.name : callee->u.sym;
}

static void report_keep(Borrows *pass, const Keep *keep) {
  if (keep->returned) {
    MsStrBuild text = ms_strbuild_new();
    const MsCode code = describe_returned(pass, keep->kept, &text);
    if (code != 0) ms_check_report(pass->program, pass->module, keep->kept->pos, code, ms_strbuild_finish(&text));
    else ms_strbuild_free(&text);
    return;
  }
  if (!lends_collection(pass, keep->source.call) && ms_own_native_get(pass->program, pass->facts, keep->kept) != MS_NATIVE_GET_NONE) {
    ms_own_reportf(pass->program, pass->module, keep->kept->pos, MS_CHECK_TYPE,
                   "`%E` reads an element that `%E` keeps, and this position would own it too; use it in place, or `move` the owner instead",
                   keep->kept, keep->kept->u.call.callee->u.member.left);
    return;
  }
  const MsExpr *base = keep->source.call;
  const MsCall *fact = ms_facts_call(pass->facts, base->id);
  const bool native = fact != NULL && !ms_own_is_fn_or_method(fact->callee.kind);
  ms_own_reportf(pass->program, pass->module, keep->kept->pos, MS_CHECK_TYPE,
                 native ? "`%N` borrows `%S`, which this position would keep; use it in place, or `move` the owner instead"
                        : "`%N` returns a reference into `%S`, which this position would keep; use it in place, or `move` the owner instead",
                 native ? call_name(base) : call_name(keep->kept), ms_own_place_text(pass->source, keep->source.place));
}

static void report(Borrows *pass, const Borrow *borrow, const Change *change, MsPos at) {
  const MsPos start = change->pos;
  if (change->end <= start.offset || change->end > pass->source.len) return;
  const char *verb = change->read ? "read" : change->assign ? "reassign" : change->moved ? "move" : "change";
  const MsCode moving = !change->assign && change->moved ? MS_CODE(3000, 11) : MS_CHECK_TYPE;
  const MsSpan written = {pass->source.ptr + start.offset, change->end - start.offset};
  if (borrow->loop) {
    ms_own_reportf(pass->program, pass->module, at, moving,
                   "cannot %s `%S` while the loop at %u:%u iterates it; apply the change after the loop, or loop over indexes (`for i in 0..xs.length()`)",
                   verb, written, borrow->at.line, borrow->at.column);
    return;
  }
  const char *role = borrow->captured ? "captures it (closure, at"
                     : borrow->method_value ? "borrows it (method value, at"
                     : borrow->mutable_ ? "borrows it (mutable borrow, at"
                                        : "borrows it (binding of a part of it, at";
  ms_own_reportf(pass->program, pass->module, at, moving,
                 "cannot %s `%S` while `%N` %s %u:%u); finish using `%N` before this, or reorder so the %s comes after its last use",
                 verb, written, borrow->name, role, borrow->at.line, borrow->at.column, borrow->name, change->read ? "read" : "change");
}

static bool places_overlap(const Borrows *pass, const MsExpr *a, const MsExpr *b) {
  MsOwnPlace pa, pb;
  return !ms_own_place_of(pass->facts, pass->program->names, a, false, &pa) ||
         !ms_own_place_of(pass->facts, pass->program->names, b, false, &pb) || ms_own_places_overlap(&pa, &pb);
}

/* A change that reaches through a stored borrow changes what the holder borrows, as a `var` name for a part does:
 * the owner must be declared `var`, and nothing else may borrow it meanwhile. A borrow whose owner this function
 * cannot name (one a parameter or a call handed over) only reads. */
static void reach_owners(Borrows *pass, size_t at) {
  const Change through = pass->changes.ptr[at];
  const size_t count = pass->borrows.len;
  const MsExpr *fixed = NULL;
  bool known = false;
  for (size_t i = 0; i < count; i++) {
    const Borrow held = pass->borrows.ptr[i];
    if (held.binding != through.root) continue;
    known = true;
    bool borrower = false;
    for (size_t j = 0; j < count && !borrower; j++) borrower = pass->borrows.ptr[j].binding == held.root;
    if (!borrower && !ms_bind_id_list_contains(&pass->vars, held.root)) fixed = held.place;
    Change reached = through;
    reached.root = held.root; reached.place = held.place; reached.through = NULL;
    reached.via_binding = through.root; reached.via_node = through.node;
    change_list_push(&pass->changes, reached);
  }
  if (through.end <= through.pos.offset || through.end > pass->source.len) return;
  const MsSpan written = {pass->source.ptr + through.pos.offset, through.end - through.pos.offset};
  if (!known) {
    ms_own_reportf(pass->program, pass->module, through.at, MS_CODE(3000, 24),
                   "cannot change `%S`: `%S` is a stored borrow of a value that is owned outside this function, so it only reads; change the value through its owner",
                   written, ms_own_place_text(pass->source, through.through));
  } else if (fixed != NULL) {
    ms_own_reportf(pass->program, pass->module, through.at, MS_CODE(3000, 24),
                   "cannot change `%S`: `%S` is a stored borrow of `%S`, which is not declared `var`",
                   written, ms_own_place_text(pass->source, through.through), ms_own_place_text(pass->source, ms_own_place_root(fixed, NULL)));
  }
}

/* A holder borrows from where it stores the borrow, not from its declaration: a change that runs before that is
 * not a conflict, unless one loop holds both, where the store of one turn comes before the change of the next. */
static bool stored_later(MsStmts body, const Borrow *borrow, const Change *change) {
  return borrow->stored && change->at.offset < borrow->at.offset && !ms_own_loop_holds(body, change->at.offset, borrow->at.offset);
}

static void borrows_judge(Borrows *pass, MsStmts body) {
  for (size_t i = 0; i < pass->keeps.len; i++) report_keep(pass, &pass->keeps.ptr[i]);
  for (size_t i = 0, count = pass->changes.len; i < count; i++) if (pass->changes.ptr[i].through != NULL) reach_owners(pass, i);
  for (size_t i = 0; i < pass->changes.len; i++) {
    const Change *change = &pass->changes.ptr[i];
    const MsExpr *root = ms_own_place_root(change->place, NULL);
    const bool res = root != NULL && ms_check_holds_resource(pass->program, ms_facts_type(pass->facts, root->id));
    for (size_t at = 0; change->lambda != NULL && at < pass->kept.len; at++) {
      if (pass->kept.ptr[at] == change->lambda && !res && !change->read && change->end > change->pos.offset && change->end <= pass->source.len) {
        const MsSpan span = {pass->source.ptr + change->pos.offset, change->end - change->pos.offset};
        ms_own_reportf(pass->program, pass->module, change->at, MS_CHECK_TYPE,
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
      if ((change->read && (!borrow->exclusive || change->at.offset <= borrow->at.offset)) ||
          (change->via_binding == borrow->binding && change->via_node != MS_NO_NODE) ||
          (borrow->alias && !change->moved) || (change->value_write && borrow->parts != 0 && (borrow->parts & 2u) == 0) ||
          change->root != borrow->root ||
          (change->place != NULL && borrow->place != NULL && !places_overlap(pass, change->place, borrow->place))) {
        continue;
      }
      const MsNode qn = change->via_node != MS_NO_NODE ? change->via_node : change->node;
      if (qn == MS_NO_NODE) continue;
      candidate_list_push(&candidates, (Candidate){at, i});
      live_query_list_push(&queries, (MsLiveQuery){.at = qn, .binding = borrow->binding});
    }
  }
  if (queries.len != 0 && body.len != 0) ms_live_compute_queries(pass->facts, pass->program->names, body, queries.ptr, queries.len);
  size_t reported_borrow = SIZE_MAX;
  for (size_t i = 0; i < candidates.len; i++) {
    if (!queries.ptr[i].live_after) queries.ptr[i].live_after = ms_borrows_used_in_statement(pass, &pass->changes.ptr[candidates.ptr[i].change_idx], queries.ptr[i].binding);
    if (!queries.ptr[i].live_after || candidates.ptr[i].borrow_idx == reported_borrow) continue;
    const Borrow *borrow = &pass->borrows.ptr[candidates.ptr[i].borrow_idx];
    const Change *change = &pass->changes.ptr[candidates.ptr[i].change_idx];
    if (stored_later(body, borrow, change)) { queries.ptr[i].live_after = false; continue; }
    /* One holder that borrows what one change reaches, however many times it stored a borrow of it, is one finding. */
    bool said = false;
    for (size_t j = 0; j < i && !said; j++) {
      said = queries.ptr[j].live_after && pass->borrows.ptr[candidates.ptr[j].borrow_idx].binding == borrow->binding &&
             pass->changes.ptr[candidates.ptr[j].change_idx].node == change->node;
    }
    if (said) continue;
    report(pass, borrow, change, change->at);
    if (change->lambda != NULL) report(pass, borrow, change, change->lambda->pos);
    reported_borrow = candidates.ptr[i].borrow_idx;
  }
  candidate_list_free(&candidates); live_query_list_free(&queries);
  borrow_list_clear(&pass->borrows); change_list_clear(&pass->changes); ms_bind_id_list_clear(&pass->view_vars);
  ms_expr_ptr_list_clear(&pass->view_calls);
  ms_expr_ptr_list_clear(&pass->kept); keep_list_clear(&pass->keeps); local_list_clear(&pass->closures); ms_bind_id_list_clear(&pass->vars);
}

static void borrow_callable(void *ctx, const MsOwnCallable *c) {
  Borrows *pass = ctx;
  pass->ref_result = c->func != NULL && ms_own_result_is_borrowed(pass->program, pass->module, c->node);
  if (c->method != NULL && c->method->mutating) ms_bind_id_list_push(&pass->vars, c->node);
  for (uint32_t i = 0; i < c->params.len; i++) if (c->params.ptr[i]->is_mutable) ms_bind_id_list_push(&pass->vars, c->params.ptr[i]->id);
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = visit_stmt, .expr = visit_expr, .leave_expr = leave_expr}, c->params, c->body);
  pass->ref_result = false;
  borrows_judge(pass, c->body);
}

void ms_own_borrows(MsCheckProgram *program, MsClassifier *classes, uint32_t m) {
  if (program->diagnostics.len != 0 || program->modules.len <= program->user_modules) return;
  Borrows pass = {.program = program, .classes = classes, .module = m,
                  .facts = &program->modules.ptr[m].facts, .source = program->modules.ptr[m].source};
  const MsModule *tree = program->modules.ptr[m].tree;
  const MsVisitor visitor = {.ctx = &pass, .stmt = visit_stmt, .expr = visit_expr, .leave_expr = leave_expr};
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, borrow_callable, &pass)) {
      ms_walk_decl(&visitor, tree->decls[i]);
      borrows_judge(&pass, (MsStmts){0});
    }
  }
  borrow_list_free(&pass.borrows); change_list_free(&pass.changes); ms_bind_id_list_free(&pass.view_vars);
  ms_expr_ptr_list_free(&pass.view_calls);
  ms_expr_ptr_list_free(&pass.kept); keep_list_free(&pass.keeps); local_list_free(&pass.closures); source_list_free(&pass.extra);
  ms_bind_id_list_free(&pass.vars);
}
