/* compiler/lower/lower_var_scan.c: what a function body does to a local after its declaration, for the binding rules of lower_stmt.c. */
#include "compiler/syntax/walk.h"
#include "compiler/lower/lower_fn.h"
#include "compiler/own/result_borrows.h"

static bool pos_after(MsPos a, MsPos b) {
  return a.line > b.line || (a.line == b.line && a.column > b.column);
}

static void note_store(void *ctx, const MsStmt *stmt) {
  LowerFn *fn = ctx;
  if (stmt->kind != MS_S_ASSIGN || stmt->u.assign.member_target) {
    return;
  }
  const MsRef *ref = ms_facts_ref(fn->facts, stmt->u.assign.target != NULL ? stmt->u.assign.target->id : stmt->id);
  if (ref == NULL || ref->kind != MS_REF_LOCAL || ref->local >= fn->var_scan_len) {
    return;
  }
  const uint32_t local = ref->local;
  if (pos_after(stmt->pos, fn->var_last_store[local])) {
    fn->var_last_store[local] = stmt->pos;
  }
  if (!fn->var_stores_owned[local]) {
    const MsExpr *stored = stmt->u.assign.value;
    const MsCall *called = stored != NULL && stored->kind == MS_E_CALL && !stmt->u.assign.has_compound
                               ? ms_facts_call(fn->facts, stored->id)
                               : NULL;
    fn->var_stores_owned[local] =
        called == NULL || (called->callee.kind != MS_REF_FUNCTION && called->callee.kind != MS_REF_METHOD) ||
        !ms_own_result_is_borrowed(fn->cx->program, called->callee.decl.module, called->callee.decl.node);
  }
}

static void ensure_var_scan(LowerFn *fn) {
  if (fn->var_scan_done) {
    return;
  }
  fn->var_scan_done = true;
  fn->var_scan_len = fn->nvars;
  if (fn->var_scan_len == 0) {
    return;
  }
  fn->var_stores_owned = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, bool, fn->var_scan_len);
  fn->var_last_store = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MsPos, fn->var_scan_len);
  const MsVisitor visitor = {.ctx = fn, .stmt = note_store};
  if (fn->func != NULL) {
    ms_walk_block(&visitor, fn->func->body);
  } else if (fn->lambda != NULL) {
    ms_walk_block(&visitor, fn->lambda->expr->u.lambda.body);
  }
}

/* Whether a `var` is ever given a value that is not a borrowing call's result (`found = own.clone()`, `found += "!"`): it then
 * owns what it holds, so a view bound at its declaration is copied there. */
bool fn_var_stores_owned(LowerFn *fn, uint32_t local) {
  ensure_var_scan(fn);
  return local < fn->var_scan_len && fn->var_stores_owned[local];
}

/* Whether the local is assigned after `after` in the function's text: a name that took the local's value by a last-use move
 * must not read a later assignment. */
bool fn_stored_after(LowerFn *fn, uint32_t local, MsPos after) {
  ensure_var_scan(fn);
  return local < fn->var_scan_len && pos_after(fn->var_last_store[local], after);
}

