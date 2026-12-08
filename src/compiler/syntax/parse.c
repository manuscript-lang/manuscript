/* Owns parser core primitives/tables, imports, and entry points. */
#include "base/sort.h"
#include "compiler/syntax/parse_internal.h"

MS_LIST_DEFINE(ImportList, import_list, MsImport)
MS_LIST_DEFINE(DeclList, decl_list, MsDecl *)
typedef struct OpenBracket {
  size_t at;
  bool ok;
} OpenBracket;
MS_LIST_DEFINE(OpenList, open_list, OpenBracket)

const char PARSE_HIDDEN_ITEM[] = "for item";

static const char IS_HINT[] = "; there is no 'is' operator: write '==' to compare values, or 'match value { ... }' "
                              "to test which alternative a value is";
static const char TERNARY_HINT[] =
    "; there is no 'c ? a : b': a postfix '?' passes an error or null on; choose with if c { a } else { b }";

/* ---- failure, checkpoint, and scratch helpers ---- */

MsDiag *parse_diag(Parser *p, MsPos pos, MsSpan message) {
  *p->diag = (MsDiag){.pos = pos, .message = message};
  return p->diag;
}

Checkpoint parse_checkpoint_take(const Parser *p) {
  return (Checkpoint){.scratch = p->scratch->len,
                      .bytes = p->bytes->len,
                      .depth = p->depth,
                      .inline_statement = p->inline_statement,
                      .inline_return = p->inline_return};
}

void parse_checkpoint_restore(Parser *p, const Checkpoint *c) {
  p->scratch->len = c->scratch;
  p->bytes->len = c->bytes;
  p->inline_statement = c->inline_statement;
  p->inline_return = c->inline_return;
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

/* ---- describing tokens and failures ---- */

MsSpan parse_describe(Parser *p, MsToken t) {
  MsSpan s = parse_text(p, t);
  switch (t.kind) {
  case MS_T_Newline: return ms_span_of_text("end of line");
  case MS_T_BlockOpen: return ms_span_of_text("an unexpected '{'");
  case MS_T_BlockClose: return ms_span_of_text("'}'");
  case MS_T_Eof: return ms_span_of_text("end of file");
  case MS_T_Name: return parse_fmt(p, "name '%S'", s);
  case MS_T_Number: return parse_fmt(p, "number %S", s);
  case MS_T_String: return parse_fmt(p, "text %S", s);
  default: return parse_fmt(p, "'%s'", ms_tok_str((MsTok)t.kind));
  }
}

static MsSpan describe_kind(Parser *p, MsTok k) {
  switch (k) {
  case MS_T_Newline: return ms_span_of_text("end of line");
  case MS_T_BlockOpen: return ms_span_of_text("'{'");
  case MS_T_BlockClose: return ms_span_of_text("'}'");
  case MS_T_Eof: return ms_span_of_text("end of file");
  case MS_T_Name: return ms_span_of_text("a name");
  case MS_T_Number: return ms_span_of_text("a number");
  case MS_T_String: return ms_span_of_text("text in double quotes");
  default: return parse_fmt(p, "'%s'", ms_tok_str(k));
  }
}

static bool kind_is(const char *kind, const char *spelling) { return ms_span_is_text(ms_span_of_text(kind), spelling); }

static MsSpan need_hint(Parser *p, const char *kd, MsToken found) {
  MsTok fk = (MsTok)found.kind;
  if (parse_previous(p).kind == MS_T_Question && fk != MS_T_Newline && fk != MS_T_Eof) {
    return ms_span_of_text(TERNARY_HINT);
  }
  if (kind_is(kd, "{") && fk == MS_T_Name && parse_text_is(p, found, "is")) {
    return ms_span_of_text(IS_HINT);
  }
  if (kind_is(kd, "NAME")) {
    MsSpan ft = parse_text(p, found);
    if (fk == MS_T_SelfKw) {
      return ms_span_of_text("; 'self' is reserved: a method's receiver is implicit, so leave it out of the "
                             "parameter list and write self.field in the body; a method that changes it is declared fn var Type.name(...)");
    }
    if (fk == MS_T_LParen) {
      return ms_span_of_text("; give it a name, e.g. fn add(a Int, b Int) Int { ... }");
    }
    if (ms_span_is_text(ft, "_")) {
      return ms_span_of_text("; '_' is a reserved word and cannot be used as a name: loops, parameters and "
                             "bindings need a real name such as item, unused or ignored");
    }
    if (ms_span_is_text(ft, ms_tok_str(fk)) && ft.len > 0 && ms_ascii_is_alpha(ft.ptr[0])) {
      return parse_fmt(p, "; '%S' is a reserved word and cannot be used as a name", ft);
    }
    return ms_span_of_text("");
  }
  static const struct {
    const char *kd;
    int found;
    const char *msg;
  } hints[] = {
      {"{", MS_T_Colon,
       "; a ':' no longer opens a block: write the body in braces on the same line as its header, as in if c { ... } or fn f() Int { ... }"},
      {"{", -1,
       "; block headers (fn, if, else, for, while, match, type, enum, interface, test) end with '{' on the same line, and the block closes with '}'"},
      {")", -1, "; close the parenthesis, separating items with commas"},
      {"]", MS_T_For,
       "; there are no comprehensions: build the list with map and filter, e.g. items.filter(x => x > 0).map(x => x * 2)"},
      {"]", -1, "; close the bracket, separating items with commas"},
      {"}", -1, "; close the block or map with '}'; map entries are separated with commas"},
      {"(", MS_T_Lt, "; type parameters use square brackets, e.g. fn identity[T](value T) T { ... }"},
      {"(", -1, "; a call or parameter list starts with '('"},
      {"from", MS_T_Comma,
       "; to import several names, write import a, b from \"path.ms\", or import (a from \"a.ms\", b from \"b.ms\") for several modules"},
      {"from", -1, "; imports read: import name from \"path.ms\""},
      {"in", -1, "; loops read: for item in items { ... }"},
      {"=", MS_T_Newline, "; every binding needs an initial value, e.g. var count Int = 0"},
      {":=", MS_T_Newline,
       "; a binding needs a value: write name := value, or name Type := value; closure parameters with a type go in parentheses, as in fn(n Int) Int => n + 1"},
      {"NEWLINE", -1, "; end the statement with a line break"},
  };
  for (size_t i = 0; i < MS_COUNT_OF(hints); i++) {
    if (kind_is(kd, hints[i].kd) && (hints[i].found < 0 || hints[i].found == (int)fk)) {
      return ms_span_of_text(hints[i].msg);
    }
  }
  return ms_span_of_text("");
}

bool parse_fail(Parser *p, MsToken t, MsSpan message) {
  MsDiag *d = parse_diag(p, t.pos, message);
  if (t.end.line > 0) {
    d->has_end = true;
    d->end = t.end;
  }
  return false;
}

bool parse_fail_fix_range(Parser *p, MsToken first, MsToken last, MsSpan message, MsSpan replacement) {
  MsDiag *d = parse_diag(p, first.pos, message);
  if (last.end.line > 0) {
    d->has_end = d->has_fix = true;
    d->end = d->fix_end = last.end;
    d->fix_pos = first.pos;
    d->replacement = replacement;
  }
  return false;
}

bool parse_fail_fix(Parser *p, MsToken t, MsSpan message, MsSpan replacement) {
  return parse_fail_fix_range(p, t, t, message, replacement);
}

bool parse_fail_word_operator(Parser *p, MsToken first, MsToken last, MsSpan message, const char *word) {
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
  return parse_fail_fix_range(p, first, last, message, replacement);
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
  (void)parse_fail_word_operator(p, first, last,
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
  return parse_fail(p, t, parse_fmt(p, "expected %S, found %S%S", describe_kind(p, k), parse_describe(p, t),
                                    need_hint(p, ms_tok_str(k), t)));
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
  return parse_fail(p, t, parse_fmt(p, "expected 'from', found %S%S", parse_describe(p, t), need_hint(p, "from", t)));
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
  if (++(*links) > MS_MAX_CHAIN) {
    return parse_fail(p, parse_peek(p),
                      parse_fmt(p, "expression chain exceeds %u operators or accesses; split it into named parts",
                                MS_MAX_CHAIN));
  }
  return true;
}

MS_NODISCARD bool parse_enter(Parser *p) {
  if (++p->depth > MS_MAX_NESTING) {
    p->enter_failed = true;
    return p->speculative > 0
               ? false
               : parse_fail(p, parse_peek(p),
                            parse_fmt(p, "nesting exceeds %u levels; split the expression, type, or block into named parts",
                                      MS_MAX_NESTING));
  }
  return true;
}

static const char *end_hint(Parser *p, MsToken t) {
  MsSpan prev_word = p->at > 0 ? parse_text(p, parse_previous(p)) : ms_span_of_text("");
  if (ms_span_is_text(prev_word, "def") && t.kind == MS_T_Name)
    return "; there is no 'def': declare a function with 'fn name(a Int) Int { ... }'";
  if (ms_span_is_text(prev_word, "lambda"))
    return "; there is no 'lambda': write an anonymous function as 'x => x + 1'";
  if (ms_span_is_text(prev_word, "elif"))
    return "; there is no 'elif': write 'else if <condition> { ... }' for a further branch";
  if (t.kind == MS_T_Name && parse_text_is(p, t, "is"))
    return IS_HINT;
  if (t.kind == MS_T_Name && p->at > 0 && parse_text_is(p, parse_previous(p), "new"))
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
    case MS_T_BlockClose: return true;
    default: break;
    }
    MsToken t = parse_peek(p);
    const char *is = (t.kind == MS_T_Name && parse_text_is(p, t, "is")) ? IS_HINT : "";
    return parse_fail(p, t,
                      parse_fmt(p,
                                "expected end of expression, found %S; '=>' takes one expression; for more "
                                "statements, write the body in braces%s",
                                parse_describe(p, t), is));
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
    return parse_fail(p, t, ms_span_of_text("there is no '->'; a closure is written x => x + 1"));
  }
  return parse_fail(p, t, parse_fmt(p, "expected end of statement, found %S%s", parse_describe(p, t), end_hint(p, t)));
}

/* ---- AST constructors and tables ---- */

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
  *t = (MsTypeRef){.id = parse_new_id(p), .pos = pos, .kind = MS_TYPE_NAMED, .name = name, .args = args};
  return t;
}

MsParam *parse_mk_param(Parser *p, MsPos pos, MsName name, MsTypeRef *ty, MsExpr *def, bool is_mutable,
                        bool moving) {
  MsParam *m = MS_ARENA_NEW(p->arena, MsParam);
  *m = (MsParam){.id = parse_new_id(p), .pos = pos, .name = name, .ty = ty, .def = def, .is_mutable = is_mutable, .moving = moving};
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
    } else if ((ms_tok_meta[kind].flags & MS_TF_TYPE) == 0 && open.len != 0) {
      open_list_last(&open)->ok = false;
    }
  }
  open_list_free(&open);
  return bits;
}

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
    const char *words[9], *rep, *advice;
  } rules[] = {
      {{"function", "def", "func", "fun", "sub"}, "fn",
       "declare a function as 'fn name(a Int) Int { ... }' with the result type after the parameters"},
      {{"class", "struct", "record", "data"}, "type",
       "declare a type with 'type Name { ... }' and 'field Type' lines, then add methods as 'fn Name.method(...)' after it"},
      {{"union", "variant", "sealed"}, "enum",
       "declare an enum with 'enum Name { ... }' and one 'Variant' or 'Variant(field Type)' line each"},
      {{"trait", "protocol", "abstract"}, "interface",
       "declare a contract with 'interface Name { ... }' and method signatures, then give a type methods that match it, 'fn Type.operation(...)'"},
      {{"const", "val", "final", "let"}, NULL,
       "write 'NAME := value' (or 'NAME: Type := value') for a module constant"},
      {{"pub", "public"}, "export",
       "write 'export' before the declaration to make it visible to other modules"},
      {{"use", "require", "include", "using", "from"}, "import", "imports read: import name from \"path.ms\""},
      {{"static", "private", "internal", "async", "extern", "package", "namespace", "module"}, NULL,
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

bool parse_plain_text(TextParts parts, MsSpan *out) {
  if (parts.len == 1 && parts.ptr[0].expr == NULL) {
    *out = parts.ptr[0].lit;
    return true;
  }
  return false;
}

MS_NODISCARD bool parse_single_line(Parser *p, MsToken token, const char *what) {
  MsSpan full = parse_text(p, token);
  if (ms_span_starts_with_text(full, "\"\"\"") || ms_span_starts_with_text(full, "r\"\"\"")) {
    return parse_fail(p, token, parse_fmt(p, "%s are one-line text; write them with a single pair of quotes", what));
  }
  return true;
}

MS_NODISCARD bool parse_need_immutable_bind(Parser *p) {
  if (parse_kind(p) == MS_T_Assign) {
    return parse_fail_fix(p, parse_peek(p),
                          ms_span_of_text("an immutable binding uses ':=' after its type: write 'x Type := value'; "
                                          "'=' binds only after 'var'"),
                          ms_span_of_text(":="));
  }
  return parse_need(p, MS_T_ColonAssign);
}

/* ---- imports, module loop, and entry points ---- */

typedef struct ImportName {
  MsToken name, local;
} ImportName;

MS_NODISCARD static bool import_statement(Parser *p, ImportList *imports) {
  MsPos pos = parse_previous(p).pos;
  if (parse_kind(p) == MS_T_Star) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("namespace and wildcard imports are unsupported; import individual exports "
                                      "with 'import Name, OtherName from \"./module.ms\"'"));
  }
  if (parse_kind(p) == MS_T_LBrace || parse_kind(p) == MS_T_BlockOpen) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("imports take no braces; write 'import a, b from \"path.ms\"', or 'import (a, "
                                      "b) from \"path.ms\"' to wrap across lines"));
  }
  bool wrapped = parse_take(p, MS_T_LParen);
  for (;;) {
    size_t m = parse_mark(p);
    for (;;) {
      ImportName n = {0};
      if (!parse_need_token(p, MS_T_Name, &n.name))
        return false;
      n.local = n.name;
      if (parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "as")) {
        (void)parse_next(p);
        if (!parse_need_token(p, MS_T_Name, &n.local))
          return false;
      }
      parse_push(p, &n, sizeof n);
      if (!parse_take(p, MS_T_Comma) || (wrapped && parse_kind(p) == MS_T_RParen)) {
        break;
      }
    }
    uint32_t n = 0;
    ImportName *names = parse_finish(p, m, &n, sizeof(ImportName), _Alignof(ImportName));
    bool close_after = wrapped && parse_kind(p) == MS_T_RParen;
    if (close_after && !parse_need(p, MS_T_RParen))
      return false;
    MsToken path_tok = {0};
    TextParts parts = {0};
    MsSpan path = {0};
    if (!parse_need_from(p) || !parse_need_token(p, MS_T_String, &path_tok) ||
        !parse_single_line(p, path_tok, "import paths") || !parse_text_parts_of(p, path_tok, &parts))
      return false;
    if (!parse_plain_text(parts, &path)) {
      return parse_fail(p, path_tok,
                        ms_span_of_text("import paths cannot interpolate; write the path as plain text without {…}"));
    }
    MsPos clause = names[0].name.pos;
    for (uint32_t i = 0; i < n; i++) {
      import_list_push(imports, ((MsImport){.id = parse_new_id(p),
                                            .pos = pos,
                                            .clause = clause,
                                            .name_pos = names[i].name.pos,
                                            .name = parse_sym(p, names[i].name),
                                            .local_pos = names[i].local.pos,
                                            .local = parse_sym(p, names[i].local),
                                            .path = path}));
    }
    if (!wrapped || close_after)
      break;
    if (parse_list_stop(p, MS_T_RParen)) {
      if (!parse_need(p, MS_T_RParen))
        return false;
      break;
    }
  }
  return parse_end(p);
}

MS_NODISCARD static bool parse_module(Parser *p, ImportList *imports, DeclList *decls) {
  while (parse_kind(p) != MS_T_Eof) {
    parse_newlines(p);
    if (parse_kind(p) == MS_T_Eof) {
      break;
    }
    if (parse_take(p, MS_T_Import)) {
      if (!import_statement(p, imports)) {
        return false;
      }
      continue;
    }
    if (parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "from") &&
        parse_ahead(p, 1).kind == MS_T_String) {
      return parse_fail(p, parse_peek(p), ms_span_of_text("imports read: import name, other from \"path.ms\""));
    }
    MsToken export_tok = parse_peek(p);
    bool exported = parse_take(p, MS_T_Export);
    MsDecl *d = NULL;
    if (!parse_declaration(p, &d)) {
      return false;
    }
    if (exported && (d->kind == MS_D_IMPL || d->kind == MS_D_TEST)) {
      return parse_fail(
          p, export_tok,
          ms_span_of_text("only types, enums, interfaces, and named functions can be exported; remove "
                          "'export' before this method, test, or bench (a method is exported with its type)"));
    }
    d->is_exported = exported;
    decl_list_push(decls, d);
  }
  return true;
}

static bool is_import_keyword_at(MsSpan source, size_t at) {
  if (at + 6 > source.len || (at > 0 && ms_ascii_is_ident(source.ptr[at - 1])) ||
      __builtin_memcmp(source.ptr + at, "import", 6) != 0) {
    return false;
  }
  if (at + 6 == source.len) {
    return true;
  }
  const uint8_t next = source.ptr[at + 6];
  return next == ' ' || next == '\t' || next == '(' || next == '"' || next == '\r' || next == '\n';
}

bool ms_parse_imports_only(MsArena *arena, MsNames *names, MsSpan source, MsModule *out) {
  size_t pos = 0;
  int paren = 0;
  bool in_import = false;
  while (pos < source.len) {
    const size_t line_start = pos;
    size_t line_end = pos;
    while (line_end < source.len && source.ptr[line_end] != '\n') {
      line_end++;
    }
    const size_t next_line = line_end < source.len ? line_end + 1 : line_end;
    size_t p = line_start;
    while (p < line_end && (source.ptr[p] == ' ' || source.ptr[p] == '\t' || source.ptr[p] == '\r')) {
      p++;
    }
    if (!in_import) {
      if (p == line_end || (p + 1 < line_end && source.ptr[p] == '/' && source.ptr[p + 1] == '/')) {
        pos = next_line;
        continue;
      }
      if (!is_import_keyword_at(source, p)) {
        break;
      }
      in_import = true;
    }
    bool in_str = false;
    for (size_t i = p; i < line_end; i++) {
      const uint8_t c = source.ptr[i];
      if (in_str) {
        if (c == '\\' && i + 1 < line_end) {
          i++;
        } else if (c == '"') {
          in_str = false;
        }
      } else if (c == '/' && i + 1 < line_end && source.ptr[i + 1] == '/') {
        break;
      } else if (c == '"') {
        in_str = true;
      } else if (c == '(') {
        paren++;
      } else if (c == ')' && paren > 0) {
        paren--;
      }
    }
    if (in_str) {
      return false;
    }
    pos = next_line;
    if (paren == 0) {
      in_import = false;
    }
  }
  if (in_import || paren != 0) {
    return false;
  }
  for (size_t scan = pos; scan + 6 <= source.len;) {
    const uint8_t *hit = __builtin_memchr(source.ptr + scan, 'i', source.len - scan - 5);
    if (hit == NULL) {
      break;
    }
    const size_t at = (size_t)(hit - source.ptr);
    if (is_import_keyword_at(source, at)) {
      return false;
    }
    scan = at + 1;
  }
  MsDiag diag = {0};
  return ms_parse(arena, names, ms_span_of(source.ptr, pos), out, &diag) && out->ndecls == 0;
}

static int64_t compare_ranges(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsBodyRange *a = (const MsBodyRange *)(const void *)left;
  const MsBodyRange *b = (const MsBodyRange *)(const void *)right;
  if (a->start != b->start) {
    return a->start < b->start ? -1 : 1;
  }
  return a->first_id < b->first_id ? -1 : a->first_id > b->first_id;
}

typedef struct ParseStacks {
  ScratchList scratch, bytes;
  OffsetList redundant;
} ParseStacks;

static void init_parser(Parser *p, ParseStacks *st, MsArena *arena, MsNames *names, const MsLexed *lexed,
                        uint32_t next_id, MsDiag *diag) {
  *st = (ParseStacks){0};
  *p = (Parser){.arena = arena,
                .names = names,
                .source = lexed->source,
                .tokens = lexed->tokens,
                .ntokens = lexed->ntokens,
                .bounds = &lexed->bounds,
                .type_brackets = parse_compute_type_brackets(arena, lexed->tokens, lexed->ntokens),
                .scratch = &st->scratch,
                .bytes = &st->bytes,
                .redundant_error = &st->redundant,
                .next_id = next_id,
                .diag = diag};
}

static void free_stacks(ParseStacks *st) {
  scratch_list_free(&st->scratch);
  scratch_list_free(&st->bytes);
  offset_list_free(&st->redundant);
}

static bool parse_file(MsArena *arena, MsNames *names, MsSpan source, MsChunk chunk, const MsBodyRange *lazy,
                       size_t nlazy, BodyList *log, MsModule *out, MsDiag *diag) {
  *out = (MsModule){0};
  MsSpan text = source;
  if (nlazy != 0) {
    uint8_t *blank = ms_arena_alloc(arena, source.len, 1);
    __builtin_memcpy(blank, source.ptr, source.len);
    for (size_t at = 0; at < nlazy; at++) {
      const MsBodyRange *range = &lazy[at];
      for (uint32_t byte = range->start; byte < range->end; byte++) {
        if (blank[byte] != '\n' && blank[byte] != '\r') {
          blank[byte] = ' ';
        }
      }
      blank[range->start] = '{';
      blank[range->end - 1] = '}';
    }
    text = ms_span_of(blank, source.len);
  }
  MsLexed lexed;
  if (!ms_lex_at(arena, text, chunk.base_offset, chunk.base_line, &lexed, diag)) {
    return false;
  }
  ParseStacks st;
  Parser p;
  init_parser(&p, &st, arena, names, &lexed, chunk.first_id, diag);
  p.lazy = lazy;
  p.nlazy = nlazy;
  p.log = log;
  ImportList imports = {0};
  DeclList decls = {0};
  bool ok = parse_module(&p, &imports, &decls);
  if (ok) {
    out->nimports = (uint32_t)imports.len;
    out->imports = ms_lex_copy_out(arena, imports.ptr, imports.len, sizeof(MsImport), _Alignof(MsImport));
    out->ndecls = (uint32_t)decls.len;
    out->decls = ms_lex_copy_out(arena, decls.ptr, decls.len, sizeof(MsDecl *), _Alignof(MsDecl *));
    out->node_count = p.next_id;
    out->nredundant_error = (uint32_t)st.redundant.len;
    out->redundant_error = ms_lex_copy_out(arena, st.redundant.ptr, st.redundant.len, sizeof(MsOffsetRange),
                                           _Alignof(MsOffsetRange));
  }
  free_stacks(&st);
  import_list_free(&imports);
  decl_list_free(&decls);
  return ok;
}

bool ms_parse(MsArena *arena, MsNames *names, MsSpan source, MsModule *out, MsDiag *diag) {
  return parse_file(arena, names, source, (MsChunk){0}, NULL, 0, NULL, out, diag);
}

bool ms_parse_chunk(MsArena *arena, MsNames *names, MsSpan source, MsChunk chunk, MsModule *out, MsDiag *diag) {
  return parse_file(arena, names, source, chunk, NULL, 0, NULL, out, diag);
}

bool ms_parse_bodies(MsArena *arena, MsNames *names, MsSpan source, const MsBodyRange *lazy, size_t nlazy,
                     MsBodyRange **log, size_t *nlog, MsModule *module, MsDiag *diag) {
  BodyList seen = {0};
  const bool ok = parse_file(arena, names, source, (MsChunk){0}, lazy, nlazy, log != NULL ? &seen : NULL, module, diag);
  if (ok && log != NULL) {
    size_t kept = 0;
    ms_sort((uint8_t *)seen.ptr, seen.len, sizeof(MsBodyRange), compare_ranges, NULL);
    for (size_t at = 0; at < seen.len; at++) {
      if (at + 1 < seen.len && seen.ptr[at + 1].start == seen.ptr[at].start) {
        continue;
      }
      seen.ptr[kept++] = seen.ptr[at];
    }
    *log = ms_lex_copy_out(arena, seen.ptr, kept, sizeof(MsBodyRange), _Alignof(MsBodyRange));
    *nlog = kept;
  }
  body_list_free(&seen);
  return ok;
}

bool ms_parse_body(MsArena *arena, MsNames *names, MsSpan source, MsBodyRange range, MsStmts *out, MsDiag *diag) {
  uint32_t from = range.start;
  while (from > 0 && source.ptr[from - 1] != '\n') {
    from--;
  }
  const size_t pad = range.start - from;
  uint8_t *buffer = ms_arena_alloc(arena, pad + (range.end - range.start), 1);
  __builtin_memset(buffer, ' ', pad);
  __builtin_memcpy(buffer + pad, source.ptr + range.start, range.end - range.start);
  MsLexed lexed;
  if (!ms_lex_at(arena, ms_span_of(buffer, pad + (range.end - range.start)), from, range.line, &lexed, diag)) {
    return false;
  }
  ParseStacks st;
  Parser p;
  init_parser(&p, &st, arena, names, &lexed, range.first_id, diag);
  while (p.at < p.ntokens && p.tokens[p.at].pos.offset < range.start) {
    p.at++;
  }
  bool ok = parse_statement_suite(&p, false, true, out);
  if (ok && p.next_id != range.end_id) {
    ok = parse_fail(&p, parse_peek(&p), ms_span_of_text("the bundled standard library's body index is stale"));
  }
  free_stacks(&st);
  return ok;
}
