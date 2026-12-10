/* compiler/lower/lower_place.c: a `var` bound to a field of a `var` owner. The ownership pass makes the bind an
 * exclusive borrow of the field (uses.c), so the name is the field's address, as a `var` bound to an entry is. */
#include "compiler/lower/lower_internal.h"

bool fn_bind_var_field(LowerFn *fn, const MsStmt *stmt, uint32_t local) {
  const MsExpr *value = stmt->u.bind.value;
  if (!fn_borrows_var_field(fn, stmt) || fn->closing == NULL || fn->default_call != NULL || local >= fn->nvars) return false;
  MirValue addr = MIR_NONE;
  if (!fn_mutable_place_address(fn, value, true, true, &addr)) return fn_fail(fn, "a `var` borrow of a field has no address at %u:%u", value->pos.line, value->pos.column);
  fn->closing[local] = addr; fn->closing_var[local] = true; fn->closing_types[local] = fn_node_ty(fn, value->id);
  if (fn->shared != NULL) fn->shared[local] = LOWER_SHARED_BORROWED;
  return true;
}

/* The owner of a borrowed field is read through its address, so a local or parameter owner lives in a cell. */
void fn_share_owner(LowerFn *fn, const MsExpr *root) {
  const MsRef *ref = fn_name_fact(fn, root);
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars) fn->shared[ref->local] = LOWER_SHARED;
  else if (ref != NULL && ref->kind == MS_REF_PARAM && ref->local < 32) fn->shared_params |= 1u << ref->local;
}
