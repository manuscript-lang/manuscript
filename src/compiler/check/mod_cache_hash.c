/* compiler/check/mod_cache_hash.c: AST hashing of default expressions and constant initializers for `.msmod` keys. */
#include "compiler/check/check_internal.h"

/* ---- AST hashing for default expressions and constant initializers ---- */

enum { AST_HASH_MAX_DEPTH = 512 };

void ms_mod_hash_type_ref_ast(MsSha256 *h, const MsNames *names, const MsTypeRef *tr, uint32_t depth, bool *overflow);
void ms_mod_hash_expr_ast(MsSha256 *h, const MsNames *names, const MsExpr *e, uint32_t depth, bool *overflow);

static uint8_t param_flags_byte(const MsParam *p) {
  return (uint8_t)((p->is_mutable ? 1u : 0u) | (p->moving ? 2u : 0u) | (p->holding ? 4u : 0u) |
                   (p->implied_default ? 8u : 0u) | (p->def != NULL ? 16u : 0u));
}

void ms_mod_hash_type_ref_ast(MsSha256 *h, const MsNames *names, const MsTypeRef *tr, uint32_t depth, bool *overflow) {
  if (tr == NULL) {
    hash_u8(h, 0);
    return;
  }
  if (depth > AST_HASH_MAX_DEPTH) {
    *overflow = true;
    return;
  }
  hash_u8(h, 1);
  hash_u8(h, (uint8_t)tr->kind);
  hash_name(h, names, tr->name);
  hash_u8(h, tr->is_ref ? 1u : 0u);
  hash_u32(h, tr->args.len);
  for (uint32_t i = 0; i < tr->args.len; i++) {
    ms_mod_hash_type_ref_ast(h, names, tr->args.ptr[i], depth + 1, overflow);
  }
  hash_u32(h, tr->params.len);
  for (uint32_t i = 0; i < tr->params.len; i++) {
    const MsParam *p = tr->params.ptr[i];
    hash_name(h, names, p->name);
    hash_u8(h, param_flags_byte(p));
    ms_mod_hash_type_ref_ast(h, names, p->ty, depth + 1, overflow);
    if (p->def != NULL) ms_mod_hash_expr_ast(h, names, p->def, depth + 1, overflow);
  }
  ms_mod_hash_type_ref_ast(h, names, tr->result, depth + 1, overflow);
}

static void hash_stmt_ast(MsSha256 *h, const MsNames *names, const MsStmt *st, uint32_t depth, bool *overflow);

static void hash_stmts_ast(MsSha256 *h, const MsNames *names, MsStmts stmts, uint32_t depth, bool *overflow) {
  hash_u32(h, stmts.len);
  for (uint32_t i = 0; i < stmts.len; i++) {
    hash_stmt_ast(h, names, stmts.ptr[i], depth + 1, overflow);
  }
}

static void hash_pattern_ast(MsSha256 *h, const MsNames *names, const MsPattern *p, uint32_t depth, bool *overflow) {
  if (p == NULL) {
    hash_u8(h, 0);
    return;
  }
  if (depth > AST_HASH_MAX_DEPTH) {
    *overflow = true;
    return;
  }
  hash_u8(h, (uint8_t)(p->kind + 1));
  switch ((MsPatternKind)p->kind) {
  case MS_P_NAME:
    hash_name(h, names, p->u.name);
    break;
  case MS_P_LIST:
    hash_u32(h, p->u.list.len);
    for (uint32_t i = 0; i < p->u.list.len; i++) {
      hash_pattern_ast(h, names, p->u.list.ptr[i], depth + 1, overflow);
    }
    break;
  case MS_P_TYPE:
    hash_u32(h, p->u.fields.len);
    for (uint32_t i = 0; i < p->u.fields.len; i++) {
      hash_name(h, names, p->u.fields.ptr[i].name);
      hash_pattern_ast(h, names, p->u.fields.ptr[i].pattern, depth + 1, overflow);
    }
    break;
  }
}

static void hash_stmt_ast(MsSha256 *h, const MsNames *names, const MsStmt *st, uint32_t depth, bool *overflow) {
  if (st == NULL) {
    hash_u8(h, 0);
    return;
  }
  if (depth > AST_HASH_MAX_DEPTH) {
    *overflow = true;
    return;
  }
  hash_u8(h, (uint8_t)(st->kind + 1));
  switch ((MsStmtKind)st->kind) {
  case MS_S_BIND:
    hash_u8(h, st->u.bind.is_mutable ? 1 : 0);
    hash_pattern_ast(h, names, st->u.bind.pattern, depth + 1, overflow);
    ms_mod_hash_type_ref_ast(h, names, st->u.bind.ty, depth + 1, overflow);
    ms_mod_hash_expr_ast(h, names, st->u.bind.value, depth + 1, overflow);
    break;
  case MS_S_ASSIGN:
    hash_u8(h, (uint8_t)((st->u.assign.member_target ? 1u : 0u) | (st->u.assign.has_compound ? 2u : 0u)));
    hash_u8(h, st->u.assign.compound);
    hash_name(h, names, st->u.assign.name);
    ms_mod_hash_expr_ast(h, names, st->u.assign.target, depth + 1, overflow);
    ms_mod_hash_expr_ast(h, names, st->u.assign.value, depth + 1, overflow);
    break;
  case MS_S_CALL:
  case MS_S_RETURN:
    ms_mod_hash_expr_ast(h, names, st->u.expr, depth + 1, overflow);
    break;
  case MS_S_BREAK:
  case MS_S_CONTINUE:
    break;
  case MS_S_IF:
    hash_u8(h, st->u.branch.is_mutable ? 1 : 0);
    hash_pattern_ast(h, names, st->u.branch.binding, depth + 1, overflow);
    ms_mod_hash_expr_ast(h, names, st->u.branch.cond, depth + 1, overflow);
    hash_stmts_ast(h, names, st->u.branch.body, depth + 1, overflow);
    hash_stmts_ast(h, names, st->u.branch.else_body, depth + 1, overflow);
    break;
  case MS_S_WHILE:
    ms_mod_hash_expr_ast(h, names, st->u.loop.cond, depth + 1, overflow);
    hash_stmts_ast(h, names, st->u.loop.body, depth + 1, overflow);
    break;
  case MS_S_FOR:
    hash_name(h, names, st->u.each.name);
    ms_mod_hash_expr_ast(h, names, st->u.each.iter, depth + 1, overflow);
    hash_stmts_ast(h, names, st->u.each.body, depth + 1, overflow);
    break;
  }
}

void ms_mod_hash_expr_ast(MsSha256 *h, const MsNames *names, const MsExpr *e, uint32_t depth, bool *overflow) {
  if (e == NULL) {
    hash_u8(h, 0);
    return;
  }
  if (depth > AST_HASH_MAX_DEPTH) {
    *overflow = true;
    return;
  }
  hash_u8(h, (uint8_t)(e->kind + 1));
  hash_u8(h, e->op);
  switch ((MsExprKind)e->kind) {
  case MS_E_NUMBER:
  case MS_E_NAME:
    hash_name(h, names, e->u.sym);
    break;
  case MS_E_BOOL:
    hash_u8(h, e->u.flag ? 1 : 0);
    break;
  case MS_E_VOID:
    break;
  case MS_E_TEXT:
    hash_u32(h, e->u.text.len);
    for (uint32_t i = 0; i < e->u.text.len; i++) {
      hash_u8(h, e->u.text.ptr[i].expr != NULL ? 1 : 0);
      if (e->u.text.ptr[i].expr != NULL) {
        ms_mod_hash_expr_ast(h, names, e->u.text.ptr[i].expr, depth + 1, overflow);
      } else {
        hash_span(h, e->u.text.ptr[i].lit);
      }
    }
    break;
  case MS_E_MEMBER:
    ms_mod_hash_expr_ast(h, names, e->u.member.left, depth + 1, overflow);
    hash_name(h, names, e->u.member.name);
    break;
  case MS_E_APPLY:
    ms_mod_hash_expr_ast(h, names, e->u.apply.left, depth + 1, overflow);
    hash_u32(h, e->u.apply.types.len);
    for (uint32_t i = 0; i < e->u.apply.types.len; i++) {
      ms_mod_hash_type_ref_ast(h, names, e->u.apply.types.ptr[i], depth + 1, overflow);
    }
    ms_mod_hash_expr_ast(h, names, e->u.apply.value, depth + 1, overflow);
    break;
  case MS_E_INDEX:
  case MS_E_BINARY:
    ms_mod_hash_expr_ast(h, names, e->u.bin.left, depth + 1, overflow);
    ms_mod_hash_expr_ast(h, names, e->u.bin.right, depth + 1, overflow);
    break;
  case MS_E_UNARY:
  case MS_E_PROBE:
    ms_mod_hash_expr_ast(h, names, e->u.bin.left, depth + 1, overflow);
    break;
  case MS_E_LIST:
    hash_u32(h, e->u.list.len);
    for (uint32_t i = 0; i < e->u.list.len; i++) {
      ms_mod_hash_expr_ast(h, names, e->u.list.ptr[i], depth + 1, overflow);
    }
    break;
  case MS_E_MAP:
    hash_u32(h, e->u.map.len);
    for (uint32_t i = 0; i < e->u.map.len; i++) {
      ms_mod_hash_expr_ast(h, names, e->u.map.ptr[i].key, depth + 1, overflow);
      ms_mod_hash_expr_ast(h, names, e->u.map.ptr[i].value, depth + 1, overflow);
    }
    break;
  case MS_E_LAMBDA:
    hash_u32(h, e->u.lambda.params.len);
    for (uint32_t i = 0; i < e->u.lambda.params.len; i++) {
      const MsParam *p = e->u.lambda.params.ptr[i];
      hash_name(h, names, p->name);
      hash_u8(h, param_flags_byte(p));
      ms_mod_hash_type_ref_ast(h, names, p->ty, depth + 1, overflow);
      ms_mod_hash_expr_ast(h, names, p->def, depth + 1, overflow);
    }
    ms_mod_hash_type_ref_ast(h, names, e->u.lambda.result, depth + 1, overflow);
    hash_stmts_ast(h, names, e->u.lambda.body, depth + 1, overflow);
    break;
  case MS_E_CALL:
    ms_mod_hash_expr_ast(h, names, e->u.call.callee, depth + 1, overflow);
    hash_u32(h, e->u.call.args.len);
    for (uint32_t i = 0; i < e->u.call.args.len; i++) {
      hash_u8(h, e->u.call.args.ptr[i].has_name ? 1 : 0);
      hash_name(h, names, e->u.call.args.ptr[i].name);
      ms_mod_hash_expr_ast(h, names, e->u.call.args.ptr[i].value, depth + 1, overflow);
    }
    break;
  case MS_E_MATCH:
    ms_mod_hash_expr_ast(h, names, e->u.match.scrutinee, depth + 1, overflow);
    hash_u32(h, e->u.match.arms.len);
    for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
      const MsArm *arm = e->u.match.arms.ptr[i];
      hash_u8(h, (uint8_t)((arm->from_if ? 1u : 0u) | (arm->bare ? 2u : 0u)));
      ms_mod_hash_expr_ast(h, names, arm->path, depth + 1, overflow);
      hash_u32(h, arm->bindings.len);
      for (uint32_t k = 0; k < arm->bindings.len; k++) {
        hash_name(h, names, arm->bindings.ptr[k].name);
      }
      hash_stmts_ast(h, names, arm->body, depth + 1, overflow);
      ms_mod_hash_expr_ast(h, names, arm->value, depth + 1, overflow);
    }
    break;
  }
}

void ms_mod_hash_params_defaults(MsSha256 *h, const MsNames *names, MsParams params, bool *overflow) {
  hash_u32(h, params.len);
  for (uint32_t i = 0; i < params.len; i++) {
    const MsParam *p = params.ptr[i];
    hash_name(h, names, p->name);
    hash_u8(h, param_flags_byte(p));
    if (p->def != NULL) {
      ms_mod_hash_expr_ast(h, names, p->def, 0, overflow);
    }
  }
}

