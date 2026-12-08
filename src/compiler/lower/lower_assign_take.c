/* compiler/lower/lower_assign_take.c: `cur = n.next` where `n` views the payload of the owning optional `cur`: the field
 * moves out of the old payload instead of being copied. */
#include "compiler/lower/lower_fn.h"
#include "compiler/mir/mir_analysis.h"

/* Whether `view` is the result of a call that borrows `owner` (`n := cur.get()` views the payload of `cur`). */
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

static bool views_payload_of(const LowerFn *fn, MirValue view, MirValue owner) {
  return views_payload_in(fn, view, owner, MIR_NONE);
}

/* `cur = n.next` where `n` views the payload of the owning nullable `cur`: the old payload leaves `cur`, its field
 * moves into the new value and the rest of it is released, so a walk along a list does not copy what is left of it.
 * `value` is the new value, or MIR_NONE when the assignment is not that shape. */
MirValue fn_take_field_of_old(LowerFn *fn, const MsStmt *stmt, MirVar var) {
  const MsExpr *member = stmt->u.assign.value;
  const MsRef *ref = member->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, member->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_FIELD || ms_facts_use(fn->facts, member->id) != MS_USE_MOVE || fn->b.vars.ptr[var].mode != MM_MOVE) {
    return MIR_NONE;
  }
  const MirValue old = mir_b_use_var(&fn->b, var);
  const MirTyData *old_data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, old));
  if (old_data->kind != MK_OPT || !mir_needs_drop(fn->cx->module, old_data->elem)) {
    return MIR_NONE;
  }
  fn->or_view = member->u.member.left; /* a probe: `(x or d).field` keeps its payload a view */
  const MirValue view = fn_expr(fn, member->u.member.left, LW_BORROW);
  fn->or_view = NULL;
  if (view == MIR_NONE || !views_payload_of(fn, view, old)) {
    return MIR_NONE;
  }
  const MirTy elem = old_data->elem;
  const MirTyData *record = mir_ty_data(fn->cx->module, elem);
  if (record->kind != MK_TYPE) {
    return MIR_NONE;
  }
  const MirValue item = mir_b_opt_unbox(&fn->b, old, elem);
  const MirTy field_ty = fn_type(fn, ms_facts_type(fn->facts, member->id));
  const MirValue field = mir_b_type_get(&fn->b, item, record->id, ref->index, field_ty);
  const MirValue taken = mir_b_move_out(&fn->b, field, field_ty);
  const MirImm mask = mir_type_mask_one(fn->cx->module, record->id, 0, ref->index);
  (void)mir_b_emit1(&fn->b, MOP_TypeRelease, item, mask, MIR_NONE);
  return taken;
}

/* `cur = n.next` where `cur` lives in a closing slot: as `take_field_of_old`, the payload leaves the slot, its field
 * is the new value and the rest of it is released. Returns whether the assignment was lowered. */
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
  const MirTy old_ty = fn->closing_types[at];
  const MirTyData *old_data = mir_ty_data(fn->cx->module, old_ty);
  if (old_data->kind != MK_OPT || !mir_needs_drop(fn->cx->module, old_data->elem) ||
      mir_ty_data(fn->cx->module, old_data->elem)->kind != MK_TYPE) {
    return true;
  }
  fn->or_view = member->u.member.left; /* a probe: `(x or d).field` keeps its payload a view */
  const MirValue view = fn_expr(fn, member->u.member.left, LW_BORROW);
  fn->or_view = NULL;
  if (view == MIR_NONE || !views_payload_in(fn, view, MIR_NONE, slot)) {
    return !fn->failed;
  }
  const MirTy elem = old_data->elem;
  const MirTyData *record = mir_ty_data(fn->cx->module, elem);
  const MirValue old = mir_b_take(&fn->b, slot, old_ty);
  const MirValue item = mir_b_opt_unbox(&fn->b, old, elem);
  const MirTy field_ty = fn_type(fn, ms_facts_type(fn->facts, member->id));
  const MirValue got = mir_b_type_get(&fn->b, item, record->id, field->index, field_ty);
  const MirValue taken = mir_b_move_out(&fn->b, got, field_ty);
  const MirImm mask = mir_type_mask_one(fn->cx->module, record->id, 0, field->index);
  (void)mir_b_emit1(&fn->b, MOP_TypeRelease, item, mask, MIR_NONE);
  mir_b_put(&fn->b, slot, taken);
  *done = !fn->failed;
  return !fn->failed;
}
