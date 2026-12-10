/* compiler/own/places.c: which borrowing calls give the address of a part of their held arguments (a place).
 *
 * The answer is read from the callee's signature alone: a function or method called by name whose written
 * result is a plain `&T` returns the address of a part of a `hold` argument, and its own body check
 * (result_borrows.c) proves that on every path. A declaration with no Manuscript body (`extern`, `{ ... }`)
 * and a wrapped result (`&T?`, `&T!`) still carry the part by value (issue 8750). */
#include "compiler/own/own_internal.h"

bool ms_own_call_is_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  if (call == NULL || call->kind != MS_E_CALL) return false;
  const MsCall *fact = ms_facts_call(facts, call->id);
  if (fact == NULL || !ms_own_is_fn_or_method(fact->callee.kind) || fact->callee.decl.module >= program->modules.len) return false;
  const MsFunc *func = ms_own_find_func(program, &fact->callee);
  return func != NULL && !func->external && !func->bodiless && func->result != NULL && func->result->is_ref;
}
