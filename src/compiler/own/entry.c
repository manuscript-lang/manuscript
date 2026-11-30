/* compiler/own/entry.c: shared classification of in-place entry reads and `if var` entry probes for own and lower. */
#include "compiler/own/entry.h"

#include "compiler/own/result_borrows.h"

MsTy ms_own_read_type(const MsFacts *facts, const MsExpr *expr) {
  const MsConversion *conv = ms_facts_conversion(facts, expr->id);
  if (conv != NULL && conv->kind == MS_CONV_NARROW) {
    return conv->to;
  }
  return ms_facts_type(facts, expr->id);
}

bool ms_own_call_never(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr) {
  if (expr == NULL || expr->kind != MS_E_CALL) {
    return false;
  }
  const MsCall *call = ms_facts_call(facts, expr->id);
  const MsTyTable *types = &program->types;
  MsTy ty = ms_facts_type(facts, expr->id);
  if (call != NULL && call->callee_ty != MS_TY_NONE && ms_ty_kind(types, call->callee_ty) == MS_TY_FUNCTION) {
    ty = ms_ty_result(types, call->callee_ty);
  }
  return ty != MS_TY_NONE && ms_ty_is(types, ty, MS_BUILTIN_Never);
}

bool ms_own_entry_read_parts(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *place, MsExpr **container, MsExpr **key) {
  if (place == NULL) {
    return false;
  }
  if (ms_expr_index(place, container, key)) {
    return true;
  }
  const MsExpr *read = place;
  if (read->kind == MS_E_BINARY && read->op == MS_B_OR && ms_own_call_never(program, facts, read->u.bin.right)) {
    read = read->u.bin.left; /* `m.get(k) or panic(..)` reads the entry `m.get(k)` names, or does not return */
    if (read->kind != MS_E_CALL || ms_own_native_get(program, facts, read) != MS_NATIVE_GET_MAP) {
      return false;
    }
    *container = read->u.call.callee->u.member.left;
    *key = read->u.call.args.ptr[0].value;
    return true;
  }
  if (read->kind == MS_E_CALL && read->u.call.args.len == 0 && read->u.call.callee->kind == MS_E_MEMBER &&
      read->u.call.callee->u.member.left->kind == MS_E_CALL &&
      ms_own_native_get(program, facts, read) == MS_NATIVE_GET_PAYLOAD) {
    read = read->u.call.callee->u.member.left; /* `m.get(k).get()` reads the entry `m.get(k)` names */
  }
  const MsNativeGet get = read->kind == MS_E_CALL ? ms_own_native_get(program, facts, read) : MS_NATIVE_GET_NONE;
  if (get != MS_NATIVE_GET_MAP && !(get == MS_NATIVE_GET_LIST && read == place)) {
    return false;
  }
  *container = read->u.call.callee->u.member.left;
  *key = read->u.call.args.ptr[0].value;
  return true;
}

bool ms_own_probe_parts(const MsCheckProgram *program, const MsFacts *facts, const MsStmt *stmt, MsExpr **container, MsExpr **key) {
  if (stmt == NULL || stmt->u.branch.binding == NULL || stmt->u.branch.cond == NULL) {
    return false;
  }
  const MsExpr *cond = stmt->u.branch.cond;
  if (cond->kind == MS_E_PROBE) {
    return ms_expr_index(cond->u.bin.left, container, key);
  }
  const MsExpr *callee = cond->kind == MS_E_CALL ? cond->u.call.callee : NULL;
  const MsCall *call = callee != NULL ? ms_facts_call(facts, cond->id) : NULL;
  if (!stmt->u.branch.is_mutable || call == NULL || call->callee.kind != MS_REF_NATIVE || callee->kind != MS_E_MEMBER ||
      cond->u.call.args.len != 1) {
    return false;
  }
  const MsTyTable *types = &program->types;
  const MsTy held = ms_own_read_type(facts, callee->u.member.left);
  const MsTy result = ms_facts_type(facts, cond->id);
  const MsTy key_ty = ms_facts_type(facts, cond->u.call.args.ptr[0].value->id);
  if (held == MS_TY_NONE || result == MS_TY_NONE || key_ty == MS_TY_NONE || !ms_ty_is(types, result, MS_BUILTIN_Optional) ||
      ms_ty_arg_count(types, result) != 1) {
    return false;
  }
  const MsTy entry = ms_ty_args(types, result)[0];
  const bool map = ms_ty_is(types, held, MS_BUILTIN_Map) && ms_ty_arg_count(types, held) == 2 &&
                   ms_ty_args(types, held)[0] == key_ty && ms_ty_args(types, held)[1] == entry;
  const bool list = ms_ty_is(types, held, MS_BUILTIN_List) && ms_ty_arg_count(types, held) == 1 &&
                    ms_ty_args(types, held)[0] == entry && ms_ty_is(types, key_ty, MS_BUILTIN_Int);
  if (!map && !list) {
    return false;
  }
  *container = callee->u.member.left;
  *key = cond->u.call.args.ptr[0].value;
  return true;
}
