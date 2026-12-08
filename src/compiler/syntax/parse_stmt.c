/* Owns patterns, bindings, binding groups, statements, and suites. */
#include "compiler/syntax/parse_internal.h"

/* ---- patterns and bindings ---- */

static MsPattern *new_pattern(Parser *p, MsPos pos, MsPatternKind k) {
  MsPattern *pt = MS_ARENA_NEW(p->arena, MsPattern);
  pt->id = parse_new_id(p);
  pt->pos = pos;
  pt->kind = (uint8_t)k;
  return pt;
}

MS_NODISCARD static bool pattern_inner(Parser *p, MsPattern **out) {
  MsToken t = parse_peek(p);
  if (t.kind == MS_T_Void) {
    return parse_fail(p, t,
                      ms_span_of_text("void is a reserved value keyword, not a binding name; choose another name "
                                      "such as code_unit, and use void for the Void value"));
  }
  if (parse_take(p, MS_T_Name) || parse_take(p, MS_T_Underscore)) {
    MsPattern *pt = new_pattern(p, t.pos, MS_P_NAME);
    pt->u.name = t.kind == MS_T_Underscore ? parse_intern(p, "_") : parse_sym(p, t);
    *out = pt;
    return true;
  }
  if (parse_take(p, MS_T_LBracket)) {
    MsPatterns elements = {NULL, 0};
    if (!parse_take(p, MS_T_RBracket)) {
      size_t m = parse_mark(p);
      for (;;) {
        if (!parse_push_pattern(p))
          return false;
        if (parse_list_stop(p, MS_T_RBracket))
          break;
      }
      if (!parse_need(p, MS_T_RBracket))
        return false;
      elements.ptr = parse_finish(p, m, &elements.len, sizeof(void *), _Alignof(void *));
    }
    MsPattern *pt = new_pattern(p, t.pos, MS_P_LIST);
    pt->u.list = elements;
    *out = pt;
    return true;
  }
  if (parse_take(p, MS_T_LBrace)) {
    size_t m = parse_mark(p);
    for (;;) {
      MsToken name = {0};
      if (!parse_need_token(p, MS_T_Name, &name))
        return false;
      MsPattern *child;
      if (parse_take(p, MS_T_Colon)) {
        if (!parse_pattern(p, &child))
          return false;
      } else {
        child = new_pattern(p, name.pos, MS_P_NAME);
        child->u.name = parse_sym(p, name);
      }
      parse_push(p, &((MsPatternField){name.pos, parse_sym(p, name), child}), sizeof(MsPatternField));
      if (parse_list_stop(p, MS_T_RBrace))
        break;
    }
    if (!parse_need(p, MS_T_RBrace))
      return false;
    uint32_t n;
    MsPatternField *fields = parse_finish(p, m, &n, sizeof(MsPatternField), _Alignof(MsPatternField));
    MsPattern *pt = new_pattern(p, t.pos, MS_P_TYPE);
    pt->u.fields.ptr = fields;
    pt->u.fields.len = n;
    *out = pt;
    return true;
  }
  return parse_fail(
      p, t,
      parse_fmt(p, "expected a binding name, list pattern, or type pattern, found %S; write a name, [a, b], or {x, y}",
                parse_describe(p, t)));
}

MS_NODISCARD bool parse_pattern(Parser *p, MsPattern **out) {
  if (!parse_enter(p))
    return false;
  MsPattern *r = NULL;
  if (!pattern_inner(p, &r))
    return false;
  p->depth--;
  *out = r;
  return true;
}

MsStmt *parse_finish_stmt(Parser *p, const MsStmt *st) {
  MsStmt *s = MS_ARENA_NEW(p->arena, MsStmt);
  *s = *st;
  s->id = parse_new_id(p);
  return s;
}

MsStmt *parse_destructure(Parser *p, MsPattern *pat, MsName hidden) {
  MsPos pos = pat->pos;
  MsExpr *value = parse_mk_name(p, pos, hidden);
  MsStmt *s = MS_ARENA_NEW(p->arena, MsStmt);
  *s = (MsStmt){.id = parse_new_id(p), .pos = pos, .kind = MS_S_BIND, .u.bind = {.pattern = pat, .value = value}};
  return s;
}

static bool typed_binding_ahead(const Parser *p) {
  MsToken second_token = parse_ahead(p, 1);
  MsTok second = (MsTok)second_token.kind;
  bool spaced_paren = second == MS_T_LParen && second_token.lo != parse_peek(p).hi;
  if (second != MS_T_Name && second != MS_T_Fn && !spaced_paren) {
    return false;
  }
  size_t depth = 0;
  for (size_t i = p->at + 1; i < p->ntokens; i++) {
    switch (p->tokens[i].kind) {
    case MS_T_LParen:
    case MS_T_LBracket:
    case MS_T_LBrace: depth++; break;
    case MS_T_RParen:
    case MS_T_RBracket:
    case MS_T_RBrace:
      if (depth == 0)
        return false;
      depth--;
      break;
    case MS_T_ColonAssign:
    case MS_T_Assign: return depth == 0;
    case MS_T_Newline:
    case MS_T_Eof:
    case MS_T_Colon:
      if (depth == 0)
        return false;
      break;
    default: break;
    }
  }
  return false;
}

bool parse_binding_ahead(const Parser *p) {
  switch (parse_kind(p)) {
  case MS_T_Name:
  case MS_T_Underscore:
    return parse_ahead(p, 1).kind == MS_T_ColonAssign || parse_ahead(p, 1).kind == MS_T_Colon ||
           typed_binding_ahead(p);
  case MS_T_LBracket:
  case MS_T_LBrace: return parse_balanced_followed_by(p, p->at, MS_T_ColonAssign);
  default: return false;
  }
}

MS_NODISCARD bool parse_binding(Parser *p, bool is_mutable, const MsPos *group, MsPos pos, MsStmt **out) {
  MsPattern *pat = NULL;
  if (!parse_pattern(p, &pat))
    return false;
  MsTypeRef *ty = NULL;
  bool named = pat->kind == MS_P_NAME;
  if (is_mutable) {
    if (named && parse_kind(p) != MS_T_ColonAssign && parse_kind(p) != MS_T_Assign &&
        !parse_name_type(p, parse_previous(p), &ty))
      return false;
    if (parse_kind(p) == MS_T_ColonAssign) {
      return parse_fail_fix(
          p, parse_peek(p),
          ms_span_of_text("'var' binds with '=': write 'var x = value'; ':=' declares an immutable binding"),
          ms_span_of_text("="));
    }
    if (!parse_need(p, MS_T_Assign))
      return false;
  } else {
    if (named && parse_kind(p) != MS_T_ColonAssign && !parse_name_type(p, parse_previous(p), &ty))
      return false;
    if (!parse_need_immutable_bind(p))
      return false;
  }
  MsExpr *value = NULL;
  if (!parse_expression(p, 0, &value))
    return false;
  MsStmt st = {.pos = pos,
               .kind = MS_S_BIND,
               .u.bind = {.is_mutable = is_mutable, .pattern = pat, .ty = ty, .value = value}};
  if (group != NULL) {
    st.u.bind.has_group = true;
    st.u.bind.group = *group;
  }
  *out = parse_finish_stmt(p, &st);
  return true;
}

MS_NODISCARD bool parse_binding_group(Parser *p, MsToken keyword, MsStmts *out) {
  uint32_t indent = keyword.pos.column;
  for (long i = (long)p->at - 2; i >= 0 && p->tokens[i].pos.line == keyword.pos.line && p->tokens[i].kind != MS_T_Newline;
       i--) {
    indent = p->tokens[i].pos.column;
  }
  const char *kw = ms_tok_str((MsTok)keyword.kind);
  if (p->inline_statement) {
    return parse_fail(p, parse_peek(p),
                      parse_fmt(p,
                                "a binding group needs its own lines; put '%s (' on a line of its own with one "
                                "binding per indented line, or write single '%s name = value' bindings",
                                kw, kw));
  }
  if (!parse_need(p, MS_T_LParen))
    return false;
  if (parse_kind(p) != MS_T_Newline) {
    return parse_fail(
        p, parse_peek(p),
        parse_fmt(p,
                  "a binding group starts its entries on the next line; write '%s (' then one 'name = value' "
                  "per indented line, or destructure with '%s [a, b] = value' or '%s {x, y} = value'",
                  kw, kw, kw));
  }
  parse_next(p);
  size_t m = parse_mark(p);
  uint32_t count = 0;
  for (;;) {
    parse_newlines(p);
    MsToken t = parse_peek(p);
    if (t.kind == MS_T_RParen) {
      if (t.pos.column != indent) {
        return parse_fail(p, t,
                          parse_fmt(p, "the closing ')' of a binding group aligns with its '%s' line, at column %u",
                                    kw, indent));
      }
      break;
    }
    if (t.kind == MS_T_Eof) {
      if (!parse_need(p, MS_T_RParen))
        return false;
    } else if (t.pos.column != indent + 4) {
      return parse_fail(p, t,
                        parse_fmt(p, "binding group entries are indented four spaces past the '%s' line, to column %u",
                                  kw, indent + 4));
    }
    if (!parse_push_binding(p, true, &keyword.pos, parse_peek(p).pos))
      return false;
    if (parse_kind(p) == MS_T_Comma) {
      return parse_fail(p, parse_peek(p),
                        parse_fmt(p,
                                  "a binding group holds one 'name = value' per line, not a comma list; to "
                                  "destructure write '%s [a, b] = value' or '%s {x, y} = value'",
                                  kw, kw));
    }
    if (parse_previous(p).kind != MS_T_BlockClose && !parse_need(p, MS_T_Newline))
      return false;
    count++;
  }
  if (count == 0) {
    return parse_fail(
        p, parse_peek(p),
        ms_span_of_text("a binding group cannot be empty; add 'name = value' lines or remove the group"));
  }
  if (!parse_need(p, MS_T_RParen) || !parse_end(p))
    return false;
  out->ptr = parse_finish(p, m, &out->len, sizeof(void *), _Alignof(void *));
  return true;
}

MS_NODISCARD bool parse_statements(Parser *p, bool allow_value) {
  MsStmt *s = NULL;
  if (!parse_statement(p, allow_value, &s))
    return false;
  parse_push_ptr(p, s);
  for (uint32_t i = 0; i < p->nqueued; i++) {
    parse_push_ptr(p, p->queued[i]);
  }
  p->queued = NULL;
  p->nqueued = 0;
  return true;
}

/* ---- foreign statement hints and statements ---- */

typedef struct ForeignKeyword {
  const char *words[3], *advice, *fix;
  bool quotes_word;
} ForeignKeyword;

static const char FAILURES_ADVICE[] =
    "'%S' is not a keyword; failures are values; return error(...) from a fn returning T!, propagate a "
    "Result with 'call()?', or handle it with 'if value := result { ... }' and an else branch";

static const ForeignKeyword FOREIGN_KEYWORDS[] = {
    {{"assert"},
     "there is no 'assert': in a test block write 'expect_equal(actual, expected)?' or "
     "'expect_true(condition)?', imported from \"@std/test/test.ms\"",
     NULL, false},
    {{"pass"}, "'pass' is not a keyword; write 'void' for an empty block or match arm", "void", false},
    {{"const", "val", "final"},
     "'%S' is not a keyword; write 'name := ...' for a binding that is not reassigned, or 'var name = ...' "
     "when it changes",
     NULL, true},
    {{"throw", "raise", "catch"}, FAILURES_ADVICE, NULL, true},
    {{"elseif"}, "'elseif' is not a keyword; write 'else if <condition> { ... }' for a further branch", NULL, false},
    {{"elif"}, "there is no 'elif': write 'else if <condition> { ... }' for a further branch", NULL, false},
    {{"def"}, "there is no 'def': declare a function with 'fn name(a Int) Int { ... }'", NULL, false},
    {{"switch"},
     "'switch' is not a keyword; write 'match value { ... }' with one arm per case of your own type, or 'if x == "
     "a { ... }' with 'else if' for plain values",
     NULL, false},
    {{"try"}, PARSE_TRY_REMOVED, NULL, false},
    {{"except", "finally"}, FAILURES_ADVICE, NULL, true},
    {{"loop"}, "'loop' is not a keyword; write 'while true { ... }' and leave it with 'break'", NULL, false},
    {{"foreach"}, "'foreach' is not a keyword; write 'for item in items { ... }'", NULL, false},
    {{"class"}, "'class' is not a keyword inside a fn; declare a type with 'type Name { ... }' at module level", NULL, false},
    {{"del"},
     "'del' is not a keyword; remove from a collection with its methods, such as xs.remove(i) or m.remove(key)",
     NULL, false},
    {{"global", "nonlocal"},
     "'%S' is not a keyword; a fn sees module constants directly, and mutable state lives in a 'var' or a field passed explicitly",
     NULL, true},
    {{"yield"}, "'yield' is not a keyword; there are no generators, so build a list and return it", NULL, false},
    {{"async", "await"},
     "'%S' is not a keyword; call the function directly, or start concurrent work with promise(() => ...) from \"@std/concurrency/promise.ms\"",
     NULL, true},
    {{"go"},
     "'go' is not a keyword; start concurrent work with promise(() => ...) from \"@std/concurrency/promise.ms\": result := promise(() => work()), then result.wait()",
     NULL, false},
};

static bool report_foreign_keyword(Parser *p, MsToken t, MsSpan n) {
  for (size_t i = 0; i < MS_COUNT_OF(FOREIGN_KEYWORDS); i++) {
    const ForeignKeyword *e = &FOREIGN_KEYWORDS[i];
    for (size_t j = 0; j < MS_COUNT_OF(e->words) && e->words[j] != NULL; j++) {
      if (ms_span_is_text(n, e->words[j])) {
        MsSpan advice = e->quotes_word ? parse_fmt(p, e->advice, n) : ms_span_of_text(e->advice);
        return !(e->fix != NULL ? parse_fail_fix(p, t, advice, ms_span_of_text(e->fix))
                                : parse_fail(p, t, advice));
      }
    }
  }
  return false;
}

static bool starts_binding_target(MsTok k) {
  return k == MS_T_Name || k == MS_T_Underscore || k == MS_T_LBracket || k == MS_T_LBrace;
}

static bool report_removed_let(Parser *p, MsToken first, MsSpan message) {
  MsToken name = parse_ahead(p, 1), eq = parse_ahead(p, 2);
  if (name.kind == MS_T_Name && eq.kind == MS_T_Assign) {
    return parse_fail_fix_range(p, first, eq, message, parse_fmt(p, "%S :=", parse_text(p, name)));
  }
  return parse_fail(p, first, message);
}

MS_NODISCARD static bool expression_statement(Parser *p, MsToken t, bool allow_value, MsStmt *st) {
  MsExpr *e = NULL;
  if (!parse_expression(p, 0, &e))
    return false;
  if (parse_compound_assignment(p)) {
    if (!parse_compound(p, t, e, st))
      return false;
  } else if (parse_take(p, MS_T_Assign)) {
    MsExpr *left = NULL, *index = NULL, *value = NULL;
    if (ms_expr_index(e, &left, &index)) {
      if (!parse_expression(p, 0, &value))
        return false;
      st->kind = MS_S_CALL;
      st->u.expr = parse_index_set(p, e->pos, left, index, value, false);
    } else {
      if (!parse_assign_target(p, t, e, st) || !parse_expression(p, 0, &value))
        return false;
      st->kind = MS_S_ASSIGN;
      st->u.assign.value = value;
    }
  } else {
    bool try_call = e->kind == MS_E_UNARY && e->op == MS_U_TRY && e->u.bin.left->kind == MS_E_CALL;
    bool is_call = e->kind == MS_E_CALL || e->kind == MS_E_MATCH || e->kind == MS_E_VOID;
    if (!p->inline_return && !is_call && !try_call && !allow_value) {
      if (e->kind == MS_E_NAME && report_foreign_keyword(p, t, ms_names_span(p->names, e->u.sym)))
        return false;
      if (parse_kind(p) == MS_T_Comma) {
        return parse_fail(
            p, t,
            ms_span_of_text("a statement cannot start with a comma-separated list of names: write one binding "
                            "per line ('a := f()'), or destructure one value with '[a, b] := value'"));
      }
      return parse_fail(p, t,
                        ms_span_of_text("only a call, a call followed by '?', or match can be a standalone expression statement; "
                                        "use 'name := ...' to keep the value, 'return' to return it, or call a function"));
    }
    st->kind = p->inline_return ? MS_S_RETURN : MS_S_CALL;
    st->u.expr = e;
  }
  return parse_end(p);
}

MS_NODISCARD static bool void_statement(Parser *p, MsToken t, MsStmt **out) {
  MsTok k = (MsTok)parse_ahead(p, 1).kind;
  if (k == MS_T_Newline || k == MS_T_BlockOpen || k == MS_T_BlockClose || k == MS_T_Eof || k == MS_T_Comma ||
      k == MS_T_RParen || k == MS_T_RBracket || k == MS_T_RBrace) {
    return true;
  }
  p->at++;
  MsExpr *value = NULL;
  if (!parse_expression(p, 0, &value) || !parse_end(p))
    return false;
  MsStmt *s = MS_ARENA_NEW(p->arena, MsStmt);
  s->id = parse_new_id(p);
  uint32_t pattern_id = parse_new_id(p);
  s->pos = t.pos;
  s->kind = MS_S_BIND;
  MsPattern *pt = MS_ARENA_NEW(p->arena, MsPattern);
  *pt = (MsPattern){.id = pattern_id, .pos = t.pos, .kind = MS_P_NAME, .u.name = parse_intern(p, "_")};
  s->u.bind.pattern = pt;
  s->u.bind.value = value;
  *out = s;
  return true;
}

MS_NODISCARD static bool local_fn_statement(Parser *p, MsToken t, MsStmt *st, MsStmt **out) {
  if (!(parse_ahead(p, 1).kind == MS_T_Name &&
        (parse_ahead(p, 2).kind == MS_T_LParen || parse_ahead(p, 2).kind == MS_T_LBracket))) {
    return true;
  }
  p->at++;
  MsToken name = {0};
  if (!parse_need_token(p, MS_T_Name, &name))
    return false;
  if (parse_kind(p) == MS_T_LBracket) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("a local fn cannot take type parameters; declare a generic function at module level"));
  }
  MsParams params = {0};
  MsTypeRef *result = NULL;
  MsStmts body = {0};
  if (!parse_parameters(p, true, false, &params) || !parse_result_type(p, &result) ||
      !parse_statement_suite(p, true, false, &body))
    return false;
  uint32_t pid = parse_new_id(p);
  MsExpr *value = parse_mk(p, t.pos, MS_E_LAMBDA);
  value->u.lambda.params = params;
  value->u.lambda.result = result;
  value->u.lambda.body = body;
  MsPattern *pt = MS_ARENA_NEW(p->arena, MsPattern);
  *pt = (MsPattern){.id = pid, .pos = name.pos, .kind = MS_P_NAME, .u.name = parse_sym(p, name)};
  st->kind = MS_S_BIND;
  st->u.bind.pattern = pt;
  st->u.bind.value = value;
  *out = parse_finish_stmt(p, st);
  return true;
}

MS_NODISCARD static bool if_statement(Parser *p, MsToken t, MsStmt *st, MsStmt **out) {
  p->at++;
  MsPattern *bind = NULL;
  bool is_mutable = false;
  if (parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "let") &&
      starts_binding_target((MsTok)parse_ahead(p, 1).kind)) {
    return report_removed_let(p, parse_peek(p),
                              ms_span_of_text("'if let' was removed; test a nullable with 'if value != null { ... }', or unwrap a Result with 'if value := result { ... }'"));
  }
  bool names_binding =
      (parse_kind(p) == MS_T_Name || parse_kind(p) == MS_T_Underscore) && parse_ahead(p, 1).kind == MS_T_ColonAssign;
  if (parse_kind(p) == MS_T_Var || names_binding) {
    is_mutable = parse_kind(p) == MS_T_Var;
    if (is_mutable)
      p->at++;
    MsPattern *pat = NULL;
    if (!parse_pattern(p, &pat))
      return false;
    if (pat->kind != MS_P_NAME) {
      return parse_fail(p, t,
                        ms_span_of_text("an if binding takes one name; write 'if value := result { ... }' and destructure "
                                        "the value inside the branch"));
    }
    if (parse_kind(p) == MS_T_LParen) {
      return parse_fail(p, t,
                        ms_span_of_text("an if binding unwraps a Result into one name; it does not match alternative "
                                        "cases. Write 'match value { ... }' with a 'Case(x) => ...' arm, or 'if value := result { ... }'"));
    }
    bind = pat;
    if (!parse_need(p, is_mutable ? MS_T_Assign : MS_T_ColonAssign))
      return false;
  }
  MsExpr *cond = NULL;
  MsStmts body = {0};
  if (!parse_expression(p, 0, &cond) || !parse_suite(p, &body))
    return false;
  parse_newlines(p);
  MsStmts else_body = {NULL, 0};
  if (parse_take(p, MS_T_Else)) {
    if (parse_kind(p) == MS_T_If) {
      else_body.ptr = MS_ARENA_NEW_ARRAY(p->arena, MsStmt *, 1);
      if (!parse_statement(p, false, &else_body.ptr[0]))
        return false;
      else_body.len = 1;
    } else if (!parse_suite(p, &else_body)) {
      return false;
    }
  }
  st->kind = MS_S_IF;
  st->u.branch.binding = bind;
  st->u.branch.is_mutable = is_mutable;
  st->u.branch.cond = cond;
  st->u.branch.body = body;
  st->u.branch.else_body = else_body;
  *out = parse_finish_stmt(p, st);
  return true;
}

MS_NODISCARD static bool while_statement(Parser *p, MsStmt *st, MsStmt **out) {
  p->at++;
  MsExpr *cond = NULL;
  if (!parse_expression(p, 0, &cond))
    return false;
  if (parse_kind(p) == MS_T_ColonAssign) {
    return parse_fail(
        p, parse_peek(p),
        ms_span_of_text("while takes a condition, not a binding; to loop while a value is present write 'while "
                        "true { ... }', test it inside with 'if value != null { ... }' (or 'if name := result { ... }'), and leave with 'else { break }'"));
  }
  MsStmts body = {0};
  if (!parse_suite(p, &body))
    return false;
  st->kind = MS_S_WHILE;
  st->u.loop.cond = cond;
  st->u.loop.body = body;
  *out = parse_finish_stmt(p, st);
  return true;
}

MS_NODISCARD static bool for_statement(Parser *p, MsStmt *st, MsStmt **out) {
  p->at++;
  if (parse_kind(p) == MS_T_LParen) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("for does not take parentheses or a counter clause; write 'for item in "
                                      "items { ... }' to visit a List, or 'for i in 0..n { ... }' to count"));
  }
  if (parse_kind(p) == MS_T_Var) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("a loop element is read-only, so 'for' takes no 'var'; to change the elements, loop over "
                                      "their positions: 'for i in 0..items.length() { items[i].update() }'"));
  }
  MsName name = 0;
  MsPattern *pat = NULL;
  if (parse_kind(p) == MS_T_LBracket || parse_kind(p) == MS_T_LBrace) {
    name = parse_intern(p, PARSE_HIDDEN_ITEM);
    if (!parse_pattern(p, &pat))
      return false;
  } else {
    MsToken name_token = {0};
    if (!parse_need_token(p, MS_T_Name, &name_token))
      return false;
    name = parse_sym(p, name_token);
  }
  if (parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "of")) {
    return parse_fail(p, parse_peek(p), ms_span_of_text("for uses 'in', not 'of'; write 'for item in items { ... }'"));
  }
  if (parse_kind(p) == MS_T_Comma) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("for binds one name or one pattern; to read positions, loop over the entries, e.g. 'for "
                                      "entry in items.entries() { ... }' and use entry.index and entry.value (a Map's entries() give "
                                      "entry.key and entry.value), or destructure each element with 'for [a, b] in pairs { ... }'"));
  }
  MsExpr *iter = NULL;
  MsStmts body = {0};
  if (!parse_need(p, MS_T_In) || !parse_expression(p, 0, &iter) || !parse_suite(p, &body))
    return false;
  if (pat != NULL) {
    MsStmt **with_binding = MS_ARENA_NEW_ARRAY(p->arena, MsStmt *, body.len + 1);
    with_binding[0] = parse_destructure(p, pat, name);
    __builtin_memcpy(with_binding + 1, body.ptr, body.len * sizeof(MsStmt *));
    body.ptr = with_binding;
    body.len++;
  }
  st->kind = MS_S_FOR;
  st->u.each.name = name;
  st->u.each.iter = iter;
  st->u.each.body = body;
  *out = parse_finish_stmt(p, st);
  return true;
}

MS_NODISCARD bool parse_statement(Parser *p, bool allow_value, MsStmt **out) {
  MsToken t = parse_peek(p);
  MsStmt st = {.pos = t.pos};
  *out = NULL;
  if (t.kind == MS_T_Underscore && parse_ahead(p, 1).kind == MS_T_ColonAssign) {
    return parse_fail_fix_range(p, t, parse_ahead(p, 1),
                                ms_span_of_text("'_ := value' was removed; write 'void value' to run an expression "
                                                "and drop its result on purpose"),
                                ms_span_of_text("void"));
  }
  if (t.kind == MS_T_Name && parse_text_is(p, t, "let") && starts_binding_target((MsTok)parse_ahead(p, 1).kind)) {
    return report_removed_let(
        p, t,
        ms_span_of_text("'let' was removed; bind with 'x := value' (or 'x Type := value'), destructure with "
                        "'[a, b] := value', and use 'var x = value' for a mutable binding"));
  }
  if (starts_binding_target((MsTok)t.kind) && parse_binding_ahead(p)) {
    MsStmt *s = NULL;
    if (!parse_binding(p, false, NULL, t.pos, &s) || !parse_end(p))
      return false;
    *out = s;
    return true;
  }
  switch (t.kind) {
  case MS_T_Void:
    if (!void_statement(p, t, out))
      return false;
    break;
  case MS_T_Var: {
    p->at++;
    if (parse_kind(p) == MS_T_LParen) {
      MsStmts entries = {0};
      if (!parse_binding_group(p, t, &entries))
        return false;
      p->nqueued = entries.len - 1;
      p->queued = entries.ptr + 1;
      *out = entries.ptr[0];
      return true;
    }
    MsStmt *s = NULL;
    if (!parse_binding(p, true, NULL, t.pos, &s) || !parse_end(p))
      return false;
    *out = s;
    return true;
  }
  case MS_T_Fn:
    if (!local_fn_statement(p, t, &st, out))
      return false;
    break;
  case MS_T_Return: {
    p->at++;
    MsExpr *value = NULL;
    MsTok k = parse_kind(p);
    bool closes_inline = p->inline_statement && (k == MS_T_Comma || k == MS_T_RParen || k == MS_T_RBracket || k == MS_T_RBrace);
    if (k != MS_T_Newline && k != MS_T_BlockClose && !closes_inline && !parse_expression(p, 0, &value))
      return false;
    if (!parse_end(p))
      return false;
    st.kind = MS_S_RETURN;
    st.u.expr = value;
    *out = parse_finish_stmt(p, &st);
    return true;
  }
  case MS_T_Break:
  case MS_T_Continue:
    p->at++;
    if (!parse_end(p))
      return false;
    st.kind = t.kind == MS_T_Break ? MS_S_BREAK : MS_S_CONTINUE;
    *out = parse_finish_stmt(p, &st);
    return true;
  case MS_T_If: return if_statement(p, t, &st, out);
  case MS_T_While: return while_statement(p, &st, out);
  case MS_T_For: return for_statement(p, &st, out);
  default: break;
  }
  if (*out != NULL)
    return true;
  if (!expression_statement(p, t, allow_value, &st))
    return false;
  *out = parse_finish_stmt(p, &st);
  return true;
}

static bool last_in_suite(const Parser *p) {
  size_t n = 0;
  while (parse_ahead(p, n).kind != MS_T_Newline && parse_ahead(p, n).kind != MS_T_Eof &&
         parse_ahead(p, n).kind != MS_T_BlockClose) {
    n++;
  }
  while (parse_ahead(p, n).kind == MS_T_Newline) {
    n++;
  }
  return parse_ahead(p, n).kind == MS_T_BlockClose || parse_ahead(p, n).kind == MS_T_Eof;
}

MS_NODISCARD static bool statement_suite_inner(Parser *p, bool is_expression, bool fn_body, bool outer, MsStmts *out) {
  const bool bench_body = p->bench_suite;
  p->bench_suite = false;
  const bool value_body = is_expression || fn_body;
  const bool arrow = value_body && parse_kind(p) == MS_T_FatArrow;
  if (arrow) {
    p->at++;
    if (parse_kind(p) == MS_T_Newline || parse_kind(p) == MS_T_Ellipsis) {
      return parse_fail(p, parse_peek(p),
                        ms_span_of_text("'=>' takes one expression on the same line; write a longer body inside braces"));
    }
  }
  if (arrow && parse_kind(p) != MS_T_BlockOpen) {
    if (parse_kind(p) == MS_T_If) {
      size_t start = p->at;
      MsPos at_pos = parse_peek(p).pos;
      Checkpoint checkpoint = parse_checkpoint_take(p);
      MsExpr *value = NULL;
      bool ok = parse_expression(p, 0, &value) && (is_expression || parse_end(p));
      if (!ok) {
        parse_checkpoint_restore(p, &checkpoint);
        p->at = start;
      } else {
        MsStmt *s = MS_ARENA_NEW(p->arena, MsStmt);
        *s = (MsStmt){.id = parse_new_id(p), .pos = at_pos, .kind = MS_S_RETURN, .u.expr = value};
        MsStmts result = {MS_ARENA_NEW_ARRAY(p->arena, MsStmt *, 1), 1};
        result.ptr[0] = s;
        *out = result;
        return true;
      }
    }
    if (parse_kind(p) == MS_T_While || parse_kind(p) == MS_T_For) {
      MsToken t = parse_peek(p);
      return parse_fail(p, t, parse_fmt(p, "'=>' takes one expression; put '%s' in a block", ms_tok_str((MsTok)t.kind)));
    }
    p->inline_statement = true;
    p->inline_return = true;
    MsStmts body = {MS_ARENA_NEW_ARRAY(p->arena, MsStmt *, 1), 1};
    if (!parse_statement(p, false, &body.ptr[0]))
      return false;
    p->inline_statement = outer;
    if (!is_expression && !parse_end(p))
      return false;
    *out = body;
    return true;
  }
  if (value_body && parse_kind(p) == MS_T_Colon && parse_ahead(p, 1).kind != MS_T_Newline) {
    return parse_fail_fix(p, parse_peek(p),
                          ms_span_of_text("a one-line function body is written with '=>', as in fn f() Int => 1; a "
                                          "longer body goes in braces"),
                          ms_span_of_text(" =>"));
  }
  if (!parse_need(p, MS_T_BlockOpen))
    return false;
  parse_newlines(p);
  if (parse_kind(p) == MS_T_Ellipsis && fn_body) {
    p->at++;
    p->ellipsis_body = true;
    parse_newlines(p);
    if (!parse_need(p, MS_T_BlockClose))
      return false;
    *out = (MsStmts){NULL, 0};
    return true;
  }
  p->inline_statement = false;
  p->inline_return = false;
  size_t m = parse_mark(p);
  for (;;) {
    parse_newlines(p);
    if (parse_kind(p) == MS_T_BlockClose || parse_kind(p) == MS_T_Eof)
      break;
    if (!parse_statements(p, bench_body && last_in_suite(p)))
      return false;
  }
  if (!parse_need(p, MS_T_BlockClose))
    return false;
  MsStmts body;
  body.ptr = parse_finish(p, m, &body.len, sizeof(void *), _Alignof(void *));
  if (body.len == 0) {
    return parse_fail(p, parse_previous(p),
                      ms_span_of_text("a block cannot be empty; add at least one statement, or write '...' inside "
                                      "the braces for a runtime-bound declaration"));
  }
  *out = body;
  return true;
}

MS_NODISCARD bool parse_statement_suite(Parser *p, bool is_expression, bool fn_body, MsStmts *out) {
  const MsToken open = parse_peek(p);
  const MsBodyRange before = {.start = open.pos.offset, .line = open.pos.line - 1, .first_id = p->next_id,
                              .arrow = open.kind == MS_T_FatArrow};
  if (fn_body) {
    p->has_skipped = false;
    if (p->lazy_at < p->nlazy && p->lazy[p->lazy_at].start == before.start) {
      const MsBodyRange range = p->lazy[p->lazy_at++];
      p->at++;
      while (parse_kind(p) != MS_T_BlockClose && parse_kind(p) != MS_T_Eof)
        p->at++;
      if (!parse_need(p, MS_T_BlockClose) || (range.arrow && !parse_end(p)))
        return false;
      p->next_id = range.end_id;
      p->skipped = range;
      p->has_skipped = true;
      *out = (MsStmts){0};
      return true;
    }
  }
  if (!parse_enter(p))
    return false;
  bool outer = p->inline_statement, outer_return = p->inline_return;
  MsStmts r = {0};
  if (!statement_suite_inner(p, is_expression, fn_body, outer, &r))
    return false;
  p->inline_statement = outer;
  p->inline_return = outer_return;
  p->depth--;
  *out = r;
  if (fn_body && p->log != NULL && r.len > 0) {
    size_t at = p->at;
    while (at > 0 && p->tokens[at - 1].hi == p->tokens[at - 1].lo)
      at--;
    MsBodyRange range = before;
    range.end = at == 0 ? 0 : p->tokens[at - 1].end.offset;
    range.end_id = p->next_id;
    body_list_push(p->log, range);
  }
  return true;
}
