/* Owns token metadata and the syntax walker. */
#include "compiler/syntax/parse_internal.h"
#include "compiler/syntax/token.h"
#include "compiler/syntax/walk.h"

#include "base/search.h"
#include "base/utf8.h"

/* ---- token metadata & keyword lookup ---- */

const MsTokMeta ms_tok_meta[MS_T_COUNT] = {
#define X(name, text, flags, prec) {text, flags, prec},
    MS_TOKENS(X)
#undef X
};

/* MS_T_And..MS_T_While are sorted by first byte (`void` precedes `var`); binary search the first byte, then scan the bucket. */
MsTok ms_tok_from_word(MsSpan word) {
  if (word.len > 9 || word.len == 0 ||
      (word.len > 1 && (word.ptr[0] < (uint8_t)ms_tok_meta[MS_T_And].str[0] ||
                        word.ptr[0] > (uint8_t)ms_tok_meta[MS_T_While].str[0]))) {
    return MS_T_Name; /* no keyword starts outside the sorted range's first and last bytes */
  }
  if (word.len == 1 && word.ptr[0] == '_') {
    return MS_T_Underscore;
  }
  _Static_assert(MS_T_While - MS_T_And == 25, "keywords contiguous");
  const uint8_t first = word.ptr[0];
  size_t low = MS_T_And, high = MS_T_While + 1;
  while (low < high) {
    const size_t mid = low + (high - low) / 2;
    if ((uint8_t)ms_tok_meta[mid].str[0] < first) {
      low = mid + 1;
    } else {
      high = mid;
    }
  }
  for (; low <= MS_T_While && (uint8_t)ms_tok_meta[low].str[0] == first; low++) {
    const char *kw = ms_tok_meta[low].str;
    size_t k = 0;
    while (k < word.len && kw[k] != '\0' && (uint8_t)kw[k] == word.ptr[k]) {
      k++;
    }
    if (k == word.len && kw[k] == '\0') {
      return (MsTok)low;
    }
  }
  return MS_T_Name;
}

/* ---- source-order syntax walker ---- */

static void walk_params(const MsVisitor *v, MsParams params, bool call_hook);

static void walk_type(const MsVisitor *v, const MsTypeRef *t) {
  if (t == NULL || v->params == NULL) {
    return;
  }
  if (t->kind == MS_TYPE_NAMED) {
    for (uint32_t i = 0; i < t->args.len; i++) {
      walk_type(v, t->args.ptr[i]);
    }
  } else if (t->kind == MS_TYPE_ARRAY) {
    walk_type(v, t->result);
    for (uint32_t i = 0; i < t->args.len; i++) walk_type(v, t->args.ptr[i]);
  } else {
    walk_params(v, t->params, true);
    walk_type(v, t->result);
  }
}

static void walk_params(const MsVisitor *v, MsParams params, bool call_hook) {
  if (call_hook && v->params != NULL) {
    v->params(v->ctx, params);
  }
  for (uint32_t i = 0; i < params.len; i++) {
    walk_type(v, params.ptr[i]->ty);
    if (params.ptr[i]->def != NULL) {
      ms_walk_expr(v, params.ptr[i]->def);
    }
  }
}

static void walk_methods(const MsVisitor *v, MsMethod *const *methods, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) {
    ms_walk_callable(v, methods[i]->func.params, methods[i]->func.body);
    walk_type(v, methods[i]->func.result);
  }
}

void ms_walk_decl(const MsVisitor *v, const MsDecl *d) {
  switch ((MsDeclKind)d->kind) {
  case MS_D_FN: ms_walk_callable(v, d->u.fn.params, d->u.fn.body); walk_type(v, d->u.fn.result); break;
  case MS_D_CONST: ms_walk_expr(v, d->u.konst.value); break;
  case MS_D_TYPE: walk_params(v, d->u.type.fields, false); break;
  case MS_D_ENUM:
    for (uint32_t i = 0; i < d->u.enumeration.cases.len; i++) {
      walk_params(v, d->u.enumeration.cases.ptr[i]->fields, true);
    }
    break;
  case MS_D_ALIAS:
    for (uint32_t i = 0; i < d->u.alias.targets.len; i++) {
      walk_type(v, d->u.alias.targets.ptr[i]);
    }
    break;
  case MS_D_INTERFACE: walk_methods(v, d->u.iface.methods.ptr, d->u.iface.methods.len); break;
  case MS_D_IMPL: walk_methods(v, d->u.impl.methods.ptr, d->u.impl.methods.len); break;
  case MS_D_TEST: ms_walk_block(v, d->u.test.body); break;
  }
}

void ms_walk_callable(const MsVisitor *v, MsParams params, MsStmts body) {
  walk_params(v, params, true);
  ms_walk_block(v, body);
}

void ms_each_returned(const MsExpr *value, void (*each)(void *ctx, const MsExpr *value), void *ctx) {
  if (value == NULL) return;
  if (value->kind != MS_E_MATCH) {
    each(ctx, value);
    return;
  }
  for (uint32_t arm = 0; arm < value->u.match.arms.len; arm++) ms_each_returned(value->u.match.arms.ptr[arm]->value, each, ctx);
}

void ms_walk_block(const MsVisitor *v, MsStmts body) {
  if (body.len == 0) {
    return;
  }
  if (v->block != NULL) {
    v->block(v->ctx, body);
  }
  for (uint32_t i = 0; i < body.len; i++) {
    ms_walk_stmt(v, body.ptr[i]);
  }
}

void ms_walk_stmt(const MsVisitor *v, const MsStmt *s) {
  if (v->stmt != NULL) {
    v->stmt(v->ctx, s);
  }
  if (v->enter_stmt != NULL && v->enter_stmt(v->ctx, s)) {
    return;
  }
  switch ((MsStmtKind)s->kind) {
  case MS_S_BIND: ms_walk_expr(v, s->u.bind.value); break;
  case MS_S_ASSIGN:
    if (s->u.assign.member_target) {
      ms_walk_expr(v, s->u.assign.target);
    }
    ms_walk_expr(v, s->u.assign.value);
    break;
  case MS_S_CALL: ms_walk_expr(v, s->u.expr); break;
  case MS_S_RETURN:
    if (s->u.expr != NULL) {
      ms_walk_expr(v, s->u.expr);
    }
    break;
  case MS_S_BREAK:
  case MS_S_CONTINUE: break;
  case MS_S_IF:
    ms_walk_expr(v, s->u.branch.cond);
    ms_walk_block(v, s->u.branch.body);
    ms_walk_block(v, s->u.branch.else_body);
    break;
  case MS_S_WHILE: ms_walk_expr(v, s->u.loop.cond); ms_walk_block(v, s->u.loop.body); break;
  case MS_S_FOR: ms_walk_expr(v, s->u.each.iter); ms_walk_block(v, s->u.each.body); break;
  }
}

static void walk_children(const MsVisitor *v, const MsExpr *e);

void ms_walk_expr(const MsVisitor *v, const MsExpr *e) {
  if (v->expr != NULL) {
    v->expr(v->ctx, e);
  }
  if (v->enter_expr != NULL && v->enter_expr(v->ctx, e)) {
    return;
  }
  if (e->kind != MS_E_NUMBER && e->kind != MS_E_BOOL && e->kind != MS_E_VOID && e->kind != MS_E_NAME) walk_children(v, e);
  if (v->leave_expr != NULL) {
    v->leave_expr(v->ctx, e);
  }
}

__attribute__((noinline)) static void walk_children(const MsVisitor *v, const MsExpr *e) {
  switch ((MsExprKind)e->kind) {
  case MS_E_NUMBER:
  case MS_E_BOOL:
  case MS_E_VOID:
  case MS_E_NAME: break;
  case MS_E_TEXT:
    for (uint32_t i = 0; i < e->u.text.len; i++) {
      if (e->u.text.ptr[i].expr != NULL) {
        ms_walk_expr(v, e->u.text.ptr[i].expr);
      }
    }
    break;
  case MS_E_MEMBER: ms_walk_expr(v, e->u.member.left); break;
  case MS_E_APPLY:
    ms_walk_expr(v, e->u.apply.left);
    if (e->u.apply.value != NULL) {
      ms_walk_expr(v, e->u.apply.value);
    }
    break;
  case MS_E_INDEX:
  case MS_E_BINARY:
    ms_walk_expr(v, e->u.bin.left);
    ms_walk_expr(v, e->u.bin.right);
    break;
  case MS_E_PROBE:
  case MS_E_UNARY: ms_walk_expr(v, e->u.bin.left); break;
  case MS_E_LIST:
    for (uint32_t i = 0; i < e->u.list.len; i++) {
      ms_walk_expr(v, e->u.list.ptr[i]);
    }
    break;
  case MS_E_MAP:
    for (uint32_t i = 0; i < e->u.map.len; i++) {
      ms_walk_expr(v, e->u.map.ptr[i].key);
      ms_walk_expr(v, e->u.map.ptr[i].value);
    }
    break;
  case MS_E_LAMBDA:
    ms_walk_callable(v, e->u.lambda.params, e->u.lambda.body);
    walk_type(v, e->u.lambda.result);
    break;
  case MS_E_CALL:
    ms_walk_expr(v, e->u.call.callee);
    for (uint32_t i = 0; i < e->u.call.args.len; i++) {
      ms_walk_expr(v, e->u.call.args.ptr[i].value);
    }
    break;
  case MS_E_MATCH:
    ms_walk_expr(v, e->u.match.scrutinee);
    for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
      const MsArm *arm = e->u.match.arms.ptr[i];
      ms_walk_block(v, arm->body);
      if (arm->value != NULL) {
        ms_walk_expr(v, arm->value);
      }
    }
    break;
  }
}

void ms_walk_pattern(const MsPattern *pattern, void (*on_name)(void *ctx, const MsPattern *name), void *ctx) {
  if (pattern == NULL) {
    return;
  }
  switch ((MsPatternKind)pattern->kind) {
  case MS_P_NAME: on_name(ctx, pattern); return;
  case MS_P_LIST:
    for (uint32_t i = 0; i < pattern->u.list.len; i++) {
      ms_walk_pattern(pattern->u.list.ptr[i], on_name, ctx);
    }
    return;
  case MS_P_TYPE:
    for (uint32_t i = 0; i < pattern->u.fields.len; i++) {
      ms_walk_pattern(pattern->u.fields.ptr[i].pattern, on_name, ctx);
    }
    return;
  }
}

MsPos ms_expr_start(const MsExpr *e) {
  for (;;) {
    switch ((MsExprKind)e->kind) {
    case MS_E_MEMBER: e = e->u.member.left; break;
    case MS_E_APPLY: e = e->u.apply.left; break;
    case MS_E_INDEX:
    case MS_E_BINARY:
    case MS_E_PROBE: e = e->u.bin.left; break;
    case MS_E_CALL: e = e->u.call.callee; break;
    case MS_E_UNARY:
      if (e->op == MS_U_TRY) {
        e = e->u.bin.left; /* a postfix `?` starts where its operand does */
        break;
      }
      return e->pos;
    default: return e->pos;
    }
  }
}

/* ---- operator tables and names ---- */

static const uint8_t BIN_OP_TOK[] = {
    [MS_B_OR] = MS_T_Or,       [MS_B_AND] = MS_T_And,     [MS_B_EQ] = MS_T_EqEq,     [MS_B_NE] = MS_T_NotEq,
    [MS_B_LT] = MS_T_Lt,       [MS_B_GT] = MS_T_Gt,       [MS_B_LE] = MS_T_Le,       [MS_B_GE] = MS_T_Ge,
    [MS_B_ADD] = MS_T_Plus,    [MS_B_SUB] = MS_T_Minus,   [MS_B_MUL] = MS_T_Star,    [MS_B_DIV] = MS_T_Slash,
    [MS_B_REM] = MS_T_Percent, [MS_B_BITAND] = MS_T_Amp,  [MS_B_BITOR] = MS_T_Pipe,  [MS_B_BITXOR] = MS_T_Caret,
    [MS_B_SHL] = MS_T_Shl,     [MS_B_SHR] = MS_T_Shr,     [MS_B_USHR] = MS_T_Ushr,
};

bool parse_binary_op(MsTok k, MsBinaryOp *op) {
  for (size_t i = 0; i < MS_COUNT_OF(BIN_OP_TOK); i++) {
    if (BIN_OP_TOK[i] == k) {
      *op = (MsBinaryOp)i;
      return true;
    }
  }
  return false;
}

bool parse_arith_op(MsTok k, MsBinaryOp *op) {
  return (ms_tok_meta[k].flags & MS_TF_ARITH) != 0 && parse_binary_op(k, op);
}

const char *ms_unary_str(MsUnaryOp op) {
  static const char *const s[] = {"not", "-", "+", "try", "~"};
  return op < MS_COUNT_OF(s) ? s[op] : "try";
}

const char *ms_binary_str(MsBinaryOp op) { return ms_tok_meta[BIN_OP_TOK[op]].str; }
int ms_binary_precedence(MsBinaryOp op) { return ms_tok_meta[BIN_OP_TOK[op]].prec; }
