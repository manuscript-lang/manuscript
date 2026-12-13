/* compiler/lower/lower_field.c: places, record fields, member assignments, var slots, and container elements. */
#include "compiler/lower/lower_internal.h"

enum { FIELD_PATH_MAX = 64 };

static bool closing_local(const LowerFn *fn, const MsExpr *place, MirValue *slot, MirTy *ty) {
  const MsRef *ref = fn_name_fact(fn, place);
  const uint32_t at = fn_closing_at(fn, ref, place->kind == MS_E_NAME ? place->u.sym : 0);
  if (at == UINT32_MAX) return false;
  *slot = fn->slots[at].closing; *ty = fn->slots[at].closing_ty; return true;
}

bool fn_closing_param(const LowerFn *fn, const MsExpr *place, MirValue *slot, MirVar *var) {
  const MsRef *ref = fn_name_fact(fn, place);
  if (ref == NULL || ref->kind != MS_REF_PARAM || fn->slots == NULL || fn->lambda != NULL ||
      fn->default_call != NULL || fn->param_vars == NULL || ref->local >= LOWER_MAX_CLOSING_PARAMS ||
      fn->slots[fn->nvars + ref->local].closing == MIR_NONE) return false;
  *slot = fn->slots[fn->nvars + ref->local].closing; *var = fn->param_vars[ref->local]; return true;
}

static bool closing_cell(const LowerFn *fn, const MsExpr *place, MirValue *slot, MirTy *ty, MirVar *var_out, bool *is_param) {
  if (closing_local(fn, place, slot, ty)) {
    if (var_out != NULL) *var_out = 0; if (is_param != NULL) *is_param = false; return true;
  }
  MirVar var = 0;
  if (!fn_closing_param(fn, place, slot, &var)) return false;
  *ty = fn->b.vars.ptr[var].ty;
  if (var_out != NULL) *var_out = var; if (is_param != NULL) *is_param = true; return true;
}

bool fn_owned_local(LowerFn *fn, const MsExpr *place, MirVar *out) {
  const MsRef *ref = fn_name_fact(fn, place);
  if (ref == NULL || fn_closing_at(fn, ref, place->u.sym) != UINT32_MAX) return false;
  if (ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->slots[ref->local].c_view != MIR_VOID) return false; /* C memory: read, not moved */
  if (ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->slots[ref->local].var != 0) { *out = fn->slots[ref->local].var - 1; return true; }
  if (ref->kind != MS_REF_PARAM || fn->default_call != NULL || fn->param_vars == NULL) return false;
  if (fn->lambda != NULL) {
    for (uint32_t at = 0; at < fn->lambda->ncaptures; at++) {
      const LowerCapture *c = &fn->lambda->captures[at];
      if (c->kind == MS_REF_PARAM && c->index == ref->local && c->name == place->u.sym && !c->shared) { *out = fn->cap_vars[at]; return true; }
    }
  }
  if (fn->b.vars.ptr[fn->param_vars[ref->local]].mode == MM_MOVE) { *out = fn->param_vars[ref->local]; return true; }
  for (uint32_t at = 0; at < fn->nvar_params; at++) {
    if (fn->var_params[at].var == fn->param_vars[ref->local]) { *out = fn->var_params[at].var; return true; }
  }
  return false;
}

bool fn_is_list(LowerFn *fn, const MsExpr *expr) { return ms_ty_is(&fn->cx->program->types, fn_node_checked(fn, expr->id), MS_BUILTIN_List); }
bool fn_place_changeable(LowerFn *fn, const MsExpr *place) {
  if (place == NULL) return false;
  MsExpr *container = NULL, *key = NULL;
  if (ms_expr_index(place, &container, &key)) return fn_place_changeable(fn, container);
  MirVar var; MirValue slot; MirTy ty;
  return fn_owned_local(fn, place, &var) || closing_cell(fn, place, &slot, &ty, NULL, NULL) ||
         (place->kind == MS_E_MEMBER && fn_place_changeable(fn, place->u.member.left));
}

bool fn_try_place_changeable(LowerFn *fn, const MsExpr *place) {
  if (fn_place_changeable(fn, place)) return true;
  const MsExpr *base = place != NULL && place->kind == MS_E_MEMBER ? place->u.member.left : NULL;
  return base != NULL && base->kind == MS_E_UNARY && base->op == MS_U_TRY && fn_try_place_changeable(fn, base->u.bin.left);
}

/* Whether `expr` reads through a stored borrow here: what it names lives at the borrow's address, not in the
 * record or list the expression is written on (`fn_stored_place_address`). */
static bool through_borrow(LowerFn *fn, const MsExpr *expr) {
  if (fn_conversion(fn, expr, MS_CONV_SHARED_BORROW) != NULL) return true;
  const MsConversion *read = fn_conversion(fn, expr, MS_CONV_DEREF);
  return read != NULL && fn_ty_data(fn, fn_type(fn, read->from))->kind == MK_REF;
}

static bool field_path(LowerFn *fn, const MsExpr *place, const MsExpr **fields, uint32_t *count, const MsExpr **root, bool allow_elem_root) {
  const MsExpr *chain[FIELD_PATH_MAX], *at = place;
  uint32_t len = 0;
  for (;;) {
    const MsRef *ref = at->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, at->id) : NULL;
    if (ref == NULL || ref->kind != MS_REF_FIELD || len == FIELD_PATH_MAX || through_borrow(fn, at) || through_borrow(fn, at->u.member.left)) return false;
    chain[len++] = at;
    const MsExpr *base = at->u.member.left;
    MirVar var; MirValue slot; MirTy ty; MsExpr *ctr = NULL, *key = NULL;
    if (allow_elem_root
            ? (fn_owned_local(fn, base, &var) || closing_cell(fn, base, &slot, &ty, NULL, NULL) ||
               (ms_expr_index(base, &ctr, &key) && fn_place_changeable(fn, base)))
            : (ms_expr_index(base, &ctr, &key) && fn_place_changeable(fn, ctr))) {
      *root = base;
      break;
    }
    at = base;
  }
  for (uint32_t i = 0; i < len; i++) fields[i] = chain[len - 1 - i];
  *count = len;
  return true;
}

static bool read_path(LowerFn *fn, const MsExpr **fields, uint32_t count, MirValue record, MirValue *values) {
  values[0] = record;
  for (uint32_t i = 0; i < count; i++) {
    const MirTyData *data = fn_ty_data(fn, fn_val_ty(fn, values[i]));
    if (data->kind != MK_TYPE) return false;
    const uint32_t at = ms_facts_ref(fn->facts, fields[i]->id)->index;
    const MirTy held = fn->cx->module->type_defs.ptr[data->id].fields[at].ty;
    values[i + 1] = mir_b_type_get(&fn->b, values[i], data->id, at, held);
    if (fn_ty_data(fn, held)->kind == MK_REF) values[i + 1] = mir_b_load(&fn->b, values[i + 1], fn_ty_data(fn, held)->elem); /* a borrow field: the value behind it */
  }
  return true;
}

bool fn_take_field(LowerFn *fn, const MsExpr *place, MirValue *record, MirValue *field) {
  const MsExpr *fields[FIELD_PATH_MAX], *root = NULL;
  uint32_t count = 0;
  MirValue values[FIELD_PATH_MAX + 1];
  if (!field_path(fn, place, fields, &count, &root, true) || !fn_take_place(fn, root, record) || !read_path(fn, fields, count, *record, values)) return false;
  *field = fn_val_drops(fn, values[count]) ? mir_b_move_out(&fn->b, values[count], fn_val_ty(fn, values[count])) : values[count];
  return true;
}

static bool resolve_field_address(LowerFn *fn, const MsExpr *place, bool from_cell, MirValue *addr) {
  const MsExpr *fields[FIELD_PATH_MAX], *root = NULL;
  uint32_t count = 0;
  MirValue at = MIR_NONE;
  MirTy rty = MIR_VOID;
  if (!field_path(fn, place, fields, &count, &root, from_cell)) return false;
  if (from_cell) {
    if (!closing_cell(fn, root, &at, &rty, NULL, NULL)) return false;
  } else {
    MirTy check = fn_node_ty(fn, root->id);
    for (uint32_t i = 0; i < count; i++) {
      if (fn_ty_data(fn, check)->kind != MK_TYPE) return false;
      check = fn_node_ty(fn, fields[i]->id);
    }
    if (!fn_place_address(fn, root, &at, &rty)) return false;
  }
  for (uint32_t i = 0; i < count; i++) {
    const MirTyData *d = fn_ty_data(fn, rty);
    if (d->kind != MK_TYPE || (from_cell && fn->cx->module->type_defs.ptr[d->id].c_union)) return false;
    at = mir_b_ptr_field(&fn->b, at, d->id, ms_facts_ref(fn->facts, fields[i]->id)->index);
    rty = fn_node_ty(fn, fields[i]->id);
  }
  *addr = at;
  return true;
}

static bool field_address(LowerFn *fn, const MsExpr *place, MirValue *addr) { return resolve_field_address(fn, place, true, addr); }
static bool element_field_address(LowerFn *fn, const MsExpr *place, MirValue *addr) { return resolve_field_address(fn, place, false, addr); }

static bool fn_put_field_chain(LowerFn *fn, const MsExpr *place, MirValue record, MirValue field, MirValue *updated_record, bool store) {
  const MsExpr *fields[FIELD_PATH_MAX], *root = NULL;
  uint32_t count = 0;
  MirValue values[FIELD_PATH_MAX + 1];
  if (!field_path(fn, place, fields, &count, &root, true) || !read_path(fn, fields, count, record, values)) return fn_fail(fn, "a changed field is not a field path");
  MirValue updated = field;
  for (uint32_t i = count; i-- > 0;) {
    if (i > 0) values[i] = mir_b_move_out(&fn->b, values[i], fn_val_ty(fn, values[i]));
    updated = mir_b_emit2(&fn->b, MOP_TypeSet, values[i], updated, mir_imm_field(fn_ty_data(fn, fn_val_ty(fn, values[i]))->id, ms_facts_ref(fn->facts, fields[i]->id)->index), fn_val_ty(fn, values[i]));
  }
  if (updated_record != NULL) *updated_record = updated;
  return !store || fn_put_place(fn, root, updated);
}

bool fn_put_field(LowerFn *fn, const MsExpr *place, MirValue record, MirValue field) {
  return fn_put_field_chain(fn, place, record, field, NULL, true);
}

static bool same_member_path(LowerFn *fn, const MsExpr *a, const MsExpr *b) {
  while (a->kind == MS_E_MEMBER && b->kind == MS_E_MEMBER) {
    const MsRef *ra = ms_facts_ref(fn->facts, a->id), *rb = ms_facts_ref(fn->facts, b->id);
    if (ra == NULL || rb == NULL || ra->kind != MS_REF_FIELD || rb->kind != MS_REF_FIELD || ra->index != rb->index) return false;
    a = a->u.member.left; b = b->u.member.left;
  }
  const MsRef *ra = fn_name_fact(fn, a), *rb = fn_name_fact(fn, b);
  return ra != NULL && rb != NULL && ra->kind == rb->kind && ra->local == rb->local;
}

static bool consume_moved_field(LowerFn *fn, const MsExpr *place) {
  for (uint32_t at = 0; at < fn->nmoved_fields; at++) {
    if (same_member_path(fn, fn->moved_fields[at], place)) { fn->moved_fields[at] = fn->moved_fields[--fn->nmoved_fields]; return true; }
  }
  return false;
}

static void field_hole(LowerFn *fn, MirValue address, MirTy ty) {
  mir_b_put(&fn->b, address, fn_hole(fn, ty));
}

static bool close_or_drop_replaced_field(LowerFn *fn, const MsExpr *place, MirValue old) {
  const MsTy checked = ms_facts_type(fn->facts, place->id);
  if (fn_closer_for(fn, ms_facts_closer(fn->facts, place->id), checked, false)) return fn_close_replaced(fn, checked, old);
  if (fn_val_drops(fn, old)) mir_b_drop(&fn->b, old);
  return true;
}

static bool store_field_in_place(LowerFn *fn, const MsExpr *place, MirValue address, MirValue value) {
  const MirTy field_ty = fn_node_ty(fn, place->id);
  const bool owns = fn_drops(fn, field_ty), closes = fn_closer_for(fn, ms_facts_closer(fn->facts, place->id), ms_facts_type(fn->facts, place->id), false);
  if (!consume_moved_field(fn, place) && (owns || closes)) {
    const MirValue view = mir_b_load(&fn->b, address, field_ty);
    if (!close_or_drop_replaced_field(fn, place, owns ? mir_b_move_out(&fn->b, view, field_ty) : view)) return false;
  }
  if (fn_ty_data(fn, field_ty)->kind == MK_ARRAY) { /* the record keeps its block; the new elements move into it */
    fn_array_move_into(fn, mir_b_load(&fn->b, address, field_ty), value, field_ty);
    return !fn->failed;
  }
  mir_b_store_or_put(&fn->b, address, value, owns);
  return !fn->failed;
}

static bool take_last_resource(LowerFn *fn, const MsExpr *expr, MirValue *value) {
  const MsTy checked = ms_facts_type(fn->facts, expr->id);
  const MsRef *ref = ms_facts_ref(fn->facts, expr->id);
  MirValue slot = MIR_NONE; MirTy rty = MIR_VOID;
  if (fn->placing_member == expr || expr->u.member.left->kind != MS_E_NAME || ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE ||
      !fn_is_last(fn, expr->id) || fn_drops(fn, fn_type(fn, checked)) || !fn_temp_closes(fn, checked) ||
      !closing_local(fn, expr->u.member.left, &slot, &rty) || fn_ty_data(fn, rty)->kind != MK_TYPE || ref == NULL) return false;
  const bool drops = fn_drops(fn, rty);
  mir_b_disown(&fn->b, slot);
  const MirValue rec = mir_b_load_or_take(&fn->b, slot, rty, drops);
  const uint32_t id = fn_ty_data(fn, rty)->id;
  *value = mir_b_type_get(&fn->b, rec, id, ref->index, fn->cx->module->type_defs.ptr[id].fields[ref->index].ty);
  const MirImm mask = fn_close_rest(fn, expr, rec, id, ref->index);
  if (drops) (void)mir_b_emit1(&fn->b, MOP_Release, rec, mask, MIR_NONE);
  return true;
}

bool fn_read_field_in_place(LowerFn *fn, const MsExpr *expr, MirValue *value) {
  if (take_last_resource(fn, expr, value)) return true;
  MirValue address = MIR_NONE;
  if (!field_address(fn, expr, &address)) return false;
  const MirTy ty = fn_node_ty(fn, expr->id);
  *value = mir_b_load(&fn->b, address, ty);
  if (fn->placing_member != expr && ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE && fn_drops(fn, ty)) {
    *value = fn_move_out(fn, *value, ty);
    field_hole(fn, address, ty);
  }
  return true;
}

bool fn_take_field_out(LowerFn *fn, const MsExpr *expr, MirValue *value) {
  const MirTy ty = fn_node_ty(fn, expr->id);
  const MsExpr *fields[FIELD_PATH_MAX], *root = NULL;
  uint32_t count = 0; MirValue slot, record = MIR_NONE; MirTy rty;
  if (fn->placing_member == expr || ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE || !fn_drops(fn, ty) ||
      !field_path(fn, expr, fields, &count, &root, true) || !closing_cell(fn, root, &slot, &rty, NULL, NULL) ||
      !fn_take_field(fn, expr, &record, value)) return false;
  return fn_put_field(fn, expr, record, fn_hole(fn, ty));
}

bool fn_late_field(LowerFn *fn, const MsExpr *expr, MsRef *out) {
  const MsTy left = fn_subst(fn, ms_facts_type(fn->facts, expr->u.member.left->id));
  if (left == MS_TY_NONE || fn->subst.count == 0) return false;
  const MirTyData *data = fn_ty_data(fn, fn_type(fn, left));
  if (data->kind != MK_TYPE) return false;
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[data->id];
  const MsSpan name = ms_names_span(fn->cx->program->names, expr->u.member.name);
  for (uint32_t i = 0; i < def->nfields; i++) {
    if (ms_span_equal(name, ms_names_span(&fn->cx->module->names, def->fields[i].name))) { out->kind = MS_REF_FIELD; out->index = i; return true; }
  }
  return false;
}

bool fn_move_field(LowerFn *fn, const MsExpr *expr, uint32_t index) {
  MirVar owner = 0;
  const MsExpr *left = expr->u.member.left;
  if (fn_owned_local(fn, left, &owner) && fn->b.vars.ptr[owner].mode == MM_MOVE && fn_record_ty(fn, fn->b.vars.ptr[owner].ty) != MIR_VOID) {
    return fn_scope_var_moved(fn, owner, index, ms_facts_type(fn->facts, left->id));
  }
  const MsRef *outer = left->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, left->id) : NULL;
  return outer != NULL && outer->kind == MS_REF_FIELD && fn_owned_local(fn, left->u.member.left, &owner) &&
         fn->b.vars.ptr[owner].mode == MM_MOVE && fn_ty_data(fn, fn->b.vars.ptr[owner].ty)->kind == MK_TYPE &&
         fn_scope_var_moved_part(fn, owner, outer->index, index, ms_facts_type(fn->facts, left->u.member.left->id), ms_facts_type(fn->facts, left->id));
}

bool fn_owns_fields(const LowerFn *fn, MirTy ty, MsTy checked) {
  return fn_ty_data(fn, ty)->kind == MK_TYPE ||
         (fn_record_ty(fn, ty) != MIR_VOID && checked != MS_TY_NONE && ms_check_holds_resource(fn->cx->program, fn_subst(fn, checked)));
}

/* ---- taking/putting places, optional field move (`cur = n.next`), and member assign ---- */

bool fn_take_place(LowerFn *fn, const MsExpr *base, MirValue *out) {
  uint32_t pos = 0;
  if (fn_default_param_place(fn, base, &pos)) { *out = fn->default_args[pos]; return true; }
  MirVar var; MirValue slot; MirTy rty;
  if (fn_owned_local(fn, base, &var)) { *out = mir_b_use_var(&fn->b, var); return true; }
  bool is_param = false;
  if (closing_cell(fn, base, &slot, &rty, &var, &is_param)) {
    const bool drops = fn_drops(fn, rty);
    if (!is_param && drops) mir_b_disown(&fn->b, slot);
    *out = is_param ? mir_b_take(&fn->b, slot, rty) : mir_b_load_or_take(&fn->b, slot, rty, drops);
    return true;
  }
  MsExpr *ctr = NULL, *key = NULL;
  if (base->kind != MS_E_MEMBER && !ms_expr_index(base, &ctr, &key)) {
    return fn_fail(fn, "assignment into this place is not lowered yet (expression kind %d at %u:%u)", (int)base->kind, base->pos.line, base->pos.column);
  }
  MirValue elem = MIR_NONE; MirTy ety = MIR_VOID;
  if (ctr != NULL && fn_place_address(fn, base, &elem, &ety) && fn_drops(fn, ety)) {
    *out = mir_b_take(&fn->b, elem, ety);
    field_hole(fn, elem, ety);
    return true;
  }
  const MirValue inner = fn_expr(fn, base, LW_BORROW);
  if (inner == MIR_NONE || (*out = fn_implicit_clone(fn, inner, true)) == MIR_NONE) return false;
  mir_b_disown(&fn->b, *out);
  return true;
}

static void drop_and_store(LowerFn *fn, MirValue address, MirTy ty, MirValue value) {
  const bool owns = fn_drops(fn, ty);
  if (owns) mir_b_drop(&fn->b, mir_b_take(&fn->b, address, ty));
  mir_b_store_or_put(&fn->b, address, value, owns);
}

static MirValue list_slot_ptr(LowerFn *fn, MirValue list, MirValue at, MirTy elem) {
  const MirTyData *ld = fn_ty_data(fn, fn_val_ty(fn, list));
  const MirTypeDef *ldef = &fn->cx->module->type_defs.ptr[ld->id];
  const MirValue buf = mir_b_type_get(&fn->b, list, ld->id, 0, ldef->fields[0].ty);
  const MirTyData *bd = fn_ty_data(fn, fn_val_ty(fn, buf));
  const MirTypeDef *bdef = &fn->cx->module->type_defs.ptr[bd->id];
  return fn_buf_checked_slot(fn, mir_b_type_get(&fn->b, buf, bd->id, 0, bdef->fields[0].ty),
                             mir_b_type_get(&fn->b, buf, bd->id, 1, bdef->fields[1].ty), at, elem);
}

static bool set_element(LowerFn *fn, const MsExpr *container, const MsExpr *key, MirValue value) {
  MsTyTable *types = &fn->cx->program->types;
  const MsTy owner = fn_subst(fn, fn_read_type(fn, container));
  const MirValue receiver = fn_expr(fn, container, LW_BORROW);
  const MirValue at = receiver == MIR_NONE ? MIR_NONE : fn_expr(fn, key, LW_BORROW);
  if (at == MIR_NONE) return false;
  uint32_t c_len = 0; MsTy c_elem = MS_TY_NONE;
  if (fn_c_array_info(fn, owner, &c_len, &c_elem) && fn_ty_data(fn, fn_type(fn, owner))->kind == MK_ARRAY) {
    return fn_array_store(fn, receiver, at, value, c_len);
  }
  if (fn_c_array_info(fn, owner, &c_len, &c_elem)) {
    const MirValue up = fn_c_array_set(fn, receiver, at, value, fn_val_ty(fn, receiver), c_len, fn_type(fn, c_elem));
    return up != MIR_NONE && fn_put_place(fn, container, up);
  }
  MirTy list_elem = MIR_NONE;
  if (mir_ty_is_list(fn->cx->module, fn_val_ty(fn, receiver), &list_elem) &&
      !ms_check_holds_resource(fn->cx->program, ms_ty_args(types, owner)[0])) {
    drop_and_store(fn, list_slot_ptr(fn, receiver, at, list_elem), list_elem, value);
    return !fn->failed;
  }
  const bool map = ms_ty_is(types, owner, MS_BUILTIN_Map), owns_key = map && fn_val_drops(fn, at);
  MirBlock join = MIR_NONE;
  if (owns_key) {
    MirTy ety = MIR_VOID;
    const MirValue addr = fn_entry_address(fn, receiver, key, &ety);
    if (addr == MIR_NONE) return false;
    const MirBlock insert = mir_b_new_block(&fn->b), replace = mir_b_new_block(&fn->b);
    join = mir_b_new_block(&fn->b);
    mir_b_cond_seal(&fn->b, mir_b_ptr_is_null(&fn->b, addr), insert, replace);
    mir_b_switch_to(&fn->b, replace);
    drop_and_store(fn, addr, ety, value);
    mir_b_jmp(&fn->b, join);
    mir_b_switch_to(&fn->b, insert);
  }
  const MirValue skey = owns_key ? fn_clone(fn, at, fn_val_ty(fn, at)) : at;
  if (skey == MIR_NONE) return false;
  fn->native_arg_moves = (map && skey != at ? 1u << 1 : 0u) | (1u << 2);
  MirValue out = MIR_NONE;
  const bool done = fn_native_on(fn, container, owner, ms_span_of_text(map ? "add" : "set"), 3, (const MirValue[]){receiver, skey, value}, MIR_VOID, &out);
  fn->native_arg_moves = 0;
  if (!done) {
    const MirTyData *od = fn_ty_data(fn, fn_val_ty(fn, receiver));
    if (od->kind == MK_IFACE) {
      const MirIfaceDef *iface = &fn->cx->module->ifaces.ptr[od->id];
      uint32_t set_idx = UINT32_MAX;
      for (uint32_t i = 0; i < iface->nmethods; i++) {
        if (ms_span_is_text(ms_names_span(&fn->cx->module->names, iface->methods[i].name), "set")) set_idx = i;
      }
      if (set_idx == UINT32_MAX) return fn_fail(fn, "an element of this container cannot be assigned yet");
      const MirValue call = fn_emit(fn, MOP_Call, (const MirValue[]){receiver, skey, value}, 3,
                                    (MirImm){.tag = MI_METHOD, .a = od->id, .b = set_idx}, iface->methods[set_idx].ret);
      if (call != MIR_NONE) fn_unwind_site(fn, call);
      return !fn->failed;
    }
    const uint32_t set_fn = lower_named_method(fn->cx, owner, map ? MS_HOOK_ADD : MS_HOOK_SET);
    if (set_fn == MIR_NONE) return fn_fail(fn, "an element of this container cannot be assigned yet");
    const MirTy key_ty = fn->cx->module->funcs.ptr[set_fn].params[1].ty;
    const MirValue key_arg = (fn_val_ty(fn, skey) == MIR_INT && key_ty == MIR_UINT64) ? mir_b_emit1(&fn->b, MOP_Conv, skey, mir_imm_none(), MIR_UINT64) : skey;
    VarSlot held = {0};
    const MirValue slot = fn_var_slot(fn, container, &held, NULL, 0);
    if (slot == MIR_NONE || !fn_lend_writeback(fn, &held)) return false;
    if (map && fn_val_drops(fn, key_arg) && fn_fresh_owner(fn, key_arg)) mir_b_disown(&fn->b, key_arg);
    if (fn_val_drops(fn, value) && fn_fresh_owner(fn, value)) mir_b_disown(&fn->b, value);
    const MirValue call = mir_b_call(&fn->b, set_fn, (const MirValue[]){slot, key_arg, value}, 3);
    if (call != MIR_NONE) fn_unwind_site(fn, call);
    fn_probe_end(fn, false);
    if (!fn_var_slots_back(fn, &held, 1)) return false;
  }
  if (join != MIR_NONE) mir_b_jmp_enter(&fn->b, join);
  return !fn->failed;
}

static bool set_member(LowerFn *fn, const MsExpr *place, MirValue value) {
  const MsRef *ref = ms_facts_ref(fn->facts, place->id);
  const MsExpr *base = place->u.member.left;
  if (ref == NULL || ref->kind != MS_REF_FIELD) return fn_fail(fn, "this member is not a record field");
  MirValue address = MIR_NONE;
  if (field_address(fn, place, &address)) return store_field_in_place(fn, place, address, value);
  MirValue record = MIR_NONE;
  if (!fn_take_place(fn, base, &record)) return false;
  const MirTyData *data = fn_ty_data(fn, fn_val_ty(fn, record));
  if (data->kind != MK_TYPE) return fn_fail(fn, "a field is assigned in a record (found MIR kind %d)", (int)data->kind);
  if (fn->cx->module->type_defs.ptr[data->id].c_union) return fn_put_place(fn, base, fn_c_union_set(fn, value, fn_val_ty(fn, record)));
  const MirTy field_ty = fn_node_ty(fn, place->id);
  if (!consume_moved_field(fn, place) && fn_drops(fn, field_ty)) {
    const MirValue old = mir_b_move_out(&fn->b, mir_b_type_get(&fn->b, record, data->id, ref->index, field_ty), field_ty);
    if (!close_or_drop_replaced_field(fn, place, old)) return false;
  }
  return fn_put_place(fn, base, mir_b_emit2(&fn->b, MOP_TypeSet, record, value, mir_imm_field(data->id, ref->index), fn_val_ty(fn, record)));
}

bool fn_put_place(LowerFn *fn, const MsExpr *place, MirValue value) {
  uint32_t pos = 0;
  if (fn_default_param_place(fn, place, &pos)) { mir_b_disown(&fn->b, value); fn->default_args[pos] = value; return true; }
  if (place->kind == MS_E_MEMBER) return set_member(fn, place, value);
  MsExpr *ctr = NULL, *key = NULL;
  if (ms_expr_index(place, &ctr, &key)) return set_element(fn, ctr, key, value);
  MirVar var; MirValue slot; MirTy rty; bool is_param = false;
  if (closing_cell(fn, place, &slot, &rty, &var, &is_param)) {
    if (is_param) { mir_b_put(&fn->b, slot, value); mir_b_def_var(&fn->b, var, mir_b_load(&fn->b, slot, fn_val_ty(fn, value))); }
    else { const bool owns = fn_drops(fn, rty); if (owns) (void)mir_b_emit1(&fn->b, MOP_ScopeMark, slot, mir_imm_int(MSM_LEND), MIR_NONE); mir_b_store_or_put(&fn->b, slot, value, owns); }
    return !fn->failed;
  }
  if (!fn_owned_local(fn, place, &var)) return fn_fail(fn, "an assignment does not name an owning local");
  mir_b_def_var(&fn->b, var, value);
  return !fn->failed;
}

bool fn_assign_member(LowerFn *fn, const MsStmt *stmt) {
  fn_presolve_keys(fn, stmt->u.assign.target);
  const MirValue value = fn_expr(fn, stmt->u.assign.value, LW_MOVE);
  if (value == MIR_NONE) return false;
  const MsExpr *target = stmt->u.assign.target;
  if (fn_is_c_place(fn, target)) return fn_c_place_write(fn, target, value) && !fn->failed;
  MsExpr *ctr = NULL, *key = NULL;
  if (stmt->u.assign.has_compound && ms_expr_index(target, &ctr, &key)) {
    const MirValue map = fn_expr(fn, ctr, LW_BORROW);
    if (map == MIR_NONE) return false;
    if (mir_ty_is_map(fn->cx->module, fn_val_ty(fn, map), NULL, NULL)) {
      MirTy ety = MIR_VOID;
      const MirValue addr = fn_entry_address(fn, map, key, &ety);
      if (addr == MIR_NONE) return false;
      drop_and_store(fn, addr, ety, value);
      return !fn->failed;
    }
  }
  MirValue ef = MIR_NONE;
  if (target->kind == MS_E_MEMBER && element_field_address(fn, target, &ef)) return store_field_in_place(fn, target, ef, value);
  return fn_put_place(fn, target, value);
}

bool fn_take_opt_field(LowerFn *fn, const MsStmt *stmt, const MsRef *ref, MsName name, MirVar var, MirValue *out) {
  *out = MIR_NONE;
  const MsExpr *m = stmt->u.assign.value;
  const MsRef *field = m != NULL && m->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, m->id) : NULL;
  if (field == NULL || field->kind != MS_REF_FIELD || ms_facts_use(fn->facts, m->id) != MS_USE_MOVE) return true;
  const uint32_t at = fn_closing_at(fn, ref, name);
  MirValue old = MIR_NONE, slot = MIR_NONE;
  MirTy old_ty = MIR_VOID;
  if (at != UINT32_MAX) {
    if (stmt->u.assign.has_compound || (ref->kind == MS_REF_LOCAL && fn->slots[ref->local].shared != 0)) return true;
    slot = fn->slots[at].closing; old_ty = fn->slots[at].closing_ty;
  } else {
    if (fn->b.vars.ptr[var].mode != MM_MOVE) return true;
    old = mir_b_use_var(&fn->b, var); old_ty = fn_val_ty(fn, old);
  }
  const MirTyData *od = fn_ty_data(fn, old_ty);
  if (od->is_opt == false || !fn_drops(fn, od->elem) || fn_ty_data(fn, od->elem)->kind != MK_TYPE) return true;
  fn->or_view = m->u.member.left;
  const MirValue view = fn_expr(fn, m->u.member.left, LW_BORROW);
  fn->or_view = NULL;
  const MirInst *vdef = view == MIR_NONE ? NULL : mir_b_def_inst(&fn->b, view, NULL);
  const MirInst *src_def = vdef != NULL && vdef->nargs != 0 && slot != MIR_NONE ? mir_b_def_inst(&fn->b, vdef->args[0], NULL) : NULL;
  MirMode vmode = MM_MOVE;
  const bool matches = vdef != NULL && vdef->nargs != 0 && mir_result_mode(fn->cx->module, &fn->b.func, vdef, &vmode) && vmode == MM_BORROW &&
                       (vdef->args[0] == old || (slot != MIR_NONE && src_def != NULL && src_def->op == MOP_Load && src_def->nargs == 1 && src_def->args[0] == slot));
  if (!matches) return !fn->failed;
  if (slot != MIR_NONE) old = mir_b_take(&fn->b, slot, old_ty);
  const uint32_t rid = fn_ty_data(fn, od->elem)->id;
  const MirTy fty = fn_node_ty(fn, m->id);
  const MirValue unboxed = mir_b_opt_unbox(&fn->b, old, od->elem);
  const MirValue taken = mir_b_move_out(&fn->b, mir_b_type_get(&fn->b, unboxed, rid, field->index, fty), fty);
  (void)mir_b_emit1(&fn->b, MOP_Release, unboxed, mir_type_mask_one(fn->cx->module, rid, 0, field->index), MIR_NONE);
  if (slot != MIR_NONE) mir_b_put(&fn->b, slot, taken);
  *out = taken;
  return !fn->failed;
}

bool lists_in_place(LowerFn *fn, const MsExpr *expr) {
  MsExpr *ctr = NULL, *key = NULL;
  if (expr->kind == MS_E_NAME) return true;
  if (expr->kind == MS_E_MEMBER) return lists_in_place(fn, expr->u.member.left);
  return ms_expr_index(expr, &ctr, &key) && ms_ty_is(&fn->cx->program->types, fn_node_checked(fn, ctr->id), MS_BUILTIN_List) && lists_in_place(fn, ctr);
}

static bool list_element_addr(LowerFn *fn, const MsExpr *place, MirValue *addr) {
  MsExpr *ctr = NULL, *key = NULL; *addr = MIR_NONE;
  if (!ms_expr_index(place, &ctr, &key) || !fn_is_list(fn, ctr)) return false;
  MirTy ety = MIR_VOID;
  return (fn_place_changeable(fn, ctr) || lists_in_place(fn, ctr)) && fn_place_address(fn, place, addr, &ety);
}

bool fn_place_address(LowerFn *fn, const MsExpr *place, MirValue *addr, MirTy *ty) {
  MsExpr *ctr = NULL, *key = NULL, *o = NULL, *ok = NULL;
  if (!fn_entry_read_parts(fn, place, &ctr, &key) || !(fn_place_changeable(fn, ctr) || lists_in_place(fn, ctr))) return false;
  MirValue holder = MIR_NONE;
  if (ms_expr_index(ctr, &o, &ok)) {
    MirValue held = MIR_NONE; MirTy hty = MIR_VOID;
    if (!fn_place_address(fn, ctr, &held, &hty)) return false;
    holder = mir_b_load(&fn->b, held, hty);
  } else holder = fn_expr(fn, ctr, LW_BORROW);
  if (holder == MIR_NONE) return false;
  MirTy list_elem = MIR_NONE;
  if (mir_ty_is_list(fn->cx->module, fn_val_ty(fn, holder), &list_elem)) {
    const MirValue at = fn_expr(fn, key, LW_BORROW);
    if (at == MIR_NONE) return false;
    *ty = list_elem;
    *addr = list_slot_ptr(fn, holder, at, list_elem);
    return true;
  }
  if (!mir_ty_is_map_or_set(fn->cx->module, fn_val_ty(fn, holder))) {
    const MsTy owner = fn_subst(fn, fn_read_type(fn, ctr));
    const uint32_t slot_fn = lower_named_method(fn->cx, owner, MS_HOOK_SLOT);
    if (slot_fn == MIR_NONE) return false;
    const MirValue at = fn_expr(fn, key, LW_BORROW);
    if (at == MIR_NONE) return false;
    const MirTy key_ty = fn->cx->module->funcs.ptr[slot_fn].params[1].ty;
    const MirValue key_arg = (fn_val_ty(fn, at) == MIR_INT && key_ty == MIR_UINT64)
                                 ? mir_b_emit1(&fn->b, MOP_Conv, at, mir_imm_none(), MIR_UINT64)
                                 : at;
    VarSlot vslot = {0};
    const MirValue cslot = fn_var_slot(fn, ctr, &vslot, NULL, 0);
    if (cslot == MIR_NONE || !fn_lend_writeback(fn, &vslot)) return false;
    const MirValue ptr = mir_b_call(&fn->b, slot_fn, (const MirValue[]){cslot, key_arg}, 2);
    if (ptr == MIR_NONE) return false;
    fn_unwind_site(fn, ptr); fn_probe_end(fn, false);
    if (!fn_var_slots_back(fn, &vslot, 1)) return false;
    *ty = fn_node_ty(fn, place->id); *addr = ptr; return true;
  }
  MirTy map_k = MIR_NONE;
  (void)mir_ty_is_map(fn->cx->module, fn_val_ty(fn, holder), &map_k, NULL);
  const MirValue address = fn_entry_address(fn, holder, key, ty);
  if (address == MIR_NONE) return false;
  const MirBlock hit = lower_branch_fail(&fn->b, mir_b_ptr_is_null(&fn->b, address), true, false);
  fn_fault_missing_key(fn, fn_operand_slot(fn, key, true), map_k);
  mir_b_switch_to(&fn->b, hit);
  *addr = address;
  return true;
}

bool fn_mutable_place_address(LowerFn *fn, const MsExpr *place, bool include_closing_local, bool include_element_field, MirValue *addr) {
  *addr = MIR_NONE;
  if (place == NULL) return false;
  if (fn_stored_place_address(fn, place, addr)) return true;
  if (list_element_addr(fn, place, addr)) return true;
  MirTy ety = MIR_VOID;
  if (include_closing_local && closing_local(fn, place, addr, &ety)) return true;
  if (place->kind == MS_E_MEMBER && (field_address(fn, place, addr) || (include_element_field && element_field_address(fn, place, addr)))) return true;
  MsExpr *ctr = NULL, *key = NULL;
  return ms_expr_index(place, &ctr, &key) && !fn_is_list(fn, ctr) && fn_place_address(fn, place, addr, &ety);
}

static bool presolve_keys_impl(LowerFn *fn, const MsExpr *place, bool nested) {
  place = fn_place_root(place, false, true);
  MsExpr *ctr = NULL, *key = NULL;
  if (!ms_expr_index(place, &ctr, &key)) return false;
  (void)presolve_keys_impl(fn, ctr, true);
  if (fn_node_checked(fn, key->id) == MS_TY_NONE || fn->npresolved == MS_COUNT_OF(fn->presolved)) return false;
  const MirValue val = fn_expr(fn, key, LW_BORROW);
  if (val == MIR_NONE) return false;
  fn->presolved[fn->npresolved].expr = key; fn->presolved[fn->npresolved++].value = val;
  MirValue elem = MIR_NONE; MirTy ety = MIR_VOID;
  if (!list_element_addr(fn, place, &elem) && nested && ms_ty_is(&fn->cx->program->types, fn_subst(fn, fn_read_type(fn, ctr)), MS_BUILTIN_Map)) (void)fn_place_address(fn, place, &elem, &ety);
  return true;
}
void fn_presolve_keys(LowerFn *fn, const MsExpr *place) { (void)presolve_keys_impl(fn, place, false); }
void fn_presolve_receiver_keys(LowerFn *fn, const MsExpr *place) { (void)presolve_keys_impl(fn, place, true); }

static bool try_boxed_payload(LowerFn *fn, const MsExpr *expr, const MsExpr *place, MirValue home, VarSlot *out) {
  const MirTy opt_ty = fn_node_ty(fn, place->id);
  const MirTyData *opt = fn_ty_data(fn, opt_ty);
  if (opt->is_opt == false || !mir_ty_opt_boxed(fn->cx->module, opt->elem) || home == MIR_NONE || !fn_can_try_opt(fn)) return false;
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const MirValue held = mir_b_load(&fn->b, home, opt_ty);
  const MirBlock some = lower_branch_fail(&fn->b, mir_b_opt_is_some(&fn->b, held), false, false);
  MirValue abs = fn_ty_data(fn, fn->ret)->is_opt ? mir_b_opt_none(&fn->b, fn->ret) : fn_default_result(fn);
  if (abs != MIR_NONE) mir_b_disown(&fn->b, abs);
  fn_scope_unwind(fn, 0);
  mir_b_ret(&fn->b, abs);
  mir_b_switch_to(&fn->b, some);
  *out = (VarSlot){place, mir_b_emit1(&fn->b, MOP_Conv, held, mir_imm_none(), MIR_PTR), MIR_NONE, MIR_NONE, opt->elem, MIR_NONE, true, false, NULL};
  return true;
}

MirValue fn_try_var_slot(LowerFn *fn, const MsExpr *expr, VarSlot *out) {
  const MsExpr *place = expr->u.bin.left, *base = place->kind == MS_E_MEMBER ? place->u.member.left : NULL;
  MirValue taken = MIR_NONE, record = MIR_NONE, home = MIR_NONE;
  VarSlot *outer = NULL;
  if (base != NULL && base->kind == MS_E_UNARY && base->op == MS_U_TRY && !fn_place_changeable(fn, place)) {
    outer = MS_ARENA_NEW(&fn->cx->module->arena, VarSlot);
    const MirValue payload = fn_try_var_slot(fn, base, outer);
    const MsRef *field = ms_facts_ref(fn->facts, place->id);
    const MirTyData *owner = payload != MIR_NONE ? fn_ty_data(fn, outer->ty) : NULL;
    if (payload == MIR_NONE || field == NULL || owner == NULL || owner->kind != MK_TYPE) return MIR_NONE;
    taken = mir_b_take(&fn->b, (home = mir_b_ptr_field(&fn->b, payload, owner->id, field->index)), fn_node_ty(fn, place->id));
  } else if (field_address(fn, place, &home) && try_boxed_payload(fn, expr, place, home, out)) {
    return out->slot;
  } else if (list_element_addr(fn, place, &home)) {
    if (home == MIR_NONE) return MIR_NONE;
    taken = mir_b_take(&fn->b, home, fn_node_ty(fn, place->id));
  } else if (!fn_take_field(fn, place, &record, &taken) && !fn_take_place(fn, place, &taken)) return MIR_NONE;
  if (taken == MIR_NONE) return MIR_NONE;
  const MirTy opt_ty = fn_val_ty(fn, taken);
  const MirTyData *opt = fn_ty_data(fn, opt_ty);
  if (opt->is_opt == false || !fn_can_try_opt(fn)) return fn_fail_val(fn, "`?` on a nullable needs a function that returns a nullable or nothing");
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const MirBlock some = lower_branch_fail(&fn->b, mir_b_opt_is_some(&fn->b, taken), false, false);
  if (home != MIR_NONE) {
    mir_b_store_or_put(&fn->b, home, taken, fn_drops(fn, opt_ty));
    if (outer != NULL && !fn_var_slots_back(fn, outer, 1)) return MIR_NONE;
  } else if (!(record != MIR_NONE ? fn_put_field(fn, place, record, taken) : fn_put_place(fn, place, taken))) return MIR_NONE;
  MirValue abs = fn_ty_data(fn, fn->ret)->is_opt ? mir_b_opt_none(&fn->b, fn->ret) : fn_default_result(fn);
  if (abs != MIR_NONE) mir_b_disown(&fn->b, abs);
  fn_scope_unwind(fn, 0);
  mir_b_ret(&fn->b, abs);
  mir_b_switch_to(&fn->b, some);
  const bool owns = fn_drops(fn, opt->elem);
  const MirValue slot = mir_b_slot(&fn->b, opt->elem);
  mir_b_store_or_put(&fn->b, slot, owns ? mir_b_opt_unbox(&fn->b, taken, opt->elem) : mir_b_opt_get(&fn->b, taken, opt->elem), owns);
  *out = (VarSlot){place, slot, record, home, opt->elem, opt_ty, false, false, outer};
  return slot;
}

static bool is_place_call(LowerFn *fn, const MsExpr *expr);
MirValue fn_var_slot(LowerFn *fn, const MsExpr *place, VarSlot *out, const VarSlot *earlier, uint32_t nearlier) {
  if (place->kind == MS_E_UNARY && place->op == MS_U_TRY && fn_try_place_changeable(fn, place->u.bin.left)) return fn_try_var_slot(fn, place, out);
  const MsRef *named = fn_name_fact(fn, place);
  MirValue elem = MIR_NONE, owned = MIR_NONE, record = MIR_NONE;
  if (named != NULL && named->kind == MS_REF_PARAM && fn->param_vars == NULL && fn->default_base != MIR_NONE && fn->default_call == NULL) {
    const MirTyData *d = fn_ty_data(fn, fn->default_record_ty);
    if (d->kind != MK_TYPE || named->local >= fn->cx->module->type_defs.ptr[d->id].nfields) return fn_fail_val(fn, "a field default reads a field its record does not have");
    elem = mir_b_ptr_field(&fn->b, fn->default_base, d->id, named->local);
    *out = (VarSlot){.slot = elem, .record = MIR_NONE, .home = MIR_NONE, .optional = MIR_NONE, .in_place = true};
    return elem;
  }
  if (fn->default_call != NULL && named != NULL && named->kind == MS_REF_PARAM) {
    const uint32_t at = fn->default_has_self && named->local > 0 ? named->local - 1 : named->local;
    if (at < fn->default_call->arg_count && (fn->default_call->args[at].flags & MS_PARAM_VAR) != 0 && fn->default_args[at] != MIR_NONE) {
      *out = (VarSlot){.slot = fn->default_args[at], .record = MIR_NONE, .home = MIR_NONE, .optional = MIR_NONE, .in_place = true};
      return fn->default_args[at];
    }
  }
  if (fn_is_c_place(fn, place)) return fn_c_place_var_slot(fn, place, out);
  if (fn_mutable_place_address(fn, place, true, true, &elem) || (is_place_call(fn, place) && fn_borrow_address(fn, place, &elem))) {
    *out = (VarSlot){.place = place, .slot = elem, .ty = MIR_NONE, .record = MIR_NONE, .home = MIR_NONE, .optional = MIR_NONE, .in_place = true};
    return elem;
  }
  MsExpr *idx = NULL, *ik = NULL;
  const bool is_place = place->kind == MS_E_NAME || place->kind == MS_E_MEMBER || ms_expr_index(place, &idx, &ik);
  bool shared = false;
  if (is_place) {
    for (uint32_t at = 0; at < nearlier && !shared; at++) {
      const MsExpr *f1[FIELD_PATH_MAX], *f2[FIELD_PATH_MAX], *r1 = NULL, *r2 = NULL;
      uint32_t c1 = 0, c2 = 0;
      const MsRef *ra, *rb;
      MirValue vals[FIELD_PATH_MAX + 1];
      if (earlier[at].record != MIR_NONE && earlier[at].place != NULL && field_path(fn, earlier[at].place, f1, &c1, &r1, true) &&
          field_path(fn, place, f2, &c2, &r2, true) && (ra = fn_name_fact(fn, r1)) != NULL && (rb = fn_name_fact(fn, r2)) != NULL &&
          ra->kind == rb->kind && ra->local == rb->local && read_path(fn, f2, c2, earlier[at].record, vals)) {
        record = earlier[at].record; owned = vals[c2]; shared = true;
      }
    }
    if (!shared && !fn_take_field(fn, place, &record, &owned) && !fn_take_place(fn, place, &owned)) return MIR_NONE;
  } else {
    owned = fn_expr(fn, place, LW_MOVE);
    const MsTy checked = fn_node_checked(fn, place->id);
    const MirValue kept = owned != MIR_NONE && fn->temps && checked != MS_TY_NONE ? fn_pending_own(fn, checked, owned) : MIR_NONE;
    if (kept != MIR_NONE) { *out = (VarSlot){.slot = kept, .ty = fn_val_ty(fn, owned), .record = MIR_NONE, .home = MIR_NONE, .optional = MIR_NONE, .in_place = true}; return kept; }
    if (owned != MIR_NONE) fn_disown_if_drop(fn, owned);
  }
  if (owned == MIR_NONE) return MIR_NONE;
  if (shared && fn_val_drops(fn, owned)) owned = mir_b_move_out(&fn->b, owned, fn_val_ty(fn, owned));
  const MirTy ty = fn_val_ty(fn, owned), slot = mir_b_slot_with(&fn->b, ty, owned, fn_drops(fn, ty));
  *out = (VarSlot){is_place ? place : NULL, slot, record, MIR_NONE, ty, MIR_NONE, false, false, NULL};
  return slot;
}

static bool slot_back(LowerFn *fn, VarSlot *slots, uint32_t count, uint32_t at) {
  if (slots[at].in_place) return true;
  if (slots[at].c_memory) return fn_c_place_back(fn, &slots[at]);
  const MirValue upd = mir_b_load_or_take(&fn->b, slots[at].slot, slots[at].ty, fn_drops(fn, slots[at].ty));
  if (slots[at].optional == MIR_NONE && slots[at].place == NULL) {
    if (fn_drops(fn, slots[at].ty)) mir_b_drop(&fn->b, upd);
    return true;
  }
  const MirValue val = slots[at].optional != MIR_NONE ? fn_opt_some(fn, upd, slots[at].optional) : upd;
  if (slots[at].optional != MIR_NONE && slots[at].home != MIR_NONE) {
    mir_b_store_or_put(&fn->b, slots[at].home, val, fn_drops(fn, slots[at].optional));
    return true;
  }
  if (slots[at].record == MIR_NONE) return fn_put_place(fn, slots[at].place, val);
  const MirValue old = slots[at].record;
  MirValue rec = old;
  bool shared = false;
  for (uint32_t later = at + 1; later < count; later++) shared |= slots[later].record == old;
  if (!fn_put_field_chain(fn, slots[at].place, old, val, &rec, !shared)) return false;
  for (uint32_t later = at + 1; later < count; later++) if (slots[later].record == old) slots[later].record = rec;
  return true;
}

bool fn_var_slots_back(LowerFn *fn, VarSlot *slots, uint32_t count) {
  for (uint32_t at = 0; at < count; at++) {
    if (!slot_back(fn, slots, count, at) || (slots[at].outer != NULL && !fn_var_slots_back(fn, slots[at].outer, 1))) return false;
  }
  return true;
}

/* ---- place calls & address results (merged from lower_place.c) ---- */

enum { PLACE_OK_CASE = 0 };

static bool is_place_call(LowerFn *fn, const MsExpr *expr) {
  const MsCall *call = expr != NULL && expr->kind == MS_E_CALL ? ms_facts_call(fn->facts, expr->id) : NULL;
  return call != NULL && ms_ty_result_ref(&fn->cx->program->types, call->callee_ty) &&
         ms_own_call_is_place(fn->cx->program, fn->facts, expr) && !lower_ty_is_view(fn->cx->module, fn_node_ty(fn, expr->id));
}

static bool names_place(LowerFn *fn, const MsExpr *expr) {
  if (expr->kind == MS_E_CALL) return is_place_call(fn, expr);
  const MsExpr *root = fn_place_root(expr, true, false);
  return root != NULL && (root->kind == MS_E_NAME || (root->kind == MS_E_CALL && is_place_call(fn, root)));
}

bool fn_held_argument(LowerFn *fn, const MsCall *call, uint32_t at, const MsExpr *written, MirValue *out) {
  if (call != NULL && ms_own_call_borrows(fn->cx->program, call, at) && names_place(fn, written) && fn_borrow_address(fn, written, out)) return true;
  const MirValue value = fn->failed ? MIR_NONE : fn_expr(fn, written, LW_BORROW);
  if (value == MIR_NONE) return false;
  *out = mir_b_slot_with(&fn->b, fn_val_ty(fn, value), value, false);
  return true;
}

static bool is_raw_view(LowerFn *fn, const MsExpr *expr) {
  const MsCall *call = expr->kind == MS_E_CALL ? ms_facts_call(fn->facts, expr->id) : NULL;
  const MsSymbolId id = call != NULL && call->callee.kind == MS_REF_FUNCTION ? fn_symbol_at(fn->cx, call->callee.decl) : 0;
  if (id == 0 || !fn_is_raw_function(fn, id)) return false;
  const MsName name = fn->cx->program->symbols.ptr[id].name;
  return (expr->u.call.args.len == 1 && lower_name_is(fn->cx, name, "buf_view_ptr")) ||
         (expr->u.call.args.len == 3 && lower_name_is(fn->cx, name, "buf_view_at"));
}

static bool call_place_address(LowerFn *fn, const MsExpr *expr, MirValue *addr) {
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  const MsExpr *callee = fn_call_callee(expr);
  LowerTarget target = {0};
  const bool operation = call->callee.kind == MS_REF_OPERATION && callee->kind == MS_E_MEMBER;
  if (call->arg_count > LOWER_MAX_ARGS || (!operation && !fn_callee_target(fn, call, &target))) return false;
  target.place = true;
  MirValue args[LOWER_MAX_ARGS];
  const bool recv = (call->callee.kind == MS_REF_METHOD || operation) && callee->kind == MS_E_MEMBER;
  const bool dynamic = operation && fn_ty_data(fn, fn_type(fn, fn_read_type(fn, callee->u.member.left)))->kind == MK_IFACE;
  for (uint32_t at = 0; at < call->arg_count; at++) {
    const MsExpr *written = call->args[at].source == MS_ARG_WRITTEN ? fn_written_arg(expr, call->args[at].node.node) : NULL;
    if (written == NULL && recv && at == 0) written = callee->u.member.left;
    if (written == NULL) return false;
    if (dynamic && (at == 0 || fn_ty_data(fn, fn_type(fn, fn_read_type(fn, written)))->kind == MK_IFACE)) {
      if ((args[at] = fn_expr(fn, written, LW_BORROW)) == MIR_NONE) return false;
      continue;
    }
    const uint8_t flags = call->args[at].flags;
    if ((flags & MS_PARAM_VAR) != 0) { if (!fn_borrow_address(fn, written, &args[at])) return false; continue; }
    if ((flags & MS_PARAM_MOVE) != 0) { if ((args[at] = fn_expr(fn, written, LW_MOVE)) == MIR_NONE) return false; continue; }
    if (!fn_held_argument(fn, call, at, written, &args[at])) return false;
  }
  if (dynamic) {
    const MirTyData *iface = fn_ty_data(fn, fn_val_ty(fn, args[0]));
    const uint32_t index = fn_operation_index(fn, callee, call->callee.index);
    mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
    *addr = fn_emit(fn, MOP_Call, args, call->arg_count, (MirImm){.tag = MI_METHOD, .a = iface->id, .b = index}, MIR_PTR);
    fn_unwind_site(fn, *addr);
    return !fn->failed;
  }
  uint32_t func = operation ? lower_operation_method(fn->cx, fn_subst(fn, fn_read_type(fn, callee->u.member.left)), callee->u.member.name, NULL, 0, fn_subst(fn, call->callee_ty), true)
                            : fn_target_instance(fn, expr, call, &target);
  if (operation && func != MIR_NONE && fn->cx->module->funcs.ptr[func].ret != MIR_PTR) func = MIR_NONE;
  if (func == MIR_NONE || !fn_adapt_function_args(fn, func, call, args)) return false;
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  *addr = mir_b_call(&fn->b, func, args, call->arg_count);
  fn_unwind_site(fn, *addr);
  return !fn->failed;
}

static MirValue present_part(LowerFn *fn, MirValue addr, MirTy opt) {
  const MirValue held = mir_b_load(&fn->b, addr, opt);
  const LowerPick pick = lower_pick_begin(&fn->b, mir_b_opt_is_some(&fn->b, held), MIR_PTR, MM_BORROW);
  lower_pick_else(&fn->b, &pick, mir_b_ptr_alt(&fn->b, addr, mir_b_opt_alt(&fn->b, opt), MIR_OPT_SOME, 0));
  return lower_pick_end(&fn->b, &pick, mir_b_ptr_null(&fn->b));
}

static bool part_path(LowerFn *fn, const MsExpr *expr, MirValue *addr, MirTy *ty) {
  if (expr->kind == MS_E_NAME) {
    const uint32_t at = fn_closing_index(fn, fn_name_fact(fn, expr), MS_NAME_EMPTY);
    if (at == UINT32_MAX || fn->slots[at].closing == MIR_NONE) return false;
    const bool part = fn->slots[at].part_addr != MIR_NONE;
    *addr = part ? fn->slots[at].part_addr : fn->slots[at].closing;
    *ty = part ? fn_ty_data(fn, fn->slots[at].closing_ty)->elem : fn->slots[at].closing_ty;
    return true;
  }
  const MsRef *ref = expr->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, expr->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_FIELD || !part_path(fn, expr->u.member.left, addr, ty)) return false;
  const MirTyData *d = fn_ty_data(fn, *ty);
  if (d->is_opt) { *addr = mir_b_ptr_alt(&fn->b, *addr, d->id, MIR_OPT_SOME, 0); *ty = d->elem; d = fn_ty_data(fn, *ty); }
  if (d->kind != MK_TYPE || fn->cx->module->type_defs.ptr[d->id].c_union) return false;
  *addr = mir_b_ptr_field(&fn->b, *addr, d->id, ref->index);
  *ty = fn->cx->module->type_defs.ptr[d->id].fields[ref->index].ty;
  return true;
}

static bool nullable_address(LowerFn *fn, const MsExpr *expr, MirValue *addr) {
  if (ms_own_call_place(fn->cx->program, fn->facts, expr) == MS_PLACE_NULLABLE && !lower_ty_is_view(fn->cx->module, fn_node_ty(fn, expr->id))) return call_place_address(fn, expr, addr);
  if (expr->kind != MS_E_CALL) {
    const uint32_t at = expr->kind == MS_E_NAME ? fn_closing_index(fn, fn_name_fact(fn, expr), MS_NAME_EMPTY) : UINT32_MAX;
    if (at != UINT32_MAX && fn->slots[at].part_addr != MIR_NONE) { *addr = fn->slots[at].part_addr; return true; }
    const MirTy opt = fn_node_ty(fn, expr->id);
    MirValue held = MIR_NONE;
    if (!fn_ty_data(fn, opt)->is_opt || !fn_names_outer_part(fn, expr) || !fn_borrow_address(fn, expr, &held)) return false;
    *addr = present_part(fn, held, opt);
    return true;
  }
  if (ms_own_native_get(fn->cx->program, fn->facts, expr) != MS_NATIVE_GET_MAP) return false;
  const MirValue map = fn_expr(fn, expr->u.call.callee->u.member.left, LW_BORROW);
  MirTy entry = MIR_VOID;
  *addr = map == MIR_NONE ? MIR_NONE : fn_entry_address(fn, map, expr->u.call.args.ptr[0].value, &entry);
  return *addr != MIR_NONE;
}

bool fn_borrow_address(LowerFn *fn, const MsExpr *expr, MirValue *addr) {
  *addr = MIR_NONE;
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR) {
    MirValue found = MIR_NONE, other = MIR_NONE;
    if (!nullable_address(fn, expr->u.bin.left, &found)) return false;
    const LowerPick pick = lower_pick_begin(&fn->b, mir_b_ptr_is_null(&fn->b, found), MIR_PTR, MM_BORROW);
    if (!fn_borrow_address(fn, expr->u.bin.right, &other)) return false;
    lower_pick_else(&fn->b, &pick, other);
    *addr = lower_pick_end(&fn->b, &pick, found);
    return true;
  }
  if (is_place_call(fn, expr)) return call_place_address(fn, expr, addr);
  if (expr->kind == MS_E_CALL) {
    if (!is_raw_view(fn, expr)) return false;
    if (expr->u.call.args.len == 1) {
      *addr = fn_expr(fn, expr->u.call.args.ptr[0].value, LW_BORROW);
      return *addr != MIR_NONE;
    }
    const MsCall *call = ms_facts_call(fn->facts, expr->id);
    const MirValue base = fn_expr(fn, expr->u.call.args.ptr[0].value, LW_BORROW);
    const MirValue bound = base == MIR_NONE ? MIR_NONE : fn_expr(fn, expr->u.call.args.ptr[1].value, LW_BORROW);
    const MirValue idx = bound == MIR_NONE ? MIR_NONE : fn_expr(fn, expr->u.call.args.ptr[2].value, LW_BORROW);
    if (idx == MIR_NONE || call == NULL || call->type_arg_count != 1) return false;
    *addr = fn_buf_checked_slot(fn, base, bound, idx, fn_type(fn, call->type_args[0]));
    return *addr != MIR_NONE;
  }
  if (expr->kind == MS_E_MEMBER) {
    const MsRef *fref = ms_facts_ref(fn->facts, expr->id);
    const MirTyData *bd = fref != NULL && fref->kind == MS_REF_FIELD ? fn_ty_data(fn, fn_type(fn, fn_read_type(fn, expr->u.member.left))) : NULL;
    MirValue base = MIR_NONE;
    if (bd != NULL && bd->kind == MK_TYPE && fn_borrow_address(fn, expr->u.member.left, &base)) { *addr = mir_b_ptr_field(&fn->b, base, bd->id, fref->index); return true; }
  }
  MirVar var = 0;
  const MsExpr *root = fn_place_root(expr, true, false);
  const uint32_t cell = root != NULL && root->kind == MS_E_NAME ? fn_closing_index(fn, fn_name_fact(fn, root), MS_NAME_EMPTY) : UINT32_MAX;
  const bool part = cell != UINT32_MAX && fn->slots[cell].part_addr != MIR_NONE;
  if (!part && expr->kind == MS_E_NAME && fn_closing_param(fn, expr, addr, &var)) return true;
  if (!part && fn_mutable_place_address(fn, expr, true, true, addr)) return true;
  MirTy ty = MIR_VOID;
  if (!fn->place || fn->failed || !part_path(fn, expr, addr, &ty)) return false;
  const MirTyData *d = fn_ty_data(fn, ty);
  if (d->is_opt && !fn_ty_data(fn, fn_type(fn, fn_read_type(fn, expr)))->is_opt) *addr = mir_b_ptr_alt(&fn->b, *addr, d->id, MIR_OPT_SOME, 0);
  return true;
}

static bool held_from_places(LowerFn *fn, const MsExpr *expr) {
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  const MsExpr *callee = fn_call_callee(expr);
  if (ms_own_call_takes_receiver(fn->cx->program, fn->facts, expr)) return false;
  for (uint32_t at = 0; at < call->arg_count; at++) {
    const MsExpr *written = call->args[at].source == MS_ARG_WRITTEN ? fn_written_arg(expr, call->args[at].node.node) : NULL;
    if (written == NULL && at == 0 && callee->kind == MS_E_MEMBER) written = callee->u.member.left;
    if (written == NULL || !ms_own_call_borrows(fn->cx->program, call, at)) continue;
    if (!names_place(fn, written) || (written->kind == MS_E_CALL && !held_from_places(fn, written))) return false;
    const MsExpr *root = fn_place_root(written, true, false);
    if (root != NULL && root != written && root->kind == MS_E_CALL && !held_from_places(fn, root)) return false;
  }
  return true;
}

bool fn_bind_place_call(LowerFn *fn, const MsStmt *stmt, uint32_t local) {
  const MsExpr *value = stmt->u.bind.value;
  if (!stmt->u.bind.is_mutable || fn->slots == NULL || fn->default_call != NULL || local >= fn->nvars ||
      (fn->slots[local].flags & LF_CHANGED) == 0) return false;
  if (!is_place_call(fn, value)) {
    if (value->kind != MS_E_CALL || !ms_own_call_is_place(fn->cx->program, fn->facts, value)) return false;
    const MsSpan file = fn->cx->module->files.ptr[fn->b.func.loc.file != MIR_NONE ? fn->b.func.loc.file : 0];
    return fn_user_fail(fn, "%.*s:%u:%u: cannot change this `var` in place: with the types used here the call gives text, bytes or an interface value, "
                            "which is a view and not a part of its owner; change the owner itself, or build a value of your own to change",
                        (int)file.len, (const char *)file.ptr, value->pos.line, value->pos.column);
  }
  if (!held_from_places(fn, value)) return false;
  const MirTy ty = fn_node_ty(fn, value->id);
  MirValue addr = MIR_NONE;
  if (fn_ty_data(fn, ty)->kind == MK_VOID || mir_is_scalar(fn->cx->module, ty) || !call_place_address(fn, value, &addr)) return false;
  return fn_bind_address(fn, local, ty, addr);
}

bool fn_bind_var_field(LowerFn *fn, const MsStmt *stmt, uint32_t local) {
  const MsExpr *value = stmt->u.bind.value;
  if (!fn_borrows_var_field(fn, stmt) || fn->slots == NULL || fn->default_call != NULL || local >= fn->nvars) return false;
  MirValue addr = MIR_NONE;
  if (!fn_mutable_place_address(fn, value, true, true, &addr)) return fn_fail(fn, "a `var` borrow of a field has no address at %u:%u", value->pos.line, value->pos.column);
  return fn_bind_address(fn, local, fn_node_ty(fn, value->id), addr);
}

bool fn_names_outer_part(LowerFn *fn, const MsExpr *expr) {
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR) return fn_names_outer_part(fn, expr->u.bin.right);
  if (expr->kind == MS_E_CALL) return is_place_call(fn, expr) || is_raw_view(fn, expr);
  const MsExpr *root = fn_place_root(expr, true, false);
  if (root != NULL && root->kind == MS_E_CALL) return is_place_call(fn, root);
  const MsRef *ref = root != NULL && root->kind == MS_E_NAME ? fn_name_fact(fn, root) : NULL;
  if (ref == NULL) return false;
  if (ref->kind == MS_REF_PARAM) return true;
  return ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->slots != NULL &&
         fn->slots[ref->local].shared == LOWER_SHARED_BORROWED && fn->slots[ref->local].closing != MIR_NONE;
}

bool fn_result_address(LowerFn *fn, const MsExpr *expr, MirValue *addr) {
  *addr = MIR_NONE;
  if (fn->place_nullable && ms_ty_is(&fn->cx->program->types, fn_subst(fn, ms_facts_type(fn->facts, expr->id)), MS_BUILTIN_Nullable)) {
    const MsRef *ref = expr->kind == MS_E_NAME ? ms_facts_ref(fn->facts, expr->id) : NULL;
    if (ref != NULL && ref->kind == MS_REF_CASE) { *addr = mir_b_ptr_null(&fn->b); return true; }
    return nullable_address(fn, expr, addr);
  }
  return fn_names_outer_part(fn, expr) && fn_borrow_address(fn, expr, addr);
}

bool fn_if_part(LowerFn *fn, const MsExpr *cnd, MirValue *tested, MirValue *cell) {
  *cell = MIR_NONE;
  const MirTy ty = fn_node_ty(fn, cnd->id);
  if (!fn->place || fn->default_call != NULL || cnd->kind == MS_E_CALL || !lower_result_def(fn->cx->module, ty, NULL) ||
      !fn_names_outer_part(fn, cnd) || !fn_borrow_address(fn, cnd, cell)) return false;
  *tested = mir_b_load(&fn->b, *cell, ty);
  return true;
}

bool fn_if_part_bound(LowerFn *fn, uint32_t local, MirTy ty, MirValue cell) {
  const MirTyData *d = fn_ty_data(fn, ty);
  const MirAltDef *alt = &fn->cx->module->alts.ptr[d->id];
  return alt->cases[PLACE_OK_CASE].nfields > 0 && fn_bind_address(fn, local, alt->cases[PLACE_OK_CASE].fields[0].ty, mir_b_ptr_alt(&fn->b, cell, d->id, PLACE_OK_CASE, 0));
}

bool fn_bind_address(LowerFn *fn, uint32_t local, MirTy ty, MirValue addr) {
  if (addr == MIR_NONE || fn->slots == NULL || local >= fn->nvars || fn_ty_data(fn, ty)->kind == MK_VOID) return false;
  fn_slot_set_cell(fn, local, addr, ty, true); fn->slots[local].shared = LOWER_SHARED_BORROWED; return true;
}

bool fn_bind_place_alias(LowerFn *fn, const MsStmt *stmt, uint32_t local) {
  const MsExpr *value = stmt->u.bind.value;
  if (!fn->place || fn->default_call != NULL) return false;
  MirValue addr = MIR_NONE; const MirTy ty = fn_node_ty(fn, value->id);
  const MsExpr *root = fn_place_root(value, true, false);
  const MsRef *rref = root != NULL && root->kind == MS_E_NAME ? fn_name_fact(fn, root) : NULL;
  if (mir_is_scalar(fn->cx->module, ty) && rref != NULL && rref->kind == MS_REF_PARAM && rref->local < 64 && (fn->param_writes >> rref->local & 1u) != 0) return false;
  if (!fn_ty_data(fn, ty)->is_opt) return fn_result_address(fn, value, &addr) && fn_bind_address(fn, local, ty, addr);
  if (!nullable_address(fn, value, &addr)) return false;
  const MirValue view = lower_opt_view_at(&fn->b, addr, ty);
  if (!fn_bind_address(fn, local, ty, mir_b_slot_with(&fn->b, ty, view, false))) return false;
  fn->slots[local].part_addr = addr; return true;
}
void fn_place_call_owners(LowerFn *fn, const MsExpr *expr, void (*on)(void *ctx, const MsExpr *root), void *ctx) {
  if (!is_place_call(fn, expr)) return;
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  const MsExpr *callee = fn_call_callee(expr);
  for (uint32_t at = 0; at < call->arg_count; at++) {
    const MsExpr *written = call->args[at].source == MS_ARG_WRITTEN ? fn_written_arg(expr, call->args[at].node.node) : NULL;
    if (written == NULL && at == 0 && callee->kind == MS_E_MEMBER) written = callee->u.member.left;
    if (written == NULL || !ms_own_call_borrows(fn->cx->program, call, at)) continue;
    const MsExpr *root = fn_place_root(written, true, false);
    if (written->kind == MS_E_CALL) fn_place_call_owners(fn, written, on, ctx);
    else if (root != NULL && root->kind == MS_E_NAME) on(ctx, root);
  }
}
void fn_share_owner(LowerFn *fn, const MsExpr *root) {
  const MsRef *ref = fn_name_fact(fn, root);
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars) fn->slots[ref->local].shared = LOWER_SHARED;
  else if (ref != NULL && ref->kind == MS_REF_PARAM && ref->local < 32) fn->shared_params |= 1u << ref->local;
}
static void share_owner(void *ctx, const MsExpr *root) { fn_share_owner(ctx, root); }
void fn_share_place_owners(LowerFn *fn, const MsExpr *expr) { fn_place_call_owners(fn, expr, share_owner, fn); }
