/* Owns expressions, assignment/compound targets, brackets, calls, lambdas, if, and match. */
#include "compiler/syntax/parse_internal.h"

MS_LIST_DEFINE(StmtList, stmt_list, MsStmt *)
typedef struct Args { MsArg *ptr; uint32_t len; } Args;

MS_NODISCARD static bool parse_pattern(Parser *p, MsPattern **out);
static MsStmt *parse_destructure(Parser *p, MsPattern *pat, MsName hidden);
MS_NODISCARD static bool parse_statements(Parser *p, bool allow_value);
MS_NODISCARD static bool parse_statement(Parser *p, bool allow_value, MsStmt **out);

static bool plain_index(const MsExpr *e) {
  if (e->kind == MS_E_NAME || e->kind == MS_E_NUMBER) return true;
  if (e->kind == MS_E_MEMBER) return plain_index(e->u.member.left);
  if (e->kind != MS_E_TEXT) return false;
  for (uint32_t i = 0; i < e->u.text.len; i++) if (e->u.text.ptr[i].expr != NULL) return false;
  return true;
}

bool ms_plain_chain(const MsExpr *e) {
  for (;;) {
    if (e->kind == MS_E_MEMBER) e = e->u.member.left;
    else if (e->kind == MS_E_INDEX && plain_index(e->u.bin.right)) e = e->u.bin.left;
    else if (e->kind == MS_E_APPLY && e->u.apply.value != NULL && e->u.apply.types.len == 1 && plain_index(e->u.apply.value)) e = e->u.apply.left;
    else return e->kind == MS_E_NAME;
  }
}

bool ms_plain_index_target(const MsExpr *left, const MsExpr *index) { return ms_plain_chain(left) && plain_index(index); }

static MsExpr *clone_chain(Parser *p, const MsExpr *e) {
  MsExpr *c = MS_ARENA_NEW(p->arena, MsExpr); *c = *e; c->id = parse_new_id(p);
  if (e->kind == MS_E_MEMBER) c->u.member.left = clone_chain(p, e->u.member.left);
  else if (e->kind == MS_E_INDEX) { c->u.bin.left = clone_chain(p, e->u.bin.left); c->u.bin.right = clone_chain(p, e->u.bin.right); }
  else if (e->kind == MS_E_APPLY) {
    c->u.apply.left = clone_chain(p, e->u.apply.left); c->u.apply.types = parse_copy_types(p, e->u.apply.types);
    c->u.apply.value = e->u.apply.value != NULL ? clone_chain(p, e->u.apply.value) : NULL;
  }
  return c;
}

static MsExpr *parse_index_set(Parser *p, MsPos pos, MsExpr *left, MsExpr *index, MsExpr *value, bool reread) {
  if (reread && (index->kind == MS_E_NAME || index->kind == MS_E_MEMBER)) {
    MsExpr *callee = parse_mk_member(p, index->pos, clone_chain(p, index), parse_intern(p, "clone")), *c = MS_ARENA_NEW(p->arena, MsExpr);
    *c = (MsExpr){.id = parse_new_id(p), .pos = index->pos, .end = index->end, .kind = MS_E_CALL, .u.call.callee = callee};
    index = c;
  }
  MsExpr *member = parse_mk_member(p, pos, left, parse_intern(p, MS_INDEX_SET));
  MsArg *args = MS_ARENA_NEW_ARRAY(p->arena, MsArg, 2);
  args[0] = (MsArg){index->pos, false, 0, index}; args[1] = (MsArg){value->pos, false, 0, value};
  return parse_mk_call(p, pos, member, args, 2);
}

MS_NODISCARD static bool parse_assign_target(Parser *p, MsToken start, MsExpr *e, MsStmt *st) {
  if (e->kind == MS_E_NAME) {
    MsSpan n = ms_names_span(p->names, e->u.sym);
    if (!ms_span_is_text(n, "self") && !ms_span_is_text(n, "fixture")) { st->u.assign.member_target = false; st->u.assign.name = e->u.sym; return true; }
  } else if (e->kind == MS_E_MEMBER) { st->u.assign.member_target = true; st->u.assign.target = e; return true; }
  return parse_fail(p, start, ms_span_of_text("assignment requires a local binding name or type field; the left side of '=' must be a name or a.field; to change a collection element, write xs[index] = value on a List or m[key] = value on a Map"));
}

static bool parse_compound_assignment(const Parser *p) {
  MsBinaryOp op;
  if (!parse_arith_op(parse_kind(p), &op) || p->at + 1 >= p->ntokens) return false;
  MsToken nx = p->tokens[p->at + 1];
  return nx.kind == MS_T_Assign && parse_peek(p).end.offset == nx.pos.offset;
}

MS_NODISCARD static bool compound_rhs(Parser *p, MsToken op, MsExpr *copy, MsBinaryOp *bop_out, MsExpr **value_out) {
  p->at += 2; MsBinaryOp bop; parse_arith_op((MsTok)op.kind, &bop);
  MsExpr *right = NULL; if (!parse_expression(p, 0, &right)) return false;
  MsExpr *e = MS_ARENA_NEW(p->arena, MsExpr);
  *e = (MsExpr){.id = parse_new_id(p), .pos = op.pos, .end = right->end, .kind = MS_E_BINARY, .op = (uint8_t)bop, .u.bin = {copy, right}};
  *bop_out = bop; *value_out = e; return true;
}

MS_NODISCARD static bool parse_compound(Parser *p, MsToken start, MsExpr *e, MsStmt *st) {
  MsToken op = parse_peek(p), equal = parse_ahead(p, 1);
  MsExpr *copy = ms_plain_chain(e) ? clone_chain(p, e) : NULL, *l = NULL, *ix = NULL, *value = NULL; MsBinaryOp bop;
  if (copy != NULL && ms_expr_index(e, &l, &ix)) {
    if (!compound_rhs(p, op, copy, &bop, &value)) return false;
    st->kind = MS_S_CALL; st->u.expr = parse_index_set(p, e->pos, l, ix, value, true); return true;
  }
  if (!parse_assign_target(p, start, e, st)) return false;
  if (copy == NULL) {
    MsDiag *d = parse_diag(p, op.pos, parse_fmt(p, "compound assignment '%s=' needs a name or a.field target whose receiver is names only; bind the receiver to a name first, or write the assignment out", ms_tok_str((MsTok)op.kind)));
    d->has_end = true; d->end = equal.end; return false;
  }
  if (!compound_rhs(p, op, copy, &bop, &value)) return false;
  st->kind = MS_S_ASSIGN; st->u.assign.has_compound = true; st->u.assign.compound = (uint8_t)bop; st->u.assign.value = value;
  return true;
}

static MsExpr *mk_unary(Parser *p, MsPos pos, MsUnaryOp op, MsExpr *operand) {
  MsExpr *e = parse_mk(p, pos, MS_E_UNARY); e->op = (uint8_t)op; e->u.bin.left = operand; return e;
}

MS_NODISCARD static bool if_branch(Parser *p, MsExpr **out) {
  if (!parse_need(p, MS_T_BlockOpen)) return false;
  parse_newlines(p);
  if (!parse_expression(p, 0, out)) return false;
  parse_newlines(p);
  return parse_need(p, MS_T_BlockClose);
}

MS_NODISCARD static bool if_expression(Parser *p, MsToken t, MsExpr **out) {
  MsExpr *cond = NULL, *then = NULL, *els = NULL;
  if (!parse_expression(p, 0, &cond) || !if_branch(p, &then)) return false;
  if (parse_kind(p) != MS_T_Else)
    return parse_fail(p, parse_peek(p), ms_span_of_text("an if expression needs an else branch; write 'if c { a } else { b }', or use an if statement when no value is needed"));
  MsToken else_token = parse_next(p);
  if (parse_kind(p) == MS_T_If) {
    if (!parse_enter(p)) return false;
    const bool ok = if_expression(p, parse_next(p), &els);
    p->depth--;
    if (!ok) return false;
  } else if (!if_branch(p, &els)) return false;
  MsArm **arms = MS_ARENA_NEW_ARRAY(p->arena, MsArm *, 2);
  for (int k = 0; k < 2; k++) {
    MsPos pos = k == 0 ? t.pos : else_token.pos;
    MsExpr *path = parse_mk(p, pos, MS_E_BOOL); path->u.flag = k == 0;
    MsArm *a = MS_ARENA_NEW(p->arena, MsArm);
    *a = (MsArm){.id = parse_new_id(p), .pos = pos, .path = path, .value = k == 0 ? then : els, .from_if = true};
    arms[k] = a;
  }
  MsExpr *m = parse_mk(p, t.pos, MS_E_MATCH);
  m->u.match.scrutinee = cond; m->u.match.arms.ptr = arms; m->u.match.arms.len = 2; *out = m;
  return true;
}

MS_NODISCARD static bool value_arm_inner(Parser *p, MsArm *a) {
  p->inline_return = false;
  if (!parse_need(p, MS_T_FatArrow)) return false;
  if (parse_kind(p) == MS_T_Newline)
    return parse_fail(p, parse_peek(p), ms_span_of_text("'=>' takes one statement or expression on the same line; write a longer arm body in braces, 'pattern => { ... }'"));
  if (parse_kind(p) == MS_T_If) {
    size_t start = p->at; Checkpoint cp = parse_checkpoint_take(p); p->inline_statement = true; MsExpr *value = NULL;
    if (parse_expression(p, 0, &value) && parse_end(p)) { p->inline_statement = false; a->value = value; return true; }
    parse_checkpoint_restore(p, &cp); p->at = start;
  }
  bool indented = parse_take(p, MS_T_BlockOpen);
  if (indented) parse_newlines(p);
  p->inline_statement = !indented;
  size_t m = parse_mark(p);
  for (;;) {
    if (!parse_statements(p, true)) return false;
    if (!indented) break;
    parse_newlines(p);
    if (parse_kind(p) == MS_T_BlockClose || parse_kind(p) == MS_T_Eof) break;
  }
  a->body.ptr = parse_finish(p, m, &a->body.len, sizeof(void *), _Alignof(void *));
  if (a->body.len != 0 && a->body.ptr[a->body.len - 1]->kind == MS_S_CALL) { a->value = a->body.ptr[a->body.len - 1]->u.expr; a->body.len--; }
  for (uint32_t k = 0; k < a->body.len; k++) {
    MsStmt *s = a->body.ptr[k];
    if (s->kind == MS_S_CALL) {
      MsExpr *e = s->u.expr;
      if (e->kind != MS_E_CALL && e->kind != MS_E_MATCH && !(e->kind == MS_E_UNARY && e->op == MS_U_TRY)) {
        parse_diag(p, s->pos, ms_span_of_text("an arm value must be its final expression")); return false;
      }
    }
  }
  if (indented) { parse_newlines(p); return parse_need(p, MS_T_BlockClose); }
  p->inline_statement = false;
  return parse_end(p);
}

MS_NODISCARD static bool match_pat_range_bound(Parser *p, MsExpr **out) {
  if (parse_kind(p) == MS_T_Name) {
    MsToken ct = parse_next(p);
    MsExpr *e = parse_mk_name(p, ct.pos, parse_sym(p, ct));
    for (size_t links = 0; parse_take(p, MS_T_Dot);) {
      MsToken name = {0};
      if (!parse_link(p, &links) || !parse_need_token(p, MS_T_Name, &name)) return false;
      e = parse_mk_member(p, name.pos, e, parse_sym(p, name));
    }
    *out = e;
    return true;
  }
  return parse_expression(p, ms_binary_precedence(MS_B_BITOR) + 1, out);
}

MS_NODISCARD static bool match_arm_pat(Parser *p, MsArmPat *out) {
  MsToken start = parse_peek(p); size_t bindings_start = parse_mark(p); bool bare = false, inclusive = false;
  MsExpr *path = NULL, *range_end = NULL; MsTok lk = parse_kind(p);
  if (lk == MS_T_Number || lk == MS_T_Byte || lk == MS_T_True || lk == MS_T_False || lk == MS_T_String ||
      (lk == MS_T_Minus && parse_ahead(p, 1).kind == MS_T_Number)) {
    if (!parse_expression(p, ms_binary_precedence(MS_B_BITOR) + 1, &path)) return false;
    if (parse_kind(p) == MS_T_DotDot || parse_kind(p) == MS_T_DotDotEq) {
      inclusive = parse_next(p).kind == MS_T_DotDotEq;
      if (!match_pat_range_bound(p, &range_end)) return false;
    }
  } else if (parse_take(p, MS_T_Underscore)) {
    path = parse_mk_name(p, start.pos, parse_intern(p, "_"));
  } else {
    MsToken ct = {0}; if (!parse_need_token(p, MS_T_Name, &ct)) return false;
    MsExpr *written = parse_mk_name(p, ct.pos, parse_sym(p, ct));
    if (parse_take(p, MS_T_LBracket)) {
      MsTypeRefs types = {0}; if (!parse_type_args(p, &types)) return false;
      MsExpr *a = parse_mk(p, ct.pos, MS_E_APPLY); a->u.apply.left = written; a->u.apply.types = types; written = a;
    }
    for (size_t links = 0; parse_take(p, MS_T_Dot);) {
      MsToken name = {0}; if (!parse_link(p, &links) || !parse_need_token(p, MS_T_Name, &name)) return false;
      written = parse_mk_member(p, name.pos, written, parse_sym(p, name));
    }
    if (written->kind == MS_E_NAME && ms_span_is_text(ms_names_span(p->names, written->u.sym), "some") &&
        parse_kind(p) == MS_T_LParen && p->speculative == 0)
      return parse_fail(p, parse_peek(p), ms_span_of_text("there is no some pattern; write the payload name alone, e.g. 'value:' beside 'null:'"));
    if (written->kind == MS_E_NAME && parse_kind(p) != MS_T_LParen) {
      MsSpan n = ms_names_span(p->names, written->u.sym);
      if (!ms_span_is_text(n, "null") && n.len > 0 && ((n.ptr[0] >= 'a' && n.ptr[0] <= 'z') || n.ptr[0] == '_')) {
        parse_push(p, &((MsArmBinding){written->u.sym, start.pos, parse_new_id(p)}), sizeof(MsArmBinding)); bare = true;
      }
    }
    path = written;
    if (parse_take(p, MS_T_LParen)) {
      for (;;) {
        MsToken tok = parse_peek(p);
        if (!parse_take(p, MS_T_Underscore) && !parse_need(p, MS_T_Name)) return false;
        parse_push(p, &((MsArmBinding){parse_sym(p, tok), tok.pos, parse_new_id(p)}), sizeof(MsArmBinding));
        if (parse_kind(p) == MS_T_LParen)
          return parse_fail(p, parse_peek(p), ms_span_of_text("patterns cannot be nested; bind the outer payload, then handle it in a separate match or helper function"));
        if (parse_list_stop(p, MS_T_RParen)) break;
      }
      if (!parse_need(p, MS_T_RParen)) return false;
    } else if (parse_kind(p) == MS_T_DotDot || parse_kind(p) == MS_T_DotDotEq) {
      inclusive = parse_next(p).kind == MS_T_DotDotEq;
      if (!match_pat_range_bound(p, &range_end)) return false;
      bare = false;
      p->scratch->len = bindings_start;
    }
  }
  *out = (MsArmPat){.id = parse_new_id(p), .pos = start.pos, .path = path, .range_end = range_end, .bare = bare, .range_inclusive = inclusive};
  out->bindings.ptr = parse_finish(p, bindings_start, &out->bindings.len, sizeof(MsArmBinding), _Alignof(MsArmBinding));
  return true;
}

MS_NODISCARD static bool match_arm(Parser *p, MsArm **out) {
  MsArmPat first = {0};
  if (!match_arm_pat(p, &first)) return false;
  MsArm *a = MS_ARENA_NEW(p->arena, MsArm);
  a->id = first.id; a->pos = first.pos; a->path = first.path; a->range_end = first.range_end;
  a->bindings = first.bindings; a->bare = first.bare; a->range_inclusive = first.range_inclusive;
  if (parse_kind(p) == MS_T_Pipe) {
    size_t alts_start = parse_mark(p);
    parse_push(p, &first, sizeof(MsArmPat));
    while (parse_take(p, MS_T_Pipe)) {
      parse_newlines(p);
      MsArmPat next = {0};
      if (!match_arm_pat(p, &next)) return false;
      parse_push(p, &next, sizeof(MsArmPat));
    }
    a->alts.ptr = parse_finish(p, alts_start, &a->alts.len, sizeof(MsArmPat), _Alignof(MsArmPat));
  }
  if (parse_kind(p) == MS_T_If)
    return parse_fail(p, parse_peek(p), ms_span_of_text("match arms have no guards; bind the case, then test the condition with if/else in the arm body, or use if/else instead of match"));
  bool outer = p->inline_statement, outer_return = p->inline_return;
  if (!value_arm_inner(p, a)) return false;
  p->inline_statement = outer; p->inline_return = outer_return; *out = a; return true;
}

MS_NODISCARD static bool match_arms(Parser *p, MsToken header, MsArm ***arms_out, uint32_t *len_out) {
  if (!parse_need(p, MS_T_BlockOpen)) return false;
  size_t arms_start = parse_mark(p); uint32_t narms = 0;
  for (;;) {
    parse_newlines(p);
    if (parse_kind(p) == MS_T_BlockClose) {
      if (narms == 0) return parse_fail(p, header, ms_span_of_text("match requires at least one arm; add a case pattern or '_' arm under the header"));
      break;
    }
    MsArm *arm = NULL; if (!match_arm(p, &arm)) return false;
    parse_push_ptr(p, arm); narms++;
  }
  if (!parse_need(p, MS_T_BlockClose)) return false;
  *arms_out = parse_finish(p, arms_start, len_out, sizeof(void *), _Alignof(void *)); return true;
}

static MsExpr *type_value(Parser *p, const MsTypeRef *t) {
  if (t->kind != MS_TYPE_NAMED) return NULL;
  MsSpan full = ms_names_span(p->names, t->name); size_t i = 0, lo = 0, hi = p->ntokens;
  while (i < full.len && full.ptr[i] != '.') i++;
  while (lo < hi) { size_t mid = (lo + hi) / 2; if (p->tokens[mid].pos.offset < t->pos.offset) lo = mid + 1; else hi = mid; }
  MsExpr *e = parse_mk_name(p, t->pos, ms_names_intern(p->names, ms_span_of(full.ptr, i)));
  if (lo < p->ntokens) e->end = p->tokens[lo].end;
  for (size_t idx = 0; i < full.len; idx++) {
    size_t j = ++i; while (j < full.len && full.ptr[j] != '.') j++;
    const size_t tok = lo + 2 * (idx + 1);
    e = parse_mk_member(p, p->tokens[tok].pos, e, ms_names_intern(p->names, ms_span_of(full.ptr + i, j - i)));
    if (tok < p->ntokens) e->end = p->tokens[tok].end;
    i = j;
  }
  if (t->args.len != 0) {
    MsTypeRefs types = parse_copy_types(p, t->args); MsExpr *value = t->args.len == 1 ? type_value(p, t->args.ptr[0]) : NULL;
    MsExpr *a = parse_mk(p, t->pos, MS_E_APPLY); a->u.apply.left = e; a->u.apply.types = types; a->u.apply.value = value; e = a;
  }
  return e;
}

static MS_NODISCARD bool parse_bracket(Parser *p, MsExpr *left, MsExpr **out) {
  size_t start = p->at;
  MsSpan spelled = left->kind == MS_E_NAME ? ms_names_span(p->names, left->u.sym) : (MsSpan){0};
  if (left->kind == MS_E_NAME && (ms_span_is_text(spelled, "Array") || ms_span_is_text(spelled, "Simd")) && parse_starts_type(parse_kind(p))) {
    Checkpoint cp = parse_checkpoint_take(p); p->speculative++; p->at = start - 1;
    MsTypeRef *array = NULL; bool ok = parse_array_type(p, parse_previous(p), &array) && array->kind == MS_TYPE_ARRAY;
    p->speculative--;
    if (ok) {
      MsTypeRefs types = {MS_ARENA_NEW_ARRAY(p->arena, MsTypeRef *, 1), 1}; types.ptr[0] = array;
      MsExpr *a = parse_mk(p, left->pos, MS_E_APPLY); a->u.apply.left = left; a->u.apply.types = types; *out = a; return true;
    }
    parse_checkpoint_restore(p, &cp); p->at = start;
  }
  MsTypeRefs types = {NULL, 0}; bool have_types = false;
  if (parse_starts_type(parse_kind(p)) && parse_type_bracket(p, start - 1)) {
    Checkpoint cp = parse_checkpoint_take(p); p->speculative++; have_types = parse_type_args(p, &types); p->speculative--;
    parse_checkpoint_restore(p, &cp); p->at = start; types = (MsTypeRefs){NULL, 0};
    if (have_types && !parse_type_args(p, &types)) return false;
  }
  if (have_types) {
    MsExpr *value = types.len == 1 ? type_value(p, types.ptr[0]) : NULL;
    if (value != NULL) types = parse_copy_types(p, types);
    MsExpr *a = parse_mk(p, left->pos, MS_E_APPLY); a->u.apply.left = left; a->u.apply.types = types; a->u.apply.value = value; *out = a; return true;
  }
  MsExpr *index = NULL; if (!parse_expression(p, 0, &index)) return false;
  if (parse_kind(p) == MS_T_Colon) return parse_fail(p, parse_peek(p), ms_span_of_text("there is no slice syntax; call slice(start: 0, end: 2) on a List or String"));
  if (!parse_need(p, MS_T_RBracket)) return false;
  MsExpr *ix = parse_mk(p, left->pos, MS_E_INDEX); ix->u.bin.left = left; ix->u.bin.right = index; *out = ix; return true;
}

static bool begins_line_after_block(const Parser *p) { return parse_previous(p).kind == MS_T_BlockClose && parse_peek(p).pos.line > parse_previous(p).pos.line; }

MS_NODISCARD static bool call_arguments(Parser *p, Args *out) {
  *out = (Args){NULL, 0}; if (parse_take(p, MS_T_RParen)) return true;
  size_t m = parse_mark(p);
  for (;;) {
    MsPos pos = parse_peek(p).pos; bool has_name = false; MsName name = 0;
    if (parse_kind(p) == MS_T_Name && parse_ahead(p, 1).kind == MS_T_Colon) { name = parse_sym(p, parse_peek(p)); has_name = true; p->at += 2; }
    if (parse_kind(p) == MS_T_Name && parse_ahead(p, 1).kind == MS_T_Assign)
      return parse_fail(p, parse_ahead(p, 1), parse_fmt(p, "argument labels use a colon; write %S: value", parse_text(p, parse_peek(p))));
    if (parse_kind(p) == MS_T_Var) {
      MsToken t = parse_peek(p); t.end = parse_ahead(p, 1).pos;
      return parse_fail_fix_range(p, t, t, ms_span_of_text("a call does not write `var`: the callee's parameter declares that it changes the argument; write the argument plainly"), ms_span_of_text(""));
    }
    MsExpr *value = NULL; if (!parse_expression(p, 0, &value)) return false;
    if (value->kind == MS_E_NAME && parse_kind(p) == MS_T_Arrow) {
      MsSpan n = ms_names_span(p->names, value->u.sym);
      return parse_fail(p, parse_peek(p), parse_fmt(p, "there is no '->' closure; write '%S => %S + 1', or 'fn(%S Int) Int => %S + 1' with explicit types", n, n, n, n));
    }
    parse_push(p, &((MsArg){pos, has_name, name, value}), sizeof(MsArg));
    if (parse_list_stop(p, MS_T_RParen)) break;
  }
  if (!parse_need(p, MS_T_RParen)) return false;
  out->ptr = parse_finish(p, m, &out->len, sizeof(MsArg), _Alignof(MsArg)); return true;
}

MS_NODISCARD static bool parse_postfix(Parser *p, MsExpr *e, MsExpr **out) {
  for (size_t links = 0;;) {
    MsExpr *l, *ix;
    if (parse_take(p, MS_T_Dot)) {
      if (!parse_link(p, &links)) return false;
      if (parse_kind(p) == MS_T_Number)
        return parse_fail(p, parse_peek(p), ms_span_of_text("a number has at most one decimal point and member access needs a name; write the number once, e.g. 1.2"));
      MsToken name = {0}; if (!parse_need_token(p, MS_T_Name, &name)) return false;
      e = parse_mk_member(p, name.pos, e, parse_sym(p, name));
    } else if (!begins_line_after_block(p) && parse_take(p, MS_T_LBracket)) {
      if (!parse_link(p, &links) || !parse_bracket(p, e, &e)) return false;
    } else if (!begins_line_after_block(p) && parse_take(p, MS_T_LParen)) {
      Args args = {0}; MsPos pos = e->pos;
      if (!parse_link(p, &links) || !call_arguments(p, &args)) return false;
      e = parse_mk_call(p, pos, e, args.ptr, args.len);
    } else if (parse_kind(p) == MS_T_Question && ms_expr_index(e, &l, &ix) && parse_ahead(p, 1).kind != MS_T_Dot) {
      p->at++; MsExpr *pr = parse_mk(p, e->pos, MS_E_PROBE); pr->u.bin.left = e; e = pr;
    } else if (parse_kind(p) == MS_T_Question) {
      p->at++;
      if (parse_kind(p) == MS_T_Question)
        return parse_fail(p, parse_peek(p), ms_span_of_text("'?\?' is not an operator and '?' cannot repeat: test a nullable with 'if v != null { ... }' or give it a default with 'v or default', or bind a Result to a name before the next '?'"));
      e = mk_unary(p, e->pos, MS_U_TRY, e);
    } else break;
  }
  *out = e; return true;
}

MS_NODISCARD static bool bare_lambda_parameters(Parser *p, MsParams *params, StmtList *destructured) {
  size_t m = parse_mark(p); uint32_t count = 0;
  while (parse_kind(p) == MS_T_Name || parse_kind(p) == MS_T_LBracket || parse_kind(p) == MS_T_LBrace ||
         (parse_kind(p) == MS_T_Var && parse_ahead(p, 1).kind == MS_T_Name)) {
    if (parse_kind(p) == MS_T_LBracket || parse_kind(p) == MS_T_LBrace) {
      MsPattern *pat = NULL; if (!parse_pattern(p, &pat)) return false;
      MsName hidden = parse_numbered_name(p, "for item ", count++);
      parse_push_ptr(p, parse_mk_param(p, pat->pos, hidden, NULL, NULL, false, false));
      stmt_list_push(destructured, parse_destructure(p, pat, hidden));
    } else {
      bool moving = parse_take_word(p, "move", (const MsTok[]){MS_T_Name}, 1), is_mutable = parse_take(p, MS_T_Var);
      MsToken name = parse_next(p);
      parse_push_ptr(p, parse_mk_param(p, name.pos, parse_sym(p, name), NULL, NULL, is_mutable, moving)); count++;
    }
    if (!parse_take(p, MS_T_Comma)) break;
  }
  params->ptr = parse_finish(p, m, &params->len, sizeof(void *), _Alignof(void *)); return true;
}

typedef enum { LAMBDA_FN_PARENS, LAMBDA_FN_BARE, LAMBDA_ARROW } LambdaForm;

MS_NODISCARD static bool lambda_expression(Parser *p, MsToken t, LambdaForm form, MsExpr **out) {
  MsTypeRef *result = NULL; MsParams params = {0}; StmtList destructured = {0}; bool ok = true;
  if (form == LAMBDA_ARROW) {
    if (parse_take(p, MS_T_LParen)) {
      ok = bare_lambda_parameters(p, &params, &destructured);
      if (ok && parse_kind(p) == MS_T_Name)
        ok = parse_fail(p, parse_peek(p), ms_span_of_text("a closure with parameter types is written with 'fn' and its result type: fn(x Int) Int => x + 1; without 'fn', (x) => ... takes the types its context gives"));
      ok = ok && parse_need(p, MS_T_RParen);
    } else ok = bare_lambda_parameters(p, &params, &destructured);
  } else if (form == LAMBDA_FN_PARENS) {
    ok = parse_parameters(p, true, true, &params);
    if (ok && parse_kind(p) == MS_T_Arrow)
      ok = parse_fail_fix(p, parse_peek(p), ms_span_of_text("result types follow the parameter list without an arrow; remove '->', e.g. fn (x Int) Int => x + 1"), ms_span_of_text(""));
    else if (ok && parse_kind(p) != MS_T_BlockOpen && parse_kind(p) != MS_T_FatArrow) ok = parse_typ(p, &result);
  } else ok = bare_lambda_parameters(p, &params, &destructured);
  MsStmts body = {0};
  if (ok && form != LAMBDA_ARROW) {
    bool untyped = result == NULL;
    for (uint32_t i = 0; i < params.len; i++) untyped = untyped && params.ptr[i]->ty == NULL;
    if (untyped && parse_kind(p) == MS_T_FatArrow)
      ok = parse_fail(p, parse_peek(p), ms_span_of_text("a closure without parameter types is written without 'fn': x => x + 1, (a, b) => a + b or () => 1"));
    else if ((untyped && params.len != 0) || form == LAMBDA_FN_BARE)
      ok = parse_fail(p, parse_peek(p), ms_span_of_text("a closure without parameter types is written without 'fn': x => { ... }, (a, b) => { ... } or () => { ... }"));
  }
  ok = ok && parse_statement_suite(p, true, false, &body);
  if (ok && destructured.len != 0) {
    MsStmt **wu = MS_ARENA_NEW_ARRAY(p->arena, MsStmt *, body.len + destructured.len);
    __builtin_memcpy(wu, destructured.ptr, destructured.len * sizeof(MsStmt *));
    __builtin_memcpy(wu + destructured.len, body.ptr, body.len * sizeof(MsStmt *));
    body.ptr = wu; body.len += (uint32_t)destructured.len;
  }
  stmt_list_free(&destructured);
  if (!ok) return false;
  MsExpr *e = parse_mk(p, t.pos, MS_E_LAMBDA);
  e->u.lambda.params = params; e->u.lambda.result = result; e->u.lambda.body = body; *out = e; return true;
}

static bool report_expected_expression(Parser *p, MsToken t) {
  MsTok before = p->at > 1 ? (MsTok)p->tokens[p->at - 2].kind : MS_T_Eof; MsSpan dt = parse_describe(p, t);
  if (t.kind == MS_T_Test || t.kind == MS_T_Type || t.kind == MS_T_Fixture)
    return parse_fail(p, t, parse_fmt(p, "expected an expression, found %S; '%S' is a reserved word and cannot be used as a name: pick another name for the variable, field or parameter", dt, parse_text(p, t)));
  const char *hint = t.kind == MS_T_Else ? "'else' continues an 'if' block: write it on the line of the closing '}' as '} else {'"
                   : (t.kind == MS_T_Gt && before == MS_T_Lt) ? "'<>' is not an operator; write '!=' for inequality"
                   : (t.kind == MS_T_Star && before == MS_T_Star) ? "there is no '**' power operator; multiply explicitly or call a function from @std/math/math.ms"
                   : ((t.kind == MS_T_Comma || t.kind == MS_T_RParen) && before == MS_T_Colon) ? "a label before ':' needs a value, e.g. count: 1"
                   : t.kind == MS_T_Comma ? "remove the extra comma or add the missing value before it"
                                          : "write a value, name, call, or literal here";
  return parse_fail(p, t, parse_fmt(p, "expected an expression, found %S; %s", dt, hint));
}

MS_NODISCARD static bool parse_primary_inner(Parser *p, MsExpr **out) {
  MsToken t = parse_peek(p);
  if ((t.kind == MS_T_Name || (t.kind == MS_T_Var && parse_ahead(p, 1).kind == MS_T_Name)) &&
      parse_ahead(p, t.kind == MS_T_Var ? 2 : 1).kind == MS_T_FatArrow) {
    MsExpr *closure = NULL; return lambda_expression(p, t, LAMBDA_ARROW, &closure) && parse_postfix(p, closure, out);
  }
  p->at++; MsExpr *e = NULL;
  switch (t.kind) {
  case MS_T_Name: case MS_T_SelfKw: case MS_T_Fixture: e = parse_mk_name(p, t.pos, parse_sym(p, t)); break;
  case MS_T_Number: case MS_T_Byte: e = parse_mk(p, t.pos, MS_E_NUMBER); e->u.sym = parse_sym(p, t); break;
  case MS_T_True: case MS_T_False: e = parse_mk(p, t.pos, MS_E_BOOL); e->u.flag = t.kind == MS_T_True; break;
  case MS_T_Void: e = parse_mk(p, t.pos, MS_E_VOID); break;
  case MS_T_String: {
    TextParts parts = {0}; if (!parse_text_parts_of(p, t, &parts)) return false;
    e = parse_mk(p, t.pos, MS_E_TEXT); e->u.text.ptr = parts.ptr; e->u.text.len = parts.len; break;
  }
  case MS_T_LParen:
    if (parse_balanced_followed_by(p, p->at - 1, MS_T_FatArrow)) { p->at--; if (!lambda_expression(p, t, LAMBDA_ARROW, &e)) return false; break; }
    if (parse_kind(p) == MS_T_RParen) return parse_fail(p, t, ms_span_of_text("'()' is not a value; the Void value is written 'void'"));
    if (!parse_expression(p, 0, &e)) return false;
    if (parse_kind(p) == MS_T_Comma)
      return parse_fail(p, parse_peek(p), ms_span_of_text("Manuscript has no tuples; declare a type with 'type Pair { ... }' and named fields, or use a List when the items share one type"));
    if (!parse_need(p, MS_T_RParen)) return false;
    break;
  case MS_T_LBracket: {
    MsExprs items = {NULL, 0};
    if (!parse_take(p, MS_T_RBracket)) {
      size_t m = parse_mark(p);
      for (;;) {
        MsExpr *el = NULL; if (!parse_expression(p, 0, &el)) return false;
        parse_push_ptr(p, el); if (parse_list_stop(p, MS_T_RBracket)) break;
      }
      if (!parse_need(p, MS_T_RBracket)) return false;
      items.ptr = parse_finish(p, m, &items.len, sizeof(void *), _Alignof(void *));
    }
    e = parse_mk(p, t.pos, MS_E_LIST); e->u.list = items; break;
  }
  case MS_T_Match: {
    MsExpr *scrutinee = NULL; MsArm **arms = NULL; uint32_t narms = 0;
    if (!parse_expression(p, 0, &scrutinee) || !match_arms(p, t, &arms, &narms)) return false;
    e = parse_mk(p, t.pos, MS_E_MATCH); e->u.match.scrutinee = scrutinee; e->u.match.arms.ptr = arms; e->u.match.arms.len = narms; break;
  }
  case MS_T_LBrace: {
    uint32_t n = 0; MsMapEntry *entries = NULL;
    if (!parse_take(p, MS_T_RBrace)) {
      size_t m = parse_mark(p);
      for (;;) {
        MsExpr *key = NULL, *value = NULL; if (!parse_expression(p, 0, &key)) return false;
        if (parse_kind(p) == MS_T_Comma || parse_kind(p) == MS_T_RBrace)
          return parse_fail_code(p, parse_peek(p), MS_CODE(1001, 0), ms_span_of_text("a brace literal is a Map and needs 'key: value' entries; there is no set literal, so write Set[T]() and call add(value), or [a, b].to_set() from a List"));
        if (!parse_need(p, MS_T_Colon) || !parse_expression(p, 0, &value)) return false;
        parse_push(p, &((MsMapEntry){key, value}), sizeof(MsMapEntry));
        if (parse_list_stop(p, MS_T_RBrace)) break;
      }
      if (!parse_need(p, MS_T_RBrace)) return false;
      entries = parse_finish(p, m, &n, sizeof(MsMapEntry), _Alignof(MsMapEntry));
    }
    e = parse_mk(p, t.pos, MS_E_MAP); e->u.map.ptr = entries; e->u.map.len = n; break;
  }
  case MS_T_Fn: if (!lambda_expression(p, t, parse_kind(p) == MS_T_LParen ? LAMBDA_FN_PARENS : LAMBDA_FN_BARE, &e)) return false; break;
  case MS_T_If: if (!if_expression(p, t, &e)) return false; break;
  default: return report_expected_expression(p, t);
  }
  return parse_postfix(p, e, out);
}

MS_NODISCARD static bool leading_operand(Parser *p, int min, MsExpr **out) {
  MsToken t = parse_peek(p);
  if (t.kind == MS_T_Not && min > PREFIX_OPERAND)
    return parse_fail(p, t, ms_span_of_text("not requires grouping at this operator position; wrap it in parentheses, e.g. a == (not b)"));
  if (t.kind != MS_T_Not && t.kind != MS_T_Plus && t.kind != MS_T_Minus && t.kind != MS_T_Tilde) return parse_primary_inner(p, out);
  p->at++;
  MsUnaryOp op = t.kind == MS_T_Not ? MS_U_NOT : t.kind == MS_T_Plus ? MS_U_PLUS : t.kind == MS_T_Tilde ? MS_U_BITNOT : MS_U_NEG;
  MsExpr *operand = NULL;
  if (!parse_expression(p, t.kind == MS_T_Not ? PREFIX_OPERAND : UNARY_OPERAND, &operand)) return false;
  *out = mk_unary(p, t.pos, op, operand); return true;
}

MS_NODISCARD static bool expression_inner(Parser *p, int min, MsExpr **out) {
  MsExpr *e = NULL; if (!leading_operand(p, min, &e)) return false;
  bool compared = false;
  for (size_t links = 0;;) {
    MsToken op = parse_peek(p);
    if (parse_compound_assignment(p)) break;
    if (op.kind == MS_T_DotDotEq) {
      if (min > RANGE_LEVEL) break;
      return parse_fail(p, op, ms_span_of_text("inclusive ranges '..=' are supported in match patterns; for loops and range values use half-open 'start..end'"));
    }
    if (op.kind == MS_T_DotDot) {
      if (min > RANGE_LEVEL) break;
      p->at++; MsExpr *right = NULL; if (!parse_expression(p, RANGE_LEVEL + 1, &right)) return false;
      if (parse_kind(p) == MS_T_DotDot)
        return parse_fail(p, parse_peek(p), ms_span_of_text("a range cannot chain; write one 'start..end', or use range_by for a step from \"@std/collections/collections.ms\""));
      MsPos pos = e->pos; MsArg *args = MS_ARENA_NEW_ARRAY(p->arena, MsArg, 2);
      args[0] = (MsArg){pos, false, 0, e}; args[1] = (MsArg){right->pos, false, 0, right};
      e = parse_mk_call(p, pos, parse_mk_name(p, pos, parse_intern(p, "..")), args, 2); continue;
    }
    if (parse_doubled_operator(p, op)) return false;
    MsBinaryOp bop; if (!parse_binary_op((MsTok)op.kind, &bop)) break;
    int level = ms_binary_precedence(bop); if (level < min) break;
    if ((op.kind == MS_T_Plus || op.kind == MS_T_Minus) && e->kind == MS_E_NAME &&
        parse_ahead(p, 1).kind == op.kind && parse_ahead(p, 2).kind == MS_T_Newline) {
      const char *o = ms_tok_str((MsTok)op.kind);
      return parse_fail(p, op, parse_fmt(p, "Manuscript has no '%s%s' operator; write '%S %s= 1'", o, o, ms_names_span(p->names, e->u.sym), o));
    }
    if (level == 4 && compared)
      return parse_fail(p, op, ms_span_of_text("comparison operators cannot chain; combine two comparisons with 'and', e.g. a < b and b < c"));
    p->at++; MsExpr *right = NULL;
    if (!parse_link(p, &links) || !parse_expression(p, level + 1, &right)) return false;
    MsExpr *b = parse_mk(p, op.pos, MS_E_BINARY); b->op = (uint8_t)bop; b->u.bin.left = e; b->u.bin.right = right;
    e = b; compared = compared || level == 4;
  }
  *out = e; return true;
}

MS_NODISCARD bool parse_expression(Parser *p, int min, MsExpr **out) {
  if (!parse_enter(p)) return false;
  MsExpr *r = NULL; if (!expression_inner(p, min, &r)) return false;
  p->depth--; *out = r; return true;
}

/* ---- statement parsing (formerly parse_stmt.c) ---- */

static MsPattern *new_pattern(Parser *p, MsPos pos, MsPatternKind k) {
  MsPattern *pt = MS_ARENA_NEW(p->arena, MsPattern);
  *pt = (MsPattern){.id = parse_new_id(p), .pos = pos, .kind = (uint8_t)k};
  return pt;
}

MS_NODISCARD static bool pattern_inner(Parser *p, MsPattern **out) {
  const MsToken t = parse_peek(p);
  if (t.kind == MS_T_Void) return parse_fail(p, t, ms_span_of_text("void is a reserved value keyword, not a binding name; choose another name such as code_unit, and use void for the Void value"));
  if (parse_take(p, MS_T_Name) || parse_take(p, MS_T_Underscore)) {
    MsPattern *pt = new_pattern(p, t.pos, MS_P_NAME);
    pt->u.name = t.kind == MS_T_Underscore ? parse_intern(p, "_") : parse_sym(p, t);
    *out = pt; return true;
  }
  if (parse_take(p, MS_T_LBracket)) {
    MsPatterns elements = {NULL, 0};
    if (!parse_take(p, MS_T_RBracket)) {
      const size_t m = parse_mark(p);
      for (;;) { MsPattern *el = NULL; if (!parse_pattern(p, &el)) return false; parse_push_ptr(p, el); if (parse_list_stop(p, MS_T_RBracket)) break; }
      if (!parse_need(p, MS_T_RBracket)) return false;
      elements.ptr = parse_finish(p, m, &elements.len, sizeof(void *), _Alignof(void *));
    }
    MsPattern *pt = new_pattern(p, t.pos, MS_P_LIST); pt->u.list = elements; *out = pt; return true;
  }
  if (parse_take(p, MS_T_LBrace)) {
    const size_t m = parse_mark(p);
    for (;;) {
      MsToken name = {0}; MsPattern *child;
      if (!parse_need_token(p, MS_T_Name, &name)) return false;
      if (parse_take(p, MS_T_Colon)) { if (!parse_pattern(p, &child)) return false; }
      else { child = new_pattern(p, name.pos, MS_P_NAME); child->u.name = parse_sym(p, name); }
      parse_push(p, &((MsPatternField){name.pos, parse_sym(p, name), child}), sizeof(MsPatternField));
      if (parse_list_stop(p, MS_T_RBrace)) break;
    }
    if (!parse_need(p, MS_T_RBrace)) return false;
    MsPattern *pt = new_pattern(p, t.pos, MS_P_TYPE);
    pt->u.fields.ptr = parse_finish(p, m, &pt->u.fields.len, sizeof(MsPatternField), _Alignof(MsPatternField));
    *out = pt; return true;
  }
  return parse_fail(p, t, parse_fmt(p, "expected a binding name, list pattern, or type pattern, found %S; write a name, [a, b], or {x, y}", parse_describe(p, t)));
}

MS_NODISCARD static bool parse_pattern(Parser *p, MsPattern **out) {
  if (!parse_enter(p)) return false;
  MsPattern *r = NULL;
  if (!pattern_inner(p, &r)) return false;
  p->depth--; *out = r; return true;
}

static MsStmt *parse_finish_stmt(Parser *p, const MsStmt *st) {
  MsStmt *s = MS_ARENA_NEW(p->arena, MsStmt); *s = *st; s->id = parse_new_id(p); return s;
}
static MsStmt *parse_destructure(Parser *p, MsPattern *pat, MsName hidden) {
  return parse_finish_stmt(p, &((MsStmt){.pos = pat->pos, .kind = MS_S_BIND, .u.bind = {.pattern = pat, .value = parse_mk_name(p, pat->pos, hidden)}}));
}

static bool typed_binding_ahead(const Parser *p) {
  const MsToken s2 = parse_ahead(p, 1); const MsTok k = (MsTok)s2.kind;
  if (k != MS_T_Name && k != MS_T_Fn && !(k == MS_T_LParen && s2.lo != parse_peek(p).hi)) return false;
  size_t depth = 0;
  for (size_t i = p->at + 1; i < p->ntokens; i++) {
    switch (p->tokens[i].kind) {
    case MS_T_LParen: case MS_T_LBracket: case MS_T_LBrace: depth++; break;
    case MS_T_RParen: case MS_T_RBracket: case MS_T_RBrace: if (depth == 0) return false; depth--; break;
    case MS_T_ColonAssign: case MS_T_Assign: return depth == 0;
    case MS_T_Newline: case MS_T_Eof: case MS_T_Colon: if (depth == 0) return false; break;
    default: break;
    }
  }
  return false;
}

bool parse_binding_ahead(const Parser *p) {
  switch (parse_kind(p)) {
  case MS_T_Name: case MS_T_Underscore: return parse_ahead(p, 1).kind == MS_T_ColonAssign || parse_ahead(p, 1).kind == MS_T_Colon || typed_binding_ahead(p);
  case MS_T_LBracket: case MS_T_LBrace: return parse_balanced_followed_by(p, p->at, MS_T_ColonAssign);
  default: return false;
  }
}

MS_NODISCARD static bool parse_binding(Parser *p, bool is_mutable, const MsPos *group, MsPos pos, MsStmt **out) {
  MsPattern *pat = NULL; MsTypeRef *ty = NULL; MsExpr *value = NULL;
  if (!parse_pattern(p, &pat)) return false;
  const bool named = pat->kind == MS_P_NAME;
  if (is_mutable) {
    if (named && parse_kind(p) != MS_T_ColonAssign && parse_kind(p) != MS_T_Assign && !parse_name_type(p, parse_previous(p), &ty)) return false;
    if (parse_kind(p) == MS_T_ColonAssign)
      return parse_fail_fix(p, parse_peek(p), ms_span_of_text("'var' binds with '=': write 'var x = value'; ':=' declares an immutable binding"), ms_span_of_text("="));
    if (!parse_need(p, MS_T_Assign)) return false;
  } else {
    if (named && parse_kind(p) != MS_T_ColonAssign && !parse_name_type(p, parse_previous(p), &ty)) return false;
    if (!parse_need_immutable_bind(p)) return false;
  }
  if (!parse_expression(p, 0, &value)) return false;
  MsStmt st = {.pos = pos, .kind = MS_S_BIND, .u.bind = {.is_mutable = is_mutable, .pattern = pat, .ty = ty, .value = value}};
  if (group != NULL) { st.u.bind.has_group = true; st.u.bind.group = *group; }
  *out = parse_finish_stmt(p, &st);
  return true;
}

MS_NODISCARD static bool binding_group(Parser *p, MsToken keyword, MsStmts *out) {
  uint32_t indent = keyword.pos.column;
  for (long i = (long)p->at - 2; i >= 0 && p->tokens[i].pos.line == keyword.pos.line && p->tokens[i].kind != MS_T_Newline; i--) indent = p->tokens[i].pos.column;
  const char *kw = ms_tok_str((MsTok)keyword.kind);
  if (p->inline_statement) return parse_fail(p, parse_peek(p), parse_fmt(p, "a binding group needs its own lines; put '%s (' on a line of its own with one binding per indented line, or write single '%s name = value' bindings", kw, kw));
  if (!parse_need(p, MS_T_LParen)) return false;
  if (parse_kind(p) != MS_T_Newline) return parse_fail(p, parse_peek(p), parse_fmt(p, "a binding group starts its entries on the next line; write '%s (' then one 'name = value' per indented line, or destructure with '%s [a, b] = value' or '%s {x, y} = value'", kw, kw, kw));
  parse_next(p);
  const size_t m = parse_mark(p); uint32_t count = 0;
  for (;;) {
    parse_newlines(p); const MsToken t = parse_peek(p);
    if (t.kind == MS_T_RParen) {
      if (t.pos.column != indent) return parse_fail(p, t, parse_fmt(p, "the closing ')' of a binding group aligns with its '%s' line, at column %u", kw, indent));
      break;
    }
    if (t.kind == MS_T_Eof) { if (!parse_need(p, MS_T_RParen)) return false; }
    else if (t.pos.column != indent + 4) return parse_fail_code(p, t, MS_CODE(1002, 0), parse_fmt(p, "binding group entries are indented four spaces past the '%s' line, to column %u", kw, indent + 4));
    MsStmt *entry = NULL;
    if (!parse_binding(p, true, &keyword.pos, parse_peek(p).pos, &entry)) return false;
    parse_push_ptr(p, entry);
    if (parse_kind(p) == MS_T_Comma) return parse_fail(p, parse_peek(p), parse_fmt(p, "a binding group holds one 'name = value' per line, not a comma list; to destructure write '%s [a, b] = value' or '%s {x, y} = value'", kw, kw));
    if (parse_previous(p).kind != MS_T_BlockClose && !parse_need(p, MS_T_Newline)) return false;
    count++;
  }
  if (count == 0) return parse_fail(p, parse_peek(p), ms_span_of_text("a binding group cannot be empty; add 'name = value' lines or remove the group"));
  if (!parse_need(p, MS_T_RParen) || !parse_end(p)) return false;
  out->ptr = parse_finish(p, m, &out->len, sizeof(void *), _Alignof(void *));
  return true;
}

MS_NODISCARD static bool parse_statements(Parser *p, bool allow_value) {
  MsStmt *s = NULL;
  if (!parse_statement(p, allow_value, &s)) return false;
  parse_push_ptr(p, s);
  for (uint32_t i = 0; i < p->nqueued; i++) parse_push_ptr(p, p->queued[i]);
  p->queued = NULL; p->nqueued = 0;
  return true;
}

/* ---- foreign statement hints and statements ---- */

static bool report_foreign_keyword(Parser *p, MsToken t, MsSpan n) {
  static const char FAILURES_ADVICE[] = "'%S' is not a keyword; failures are values; return error(...) from a fn returning T!, propagate a Result with 'call()?', or handle it with 'if value := result { ... }' and an else branch";
  static const struct { const char *words[3], *advice, *fix; bool quotes; } fk[] = {
      {{"assert"}, "there is no 'assert': in a test block write 'expect_equal(actual, expected)?' or 'expect_true(condition)?', imported from \"@std/test/test.ms\"", NULL, false},
      {{"pass"}, "'pass' is not a keyword; write 'void' for an empty block or match arm", "void", false},
      {{"const", "val", "final"}, "'%S' is not a keyword; write 'name := ...' for a binding that is not reassigned, or 'var name = ...' when it changes", NULL, true},
      {{"throw", "raise", "catch"}, FAILURES_ADVICE, NULL, true},
      {{"elseif"}, "'elseif' is not a keyword; write 'else if <condition> { ... }' for a further branch", NULL, false},
      {{"elif"}, "there is no 'elif': write 'else if <condition> { ... }' for a further branch", NULL, false},
      {{"def"}, "there is no 'def': declare a function with 'fn name(a Int) Int { ... }'", NULL, false},
      {{"switch"}, "'switch' is not a keyword; write 'match value { ... }' with one arm per case of your own type, or 'if x == a { ... }' with 'else if' for plain values", NULL, false},
      {{"except", "finally"}, FAILURES_ADVICE, NULL, true},
      {{"loop"}, "'loop' is not a keyword; write 'while true { ... }' and leave it with 'break'", NULL, false},
      {{"foreach"}, "'foreach' is not a keyword; write 'for item in items { ... }'", NULL, false},
      {{"class"}, "'class' is not a keyword inside a fn; declare a type with 'type Name { ... }' at module level", NULL, false},
      {{"del"}, "'del' is not a keyword; remove from a collection with its methods, such as xs.remove(i) or m.remove(key)", NULL, false},
      {{"global", "nonlocal"}, "'%S' is not a keyword; a fn sees module constants directly, and mutable state lives in a 'var' or a field passed explicitly", NULL, true},
      {{"yield"}, "'yield' is not a keyword; there are no generators, so build a list and return it", NULL, false},
      {{"async", "await"}, "'%S' is not a keyword; call the function directly, or start concurrent work with promise(() => ...) from \"@std/concurrency/promise.ms\"", NULL, true},
      {{"go"}, "'go' is not a keyword; start concurrent work with promise(() => ...) from \"@std/concurrency/promise.ms\": result := promise(() => work()), then result.wait()", NULL, false},
  };
  for (size_t i = 0; i < MS_COUNT_OF(fk); i++) {
    for (size_t j = 0; j < 3 && fk[i].words[j] != NULL; j++) {
      if (ms_span_is_text(n, fk[i].words[j])) {
        const MsSpan advice = fk[i].quotes ? parse_fmt(p, fk[i].advice, n) : ms_span_of_text(fk[i].advice);
        return !(fk[i].fix != NULL ? parse_fail_fix(p, t, advice, ms_span_of_text(fk[i].fix)) : parse_fail(p, t, advice));
      }
    }
  }
  return false;
}

MS_NODISCARD static bool expression_statement(Parser *p, MsToken t, bool allow_value, MsStmt *st) {
  MsExpr *e = NULL;
  if (!parse_expression(p, 0, &e)) return false;
  if (parse_compound_assignment(p)) { if (!parse_compound(p, t, e, st)) return false; }
  else if (parse_take(p, MS_T_Assign)) {
    MsExpr *left = NULL, *index = NULL, *value = NULL;
    if (ms_expr_index(e, &left, &index)) {
      if (!parse_expression(p, 0, &value)) return false;
      st->kind = MS_S_CALL; st->u.expr = parse_index_set(p, e->pos, left, index, value, false);
    } else {
      if (!parse_assign_target(p, t, e, st) || !parse_expression(p, 0, &value)) return false;
      st->kind = MS_S_ASSIGN; st->u.assign.value = value;
    }
  } else {
    const bool try_call = e->kind == MS_E_UNARY && e->op == MS_U_TRY && e->u.bin.left->kind == MS_E_CALL;
    const bool is_call = e->kind == MS_E_CALL || e->kind == MS_E_MATCH || e->kind == MS_E_VOID;
    if (!p->inline_return && !is_call && !try_call && !allow_value) {
      if (e->kind == MS_E_NAME && report_foreign_keyword(p, t, ms_names_span(p->names, e->u.sym))) return false;
      if (parse_kind(p) == MS_T_Comma)
        return parse_fail(p, t, ms_span_of_text("a statement cannot start with a comma-separated list of names: write one binding per line ('a := f()'), or destructure one value with '[a, b] := value'"));
      return parse_fail(p, t, ms_span_of_text("only a call, a call followed by '?', or match can be a standalone expression statement; use 'name := ...' to keep the value, 'return' to return it, or call a function"));
    }
    st->kind = p->inline_return ? MS_S_RETURN : MS_S_CALL; st->u.expr = e;
  }
  return parse_end(p);
}

MS_NODISCARD static bool if_statement(Parser *p, MsToken t, MsStmt *st, MsStmt **out) {
  p->at++; MsPattern *bind = NULL; bool is_mutable = false;
  const bool names_binding = (parse_kind(p) == MS_T_Name || parse_kind(p) == MS_T_Underscore) && parse_ahead(p, 1).kind == MS_T_ColonAssign;
  if (parse_kind(p) == MS_T_Var || names_binding) {
    is_mutable = parse_take(p, MS_T_Var); MsPattern *pat = NULL;
    if (!parse_pattern(p, &pat)) return false;
    if (pat->kind != MS_P_NAME) return parse_fail(p, t, ms_span_of_text("an if binding takes one name; write 'if value := result { ... }' and destructure the value inside the branch"));
    if (parse_kind(p) == MS_T_LParen) return parse_fail(p, t, ms_span_of_text("an if binding unwraps a Result into one name; it does not match alternative cases. Write 'match value { ... }' with a 'Case(x) => ...' arm, or 'if value := result { ... }'"));
    bind = pat; if (!parse_need(p, is_mutable ? MS_T_Assign : MS_T_ColonAssign)) return false;
  }
  MsExpr *cond = NULL; MsStmts body = {0}, else_body = {NULL, 0};
  if (!parse_expression(p, 0, &cond) || !parse_suite(p, &body)) return false;
  parse_newlines(p);
  if (parse_take(p, MS_T_Else)) {
    if (parse_kind(p) == MS_T_If) {
      if (!parse_enter(p)) return false;
      else_body.ptr = MS_ARENA_NEW_ARRAY(p->arena, MsStmt *, 1);
      const bool ok = parse_statement(p, false, &else_body.ptr[0]);
      p->depth--;
      if (!ok) return false;
      else_body.len = 1;
    } else if (!parse_suite(p, &else_body)) return false;
  }
  st->kind = MS_S_IF; st->u.branch.binding = bind; st->u.branch.is_mutable = is_mutable; st->u.branch.cond = cond; st->u.branch.body = body; st->u.branch.else_body = else_body;
  *out = parse_finish_stmt(p, st); return true;
}

MS_NODISCARD static bool for_statement(Parser *p, MsStmt *st, MsStmt **out) {
  p->at++;
  if (parse_kind(p) == MS_T_LParen) return parse_fail(p, parse_peek(p), ms_span_of_text("for does not take parentheses or a counter clause; write 'for item in items { ... }' to visit a List, or 'for i in 0..n { ... }' to count"));
  if (parse_kind(p) == MS_T_Var) return parse_fail(p, parse_peek(p), ms_span_of_text("a loop element is read-only, so 'for' takes no 'var'; to change the elements, loop over their positions: 'for i in 0..items.length() { items[i].update() }'"));
  MsName name = 0; MsPattern *pat = NULL;
  if (parse_kind(p) == MS_T_LBracket || parse_kind(p) == MS_T_LBrace) { name = parse_intern(p, "for item"); if (!parse_pattern(p, &pat)) return false; }
  else { MsToken nt = {0}; if (!parse_need_token(p, MS_T_Name, &nt)) return false; name = parse_sym(p, nt); st->u.each.name_pos = nt.pos; }
  if (parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "of")) return parse_fail(p, parse_peek(p), ms_span_of_text("for uses 'in', not 'of'; write 'for item in items { ... }'"));
  if (parse_kind(p) == MS_T_Comma) return parse_fail(p, parse_peek(p), ms_span_of_text("for binds one name or one pattern; to read positions, loop over the entries, e.g. 'for entry in items.entries() { ... }' and use entry.index and entry.value (a Map's entries() give entry.key and entry.value), or destructure each element with 'for [a, b] in pairs { ... }'"));
  MsExpr *iter = NULL; MsStmts body = {0};
  if (!parse_need(p, MS_T_In) || !parse_expression(p, 0, &iter) || !parse_suite(p, &body)) return false;
  if (pat != NULL) {
    MsStmt **wb = MS_ARENA_NEW_ARRAY(p->arena, MsStmt *, body.len + 1);
    wb[0] = parse_destructure(p, pat, name); __builtin_memcpy(wb + 1, body.ptr, body.len * sizeof(MsStmt *));
    body.ptr = wb; body.len++;
  }
  st->kind = MS_S_FOR; st->u.each.name = name; st->u.each.iter = iter; st->u.each.body = body;
  *out = parse_finish_stmt(p, st); return true;
}

MS_NODISCARD static bool parse_statement(Parser *p, bool allow_value, MsStmt **out) {
  const MsToken t = parse_peek(p); MsStmt st = {.pos = t.pos}; *out = NULL;
  if ((t.kind == MS_T_Name || t.kind == MS_T_Underscore || t.kind == MS_T_LBracket || t.kind == MS_T_LBrace) && parse_binding_ahead(p)) {
    MsStmt *s = NULL;
    if (!parse_binding(p, false, NULL, t.pos, &s) || !parse_end(p)) return false;
    *out = s; return true;
  }
  switch (t.kind) {
  case MS_T_Void: {
    const MsTok k = (MsTok)parse_ahead(p, 1).kind;
    if (k != MS_T_Newline && k != MS_T_BlockOpen && k != MS_T_BlockClose && k != MS_T_Eof && k != MS_T_Comma && k != MS_T_RParen && k != MS_T_RBracket && k != MS_T_RBrace) {
      p->at++; MsExpr *value = NULL;
      if (!parse_expression(p, 0, &value) || !parse_end(p)) return false;
      MsStmt *s = MS_ARENA_NEW(p->arena, MsStmt); s->id = parse_new_id(p);
      MsPattern *pt = new_pattern(p, t.pos, MS_P_NAME); pt->u.name = parse_intern(p, "_");
      s->pos = t.pos; s->kind = MS_S_BIND; s->u.bind.pattern = pt; s->u.bind.value = value;
      *out = s; return true;
    }
    break;
  }
  case MS_T_Var: {
    p->at++;
    if (parse_kind(p) == MS_T_LParen) {
      MsStmts entries = {0};
      if (!binding_group(p, t, &entries)) return false;
      p->nqueued = entries.len - 1; p->queued = entries.ptr + 1; *out = entries.ptr[0]; return true;
    }
    MsStmt *s = NULL;
    if (!parse_binding(p, true, NULL, t.pos, &s) || !parse_end(p)) return false;
    *out = s; return true;
  }
  case MS_T_Fn:
    if (parse_ahead(p, 1).kind == MS_T_Name && (parse_ahead(p, 2).kind == MS_T_LParen || parse_ahead(p, 2).kind == MS_T_LBracket)) {
      p->at++; MsToken name = {0};
      if (!parse_need_token(p, MS_T_Name, &name)) return false;
      if (parse_kind(p) == MS_T_LBracket) return parse_fail(p, parse_peek(p), ms_span_of_text("a local fn cannot take type parameters; declare a generic function at module level"));
      MsParams params = {0}; MsTypeRef *result = NULL; MsStmts body = {0};
      if (!parse_parameters(p, true, false, &params) || !parse_result_type(p, &result) || !parse_statement_suite(p, true, false, &body)) return false;
      const uint32_t pid = parse_new_id(p);
      MsExpr *value = parse_mk(p, t.pos, MS_E_LAMBDA);
      value->u.lambda.params = params; value->u.lambda.result = result; value->u.lambda.body = body;
      MsPattern *pt = MS_ARENA_NEW(p->arena, MsPattern);
      *pt = (MsPattern){.id = pid, .pos = name.pos, .kind = MS_P_NAME, .u.name = parse_sym(p, name)};
      st.kind = MS_S_BIND; st.u.bind.pattern = pt; st.u.bind.value = value;
      *out = parse_finish_stmt(p, &st); return true;
    }
    break;
  case MS_T_Return: {
    p->at++; MsExpr *value = NULL; const MsTok k = parse_kind(p);
    const bool closes_inline = p->inline_statement && (k == MS_T_Comma || k == MS_T_RParen || k == MS_T_RBracket || k == MS_T_RBrace);
    if (k != MS_T_Newline && k != MS_T_BlockClose && !closes_inline && !parse_expression(p, 0, &value)) return false;
    if (!parse_end(p)) return false;
    st.kind = MS_S_RETURN; st.u.expr = value; *out = parse_finish_stmt(p, &st); return true;
  }
  case MS_T_Break: case MS_T_Continue:
    p->at++; if (!parse_end(p)) return false;
    st.kind = t.kind == MS_T_Break ? MS_S_BREAK : MS_S_CONTINUE; *out = parse_finish_stmt(p, &st); return true;
  case MS_T_If: return if_statement(p, t, &st, out);
  case MS_T_While: {
    p->at++; MsExpr *cond = NULL; MsStmts body = {0};
    if (!parse_expression(p, 0, &cond)) return false;
    if (parse_kind(p) == MS_T_ColonAssign) return parse_fail(p, parse_peek(p), ms_span_of_text("while takes a condition, not a binding; to loop while a value is present write 'while true { ... }', test it inside with 'if value != null { ... }' (or 'if name := result { ... }'), and leave with 'else { break }'"));
    if (!parse_suite(p, &body)) return false;
    st.kind = MS_S_WHILE; st.u.loop.cond = cond; st.u.loop.body = body; *out = parse_finish_stmt(p, &st); return true;
  }
  case MS_T_For: return for_statement(p, &st, out);
  default: break;
  }
  if (!expression_statement(p, t, allow_value, &st)) return false;
  *out = parse_finish_stmt(p, &st); return true;
}

static bool last_in_suite(const Parser *p) {
  size_t n = 0;
  while (parse_ahead(p, n).kind != MS_T_Newline && parse_ahead(p, n).kind != MS_T_Eof && parse_ahead(p, n).kind != MS_T_BlockClose) n++;
  while (parse_ahead(p, n).kind == MS_T_Newline) n++;
  return parse_ahead(p, n).kind == MS_T_BlockClose || parse_ahead(p, n).kind == MS_T_Eof;
}

MS_NODISCARD static bool statement_suite_inner(Parser *p, bool is_expression, bool fn_body, bool outer, MsStmts *out) {
  const bool bench_body = p->bench_suite; p->bench_suite = false;
  const bool arrow = (is_expression || fn_body) && parse_take(p, MS_T_FatArrow);
  if (arrow && (parse_kind(p) == MS_T_Newline || parse_kind(p) == MS_T_Ellipsis))
    return parse_fail(p, parse_peek(p), ms_span_of_text("'=>' takes one expression on the same line; write a longer body inside braces"));
  if (arrow && parse_kind(p) != MS_T_BlockOpen) {
    if (parse_kind(p) == MS_T_If) {
      const size_t start = p->at; const MsPos at_pos = parse_peek(p).pos; const Checkpoint cp = parse_checkpoint_take(p);
      MsExpr *value = NULL;
      if (parse_expression(p, 0, &value) && (is_expression || parse_end(p))) {
        MsStmts res = {MS_ARENA_NEW_ARRAY(p->arena, MsStmt *, 1), 1};
        res.ptr[0] = parse_finish_stmt(p, &((MsStmt){.pos = at_pos, .kind = MS_S_RETURN, .u.expr = value}));
        *out = res; return true;
      }
      parse_checkpoint_restore(p, &cp); p->at = start;
    }
    if (parse_kind(p) == MS_T_While || parse_kind(p) == MS_T_For) {
      const MsToken t = parse_peek(p);
      return parse_fail(p, t, parse_fmt(p, "'=>' takes one expression; put '%s' in a block", ms_tok_str((MsTok)t.kind)));
    }
    p->inline_statement = p->inline_return = true;
    MsStmts body = {MS_ARENA_NEW_ARRAY(p->arena, MsStmt *, 1), 1};
    if (!parse_statement(p, false, &body.ptr[0])) return false;
    p->inline_statement = outer;
    if (!is_expression && !parse_end(p)) return false;
    *out = body; return true;
  }
  if (!parse_need(p, MS_T_BlockOpen)) return false;
  parse_newlines(p);
  if (parse_kind(p) == MS_T_Ellipsis && fn_body) {
    p->at++; p->ellipsis_body = true; parse_newlines(p);
    if (!parse_need(p, MS_T_BlockClose)) return false;
    *out = (MsStmts){NULL, 0}; return true;
  }
  p->inline_statement = p->inline_return = false;
  const size_t m = parse_mark(p);
  for (;;) {
    parse_newlines(p);
    if (parse_kind(p) == MS_T_BlockClose || parse_kind(p) == MS_T_Eof) break;
    if (!parse_statements(p, bench_body && last_in_suite(p))) return false;
  }
  if (!parse_need(p, MS_T_BlockClose)) return false;
  MsStmts body; body.ptr = parse_finish(p, m, &body.len, sizeof(void *), _Alignof(void *));
  if (body.len == 0) return parse_fail(p, parse_previous(p), ms_span_of_text("a block cannot be empty; add at least one statement, or write '...' inside the braces for a runtime-bound declaration"));
  *out = body; return true;
}

MS_NODISCARD bool parse_statement_suite(Parser *p, bool is_expression, bool fn_body, MsStmts *out) {
  const MsToken open = parse_peek(p);
  const MsBodyRange before = {.start = open.pos.offset, .line = open.pos.line - 1, .first_id = p->next_id, .arrow = open.kind == MS_T_FatArrow};
  if (fn_body) {
    p->has_skipped = false;
    if (p->lazy_at < p->nlazy && p->lazy[p->lazy_at].start == before.start) {
      const MsBodyRange range = p->lazy[p->lazy_at++]; p->at++;
      while (parse_kind(p) != MS_T_BlockClose && parse_kind(p) != MS_T_Eof) p->at++;
      if (!parse_need(p, MS_T_BlockClose) || (range.arrow && !parse_end(p))) return false;
      p->next_id = range.end_id; p->skipped = range; p->has_skipped = true; *out = (MsStmts){0}; return true;
    }
  }
  if (!parse_enter(p)) return false;
  const bool outer = p->inline_statement, outer_return = p->inline_return;
  MsStmts r = {0};
  if (!statement_suite_inner(p, is_expression, fn_body, outer, &r)) return false;
  p->inline_statement = outer; p->inline_return = outer_return; p->depth--; *out = r;
  if (fn_body && p->log != NULL && r.len > 0) {
    size_t at = p->at; while (at > 0 && p->tokens[at - 1].hi == p->tokens[at - 1].lo) at--;
    MsBodyRange range = before; range.end = at == 0 ? 0 : p->tokens[at - 1].end.offset; range.end_id = p->next_id;
    body_list_push(p->log, range);
  }
  return true;
}
