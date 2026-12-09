/* Owns expressions, assignment/compound targets, brackets, calls, lambdas, if, and match. */
#include "compiler/syntax/parse_internal.h"

const char PARSE_TRY_REMOVED[] = "'try' was replaced by a postfix '?': write f(x)? instead of try f(x)";

MS_LIST_DEFINE(StmtList, stmt_list, MsStmt *)

typedef struct Args {
  MsArg *ptr;
  uint32_t len;
} Args;

/* ---- plain index targets, cloning, and compound assignment ---- */

static bool plain_index(const MsExpr *e) {
  switch (e->kind) {
  case MS_E_NAME:
  case MS_E_NUMBER: return true;
  case MS_E_MEMBER: return plain_index(e->u.member.left);
  case MS_E_TEXT:
    for (uint32_t i = 0; i < e->u.text.len; i++) {
      if (e->u.text.ptr[i].expr != NULL)
        return false;
    }
    return true;
  default: return false;
  }
}

static bool plain_chain(const MsExpr *e) {
  for (;;) {
    if (e->kind == MS_E_MEMBER) {
      e = e->u.member.left;
    } else if (e->kind == MS_E_INDEX && plain_index(e->u.bin.right)) {
      e = e->u.bin.left;
    } else if (e->kind == MS_E_APPLY && e->u.apply.value != NULL && e->u.apply.types.len == 1 &&
               plain_index(e->u.apply.value)) {
      e = e->u.apply.left;
    } else {
      return e->kind == MS_E_NAME;
    }
  }
}

bool ms_plain_index_target(const MsExpr *left, const MsExpr *index) {
  return plain_chain(left) && plain_index(index);
}

static MsExpr *clone_chain(Parser *p, const MsExpr *e) {
  MsExpr *c = MS_ARENA_NEW(p->arena, MsExpr);
  *c = *e;
  c->id = parse_new_id(p);
  if (e->kind == MS_E_MEMBER) {
    c->u.member.left = clone_chain(p, e->u.member.left);
  } else if (e->kind == MS_E_INDEX) {
    c->u.bin.left = clone_chain(p, e->u.bin.left);
    c->u.bin.right = clone_chain(p, e->u.bin.right);
  } else if (e->kind == MS_E_APPLY) {
    c->u.apply.left = clone_chain(p, e->u.apply.left);
    c->u.apply.types = parse_copy_types(p, e->u.apply.types);
    c->u.apply.value = e->u.apply.value != NULL ? clone_chain(p, e->u.apply.value) : NULL;
  }
  return c;
}

MsExpr *parse_index_set(Parser *p, MsPos pos, MsExpr *left, MsExpr *index, MsExpr *value, bool reread) {
  if (reread && (index->kind == MS_E_NAME || index->kind == MS_E_MEMBER)) {
    MsExpr *receiver = clone_chain(p, index);
    MsExpr *callee = parse_mk_member(p, index->pos, receiver, parse_intern(p, "clone"));
    MsExpr *c = MS_ARENA_NEW(p->arena, MsExpr);
    *c = (MsExpr){.id = parse_new_id(p), .pos = index->pos, .end = index->end, .kind = MS_E_CALL, .u.call.callee = callee};
    index = c;
  }
  MsExpr *member = parse_mk_member(p, pos, left, parse_intern(p, MS_INDEX_SET));
  MsArg *args = MS_ARENA_NEW_ARRAY(p->arena, MsArg, 2);
  args[0] = (MsArg){index->pos, false, 0, index};
  args[1] = (MsArg){value->pos, false, 0, value};
  return parse_mk_call(p, pos, member, args, 2);
}

MS_NODISCARD bool parse_assign_target(Parser *p, MsToken start, MsExpr *e, MsStmt *st) {
  if (e->kind == MS_E_NAME) {
    MsSpan n = ms_names_span(p->names, e->u.sym);
    if (!ms_span_is_text(n, "self") && !ms_span_is_text(n, "fixture")) {
      st->u.assign.member_target = false;
      st->u.assign.name = e->u.sym;
      return true;
    }
  } else if (e->kind == MS_E_MEMBER) {
    st->u.assign.member_target = true;
    st->u.assign.target = e;
    return true;
  }
  return parse_fail(p, start,
                    ms_span_of_text("assignment requires a local binding name or type field; the left side of '=' "
                                    "must be a name or a.field; to change a collection element, write xs[index] = "
                                    "value on a List or m[key] = value on a Map"));
}

bool parse_compound_assignment(const Parser *p) {
  MsBinaryOp op;
  if (parse_arith_op(parse_kind(p), &op) && p->at + 1 < p->ntokens) {
    MsToken nx = p->tokens[p->at + 1];
    return nx.kind == MS_T_Assign && parse_peek(p).end.offset == nx.pos.offset;
  }
  return false;
}

MS_NODISCARD static bool compound_rhs(Parser *p, MsToken op, MsExpr *copy, MsBinaryOp *bop_out, MsExpr **value_out) {
  p->at += 2;
  MsBinaryOp bop;
  parse_arith_op((MsTok)op.kind, &bop);
  MsExpr *right = NULL;
  if (!parse_expression(p, 0, &right))
    return false;
  MsExpr *e = MS_ARENA_NEW(p->arena, MsExpr);
  *e = (MsExpr){.id = parse_new_id(p), .pos = op.pos, .end = right->end, .kind = MS_E_BINARY, .op = (uint8_t)bop, .u.bin = {copy, right}};
  *bop_out = bop;
  *value_out = e;
  return true;
}

MS_NODISCARD bool parse_compound(Parser *p, MsToken start, MsExpr *e, MsStmt *st) {
  MsToken op = parse_peek(p), equal = parse_ahead(p, 1);
  MsExpr *copy = plain_chain(e) ? clone_chain(p, e) : NULL;
  MsExpr *l = NULL, *ix = NULL, *value = NULL;
  MsBinaryOp bop;
  if (copy != NULL && ms_expr_index(e, &l, &ix)) {
    if (!compound_rhs(p, op, copy, &bop, &value))
      return false;
    st->kind = MS_S_CALL;
    st->u.expr = parse_index_set(p, e->pos, l, ix, value, true);
    return true;
  }
  if (!parse_assign_target(p, start, e, st))
    return false;
  if (copy == NULL) {
    MsDiag *d = parse_diag(
        p, op.pos,
        parse_fmt(p,
                  "compound assignment '%s=' needs a name or a.field target whose receiver is "
                  "names only; bind the receiver to a name first, or write the assignment out",
                  ms_tok_str((MsTok)op.kind)));
    d->has_end = true;
    d->end = equal.end;
    return false;
  }
  if (!compound_rhs(p, op, copy, &bop, &value))
    return false;
  st->kind = MS_S_ASSIGN;
  st->u.assign.has_compound = true;
  st->u.assign.compound = (uint8_t)bop;
  st->u.assign.value = value;
  return true;
}

static MsExpr *mk_unary(Parser *p, MsPos pos, MsUnaryOp op, MsExpr *operand) {
  MsExpr *e = parse_mk(p, pos, MS_E_UNARY);
  e->op = (uint8_t)op;
  e->u.bin.left = operand;
  return e;
}

/* ---- if expressions and match ---- */

MS_NODISCARD static bool if_branch(Parser *p, MsExpr **out) {
  if (!parse_need(p, MS_T_BlockOpen))
    return false;
  parse_newlines(p);
  if (!parse_expression(p, 0, out))
    return false;
  parse_newlines(p);
  return parse_need(p, MS_T_BlockClose);
}

MS_NODISCARD static bool if_expression(Parser *p, MsToken t, MsExpr **out) {
  MsExpr *cond = NULL, *then = NULL, *els = NULL;
  if (!parse_expression(p, 0, &cond) || !if_branch(p, &then))
    return false;
  if (parse_kind(p) != MS_T_Else)
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("an if expression needs an else branch; write 'if c { a } else { b }', or use "
                                      "an if statement when no value is needed"));
  MsToken else_token = parse_next(p);
  if (parse_kind(p) == MS_T_If) {
    MsToken nested = parse_next(p);
    if (!if_expression(p, nested, &els))
      return false;
  } else if (!if_branch(p, &els)) {
    return false;
  }
  MsArm **arms = MS_ARENA_NEW_ARRAY(p->arena, MsArm *, 2);
  for (int k = 0; k < 2; k++) {
    MsPos pos = k == 0 ? t.pos : else_token.pos;
    MsExpr *path = parse_mk(p, pos, MS_E_BOOL);
    path->u.flag = k == 0;
    MsArm *a = MS_ARENA_NEW(p->arena, MsArm);
    *a = (MsArm){.id = parse_new_id(p), .pos = pos, .path = path, .value = k == 0 ? then : els, .from_if = true};
    arms[k] = a;
  }
  MsExpr *m = parse_mk(p, t.pos, MS_E_MATCH);
  m->u.match.scrutinee = cond;
  m->u.match.arms.ptr = arms;
  m->u.match.arms.len = 2;
  *out = m;
  return true;
}

MS_NODISCARD static bool value_arm_inner(Parser *p, MsArm *a) {
  p->inline_return = false;
  if (parse_kind(p) == MS_T_Colon && parse_ahead(p, 1).kind != MS_T_Newline)
    return parse_fail_fix(p, parse_peek(p),
                          ms_span_of_text("a one-line match arm is written 'pattern => value'; a longer arm body goes "
                                          "in braces, 'pattern => { ... }'"),
                          ms_span_of_text(" =>"));
  if (!parse_need(p, MS_T_FatArrow))
    return false;
  if (parse_kind(p) == MS_T_Newline)
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("'=>' takes one statement or expression on the same line; write a longer arm "
                                      "body in braces, 'pattern => { ... }'"));
  if (parse_kind(p) == MS_T_If) {
    const size_t start = p->at;
    Checkpoint checkpoint = parse_checkpoint_take(p);
    p->inline_statement = true;
    MsExpr *value = NULL;
    if (parse_expression(p, 0, &value) && parse_end(p)) {
      p->inline_statement = false;
      a->value = value;
      return true;
    }
    parse_checkpoint_restore(p, &checkpoint);
    p->at = start;
  }
  bool indented = parse_take(p, MS_T_BlockOpen);
  if (indented)
    parse_newlines(p);
  p->inline_statement = !indented;
  size_t m = parse_mark(p);
  for (;;) {
    if (!parse_statements(p, true))
      return false;
    if (!indented)
      break;
    parse_newlines(p);
    if (parse_kind(p) == MS_T_BlockClose || parse_kind(p) == MS_T_Eof)
      break;
  }
  a->body.ptr = parse_finish(p, m, &a->body.len, sizeof(void *), _Alignof(void *));
  if (a->body.len != 0 && a->body.ptr[a->body.len - 1]->kind == MS_S_CALL) {
    a->value = a->body.ptr[a->body.len - 1]->u.expr;
    a->body.len--;
  }
  for (uint32_t k = 0; k < a->body.len; k++) {
    MsStmt *s = a->body.ptr[k];
    if (s->kind == MS_S_CALL) {
      MsExpr *e = s->u.expr;
      if (e->kind != MS_E_CALL && e->kind != MS_E_MATCH && !(e->kind == MS_E_UNARY && e->op == MS_U_TRY)) {
        parse_diag(p, s->pos, ms_span_of_text("an arm value must be its final expression"));
        return false;
      }
    }
  }
  if (indented) {
    parse_newlines(p);
    return parse_need(p, MS_T_BlockClose);
  }
  p->inline_statement = false;
  return parse_end(p);
}

MS_NODISCARD static bool match_arm(Parser *p, MsArm **out) {
  MsToken start = parse_peek(p);
  size_t bindings_start = parse_mark(p);
  bool bare = false;
  MsExpr *path = NULL;
  MsTok lk = parse_kind(p);
  if (lk == MS_T_Number || lk == MS_T_True || lk == MS_T_False || lk == MS_T_String ||
      (lk == MS_T_Minus && parse_ahead(p, 1).kind == MS_T_Number)) {
    if (!parse_expression(p, ms_binary_precedence(MS_B_BITOR) + 1, &path))
      return false;
  } else if (parse_take(p, MS_T_Underscore)) {
    path = parse_mk_name(p, start.pos, parse_intern(p, "_"));
  } else {
    MsToken ct = {0};
    if (!parse_need_token(p, MS_T_Name, &ct))
      return false;
    MsExpr *written = parse_mk_name(p, ct.pos, parse_sym(p, ct));
    if (parse_take(p, MS_T_LBracket)) {
      MsTypeRefs types = {0};
      if (!parse_type_args(p, &types))
        return false;
      MsExpr *a = parse_mk(p, ct.pos, MS_E_APPLY);
      a->u.apply.left = written;
      a->u.apply.types = types;
      written = a;
    }
    for (size_t links = 0; parse_take(p, MS_T_Dot);) {
      MsToken name = {0};
      if (!parse_link(p, &links) || !parse_need_token(p, MS_T_Name, &name))
        return false;
      written = parse_mk_member(p, name.pos, written, parse_sym(p, name));
    }
    if (written->kind == MS_E_NAME && ms_span_is_text(ms_names_span(p->names, written->u.sym), "some") &&
        parse_kind(p) == MS_T_LParen && p->speculative == 0) {
      return parse_fail(p, parse_peek(p),
                        ms_span_of_text("there is no some pattern; write the payload name alone, e.g. 'value:' beside 'null:'"));
    }
    if (written->kind == MS_E_NAME && parse_kind(p) != MS_T_LParen) {
      MsSpan n = ms_names_span(p->names, written->u.sym);
      if (!ms_span_is_text(n, "null") && n.len > 0 && ((n.ptr[0] >= 'a' && n.ptr[0] <= 'z') || n.ptr[0] == '_')) {
        MsArmBinding single = {written->u.sym, start.pos, parse_new_id(p)};
        parse_push(p, &single, sizeof single);
        bare = true;
      }
    }
    path = written;
    if (parse_take(p, MS_T_LParen)) {
      for (;;) {
        MsToken tok = parse_peek(p);
        if (!parse_take(p, MS_T_Underscore) && !parse_need(p, MS_T_Name))
          return false;
        MsArmBinding b = {parse_sym(p, tok), tok.pos, parse_new_id(p)};
        parse_push(p, &b, sizeof b);
        if (parse_kind(p) == MS_T_LParen)
          return parse_fail(p, parse_peek(p),
                            ms_span_of_text("patterns cannot be nested; bind the outer payload, then handle it in a "
                                            "separate match or helper function"));
        if (parse_list_stop(p, MS_T_RParen))
          break;
      }
      if (!parse_need(p, MS_T_RParen))
        return false;
    }
  }
  if (parse_kind(p) == MS_T_If)
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("match arms have no guards; bind the case, then test the condition with if/else in "
                                      "the arm body, or use if/else instead of match"));
  if (parse_kind(p) == MS_T_Pipe)
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("patterns cannot be combined with '|'; write one arm per case, and call a helper "
                                      "from each when they share a body"));
  MsArm *a = MS_ARENA_NEW(p->arena, MsArm);
  a->bindings.ptr = parse_finish(p, bindings_start, &a->bindings.len, sizeof(MsArmBinding), _Alignof(MsArmBinding));
  a->id = parse_new_id(p);
  a->pos = start.pos;
  a->path = path;
  a->bare = bare;
  bool outer = p->inline_statement, outer_return = p->inline_return;
  if (!value_arm_inner(p, a))
    return false;
  p->inline_statement = outer;
  p->inline_return = outer_return;
  *out = a;
  return true;
}

MS_NODISCARD static bool match_arms(Parser *p, MsToken header, MsArm ***arms_out, uint32_t *len_out) {
  if (!parse_need(p, MS_T_BlockOpen))
    return false;
  size_t arms_start = parse_mark(p);
  uint32_t narms = 0;
  for (;;) {
    parse_newlines(p);
    if (parse_kind(p) == MS_T_BlockClose) {
      if (narms == 0)
        return parse_fail(p, header,
                          ms_span_of_text("match requires at least one arm; add a case pattern or '_' arm under the header"));
      break;
    }
    MsToken prefix;
    if (parse_legacy_case_prefix(p, &prefix))
      return parse_fail_fix(p, prefix,
                            ms_span_of_text("match arms use bare variant names, e.g. Paid(receipt) => value or Missing => value; "
                                            "remove the legacy 'case' prefix"),
                            ms_span_of_text(""));
    MsArm *arm = NULL;
    if (!match_arm(p, &arm))
      return false;
    parse_push_ptr(p, arm);
    narms++;
  }
  if (!parse_need(p, MS_T_BlockClose))
    return false;
  *arms_out = parse_finish(p, arms_start, len_out, sizeof(void *), _Alignof(void *));
  return true;
}

/* ---- primary, postfix, calls, and lambdas ---- */

static MsExpr *type_value(Parser *p, const MsTypeRef *t) {
  if (t->kind != MS_TYPE_NAMED)
    return NULL;
  MsSpan full = ms_names_span(p->names, t->name);
  size_t i = 0;
  while (i < full.len && full.ptr[i] != '.')
    i++;
  MsExpr *e = parse_mk_name(p, t->pos, ms_names_intern(p->names, ms_span_of(full.ptr, i)));
  size_t lo = 0, hi = p->ntokens;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (p->tokens[mid].pos.offset < t->pos.offset)
      lo = mid + 1;
    else
      hi = mid;
  }
  for (size_t index = 0; i < full.len; index++) {
    size_t j = ++i;
    while (j < full.len && full.ptr[j] != '.')
      j++;
    e = parse_mk_member(p, p->tokens[lo + 2 * (index + 1)].pos, e,
                        ms_names_intern(p->names, ms_span_of(full.ptr + i, j - i)));
    i = j;
  }
  if (t->args.len != 0) {
    MsTypeRefs types = parse_copy_types(p, t->args);
    MsExpr *value = t->args.len == 1 ? type_value(p, t->args.ptr[0]) : NULL;
    MsExpr *a = parse_mk(p, t->pos, MS_E_APPLY);
    a->u.apply.left = e;
    a->u.apply.types = types;
    a->u.apply.value = value;
    e = a;
  }
  return e;
}

/* `Array[T, 3]` in an expression: the number is part of the type, so read the whole bracket as one array type. */
static MS_NODISCARD bool parse_array_apply(Parser *p, MsExpr *left, size_t start, MsExpr **out) {
  if (left->kind != MS_E_NAME || !ms_span_is_text(ms_names_span(p->names, left->u.sym), "Array") || !parse_starts_type(parse_kind(p)))
    return false;
  Checkpoint checkpoint = parse_checkpoint_take(p);
  p->speculative++;
  p->at = start - 1;
  MsTypeRef *array = NULL;
  const bool ok = parse_array_type(p, parse_previous(p), &array) && array->kind == MS_TYPE_ARRAY;
  p->speculative--;
  if (!ok) {
    parse_checkpoint_restore(p, &checkpoint);
    p->at = start;
    return false;
  }
  MsTypeRefs types = {MS_ARENA_NEW_ARRAY(p->arena, MsTypeRef *, 1), 1};
  types.ptr[0] = array;
  MsExpr *a = parse_mk(p, left->pos, MS_E_APPLY);
  a->u.apply.left = left;
  a->u.apply.types = types;
  *out = a;
  return true;
}

static MS_NODISCARD bool parse_bracket(Parser *p, MsExpr *left, MsExpr **out) {
  size_t start = p->at;
  if (parse_array_apply(p, left, start, out))
    return true;
  MsTypeRefs types = {NULL, 0};
  bool have_types = false;
  if (parse_starts_type(parse_kind(p)) && parse_type_bracket(p, start - 1)) {
    Checkpoint checkpoint = parse_checkpoint_take(p);
    p->speculative++;
    have_types = parse_type_args(p, &types);
    p->speculative--;
    parse_checkpoint_restore(p, &checkpoint);
    p->at = start;
    types = (MsTypeRefs){NULL, 0};
    /* The bracket holds types: read them again as written types, so every rule for a type applies here too. */
    if (have_types && !parse_type_args(p, &types))
      return false;
  }
  if (have_types) {
    MsExpr *value = types.len == 1 ? type_value(p, types.ptr[0]) : NULL;
    if (value != NULL)
      types = parse_copy_types(p, types);
    MsExpr *a = parse_mk(p, left->pos, MS_E_APPLY);
    a->u.apply.left = left;
    a->u.apply.types = types;
    a->u.apply.value = value;
    *out = a;
    return true;
  }
  MsExpr *index = NULL;
  if (!parse_expression(p, 0, &index))
    return false;
  if (parse_kind(p) == MS_T_Colon)
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("there is no slice syntax; call slice(start: 0, end: 2) on a List or String"));
  if (!parse_need(p, MS_T_RBracket))
    return false;
  MsExpr *ix = parse_mk(p, left->pos, MS_E_INDEX);
  ix->u.bin.left = left;
  ix->u.bin.right = index;
  *out = ix;
  return true;
}

static bool begins_line_after_block(const Parser *p) {
  return parse_previous(p).kind == MS_T_BlockClose && parse_peek(p).pos.line > parse_previous(p).pos.line;
}

MS_NODISCARD static bool call_arguments(Parser *p, Args *out) {
  Args result = {NULL, 0};
  if (parse_take(p, MS_T_RParen)) {
    *out = result;
    return true;
  }
  size_t m = parse_mark(p);
  for (;;) {
    MsPos pos = parse_peek(p).pos;
    bool has_name = false;
    MsName name = 0;
    if (parse_kind(p) == MS_T_Name && parse_ahead(p, 1).kind == MS_T_Colon) {
      name = parse_sym(p, parse_peek(p));
      has_name = true;
      p->at += 2;
    }
    if (parse_kind(p) == MS_T_Name && parse_ahead(p, 1).kind == MS_T_Assign)
      return parse_fail(p, parse_ahead(p, 1),
                        parse_fmt(p, "argument labels use a colon; write %S: value", parse_text(p, parse_peek(p))));
    if (parse_kind(p) == MS_T_Var) {
      MsToken t = parse_peek(p);
      t.end = parse_ahead(p, 1).pos;
      return parse_fail_fix_range(p, t, t,
                                  ms_span_of_text("a call does not write `var`: the callee's parameter declares "
                                                  "that it changes the argument; write the argument plainly"),
                                  ms_span_of_text(""));
    }
    MsExpr *value = NULL;
    if (!parse_expression(p, 0, &value))
      return false;
    if (value->kind == MS_E_NAME && parse_kind(p) == MS_T_Arrow) {
      MsSpan n = ms_names_span(p->names, value->u.sym);
      return parse_fail(
          p, parse_peek(p),
          parse_fmt(p, "there is no '->' closure; write '%S => %S + 1', or 'fn(%S Int) Int => %S + 1' with explicit types",
                    n, n, n, n));
    }
    parse_push(p, &((MsArg){pos, has_name, name, value}), sizeof(MsArg));
    if (parse_list_stop(p, MS_T_RParen))
      break;
  }
  if (!parse_need(p, MS_T_RParen))
    return false;
  result.ptr = parse_finish(p, m, &result.len, sizeof(MsArg), _Alignof(MsArg));
  *out = result;
  return true;
}

MS_NODISCARD static bool parse_postfix(Parser *p, MsExpr *e, MsExpr **out) {
  size_t links = 0;
  for (;;) {
    MsExpr *l, *ix;
    if (parse_take(p, MS_T_Dot)) {
      if (!parse_link(p, &links))
        return false;
      if (parse_kind(p) == MS_T_Number)
        return parse_fail(p, parse_peek(p),
                          ms_span_of_text("a number has at most one decimal point and member access needs a name; "
                                          "write the number once, e.g. 1.2"));
      MsToken name = {0};
      if (!parse_need_token(p, MS_T_Name, &name))
        return false;
      e = parse_mk_member(p, name.pos, e, parse_sym(p, name));
    } else if (!begins_line_after_block(p) && parse_take(p, MS_T_LBracket)) {
      if (!parse_link(p, &links) || !parse_bracket(p, e, &e))
        return false;
    } else if (!begins_line_after_block(p) && parse_take(p, MS_T_LParen)) {
      Args args = {0};
      MsPos pos = e->pos;
      if (!parse_link(p, &links) || !call_arguments(p, &args))
        return false;
      e = parse_mk_call(p, pos, e, args.ptr, args.len);
    } else if (parse_kind(p) == MS_T_Question && ms_expr_index(e, &l, &ix) && parse_ahead(p, 1).kind != MS_T_Dot) {
      p->at++;
      MsExpr *pr = parse_mk(p, e->pos, MS_E_PROBE);
      pr->u.bin.left = e;
      e = pr;
    } else if (parse_kind(p) == MS_T_Question) {
      p->at++;
      if (parse_kind(p) == MS_T_Question)
        return parse_fail(
            p, parse_peek(p),
            ms_span_of_text(
                "'?\?' is not an operator and '?' cannot repeat: test a nullable with 'if v != null { ... }' or "
                "give it a default with 'v or default', or bind a Result to a name before the next '?'"));
      e = mk_unary(p, e->pos, MS_U_TRY, e);
    } else {
      break;
    }
  }
  *out = e;
  return true;
}

MS_NODISCARD static bool bare_lambda_parameters(Parser *p, MsParams *params, StmtList *destructured) {
  size_t m = parse_mark(p);
  uint32_t count = 0;
  while (parse_kind(p) == MS_T_Name || parse_kind(p) == MS_T_LBracket || parse_kind(p) == MS_T_LBrace ||
         (parse_kind(p) == MS_T_Var && parse_ahead(p, 1).kind == MS_T_Name)) {
    if (parse_kind(p) == MS_T_LBracket || parse_kind(p) == MS_T_LBrace) {
      MsPattern *pat = NULL;
      if (!parse_pattern(p, &pat))
        return false;
      MsName hidden = parse_numbered_name(p, "for item ", count++);
      parse_push_ptr(p, parse_mk_param(p, pat->pos, hidden, NULL, NULL, false, false));
      stmt_list_push(destructured, parse_destructure(p, pat, hidden));
    } else {
      bool moving = parse_take_word(p, "move", (const MsTok[]){MS_T_Name}, 1);
      bool is_mutable = parse_take(p, MS_T_Var);
      MsToken name = parse_next(p);
      parse_push_ptr(p, parse_mk_param(p, name.pos, parse_sym(p, name), NULL, NULL, is_mutable, moving));
      count++;
    }
    if (!parse_take(p, MS_T_Comma))
      break;
  }
  params->ptr = parse_finish(p, m, &params->len, sizeof(void *), _Alignof(void *));
  return true;
}

typedef enum { LAMBDA_FN_PARENS, LAMBDA_FN_BARE, LAMBDA_ARROW } LambdaForm;

MS_NODISCARD static bool lambda_expression(Parser *p, MsToken t, LambdaForm form, MsExpr **out) {
  MsTypeRef *result = NULL;
  MsParams params = {0};
  StmtList destructured = {0};
  bool ok = true;
  if (form == LAMBDA_ARROW) {
    if (parse_take(p, MS_T_LParen)) {
      ok = bare_lambda_parameters(p, &params, &destructured);
      if (ok && parse_kind(p) == MS_T_Name)
        ok = parse_fail(p, parse_peek(p),
                        ms_span_of_text("a closure with parameter types is written with 'fn' and its result type: "
                                        "fn(x Int) Int => x + 1; without 'fn', (x) => ... takes the types its context gives"));
      ok = ok && parse_need(p, MS_T_RParen);
    } else {
      ok = bare_lambda_parameters(p, &params, &destructured);
    }
  } else if (form == LAMBDA_FN_PARENS) {
    ok = parse_parameters(p, true, true, &params);
    if (ok && parse_kind(p) == MS_T_Arrow)
      ok = parse_fail_fix(p, parse_peek(p),
                          ms_span_of_text("result types follow the parameter list without an arrow; remove '->', "
                                          "e.g. fn (x Int) Int => x + 1"),
                          ms_span_of_text(""));
    else if (ok && parse_kind(p) != MS_T_BlockOpen && parse_kind(p) != MS_T_FatArrow)
      ok = parse_typ(p, &result);
  } else {
    ok = bare_lambda_parameters(p, &params, &destructured);
  }
  MsStmts body = {0};
  if (ok && form != LAMBDA_ARROW) {
    bool untyped = result == NULL;
    for (uint32_t i = 0; i < params.len; i++)
      untyped = untyped && params.ptr[i]->ty == NULL;
    if (untyped && parse_kind(p) == MS_T_FatArrow) {
      ok = parse_fail(p, parse_peek(p),
                      ms_span_of_text("a closure without parameter types is written without 'fn': "
                                      "x => x + 1, (a, b) => a + b or () => 1"));
    } else if ((untyped && params.len != 0) || form == LAMBDA_FN_BARE) {
      const bool one_line = parse_kind(p) == MS_T_Colon && parse_ahead(p, 1).kind != MS_T_Newline;
      ok = parse_fail(p, parse_peek(p),
                      ms_span_of_text(one_line ? "a one-line closure is written without 'fn': x => x + 1, (a, b) => "
                                                 "a + b or () => 1"
                                               : "a closure without parameter types is written without 'fn': "
                                                 "x => { ... }, (a, b) => { ... } or () => { ... }"));
    }
  }
  ok = ok && parse_statement_suite(p, true, false, &body);
  if (ok && destructured.len != 0) {
    MsStmt **with_unpacking = MS_ARENA_NEW_ARRAY(p->arena, MsStmt *, body.len + destructured.len);
    __builtin_memcpy(with_unpacking, destructured.ptr, destructured.len * sizeof(MsStmt *));
    __builtin_memcpy(with_unpacking + destructured.len, body.ptr, body.len * sizeof(MsStmt *));
    body.ptr = with_unpacking;
    body.len += (uint32_t)destructured.len;
  }
  stmt_list_free(&destructured);
  if (!ok)
    return false;
  MsExpr *e = parse_mk(p, t.pos, MS_E_LAMBDA);
  e->u.lambda.params = params;
  e->u.lambda.result = result;
  e->u.lambda.body = body;
  *out = e;
  return true;
}

static bool report_expected_expression(Parser *p, MsToken t) {
  MsTok before = p->at > 1 ? (MsTok)p->tokens[p->at - 2].kind : MS_T_Eof;
  MsSpan dt = parse_describe(p, t);
  if (t.kind == MS_T_Test || t.kind == MS_T_Type || t.kind == MS_T_Fixture)
    return parse_fail(p, t,
                      parse_fmt(p,
                                "expected an expression, found %S; '%S' is a reserved word and cannot be used as a "
                                "name: pick another name for the variable, field or parameter",
                                dt, parse_text(p, t)));
  const char *hint = t.kind == MS_T_Else     ? "'else' continues an 'if' block: write it on the line of the closing '}' as '} else {'"
                   : (t.kind == MS_T_Gt && before == MS_T_Lt)   ? "'<>' is not an operator; write '!=' for inequality"
                   : (t.kind == MS_T_Star && before == MS_T_Star) ? "there is no '**' power operator; multiply explicitly or call a function from @std/math/math.ms"
                   : ((t.kind == MS_T_Comma || t.kind == MS_T_RParen) && before == MS_T_Colon) ? "a label before ':' needs a value, e.g. count: 1"
                   : t.kind == MS_T_Comma    ? "remove the extra comma or add the missing value before it"
                                             : "write a value, name, call, or literal here";
  return parse_fail(p, t, parse_fmt(p, "expected an expression, found %S; %s", dt, hint));
}

MS_NODISCARD static bool parse_primary_inner(Parser *p, MsExpr **out) {
  MsToken t = parse_peek(p);
  if ((t.kind == MS_T_Name || (t.kind == MS_T_Var && parse_ahead(p, 1).kind == MS_T_Name)) &&
      parse_ahead(p, t.kind == MS_T_Var ? 2 : 1).kind == MS_T_FatArrow) {
    MsExpr *closure = NULL;
    return lambda_expression(p, t, LAMBDA_ARROW, &closure) && parse_postfix(p, closure, out);
  }
  p->at++;
  MsExpr *e = NULL;
  switch (t.kind) {
  case MS_T_Name:
  case MS_T_SelfKw:
  case MS_T_Fixture: e = parse_mk_name(p, t.pos, parse_sym(p, t)); break;
  case MS_T_Number:
    e = parse_mk(p, t.pos, MS_E_NUMBER);
    e->u.sym = parse_sym(p, t);
    break;
  case MS_T_True:
  case MS_T_False:
    e = parse_mk(p, t.pos, MS_E_BOOL);
    e->u.flag = t.kind == MS_T_True;
    break;
  case MS_T_Void: e = parse_mk(p, t.pos, MS_E_VOID); break;
  case MS_T_String: {
    TextParts parts = {0};
    if (!parse_text_parts_of(p, t, &parts))
      return false;
    e = parse_mk(p, t.pos, MS_E_TEXT);
    e->u.text.ptr = parts.ptr;
    e->u.text.len = parts.len;
    break;
  }
  case MS_T_LParen:
    if (parse_balanced_followed_by(p, p->at - 1, MS_T_FatArrow)) {
      p->at--;
      if (!lambda_expression(p, t, LAMBDA_ARROW, &e))
        return false;
      break;
    }
    if (parse_kind(p) == MS_T_RParen)
      return parse_fail(p, t, ms_span_of_text("'()' is not a value; the Void value is written 'void'"));
    if (!parse_expression(p, 0, &e))
      return false;
    if (parse_kind(p) == MS_T_Comma)
      return parse_fail(p, parse_peek(p),
                        ms_span_of_text("Manuscript has no tuples; declare a type with 'type Pair { ... }' and named fields, "
                                        "or use a List when the items share one type"));
    if (!parse_need(p, MS_T_RParen))
      return false;
    break;
  case MS_T_LBracket: {
    MsExprs items = {NULL, 0};
    if (!parse_take(p, MS_T_RBracket)) {
      size_t m = parse_mark(p);
      for (;;) {
        MsExpr *el = NULL;
        if (!parse_expression(p, 0, &el))
          return false;
        parse_push_ptr(p, el);
        if (parse_list_stop(p, MS_T_RBracket))
          break;
      }
      if (!parse_need(p, MS_T_RBracket))
        return false;
      items.ptr = parse_finish(p, m, &items.len, sizeof(void *), _Alignof(void *));
    }
    e = parse_mk(p, t.pos, MS_E_LIST);
    e->u.list = items;
    break;
  }
  case MS_T_Match: {
    MsExpr *scrutinee = NULL;
    MsArm **arms = NULL;
    uint32_t narms = 0;
    if (!parse_expression(p, 0, &scrutinee) || !match_arms(p, t, &arms, &narms))
      return false;
    e = parse_mk(p, t.pos, MS_E_MATCH);
    e->u.match.scrutinee = scrutinee;
    e->u.match.arms.ptr = arms;
    e->u.match.arms.len = narms;
    break;
  }
  case MS_T_LBrace: {
    uint32_t n = 0;
    MsMapEntry *entries = NULL;
    if (!parse_take(p, MS_T_RBrace)) {
      size_t m = parse_mark(p);
      for (;;) {
        MsExpr *key = NULL, *value = NULL;
        if (!parse_expression(p, 0, &key))
          return false;
        if (parse_kind(p) == MS_T_Comma || parse_kind(p) == MS_T_RBrace)
          return parse_coded(p, MS_CODE_LEXICAL,
                             parse_fail(p, parse_peek(p),
                                        ms_span_of_text("a brace literal is a Map and needs 'key: value' entries; there is no set literal, "
                                                        "so write Set[T]() and call add(value), or [a, b].to_set() from a List")));
        if (!parse_need(p, MS_T_Colon) || !parse_expression(p, 0, &value))
          return false;
        parse_push(p, &((MsMapEntry){key, value}), sizeof(MsMapEntry));
        if (parse_list_stop(p, MS_T_RBrace))
          break;
      }
      if (!parse_need(p, MS_T_RBrace))
        return false;
      entries = parse_finish(p, m, &n, sizeof(MsMapEntry), _Alignof(MsMapEntry));
    }
    e = parse_mk(p, t.pos, MS_E_MAP);
    e->u.map.ptr = entries;
    e->u.map.len = n;
    break;
  }
  case MS_T_Fn:
    if (!lambda_expression(p, t, parse_kind(p) == MS_T_LParen ? LAMBDA_FN_PARENS : LAMBDA_FN_BARE, &e))
      return false;
    break;
  case MS_T_If:
    if (!if_expression(p, t, &e))
      return false;
    break;
  default: return report_expected_expression(p, t);
  }
  return parse_postfix(p, e, out);
}

/* ---- binary/unary operator climbing ---- */

static bool fail_try(Parser *p, MsToken t) {
  p->at++;
  MsToken start = parse_peek(p);
  Checkpoint checkpoint = parse_checkpoint_take(p);
  MsExpr *operand = NULL;
  if (!parse_expression(p, PREFIX_OPERAND, &operand)) {
    parse_checkpoint_restore(p, &checkpoint);
    operand = NULL;
  }
  MsDiag *d = parse_diag(p, t.pos, ms_span_of_text(PARSE_TRY_REMOVED));
  d->has_end = true;
  d->end = t.end;
  MsToken last = parse_previous(p);
  bool chain = operand != NULL &&
               (operand->kind == MS_E_NAME || operand->kind == MS_E_MEMBER || operand->kind == MS_E_CALL ||
                operand->kind == MS_E_INDEX || operand->kind == MS_E_APPLY);
  if (chain && last.end.line > 0 && start.lo < last.hi) {
    d->has_end = d->has_fix = true;
    d->end = d->fix_end = last.end;
    d->fix_pos = t.pos;
    d->replacement = parse_fmt(p, "%S?", ms_span_of(p->source.ptr + start.lo, last.hi - start.lo));
  }
  return false;
}

MS_NODISCARD static bool leading_operand(Parser *p, int min, MsExpr **out) {
  MsToken t = parse_peek(p);
  if (t.kind == MS_T_Not && min > PREFIX_OPERAND)
    return parse_fail(
        p, t,
        ms_span_of_text("not requires grouping at this operator position; wrap it in parentheses, e.g. a == (not b)"));
  if (t.kind == MS_T_Name && parse_text_is(p, t, "try")) {
    MsTok nk = (MsTok)parse_ahead(p, 1).kind;
    if (nk == MS_T_Name || nk == MS_T_Number || nk == MS_T_String || nk == MS_T_Match || nk == MS_T_Newline)
      return fail_try(p, t);
  }
  if (t.kind != MS_T_Not && t.kind != MS_T_Plus && t.kind != MS_T_Minus && t.kind != MS_T_Tilde)
    return parse_primary_inner(p, out);
  p->at++;
  MsUnaryOp op = t.kind == MS_T_Not ? MS_U_NOT : t.kind == MS_T_Plus ? MS_U_PLUS : t.kind == MS_T_Tilde ? MS_U_BITNOT : MS_U_NEG;
  MsExpr *operand = NULL;
  if (!parse_expression(p, t.kind == MS_T_Not ? PREFIX_OPERAND : UNARY_OPERAND, &operand))
    return false;
  *out = mk_unary(p, t.pos, op, operand);
  return true;
}

MS_NODISCARD static bool expression_inner(Parser *p, int min, MsExpr **out) {
  MsExpr *e = NULL;
  if (!leading_operand(p, min, &e))
    return false;
  bool compared = false;
  size_t links = 0;
  for (;;) {
    MsToken op = parse_peek(p);
    if (parse_compound_assignment(p))
      break;
    if (op.kind == MS_T_DotDot) {
      if (min > RANGE_LEVEL)
        break;
      p->at++;
      MsExpr *right = NULL;
      if (!parse_expression(p, RANGE_LEVEL + 1, &right))
        return false;
      if (parse_kind(p) == MS_T_DotDot)
        return parse_fail(p, parse_peek(p),
                          ms_span_of_text("a range cannot chain; write one 'start..end', or use range_by for a step "
                                          "from \"@std/collections/collections.ms\""));
      MsPos pos = e->pos;
      MsExpr *callee = parse_mk_name(p, pos, parse_intern(p, ".."));
      MsArg *args = MS_ARENA_NEW_ARRAY(p->arena, MsArg, 2);
      args[0] = (MsArg){pos, false, 0, e};
      args[1] = (MsArg){right->pos, false, 0, right};
      e = parse_mk_call(p, pos, callee, args, 2);
      continue;
    }
    if (parse_doubled_operator(p, op))
      return false;
    MsBinaryOp bop;
    if (!parse_binary_op((MsTok)op.kind, &bop))
      break;
    int level = ms_binary_precedence(bop);
    if (level < min)
      break;
    if ((op.kind == MS_T_Plus || op.kind == MS_T_Minus) && e->kind == MS_E_NAME &&
        parse_ahead(p, 1).kind == op.kind && parse_ahead(p, 2).kind == MS_T_Newline) {
      const char *o = ms_tok_str((MsTok)op.kind);
      return parse_fail(p, op,
                        parse_fmt(p, "Manuscript has no '%s%s' operator; write '%S %s= 1'", o, o,
                                  ms_names_span(p->names, e->u.sym), o));
    }
    if (level == 4 && compared)
      return parse_fail(
          p, op,
          ms_span_of_text("comparison operators cannot chain; combine two comparisons with 'and', e.g. a < b and b < c"));
    p->at++;
    if (!parse_link(p, &links))
      return false;
    MsExpr *right = NULL;
    if (!parse_expression(p, level + 1, &right))
      return false;
    MsExpr *b = parse_mk(p, op.pos, MS_E_BINARY);
    b->op = (uint8_t)bop;
    b->u.bin.left = e;
    b->u.bin.right = right;
    e = b;
    compared = compared || level == 4;
  }
  *out = e;
  return true;
}

MS_NODISCARD bool parse_expression(Parser *p, int min, MsExpr **out) {
  if (!parse_enter(p))
    return false;
  MsExpr *r = NULL;
  if (!expression_inner(p, min, &r))
    return false;
  p->depth--;
  *out = r;
  return true;
}
