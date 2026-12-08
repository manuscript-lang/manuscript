/* compiler/lower/lower_field.c: a field of an owning local taken out and stored back for a native that changes it in place. */
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/own/own.h"

/* A field of an owning local or parameter, taken without a copy for a native that changes it in place: `record` is the
 * record, taken out of its variable, and `field` the field's value, which shares its storage with the record until
 * `fn_put_field` stores the changed one. False when `place` is not such a field. */
enum { FIELD_PATH_MAX = 64 };

/* The record fields from the owning root to `place`, outermost first (`holder.reader.names` is `reader`, `names`),
 * and the root's place. False when `place` is not a field path rooted in an owning local, parameter or element. */
static bool field_path(LowerFn *fn, const MsExpr *place, const MsExpr **fields, uint32_t *count, const MsExpr **root) {
  const MsExpr *chain[FIELD_PATH_MAX];
  uint32_t length = 0;
  const MsExpr *at = place;
  for (;;) {
    const MsRef *ref = at->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, at->id) : NULL;
    if (ref == NULL || ref->kind != MS_REF_FIELD || length == FIELD_PATH_MAX) {
      return false;
    }
    chain[length++] = at;
    const MsExpr *base = at->u.member.left;
    MirVar var;
    MirValue slot;
    MirTy slot_ty;
    MsExpr *container = NULL;
    MsExpr *key = NULL;
    if (fn_owned_local(fn, base, &var) || fn_closing_local(fn, base, &slot, &slot_ty) || fn_closing_param(fn, base, &slot, &var) ||
        (ms_expr_index(base, &container, &key) && fn_place_changeable(fn, base))) { /* an element leaves its cell as a local leaves its variable */
      *root = base;
      break;
    }
    at = base;
  }
  for (uint32_t index = 0; index < length; index++) {
    fields[index] = chain[length - 1 - index];
  }
  *count = length;
  return true;
}

/* The value of each field of the path, read from the root record `record`; values[0] is `record` itself. */
static bool read_path(LowerFn *fn, const MsExpr **fields, uint32_t count, MirValue record, MirValue *values) {
  values[0] = record;
  for (uint32_t index = 0; index < count; index++) {
    const MirTyData *data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, values[index]));
    if (data->kind != MK_TYPE) {
      return false;
    }
    const MsRef *ref = ms_facts_ref(fn->facts, fields[index]->id);
    values[index + 1] = mir_b_type_get(&fn->b, values[index], data->id, ref->index,
                                       fn_type(fn, ms_facts_type(fn->facts, fields[index]->id)));
  }
  return true;
}

/* A field of an owning local or parameter, or a field path below it, taken without a copy for a native that changes
 * it in place: `record` is the root record, taken out of its variable, and `field` the field's value, which shares its
 * storage with the record until `fn_put_field` stores the changed one. False when `place` is not such a field. */
bool fn_take_field(LowerFn *fn, const MsExpr *place, MirValue *record, MirValue *field) {
  const MsExpr *fields[FIELD_PATH_MAX];
  const MsExpr *root = NULL;
  uint32_t count = 0;
  if (!field_path(fn, place, fields, &count, &root)) {
    return false;
  }
  if (!fn_take_place(fn, root, record)) {
    return false;
  }
  MirValue values[FIELD_PATH_MAX + 1];
  if (!read_path(fn, fields, count, *record, values)) {
    return false;
  }
  *field = values[count];
  if (mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, *field))) {
    /* The field leaves its record for the change, which owns it; `fn_put_field_chain` fills it again. */
    *field = mir_b_move_out(&fn->b, *field, mir_b_ty(&fn->b, *field));
  }
  return true;
}

/* Whether every leaf of `ty` is a whole word, whatever the layout later decides: a bool, a small number, an optional's
 * tag, an alternative's tag and a value object each have a smaller leaf. */
static bool word_leaves(const MirModule *module, MirTy ty, uint32_t depth) {
  const MirTyData *data = mir_ty_data(module, ty);
  switch ((MirTyKind)data->kind) {
  case MK_INT: case MK_FLOAT: case MK_UINT64: case MK_STR: case MK_BYTES: case MK_PTR: case MK_LIST: case MK_FN: case MK_IFACE:
    return true;
  case MK_OBJ:
    return data->obj_class != MIR_OBJ_VALUE; /* a handle is a word, a collection is words */
  case MK_OPT:
    return mir_ty_opt_boxed(module, data->elem); /* a boxed optional is its block's pointer, null when absent */
  case MK_TYPE: {
    const MirTypeDef *def = &module->type_defs.ptr[data->id];
    for (uint32_t index = 0; index < def->nfields; index++) {
      if (depth == 0 || !word_leaves(module, def->fields[index].ty, depth - 1)) {
        return false;
      }
    }
    return true;
  }
  default:
    return false;
  }
}

/* Whether a field's leaves lie at the same offsets from its first leaf in any record around it: one leaf, or whole
 * words. Such a field is stored through the address of its first leaf wherever its record sits. */
static bool field_leaves_stand_alone(const MirModule *module, uint32_t record, uint32_t field) {
  const MirTypeDef *def = &module->type_defs.ptr[record];
  const MirTyData *own = mir_ty_data(module, def->fields[field].ty);
  return mir_is_scalar(module, def->fields[field].ty) || own->kind == MK_LIST || own->kind == MK_PTR ||
         (own->kind == MK_OBJ && own->obj_class == MIR_OBJ_HANDLE) || word_leaves(module, def->fields[field].ty, 4);
}

/* Whether a field is laid out in its record as it is alone: the record keeps all its leaves in one run, so a field of
 * several leaves that follows a smaller leaf (after a bool) starts off its own alignment and its leaves lie at other
 * offsets than the field's own cell has. A single leaf, or a field after whole words only, is the same either way. */
static bool field_cell_exact(const MirModule *module, uint32_t record, uint32_t field) {
  if (field_leaves_stand_alone(module, record, field)) {
    return true;
  }
  const MirTypeDef *def = &module->type_defs.ptr[record];
  for (uint32_t index = 0; index < field; index++) {
    if (!word_leaves(module, def->fields[index].ty, 4)) {
      return false;
    }
  }
  return true;
}

/* The address of the field `place` names inside a resource local that lives in its closing slot, for a callee that
 * changes it where it lies: the record stays in its slot, so the local's cleanup stays registered through a fault in
 * the call. False when `place` is not a field path rooted in such a local. */
bool fn_field_address(LowerFn *fn, const MsExpr *place, MirValue *addr) {
  const MsExpr *fields[FIELD_PATH_MAX];
  const MsExpr *root = NULL;
  uint32_t count = 0;
  MirValue cell;
  MirTy record_ty;
  MirVar var;
  if (!field_path(fn, place, fields, &count, &root)) {
    return false;
  }
  if (fn_closing_param(fn, root, &cell, &var)) {
    record_ty = fn->b.vars.ptr[var].ty;
  } else if (!fn_closing_local(fn, root, &cell, &record_ty)) {
    return false;
  }
  MirValue at = cell;
  for (uint32_t index = 0; index < count; index++) {
    const MirTyData *data = mir_ty_data(fn->cx->module, record_ty);
    if (data->kind != MK_TYPE || fn->cx->module->type_defs.ptr[data->id].c_union) {
      return false;
    }
    const MsRef *ref = ms_facts_ref(fn->facts, fields[index]->id);
    if (!field_cell_exact(fn->cx->module, data->id, ref->index)) {
      return false;
    }
    at = mir_b_ptr_field(&fn->b, at, data->id, ref->index);
    record_ty = fn_type(fn, ms_facts_type(fn->facts, fields[index]->id));
  }
  *addr = at;
  return true;
}

/* The address of the field `place` names inside an element of a list or map held in place (`items[i].n`, `m[k].inner.n`),
 * for a store where the record lies: the element stays in its container, so nothing is copied or put back. False, with
 * nothing emitted, when `place` is not a field path below such an element or some record on it lays its field out
 * differently in a cell of its own. */

bool fn_element_field_address(LowerFn *fn, const MsExpr *place, MirValue *addr) {
  const MsExpr *chain[FIELD_PATH_MAX];
  uint32_t length = 0;
  const MsExpr *base = place;
  while (base->kind == MS_E_MEMBER) {
    const MsRef *ref = ms_facts_ref(fn->facts, base->id);
    if (ref == NULL || ref->kind != MS_REF_FIELD || length == FIELD_PATH_MAX) {
      return false;
    }
    chain[length++] = base;
    base = base->u.member.left;
  }
  MsExpr *container = NULL;
  MsExpr *key = NULL;
  if (length == 0 || !ms_expr_index(base, &container, &key) || !fn_place_changeable(fn, container)) {
    return false;
  }
  MirTy record_ty = fn_type(fn, ms_facts_type(fn->facts, base->id));
  bool inexact = false; /* a record's field lies elsewhere in the record around it than in a cell of its own */
  for (uint32_t index = length; index-- > 0;) { /* outermost field first: judge every layout before emitting anything */
    const MirTyData *data = mir_ty_data(fn->cx->module, record_ty);
    const MsRef *ref = ms_facts_ref(fn->facts, chain[index]->id);
    if (data->kind != MK_TYPE) {
      return false;
    }
    inexact = inexact || !field_cell_exact(fn->cx->module, data->id, ref->index);
    record_ty = fn_type(fn, ms_facts_type(fn->facts, chain[index]->id));
  }
  if (inexact) {
    /* A field of the one record inside the element is addressed by its place in the element's leaf run, which is right
     * for a field whose leaves stand alone. */
    const MirTyData *outer = mir_ty_data(fn->cx->module, fn_type(fn, ms_facts_type(fn->facts, base->id)));
    const MirTyData *inner = mir_ty_data(fn->cx->module, fn_type(fn, ms_facts_type(fn->facts, chain[1 % length]->id)));
    const MsRef *last = ms_facts_ref(fn->facts, chain[0]->id);
    if (length != 2 || inner->kind != MK_TYPE || fn->cx->module->type_defs.ptr[outer->id].indirect ||
        fn->cx->module->type_defs.ptr[inner->id].indirect || !field_leaves_stand_alone(fn->cx->module, inner->id, last->index)) {
      return false;
    }
  }
  MirTy element_ty = MIR_VOID;
  MirValue at = MIR_NONE;
  if (!fn_place_address(fn, base, &at, &element_ty)) {
    return false;
  }
  record_ty = element_ty;
  if (inexact) {
    const MirTyData *outer = mir_ty_data(fn->cx->module, record_ty);
    const MsRef *first = ms_facts_ref(fn->facts, chain[1]->id);
    const MsRef *second = ms_facts_ref(fn->facts, chain[0]->id);
    const MirImm imm = {.tag = MI_FIELD, .a = outer->id, .b = first->index, .c = second->index + 1};
    *addr = mir_b_emit1(&fn->b, MOP_PtrField, at, imm, MIR_PTR);
    return true;
  }
  for (uint32_t index = length; index-- > 0;) {
    const MirTyData *data = mir_ty_data(fn->cx->module, record_ty);
    const MsRef *ref = ms_facts_ref(fn->facts, chain[index]->id);
    at = mir_b_ptr_field(&fn->b, at, data->id, ref->index);
    record_ty = fn_type(fn, ms_facts_type(fn->facts, chain[index]->id));
  }
  *addr = at;
  return true;
}

/* The same, and `*updated_record` is the root record with the field changed: a later field of the same root is put
 * into that, not into the record the first one replaced; only the last of them stores the record (`store`). */
static bool fn_put_field_chain(LowerFn *fn, const MsExpr *place, MirValue record, MirValue field, MirValue *updated_record, bool store) {
  const MsExpr *fields[FIELD_PATH_MAX];
  const MsExpr *root = NULL;
  uint32_t count = 0;
  MirValue values[FIELD_PATH_MAX + 1];
  if (!field_path(fn, place, fields, &count, &root) || !read_path(fn, fields, count, record, values)) {
    return fn_fail(fn, "a changed field is not a field path");
  }
  MirValue updated = field;
  for (uint32_t index = count; index-- > 0;) {
    if (index > 0) { /* an inner record leaves the one above it and goes back into it with the field filled */
      values[index] = mir_b_move_out(&fn->b, values[index], mir_b_ty(&fn->b, values[index]));
    }
    const MirTyData *data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, values[index]));
    const MsRef *ref = ms_facts_ref(fn->facts, fields[index]->id);
    updated = mir_b_emit2(&fn->b, MOP_TypeSet, values[index], updated, mir_imm_field(data->id, ref->index),
                          mir_b_ty(&fn->b, values[index]));
  }
  if (updated_record != NULL) {
    *updated_record = updated;
  }
  return !store || fn_put_place(fn, root, updated);
}

/* Stores `field`, the changed value of the field `fn_take_field` took, back: the old ones share its storage, so they
 * are not dropped. */
bool fn_put_field(LowerFn *fn, const MsExpr *place, MirValue record, MirValue field) {
  return fn_put_field_chain(fn, place, record, field, NULL, true);
}

/* The field `place` of the root record `record`, which an earlier field of the same root already took out of its variable. */
static bool fn_read_field(LowerFn *fn, const MsExpr *place, MirValue record, MirValue *field) {
  const MsExpr *fields[FIELD_PATH_MAX];
  const MsExpr *root = NULL;
  uint32_t count = 0;
  MirValue values[FIELD_PATH_MAX + 1];
  if (!field_path(fn, place, fields, &count, &root) || !read_path(fn, fields, count, record, values)) {
    return false;
  }
  *field = values[count];
  return true;
}

/* Whether the field paths `a` and `b` start at the same variable. */
static bool fn_same_field_root(LowerFn *fn, const MsExpr *a, const MsExpr *b) {
  const MsExpr *fields[FIELD_PATH_MAX];
  const MsExpr *root_a = NULL;
  const MsExpr *root_b = NULL;
  uint32_t count = 0;
  if (!field_path(fn, a, fields, &count, &root_a) || !field_path(fn, b, fields, &count, &root_b)) {
    return false;
  }
  const MsRef *ref_a = ms_facts_ref(fn->facts, root_a->id);
  const MsRef *ref_b = ms_facts_ref(fn->facts, root_b->id);
  return ref_a != NULL && ref_b != NULL && ref_a->kind == ref_b->kind && ref_a->local == ref_b->local;
}

/* Whether two member paths name the same field of the same variable. */
bool fn_same_member_path(LowerFn *fn, const MsExpr *a, const MsExpr *b) {
  while (a->kind == MS_E_MEMBER && b->kind == MS_E_MEMBER) {
    const MsRef *ra = ms_facts_ref(fn->facts, a->id);
    const MsRef *rb = ms_facts_ref(fn->facts, b->id);
    if (ra == NULL || rb == NULL || ra->kind != MS_REF_FIELD || rb->kind != MS_REF_FIELD || ra->index != rb->index) {
      return false;
    }
    a = a->u.member.left;
    b = b->u.member.left;
  }
  const MsRef *ra = a->kind == MS_E_NAME ? ms_facts_ref(fn->facts, a->id) : NULL;
  const MsRef *rb = b->kind == MS_E_NAME ? ms_facts_ref(fn->facts, b->id) : NULL;
  return ra != NULL && rb != NULL && ra->kind == rb->kind && ra->local == rb->local;
}

/* A field assigned where it lies, in a record that stays in its cell: the old value leaves the field, is dropped or
 * closed, and the new one is stored over it, with nothing between that can fault. */
bool fn_store_field_in_place(LowerFn *fn, const MsExpr *place, MirValue address, MirValue value) {
  const MirTy field_ty = fn_type(fn, ms_facts_type(fn->facts, place->id));
  const bool owns = mir_needs_drop(fn->cx->module, field_ty);
  bool moved_out = false; /* an earlier bind took the field: there is nothing to drop */
  for (uint32_t at = 0; at < fn->nmoved_fields; at++) {
    if (fn_same_member_path(fn, fn->moved_fields[at], place)) {
      moved_out = true;
      fn->moved_fields[at] = fn->moved_fields[--fn->nmoved_fields];
      break;
    }
  }
  const MsTy checked = ms_facts_type(fn->facts, place->id);
  /* A resource whose own fields need no drop (a bare handle with a `close`) still closes when replaced. */
  const bool closes = fn_closer_for(fn, ms_facts_closer(fn->facts, place->id), checked);
  if (!moved_out && (owns || closes)) {
    const MirValue view = mir_b_load(&fn->b, address, field_ty);
    const MirValue old = owns ? mir_b_move_out(&fn->b, view, field_ty) : view;
    if (closes) {
      if (!fn_close_replaced(fn, checked, old)) {
        return false;
      }
    } else {
      mir_b_drop(&fn->b, old);
    }
  }
  mir_b_store_or_put(&fn->b, address, value, owns);
  return !fn->failed;
}

/* An empty value of `ty` stored over the field at `address`: what a field moved out of its record leaves, so the
 * record's later drop releases nothing there. A slot starts zeroed, and the zero of every type drops as nothing. */
void fn_field_hole(LowerFn *fn, MirValue address, MirTy ty) {
  const MirValue empty = mir_b_take(&fn->b, mir_b_slot(&fn->b, ty), ty);
  mir_b_put(&fn->b, address, empty);
}

/* A field of a record that lies in its cell, read where it lies. A field the read hands on (a move) leaves the cell
 * with a hole, which a later assignment to it fills. False when the field is read some other way. */
/* `r.door` at the last use of the `var` record `r`, a resource with nothing to drop: no empty value can stand in for it in
 * the cell, so the cell gives the record up, and the rest of the record closes here. */
static bool take_last_resource(LowerFn *fn, const MsExpr *expr, MirValue *value) {
  const MirModule *module = fn->cx->module;
  const MsTy checked = ms_facts_type(fn->facts, expr->id);
  const MsRef *ref = ms_facts_ref(fn->facts, expr->id);
  MirValue slot = MIR_NONE;
  MirTy record_ty = MIR_VOID;
  if (fn->placing_member == expr || expr->u.member.left->kind != MS_E_NAME || ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE ||
      fn->facts->last == NULL || fn->facts->last[expr->id] == 0 || mir_needs_drop(module, fn_type(fn, checked)) ||
      !fn_temp_closes(fn, checked) || !fn_closing_local(fn, expr->u.member.left, &slot, &record_ty) ||
      mir_ty_data(module, record_ty)->kind != MK_TYPE || ref == NULL) {
    return false;
  }
  const bool drops = mir_needs_drop(module, record_ty);
  mir_b_disown(&fn->b, slot);
  const MirValue record = mir_b_load_or_take(&fn->b, slot, record_ty, drops);
  const uint32_t id = mir_ty_data(module, record_ty)->id;
  *value = mir_b_type_get(&fn->b, record, id, ref->index, fn_type(fn, checked));
  const MirImm mask = fn_close_rest(fn, expr, record, id, ref->index);
  if (drops) {
    (void)mir_b_emit1(&fn->b, MOP_TypeRelease, record, mask, MIR_NONE);
  }
  return true;
}

bool fn_read_field_in_place(LowerFn *fn, const MsExpr *expr, MirValue *value) {
  if (take_last_resource(fn, expr, value)) {
    return true;
  }
  MirValue address = MIR_NONE;
  if (!fn_field_address(fn, expr, &address)) {
    return false;
  }
  const MirTy ty = fn_node_ty(fn, expr->id);
  *value = mir_b_load(&fn->b, address, ty);
  if (fn->placing_member != expr && ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE && mir_needs_drop(fn->cx->module, ty)) {
    *value = fn_move_out(fn, *value, ty);
    fn_field_hole(fn, address, ty);
  }
  return true;
}

/* A field the read hands on (a move) out of a record that lies in its cell, where the record's layout does not let the
 * field be addressed in place (a nested record's leaves lie at other offsets than the record has alone, after a small
 * leaf): the record leaves its cell, the field leaves the record, and the record goes back with the hole
 * `fn_field_hole` leaves, so a later assignment to the field drops nothing the new owner holds. False, with nothing
 * emitted, when `expr` is no such field. */
bool fn_take_field_out(LowerFn *fn, const MsExpr *expr, MirValue *value) {
  const MirTy ty = fn_node_ty(fn, expr->id);
  if (fn->placing_member == expr || ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE || !mir_needs_drop(fn->cx->module, ty)) {
    return false;
  }
  const MsExpr *fields[FIELD_PATH_MAX];
  const MsExpr *root = NULL;
  uint32_t count = 0;
  MirValue slot;
  MirTy slot_ty;
  MirVar var;
  if (!field_path(fn, expr, fields, &count, &root) || (!fn_closing_local(fn, root, &slot, &slot_ty) && !fn_closing_param(fn, root, &slot, &var))) {
    return false;
  }
  MirValue record = MIR_NONE;
  if (!fn_take_field(fn, expr, &record, value)) {
    return false;
  }
  const MirValue hole = mir_b_take(&fn->b, mir_b_slot(&fn->b, ty), ty);
  return fn_put_field(fn, expr, record, hole);
}

/* `self.value` in a method of a type set: `self` is the variable `Self`, so the checker knew no field. Once the call
 * binds `Self` to a member, the field is looked up by name in that member's record. */
bool fn_late_field(LowerFn *fn, const MsExpr *expr, MsRef *out) {
  const MsTy left = ms_ty_subst(&fn->cx->program->types, ms_facts_type(fn->facts, expr->u.member.left->id), fn->subst.vars,
                                fn->subst.args, fn->subst.count);
  if (left == MS_TY_NONE || fn->subst.count == 0) {
    return false;
  }
  const MirTyData *data = mir_ty_data(fn->cx->module, fn_type(fn, left));
  if (data->kind != MK_TYPE) {
    return false;
  }
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[data->id];
  const MsSpan name = ms_names_span(fn->cx->program->names, expr->u.member.name);
  for (uint32_t index = 0; index < def->nfields; index++) {
    if (ms_span_equal(name, ms_names_span(&fn->cx->module->names, def->fields[index].name))) {
      out->kind = MS_REF_FIELD;
      out->index = index;
      return true;
    }
  }
  return false;
}

bool fn_move_field(LowerFn *fn, const MsExpr *expr, uint32_t index) {
  MirVar owner = 0;
  const MsExpr *left = expr->u.member.left;
  if (fn_owned_local(fn, left, &owner) && fn->b.vars.ptr[owner].mode == MM_MOVE && fn_record_ty(fn, fn->b.vars.ptr[owner].ty) != MIR_VOID) {
    return fn_scope_var_moved(fn, owner, index, ms_facts_type(fn->facts, left->id));
  }
  /* `name.field.part`: the part leaves the field, which keeps its other parts until the name's scope ends. */
  const MsRef *outer = left->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, left->id) : NULL;
  return outer != NULL && outer->kind == MS_REF_FIELD && fn_owned_local(fn, left->u.member.left, &owner) &&
         fn->b.vars.ptr[owner].mode == MM_MOVE &&
         mir_ty_data(fn->cx->module, fn->b.vars.ptr[owner].ty)->kind == MK_TYPE &&
         fn_scope_var_moved_part(fn, owner, outer->index, index, ms_facts_type(fn->facts, left->u.member.left->id),
                                 ms_facts_type(fn->facts, left->id));
}

MirTy fn_record_ty(const LowerFn *fn, MirTy ty) {
  const MirTyData *data = mir_ty_data(fn->cx->module, ty);
  ty = data->kind == MK_OPT ? data->elem : ty; /* a narrowed `T?` hands on the fields of its `T` */
  return mir_ty_data(fn->cx->module, ty)->kind == MK_TYPE ? ty : MIR_VOID;
}

bool fn_owns_fields(const LowerFn *fn, MirTy ty, MsTy checked) {
  MsTyTable *types = &fn->cx->program->types;
  return mir_ty_data(fn->cx->module, ty)->kind == MK_TYPE ||
         (fn_record_ty(fn, ty) != MIR_VOID && checked != MS_TY_NONE &&
          ms_check_holds_resource(fn->cx->program, ms_ty_subst(types, checked, fn->subst.vars, fn->subst.args, fn->subst.count)));
}

bool fn_leaves_fields(const LowerFn *fn, uint32_t local, MirTy ty) {
  return fn->holds_value != NULL && local < fn->nvars && fn->holds_value[local] && fn_record_ty(fn, ty) != MIR_VOID;
}

/* ---- moving a field out of an old optional payload (`cur = n.next`) ---- */

static bool is_load_of(const LowerFn *fn, MirValue value, MirValue slot) {
  const MirInst *inst = mir_b_def_inst(&fn->b, value, NULL);
  return inst != NULL && inst->op == MOP_Load && inst->nargs == 1 && inst->args[0] == slot;
}

/* `owner` is the value itself, or (`slot` set) any load of the slot that holds it. */
static bool views_payload_in(const LowerFn *fn, MirValue view, MirValue owner, MirValue slot) {
  const MirInst *inst = mir_b_def_inst(&fn->b, view, NULL);
  if (inst == NULL) {
    return false;
  }
  MirMode mode = MM_MOVE;
  return inst->nargs != 0 && (inst->args[0] == owner || (slot != MIR_NONE && is_load_of(fn, inst->args[0], slot))) &&
         mir_result_mode(fn->cx->module, &fn->b.func, inst, &mode) && mode == MM_BORROW;
}

static MirValue take_field_from_opt(LowerFn *fn, const MsExpr *member, const MsRef *ref, MirValue old, MirValue slot,
                                    MirTy old_ty) {
  const MirTyData *old_data = mir_ty_data(fn->cx->module, old_ty);
  if (old_data->kind != MK_OPT || !mir_needs_drop(fn->cx->module, old_data->elem) ||
      mir_ty_data(fn->cx->module, old_data->elem)->kind != MK_TYPE) {
    return MIR_NONE;
  }
  fn->or_view = member->u.member.left; /* a probe: `(x or d).field` keeps its payload a view */
  const MirValue view = fn_expr(fn, member->u.member.left, LW_BORROW);
  fn->or_view = NULL;
  if (view == MIR_NONE || !views_payload_in(fn, view, old, slot)) {
    return MIR_NONE;
  }
  if (slot != MIR_NONE) {
    old = mir_b_take(&fn->b, slot, old_ty);
  }
  const MirTy elem = old_data->elem;
  const uint32_t record_id = mir_ty_data(fn->cx->module, elem)->id;
  const MirValue item = mir_b_opt_unbox(&fn->b, old, elem);
  const MirTy field_ty = fn_type(fn, ms_facts_type(fn->facts, member->id));
  const MirValue field = mir_b_type_get(&fn->b, item, record_id, ref->index, field_ty);
  const MirValue taken = mir_b_move_out(&fn->b, field, field_ty);
  const MirImm mask = mir_type_mask_one(fn->cx->module, record_id, 0, ref->index);
  (void)mir_b_emit1(&fn->b, MOP_TypeRelease, item, mask, MIR_NONE);
  return taken;
}

MirValue fn_take_field_of_old(LowerFn *fn, const MsStmt *stmt, MirVar var) {
  const MsExpr *member = stmt->u.assign.value;
  const MsRef *ref = member->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, member->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_FIELD || ms_facts_use(fn->facts, member->id) != MS_USE_MOVE ||
      fn->b.vars.ptr[var].mode != MM_MOVE) {
    return MIR_NONE;
  }
  const MirValue old = mir_b_use_var(&fn->b, var);
  return take_field_from_opt(fn, member, ref, old, MIR_NONE, mir_b_ty(&fn->b, old));
}

bool fn_take_field_into_slot(LowerFn *fn, const MsStmt *stmt, const MsRef *ref, MsName name, bool *done) {
  *done = false;
  const uint32_t at = fn_closing_at(fn, ref, name);
  const MsExpr *member = stmt->u.assign.value;
  const MsRef *field = member->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, member->id) : NULL;
  if (at == UINT32_MAX || field == NULL || field->kind != MS_REF_FIELD || stmt->u.assign.has_compound ||
      ms_facts_use(fn->facts, member->id) != MS_USE_MOVE ||
      (fn->shared != NULL && ref->kind == MS_REF_LOCAL && fn->shared[ref->local] != 0)) {
    return true;
  }
  const MirValue slot = fn->closing[at];
  const MirValue taken = take_field_from_opt(fn, member, field, MIR_NONE, slot, fn->closing_types[at]);
  if (taken == MIR_NONE) {
    return !fn->failed;
  }
  mir_b_put(&fn->b, slot, taken);
  *done = !fn->failed;
  return !fn->failed;
}

/* ---- map/list entries and in-place slot replacement ---- */

void fn_drop_and_store(LowerFn *fn, MirValue address, MirTy ty, MirValue value) {
  const bool owns = mir_needs_drop(fn->cx->module, ty);
  if (owns) {
    mir_b_drop(&fn->b, mir_b_take(&fn->b, address, ty));
  }
  mir_b_store_or_put(&fn->b, address, value, owns);
}

bool fn_set_element(LowerFn *fn, const MsExpr *container, const MsExpr *key, MirValue value) {
  MsTyTable *types = &fn->cx->program->types;
  const MsTy owner = ms_ty_subst(types, ms_facts_type(fn->facts, container->id), fn->subst.vars, fn->subst.args, fn->subst.count);
  const MirValue receiver = fn_expr(fn, container, LW_BORROW);
  const MirValue at = receiver == MIR_NONE ? MIR_NONE : fn_expr(fn, key, LW_BORROW);
  if (at == MIR_NONE) {
    return false;
  }
  uint32_t c_len = 0;
  MsTy c_elem = MS_TY_NONE;
  if (fn_c_array_info(fn, owner, &c_len, &c_elem)) {
    const MirValue updated = fn_c_array_set(fn, receiver, at, value, mir_b_ty(&fn->b, receiver), c_len, fn_type(fn, c_elem));
    return updated != MIR_NONE && fn_put_place(fn, container, updated);
  }
  const bool map = ms_ty_is(types, owner, MS_BUILTIN_Map);
  const bool owns_key = map && mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, at));
  MirBlock join = MIR_NONE;
  if (owns_key) {
    MirTy entry_ty = MIR_VOID;
    const MirValue address = fn_entry_address(fn, receiver, key, &entry_ty);
    if (address == MIR_NONE) {
      return false;
    }
    const MirValue absent = mir_b_ptr_is_null(&fn->b, address);
    const MirBlock insert = mir_b_new_block(&fn->b);
    const MirBlock replace = mir_b_new_block(&fn->b);
    join = mir_b_new_block(&fn->b);
    mir_b_cond_seal(&fn->b, absent, insert, replace);
    mir_b_switch_to(&fn->b, replace);
    fn_drop_and_store(fn, address, entry_ty, value);
    mir_b_jmp(&fn->b, join);
    mir_b_switch_to(&fn->b, insert);
  }
  const MirValue stored_key = owns_key ? fn_clone(fn, at, mir_b_ty(&fn->b, at)) : at;
  if (stored_key == MIR_NONE) {
    return false;
  }
  const MirValue args[3] = {receiver, stored_key, value};
  MirValue out = MIR_NONE;
  const MsSpan operation = ms_span_of_text(map ? "add" : "set");
  fn->native_arg_moves = (map && stored_key != at ? 1u << 1 : 0u) | (1u << 2);
  const bool done = fn_native_on(fn, container, owner, operation, 3, args, MIR_VOID, &out);
  fn->native_arg_moves = 0;
  if (!done) {
    return fn_fail(fn, "an element of this container cannot be assigned yet");
  }
  if (join != MIR_NONE) {
    mir_b_jmp_enter(&fn->b, join);
  }
  return !fn->failed;
}

bool lists_in_place(LowerFn *fn, const MsExpr *expr) {
  MsExpr *container = NULL;
  MsExpr *key = NULL;
  if (expr->kind == MS_E_NAME) {
    return true;
  }
  if (expr->kind == MS_E_MEMBER) {
    return lists_in_place(fn, expr->u.member.left);
  }
  if (!ms_expr_index(expr, &container, &key)) {
    return false;
  }
  MsTyTable *types = &fn->cx->program->types;
  return ms_ty_is(types, fn_subst(fn, ms_facts_type(fn->facts, container->id)), MS_BUILTIN_List) &&
         lists_in_place(fn, container);
}

bool fn_list_element_addr(LowerFn *fn, const MsExpr *place, MirValue *addr) {
  MsExpr *container = NULL;
  MsExpr *key = NULL;
  *addr = MIR_NONE;
  if (!ms_expr_index(place, &container, &key) || !fn_is_list(fn, container)) {
    return false;
  }
  if (!lists_in_place(fn, container)) {
    MirTy element_ty = MIR_VOID;
    return fn_place_changeable(fn, container) && fn_place_address(fn, place, addr, &element_ty);
  }
  const MirValue list = fn_expr(fn, container, LW_BORROW);
  if (list == MIR_NONE) {
    return false;
  }
  const MirValue at = fn_expr(fn, key, LW_BORROW);
  if (at != MIR_NONE) {
    *addr = fn_checked_emit2(fn, MOP_ListAddr, list, at, mir_imm_none(), MIR_PTR);
  }
  return true;
}

bool fn_entry_read_parts(LowerFn *fn, const MsExpr *place, MsExpr **container, MsExpr **key) {
  return ms_own_entry_read_parts(fn->cx->program, fn->facts, place, container, key);
}

bool fn_place_address(LowerFn *fn, const MsExpr *place, MirValue *addr, MirTy *ty) {
  MsExpr *container = NULL;
  MsExpr *key = NULL;
  if (!fn_entry_read_parts(fn, place, &container, &key) || !(fn_place_changeable(fn, container) || lists_in_place(fn, container))) {
    return false;
  }
  MirValue holder = MIR_NONE;
  MsExpr *outer = NULL;
  MsExpr *outer_key = NULL;
  if (ms_expr_index(container, &outer, &outer_key)) {
    MirValue held = MIR_NONE;
    MirTy held_ty = MIR_VOID;
    if (!fn_place_address(fn, container, &held, &held_ty)) {
      return false;
    }
    holder = mir_b_load(&fn->b, held, held_ty);
  } else {
    holder = fn_expr(fn, container, LW_BORROW);
  }
  if (holder == MIR_NONE) {
    return false;
  }
  const MirTyData *data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, holder));
  if (data->kind == MK_LIST) {
    const MirValue at = fn_expr(fn, key, LW_BORROW);
    if (at == MIR_NONE) {
      return false;
    }
    *addr = fn_checked_emit2(fn, MOP_ListAddr, holder, at, mir_imm_none(), MIR_PTR);
    *ty = data->elem;
    return true;
  }
  const MirValue address = fn_entry_address(fn, holder, key, ty);
  if (address == MIR_NONE) {
    return false;
  }
  const MirBlock hit = lower_branch_fail(&fn->b, mir_b_ptr_is_null(&fn->b, address), true, false);
  const MirValue key_slot = fn_operand_slot(fn, key, true);
  fn_fault_missing_key(fn, key_slot, mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, holder))->args[0]);
  mir_b_switch_to(&fn->b, hit);
  *addr = address;
  return true;
}

bool fn_mutable_place_address(LowerFn *fn, const MsExpr *place, bool include_closing_local,
                              bool include_element_field, MirValue *addr) {
  *addr = MIR_NONE;
  if (place == NULL) {
    return false;
  }
  if (fn_list_element_addr(fn, place, addr)) {
    return true;
  }
  MirTy entry_ty = MIR_VOID;
  if (include_closing_local && fn_closing_local(fn, place, addr, &entry_ty)) {
    return true;
  }
  if (place->kind == MS_E_MEMBER &&
      (fn_field_address(fn, place, addr) || (include_element_field && fn_element_field_address(fn, place, addr)))) {
    return true;
  }
  MsExpr *container = NULL;
  MsExpr *key = NULL;
  return ms_expr_index(place, &container, &key) && !fn_is_list(fn, container) &&
         fn_place_address(fn, place, addr, &entry_ty);
}

/* ---- var argument slots and writebacks ---- */

void fn_presolve_keys(LowerFn *fn, const MsExpr *place) {
  while (place->kind == MS_E_MEMBER || (place->kind == MS_E_UNARY && place->op == MS_U_TRY)) {
    place = place->kind == MS_E_MEMBER ? place->u.member.left : place->u.bin.left;
  }
  MsExpr *container = NULL, *key = NULL;
  if (!ms_expr_index(place, &container, &key)) {
    return;
  }
  fn_presolve_keys(fn, container);
  const MsTy ty = fn_node_checked(fn, key->id);
  if (ty == MS_TY_NONE || fn->npresolved == MS_COUNT_OF(fn->presolved)) {
    return;
  }
  const MirValue value = fn_expr(fn, key, LW_BORROW);
  if (value == MIR_NONE) {
    return;
  }
  fn->presolved[fn->npresolved].expr = key;
  fn->presolved[fn->npresolved++].value = value;
  MirValue element = MIR_NONE; /* a list element that is not there faults now, before a later argument runs */
  (void)fn_list_element_addr(fn, place, &element);
}

/* Moves the value of `place` into a new slot and returns the slot's address for a `var` argument. */
MirValue fn_var_slot(LowerFn *fn, const MsExpr *place, VarSlot *out, const VarSlot *earlier, uint32_t nearlier) {
  MirValue owned;
  if (place->kind == MS_E_UNARY && place->op == MS_U_TRY && fn_try_place_changeable(fn, place->u.bin.left)) {
    return fn_try_var_slot(fn, place, out);
  }
  MirValue element;
  const MsRef *named = place->kind == MS_E_NAME ? ms_facts_ref(fn->facts, place->id) : NULL;
  if (named != NULL && named->kind == MS_REF_PARAM && fn->param_vars == NULL && fn->default_base != MIR_NONE &&
      fn->default_call == NULL) {
    /* A field default passes an earlier field of the record under construction on as `var`: the callee changes it in place. */
    const MirTyData *data = mir_ty_data(fn->cx->module, fn->default_record_ty);
    if (data->kind != MK_TYPE || named->local >= fn->cx->module->type_defs.ptr[data->id].nfields) {
      (void)fn_fail(fn, "a field default reads a field its record does not have");
      return MIR_NONE;
    }
    element = mir_b_ptr_field(&fn->b, fn->default_base, data->id, named->local);
    *out = (VarSlot){NULL, element, MIR_VOID, MIR_NONE, true, MIR_NONE, MIR_NONE, NULL, false};
    return element;
  }
  if (fn_default_var_slot(fn, place, &element)) { /* a default passing on a `var` parameter of its own call */
    *out = (VarSlot){NULL, element, MIR_VOID, MIR_NONE, true, MIR_NONE, MIR_NONE, NULL, false};
    return element;
  }
  if (fn_is_c_place(fn, place)) {
    return fn_c_place_var_slot(fn, place, out);
  }
  if (fn_mutable_place_address(fn, place, true, true, &element)) {
    *out = (VarSlot){place, element, MIR_NONE, MIR_NONE, true, MIR_NONE, MIR_NONE, NULL, false};
    return element;
  }
  MsExpr *indexed = NULL, *index_key = NULL;
  /* `xs[i]` with a name for `i` parses as a type application, so ask for the index form, not the node kind. */
  const bool is_place = place->kind == MS_E_NAME || place->kind == MS_E_MEMBER || ms_expr_index(place, &indexed, &index_key);
  MirValue record = MIR_NONE;
  bool shared = false;
  if (is_place) {
    /* Another field of a variable an earlier argument already took: it is read from that record, which goes back once. */
    for (uint32_t at = 0; at < nearlier && !shared; at++) {
      if (earlier[at].record != MIR_NONE && earlier[at].place != NULL && fn_same_field_root(fn, earlier[at].place, place) &&
          fn_read_field(fn, place, earlier[at].record, &owned)) {
        record = earlier[at].record;
        shared = true;
      }
    }
    if (!shared && !fn_take_field(fn, place, &record, &owned) && !fn_take_place(fn, place, &owned)) {
      return MIR_NONE;
    }
  } else {
    /* A temporary: the callee changes it and what is left is dropped after the call. */
    owned = fn_expr(fn, place, LW_MOVE);
    const MsTy checked = fn_node_checked(fn, place->id);
    if (owned != MIR_NONE && fn->temps && checked != MS_TY_NONE) {
      const MirValue kept = fn_pending_own(fn, checked, owned);
      if (kept != MIR_NONE) {
        *out = (VarSlot){NULL, kept, mir_b_ty(&fn->b, owned), MIR_NONE, true, MIR_NONE, MIR_NONE, NULL, false};
        return kept;
      }
    }
    if (owned != MIR_NONE && mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, owned))) {
      mir_b_disown(&fn->b, owned);
    }
  }
  if (owned == MIR_NONE) {
    return MIR_NONE;
  }
  if (shared && mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, owned))) {
    /* The field leaves the record an earlier argument took; `fn_put_field_chain` fills it again. */
    owned = mir_b_move_out(&fn->b, owned, mir_b_ty(&fn->b, owned));
  }
  const MirTy ty = mir_b_ty(&fn->b, owned);
  const MirValue slot = mir_b_slot_with(&fn->b, ty, owned, mir_needs_drop(fn->cx->module, ty));
  *out = (VarSlot){is_place ? place : NULL, slot, ty, record, false, MIR_NONE, MIR_NONE, NULL, false};
  return slot;
}

/* Stores slot `at`'s value into its place. A field's record carries the change on to the later fields of the same root. */
static bool put_back(LowerFn *fn, VarSlot *slots, uint32_t count, uint32_t at, MirValue value) {
  if (slots[at].record == MIR_NONE) {
    return fn_put_place(fn, slots[at].place, value);
  }
  const MirValue old = slots[at].record;
  MirValue record = old;
  bool shared = false; /* a later field of the same record changes it again: the record is stored once, by the last */
  for (uint32_t later = at + 1; later < count; later++) {
    shared = shared || slots[later].record == old;
  }
  if (!fn_put_field_chain(fn, slots[at].place, old, value, &record, !shared)) {
    return false;
  }
  for (uint32_t later = at + 1; later < count; later++) {
    if (slots[later].record == old) {
      slots[later].record = record;
    }
  }
  return true;
}

/* After the call: slot `at`'s value goes back into the place it came from. */
static bool slot_back(LowerFn *fn, VarSlot *slots, uint32_t count, uint32_t at) {
  if (slots[at].in_place) {
    return true;
  }
  if (slots[at].c_memory) {
    return fn_c_place_back(fn, &slots[at]);
  }
  const MirValue updated = mir_b_load_or_take(&fn->b, slots[at].slot, slots[at].ty,
                                              mir_needs_drop(fn->cx->module, slots[at].ty));
  if (slots[at].optional != MIR_NONE) {
    const MirValue wrapped = fn_opt_some(fn, updated, slots[at].optional);
    if (slots[at].home != MIR_NONE) {
      mir_b_store_or_put(&fn->b, slots[at].home, wrapped, mir_needs_drop(fn->cx->module, slots[at].optional));
      return true;
    }
    return put_back(fn, slots, count, at, wrapped);
  }
  if (slots[at].place == NULL) {
    if (mir_needs_drop(fn->cx->module, slots[at].ty)) {
      mir_b_drop(&fn->b, updated);
    }
    return true;
  }
  return put_back(fn, slots, count, at, updated);
}

bool fn_var_slots_back(LowerFn *fn, VarSlot *slots, uint32_t count) {
  for (uint32_t at = 0; at < count; at++) {
    if (!slot_back(fn, slots, count, at) ||
        (slots[at].outer != NULL && !fn_var_slots_back(fn, slots[at].outer, 1))) {
      return false;
    }
  }
  return true;
}
