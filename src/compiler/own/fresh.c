/* compiler/own/fresh.c: whether an expression makes a value of its own (see fresh.h). */
#include "compiler/own/own_internal.h"

static bool arms_fresh(const MsFacts *facts, const MsExpr *match);

/* Whether every arm of a `match` or `if` that yields a value yields a fresh one, and one does: the arms' values meet in
 * one owner, which the lowering gives to the enclosing scope. An arm that leaves the function yields nothing. */
static bool arms_fresh(const MsFacts *facts, const MsExpr *match) {
  bool yields = false;
  for (uint32_t arm = 0; arm < match->u.match.arms.len; arm++) {
    const MsExpr *arm_value = match->u.match.arms.ptr[arm]->value;
    if (arm_value == NULL) {
      continue;
    }
    if (!ms_own_fresh_value(facts, arm_value)) {
      return false;
    }
    yields = true;
  }
  return yields;
}

/* Whether an expression makes a value of its own: a call, a literal, `null` / unit case, a call's result unwrapped, or a
 * `match` or `if` whose arms all do. */
bool ms_own_fresh_value(const MsFacts *facts, const MsExpr *value) {
  while (value->kind == MS_E_UNARY && value->op == MS_U_TRY) {
    value = value->u.bin.left; /* a call's result unwrapped */
  }
  if (value->kind == MS_E_MATCH) {
    return arms_fresh(facts, value);
  }
  if (value->kind == MS_E_NAME) {
    const MsRef *ref = ms_facts_ref(facts, value->id);
    return ref == NULL || ref->kind == MS_REF_NONE || ref->kind == MS_REF_CASE;
  }
  return value->kind == MS_E_CALL || value->kind == MS_E_LIST || value->kind == MS_E_MAP || value->kind == MS_E_TEXT;
}
