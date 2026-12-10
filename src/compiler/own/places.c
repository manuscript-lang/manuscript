/* compiler/own/places.c: which borrowing calls give the address of a part of their held arguments (a place).
 *
 * The answer is read from the callee's signature alone: a function or method called by name whose written
 * result is a plain `&T` returns the address of a part of a `hold` argument, and its own body check
 * (result_borrows.c) proves that on every path. A declaration with no Manuscript body (`extern`, `{ ... }`)
 * and a wrapped result (`&T?`, `&T!`) still carry the part by value (issue 8750). */
#include "compiler/own/own_internal.h"

/* Text, bytes and interface values are views by nature: a `String` or `Bytes` value is a pointer and a length, and
 * a borrowed one may name a range of another (`trim`, `view`); a borrowed interface value is a pointer to the
 * value behind it and its method table, made where a value is seen as the interface. So a result written
 * `&String`, `&Bytes` or `&I` is that view, by value: it holds the address, and is not itself kept at one. */
static bool is_view(const MsCheckProgram *program, uint32_t module, uint32_t node, const MsTypeRef *part) {
  if (ms_own_type_named(program, part, "String") || ms_own_type_named(program, part, "Bytes")) return true;
  const MsMethodEntry *method = ms_check_method_at(program, module, node);
  MsSymbolId symbol = 0;
  if (method == NULL && program->decl_symbols != NULL && module < program->decl_modules_len && node < program->decl_base[module + 1] - program->decl_base[module]) {
    symbol = program->decl_symbols[program->decl_base[module] + node];
  }
  const MsTy declared = method != NULL ? method->ty : (symbol != 0 && symbol < program->symbols.len ? program->symbols.ptr[symbol].ty : MS_TY_NONE);
  if (declared == MS_TY_NONE || ms_ty_kind(&program->types, declared) != MS_TY_FUNCTION) return false;
  const MsTy result = ms_ty_result(&program->types, declared);
  return ms_ty_kind(&program->types, ms_ty_is(&program->types, result, MS_BUILTIN_Nullable) ? ms_ty_unwrap_nullable(&program->types, result) : result) == MS_TY_CONTRACT;
}

MsPlaceResult ms_own_place_result(const MsCheckProgram *program, uint32_t module, uint32_t node, const MsFunc *func) {
  const MsTypeRef *result = func != NULL && ms_func_has_body(func) ? func->result : NULL;
  if (result == NULL) return MS_PLACE_NONE;
  if (result->is_ref) return is_view(program, module, node, result) ? MS_PLACE_NONE : MS_PLACE_PART;
  return result->kind == MS_TYPE_NAMED && result->args.len == 1 && result->args.ptr[0]->is_ref && ms_own_type_named(program, result, "Nullable") &&
         !is_view(program, module, node, result->args.ptr[0]) ? MS_PLACE_NULLABLE : MS_PLACE_NONE;
}

MsPlaceResult ms_own_call_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  if (call == NULL || call->kind != MS_E_CALL) return MS_PLACE_NONE;
  const MsCall *fact = ms_facts_call(facts, call->id);
  if (fact == NULL || !ms_own_is_fn_or_method(fact->callee.kind) || fact->callee.decl.module >= program->modules.len) return MS_PLACE_NONE;
  return ms_own_place_result(program, fact->callee.decl.module, fact->callee.decl.node, ms_own_find_func(program, &fact->callee));
}

bool ms_own_call_is_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  return ms_own_call_place(program, facts, call) == MS_PLACE_PART;
}
