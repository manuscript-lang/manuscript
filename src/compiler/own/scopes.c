/* compiler/own/scopes.c: see scopes.h. */
#include "compiler/own/scopes.h"

#include <stdlib.h>
#include <string.h>

#include "compiler/check/properties.h"
#include "compiler/own/bind.h"
#include "compiler/syntax/walk.h"

typedef struct Collect {
  MsCheckProgram *program;
  const MsFacts *facts;
  MsOwnScopes *out;
  uint32_t current;
  uint32_t *decl_counts; /* per-scope next decl_index, indexed by scope_id - 1 */
  size_t decl_cap;
  uint32_t high;
} Collect;

static void measure_expr(void *ctx, const MsExpr *expr) {
  Collect *pass = ctx;
  if (expr->end.offset > pass->high) {
    pass->high = expr->end.offset;
  }
}

static uint32_t stmts_end(Collect *pass, MsStmts body) {
  pass->high = 0;
  ms_walk_block(&(MsVisitor){.ctx = pass, .expr = measure_expr}, body);
  return pass->high;
}

static uint32_t push_scope(Collect *pass, uint32_t parent, uint32_t lo, uint32_t hi, bool is_loop) {
  const uint32_t id = (uint32_t)pass->out->scopes.len + 1;
  uint32_t loop_scope = 0;
  if (is_loop) {
    loop_scope = id;
  } else if (parent != 0) {
    loop_scope = pass->out->scopes.ptr[parent - 1].loop_scope;
  }
  ms_own_scope_list_push(&pass->out->scopes,
                         (MsOwnScope){.parent = parent, .loop_scope = loop_scope, .lo = lo, .hi = hi, .is_loop = is_loop});
  if (id > pass->decl_cap) {
    const size_t next = pass->decl_cap == 0 ? 16 : pass->decl_cap * 2;
    uint32_t *grown = calloc(next, sizeof *grown);
    if (pass->decl_counts != NULL) {
      memcpy(grown, pass->decl_counts, pass->decl_cap * sizeof *grown);
      free(pass->decl_counts);
    }
    pass->decl_counts = grown;
    pass->decl_cap = next;
  }
  pass->decl_counts[id - 1] = 0;
  return id;
}

static void record_binding(Collect *pass, uint32_t binding, uint32_t scope, MsPos at, MsName name, MsNode ty_node,
                           bool is_param) {
  if (ms_own_bind_map_get(&pass->out->by_binding, binding) != NULL) {
    return;
  }
  const MsTy ty = ms_facts_type(pass->facts, ty_node);
  const bool closeable = ty != MS_TY_NONE && ms_check_holds_resource(pass->program, ty);
  const uint32_t decl_index = scope != 0 ? pass->decl_counts[scope - 1]++ : 0;
  const uint32_t slot = (uint32_t)pass->out->bindings.len;
  ms_own_binding_list_push(&pass->out->bindings,
                           (MsOwnBinding){.binding = binding, .scope = scope, .decl_index = decl_index,
                                          .decl_offset = at.offset, .at = at, .name = name,
                                          .is_closeable = closeable, .is_param = is_param});
  ms_own_bind_map_put(&pass->out->by_binding, binding, slot);
}

static void record_pattern(Collect *pass, const MsPattern *pattern, uint32_t scope) {
  if (pattern == NULL) {
    return;
  }
  switch ((MsPatternKind)pattern->kind) {
  case MS_P_NAME: {
    uint32_t binding = 0;
    if (ms_bind_of(pass->facts, pattern->id, &binding)) {
      record_binding(pass, binding, scope, pattern->pos, pattern->u.name, pattern->id, false);
    }
    return;
  }
  case MS_P_LIST:
    for (uint32_t index = 0; index < pattern->u.list.len; index++) {
      record_pattern(pass, pattern->u.list.ptr[index], scope);
    }
    return;
  case MS_P_TYPE:
    for (uint32_t index = 0; index < pattern->u.fields.len; index++) {
      record_pattern(pass, pattern->u.fields.ptr[index].pattern, scope);
    }
    return;
  }
}

static void walk_stmts(Collect *pass, MsStmts body);

static void walk_expr(Collect *pass, const MsExpr *expr) {
  if (expr == NULL) {
    return;
  }
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER:
  case MS_E_BOOL:
  case MS_E_VOID:
  case MS_E_NAME:
    return;
  case MS_E_UNARY:
  case MS_E_PROBE:
    walk_expr(pass, expr->u.bin.left);
    return;
  case MS_E_INDEX:
  case MS_E_BINARY:
    walk_expr(pass, expr->u.bin.left);
    walk_expr(pass, expr->u.bin.right);
    return;
  case MS_E_MEMBER:
    walk_expr(pass, expr->u.member.left);
    return;
  case MS_E_APPLY:
    walk_expr(pass, expr->u.apply.left);
    return;
  case MS_E_CALL:
    walk_expr(pass, expr->u.call.callee);
    for (uint32_t index = 0; index < expr->u.call.args.len; index++) {
      walk_expr(pass, expr->u.call.args.ptr[index].value);
    }
    return;
  case MS_E_LIST:
    for (uint32_t index = 0; index < expr->u.list.len; index++) {
      walk_expr(pass, expr->u.list.ptr[index]);
    }
    return;
  case MS_E_MAP:
    for (uint32_t index = 0; index < expr->u.map.len; index++) {
      walk_expr(pass, expr->u.map.ptr[index].key);
      walk_expr(pass, expr->u.map.ptr[index].value);
    }
    return;
  case MS_E_TEXT:
    for (uint32_t index = 0; index < expr->u.text.len; index++) {
      walk_expr(pass, expr->u.text.ptr[index].expr);
    }
    return;
  case MS_E_LAMBDA: {
    const uint32_t saved = pass->current;
    const uint32_t hi = stmts_end(pass, expr->u.lambda.body);
    pass->current = push_scope(pass, saved, expr->pos.offset, hi > expr->end.offset ? hi : expr->end.offset, false);
    for (uint32_t index = 0; index < expr->u.lambda.params.len; index++) {
      const MsParam *param = expr->u.lambda.params.ptr[index];
      uint32_t binding = 0;
      if (ms_bind_of(pass->facts, param->id, &binding)) {
        record_binding(pass, binding, pass->current, param->pos, param->name, param->id, true);
      }
    }
    walk_stmts(pass, expr->u.lambda.body);
    pass->current = saved;
    return;
  }
  case MS_E_MATCH:
    walk_expr(pass, expr->u.match.scrutinee);
    for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
      const MsArm *arm = expr->u.match.arms.ptr[index];
      const uint32_t saved = pass->current;
      uint32_t hi = arm->body.len != 0 ? stmts_end(pass, arm->body) : 0;
      if (arm->value != NULL && arm->value->end.offset > hi) {
        hi = arm->value->end.offset;
      }
      pass->current = push_scope(pass, saved, arm->pos.offset, hi, false);
      for (uint32_t at = 0; at < arm->bindings.len; at++) {
        record_binding(pass, arm->bindings.ptr[at].id, pass->current, arm->pos, arm->bindings.ptr[at].name,
                       arm->bindings.ptr[at].id, false);
      }
      walk_stmts(pass, arm->body);
      walk_expr(pass, arm->value);
      pass->current = saved;
    }
    return;
  }
}

static void walk_stmts(Collect *pass, MsStmts body) {
  for (uint32_t index = 0; index < body.len; index++) {
    const MsStmt *stmt = body.ptr[index];
    switch ((MsStmtKind)stmt->kind) {
    case MS_S_BIND:
      walk_expr(pass, stmt->u.bind.value);
      record_pattern(pass, stmt->u.bind.pattern, pass->current);
      break;
    case MS_S_ASSIGN:
      walk_expr(pass, stmt->u.assign.target);
      walk_expr(pass, stmt->u.assign.value);
      break;
    case MS_S_CALL:
    case MS_S_RETURN:
      walk_expr(pass, stmt->u.expr);
      break;
    case MS_S_BREAK:
    case MS_S_CONTINUE:
      break;
    case MS_S_IF: {
      walk_expr(pass, stmt->u.branch.cond);
      const uint32_t saved = pass->current;
      const uint32_t then_hi = stmts_end(pass, stmt->u.branch.body);
      pass->current = push_scope(pass, saved, stmt->pos.offset, then_hi, false);
      record_pattern(pass, stmt->u.branch.binding, pass->current);
      walk_stmts(pass, stmt->u.branch.body);
      if (stmt->u.branch.else_body.len != 0) {
        const uint32_t else_hi = stmts_end(pass, stmt->u.branch.else_body);
        pass->current = push_scope(pass, saved, stmt->u.branch.else_body.ptr[0]->pos.offset, else_hi, false);
        walk_stmts(pass, stmt->u.branch.else_body);
      }
      pass->current = saved;
      break;
    }
    case MS_S_WHILE: {
      walk_expr(pass, stmt->u.loop.cond);
      const uint32_t saved = pass->current;
      const uint32_t hi = stmts_end(pass, stmt->u.loop.body);
      pass->current = push_scope(pass, saved, stmt->pos.offset, hi, true);
      walk_stmts(pass, stmt->u.loop.body);
      pass->current = saved;
      break;
    }
    case MS_S_FOR: {
      walk_expr(pass, stmt->u.each.iter);
      const uint32_t saved = pass->current;
      const uint32_t hi = stmts_end(pass, stmt->u.each.body);
      pass->current = push_scope(pass, saved, stmt->pos.offset, hi, true);
      record_binding(pass, stmt->id, pass->current, stmt->pos, stmt->u.each.name, stmt->id, false);
      walk_stmts(pass, stmt->u.each.body);
      pass->current = saved;
      break;
    }
    }
  }
}

static void walk_callable(Collect *pass, MsParams params, MsStmts body, uint32_t lo) {
  const uint32_t hi = stmts_end(pass, body);
  pass->current = push_scope(pass, 0, lo, hi, false);
  for (uint32_t index = 0; index < params.len; index++) {
    const MsParam *param = params.ptr[index];
    uint32_t binding = 0;
    if (ms_bind_of(pass->facts, param->id, &binding)) {
      record_binding(pass, binding, pass->current, param->pos, param->name, param->id, true);
    }
  }
  walk_stmts(pass, body);
  pass->current = 0;
}

void ms_own_scopes_collect(MsOwnScopes *out, MsCheckProgram *program, const MsFacts *facts, const MsDecl *decl) {
  Collect pass = {.program = program, .facts = facts, .out = out};
  if (decl->kind == MS_D_FN && !decl->u.fn.deferred) {
    walk_callable(&pass, decl->u.fn.params, decl->u.fn.body, decl->pos.offset);
  } else if (decl->kind == MS_D_TEST) {
    walk_callable(&pass, (MsParams){0}, decl->u.test.body, decl->pos.offset);
  } else if (decl->kind == MS_D_IMPL) {
    for (uint32_t index = 0; index < decl->u.impl.methods.len; index++) {
      const MsMethod *method = decl->u.impl.methods.ptr[index];
      if (!method->func.deferred) {
        walk_callable(&pass, method->func.params, method->func.body, method->pos.offset);
      }
    }
  }
  free(pass.decl_counts);
}

void ms_own_scopes_clear(MsOwnScopes *scopes) {
  ms_own_scope_list_clear(&scopes->scopes);
  ms_own_binding_list_clear(&scopes->bindings);
  ms_own_bind_map_free(&scopes->by_binding);
  scopes->by_binding = (MsOwnBindMap){0};
}

void ms_own_scopes_free(MsOwnScopes *scopes) {
  ms_own_scope_list_free(&scopes->scopes);
  ms_own_binding_list_free(&scopes->bindings);
  ms_own_bind_map_free(&scopes->by_binding);
}

const MsOwnBinding *ms_own_scopes_binding(const MsOwnScopes *scopes, uint32_t binding) {
  const uint32_t *slot = ms_own_bind_map_get(&scopes->by_binding, binding);
  return slot != NULL ? &scopes->bindings.ptr[*slot] : NULL;
}

const MsOwnScope *ms_own_scopes_scope(const MsOwnScopes *scopes, uint32_t scope_id) {
  if (scope_id == 0 || scope_id > scopes->scopes.len) {
    return NULL;
  }
  return &scopes->scopes.ptr[scope_id - 1];
}

bool ms_own_scopes_contains(const MsOwnScopes *scopes, uint32_t ancestor, uint32_t descendant) {
  for (uint32_t cur = descendant; cur != 0; cur = scopes->scopes.ptr[cur - 1].parent) {
    if (cur == ancestor) {
      return true;
    }
  }
  return false;
}
