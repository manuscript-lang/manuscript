/* compiler/own/reads.c: reads of owners for the borrow pass: a read conflicts with a live exclusive (`var`) borrow. */
#include "compiler/own/borrows_internal.h"

const MsExpr *ms_borrows_open_closure(const Borrows *pass, const MsExpr *name) {
  uint32_t binding = 0;
  if (pass->outer == NULL || !ms_bind_of(pass->facts, name->id, &binding)) return NULL;
  MsBindIdList captures = ms_bind_captures(pass->facts, pass->outer);
  const bool captured = ms_bind_id_list_contains(&captures, binding);
  ms_bind_id_list_free(&captures);
  return captured ? pass->outer : NULL;
}

/* A read of a local or parameter at its whole field place (`b.items` in `b.items.length()`); a read inside an
 * earlier read of the same root is that read. It conflicts only with an exclusive borrow of an overlapping part. */
void ms_borrows_note_read(Borrows *pass, const MsExpr *expr) {
  const MsExpr *root = ms_own_member_root(expr), *place = expr;
  uint32_t binding = 0;
  if ((expr->kind != MS_E_NAME && expr->kind != MS_E_MEMBER) || !ms_own_is_name(root) || !ms_bind_of(pass->facts, root->id, &binding)) return;
  const MsPos start = ms_expr_start(expr);
  for (size_t i = pass->changes.len; i > 0 && pass->changes.ptr[i - 1].read; i--) {
    const Change *seen = &pass->changes.ptr[i - 1];
    if (seen->root == binding && seen->pos.offset <= start.offset && expr->end.offset <= seen->node_end) return;
  }
  for (const MsRef *ref; place->kind == MS_E_MEMBER; place = place->u.member.left) {
    if ((ref = ms_facts_ref(pass->facts, place->id)) != NULL && ref->kind == MS_REF_FIELD) break;
  }
  change_list_push(&pass->changes, (Change){.root = binding, .pos = start, .end = place->end.offset, .node = expr->id, .at = start,
                                            .place = place, .read = true, .via_node = MS_NO_NODE, .node_end = expr->end.offset,
                                            .stmt = pass->stmt, .lambda = ms_borrows_open_closure(pass, root)});
}

/* A read in the statement that last uses the borrow conflicts too: `xs.extend(b.items)` reaches one call with both. */
bool ms_borrows_used_in_statement(const Borrows *pass, const Change *read, uint32_t binding) {
  for (size_t i = 0; read->read && read->via_node == MS_NO_NODE && i < pass->changes.len; i++) {
    if (pass->changes.ptr[i].root == binding && pass->changes.ptr[i].stmt == read->stmt && pass->changes.ptr[i].read) return true;
  }
  return false;
}
