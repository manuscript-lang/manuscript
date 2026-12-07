/* compiler/own/bind.c: reading bindings out of the checker's facts. */
#include "compiler/own/own_internal.h"
#include "compiler/syntax/walk.h"

bool ms_bind_of(const MsFacts *facts, MsNode node, uint32_t *binding) {
  const MsRef *ref = ms_facts_ref(facts, node);
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM)) {
    return false;
  }
  *binding = ref->decl.node;
  return true;
}

bool ms_bind_field_chain(const MsFacts *facts, MsArena *arena, const MsExpr *expr, const MsExpr **root,
                         uint32_t *binding, MsLivePath *path) {
  uint32_t depth = 0;
  const MsExpr *at = expr;
  while (at->kind == MS_E_MEMBER) {
    depth++;
    at = at->u.member.left;
  }
  if (depth == 0 || at->kind != MS_E_NAME || !ms_bind_of(facts, at->id, binding)) {
    return false;
  }
  MsName *names = MS_ARENA_NEW_ARRAY(arena, MsName, depth);
  at = expr;
  for (uint32_t index = depth; index > 0; index--) {
    names[index - 1] = at->u.member.name;
    at = at->u.member.left;
  }
  *root = at;
  *path = (MsLivePath){.names = names, .len = depth};
  return true;
}

/* The node ids a lambda's own syntax spans, and the bindings it names, collected in one walk. */
typedef struct CaptureScan {
  const MsFacts *facts;
  MsBindIdList seen; /* the nodes of the lambda: a binding site among them is bound inside it */
  MsBindIdList used;
} CaptureScan;

static void note_node(CaptureScan *scan, MsNode node) {
  ms_bind_id_list_push(&scan->seen, node);
}

static void note_pattern(CaptureScan *scan, const MsPattern *pattern) {
  note_node(scan, pattern->id);
  if (pattern->kind == MS_P_LIST) {
    for (uint32_t index = 0; index < pattern->u.list.len; index++) {
      note_pattern(scan, pattern->u.list.ptr[index]);
    }
  } else if (pattern->kind == MS_P_TYPE) {
    for (uint32_t index = 0; index < pattern->u.fields.len; index++) {
      note_pattern(scan, pattern->u.fields.ptr[index].pattern);
    }
  }
}

static void scan_stmt(void *context, const MsStmt *stmt) {
  CaptureScan *scan = context;
  note_node(scan, stmt->id);
  if (stmt->kind == MS_S_BIND) {
    note_pattern(scan, stmt->u.bind.pattern);
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    note_pattern(scan, stmt->u.branch.binding);
  }
}

static void scan_expr(void *context, const MsExpr *expr) {
  CaptureScan *scan = context;
  note_node(scan, expr->id);
  if (expr->kind == MS_E_LAMBDA) {
    for (uint32_t index = 0; index < expr->u.lambda.params.len; index++) {
      note_node(scan, expr->u.lambda.params.ptr[index]->id);
    }
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
      for (uint32_t at = 0; at < expr->u.match.arms.ptr[index]->bindings.len; at++) {
        note_node(scan, expr->u.match.arms.ptr[index]->bindings.ptr[at].id);
      }
    }
  } else if (expr->kind == MS_E_NAME) {
    uint32_t binding = 0;
    if (ms_bind_of(scan->facts, expr->id, &binding)) {
      ms_bind_id_list_push(&scan->used, binding);
    }
  }
}

MsBindIdList ms_bind_captures(const MsFacts *facts, const MsExpr *lambda) {
  CaptureScan scan = {.facts = facts};
  const MsVisitor visitor = {.ctx = &scan, .stmt = scan_stmt, .expr = scan_expr};
  ms_walk_expr(&visitor, lambda);
  MsBindIdList captures = {0};
  for (size_t index = 0; index < scan.used.len; index++) {
    const uint32_t binding = scan.used.ptr[index];
    const bool inside = ms_bind_id_list_contains(&scan.seen, binding);
    if (!inside && !ms_bind_id_list_contains(&captures, binding)) {
      ms_bind_id_list_push(&captures, binding);
    }
  }
  ms_bind_id_list_free(&scan.used);
  ms_bind_id_list_free(&scan.seen);
  return captures;
}

bool ms_bind_is_constructor(const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind == MS_E_APPLY && callee->u.apply.types.len != 0) { /* `Box[Int](...)`: the type is applied first */
    callee = callee->u.apply.left;
  }
  const MsRef *ref = ms_facts_ref(facts, callee->id);
  return ref != NULL && (ref->kind == MS_REF_TYPE || ref->kind == MS_REF_CASE);
}
