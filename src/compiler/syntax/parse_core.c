/* Owns parser state primitives, failures, descriptions, AST constructors, and operator/keyword tables. */
#include "compiler/syntax/parse_internal.h"

const char PARSE_HIDDEN_ITEM[] = "for item";

static const char IS_HINT[] = "; there is no 'is' operator: write '==' to compare values, or 'match value { ... }' "
                              "to test which alternative a "
                              "value is";
static const char TERNARY_HINT[] = "; there is no 'c ? a : b': a postfix '?' passes an error or null on; choose with if c { a } else { b }";

/* ---- failure and scratch helpers ---- */

MsDiag *parse_diag(Parser *p, MsPos pos, MsSpan message) {
  *p->diag = (MsDiag){.pos = pos, .message = message};
  return p->diag;
}

Checkpoint parse_checkpoint_take(const Parser *p) {
  return (Checkpoint){
      .scratch = p->scratch->len,
      .bytes = p->bytes->len,
      .depth = p->depth,
      .inline_statement = p->inline_statement,
      .inline_return = p->inline_return,
      .block_lambda = p->block_lambda,
  };
}

/* Restores what the abandoned frames of a failed parse would have restored. A failed parse_enter() leaves its
 * own increment of depth in place. */
void parse_checkpoint_restore(Parser *p, const Checkpoint *c) {
  p->scratch->len = c->scratch;
  p->bytes->len = c->bytes;
  p->inline_statement = c->inline_statement;
  p->inline_return = c->inline_return;
  p->block_lambda = c->block_lambda;
  p->depth = c->depth + (p->enter_failed ? 1 : 0);
  p->enter_failed = false;
}

MsSpan parse_fmt_(Parser *p, const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  MsSpan message = ms_message_vformat(p->arena, format, arguments);
  va_end(arguments);
  return message;
}

void *parse_finish(Parser *p, size_t m, uint32_t *len, size_t size, size_t align) {
  size_t bytes = p->scratch->len - m;
  *len = (uint32_t)(bytes / size);
  void *out = ms_arena_alloc(p->arena, bytes ? bytes : 1, align);
  if (bytes != 0) {
    __builtin_memcpy(out, p->scratch->ptr + m, bytes);
  }
  p->scratch->len = m;
  return out;
}

void parse_bytes_append(Parser *p, MsSpan text) {
  if (text.len != 0) {
    __builtin_memcpy(scratch_list_extend(p->bytes, text.len), text.ptr, text.len);
  }
}

MsSpan parse_bytes_take(Parser *p, size_t mark) {
  MsSpan text = ms_arena_copy(p->arena, parse_bytes_since(p, mark));
  p->bytes->len = mark;
  return text;
}

MsName parse_numbered_name(Parser *p, const char *prefix, uint32_t number) {
  return ms_names_intern(p->names, ms_message_format(p->arena, "%s%u", prefix, number));
}

/* ---- describing tokens ---- */

MsSpan parse_describe(Parser *p, MsToken t) {
  MsSpan s = parse_text(p, t);
  switch (t.kind) {
  case MS_T_Newline:
    return ms_span_of_text("end of line");
  case MS_T_BlockOpen:
    return ms_span_of_text("an unexpected '{'");
  case MS_T_BlockClose:
    return ms_span_of_text("'}'");
  case MS_T_Eof:
    return ms_span_of_text("end of file");
  case MS_T_Name:
    return parse_fmt(p, "name '%S'", s);
  case MS_T_Number:
    return parse_fmt(p, "number %S", s);
  case MS_T_String:
    return parse_fmt(p, "text %S", s);
  default:
    return parse_fmt(p, "'%s'", ms_tok_str((MsTok)t.kind));
  }
}

static MsSpan describe_kind(Parser *p, MsTok k) {
  switch (k) {
  case MS_T_Newline:
    return ms_span_of_text("end of line");
  case MS_T_BlockOpen:
    return ms_span_of_text("'{'");
  case MS_T_BlockClose:
    return ms_span_of_text("'}'");
  case MS_T_Eof:
    return ms_span_of_text("end of file");
  case MS_T_Name:
    return ms_span_of_text("a name");
  case MS_T_Number:
    return ms_span_of_text("a number");
  case MS_T_String:
    return ms_span_of_text("text in double quotes");
  default:
    return parse_fmt(p, "'%s'", ms_tok_str(k));
  }
}

static bool kind_is(const char *kind, const char *spelling) {
  return ms_span_is_text(ms_span_of_text(kind), spelling);
}

static MsSpan need_name_hint(Parser *p, MsToken found) {
  MsSpan found_text = parse_text(p, found);
  MsTok fk = (MsTok)found.kind;
  if (fk == MS_T_SelfKw) {
    return ms_span_of_text("; 'self' is reserved: a method's receiver is implicit, so leave it out of the "
                           "parameter list and write self.field in the body; a method that changes it is declared fn var Type.name(...)");
  }
  if (fk == MS_T_LParen) {
    return ms_span_of_text("; give it a name, e.g. fn add(a Int, b Int) Int { ... }");
  }
  if (ms_span_is_text(found_text, "_")) {
    return ms_span_of_text("; '_' is a reserved word and cannot be used as a name: loops, parameters and "
                           "bindings need a real name such as item, unused or ignored");
  }
  const char *fs = ms_tok_str(fk);
  if (ms_span_is_text(found_text, fs) && found_text.len > 0 && ms_ascii_is_alpha(found_text.ptr[0])) {
    return parse_fmt(p, "; '%S' is a reserved word and cannot be used as a name", found_text);
  }
  return ms_span_of_text("");
}

static MsSpan need_hint(Parser *p, const char *kd, MsToken found) {
  MsSpan found_text = parse_text(p, found);
  MsTok fk = (MsTok)found.kind;
  if (parse_previous(p).kind == MS_T_Question && fk != MS_T_Newline && fk != MS_T_Eof) {
    return ms_span_of_text(TERNARY_HINT);
  }
  if (kind_is(kd, "{")) {
    if (fk == MS_T_Name && ms_span_is_text(found_text, "is")) {
      return ms_span_of_text(IS_HINT);
    }
    if (fk == MS_T_Colon) {
      return ms_span_of_text("; a ':' no longer opens a block: write the body in braces on the same line as its "
                             "header, as in if c { ... } or fn f() Int { ... }");
    }
    return ms_span_of_text("; block headers (fn, if, else, for, while, match, type, enum, interface, test) end "
                           "with '{' on the same line, and the block closes with '}'");
  }
  if (kind_is(kd, ")"))
    return ms_span_of_text("; close the parenthesis, separating items with commas");
  if (kind_is(kd, "]")) {
    if (fk == MS_T_For) {
      return ms_span_of_text("; there are no comprehensions: build the list with map and filter, e.g. "
                             "items.filter(x => x > 0).map(x => x * 2)");
    }
    return ms_span_of_text("; close the bracket, separating items with commas");
  }
  if (kind_is(kd, "}"))
    return ms_span_of_text("; close the block or map with '}'; map entries are separated with commas");
  if (kind_is(kd, "(")) {
    if (fk == MS_T_Lt) {
      return ms_span_of_text("; type parameters use square brackets, e.g. fn identity[T](value T) T { ... }");
    }
    return ms_span_of_text("; a call or parameter list starts with '('");
  }
  if (kind_is(kd, "from")) {
    if (fk == MS_T_Comma) {
      return ms_span_of_text("; to import several names, write import a, b from \"path.ms\", or import (a "
                             "from \"a.ms\", b from \"b.ms\") for several modules");
    }
    return ms_span_of_text("; imports read: import name from \"path.ms\"");
  }
  if (kind_is(kd, "in"))
    return ms_span_of_text("; loops read: for item in items { ... }");
  if (kind_is(kd, "=") && fk == MS_T_Newline) {
    return ms_span_of_text("; every binding needs an initial value, e.g. var count Int = 0");
  }
  if (kind_is(kd, ":=") && fk == MS_T_Newline) {
    return ms_span_of_text("; a binding needs a value: write name := value, or name Type := value; closure "
                           "parameters with a type go in parentheses, as in fn(n Int) Int => n + 1");
  }
  if (kind_is(kd, "NAME")) {
    return need_name_hint(p, found);
  }
  if (kind_is(kd, "NEWLINE"))
    return ms_span_of_text("; end the statement with a line break");
  return ms_span_of_text("");
}

/* ---- failures ---- */

void parse_fail(Parser *p, MsToken t, MsSpan message) {
  MsDiag *d = parse_diag(p, t.pos, message);
  if (t.end.line > 0) {
    d->has_end = true;
    d->end = t.end;
  }
}

void parse_fail_fix_range(Parser *p, MsToken first, MsToken last, MsSpan message, MsSpan replacement) {
  MsDiag *d = parse_diag(p, first.pos, message);
  if (last.end.line > 0) {
    d->has_end = true;
    d->end = last.end;
    d->has_fix = true;
    d->fix_pos = first.pos;
    d->fix_end = last.end;
    d->replacement = replacement;
  }
}

void parse_fail_fix(Parser *p, MsToken t, MsSpan message, MsSpan replacement) {
  parse_fail_fix_range(p, t, t, message, replacement);
}

void parse_fail_word_operator(Parser *p, MsToken first, MsToken last, MsSpan message, const char *word) {
  MsStrBuild builder = ms_strbuild_new();
  if (first.lo > 0 && ms_ascii_is_ident(p->source.ptr[first.lo - 1])) {
    ms_strbuild_append_byte(&builder, ' ');
  }
  ms_strbuild_append_text(&builder, word);
  if (last.hi < p->source.len && ms_ascii_is_ident(p->source.ptr[last.hi])) {
    ms_strbuild_append_byte(&builder, ' ');
  }
  MsSpan replacement = ms_message_from_builder(p->arena, &builder);
  ms_strbuild_free(&builder);
  parse_fail_fix_range(p, first, last, message, replacement);
}

bool parse_doubled_operator(Parser *p, MsToken first) {
  if (first.kind != MS_T_Amp && first.kind != MS_T_Pipe) {
    return false;
  }
  MsToken last = parse_ahead(p, 1);
  if (last.kind != first.kind || last.pos.offset != first.end.offset) {
    return false;
  }
  const bool logical_and = first.kind == MS_T_Amp;
  parse_fail_word_operator(p, first, last,
                           ms_span_of_text(logical_and ? "'&&' is not an operator; write 'and' for logical and"
                                                       : "'||' is not an operator; write 'or' for logical or"),
                           logical_and ? "and" : "or");
  return true;
}

MS_NODISCARD bool parse_need_token(Parser *p, MsTok k, MsToken *out) {
  MsToken t = parse_peek(p);
  if (t.kind == k) {
    p->at++;
    *out = t;
    return true;
  }
  if (p->speculative > 0) {
    return false;
  }
  MsSpan hint = need_hint(p, ms_tok_str(k), t);
  MsSpan dk = describe_kind(p, k);
  MsSpan dt = parse_describe(p, t);
  parse_fail(p, t, parse_fmt(p, "expected %S, found %S%S", dk, dt, hint));
  return false;
}

MS_NODISCARD bool parse_need(Parser *p, MsTok k) {
  MsToken ignored = {0};
  return parse_need_token(p, k, &ignored);
}

MS_NODISCARD bool parse_need_from(Parser *p) {
  MsToken t = parse_peek(p);
  if (t.kind == MS_T_Name && parse_text_is(p, t, "from")) {
    p->at++;
    return true;
  }
  MsSpan dt = parse_describe(p, t);
  parse_fail(p, t, parse_fmt(p, "expected 'from', found %S%S", dt, need_hint(p, "from", t)));
  return false;
}

bool parse_legacy_case_prefix(const Parser *p, MsToken *out) {
  MsToken prefix = parse_peek(p), nx = parse_ahead(p, 1);
  if (prefix.kind != MS_T_Name || !parse_text_is(p, prefix, "case") || nx.kind != MS_T_Name ||
      prefix.pos.line != nx.pos.line) {
    return false;
  }
  prefix.end = nx.pos;
  prefix.hi = nx.lo;
  *out = prefix;
  return true;
}

void parse_newlines(Parser *p) {
  while (parse_take(p, MS_T_Newline)) {
  }
}

MS_NODISCARD bool parse_link(Parser *p, size_t *links) {
  (*links)++;
  if (*links > MS_MAX_CHAIN) {
    parse_fail(p, parse_peek(p),
               parse_fmt(p, "expression chain exceeds %u operators or accesses; split it into named parts",
                         MS_MAX_CHAIN));
    return false;
  }
  return true;
}

MS_NODISCARD bool parse_enter(Parser *p) {
  p->depth++;
  if (p->depth > MS_MAX_NESTING) {
    p->enter_failed = true;
    if (p->speculative > 0) {
      return false;
    }
    parse_fail(p, parse_peek(p),
               parse_fmt(p, "nesting exceeds %u levels; split the expression, type, or block into named parts",
                         MS_MAX_NESTING));
    return false;
  }
  return true;
}

static const char *end_hint(Parser *p, MsToken t) {
  bool prev_new = p->at > 0 && parse_text_is(p, parse_previous(p), "new");
  MsSpan prev_word = p->at > 0 ? parse_text(p, parse_previous(p)) : ms_span_of_text("");
  if (ms_span_is_text(prev_word, "def") && t.kind == MS_T_Name)
    return "; there is no 'def': declare a function with 'fn name(a Int) Int { ... }'";
  if (ms_span_is_text(prev_word, "lambda"))
    return "; there is no 'lambda': write an anonymous function as 'x => x + 1'";
  if (ms_span_is_text(prev_word, "elif"))
    return "; there is no 'elif': write 'else if <condition> { ... }' for a further branch";
  if (t.kind == MS_T_Name && parse_text_is(p, t, "is"))
    return IS_HINT;
  if (t.kind == MS_T_Name && prev_new)
    return "; there is no 'new': construct a value by calling the type, Name(field: value)";
  if (t.kind == MS_T_If)
    return "; there is no inline conditional expression 'a if c else b': write 'if c { a } else { b }', or use an if statement";
  if (p->at > 0 && parse_previous(p).kind == MS_T_Question)
    return TERNARY_HINT;
  if (t.kind == MS_T_Question)
    return "; '?' after a Result call propagates its error, and is not '?\?' or 'c ? a : b': test an nullable with 'if v != null { ... }' or give it a default with 'v or default', chain with 'a?.b', and write a conditional as 'if c { a } else { b }'";
  if (t.kind == MS_T_Comma)
    return "; commas separate items only inside (), [] or {}: put each field, case, or statement on its own line";
  if (t.kind == MS_T_LBrace)
    return "; a '{' here would be a map literal; a block opens after a header, as in if c { ... }";
  return "; put one statement per line, and join operands with an operator or a comma inside brackets";
}

MS_NODISCARD bool parse_end(Parser *p) {
  if (p->inline_statement) {
    if (p->at > 0 && parse_previous(p).kind == MS_T_BlockClose) {
      return true;
    }
    switch (parse_kind(p)) {
    case MS_T_Newline:
    case MS_T_Comma:
    case MS_T_RParen:
    case MS_T_RBracket:
    case MS_T_RBrace:
    case MS_T_BlockClose:
      return true;
    default:
      break;
    }
    MsToken t = parse_peek(p);
    MsSpan dt = parse_describe(p, t);
    const char *is = (t.kind == MS_T_Name && parse_text_is(p, t, "is")) ? IS_HINT : "";
    parse_fail(p, t,
               parse_fmt(p,
                         "expected end of expression, found %S; '=>' takes one expression; for more "
                         "statements, write the body in braces%s",
                         dt, is));
    return false;
  }
  if (parse_take(p, MS_T_Newline)) {
    parse_newlines(p);
    return true;
  }
  if (parse_kind(p) == MS_T_BlockClose || (p->at > 0 && parse_previous(p).kind == MS_T_BlockClose)) {
    return true;
  }
  MsToken t = parse_peek(p);
  if (parse_doubled_operator(p, t)) {
    return false;
  }
  if (t.kind == MS_T_Arrow) {
    parse_fail(p, t, ms_span_of_text("there is no '->'; a closure is written x => x + 1"));
    return false;
  }
  parse_fail(p, t, parse_fmt(p, "expected end of statement, found %S%s", parse_describe(p, t), end_hint(p, t)));
  return false;
}

/* ---- node construction and balanced delimiter lookahead ---- */

MsExpr *parse_mk(Parser *p, MsPos pos, MsExprKind k) {
  MsExpr *e = MS_ARENA_NEW(p->arena, MsExpr);
  e->id = parse_new_id(p);
  e->pos = pos;
  e->end = p->at > 0 ? parse_previous(p).end : pos;
  e->kind = (uint8_t)k;
  return e;
}

MsExpr *parse_mk_name(Parser *p, MsPos pos, MsName name) {
  MsExpr *e = parse_mk(p, pos, MS_E_NAME);
  e->u.sym = name;
  return e;
}

MsExpr *parse_mk_member(Parser *p, MsPos pos, MsExpr *left, MsName name) {
  MsExpr *e = parse_mk(p, pos, MS_E_MEMBER);
  e->u.member.left = left;
  e->u.member.name = name;
  return e;
}

MsExpr *parse_mk_call(Parser *p, MsPos pos, MsExpr *callee, MsArg *args, uint32_t nargs) {
  MsExpr *e = parse_mk(p, pos, MS_E_CALL);
  e->u.call.callee = callee;
  e->u.call.args.ptr = args;
  e->u.call.args.len = nargs;
  return e;
}

MsTypeRef *parse_mk_named_type(Parser *p, MsPos pos, MsName name, MsTypeRefs args) {
  MsTypeRef *t = MS_ARENA_NEW(p->arena, MsTypeRef);
  t->id = parse_new_id(p);
  t->pos = pos;
  t->kind = MS_TYPE_NAMED;
  t->name = name;
  t->args = args;
  return t;
}

MsParam *parse_mk_param(Parser *p, MsPos pos, MsName name, MsTypeRef *ty, MsExpr *def, bool is_mutable,
                        bool moving) {
  MsParam *m = MS_ARENA_NEW(p->arena, MsParam);
  m->id = parse_new_id(p);
  m->pos = pos;
  m->name = name;
  m->ty = ty;
  m->def = def;
  m->is_mutable = is_mutable;
  m->moving = moving;
  return m;
}

bool parse_balanced_followed_by(const Parser *p, size_t open_at, MsTok next_kind) {
  size_t depth = 0;
  for (size_t i = open_at; i < p->ntokens; i++) {
    MsTok k = (MsTok)p->tokens[i].kind;
    if (k == MS_T_LParen || k == MS_T_LBracket || k == MS_T_LBrace) {
      depth++;
    } else if (k == MS_T_RParen || k == MS_T_RBracket || k == MS_T_RBrace) {
      if (depth == 0) {
        return false;
      }
      if (--depth == 0) {
        return i + 1 < p->ntokens && p->tokens[i + 1].kind == next_kind;
      }
    } else if (k == MS_T_Newline || k == MS_T_Eof) {
      return false;
    }
  }
  return false;
}

/* ---- type-bracket map, operator table, and foreign declaration table ---- */

static bool type_token(MsTok k) {
  switch (k) {
  case MS_T_Name:
  case MS_T_Dot:
  case MS_T_LBracket:
  case MS_T_RBracket:
  case MS_T_Comma:
  case MS_T_Question:
  case MS_T_Bang:
  case MS_T_Fn:
  case MS_T_Var:
  case MS_T_LParen:
  case MS_T_RParen:
    return true;
  default:
    return false;
  }
}

typedef struct OpenBracket {
  size_t at;
  bool ok;
} OpenBracket;

MS_LIST_DEFINE(OpenList, open_list, OpenBracket)

uint64_t *parse_compute_type_brackets(MsArena *arena, const MsToken *tokens, size_t count) {
  size_t words = (count + 63) / 64;
  uint64_t *bits = MS_ARENA_NEW_ARRAY(arena, uint64_t, words ? words : 1);
  OpenList open = {0};
  for (size_t at = 0; at < count; at++) {
    MsTok kind = (MsTok)tokens[at].kind;
    if (kind == MS_T_LBracket) {
      open_list_push(&open, (OpenBracket){at, true});
    } else if (kind == MS_T_RBracket) {
      OpenBracket closed;
      if (open_list_pop(&open, &closed)) {
        if (closed.ok) {
          bits[closed.at / 64] |= (uint64_t)1 << (closed.at % 64);
        }
        if (open.len != 0) {
          open_list_last(&open)->ok &= closed.ok;
        }
      }
    } else if (!type_token(kind) && open.len != 0) {
      open_list_last(&open)->ok = false;
    }
  }
  open_list_free(&open);
  return bits;
}

typedef struct BinOpInfo {
  MsTok tok;
  uint8_t prec;
  bool arith;
  const char *str;
} BinOpInfo;

static const BinOpInfo BIN_OPS[] = {
    [MS_B_OR] = {MS_T_Or, 1, false, "or"},         [MS_B_AND] = {MS_T_And, 2, false, "and"},
    [MS_B_EQ] = {MS_T_EqEq, 4, false, "=="},       [MS_B_NE] = {MS_T_NotEq, 4, false, "!="},
    [MS_B_LT] = {MS_T_Lt, 4, false, "<"},          [MS_B_GT] = {MS_T_Gt, 4, false, ">"},
    [MS_B_LE] = {MS_T_Le, 4, false, "<="},         [MS_B_GE] = {MS_T_Ge, 4, false, ">="},
    [MS_B_ADD] = {MS_T_Plus, 10, true, "+"},       [MS_B_SUB] = {MS_T_Minus, 10, true, "-"},
    [MS_B_MUL] = {MS_T_Star, 11, true, "*"},       [MS_B_DIV] = {MS_T_Slash, 11, true, "/"},
    [MS_B_REM] = {MS_T_Percent, 11, true, "%"},    [MS_B_BITAND] = {MS_T_Amp, 8, true, "&"},
    [MS_B_BITOR] = {MS_T_Pipe, 6, true, "|"},      [MS_B_BITXOR] = {MS_T_Caret, 7, true, "^"},
    [MS_B_SHL] = {MS_T_Shl, 9, true, "<<"},        [MS_B_SHR] = {MS_T_Shr, 9, true, ">>"},
    [MS_B_USHR] = {MS_T_Ushr, 9, true, ">>>"},
};

bool parse_binary_op(MsTok k, MsBinaryOp *op) {
  for (size_t i = 0; i < MS_COUNT_OF(BIN_OPS); i++) {
    if (BIN_OPS[i].tok == k) {
      *op = (MsBinaryOp)i;
      return true;
    }
  }
  return false;
}

bool parse_arith_op(MsTok k, MsBinaryOp *op) {
  MsBinaryOp tmp;
  if (parse_binary_op(k, &tmp) && BIN_OPS[tmp].arith) {
    *op = tmp;
    return true;
  }
  return false;
}

const char *ms_unary_str(MsUnaryOp op) {
  static const char *const s[] = {"not", "-", "+", "try", "~"};
  return op < MS_COUNT_OF(s) ? s[op] : "try";
}

const char *ms_binary_str(MsBinaryOp op) {
  return BIN_OPS[op].str;
}

int ms_binary_precedence(MsBinaryOp op) {
  return BIN_OPS[op].prec;
}

bool parse_foreign_declaration(Parser *p, MsToken t, MsSpan *message, const char **replacement) {
  if (t.kind == MS_T_Var) {
    *message = ms_span_of_text("module level holds only constants (NAME := value); keep mutable state in a "
                               "'var' inside a fn, or in a field of a type");
    *replacement = NULL;
    return true;
  }
  if (t.kind != MS_T_Name) {
    return false;
  }
  static const struct {
    const char *words[9];
    const char *rep;
    const char *advice;
  } rules[] = {
      {{"function", "def", "func", "fun", "sub"},
       "fn",
       "declare a function as 'fn name(a Int) Int { ... }' with the result type after the parameters"},
      {{"class", "struct", "record", "data"},
       "type",
       "declare a type with 'type Name { ... }' and 'field Type' lines, then add methods as 'fn Name.method(...)' after it"},
      {{"union", "variant", "sealed"},
       "enum",
       "declare an enum with 'enum Name { ... }' and one 'Variant' or 'Variant(field Type)' line each"},
      {{"trait", "protocol", "abstract"},
       "interface",
       "declare a contract with 'interface Name { ... }' and method signatures, then give a type methods that match it, 'fn Type.operation(...)'"},
      {{"const", "val", "final", "let"},
       NULL,
       "write 'NAME := value' (or 'NAME: Type := value') for a module constant"},
      {{"pub", "public"},
       "export",
       "write 'export' before the declaration to make it visible to other modules"},
      {{"use", "require", "include", "using", "from"},
       "import",
       "imports read: import name from \"path.ms\""},
      {{"static", "private", "internal", "async", "extern", "package", "namespace", "module"},
       NULL,
       "there is no such modifier; top level holds only import, fn, type, enum, interface, and test, constants (NAME := value), optionally prefixed by export"},
  };
  MsSpan w = parse_text(p, t);
  for (size_t i = 0; i < MS_COUNT_OF(rules); i++) {
    for (size_t j = 0; rules[i].words[j] != NULL; j++) {
      if (ms_span_is_text(w, rules[i].words[j])) {
        *message = parse_fmt(p, "'%S' is not a Manuscript declaration keyword; %s", w, rules[i].advice);
        *replacement = rules[i].rep;
        return true;
      }
    }
  }
  return false;
}
