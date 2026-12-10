/* compiler/own/places.c: which borrowing calls give the address of a part of their held arguments (a place).
 *
 * The answer is read from the callee's signature alone: a function or method called by name whose written
 * result is a plain `&T` returns the address of a part of a `hold` argument, and its own body check
 * (result_borrows.c) proves that on every path. A declaration with no Manuscript body (`extern`, `{ ... }`)
 * and a wrapped result (`&T?`, `&T!`) still carry the part by value (issue 8750). */
#include "compiler/own/own_internal.h"

/* Text and bytes are views by nature: a `String` or `Bytes` value is a pointer and a length, and a borrowed one
 * may name a range of another (`trim`, `view`). So a result written `&String` or `&Bytes` is that view, by
 * value, and never an address. */
static bool is_text_view(const MsCheckProgram *program, const MsTypeRef *part) {
  return ms_own_type_named(program, part, "String") || ms_own_type_named(program, part, "Bytes");
}

MsPlaceResult ms_own_place_result(const MsCheckProgram *program, const MsFunc *func) {
  const MsTypeRef *result = func != NULL && ms_func_has_body(func) ? func->result : NULL;
  if (result == NULL) return MS_PLACE_NONE;
  if (result->is_ref) return is_text_view(program, result) ? MS_PLACE_NONE : MS_PLACE_PART;
  return result->kind == MS_TYPE_NAMED && result->args.len == 1 && result->args.ptr[0]->is_ref && ms_own_type_named(program, result, "Nullable") &&
         !is_text_view(program, result->args.ptr[0]) ? MS_PLACE_NULLABLE : MS_PLACE_NONE;
}

MsPlaceResult ms_own_call_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  if (call == NULL || call->kind != MS_E_CALL) return MS_PLACE_NONE;
  const MsCall *fact = ms_facts_call(facts, call->id);
  if (fact == NULL || !ms_own_is_fn_or_method(fact->callee.kind) || fact->callee.decl.module >= program->modules.len) return MS_PLACE_NONE;
  return ms_own_place_result(program, ms_own_find_func(program, &fact->callee));
}

bool ms_own_call_is_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  return ms_own_call_place(program, facts, call) == MS_PLACE_PART;
}
