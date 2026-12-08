/* compiler/lower/lower_stmt.c: statements: bindings, assignment, calls, return, if, while, break, continue. */
#include "compiler/syntax/walk.h"
#include "compiler/check/properties.h"
#include "compiler/lower/lower_internal.h"
#include "compiler/own/own.h"
#include "compiler/mir/mir_analysis.h"

static bool var_owns(const LowerFn *fn, MirVar var) {
  return fn->b.vars.ptr[var].mode == MM_MOVE;
}

static bool borrows_call_temporary(LowerFn *fn, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(fn->facts, call->id);
  const MsExpr *callee = fn_call_callee(call);
  const bool receiver = callee->kind == MS_E_MEMBER;
  for (uint32_t position = 0; fact != NULL && position <= call->u.call.args.len + (receiver ? 1u : 0u); position++) {
    const uint32_t arg = position - (receiver ? 1u : 0u);
    const MsExpr *source = receiver && position == 0 ? callee->u.member.left
                           : arg < call->u.call.args.len ? call->u.call.args.ptr[arg].value : NULL;
    if (source != NULL && source->kind == MS_E_CALL && ms_own_call_borrows(fn->cx->program, fact, position)) {
      return true;
    }
  }
  return false;
}

static bool call_reads_temporary(const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = fn_call_callee(call);
  if (callee->kind == MS_E_MEMBER && (callee->u.member.left->kind == MS_E_CALL ||
                                      (callee->u.member.left->kind == MS_E_NAME && facts != NULL &&
                                       facts->last != NULL && facts->last[callee->u.member.left->id] != 0))) {
    return true;
  }
  for (uint32_t index = 0; index < call->u.call.args.len; index++) {
    if (call->u.call.args.ptr[index].value->kind == MS_E_CALL) {
      return true;
    }
  }
  return false;
}

static bool is_empty_optional(const LowerFn *fn, MirValue value) {
  const MirInst *made = fn_just_made(fn, value);
  return made != NULL && (MirOp)made->op == MOP_OptNone;
}

static const MsParams *bound_value_params(LowerFn *fn, const MsExpr *value) {
  const bool member = value->kind == MS_E_MEMBER || (value->kind == MS_E_APPLY && value->u.apply.left->kind == MS_E_MEMBER);
  const MsRef *ref = member ? ms_facts_ref(fn->facts, value->id) : NULL;
  const MsMethodEntry *entry = ref != NULL && ref->kind == MS_REF_METHOD ? fn_method_entry(fn->cx, ref->decl.module, ref->decl.node) : NULL;
  return entry != NULL ? &entry->source->func.params : NULL;
}

static bool bind_pattern(LowerFn *fn, const MsStmt *stmt) {
  const MsPattern *pattern = stmt->u.bind.pattern;
  MirValue source = fn_expr(fn, stmt->u.bind.value, LW_BORROW);
  MirVar owner = 0;
  MirValue taken = MIR_NONE;
  if (source != MIR_NONE && stmt->u.bind.value->kind == MS_E_NAME &&
      fn_closing_move(fn, stmt->u.bind.value, source, &taken)) {
    return fn_bind_parts(fn, pattern, taken, true, NULL, stmt->u.bind.is_mutable, false, ms_facts_type(fn->facts, stmt->u.bind.value->id));
  }
  const MsRef *read = ms_facts_ref(fn->facts, stmt->u.bind.value->id);
  const bool from_var = source != MIR_NONE && !stmt->u.bind.is_mutable && fn_owned_local(fn, stmt->u.bind.value, &owner) &&
                        !(read != NULL && read->kind == MS_REF_LOCAL && fn->local_owns != NULL && read->local < fn->nvars && fn->local_owns[read->local] == 2);
  const bool gives_up = fn_fresh_owner(fn, source) ||
                        (stmt->u.bind.value->kind == MS_E_NAME && ms_facts_use(fn->facts, stmt->u.bind.value->id) == MS_USE_MOVE);
  const MsExprKind kind = (MsExprKind)stmt->u.bind.value->kind;
  const bool temporary = source != MIR_NONE && kind != MS_E_NAME && kind != MS_E_MEMBER && kind != MS_E_INDEX &&
                         fn_temp_closes(fn, ms_facts_type(fn->facts, stmt->u.bind.value->id)) && fn_owns_result(fn, source);
  return source != MIR_NONE &&
         fn_bind_parts(fn, pattern, source, stmt->u.bind.is_mutable ? (!from_var && gives_up) : (from_var || fn_fresh_owner(fn, source) || temporary),
                    from_var ? &owner : NULL, stmt->u.bind.is_mutable, false,
                    ms_facts_type(fn->facts, stmt->u.bind.value->id));
}

static bool bind_entry_view(LowerFn *fn, const MsStmt *stmt) {
  const MsPattern *pattern = stmt->u.bind.pattern;
  MsExpr *container = NULL, *key = NULL;
  const MsRef *ref = ms_facts_ref(fn->facts, pattern->id);
  const MirTy entry = fn_node_ty(fn, pattern->id);
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn_entry_read_parts(fn, stmt->u.bind.value, &container, &key) &&
      mir_ty_data(fn->cx->module, entry)->kind != MK_VOID && !mir_is_scalar(fn->cx->module, entry)) {
    MirValue address = MIR_NONE;
    MirTy ty = MIR_VOID;
    if (fn_place_address(fn, stmt->u.bind.value, &address, &ty)) {
      fn->closing[ref->local] = address;
      fn->closing_var[ref->local] = true;
      fn->closing_types[ref->local] = ty;
      if (fn->shared != NULL) {
        fn->shared[ref->local] = LOWER_SHARED_BORROWED;
      }
      return true;
    }
  }
  return false;
}

static bool lower_bind(LowerFn *fn, const MsStmt *stmt) {
  const MsPattern *pattern = stmt->u.bind.pattern;
  if (pattern->kind != MS_P_NAME) {
    return bind_pattern(fn, stmt);
  }
  if (stmt->u.bind.is_mutable && fn->closing != NULL && bind_entry_view(fn, stmt)) {
    return !fn->failed;
  }
  if (stmt->u.bind.is_mutable && fn->closing != NULL && fn->failed) {
    return false;
  }
  const MsExpr *bound = stmt->u.bind.value;
  const MsExprKind kind = (MsExprKind)bound->kind;
  MsExpr *index_container = NULL, *index_key = NULL;
  const bool of_temporary = kind == MS_E_MEMBER && bound->u.member.left->kind == MS_E_CALL;
  const bool or_never = kind == MS_E_BINARY && bound->op == MS_B_OR && fn_call_never(fn, bound->u.bin.right) &&
                        ms_ty_is(&fn->cx->program->types, ms_facts_type(fn->facts, bound->u.bin.left->id), MS_BUILTIN_Nullable);
  const bool or_view = kind == MS_E_BINARY && bound->op == MS_B_OR && bound->u.bin.left->kind == MS_E_CALL &&
                       fn_call_views_argument(fn, bound->u.bin.left);
  const bool hands_over = kind == MS_E_NAME && fn_slot_hands_over(fn, bound);
  bool borrow = !hands_over && !stmt->u.bind.is_mutable && !of_temporary &&
                (kind == MS_E_NAME || kind == MS_E_MEMBER || or_never || or_view || (kind == MS_E_MATCH && fn_match_names_places(fn, bound)) || ms_expr_index(bound, &index_container, &index_key)) &&
                ms_facts_use(fn->facts, bound->id) != MS_USE_MOVE;
  const MsCall *called = kind == MS_E_CALL ? ms_facts_call(fn->facts, bound->id) : NULL;
  const bool view_var = stmt->u.bind.is_mutable && called != NULL &&
                        (called->callee.kind == MS_REF_FUNCTION || called->callee.kind == MS_REF_METHOD) &&
                        ms_own_result_is_borrowed(fn->cx->program, called->callee.decl.module, called->callee.decl.node) &&
                        !call_reads_temporary(fn->facts, bound) &&
                        !fn_var_stores_owned(fn, ms_facts_ref(fn->facts, pattern->id)->local);
  const bool from_call = (!stmt->u.bind.is_mutable || view_var) && kind == MS_E_CALL;
  const MsTy bound_ty = ms_facts_type(fn->facts, pattern->id);
  const MirTy saved_hint = fn->hint;
  if (kind == MS_E_NAME && bound_ty != MS_TY_NONE && ms_ty_kind(&fn->cx->program->types, bound_ty) == MS_TY_FUNCTION) {
    fn->hint = fn_type(fn, bound_ty);
  }
  fn->moving_field = !borrow && !stmt->u.bind.is_mutable && kind == MS_E_MEMBER ? bound : NULL;
  fn->has_last_receiver = false;
  MirValue value = from_call ? fn_map_get_view(fn, bound) : MIR_NONE;
  if (value != MIR_NONE) {
    borrow = true;
  } else if (!fn->failed) {
    value = fn_expr(fn, bound, borrow || from_call ? LW_BORROW : LW_MOVE);
  }
  fn->moving_field = NULL;
  const MsRef *bound_ref = value != MIR_NONE ? ms_facts_ref(fn->facts, pattern->id) : NULL;
  const MsParams *bound_params = bound_ref != NULL ? bound_value_params(fn, bound) : NULL;
  if (bound_params != NULL && fn->nbound_self < MS_COUNT_OF(fn->bound_self)) {
    fn->bound_self[fn->nbound_self].local = bound_ref->local;
    fn->bound_self[fn->nbound_self].params = bound_params;
    fn->bound_self[fn->nbound_self].vars = fn->has_last_receiver ? fn->last_vars : (LowerSubst){0};
    fn->bound_self[fn->nbound_self++].receiver = fn->has_last_receiver ? fn->last_receiver : MIR_NONE;
  }
  fn->has_last_receiver = false;
  if (from_call && value != MIR_NONE && fn_is_borrowed_view(fn, value)) {
    const bool temporary = call_reads_temporary(fn->facts, bound);
    const MirValue owned = temporary ? fn_take_from_temporary(fn, bound, value) : MIR_NONE;
    const bool views_resource = owned == MIR_NONE && temporary && fn_view_keeps_resource(fn, bound, bound_ty);
    if (!views_resource && owned == MIR_NONE && temporary &&
        fn_closer_for(fn, ms_facts_closer(fn->facts, pattern->id), bound_ty) &&
        (borrows_call_temporary(fn, bound) || mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, value)))) {
      value = fn_implicit_clone(fn, value, true);
    } else {
      borrow = owned == MIR_NONE;
      value = borrow ? value : owned;
    }
  }
  fn->hint = saved_hint;
  if (view_var && borrow && value != MIR_NONE) {
    mir_b_def_var(&fn->b, fn_local(fn, ms_facts_ref(fn->facts, pattern->id)->local, mir_b_ty(&fn->b, value)), value);
    return !fn->failed;
  }
  if (value == MIR_NONE) {
    return false;
  }
  const MirTy ty = mir_b_ty(&fn->b, value);
  const uint32_t local = ms_facts_ref(fn->facts, pattern->id)->local;
  const MsCloser *closer = ms_facts_closer(fn->facts, pattern->id);
  MirVar read = 0;
  const bool reads_var = borrow && kind == MS_E_NAME && fn_owned_local(fn, bound, &read) && var_owns(fn, read) &&
                         mir_b_use_var(&fn->b, read) == value;
  const bool fresh = !reads_var && (hands_over || fn_fresh_owner(fn, value) || is_empty_optional(fn, value));
  const bool shared = stmt->u.bind.is_mutable && fn->shared != NULL && local < fn->nvars && fn->shared[local] != 0 &&
                      fn->closing != NULL;
  const bool in_cell = stmt->u.bind.is_mutable && fn->closing != NULL && local < fn->nvars &&
                       mir_ty_data(fn->cx->module, ty)->kind == MK_TYPE;
  if (shared || in_cell || ((!borrow || fresh) && fn_closer_for(fn, closer, bound_ty) &&
                 (!mir_needs_drop(fn->cx->module, ty) || fresh))) {
    return fn_bind_closing_in(fn, fn->bind_scope != 0 ? fn->bind_scope - 1 : fn_scope(fn), local,
                              bound_ty, value, stmt->u.bind.is_mutable);
  }
  MirVar alias_of = 0;
  const MsRef *alias_ref = kind == MS_E_NAME ? ms_facts_ref(fn->facts, bound->id) : NULL;
  if (!stmt->u.bind.is_mutable && alias_ref != NULL && alias_ref->kind == MS_REF_LOCAL && local < fn->nvars && fn->vars[local] == 0 &&
      mir_needs_drop(fn->cx->module, ty) && fn_owned_local(fn, bound, &alias_of) && var_owns(fn, alias_of) &&
      mir_b_use_var(&fn->b, alias_of) == value && !fn_closer_for(fn, closer, bound_ty) &&
      !fn_stored_after(fn, alias_ref->local, stmt->pos)) {
    fn->vars[local] = alias_of + 1;
    return !fn->failed;
  }
  const bool owns_fields = fn_leaves_fields(fn, local, ty) && fn_owns_fields(fn, ty, bound_ty);
  const bool fields_leave = !stmt->u.bind.is_mutable && (fresh || (!borrow && !mir_needs_drop(fn->cx->module, ty))) && owns_fields;
  if (reads_var && !stmt->u.bind.is_mutable && owns_fields && fn->vars[local] == 0) {
    fn->vars[local] = read + 1;
    return !fn->failed;
  }
  if ((stmt->u.bind.is_mutable || fields_leave ||
       ((!borrow || fresh) && kind != MS_E_NAME && (fresh || !fn_is_borrowed_view(fn, value)) && fn_narrowed_local(fn, local, ty))) &&
      (mir_needs_drop(fn->cx->module, ty) || fields_leave)) {
    if (local >= fn->nvars) {
      return fn_fail(fn, "a local binding is outside the function's locals");
    }
    fn->vars[local] = mir_b_declare_var(&fn->b, ty, MM_MOVE) + 1;
    mir_b_disown(&fn->b, value);
    mir_b_def_var(&fn->b, fn->vars[local] - 1, value);
    const uint32_t owner_scope = fn->bind_scope != 0 ? fn->bind_scope - 1 : fn_scope(fn);
    return fn_scope_own_var_in(fn, owner_scope, fn->vars[local] - 1, fields_leave ? bound_ty : MS_TY_NONE) && !fn->failed;
  }
  if (fn->local_owns != NULL && local < fn->nvars && !stmt->u.bind.is_mutable && mir_needs_drop(fn->cx->module, ty)) {
    fn->local_owns[local] = (!borrow || fresh) ? 1 : 2;
  }
  if (!stmt->u.bind.is_mutable && local < fn->nvars && fn->vars[local] == 0 && mir_needs_drop(fn->cx->module, ty)) {
    fn->vars[local] = mir_b_declare_single(&fn->b, ty, MM_BORROW) + 1;
  }
  if (fn->bind_scope != 0 && fresh && !stmt->u.bind.is_mutable && mir_needs_drop(fn->cx->module, ty)) {
    mir_b_disown(&fn->b, value);
    fn_own(fn, fn->bind_scope - 1, value);
  }
  mir_b_def_var(&fn->b, fn_local(fn, local, ty), value);
  return !fn->failed;
}

/* The variable a name place assigns to: a `var` local or a `var` parameter; false for any other place. */
bool fn_owned_local(LowerFn *fn, const MsExpr *place, MirVar *out) {
  const MsRef *ref = place->kind == MS_E_NAME ? ms_facts_ref(fn->facts, place->id) : NULL;
  if (ref == NULL) {
    return false;
  }
  if (fn_closing_at(fn, ref, place->u.sym) != UINT32_MAX) {
    return false; /* it lives in a slot: `closing_local` has it */
  }
  if (ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->vars[ref->local] != 0) {
    *out = fn->vars[ref->local] - 1;
    return true;
  }
  if (ref->kind != MS_REF_PARAM || fn->default_call != NULL || fn->param_vars == NULL) { /* a default's parameters are the callee's, a field default's are the record's: not this function's */
    return false;
  }
  if (fn->lambda != NULL) { /* a captured parameter is a variable of the closure body */
    for (uint32_t at = 0; at < fn->lambda->ncaptures; at++) {
      const LowerCapture *capture = &fn->lambda->captures[at];
      if (capture->kind == MS_REF_PARAM && capture->index == ref->local && capture->name == place->u.sym && !capture->shared) {
        *out = fn->cap_vars[at];
        return true;
      }
    }
  }
  if (var_owns(fn, fn->param_vars[ref->local])) {
    *out = fn->param_vars[ref->local]; /* a `move` parameter the body assigns into */
    return true;
  }
  for (uint32_t at = 0; at < fn->nvar_params; at++) {
    if (fn->var_params[at].var == fn->param_vars[ref->local]) {
      *out = fn->var_params[at].var;
      return true;
    }
  }
  return false;
}

/* A resource parameter lives in a slot its scope owns, and its variable is a view of that slot: the slot and
 * variable of the parameter `place` names, or false. */
bool fn_closing_param(const LowerFn *fn, const MsExpr *place, MirValue *slot, MirVar *var) {
  const MsRef *ref = place->kind == MS_E_NAME ? ms_facts_ref(fn->facts, place->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_PARAM || fn->closing == NULL ||
      fn->nvars + ref->local >= fn->nvars + LOWER_MAX_CLOSING_PARAMS || fn->closing[fn->nvars + ref->local] == MIR_NONE) {
    return false;
  }
  *slot = fn->closing[fn->nvars + ref->local];
  *var = fn->param_vars[ref->local];
  return true;
}

/* The slot of the `var` resource local a name place assigns in, or false. */
bool fn_closing_local(const LowerFn *fn, const MsExpr *place, MirValue *slot, MirTy *ty) {
  const MsRef *ref = place->kind == MS_E_NAME ? ms_facts_ref(fn->facts, place->id) : NULL;
  const uint32_t at = fn_closing_at(fn, ref, place->u.sym);
  if (at == UINT32_MAX) {
    return false;
  }
  *slot = fn->closing[at];
  *ty = fn->closing_types[at];
  return true;
}

/* Whether `expr` is a List (an index into one is an element place; a Map's entry is read out as a copy). */
bool fn_is_list(LowerFn *fn, const MsExpr *expr) {
  MsTyTable *types = &fn->cx->program->types;
  const MsTy owner = fn_node_checked(fn, expr->id);
  return ms_ty_is(types, owner, MS_BUILTIN_List);
}

/* Whether `place` is a `var` local, a `var` parameter or a member path rooted in one: the places `fn_put_place` stores into. */
bool fn_place_changeable(LowerFn *fn, const MsExpr *place) {
  MirVar var;
  MirValue slot;
  MirTy ty;
  if (place == NULL) {
    return false;
  }
  MsExpr *container = NULL;
  MsExpr *key = NULL;
  if (ms_expr_index(place, &container, &key)) { /* an element of a changeable place changes with it */
    return fn_place_changeable(fn, container);
  }
  return fn_owned_local(fn, place, &var) || fn_closing_local(fn, place, &slot, &ty) || fn_closing_param(fn, place, &slot, &var) ||
         (place->kind == MS_E_MEMBER && fn_place_changeable(fn, place->u.member.left));
}

bool fn_try_place_changeable(LowerFn *fn, const MsExpr *place) {
  if (fn_place_changeable(fn, place)) {
    return true;
  }
  const MsExpr *base = place != NULL && place->kind == MS_E_MEMBER ? place->u.member.left : NULL;
  return base != NULL && base->kind == MS_E_UNARY && base->op == MS_U_TRY && fn_try_place_changeable(fn, base->u.bin.left);
}

/* `base.field = value` where `base` is an owning local or a member path: the record is taken out of its place
 * (a path's inner record is copied), the old field is dropped, `type.set` makes the updated record and that is
 * stored back into the place of `base`. `value` is owned and held by no scope. */
static bool set_member(LowerFn *fn, const MsExpr *place, MirValue value) {
  const MsRef *ref = ms_facts_ref(fn->facts, place->id);
  const MsExpr *base = place->u.member.left;
  if (ref == NULL || ref->kind != MS_REF_FIELD) {
    return fn_fail(fn, "this member is not a record field");
  }
  MirValue address = MIR_NONE;
  if (fn_field_address(fn, place, &address)) {
    return fn_store_field_in_place(fn, place, address, value);
  }
  MirValue record = MIR_NONE;
  if (!fn_take_place(fn, base, &record)) {
    return false;
  }
  const MirTyData *data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, record));
  if (data->kind != MK_TYPE) return fn_fail(fn, "a field is assigned in a record (found MIR kind %d)", (int)data->kind);
  if (fn->cx->module->type_defs.ptr[data->id].c_union) return fn_put_place(fn, base, fn_c_union_set(fn, value, mir_b_ty(&fn->b, record)));
  const MirTy field_ty = fn_type(fn, ms_facts_type(fn->facts, place->id));
  bool moved_out = false; /* an earlier bind took the field: there is nothing to drop */
  for (uint32_t at = 0; at < fn->nmoved_fields; at++) {
    if (fn_same_member_path(fn, fn->moved_fields[at], place)) {
      moved_out = true;
      fn->moved_fields[at] = fn->moved_fields[--fn->nmoved_fields];
      break;
    }
  }
  if (!moved_out && mir_needs_drop(fn->cx->module, field_ty)) {
    /* The field's old value leaves the record before it is dropped or closed: `type.set` fills the hole. */
    const MirValue view = mir_b_type_get(&fn->b, record, data->id, ref->index, field_ty);
    const MirValue old = mir_b_move_out(&fn->b, view, field_ty);
    const MsTy checked = ms_facts_type(fn->facts, place->id);
    if (fn_closer_for(fn, ms_facts_closer(fn->facts, place->id), checked)) {
      if (!fn_close_replaced(fn, checked, old)) { /* a resource the assignment replaces closes, it is not dropped */
        return false;
      }
    } else {
      mir_b_drop(&fn->b, old);
    }
  }
  const MirValue updated = mir_b_emit2(&fn->b, MOP_TypeSet, record, value, mir_imm_field(data->id, ref->index),
                                       mir_b_ty(&fn->b, record));
  return fn_put_place(fn, base, updated);
}

/* Stores the owned `value` (held by no scope) into `place`, the place of an earlier `fn_take_place`. */
bool fn_put_place(LowerFn *fn, const MsExpr *place, MirValue value) {
  uint32_t position;
  if (fn_default_param_place(fn, place, &position)) {
    mir_b_disown(&fn->b, value);
    fn->default_args[position] = value;
    return true;
  }
  MirVar var;
  if (place->kind == MS_E_MEMBER) {
    return set_member(fn, place, value);
  }
  MsExpr *container = NULL;
  MsExpr *key = NULL;
  if (ms_expr_index(place, &container, &key)) {
    return fn_set_element(fn, container, key, value);
  }
  MirValue slot;
  MirTy slot_ty;
  if (fn_closing_local(fn, place, &slot, &slot_ty)) {
    const bool owns = mir_needs_drop(fn->cx->module, slot_ty);
    if (owns) {
      (void)mir_b_emit1(&fn->b, MOP_ScopeMark, slot, mir_imm_int(3), MIR_NONE); /* the lent value comes back */
    }
    mir_b_store_or_put(&fn->b, slot, value, owns);
    return !fn->failed;
  }
  if (fn_closing_param(fn, place, &slot, &var)) {
    mir_b_put(&fn->b, slot, value);
    mir_b_def_var(&fn->b, var, mir_b_load(&fn->b, slot, mir_b_ty(&fn->b, value)));
    return !fn->failed;
  }
  if (!fn_owned_local(fn, place, &var)) {
    return fn_fail(fn, "an assignment does not name an owning local");
  }
  mir_b_def_var(&fn->b, var, value);
  return !fn->failed;
}

/* `m[key] op= value` on a map: the compound assignment read the entry, so it exists and the new value replaces the
 * old one at the entry's address; the key is not stored again, so it is not copied. False when `place` is not a map entry. */
static bool update_map_entry(LowerFn *fn, const MsExpr *place, MirValue value, bool *done) {
  MsExpr *container = NULL;
  MsExpr *key = NULL;
  *done = false;
  if (!ms_expr_index(place, &container, &key)) {
    return true;
  }
  const MirValue map = fn_expr(fn, container, LW_BORROW);
  if (map == MIR_NONE) {
    return false;
  }
  const MirTyData *data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, map));
  if (!mir_ty_is_map_or_set(fn->cx->module, mir_b_ty(&fn->b, map)) || data->nargs < 2) {
    return true;
  }
  MirTy entry_ty = MIR_VOID;
  const MirValue address = fn_entry_address(fn, map, key, &entry_ty);
  if (address == MIR_NONE) {
    return false;
  }
  fn_drop_and_store(fn, address, entry_ty, value);
  *done = true;
  return !fn->failed;
}

/* Whether `expr` reads the local `local` by name. */
typedef struct NameRead {
  const MsFacts *facts;
  uint32_t local;
  bool found;
} NameRead;

static void name_read_expr(void *ctx, const MsExpr *expr) {
  NameRead *scan = ctx;
  if (expr->kind != MS_E_NAME || scan->found) {
    return;
  }
  const MsRef *ref = ms_facts_ref(scan->facts, expr->id);
  scan->found = ref != NULL && ref->kind == MS_REF_LOCAL && ref->local == scan->local;
}

static bool expr_reads_local(const MsFacts *facts, const MsExpr *expr, uint32_t local) {
  NameRead scan = {.facts = facts, .local = local};
  const MsVisitor visitor = {.ctx = &scan, .expr = name_read_expr};
  ms_walk_expr(&visitor, expr);
  return scan.found;
}

static bool lower_assign(LowerFn *fn, const MsStmt *stmt) {
  if (stmt->u.assign.member_target) {
    fn_presolve_keys(fn, stmt->u.assign.target);
    const MirValue value = fn_expr(fn, stmt->u.assign.value, LW_MOVE);
    if (value == MIR_NONE) {
      return false;
    }
    bool done = false;
    if (stmt->u.assign.has_compound && (!update_map_entry(fn, stmt->u.assign.target, value, &done) || done)) {
      return done && !fn->failed;
    }
    const MsExpr *target = stmt->u.assign.target;
    if (fn_is_c_place(fn, target)) {
      return fn_c_place_write(fn, target, value) && !fn->failed;
    }
    MirValue element_field = MIR_NONE;
    if (target->kind == MS_E_MEMBER && fn_element_field_address(fn, target, &element_field)) {
      return fn_store_field_in_place(fn, target, element_field, value);
    }
    return fn_put_place(fn, target, value);
  }
  const MsRef *ref = ms_facts_ref(fn->facts, stmt->u.assign.target != NULL ? stmt->u.assign.target->id : stmt->id);
  MirVar var = 0;
  bool resource = false;
  const MsName assigned = stmt->u.assign.target != NULL && stmt->u.assign.target->kind == MS_E_NAME ? stmt->u.assign.target->u.sym : stmt->u.assign.name;
  if (fn_closing_at(fn, ref, assigned) != UINT32_MAX) {
    bool lowered = false;
    if (!fn_take_field_into_slot(fn, stmt, ref, assigned, &lowered) || lowered) {
      return lowered;
    }
    const uint32_t target_id = stmt->u.assign.target != NULL ? stmt->u.assign.target->id : stmt->id;
    const MsTy target_ty = ms_facts_type(fn->facts, target_id);
    const bool gave_up = ref != NULL && ref->kind == MS_REF_LOCAL && stmt->u.assign.value != NULL &&
                         expr_reads_local(fn->facts, stmt->u.assign.value, ref->local) &&
                         fn_cell_gives_up(fn, ref, assigned, target_ty);
    fn->nmoved_names = 0;
    const MirValue value = fn_expr(fn, stmt->u.assign.value, LW_MOVE);
    if (gave_up) {
      if (value == MIR_NONE) {
        fn->cell_old_at = 0;
        return false;
      }
      mir_b_disown(&fn->b, value);
      fn_cell_takes_back(fn, ref, assigned, value);
      return !fn->failed;
    }
    return value != MIR_NONE && fn_closing_assign(fn, ref, assigned, target_ty, value, &resource);
  }
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->vars[ref->local] != 0) {
    var = fn->vars[ref->local] - 1;
  } else if (ref != NULL && ref->kind == MS_REF_PARAM) {
    var = fn->param_vars[ref->local];
  } else {
    return fn_fail(fn, "an assignment does not name a local");
  }
  fn->nmoved_names = 0;
  fn->refilling_var = var + 1;
  const MirValue advanced = fn_take_field_of_old(fn, stmt, var);
  fn->refilling_var = advanced != MIR_NONE ? 0 : fn->refilling_var;
  if (advanced != MIR_NONE) {
    mir_b_def_var(&fn->b, var, advanced);
    return !fn->failed;
  }
  const MsExpr *stored = stmt->u.assign.value;
  const MsCall *called = stored != NULL && stored->kind == MS_E_CALL ? ms_facts_call(fn->facts, stored->id) : NULL;
  const bool view_store = !var_owns(fn, var) && called != NULL &&
                          (called->callee.kind == MS_REF_FUNCTION || called->callee.kind == MS_REF_METHOD) &&
                          ms_own_result_is_borrowed(fn->cx->program, called->callee.decl.module, called->callee.decl.node) &&
                          !call_reads_temporary(fn->facts, stored);
  const MirValue value = fn_expr(fn, stored, view_store ? LW_BORROW : LW_MOVE);
  fn->refilling_var = 0;
  if (value == MIR_NONE) {
    return false;
  }
  if (var_owns(fn, var)) {
    const MirValue old = mir_b_use_var(&fn->b, var);
    mir_b_disown(&fn->b, value);
    bool handed_on = false;
    for (uint32_t at = 0; at < fn->nmoved_names; at++) {
      handed_on |= fn->moved_names[at] == old;
    }
    const uint32_t target_id = stmt->u.assign.target != NULL ? stmt->u.assign.target->id : stmt->id;
    const MsTy checked = ms_facts_type(fn->facts, target_id);
    if (!handed_on) {
      if (checked != MS_TY_NONE && ms_own_closer_of(fn->cx->program, fn_subst(fn, checked), &(MsCloser){0})) {
        if (!fn_close_replaced(fn, checked, old)) {
          return false;
        }
      } else {
        mir_b_drop(&fn->b, old);
      }
    }
  }
  mir_b_def_var(&fn->b, var, value);
  return !fn->failed;
}

MirValue fn_default_result(LowerFn *fn) {
  if (mir_ty_data(fn->cx->module, fn->ret)->kind == MK_OPT) {
    return mir_b_opt_none(&fn->b, fn->ret);
  }
  return fn->ret == MIR_INT && fn->b.func.ret == MIR_INT && fn->decl_void ? mir_b_iconst(&fn->b, 0) : MIR_NONE;
}

static MirValue view_return(LowerFn *fn, const MsExpr *expr) {
  const bool place = expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER || expr->kind == MS_E_INDEX;
  if (place && ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE && !fn_names_borrowed_place(fn, expr)) {
    return fn_expr(fn, expr, LW_MOVE);
  }
  const MirValue value = fn_expr(fn, expr, LW_BORROW);
  if (value == MIR_NONE || fn->terminated || fn_fresh_owner(fn, value)) {
    return value;
  }
  const MirTy ty = mir_b_ty(&fn->b, value);
  if (mir_ty_data(fn->cx->module, ty)->kind == MK_IFACE) {
    return fn_emit1(fn, MOP_IfaceOwn, value, mir_imm_none(), ty);
  }
  return mir_needs_drop(fn->cx->module, ty) ? fn_implicit_clone(fn, value, true) : value;
}

static bool lower_return(LowerFn *fn, const MsStmt *stmt) {
  MirValue value = MIR_NONE;
  if (stmt->u.expr != NULL && fn_returns_view(fn) && fn_return_view(fn, stmt->u.expr, &value)) {
    if (fn->terminated || value == MIR_NONE) {
      return !fn->failed;
    }
    mir_b_disown(&fn->b, value);
  } else if (stmt->u.expr != NULL) {
    value = fn->returns_borrow ? fn_expr(fn, stmt->u.expr, LW_BORROW)
                               : fn->returns_view ? view_return(fn, stmt->u.expr) : fn_expr(fn, stmt->u.expr, LW_MOVE);
    if (fn->terminated) {
      return !fn->failed;
    }
    if (value == MIR_NONE) {
      return false;
    }
    mir_b_disown(&fn->b, value);
  }
  value = fn_result_wrap(fn, value);
  MirVar returned = 0;
  const bool hands_on = stmt->u.expr != NULL && stmt->u.expr->kind == MS_E_NAME && value != MIR_NONE &&
                        ms_facts_use(fn->facts, stmt->u.expr->id) == MS_USE_MOVE && fn_owned_local(fn, stmt->u.expr, &returned) &&
                        mir_b_use_var(&fn->b, returned) == value;
  if (hands_on) {
    fn_scope_var_released(fn, returned, true);
  }
  fn_scope_unwind(fn, 0);
  if (hands_on) {
    fn_scope_var_released(fn, returned, false);
  }
  mir_b_ret(&fn->b, value == MIR_NONE ? fn_default_result(fn) : value);
  fn->terminated = true;
  return !fn->failed;
}

/* Lowers a block of statements in a scope of its own. */
static bool lower_block(LowerFn *fn, MsStmts stmts) {
  (void)fn_scope_begin(fn);
  const bool ok = fn_stmts(fn, stmts);
  fn_scope_finish(fn);
  return ok;
}

static bool lower_if(LowerFn *fn, const MsStmt *stmt) {
  MsExpr *probe_left = NULL;
  MsExpr *probe_key = NULL;
  const bool probes = fn_probe_parts(fn, stmt, &probe_left, &probe_key);
  bool owns = !probes && stmt->u.branch.binding != NULL && fn_iflet_owns(fn, stmt);
  const bool from_call = stmt->u.branch.cond->kind == MS_E_CALL;
  MirValue entry = MIR_NONE;
  MirTy entry_ty = MIR_VOID;
  MirValue cond = MIR_NONE;
  if (probes) {
    if (!fn_probe_begin(fn, stmt, &cond, &entry, &entry_ty)) {
      return false;
    }
  } else {
    /* A plain condition's temporaries close before the branch, as in `while`: what it tests is a scalar. */
    const bool scoped = stmt->u.branch.binding == NULL && !fn->temps && fn_expr_has_temporary(fn, stmt->u.branch.cond);
    if (scoped) {
      (void)fn_scope_begin(fn);
      fn->temps = true;
    }
    MirValue tested = fn_expr(fn, stmt->u.branch.cond, owns && !from_call ? LW_MOVE : LW_BORROW);
    if (scoped) {
      fn->temps = false;
      fn_scope_finish(fn);
    }
    if (owns && from_call && tested != MIR_NONE && fn_is_borrowed_view(fn, tested)) {
      /* A call that answers a part of something else is a view, unless it answers a temporary the binding can take. */
      const MirValue taken = fn_take_from_temporary(fn, stmt->u.branch.cond, tested);
      owns = taken != MIR_NONE;
      tested = owns ? taken : tested;
      if (owns && mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, tested))) {
        fn_own(fn, fn_scope(fn), tested); /* the payload taken from the temporary is the scope's until the branch binds it */
      }
    }
    if (owns && stmt->u.branch.cond->kind == MS_E_NAME && tested != MIR_NONE) {
      fn_own_result(fn, tested); /* the payload leaves the taken value in the branch that binds it */
    }
    cond = stmt->u.branch.binding != NULL && tested != MIR_NONE ? fn_iflet_test(fn, tested) : tested;
    entry = tested;
  }
  if (fn->terminated) { /* the condition never returns (`if panic(...) { ... }`): nothing is tested and nothing follows */
    return !fn->failed;
  }
  if (cond == MIR_NONE) {
    return false;
  }
  const MirBlock then = mir_b_new_block(&fn->b);
  const MirBlock otherwise = mir_b_new_block(&fn->b);
  const MirBlock join = mir_b_new_block(&fn->b);
  mir_b_cond_seal(&fn->b, cond, then, otherwise);
  fn_switch_to(fn, then);
  (void)fn_scope_begin(fn);
  if (probes && !fn_probe_bind(fn, stmt, entry, entry_ty)) {
    return false;
  }
  if (!probes && stmt->u.branch.binding != NULL && !fn_iflet_bind(fn, stmt->u.branch.binding, entry, owns)) {
    return false;
  }
  bool ok = fn_stmts(fn, stmt->u.branch.body);
  if (probes) {
    fn_probe_end(fn, !fn->terminated);
  }
  fn_scope_finish(fn);
  const bool then_ended = fn->terminated;
  if (!then_ended) {
    mir_b_jmp(&fn->b, join);
  }
  fn_switch_to(fn, otherwise);
  ok = lower_block(fn, stmt->u.branch.else_body) && ok;
  const bool else_ended = fn->terminated;
  if (!else_ended) {
    mir_b_jmp(&fn->b, join);
  }
  fn_enter(fn, join);
  fn->terminated = then_ended && else_ended;
  if (fn->terminated) {
    mir_b_unreachable(&fn->b);
  }
  return ok;
}

static bool lower_while(LowerFn *fn, const MsStmt *stmt) {
  const MirBlock head = mir_b_new_block(&fn->b);
  const MirBlock body = mir_b_new_block(&fn->b);
  const MirBlock done = mir_b_new_block(&fn->b);
  mir_b_jmp(&fn->b, head);
  fn_switch_to(fn, head);
  /* What the condition makes (a constant list read, a copy) lives for one trip: it goes before the test branches. */
  (void)fn_scope_begin(fn);
  const bool saved_temps = fn->temps;
  fn->temps = saved_temps || fn_expr_has_temporary(fn, stmt->u.loop.cond); /* its temporaries close on each trip */
  const MirValue cond = fn_expr(fn, stmt->u.loop.cond, LW_BORROW);
  fn->temps = saved_temps;
  if (cond == MIR_NONE) {
    return false;
  }
  fn_scope_end(fn);
  mir_b_cond(&fn->b, cond, body, done);
  fn_enter(fn, body);
  fn_loop_push(fn, done, head);
  const bool ok = lower_block(fn, stmt->u.loop.body);
  fn->nloops--;
  if (!fn->terminated) {
    mir_b_jmp(&fn->b, head);
  }
  mir_b_seal_block(&fn->b, head);
  fn_enter(fn, done);
  return ok;
}

static bool lower_jump(LowerFn *fn, bool is_break) {
  if (fn->nloops == 0) {
    return fn_fail(fn, "`break` or `continue` outside a loop");
  }
  const LowerLoop loop = fn->loops[fn->nloops - 1];
  fn_scope_unwind(fn, loop.depth);
  mir_b_jmp(&fn->b, is_break ? loop.break_to : loop.continue_to);
  fn->terminated = true;
  return !fn->failed;
}

/* An expression statement discards its value; a fresh resource that value holds closes with the scope. */
static bool lower_call_stmt(LowerFn *fn, const MsStmt *stmt) {
  const MsExpr *expr = stmt->u.expr;
  const MirValue value = fn_expr(fn, expr, LW_BORROW);
  if (value == MIR_NONE) {
    return !fn->failed;
  }
  if (stmt == fn->sink_stmt && mir_b_ty(&fn->b, value) != MIR_VOID) {
    fn_bench_sink(fn, value);
  }
  const MsTy checked = fn_node_checked(fn, expr->id);
  const bool owned = (!mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, value)) && !fn_is_borrowed_view(fn, value)) ||
                     fn_fresh_owner(fn, value); /* the cheap test first: the owner search can scan the function */
  if (expr->kind == MS_E_CALL && checked != MS_TY_NONE && owned && fn_temp_closes(fn, checked)) {
    fn_own_temporary(fn, checked, value);
  }
  return !fn->failed;
}

static bool lower_stmt(LowerFn *fn, const MsStmt *stmt) {
  fn->stmt_loc = fn_loc(fn, stmt->pos);
  mir_b_set_loc(&fn->b, fn->stmt_loc);
  fn->npresolved = 0;
  switch ((MsStmtKind)stmt->kind) {
    case MS_S_BIND: return lower_bind(fn, stmt);
    case MS_S_ASSIGN: return lower_assign(fn, stmt);
    case MS_S_CALL: return lower_call_stmt(fn, stmt);
    case MS_S_RETURN: return lower_return(fn, stmt);
    case MS_S_BREAK: return lower_jump(fn, true);
    case MS_S_CONTINUE: return lower_jump(fn, false);
    case MS_S_IF: return lower_if(fn, stmt);
    case MS_S_WHILE: return lower_while(fn, stmt);
    case MS_S_FOR: return fn_for(fn, stmt);
  }
  return fn_fail(fn, "unknown statement");
}

/* A statement whose calls borrow temporary resources lowers in a scope of its own: they close where it ends. */
static bool lower_scoped(LowerFn *fn, const MsStmt *stmt) {
  const MsTy disc = stmt->kind == MS_S_CALL && stmt->u.expr->kind == MS_E_CALL && fn->closing != NULL
                        ? fn_node_checked(fn, stmt->u.expr->id)
                        : MS_TY_NONE;
  const bool discards = disc != MS_TY_NONE && fn_temp_closes(fn, disc);
  if (fn->temps || !(discards || fn_stmt_has_temporary(fn, stmt))) {
    return lower_stmt(fn, stmt);
  }
  fn->bind_scope = stmt->kind == MS_S_BIND ? fn_scope(fn) + 1 : 0;
  (void)fn_scope_begin(fn);
  fn->temps = true;
  fn->temps_keep = fn_stmt_keeps_resource(fn, stmt);
  const bool ok = lower_stmt(fn, stmt);
  fn->temps = false;
  fn->temps_keep = false;
  fn->bind_scope = 0;
  fn_scope_finish(fn);
  return ok;
}

bool fn_stmts(LowerFn *fn, MsStmts stmts) {
  for (uint32_t index = 0; index < stmts.len && !fn->terminated; index++) {
    if (!lower_scoped(fn, stmts.ptr[index])) {
      return false;
    }
  }
  return true;
}
