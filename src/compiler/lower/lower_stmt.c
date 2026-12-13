/* compiler/lower/lower_stmt.c: statements, destructuring, `if`/map probes, and `match`. */
#include "compiler/lower/lower_internal.h"
#include "compiler/syntax/walk.h"

enum { OK_CASE = 0 };

static bool var_owns(const LowerFn *fn, MirVar var) { return fn->b.vars.ptr[var].mode == MM_MOVE; }

static bool call_reads_temporary(const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = fn_call_callee(call);
  if (callee->kind == MS_E_MEMBER && (callee->u.member.left->kind == MS_E_CALL ||
      (callee->u.member.left->kind == MS_E_NAME && facts != NULL && facts->last != NULL && facts->last[callee->u.member.left->id] != 0))) return true;
  for (uint32_t i = 0; i < call->u.call.args.len; i++) if (call->u.call.args.ptr[i].value->kind == MS_E_CALL) return true;
  return false;
}

static bool borrows_call_temporary(LowerFn *fn, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(fn->facts, call->id);
  const MsExpr *callee = fn_call_callee(call);
  const bool recv = callee->kind == MS_E_MEMBER;
  for (uint32_t pos = 0; fact != NULL && pos <= call->u.call.args.len + (recv ? 1u : 0u); pos++) {
    const MsExpr *src = fn_call_arg(call, callee, recv, pos);
    if (src != NULL && src->kind == MS_E_CALL && ms_own_call_borrows(fn->cx->program, fact, pos)) return true;
  }
  return false;
}

static bool call_borrows_non_temp(LowerFn *fn, const MsExpr *e) {
  const MsCall *c = e != NULL && e->kind == MS_E_CALL ? ms_facts_call(fn->facts, e->id) : NULL;
  return c != NULL && (c->callee.kind == MS_REF_FUNCTION || c->callee.kind == MS_REF_METHOD) &&
         ms_own_result_is_borrowed(fn->cx->program, c->callee.decl.module, c->callee.decl.node) && !call_reads_temporary(fn->facts, e);
}

static bool bind_local_value(LowerFn *fn, uint32_t local, MirTy ty, MirValue value, bool owns) {
  if (fn_drops(fn, ty)) {
    if (owns) fn_own(fn, fn_scope(fn), value);
    if (fn->slots != NULL && local < fn->nvars) fn->slots[local].owns = owns ? 1 : 2;
  }
  mir_b_def_var(&fn->b, fn_local(fn, local, ty), value);
  return !fn->failed;
}

/* ---- destructuring bindings (from lower_parts.c) ---- */

static bool bind_parts(LowerFn *fn, const MsPattern *pattern, MirValue value, bool owned, const MirVar *owner,
                       bool reassignable, bool part_owned, MsTy checked_record) {
  const MirModule *m = fn->cx->module;
  if (pattern->kind == MS_P_NAME) {
    const MsRef *ref = ms_facts_ref(fn->facts, pattern->id);
    if (ref == NULL || ref->kind != MS_REF_LOCAL) return fn_fail(fn, "a bound name has no local");
    const MsTy checked = ms_facts_type(fn->facts, pattern->id);
    if (part_owned && fn_closer_for(fn, ms_facts_closer(fn->facts, pattern->id), checked, false)) {
      return fn_bind_closing(fn, ref->local, checked, value, reassignable);
    }
    const MirTy ty = fn_val_ty(fn, value);
    if (reassignable) {
      if (!mir_needs_drop(m, ty)) return bind_local_value(fn, ref->local, ty, value, false);
      if (ref->local >= fn->nvars) return fn_fail(fn, "a local binding is outside the function's locals");
      const MirValue copy = part_owned ? value : fn_clone(fn, value, ty);
      fn->slots[ref->local].var = mir_b_declare_var(&fn->b, ty, MM_MOVE) + 1;
      mir_b_disown(&fn->b, copy);
      mir_b_def_var(&fn->b, fn->slots[ref->local].var - 1, copy);
      return fn_scope_own_var(fn, fn->slots[ref->local].var - 1, MS_TY_NONE) && !fn->failed;
    }
    if (!part_owned && fn->slots != NULL && ref->local < fn->nvars && mir_needs_drop(m, ty)) fn->slots[ref->local].owns = 2;
    mir_b_def_var(&fn->b, fn_local(fn, ref->local, ty), value);
    return !fn->failed;
  }
  const MirTyData *data = fn_ty_data(fn, fn_val_ty(fn, value));
  if (pattern->kind == MS_P_LIST) {
    MirTy elem_ty = MIR_NONE;
    if (!mir_ty_is_list(m, fn_val_ty(fn, value), &elem_ty)) return fn_fail(fn, "a list pattern binds a list");
    const MirValue len = fn_seq_len(fn, value), names = mir_b_iconst(&fn->b, (int64_t)pattern->u.list.len);
    const MirBlock good = lower_branch_fail(&fn->b, mir_b_icmp(&fn->b, MCC_EQ, len, names), false, true);
    (void)fn_rt_cstr2(fn, "msrt_post_destructure", names, len, MIR_VOID);
    fn_unwind_exit(fn);
    mir_b_switch_to(&fn->b, good);
    for (uint32_t at = 0; at < pattern->u.list.len; at++) {
      const MirValue elem = mir_b_load(&fn->b, fn_seq_addr(fn, value, mir_b_iconst(&fn->b, (int64_t)at), elem_ty), elem_ty);
      if (!bind_parts(fn, pattern->u.list.ptr[at], elem, false, NULL, reassignable, false, MS_TY_NONE)) return false;
    }
    return true;
  }
  if (data->kind != MK_TYPE) return fn_fail(fn, "a field pattern binds a record");
  const MirTypeDef *def = &m->type_defs.ptr[data->id];
  uint32_t single = 0, nwords = 0, *words = lower_mask_words(fn->cx, def->nfields, &single, &nwords);
  bool any_taken = false;
  for (uint32_t at = 0; at < pattern->u.fields.len; at++) {
    const MsPatternField *field = &pattern->u.fields.ptr[at];
    const MsSpan wanted = ms_names_span(fn->cx->program->names, field->name);
    uint32_t found = def->nfields;
    for (uint32_t i = 0; i < def->nfields; i++) if (ms_span_equal(ms_names_span(&m->names, def->fields[i].name), wanted)) found = i;
    if (found == def->nfields) return fn_fail(fn, "a pattern names a field the record does not have");
    MirValue part = mir_b_type_get(&fn->b, value, data->id, found, def->fields[found].ty);
    const bool name = field->pattern->kind == MS_P_NAME, drops = mir_needs_drop(m, def->fields[found].ty);
    const bool closes = owned && name && fn_closer_for(fn, ms_facts_closer(fn->facts, field->pattern->id), ms_facts_type(fn->facts, field->pattern->id), false);
    const bool takes = owned && name && (drops || closes);
    if (takes) {
      if (drops) part = fn_move_out(fn, part, def->fields[found].ty);
      lower_mask_set(words, found);
      any_taken = true;
      if (owner != NULL && !fn_scope_var_moved(fn, *owner, found, checked_record)) owner = NULL;
    }
    if (!bind_parts(fn, field->pattern, part, false, NULL, reassignable, takes, MS_TY_NONE)) return false;
  }
  if (owned && checked_record != MS_TY_NONE && nwords > 0) {
    const uint32_t closed = fn_close_left_fields(fn, value, checked_record, words[0], owner, 0, MIR_NONE, NULL);
    if (closed != words[0]) { words[0] = closed; any_taken = true; }
  }
  if (any_taken && owner == NULL) (void)mir_b_emit1(&fn->b, MOP_Release, value, mir_type_mask_make(fn->cx->module, data->id, words, nwords), MIR_NONE);
  return true;
}

static bool bind_pattern(LowerFn *fn, const MsStmt *stmt) {
  const MirValue source = fn_expr(fn, stmt->u.bind.value, LW_BORROW);
  if (source == MIR_NONE) return false;
  MirVar owner = 0; MirValue taken = MIR_NONE;
  const MsTy cty = ms_facts_type(fn->facts, stmt->u.bind.value->id);
  if (stmt->u.bind.value->kind == MS_E_NAME && fn_closing_move(fn, stmt->u.bind.value, source, &taken)) {
    return bind_parts(fn, stmt->u.bind.pattern, taken, true, NULL, stmt->u.bind.is_mutable, false, cty);
  }
  const MsRef *read = ms_facts_ref(fn->facts, stmt->u.bind.value->id);
  const bool from_var = !stmt->u.bind.is_mutable && fn_owned_local(fn, stmt->u.bind.value, &owner) &&
                        !(read != NULL && read->kind == MS_REF_LOCAL && fn->slots != NULL && read->local < fn->nvars && fn->slots[read->local].owns == 2);
  const bool gives_up = fn_fresh_owner(fn, source) || (stmt->u.bind.value->kind == MS_E_NAME && ms_facts_use(fn->facts, stmt->u.bind.value->id) == MS_USE_MOVE);
  const MsExprKind k = (MsExprKind)stmt->u.bind.value->kind;
  const bool temp = k != MS_E_NAME && k != MS_E_MEMBER && k != MS_E_INDEX && fn_temp_closes(fn, cty) && fn_owns_result(fn, source);
  return bind_parts(fn, stmt->u.bind.pattern, source, stmt->u.bind.is_mutable ? (!from_var && gives_up) : (from_var || fn_fresh_owner(fn, source) || temp),
                    from_var ? &owner : NULL, stmt->u.bind.is_mutable, false, cty);
}

/* ---- `if let` & map probes (from lower_result.c) ---- */

MirValue fn_iflet_test(LowerFn *fn, MirValue value) {
  const MirTy ty = fn_val_ty(fn, value);
  if (fn_ty_data(fn, ty)->is_opt) return mir_b_opt_is_some(&fn->b, value);
  if (lower_result_def(fn->cx->module, ty, NULL)) return mir_b_icmp(&fn->b, MCC_EQ, mir_b_alt_tag(&fn->b, value), mir_b_iconst(&fn->b, OK_CASE));
  return fn_fail_val(fn, "`if` with a binding tests a nullable or a Result");
}

/* `null` reads as the absent case of a nullable: it holds nothing, so a borrowed result can yield it beside places. */
static bool is_null_name(const LowerFn *fn, const MsExpr *expr, const MsRef *ref) {
  return expr->kind == MS_E_NAME && ref != NULL && ref->kind == MS_REF_CASE &&
         ms_ty_is(&fn->cx->program->types, ms_facts_type(fn->facts, expr->id), MS_BUILTIN_Nullable);
}

static bool match_names_places(const LowerFn *fn, const MsExpr *expr) {
  bool yields = false;
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    if (arm->value == NULL) { if (arm->body.len == 0 || arm->body.ptr[arm->body.len - 1]->kind != MS_S_RETURN) return false; continue; }
    const MsExprKind k = (MsExprKind)arm->value->kind;
    const MsRef *ref = (k == MS_E_NAME || k == MS_E_MEMBER) ? ms_facts_ref(fn->facts, arm->value->id) : NULL;
    if (arm->body.len == 0 && is_null_name(fn, arm->value, ref)) continue;
    const bool builds_value = ref != NULL && (ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_METHOD || ref->kind == MS_REF_CASE ||
                                              ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_OPERATION);
    if (arm->body.len != 0 || builds_value || (k != MS_E_NAME && k != MS_E_MEMBER && !fn_is_text_literal(arm->value)) || ms_facts_use(fn->facts, arm->value->id) == MS_USE_MOVE) return false;
    yields = true;
  }
  return yields;
}

static bool lower_bind(LowerFn *fn, const MsStmt *stmt) {
  const MsPattern *pat = stmt->u.bind.pattern;
  if (pat->kind != MS_P_NAME) return bind_pattern(fn, stmt);
  const MsRef *pat_ref = ms_facts_ref(fn->facts, pat->id);
  if (pat_ref != NULL && pat_ref->kind == MS_REF_LOCAL && fn_bind_c_view(fn, pat_ref->local, stmt->u.bind.value)) return !fn->failed;
  if (pat_ref != NULL && pat_ref->kind == MS_REF_LOCAL && (fn_bind_place_call(fn, stmt, pat_ref->local) || fn_bind_var_field(fn, stmt, pat_ref->local) || fn_bind_place_alias(fn, stmt, pat_ref->local))) return !fn->failed;
  if (fn->failed) return false;
  MsExpr *ctr = NULL, *key = NULL;
  const MirTy entry = fn_node_ty(fn, pat->id);
  /* A name for a part of another value that is stored as a borrow: the name is the part's address. */
  if (pat_ref != NULL && pat_ref->kind == MS_REF_LOCAL && fn_borrow_stored(fn, pat_ref->local) &&
      !stmt->u.bind.is_mutable && ms_facts_use(fn->facts, stmt->u.bind.value->id) != MS_USE_MOVE && fn_place_root(stmt->u.bind.value, true, false) != NULL &&
      fn_place_root(stmt->u.bind.value, true, false)->kind == MS_E_NAME) {
    MirValue addr = MIR_NONE;
    if (fn_borrow_address(fn, stmt->u.bind.value, &addr) && fn_bind_address(fn, pat_ref->local, entry, addr)) return !fn->failed;
    if (fn->failed) return false;
  }
  if (stmt->u.bind.is_mutable && fn->slots != NULL && pat_ref != NULL && pat_ref->kind == MS_REF_LOCAL && pat_ref->local < fn->nvars &&
      fn_entry_read_parts(fn, stmt->u.bind.value, &ctr, &key) && fn_ty_data(fn, entry)->kind != MK_VOID && !mir_is_scalar(fn->cx->module, entry)) {
    MirValue addr = MIR_NONE; MirTy ty = MIR_VOID;
    if (fn_place_address(fn, stmt->u.bind.value, &addr, &ty)) {
      fn_slot_set_cell(fn, pat_ref->local, addr, ty, true);
      fn->slots[pat_ref->local].shared = LOWER_SHARED_BORROWED;
      return !fn->failed;
    }
    if (fn->failed) return false;
  }
  const MsExpr *bound = stmt->u.bind.value;
  const MsExprKind kind = (MsExprKind)bound->kind;
  const bool hands_over = kind == MS_E_NAME && fn_slot_hands_over(fn, bound);
  bool borrow = !hands_over && !stmt->u.bind.is_mutable && !(kind == MS_E_MEMBER && bound->u.member.left->kind == MS_E_CALL) &&
                (kind == MS_E_NAME || kind == MS_E_MEMBER || (kind == MS_E_BINARY && bound->op == MS_B_OR &&
                 ((fn_call_never(fn, bound->u.bin.right) && ms_ty_is(&fn->cx->program->types, ms_facts_type(fn->facts, bound->u.bin.left->id), MS_BUILTIN_Nullable)) ||
                  (bound->u.bin.left->kind == MS_E_CALL && fn_call_views_argument(fn, bound->u.bin.left)))) ||
                 (kind == MS_E_MATCH && match_names_places(fn, bound)) || ms_expr_index(bound, &ctr, &key)) &&
                ms_facts_use(fn->facts, bound->id) != MS_USE_MOVE;
  const bool view_var = stmt->u.bind.is_mutable && call_borrows_non_temp(fn, bound) && !fn_var_stores_owned(fn, pat_ref->local);
  const bool from_call = (!stmt->u.bind.is_mutable || view_var) && kind == MS_E_CALL;
  const MsTy bound_ty = ms_facts_type(fn->facts, pat->id);
  const MirTy saved_hint = fn->hint;
  if (kind == MS_E_NAME && bound_ty != MS_TY_NONE && ms_ty_kind(&fn->cx->program->types, bound_ty) == MS_TY_FUNCTION) fn->hint = fn_type(fn, bound_ty);
  fn->moving_field = !borrow && !stmt->u.bind.is_mutable && kind == MS_E_MEMBER ? bound : NULL;
  fn->has_last_receiver = false;
  MirValue value = from_call ? fn_map_get_view(fn, bound) : MIR_NONE;
  if (value != MIR_NONE) borrow = true;
  else if (!fn->failed) value = fn_expr(fn, bound, borrow || from_call ? LW_BORROW : LW_MOVE);
  fn->moving_field = NULL;
  const MsRef *mref = value != MIR_NONE && (bound->kind == MS_E_MEMBER || (bound->kind == MS_E_APPLY && bound->u.apply.left->kind == MS_E_MEMBER)) ? ms_facts_ref(fn->facts, bound->id) : NULL;
  const MsMethodEntry *mentry = mref != NULL && mref->kind == MS_REF_METHOD ? fn_method_entry(fn->cx, mref->decl.module, mref->decl.node) : NULL;
  if (mentry != NULL && fn->nbound_self < MS_COUNT_OF(fn->bound_self)) {
    const uint32_t bs = fn->nbound_self++;
    fn->bound_self[bs].local = pat_ref->local;
    fn->bound_self[bs].receiver = fn->has_last_receiver ? fn->last_receiver : MIR_NONE;
    fn->bound_self[bs].params = &mentry->source->func.params;
    fn->bound_self[bs].vars = fn->has_last_receiver ? fn->last_vars : (LowerSubst){0};
  }
  fn->has_last_receiver = false;
  if (from_call && value != MIR_NONE && fn_is_borrowed_view(fn, value)) {
    const bool temp = call_reads_temporary(fn->facts, bound);
    const MirValue owned = temp ? fn_take_from_temporary(fn, bound, value) : MIR_NONE;
    if (!(owned == MIR_NONE && temp && fn_view_keeps_resource(fn, bound, bound_ty)) && owned == MIR_NONE && temp &&
        fn_closer_for(fn, ms_facts_closer(fn->facts, pat->id), bound_ty, false) && (borrows_call_temporary(fn, bound) || fn_val_drops(fn, value))) {
      value = fn_implicit_clone(fn, value, true);
    } else { borrow = owned == MIR_NONE; value = borrow ? value : owned; }
  }
  fn->hint = saved_hint;
  if (view_var && borrow && value != MIR_NONE) { mir_b_def_var(&fn->b, fn_local(fn, pat_ref->local, fn_val_ty(fn, value)), value); return !fn->failed; }
  if (value == MIR_NONE) return false;
  const MirTy ty = fn_val_ty(fn, value);
  const uint32_t local = pat_ref->local;
  const MsCloser *closer = ms_facts_closer(fn->facts, pat->id);
  MirVar read = 0, alias_of = 0;
  const bool reads_var = borrow && kind == MS_E_NAME && fn_owned_local(fn, bound, &read) && var_owns(fn, read) && mir_b_use_var(&fn->b, read) == value;
  const MirInst *jmade = fn_just_made(fn, value);
  const MsRef *aref = fn_name_fact(fn, bound);
  const bool reads_local = borrow && fn_ty_data(fn, ty)->kind == MK_FN && aref != NULL && aref->kind == MS_REF_LOCAL &&
                           aref->local < fn->nvars && fn->slots[aref->local].var != 0 &&
                           mir_b_use_var(&fn->b, fn->slots[aref->local].var - 1) == value;
  const bool fresh = !reads_var && !reads_local && (hands_over || fn_fresh_owner(fn, value) || (jmade != NULL && jmade->op == MOP_AltNew && jmade->nargs == 0));
  /* An owner that something stores a borrow of lives in a cell, which is the address the borrow holds. */
  const bool lent = !stmt->u.bind.is_mutable && (!borrow || fresh) && fn_borrow_stored(fn, local);
  const bool is_record_cell = fn_ty_data(fn, ty)->kind == MK_TYPE && !mir_ty_is_list(fn->cx->module, ty, NULL) &&
                              !mir_ty_is_map_or_set(fn->cx->module, ty) &&
                              !fn->cx->module->type_defs.ptr[fn_ty_data(fn, ty)->id].bytes;
  const bool in_cell = (stmt->u.bind.is_mutable || lent) && fn->slots != NULL && local < fn->nvars &&
                       (fn->slots[local].shared != 0 || is_record_cell);
  if (in_cell || ((!borrow || fresh) && fn_closer_for(fn, closer, bound_ty, false) && (!fn_drops(fn, ty) || fresh))) {
    return fn_bind_closing_in(fn, fn->bind_scope != 0 ? fn->bind_scope - 1 : fn_scope(fn), local, bound_ty, value, stmt->u.bind.is_mutable);
  }
  if (!stmt->u.bind.is_mutable && aref != NULL && aref->kind == MS_REF_LOCAL && local < fn->nvars && fn->slots[local].var == 0 &&
      fn_drops(fn, ty) && fn_owned_local(fn, bound, &alias_of) && var_owns(fn, alias_of) &&
      mir_b_use_var(&fn->b, alias_of) == value && !fn_closer_for(fn, closer, bound_ty, false) && !fn_stored_after(fn, aref->local, stmt->pos)) {
    fn->slots[local].var = alias_of + 1;
    return !fn->failed;
  }
  const bool owns_fields = fn_leaves_fields(fn, local, ty) && fn_owns_fields(fn, ty, bound_ty);
  const bool fields_leave = !stmt->u.bind.is_mutable && (fresh || (!borrow && !fn_drops(fn, ty))) && owns_fields;
  if (reads_var && !stmt->u.bind.is_mutable && owns_fields && fn->slots[local].var == 0) { fn->slots[local].var = read + 1; return !fn->failed; }
  if ((stmt->u.bind.is_mutable || fields_leave || ((!borrow || fresh) && kind != MS_E_NAME && (fresh || !fn_is_borrowed_view(fn, value)) && fn_narrowed_local(fn, local, ty))) &&
      (fn_drops(fn, ty) || fields_leave)) {
    if (local >= fn->nvars) return fn_fail(fn, "a local binding is outside the function's locals");
    fn->slots[local].var = mir_b_declare_var(&fn->b, ty, MM_MOVE) + 1;
    mir_b_disown(&fn->b, value);
    mir_b_def_var(&fn->b, fn->slots[local].var - 1, value);
    return fn_scope_own_var_in(fn, fn->bind_scope != 0 ? fn->bind_scope - 1 : fn_scope(fn), fn->slots[local].var - 1, fields_leave ? bound_ty : MS_TY_NONE) && !fn->failed;
  }
  if (fn->slots != NULL && local < fn->nvars && !stmt->u.bind.is_mutable && fn_drops(fn, ty)) fn->slots[local].owns = (!borrow || fresh) ? 1 : 2;
  if (!stmt->u.bind.is_mutable && local < fn->nvars && fn->slots[local].var == 0 && fn_drops(fn, ty)) fn->slots[local].var = mir_b_declare_single(&fn->b, ty, MM_BORROW) + 1;
  if (fn->bind_scope != 0 && fresh && !stmt->u.bind.is_mutable && fn_drops(fn, ty)) { mir_b_disown(&fn->b, value); fn_own(fn, fn->bind_scope - 1, value); }
  mir_b_def_var(&fn->b, fn_local(fn, local, ty), value);
  return !fn->failed;
}

typedef struct NameRead { const MsFacts *facts; uint32_t local; bool found; } NameRead;
static void name_read_expr(void *ctx, const MsExpr *e) {
  NameRead *s = ctx;
  const MsRef *r = !s->found && e->kind == MS_E_NAME ? ms_facts_ref(s->facts, e->id) : NULL;
  s->found |= r != NULL && r->kind == MS_REF_LOCAL && r->local == s->local;
}

static bool lower_assign(LowerFn *fn, const MsStmt *stmt) {
  if (stmt->u.assign.member_target) return fn_assign_member(fn, stmt);
  const MsRef *ref = ms_facts_ref(fn->facts, stmt->u.assign.target != NULL ? stmt->u.assign.target->id : stmt->id);
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->slots[ref->local].c_view != MIR_VOID) {
    const MirValue value = fn_expr(fn, stmt->u.assign.value, LW_BORROW);
    return value != MIR_NONE && fn_c_view_assign(fn, ref->local, value) && !fn->failed;
  }
  const MsName assigned = stmt->u.assign.target != NULL && stmt->u.assign.target->kind == MS_E_NAME ? stmt->u.assign.target->u.sym : stmt->u.assign.name;
  bool resource = false;
  if (fn_closing_at(fn, ref, assigned) != UINT32_MAX) {
    MirValue opt_taken = MIR_NONE;
    if (!fn_take_opt_field(fn, stmt, ref, assigned, 0, &opt_taken) || opt_taken != MIR_NONE) return opt_taken != MIR_NONE;
    const MsTy tty = ms_facts_type(fn->facts, stmt->u.assign.target != NULL ? stmt->u.assign.target->id : stmt->id);
    NameRead nr = {fn->facts, ref != NULL ? ref->local : 0, false};
    if (ref != NULL && ref->kind == MS_REF_LOCAL && stmt->u.assign.value != NULL) ms_walk_expr(&(const MsVisitor){.ctx = &nr, .expr = name_read_expr}, stmt->u.assign.value);
    const bool gave_up = nr.found && fn_cell_gives_up(fn, ref, assigned, tty);
    fn->nmoved_names = 0;
    const MirValue value = fn_expr(fn, stmt->u.assign.value, LW_MOVE);
    if (gave_up) {
      if (value == MIR_NONE) { fn->cell_old_at = 0; return false; }
      mir_b_disown(&fn->b, value);
      fn_cell_takes_back(fn, ref, assigned, value);
      return !fn->failed;
    }
    return value != MIR_NONE && fn_closing_assign(fn, ref, assigned, tty, value, &resource);
  }
  MirVar var = 0;
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->slots[ref->local].var != 0) var = fn->slots[ref->local].var - 1;
  else if (ref != NULL && ref->kind == MS_REF_PARAM) var = fn->param_vars[ref->local];
  else return fn_fail(fn, "an assignment does not name a local");
  /* An assignment inside the value (a block arm) refills a binding of its own, so this one's state is put back. */
  const MirVar outer_var = fn->refilling_var;
  const MirValue outer_hole = fn->refill_hole;
  fn->nmoved_names = 0; fn->refilling_var = var + 1; fn->refill_hole = MIR_NONE;
  MirValue adv = MIR_NONE;
  if (!fn_take_opt_field(fn, stmt, ref, assigned, var, &adv)) return false;
  if (adv != MIR_NONE) { fn->refilling_var = outer_var; fn->refill_hole = outer_hole; mir_b_def_var(&fn->b, var, adv); return !fn->failed; }
  const MsExpr *stored = stmt->u.assign.value;
  const MirValue value = fn_expr(fn, stored, !var_owns(fn, var) && call_borrows_non_temp(fn, stored) ? LW_BORROW : LW_MOVE);
  const MirValue hole = fn->refill_hole;
  fn->refilling_var = outer_var; fn->refill_hole = outer_hole;
  if (value == MIR_NONE) return false;
  if (var_owns(fn, var)) {
    const MirValue old = mir_b_use_var(&fn->b, var);
    mir_b_disown(&fn->b, value);
    if (hole != MIR_NONE) { /* a `var` parameter that left in the value: the hole, or it joined with the value */
      if (old == hole) mir_b_forget(&fn->b, old);
      else mir_b_drop(&fn->b, old);
    } else if (!fn_was_moved(fn, old) && !fn_discard_replaced(fn, ms_facts_type(fn->facts, stmt->u.assign.target != NULL ? stmt->u.assign.target->id : stmt->id), old)) return false;
  }
  mir_b_def_var(&fn->b, var, value);
  return !fn->failed;
}

/* ---- `match` (absorbed from lower_match.c) ---- */

/* `return value`, or the same for each arm of `return match ...`. */
static bool lower_return_value(LowerFn *fn, const MsExpr *expr, MsPos pos);

typedef struct Match {
  MirValue scrutinee;
  MsTy checked;
  MirTy ty;
  uint8_t kind;
  MirVar result;
  bool has_result, borrows, joined, consumed, owned_resource, is_opt, returns;
  MirBlock join;
  const MsRef *last_ref;
  MirValue addr; /* in a function that returns an address: where the subject lives, so a case field can be an address */
} Match;

static bool arm_case(const LowerFn *fn, const Match *m, const MsArm *arm, uint32_t *index) {
  if (m->is_opt) {
    if (arm->bare) { *index = 1; return true; }
    const MsExpr *p = arm->path;
    if (p == NULL || (p->kind != MS_E_NAME && p->kind != MS_E_MEMBER)) return false;
    const MsSpan t = ms_names_span(fn->cx->program->names, p->kind == MS_E_MEMBER ? p->u.member.name : p->u.sym);
    if (ms_span_is_text(t, "null") || ms_span_is_text(t, "some")) { *index = ms_span_is_text(t, "some") ? 1 : 0; return true; }
    return false;
  }
  const MsRef *ref = ms_facts_ref(fn->facts, arm->id);
  if (ref == NULL || ref->kind != MS_REF_CASE) return false;
  *index = ref->index;
  return true;
}

static MsTy payload_type(const LowerFn *fn, const Match *m, uint32_t kase, uint32_t at) {
  MsCheckProgram *p = fn->cx->program;
  const MsTyTable *types = &p->types;
  if (ms_ty_is(types, m->checked, MS_BUILTIN_Nullable)) {
    return at == 0 && ms_ty_arg_count(types, m->checked) > 0 ? ms_ty_args(types, m->checked)[0] : MS_TY_NONE;
  }
  const MsDef *def = ms_check_def_of(p, m->checked);
  return def != NULL && ms_ty_kind(types, m->checked) == MS_TY_ALTERNATIVE && kase < def->cases.len && at < def->cases.ptr[kase].fields.len
         ? ms_check_part_type(p, m->checked, def, def->cases.ptr[kase].fields.ptr[at].ty) : MS_TY_NONE;
}

static void bind_taken_field(LowerFn *fn, const MsArm *arm, uint32_t local, uint32_t at, MirValue val, MirTy fty, MsTy payload, bool closes_rest, bool allow_var_leaves) {
  const bool leaves = payload != MS_TY_NONE && fn_leaves_fields(fn, local, fty) && (!allow_var_leaves || fn->slots[local].var == 0);
  const bool names_res = closes_rest && payload != MS_TY_NONE && fn_temp_closes(fn, payload) && lower_part_close(fn->cx, payload) != MIR_NONE && !leaves;
  const MsRef *ref = ms_facts_ref(fn->facts, arm->id);
  const MsCloser *closer = ms_facts_closer(fn->facts, arm->id);
  const bool arm_closes = payload != MS_TY_NONE && closer != NULL && ref != NULL && closer->local == ref->local + at && fn_closer_for(fn, closer, payload, false);
  if (names_res || arm_closes) { (void)fn_bind_closing(fn, local, payload, val, false); return; }
  if (allow_var_leaves && leaves) {
    fn->slots[local].var = mir_b_declare_var(&fn->b, fty, MM_MOVE) + 1;
    mir_b_def_var(&fn->b, fn->slots[local].var - 1, val);
    (void)fn_scope_own_var(fn, fn->slots[local].var - 1, payload);
    return;
  }
  fn_own_if_drop(fn, val);
  mir_b_def_var(&fn->b, fn_local(fn, local, fty), val);
}

static void take_payload(LowerFn *fn, const Match *m, const MsArm *arm, uint32_t kase, bool closes_rest) {
  const MsRef *ref = ms_facts_ref(fn->facts, arm->id);
  mir_b_disown(&fn->b, m->scrutinee);
  if (m->is_opt) {
    const MirTy elem = fn_ty_data(fn, m->ty)->elem;
    bind_taken_field(fn, arm, ref->local, 0, mir_b_opt_unbox(&fn->b, m->scrutinee, elem), elem, payload_type(fn, m, 1, 0), closes_rest, false);
    return;
  }
  const uint32_t id = fn_ty_data(fn, m->ty)->id;
  const MirCaseDef *def = &fn->cx->module->alts.ptr[id].cases[kase];
  uint32_t mask = 0;
  for (uint32_t at = 0; at < arm->bindings.len && at < def->nfields; at++) {
    if (closes_rest && lower_name_is(fn->cx, arm->bindings.ptr[at].name, "_")) continue;
    mask |= UINT32_C(1) << at;
    bind_taken_field(fn, arm, ref->local + at, at, mir_b_alt_take(&fn->b, m->scrutinee, id, kase, at, def->fields[at].ty),
                     def->fields[at].ty, payload_type(fn, m, kase, at), closes_rest, true);
  }
  for (uint32_t i = def->nfields; closes_rest && i > 0; i--) {
    const uint32_t at = i - 1;
    const MsTy payload = payload_type(fn, m, kase, at);
    if ((mask & (UINT32_C(1) << at)) != 0 || payload == MS_TY_NONE || !fn_temp_closes(fn, payload) || lower_part_close(fn->cx, payload) == MIR_NONE) continue;
    mask |= UINT32_C(1) << at;
    lower_close_check(&fn->b, mir_b_call1(&fn->b, lower_part_close(fn->cx, payload), mir_b_alt_take(&fn->b, m->scrutinee, id, kase, at, def->fields[at].ty)));
  }
  mir_b_alt_release(&fn->b, m->scrutinee, id, kase, mask);
}

static bool lower_arm(LowerFn *fn, Match *m, const MsArm *arm) {
  uint32_t kase = 0;
  const bool named = m->kind == MK_IFACE ? false : arm_case(fn, m, arm, &kase);
  (void)fn_scope_begin(fn);
  const MsRef *aref = ms_facts_ref(fn->facts, arm->id);
  if (m->kind == MK_IFACE && aref != NULL && aref->kind == MS_REF_TYPE) {
    const MirTy ty = fn_node_ty(fn, arm->id);
    (void)bind_local_value(fn, aref->local, ty, mir_b_load(&fn->b, mir_b_emit1(&fn->b, MOP_Leaf, m->scrutinee, mir_imm_kind(MWD_DATA), MIR_PTR), ty), false);
  }
  const MirValue viewed = m->scrutinee;
  MirValue owned = MIR_NONE;
  if (!m->borrows && m->last_ref != NULL && fn_closing_take(fn, m->last_ref, viewed, &owned)) {
    m->scrutinee = owned;
    if (named && arm->bindings.len > 0 && !(m->is_opt && kase != 1)) take_payload(fn, m, arm, kase, true);
    else lower_close_check(&fn->b, mir_b_call1(&fn->b, lower_part_close(fn->cx, m->checked), owned));
  } else if (named && arm->bindings.len > 0) {
    const bool takes_all = m->owned_resource && (m->is_opt || arm->bindings.len == fn->cx->module->alts.ptr[fn_ty_data(fn, m->ty)->id].cases[kase].nfields);
    if (!m->borrows && (m->consumed || takes_all) && !(m->is_opt && kase != 1)) {
      take_payload(fn, m, arm, kase, false);
    } else if (m->is_opt && kase == 1) {
      const MsTyTable *types = &fn->cx->program->types;
      const bool whole = m->checked != MS_TY_NONE && ms_ty_arg_count(types, m->checked) == 1 && fn_type(fn, ms_ty_args(types, m->checked)[0]) == m->ty;
      const MirTy elem = whole ? m->ty : fn_ty_data(fn, m->ty)->elem;
      (void)bind_local_value(fn, aref->local, elem, whole ? m->scrutinee : mir_b_opt_get(&fn->b, m->scrutinee, elem), false);
    } else if (!m->is_opt) {
      const uint32_t id = fn_ty_data(fn, m->ty)->id;
      const MirCaseDef *def = &fn->cx->module->alts.ptr[id].cases[kase];
      for (uint32_t at = 0; at < arm->bindings.len && at < def->nfields; at++) {
        if (fn_bind_address(fn, aref->local + at, def->fields[at].ty, m->addr == MIR_NONE ? MIR_NONE : mir_b_ptr_alt(&fn->b, m->addr, id, kase, at))) continue;
        (void)bind_local_value(fn, aref->local + at, def->fields[at].ty, mir_b_alt_get(&fn->b, m->scrutinee, id, kase, at, def->fields[at].ty), false);
      }
    }
  }
  m->scrutinee = viewed;
  bool ok = fn_stmts(fn, arm->body);
  if (!fn->terminated && arm->value != NULL && m->returns) {
    ok = ok && lower_return_value(fn, arm->value, arm->pos);
  } else if (!fn->terminated && arm->value != NULL) {
    const MirValue val = fn_expr(fn, arm->value, m->borrows ? LW_BORROW : LW_MOVE);
    ok = ok && val != MIR_NONE;
    if (m->has_result && val != MIR_NONE) { if (!m->borrows) fn_disown_if_drop(fn, val); mir_b_def_var(&fn->b, m->result, val); }
  }
  const bool active = !fn->terminated;
  fn_scope_finish(fn);
  if (active) { mir_b_jmp(&fn->b, m->join); m->joined = true; }
  return ok;
}

/* Whether a name some arm binds out of the subject is stored as a borrow, so the arms name the subject's parts by address. */
static bool arm_borrow_stored(const LowerFn *fn, const MsExpr *expr) {
  for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) {
    const MsArm *one = expr->u.match.arms.ptr[arm];
    const MsRef *ref = ms_facts_ref(fn->facts, one->id);
    for (uint32_t at = 0; ref != NULL && (ref->kind == MS_REF_CASE || ref->kind == MS_REF_TYPE) && at < one->bindings.len; at++) {
      if (fn_borrow_stored(fn, ref->local + at)) return true;
    }
  }
  return false;
}

MirValue fn_match(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  const MsExpr *subj = expr->u.match.scrutinee;
  const bool takes = subj->kind == MS_E_UNARY && subj->op == MS_U_TRY && subj->u.bin.left->kind == MS_E_CALL;
  const bool hands_on = subj->kind == MS_E_NAME && fn_is_last(fn, subj->id) && fn_is_narrowed(fn, subj);
  Match m = {.scrutinee = fn_expr(fn, subj, takes || hands_on ? LW_MOVE : LW_BORROW)};
  if (m.scrutinee == MIR_NONE) return MIR_NONE;
  const MirInst *made = takes ? fn_just_made(fn, m.scrutinee) : NULL;
  if (made != NULL && made->op == MOP_AltTake) fn_own_if_drop(fn, m.scrutinee);
  m.ty = fn_val_ty(fn, m.scrutinee);
  m.checked = fn_node_checked(fn, subj->id);
  m.kind = fn_ty_data(fn, m.ty)->kind;
  m.is_opt = fn_ty_data(fn, m.ty)->is_opt;
  m.addr = MIR_NONE;
  if (fn->place && m.kind == MK_ALT && !m.is_opt) (void)fn_result_address(fn, subj, &m.addr);
  else if (m.kind == MK_ALT && !m.is_opt && arm_borrow_stored(fn, expr)) (void)fn_borrow_address(fn, subj, &m.addr);
  const bool alt_or_opt = m.kind == MK_ALT, last_owner = subj->kind == MS_E_NAME && fn_is_last(fn, subj->id);
  m.consumed = alt_or_opt && ((subj->kind == MS_E_NAME && ((ms_facts_use(fn->facts, subj->id) == MS_USE_MOVE && !ms_check_holds_resource(fn->cx->program, ms_facts_type(fn->facts, subj->id))) ||
                (last_owner && !ms_check_holds_resource(fn->cx->program, m.checked)))) || ((subj->kind == MS_E_CALL || takes) && fn_fresh_owner(fn, m.scrutinee)));
  m.owned_resource = alt_or_opt && !m.consumed && subj->kind == MS_E_NAME && ms_facts_use(fn->facts, subj->id) == MS_USE_MOVE;
  if (alt_or_opt && !m.consumed && last_owner && m.checked != MS_TY_NONE && ms_check_holds_resource(fn->cx->program, m.checked) && lower_part_close(fn->cx, m.checked) != MIR_NONE) {
    m.last_ref = ms_facts_ref(fn->facts, subj->id);
  }
  if (alt_or_opt && !m.consumed && subj->kind == MS_E_CALL && fn->temps && m.checked != MS_TY_NONE && fn_temp_closes(fn, m.checked) && fn_type(fn, m.checked) == m.ty && fn_owns_result(fn, m.scrutinee)) {
    m.scrutinee = fn_own_temporary(fn, m.checked, m.scrutinee);
  }
  MirValue taken = MIR_NONE;
  if (alt_or_opt && subj->kind == MS_E_NAME && (fn_closing_move(fn, subj, m.scrutinee, &taken) || (m.consumed && fn_closing_take(fn, ms_facts_ref(fn->facts, subj->id), m.scrutinee, &taken)))) {
    m.scrutinee = taken; m.consumed = true;
  }
  const bool literal = m.ty == MIR_INT || m.ty == MIR_UINT8 || m.ty == MIR_BOOL || m.ty == MIR_STR;
  if (!alt_or_opt && m.kind != MK_IFACE && !literal) return fn_fail_val(fn, "`match` over this type is not lowered yet");
  const uint32_t narms = expr->u.match.arms.len;
  MirBlock *blocks = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirBlock, narms + 1);
  const MsTy result = ms_facts_type(fn->facts, expr->id);
  const MirTy rty = result == MS_TY_NONE ? MIR_VOID : fn_type(fn, result);
  m.returns = fn->return_match == expr;
  if (m.returns) fn->return_match = NULL;
  m.has_result = rty != MIR_VOID && !m.returns;
  m.borrows = want == LW_BORROW && m.has_result && match_names_places(fn, expr);
  m.result = m.has_result ? mir_b_declare_var(&fn->b, rty, m.borrows ? MM_BORROW : MM_MOVE) : 0;
  m.join = mir_b_new_block(&fn->b);
  for (uint32_t i = 0; i < narms; i++) blocks[i] = mir_b_new_block(&fn->b);
  bool ok = true;
  MirBlock fallback = MIR_NONE;
  if (m.kind == MK_IFACE || literal) {
    for (uint32_t i = 0; i < narms; i++) {
      const MsArm *arm = expr->u.match.arms.ptr[i];
      const MsRef *aref = ms_facts_ref(fn->facts, arm->id);
      const bool lit = arm->path != NULL && (arm->path->kind == MS_E_NUMBER || arm->path->kind == MS_E_BOOL || arm->path->kind == MS_E_TEXT || (arm->path->kind == MS_E_UNARY && arm->path->op == MS_U_NEG));
      if (m.kind == MK_IFACE ? (aref == NULL || aref->kind != MS_REF_TYPE) : !lit) { if (fallback == MIR_NONE) fallback = blocks[i]; continue; }
      MirValue same;
      if (m.kind == MK_IFACE) {
        const uint32_t vt = lower_vtable(fn->cx, &fn->subst, ms_facts_type(fn->facts, arm->id), m.checked);
        if (vt == MIR_NONE) return fn_fail_val(fn, "a value cannot be viewed as this interface: a method of the interface has no body for its type");
        same = mir_b_emit1(&fn->b, MOP_IfaceIs, m.scrutinee, (MirImm){.tag = MI_VTABLE, .a = vt}, MIR_BOOL);
      } else {
        const MirValue l = fn_expr(fn, arm->path, LW_BORROW);
        if (l == MIR_NONE) return MIR_NONE;
        same = m.ty == MIR_STR ? fn_compare_values(fn, MS_B_EQ, m.scrutinee, l) : mir_b_icmp(&fn->b, MCC_EQ, m.scrutinee, l);
      }
      const MirBlock next = mir_b_new_block(&fn->b);
      mir_b_cond(&fn->b, same, blocks[i], next);
      fn_enter(fn, next);
    }
    if (fallback == MIR_NONE) mir_b_unreachable(&fn->b); else mir_b_jmp(&fn->b, fallback);
  } else {
    MirCase *cases = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirCase, narms + 1);
    uint32_t ncases = 0;
    for (uint32_t i = 0; i < narms; i++) {
      uint32_t k = 0;
      if (arm_case(fn, &m, expr->u.match.arms.ptr[i], &k)) cases[ncases++] = (MirCase){(int64_t)k, {blocks[i], NULL, 0}};
      else if (fallback == MIR_NONE) fallback = blocks[i];
    }
    const MirValue tag = m.is_opt ? mir_b_select(&fn->b, mir_b_opt_is_some(&fn->b, m.scrutinee), mir_b_iconst(&fn->b, 1), mir_b_iconst(&fn->b, 0)) : mir_b_alt_tag(&fn->b, m.scrutinee);
    const MirBlock none = fallback == MIR_NONE ? mir_b_new_block(&fn->b) : fallback;
    mir_b_switch(&fn->b, tag, cases, ncases, none);
    if (fallback == MIR_NONE) { fn_enter(fn, none); mir_b_unreachable(&fn->b); }
  }
  for (uint32_t i = 0; i < narms && ok; i++) { fn_enter(fn, blocks[i]); ok = lower_arm(fn, &m, expr->u.match.arms.ptr[i]); }
  fn_enter(fn, m.join);
  if (!ok) return MIR_NONE;
  if (!m.joined) { const MirValue u = mir_b_unit(&fn->b); mir_b_unreachable(&fn->b); fn->terminated = true; return u; }
  if (!m.has_result) return mir_b_unit(&fn->b);
  const MirValue joined = mir_b_use_var(&fn->b, m.result);
  if (!m.borrows) fn_own_if_drop(fn, joined);
  return joined;
}

/* ---- control-flow & statement driver ---- */

static bool lower_block(LowerFn *fn, MsStmts stmts) {
  (void)fn_scope_begin(fn);
  const bool ok = fn_stmts(fn, stmts);
  fn_scope_finish(fn);
  return ok;
}

static bool lower_return(LowerFn *fn, const MsStmt *stmt) {
  if (stmt->u.expr != NULL && stmt->u.expr->kind == MS_E_MATCH) {
    fn->return_match = stmt->u.expr;
    const MirValue done = fn_expr(fn, stmt->u.expr, LW_MOVE);
    fn->return_match = NULL;
    return done != MIR_NONE && !fn->failed;
  }
  return lower_return_value(fn, stmt->u.expr, stmt->pos);
}

static bool lower_return_value(LowerFn *fn, const MsExpr *expr, MsPos pos) {
  MirValue val = MIR_NONE;
  if (fn->place) {
    /* A part with no bytes (`Void`) has no address to give: the reader loads nothing from it. */
    if (expr != NULL && fn_ty_data(fn, fn_node_ty(fn, expr->id))->kind == MK_VOID) val = fn_expr(fn, expr, LW_BORROW) == MIR_NONE ? MIR_NONE : mir_b_ptr_null(&fn->b);
    else if (expr == NULL || !fn_result_address(fn, expr, &val)) return fn_fail(fn, "a `&` result at %u:%u is not a part with an address", pos.line, pos.column);
    if (val == MIR_NONE) return false;
    fn_scope_unwind(fn, 0);
    mir_b_ret(&fn->b, val);
    fn->terminated = true;
    return !fn->failed;
  }
  if (expr != NULL && fn_returns_view(fn) && fn_return_view(fn, expr, &val)) {
    if (fn->terminated || val == MIR_NONE) return !fn->failed;
    mir_b_disown(&fn->b, val);
  } else if (expr != NULL) {
    if (fn->returns_borrow) val = fn_expr(fn, expr, LW_BORROW);
    else if (fn->returns_view) {
      const MsExpr *e = expr;
      const bool p = e->kind == MS_E_NAME || e->kind == MS_E_MEMBER || e->kind == MS_E_INDEX;
      if (p && ms_facts_use(fn->facts, e->id) == MS_USE_MOVE && !fn_names_borrowed_place(fn, e)) val = fn_expr(fn, e, LW_MOVE);
      else {
        val = fn_expr(fn, e, LW_BORROW);
        if (val != MIR_NONE && !fn->terminated && !fn_fresh_owner(fn, val)) {
          val = fn_val_kind(fn, val) == MK_IFACE ? fn_emit1(fn, MOP_IfaceOwn, val, mir_imm_none(), fn_val_ty(fn, val))
                : fn_val_drops(fn, val) ? fn_implicit_clone(fn, val, true) : val;
        }
      }
    } else val = fn_expr(fn, expr, LW_MOVE);
    if (fn->terminated) return !fn->failed;
    if (val == MIR_NONE) return false;
    mir_b_disown(&fn->b, val);
  }
  val = fn_result_wrap(fn, val);
  MirVar ret = 0;
  const bool hands_on = expr != NULL && expr->kind == MS_E_NAME && val != MIR_NONE &&
                        ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE && fn_owned_local(fn, expr, &ret) && mir_b_use_var(&fn->b, ret) == val;
  if (hands_on) fn_scope_var_released(fn, ret, true);
  fn_scope_unwind(fn, 0);
  if (hands_on) fn_scope_var_released(fn, ret, false);
  mir_b_ret(&fn->b, val == MIR_NONE ? fn_default_result(fn) : val);
  fn->terminated = true;
  return !fn->failed;
}

static bool lower_if(LowerFn *fn, const MsStmt *stmt) {
  MsExpr *pl = NULL, *pk = NULL;
  const bool probes = fn_probe_parts(fn, stmt, &pl, &pk);
  const MsExpr *cnd = stmt->u.branch.cond;
  bool owns = !probes && stmt->u.branch.binding != NULL && !(stmt->u.branch.is_mutable && cnd->kind != MS_E_CALL) &&
              stmt->u.branch.binding->kind == MS_P_NAME &&
              (cnd->kind == MS_E_CALL || (cnd->kind == MS_E_UNARY && cnd->op == MS_U_TRY && cnd->u.bin.left->kind == MS_E_CALL) ||
               (cnd->kind == MS_E_NAME && (ms_facts_use(fn->facts, cnd->id) == MS_USE_MOVE || fn_is_last(fn, cnd->id))));
  const bool from_call = cnd->kind == MS_E_CALL;
  MirValue entry = MIR_NONE, cond = MIR_NONE, part_cell = MIR_NONE;
  MirTy ety = MIR_VOID;
  if (probes) {
    const MirValue ctr = fn_expr(fn, pl, LW_BORROW);
    if (ctr == MIR_NONE || (entry = fn_entry_address(fn, ctr, pk, &ety)) == MIR_NONE) return false;
    cond = mir_b_not(&fn->b, mir_b_ptr_is_null(&fn->b, entry));
  } else {
    const bool scoped = stmt->u.branch.binding == NULL && !fn->temps && fn_expr_has_temporary(fn, cnd);
    if (scoped) { (void)fn_scope_begin(fn); fn->temps = true; }
    MirValue tested = MIR_NONE;
    const bool named = stmt->u.branch.binding != NULL && stmt->u.branch.binding->kind == MS_P_NAME && !stmt->u.branch.is_mutable;
    if (named && fn_if_part(fn, cnd, &tested, &part_cell)) owns = false;
    else if (!fn->failed) tested = fn_expr(fn, cnd, owns && !from_call ? LW_MOVE : LW_BORROW);
    if (scoped) { fn->temps = false; fn_scope_finish(fn); }
    if (owns && from_call && tested != MIR_NONE && fn_is_borrowed_view(fn, tested)) {
      const MirValue taken = fn_take_from_temporary(fn, cnd, tested);
      owns = taken != MIR_NONE;
      if (owns) { tested = taken; fn_own_if_drop(fn, tested); }
    }
    if (owns && cnd->kind == MS_E_NAME && tested != MIR_NONE) fn_own_result(fn, tested);
    cond = stmt->u.branch.binding != NULL && tested != MIR_NONE ? fn_iflet_test(fn, tested) : tested;
    entry = tested;
  }
  if (fn->terminated) return !fn->failed;
  if (cond == MIR_NONE) return false;
  const MirBlock then = mir_b_new_block(&fn->b), els = mir_b_new_block(&fn->b), join = mir_b_new_block(&fn->b);
  mir_b_cond_seal(&fn->b, cond, then, els);
  fn_switch_to(fn, then);
  (void)fn_scope_begin(fn);
  if (probes) {
    const MsRef *ref = ms_facts_ref(fn->facts, stmt->u.branch.binding->id);
    if (stmt->u.branch.binding->kind != MS_P_NAME || ref == NULL || ref->kind != MS_REF_LOCAL) return fn_fail(fn, "only a name can be bound by `if` for now");
    const MirVar var = fn_local(fn, ref->local, ety);
    mir_b_def_var(&fn->b, var, mir_b_load_or_take(&fn->b, entry, ety, fn_drops(fn, ety)));
    FN_PUSH(fn, fn->writebacks, fn->nwritebacks, fn->writebacks_cap, ((LowerWriteback){var, entry, ety, fn->nopen, fn->nouter, NULL}));
    if (fn->failed) return false;
  } else if (stmt->u.branch.binding != NULL) {
    const MsPattern *pat = stmt->u.branch.binding;
    const MsRef *ref = ms_facts_ref(fn->facts, pat->id);
    if (pat->kind != MS_P_NAME || ref == NULL || ref->kind != MS_REF_LOCAL) return fn_fail(fn, "only a name can be bound by `if` for now");
    const MirTy vty = fn_val_ty(fn, entry);
    const MsTy bound = ms_facts_type(fn->facts, pat->id);
    if (part_cell != MIR_NONE && fn_if_part_bound(fn, ref->local, vty, part_cell)) {
    } else if (fn_ty_data(fn, vty)->is_opt && bound != MS_TY_NONE && fn_type(fn, bound) == vty) {
      if (owns) mir_b_disown(&fn->b, entry);
      if (!bind_local_value(fn, ref->local, vty, entry, owns)) return false;
    } else {
      if (owns && !fn_owns_result(fn, entry)) owns = false;
      MirTy pty = MIR_VOID;
      if (owns) {
        const MirValue payload = fn_take_payload(fn, entry, &pty);
        const MsCloser *closer = ms_facts_closer(fn->facts, pat->id);
        if (!(fn_closer_for(fn, closer, bound, false)
                  ? fn_bind_closing(fn, ref->local, bound, payload, closer != NULL && (closer->flags & MS_CLOSER_VAR) != 0)
                  : bind_local_value(fn, ref->local, pty, payload, true))) return false;
      } else {
        const MirTyData *d = fn_ty_data(fn, vty);
        const MirValue payload = d->is_opt ? mir_b_opt_get(&fn->b, entry, (pty = d->elem))
                                                   : mir_b_alt_get(&fn->b, entry, d->id, OK_CASE, 0, (pty = fn->cx->module->alts.ptr[d->id].cases[OK_CASE].nfields > 0 ? fn->cx->module->alts.ptr[d->id].cases[OK_CASE].fields[0].ty : MIR_VOID));
        if (!bind_local_value(fn, ref->local, pty, payload, false)) return false;
      }
    }
  }
  bool ok = fn_stmts(fn, stmt->u.branch.body);
  if (probes) fn_probe_end(fn, !fn->terminated);
  fn_scope_finish(fn);
  const bool then_ended = fn->terminated;
  if (!then_ended) mir_b_jmp(&fn->b, join);
  fn_switch_to(fn, els);
  ok = lower_block(fn, stmt->u.branch.else_body) && ok;
  const bool else_ended = fn->terminated;
  if (!else_ended) mir_b_jmp(&fn->b, join);
  fn_enter(fn, join);
  fn->terminated = then_ended && else_ended;
  if (fn->terminated) mir_b_unreachable(&fn->b);
  return ok;
}

static bool lower_stmt(LowerFn *fn, const MsStmt *stmt) {
  fn->stmt_loc = fn_loc(fn, stmt->pos);
  mir_b_set_loc(&fn->b, fn->stmt_loc);
  fn->npresolved = 0;
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_BIND: return lower_bind(fn, stmt);
  case MS_S_ASSIGN: return lower_assign(fn, stmt);
  case MS_S_CALL: {
    const MirValue v = fn_expr(fn, stmt->u.expr, LW_BORROW);
    if (v == MIR_NONE) return !fn->failed;
    if (stmt == fn->sink_stmt && fn_val_ty(fn, v) != MIR_VOID) fn_bench_sink(fn, v);
    const MsTy c = fn_node_checked(fn, stmt->u.expr->id);
    if (stmt->u.expr->kind == MS_E_CALL && c != MS_TY_NONE && ((!fn_val_drops(fn, v) && !fn_is_borrowed_view(fn, v)) || fn_fresh_owner(fn, v)) && fn_temp_closes(fn, c)) {
      (void)fn_own_temporary(fn, c, v);
    }
    return !fn->failed;
  }
  case MS_S_RETURN: return lower_return(fn, stmt);
  case MS_S_BREAK: case MS_S_CONTINUE: {
    if (fn->nloops == 0) return fn_fail(fn, "`break` or `continue` outside a loop");
    const LowerLoop l = fn->loops[fn->nloops - 1];
    fn_scope_unwind(fn, l.depth);
    mir_b_jmp(&fn->b, stmt->kind == MS_S_BREAK ? l.break_to : l.continue_to);
    fn->terminated = true;
    return !fn->failed;
  }
  case MS_S_IF: return lower_if(fn, stmt);
  case MS_S_WHILE: {
    const MirBlock head = mir_b_new_block(&fn->b), body = mir_b_new_block(&fn->b), done = mir_b_new_block(&fn->b);
    mir_b_jmp(&fn->b, head);
    fn_switch_to(fn, head);
    (void)fn_scope_begin(fn);
    const bool saved = fn->temps;
    fn->temps = saved || fn_expr_has_temporary(fn, stmt->u.loop.cond);
    const MirValue cond = fn_expr(fn, stmt->u.loop.cond, LW_BORROW);
    fn->temps = saved;
    if (cond == MIR_NONE) return false;
    fn_scope_end(fn);
    mir_b_cond(&fn->b, cond, body, done);
    fn_enter(fn, body);
    fn_loop_push(fn, done, head);
    const bool ok = lower_block(fn, stmt->u.loop.body);
    fn->nloops--;
    if (!fn->terminated) mir_b_jmp(&fn->b, head);
    mir_b_seal_block(&fn->b, head);
    fn_enter(fn, done);
    return ok;
  }
  case MS_S_FOR: return fn_for(fn, stmt);
  }
  return fn_fail(fn, "unknown statement");
}

bool fn_stmts(LowerFn *fn, MsStmts stmts) {
  for (uint32_t i = 0; i < stmts.len && !fn->terminated; i++) {
    const MsStmt *stmt = stmts.ptr[i];
    bool keeps = false;
    const MsTy disc = stmt->kind == MS_S_CALL && stmt->u.expr->kind == MS_E_CALL && fn->slots != NULL ? fn_node_checked(fn, stmt->u.expr->id) : MS_TY_NONE;
    if (fn->temps || (!((disc != MS_TY_NONE && fn_temp_closes(fn, disc)) || fn_stmt_has_temporary(fn, stmt, &keeps)))) {
      if (!lower_stmt(fn, stmt)) return false;
      continue;
    }
    fn->bind_scope = stmt->kind == MS_S_BIND ? fn_scope(fn) + 1 : 0;
    (void)fn_scope_begin(fn);
    fn->temps = true; fn->temps_keep = keeps;
    const bool ok = lower_stmt(fn, stmt);
    fn->temps = false; fn->temps_keep = false; fn->bind_scope = 0;
    fn_scope_finish(fn);
    if (!ok) return false;
  }
  return true;
}
