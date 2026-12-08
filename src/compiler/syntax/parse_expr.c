/* Owns expressions, assignment/compound/index-set helpers, ranges, if expressions, and match. */
#include "compiler/syntax/parse_internal.h"

const char PARSE_TRY_REMOVED[] = "'try' was replaced by a postfix '?': write f(x)? instead of try f(x)";

/* ---- plain index targets, cloning, and compound assignment ---- */

static bool plain_index(const MsExpr *e) {
  switch (e->kind) {
  case MS_E_NAME:
  case MS_E_NUMBER: return true;
  case MS_E_MEMBER: return plain_index(e->u.member.left);
  case MS_E_TEXT:
    for (uint32_t i = 0; i < e->u.text.len; i++) {
      if (e->u.text.ptr[i].expr != NULL) {
        return false;
      }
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

static MsExpr *parse_clone_chain(Parser *p, const MsExpr *e) {
  MsExpr *c = MS_ARENA_NEW(p->arena, MsExpr);
  *c = *e;
  c->id = parse_new_id(p);
  if (e->kind == MS_E_MEMBER) {
    c->u.member.left = parse_clone_chain(p, e->u.member.left);
  } else if (e->kind == MS_E_INDEX) {
    c->u.bin.left = parse_clone_chain(p, e->u.bin.left);
    c->u.bin.right = parse_clone_chain(p, e->u.bin.right);
  } else if (e->kind == MS_E_APPLY) {
    c->u.apply.left = parse_clone_chain(p, e->u.apply.left);
    c->u.apply.types = parse_copy_types(p, e->u.apply.types);
    c->u.apply.value = e->u.apply.value != NULL ? parse_clone_chain(p, e->u.apply.value) : NULL;
  }
  return c;
}

MsExpr *parse_index_set(Parser *p, MsPos pos, MsExpr *left, MsExpr *index, MsExpr *value, bool reread) {
  if (reread && (index->kind == MS_E_NAME || index->kind == MS_E_MEMBER)) {
    MsExpr *receiver = parse_clone_chain(p, index);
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
  MsExpr *copy = plain_chain(e) ? parse_clone_chain(p, e) : NULL;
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

/* ---- expressions ---- */

MsExpr *parse_mk_unary(Parser *p, MsPos pos, MsUnaryOp op, MsExpr *operand) {
  MsExpr *e = parse_mk(p, pos, MS_E_UNARY);
  e->op = (uint8_t)op;
  e->u.bin.left = operand;
  return e;
}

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
  if (t.kind == MS_T_Not && min > PREFIX_OPERAND) {
    return parse_fail(
        p, t,
        ms_span_of_text("not requires grouping at this operator position; wrap it in parentheses, e.g. a == (not b)"));
  }
  if (t.kind == MS_T_Name && parse_text_is(p, t, "try")) {
    MsTok nk = (MsTok)parse_ahead(p, 1).kind;
    if (nk == MS_T_Name || nk == MS_T_Number || nk == MS_T_String || nk == MS_T_Match || nk == MS_T_Newline) {
      return fail_try(p, t);
    }
  }
  if (t.kind != MS_T_Not && t.kind != MS_T_Plus && t.kind != MS_T_Minus && t.kind != MS_T_Tilde) {
    return parse_primary(p, out);
  }
  p->at++;
  MsUnaryOp op = t.kind == MS_T_Not ? MS_U_NOT : t.kind == MS_T_Plus ? MS_U_PLUS : t.kind == MS_T_Tilde ? MS_U_BITNOT : MS_U_NEG;
  MsExpr *operand = NULL;
  if (!parse_expression(p, t.kind == MS_T_Not ? PREFIX_OPERAND : UNARY_OPERAND, &operand))
    return false;
  *out = parse_mk_unary(p, t.pos, op, operand);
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
      if (parse_kind(p) == MS_T_DotDot) {
        return parse_fail(p, parse_peek(p),
                          ms_span_of_text("a range cannot chain; write one 'start..end', or use range_by for a step "
                                          "from \"@std/collections/collections.ms\""));
      }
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
    if (level == 4 && compared) {
      return parse_fail(
          p, op,
          ms_span_of_text("comparison operators cannot chain; combine two comparisons with 'and', e.g. a < b and b < c"));
    }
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

MS_NODISCARD bool parse_if_expression(Parser *p, MsToken t, MsExpr **out) {
  MsExpr *cond = NULL, *then = NULL, *els = NULL;
  if (!parse_expression(p, 0, &cond) || !if_branch(p, &then))
    return false;
  if (parse_kind(p) != MS_T_Else) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("an if expression needs an else branch; write 'if c { a } else { b }', or use "
                                      "an if statement when no value is needed"));
  }
  MsToken else_token = parse_peek(p);
  p->at++;
  if (parse_kind(p) == MS_T_If) {
    MsToken nested = parse_peek(p);
    p->at++;
    if (!parse_if_expression(p, nested, &els))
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
  if (parse_kind(p) == MS_T_Colon && parse_ahead(p, 1).kind != MS_T_Newline) {
    return parse_fail_fix(p, parse_peek(p),
                          ms_span_of_text("a one-line match arm is written 'pattern => value'; a longer arm body goes "
                                          "in braces, 'pattern => { ... }'"),
                          ms_span_of_text(" =>"));
  }
  if (!parse_need(p, MS_T_FatArrow))
    return false;
  if (parse_kind(p) == MS_T_Newline) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("'=>' takes one statement or expression on the same line; write a longer arm "
                                      "body in braces, 'pattern => { ... }'"));
  }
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
        if (parse_kind(p) == MS_T_LParen) {
          return parse_fail(p, parse_peek(p),
                            ms_span_of_text("patterns cannot be nested; bind the outer payload, then handle it in a "
                                            "separate match or helper function"));
        }
        if (parse_list_stop(p, MS_T_RParen))
          break;
      }
      if (!parse_need(p, MS_T_RParen))
        return false;
    }
  }
  if (parse_kind(p) == MS_T_If) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("match arms have no guards; bind the case, then test the condition with if/else in "
                                      "the arm body, or use if/else instead of match"));
  }
  if (parse_kind(p) == MS_T_Pipe) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("patterns cannot be combined with '|'; write one arm per case, and call a helper "
                                      "from each when they share a body"));
  }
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

MS_NODISCARD bool parse_match_arms(Parser *p, MsToken header, MsExpr *m) {
  if (!parse_need(p, MS_T_BlockOpen))
    return false;
  size_t arms_start = parse_mark(p);
  uint32_t narms = 0;
  for (;;) {
    parse_newlines(p);
    if (parse_kind(p) == MS_T_BlockClose) {
      if (narms == 0) {
        return parse_fail(p, header,
                          ms_span_of_text("match requires at least one arm; add a case pattern or '_' arm under the header"));
      }
      break;
    }
    MsToken prefix;
    if (parse_legacy_case_prefix(p, &prefix)) {
      return parse_fail_fix(p, prefix,
                            ms_span_of_text("match arms use bare variant names, e.g. Paid(receipt) => value or Missing => value; "
                                            "remove the legacy 'case' prefix"),
                            ms_span_of_text(""));
    }
    MsArm *arm = NULL;
    if (!match_arm(p, &arm))
      return false;
    parse_push_ptr(p, arm);
    narms++;
  }
  if (!parse_need(p, MS_T_BlockClose))
    return false;
  uint32_t n = 0;
  MsArm **arms = parse_finish(p, arms_start, &n, sizeof(void *), _Alignof(void *));
  m->u.match.arms.ptr = arms;
  m->u.match.arms.len = n;
  return true;
}
