/* Owns primary expressions: brackets, postfix, calls, literals, text interpolation, lambdas, and groups. */
#include "base/search.h"
#include "compiler/syntax/parse_internal.h"

MS_LIST_DEFINE(StmtList, stmt_list, MsStmt *)

/* ---- brackets ---- */

static MsExpr *type_value(Parser *p, const MsTypeRef *t) {
  if (t->kind != MS_TYPE_NAMED) {
    return NULL;
  }
  MsSpan full = ms_names_span(p->names, t->name);
  size_t i = 0;
  while (i < full.len && full.ptr[i] != '.') {
    i++;
  }
  MsExpr *e = parse_mk_name(p, t->pos, ms_names_intern(p->names, ms_span_of(full.ptr, i)));
  size_t lo = 0, hi = p->ntokens;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (p->tokens[mid].pos.offset < t->pos.offset) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  for (size_t index = 0; i < full.len; index++) {
    size_t j = ++i;
    while (j < full.len && full.ptr[j] != '.') {
      j++;
    }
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

static MS_NODISCARD bool parse_bracket(Parser *p, MsExpr *left, MsExpr **out) {
  size_t start = p->at;
  MsTypeRefs types = {NULL, 0};
  bool have_types = false;
  if (parse_starts_type(parse_kind(p)) && parse_type_bracket(p, start - 1)) {
    Checkpoint checkpoint = parse_checkpoint_take(p);
    p->speculative++;
    have_types = parse_type_args(p, &types);
    p->speculative--;
    if (!have_types) {
      parse_checkpoint_restore(p, &checkpoint);
      p->at = start;
      types = (MsTypeRefs){NULL, 0};
    }
  }
  if (have_types) {
    MsExpr *value = types.len == 1 ? type_value(p, types.ptr[0]) : NULL;
    if (value != NULL) {
      types = parse_copy_types(p, types);
    }
    MsExpr *a = parse_mk(p, left->pos, MS_E_APPLY);
    a->u.apply.left = left;
    a->u.apply.types = types;
    a->u.apply.value = value;
    *out = a;
    return true;
  }
  MsExpr *index = NULL;
  if (!parse_expression(p, 0, &index)) {
    return false;
  }
  if (parse_kind(p) == MS_T_Colon) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("there is no slice syntax; call slice(start: 0, end: 2) on a List or String"));
  }
  if (!parse_need(p, MS_T_RBracket)) {
    return false;
  }
  MsExpr *ix = parse_mk(p, left->pos, MS_E_INDEX);
  ix->u.bin.left = left;
  ix->u.bin.right = index;
  *out = ix;
  return true;
}

/* ---- primary, postfix, calls ---- */

static bool begins_line_after_block(const Parser *p) {
  return parse_previous(p).kind == MS_T_BlockClose && parse_peek(p).pos.line > parse_previous(p).pos.line;
}

MS_NODISCARD bool parse_postfix(Parser *p, MsExpr *e, MsExpr **out) {
  size_t links = 0;
  for (;;) {
    MsExpr *l, *ix;
    if (parse_take(p, MS_T_Dot)) {
      if (!parse_link(p, &links)) {
        return false;
      }
      if (parse_kind(p) == MS_T_Number) {
        return parse_fail(p, parse_peek(p),
                          ms_span_of_text("a number has at most one decimal point and member access needs a name; "
                                          "write the number once, e.g. 1.2"));
      }
      MsToken name = {0};
      if (!parse_need_token(p, MS_T_Name, &name)) {
        return false;
      }
      e = parse_mk_member(p, name.pos, e, parse_sym(p, name));
    } else if (!begins_line_after_block(p) && parse_take(p, MS_T_LBracket)) {
      if (!parse_link(p, &links) || !parse_bracket(p, e, &e)) {
        return false;
      }
    } else if (!begins_line_after_block(p) && parse_take(p, MS_T_LParen)) {
      Args args = {0};
      MsPos pos = e->pos;
      if (!parse_link(p, &links) || !parse_call_arguments(p, &args)) {
        return false;
      }
      e = parse_mk_call(p, pos, e, args.ptr, args.len);
    } else if (parse_kind(p) == MS_T_Question && ms_expr_index(e, &l, &ix) &&
               parse_ahead(p, 1).kind != MS_T_Dot) {
      p->at++;
      MsExpr *pr = parse_mk(p, e->pos, MS_E_PROBE);
      pr->u.bin.left = e;
      e = pr;
    } else if (parse_kind(p) == MS_T_Question) {
      p->at++;
      if (parse_kind(p) == MS_T_Question) {
        return parse_fail(
            p, parse_peek(p),
            ms_span_of_text(
                "'?\?' is not an operator and '?' cannot repeat: test a nullable with 'if v != null { ... }' or "
                "give it a default with 'v or default', or bind a Result to a name before the next '?'"));
      }
      e = parse_mk_unary(p, e->pos, MS_U_TRY, e);
    } else {
      break;
    }
  }
  *out = e;
  return true;
}

MS_NODISCARD bool parse_call_arguments(Parser *p, Args *out) {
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
    if (parse_kind(p) == MS_T_Name && parse_ahead(p, 1).kind == MS_T_Assign) {
      return parse_fail(p, parse_ahead(p, 1),
                        parse_fmt(p, "argument labels use a colon; write %S: value", parse_text(p, parse_peek(p))));
    }
    if (parse_kind(p) == MS_T_Var) {
      MsToken t = parse_peek(p);
      t.end = parse_ahead(p, 1).pos;
      return parse_fail_fix_range(p, t, t,
                                  ms_span_of_text("a call does not write `var`: the callee's parameter declares "
                                                  "that it changes the argument; write the argument plainly"),
                                  ms_span_of_text(""));
    }
    MsExpr *value = NULL;
    if (!parse_expression(p, 0, &value)) {
      return false;
    }
    if (value->kind == MS_E_NAME && parse_kind(p) == MS_T_Arrow) {
      MsSpan n = ms_names_span(p->names, value->u.sym);
      return parse_fail(
          p, parse_peek(p),
          parse_fmt(p, "there is no '->' closure; write '%S => %S + 1', or 'fn(%S Int) Int => %S + 1' with explicit types",
                    n, n, n, n));
    }
    parse_push(p, &((MsArg){pos, has_name, name, value}), sizeof(MsArg));
    if (parse_list_stop(p, MS_T_RParen)) {
      break;
    }
  }
  if (!parse_need(p, MS_T_RParen)) {
    return false;
  }
  result.ptr = parse_finish(p, m, &result.len, sizeof(MsArg), _Alignof(MsArg));
  *out = result;
  return true;
}

/* ---- lambdas and primary literals ---- */

MS_NODISCARD static bool bare_lambda_parameters(Parser *p, MsParams *params, StmtList *destructured) {
  size_t m = parse_mark(p);
  uint32_t count = 0;
  while (parse_kind(p) == MS_T_Name || parse_kind(p) == MS_T_LBracket || parse_kind(p) == MS_T_LBrace ||
         (parse_kind(p) == MS_T_Var && parse_ahead(p, 1).kind == MS_T_Name)) {
    if (parse_kind(p) == MS_T_LBracket || parse_kind(p) == MS_T_LBrace) {
      MsPattern *pat = NULL;
      if (!parse_pattern(p, &pat)) {
        return false;
      }
      MsName hidden = parse_numbered_name(p, "for item ", count++);
      parse_push_ptr(p, parse_mk_param(p, pat->pos, hidden, NULL, NULL, false, false));
      stmt_list_push(destructured, parse_destructure(p, pat, hidden));
    } else {
      bool moving = parse_take_move(p, (const MsTok[]){MS_T_Name}, 1);
      bool is_mutable = parse_take(p, MS_T_Var);
      MsToken name = parse_next(p);
      parse_push_ptr(p, parse_mk_param(p, name.pos, parse_sym(p, name), NULL, NULL, is_mutable, moving));
      count++;
    }
    if (!parse_take(p, MS_T_Comma)) {
      break;
    }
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
      if (ok && parse_kind(p) == MS_T_Name) {
        ok = parse_fail(p, parse_peek(p),
                        ms_span_of_text("a closure with parameter types is written with 'fn' and its result type: "
                                        "fn(x Int) Int => x + 1; without 'fn', (x) => ... takes the types its context gives"));
      }
      ok = ok && parse_need(p, MS_T_RParen);
    } else {
      ok = bare_lambda_parameters(p, &params, &destructured);
    }
  } else if (form == LAMBDA_FN_PARENS) {
    ok = parse_parameters(p, true, true, &params);
    if (ok && parse_kind(p) == MS_T_Arrow) {
      ok = parse_fail_fix(p, parse_peek(p),
                          ms_span_of_text("result types follow the parameter list without an arrow; remove '->', "
                                          "e.g. fn (x Int) Int => x + 1"),
                          ms_span_of_text(""));
    } else if (ok && parse_kind(p) != MS_T_BlockOpen && parse_kind(p) != MS_T_FatArrow) {
      ok = parse_typ(p, &result);
    }
  } else {
    ok = bare_lambda_parameters(p, &params, &destructured);
  }
  MsStmts body = {0};
  if (ok && form != LAMBDA_ARROW) {
    bool untyped = result == NULL;
    for (uint32_t i = 0; i < params.len; i++) {
      untyped = untyped && params.ptr[i]->ty == NULL;
    }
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
  if (!ok) {
    return false;
  }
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
  if (t.kind == MS_T_Test || t.kind == MS_T_Type || t.kind == MS_T_Fixture) {
    return parse_fail(p, t,
                      parse_fmt(p,
                                "expected an expression, found %S; '%S' is a reserved word and cannot be used as a "
                                "name: pick another name for the variable, field or parameter",
                                dt, parse_text(p, t)));
  }
  const char *hint = t.kind == MS_T_Else     ? "'else' continues an 'if' block: write it on the line of the closing '}' as '} else {'"
                   : (t.kind == MS_T_Gt && before == MS_T_Lt)   ? "'<>' is not an operator; write '!=' for inequality"
                   : (t.kind == MS_T_Star && before == MS_T_Star) ? "there is no '**' power operator; multiply explicitly or call a function from @std/math/math.ms"
                   : ((t.kind == MS_T_Comma || t.kind == MS_T_RParen) && before == MS_T_Colon) ? "a label before ':' needs a value, e.g. count: 1"
                   : t.kind == MS_T_Comma    ? "remove the extra comma or add the missing value before it"
                                             : "write a value, name, call, or literal here";
  return parse_fail(p, t, parse_fmt(p, "expected an expression, found %S; %s", dt, hint));
}

MS_NODISCARD bool parse_primary(Parser *p, MsExpr **out) {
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
    if (parse_kind(p) == MS_T_RParen) {
      return parse_fail(p, t, ms_span_of_text("'()' is not a value; the Void value is written 'void'"));
    }
    if (!parse_expression(p, 0, &e)) {
      return false;
    }
    if (parse_kind(p) == MS_T_Comma) {
      return parse_fail(p, parse_peek(p),
                        ms_span_of_text("Manuscript has no tuples; declare a type with 'type Pair { ... }' and named fields, "
                                        "or use a List when the items share one type"));
    }
    if (!parse_need(p, MS_T_RParen)) {
      return false;
    }
    break;
  case MS_T_LBracket: {
    MsExprs items = {NULL, 0};
    if (!parse_take(p, MS_T_RBracket)) {
      size_t m = parse_mark(p);
      for (;;) {
        if (!parse_push_expression(p, 0))
          return false;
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
    if (!parse_expression(p, 0, &scrutinee))
      return false;
    MsExpr *arms_holder = MS_ARENA_NEW(p->arena, MsExpr);
    if (!parse_match_arms(p, t, arms_holder))
      return false;
    e = parse_mk(p, t.pos, MS_E_MATCH);
    e->u.match.scrutinee = scrutinee;
    e->u.match.arms = arms_holder->u.match.arms;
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
        if (parse_kind(p) == MS_T_Comma || parse_kind(p) == MS_T_RBrace) {
          return parse_fail(p, parse_peek(p),
                            ms_span_of_text("a brace literal is a Map and needs 'key: value' entries; there is no set literal, "
                                            "so write Set[T]() and call add(value), or [a, b].to_set() from a List"));
        }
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
    if (!parse_if_expression(p, t, &e))
      return false;
    break;
  default: return report_expected_expression(p, t);
  }
  return parse_postfix(p, e, out);
}

/* ---- text literals and nested interpolation ---- */

static MsPos text_pos(MsPos pos, MsSpan full, size_t index, const MsBounds *bounds) {
  size_t last = (size_t)-1;
  uint32_t nl = 0;
  for (size_t i = 0; i < index; i++) {
    if (full.ptr[i] == '\n') {
      last = i;
      nl++;
    }
  }
  uint32_t offset = (uint32_t)(pos.offset + index);
  MsPos position = last == (size_t)-1 ? (MsPos){offset, pos.line, (uint32_t)(pos.column + index)}
                                      : (MsPos){offset, pos.line + nl, (uint32_t)(index - last)};
  return ms_bounds_restore_offset(bounds, pos, position);
}

static void multiline_body(MsSpan body, MsSpan *content, size_t *indent, size_t *first) {
  size_t last = 0;
  for (size_t i = body.len; i > 0; i--) {
    if (body.ptr[i - 1] == '\n') {
      last = i - 1;
      break;
    }
  }
  *indent = body.len - last - 1;
  size_t f = last < 1 ? last : 1;
  *content = ms_span_of(body.ptr + f, last - f);
  *first = f;
}

static MsSpan parse_dedent(Parser *p, MsSpan content, size_t indent) {
  size_t bm = p->bytes->len;
  bool line_begin = true;
  for (size_t i = 0; i < content.len;) {
    if (line_begin) {
      for (size_t blanks = 0; blanks < indent && i < content.len && ms_ascii_is_blank(content.ptr[i]); blanks++) {
        i++;
      }
      line_begin = false;
      continue;
    }
    uint8_t c = content.ptr[i++];
    parse_bytes_byte(p, c);
    line_begin = c == '\n';
  }
  return parse_bytes_take(p, bm);
}

typedef struct TextCursor {
  const uint8_t *raw;
  size_t at, stop, indent, bytes;
  bool line_start;
} TextCursor;

static void flush_literal(Parser *p, size_t literal_start) {
  if (p->bytes->len == literal_start) {
    return;
  }
  MsTextPart part = {parse_bytes_take(p, literal_start), NULL};
  parse_push(p, &part, sizeof part);
}

static void append_escape(Parser *p, TextCursor *c) {
  uint8_t escape = c->raw[c->at++];
  if (escape == 'n' || escape == 'r' || escape == 't') {
    parse_bytes_byte(p, escape == 'n' ? '\n' : escape == 'r' ? '\r' : '\t');
    return;
  }
  if (escape != 'u') {
    parse_bytes_byte(p, escape);
    return;
  }
  size_t digits = ++c->at;
  while (c->raw[c->at] != '}') {
    c->at++;
  }
  uint32_t scalar = 0;
  for (size_t k = digits; k < c->at; k++) {
    uint32_t d = 0;
    if (ms_hex_digit_value(c->raw[k], &d)) {
      scalar = scalar * 16 + d;
    }
  }
  uint8_t encoded[4];
  parse_bytes_append(p, ms_span_of(encoded, ms_utf8_encode(scalar, encoded)));
  c->at++;
}

static MsSpan append_suffix(Parser *p, MsSpan message, MsSpan suffix) {
  MsSpan parts[] = {message, suffix};
  return ms_message_join(p->arena, parts, MS_COUNT_OF(parts));
}

static MsPos shift_pos(const Parser *p, MsToken token, size_t at, size_t srclen, MsPos pt) {
  uint32_t limit = (uint32_t)srclen + 1;
  return text_pos(token.pos, parse_text(p, token), at - 1 + (pt.offset < limit ? pt.offset : limit), p->bounds);
}

MS_NODISCARD static bool nested_expression(Parser *p, MsSpan src, const MsToken *tokens, size_t ntokens,
                                           size_t origin, MsSpan suffix, bool eof_by_need, MsExpr **out) {
  Parser n = {.arena = p->arena,
              .names = p->names,
              .source = src,
              .tokens = tokens,
              .ntokens = ntokens,
              .bounds = p->bounds,
              .source_origin = origin,
              .depth = p->depth,
              .next_id = p->next_id,
              .scratch = p->scratch,
              .bytes = p->bytes,
              .diag = p->diag,
              .type_brackets = parse_compute_type_brackets(p->arena, tokens, ntokens)};
  size_t scratch = n.scratch->len, bytes = n.bytes->len;
  MsExpr *value = NULL;
  bool ok = parse_expression(&n, 0, &value);
  if (ok) {
    parse_newlines(&n);
    if (eof_by_need) {
      ok = parse_need(&n, MS_T_Eof);
    } else if (parse_kind(&n) != MS_T_Eof) {
      ok = parse_fail(&n, parse_peek(&n),
                      parse_fmt(&n,
                                "an interpolation holds one expression, found %S after it; close the brace after "
                                "the expression, or bind the rest to a name first",
                                parse_describe(&n, parse_peek(&n))));
    }
  }
  p->next_id = n.next_id;
  if (ok) {
    *out = value;
    return true;
  }
  p->diag->message = append_suffix(p, p->diag->message, suffix);
  p->scratch->len = scratch;
  p->bytes->len = bytes;
  return false;
}

MS_NODISCARD static bool parse_interpolation(Parser *p, MsToken token, size_t at, MsSpan source, MsPos position,
                                             MsExpr **out) {
  MsSpan suffix = parse_fmt(p,
                            " ('{' at column %u starts an interpolation in f\"...\" text; write \\{ and \\} "
                            "for literal braces, or drop the f)",
                            position.column - 1);
  size_t origin = p->source_origin + token.lo + at;
  MsToken *tokens;
  size_t nt;
  MsDiag ld;
  if (!ms_lex_interpolation(p->arena, source, origin, p->bounds, &tokens, &nt, &ld)) {
    MsPos open_pos = text_pos(token.pos, parse_text(p, token), at - 1, p->bounds);
    MsSpan suf2 = parse_fmt(p,
                            " ('{' at column %u starts an interpolation in f\"...\" text; write \\{ and \\} "
                            "for literal braces, or drop the f)",
                            open_pos.column);
    MsLexed lexed;
    if (!ms_lex(p->arena, ms_message_format(p->arena, "(%S)", source), &lexed, &ld)) {
      ld.pos = shift_pos(p, token, at, source.len, ld.pos);
      if (ld.has_end) {
        ld.end = shift_pos(p, token, at, source.len, ld.end);
      }
      if (ld.has_fix) {
        ld.fix_pos = shift_pos(p, token, at, source.len, ld.fix_pos);
        ld.fix_end = shift_pos(p, token, at, source.len, ld.fix_end);
      }
      ld.message = append_suffix(p, ld.message, suf2);
      *p->diag = ld;
      return false;
    }
    size_t closing = lexed.ntokens - 3;
    MsToken *toks = lexed.tokens;
    __builtin_memmove(toks + closing, toks + closing + 1, (lexed.ntokens - closing - 1) * sizeof(MsToken));
    nt = lexed.ntokens - 2;
    __builtin_memmove(toks, toks + 1, nt * sizeof(MsToken));
    for (size_t k = 0; k < nt; k++) {
      toks[k].pos = shift_pos(p, token, at, source.len, toks[k].pos);
      toks[k].end = shift_pos(p, token, at, source.len, toks[k].end);
    }
    return nested_expression(p, lexed.source, toks, nt, p->source_origin + token.lo + at - 1, suf2, true, out);
  }
  for (size_t k = 0; k < nt; k++) {
    MsPos *ps[2] = {&tokens[k].pos, &tokens[k].end};
    for (int j = 0; j < 2; j++) {
      uint32_t off = ps[j]->offset < source.len ? ps[j]->offset : (uint32_t)source.len;
      *ps[j] = (MsPos){position.offset + off, position.line, position.column + off};
    }
  }
  return nested_expression(p, source, tokens, nt, origin, suffix, false, out);
}

MS_NODISCARD static bool text_parts(Parser *p, MsToken token, MsSpan raw, size_t quotes, bool interpolating,
                                    TextParts *out) {
  TextCursor c = {.raw = raw.ptr, .stop = raw.len};
  if (quotes >= 3) {
    MsSpan content;
    multiline_body(raw, &content, &c.indent, &c.at);
    c.stop = c.at + content.len;
  }
  size_t parts_start = parse_mark(p);
  c.bytes = p->bytes->len;
  c.line_start = c.indent > 0;
  size_t positioned = 0;
  MsPos position = token.pos;
  while (c.at < c.stop) {
    if (c.line_start) {
      c.line_start = false;
      for (size_t skipped = 0; skipped < c.indent && c.at < c.stop && ms_ascii_is_blank(c.raw[c.at]); skipped++) {
        c.at++;
      }
      continue;
    }
    uint8_t b = c.raw[c.at++];
    if (b == '\\') {
      append_escape(p, &c);
    } else if (interpolating && b == '{') {
      flush_literal(p, c.bytes);
      size_t start = c.at, brace = p->source_origin + token.lo + quotes + start - 1;
      c.at = ms_bounds_interp_end(p->bounds, brace) - (p->source_origin + token.lo + quotes);
      MsSpan source = {raw.ptr + start, (uint32_t)(c.at - 1 - start)};
      size_t at = quotes + start;
      MsSpan full = parse_text(p, token);
      MsSpan rest = {full.ptr + positioned, (uint32_t)(full.len - positioned)};
      position = text_pos(position, rest, at - positioned, p->bounds);
      positioned = at;
      MsExpr *value = NULL;
      if (!parse_interpolation(p, token, at, source, position, &value)) {
        return false;
      }
      parse_push(p, &((MsTextPart){{NULL, 0}, value}), sizeof(MsTextPart));
    } else {
      parse_bytes_byte(p, b);
      c.line_start = b == '\n' && c.indent > 0;
    }
  }
  flush_literal(p, c.bytes);
  TextParts result;
  result.ptr = parse_finish(p, parts_start, &result.len, sizeof(MsTextPart), _Alignof(MsTextPart));
  if (result.len == 0) {
    result.ptr = MS_ARENA_NEW_ARRAY(p->arena, MsTextPart, 1);
    result.ptr[0].lit = ms_span_of_text("");
    result.len = 1;
  }
  *out = result;
  return true;
}

static TextParts one_literal(Parser *p, MsSpan s) {
  TextParts out = {MS_ARENA_NEW_ARRAY(p->arena, MsTextPart, 1), 1};
  out.ptr[0] = (MsTextPart){s, NULL};
  return out;
}

MS_NODISCARD bool parse_text_parts_of(Parser *p, MsToken token, TextParts *out) {
  MsSpan full = parse_text(p, token);
  if (ms_span_starts_with_text(full, "r\"\"\"")) {
    MsSpan content;
    size_t indent, f;
    multiline_body((MsSpan){full.ptr + 4, full.len - 7}, &content, &indent, &f);
    *out = one_literal(p, parse_dedent(p, content, indent));
    return true;
  }
  if (ms_span_starts_with_text(full, "f\"\"\""))
    return text_parts(p, token, ms_span_of(full.ptr + 4, full.len - 7), 4, true, out);
  if (ms_span_starts_with_text(full, "\"\"\""))
    return text_parts(p, token, ms_span_of(full.ptr + 3, full.len - 6), 3, false, out);
  if (ms_span_starts_with_text(full, "r\"")) {
    *out = one_literal(p, ms_span_of(full.ptr + 2, full.len - 3));
    return true;
  }
  if (ms_span_starts_with_text(full, "f\""))
    return text_parts(p, token, ms_span_of(full.ptr + 2, full.len - 3), 2, true, out);
  MsSpan raw = ms_span_of(full.ptr + 1, full.len - 2);
  if (ms_find(raw.ptr, raw.len, (const uint8_t *)"\\", 1) == SIZE_MAX) {
    *out = one_literal(p, raw);
    return true;
  }
  return text_parts(p, token, raw, 1, false, out);
}
