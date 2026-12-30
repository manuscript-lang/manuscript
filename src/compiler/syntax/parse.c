/* Owns parser core primitives, diagnostics, text/interpolation decoding, imports, and entry points. */
#include "base/sort.h"
#include "compiler/syntax/parse_internal.h"
#include "compiler/syntax/walk.h"

MS_LIST_DEFINE(ImportList, import_list, MsImport)
MS_LIST_DEFINE(DeclList, decl_list, MsDecl *)
typedef struct OpenBracket { size_t at; bool ok; } OpenBracket;
MS_LIST_DEFINE(OpenList, open_list, OpenBracket)

static const char IS_HINT[] = "; there is no 'is' operator: write '==' to compare values, or 'match value { ... }' to test which alternative a value is";
static const char TERNARY_HINT[] = "; there is no 'c ? a : b': a postfix '?' passes an error or null on; choose with if c { a } else { b }";

/* ---- checkpoint, scratch, and token description ---- */

Checkpoint parse_checkpoint_take(const Parser *p) { return (Checkpoint){p->scratch->len, p->bytes->len, p->depth, p->inline_statement, p->inline_return}; }
void parse_checkpoint_restore(Parser *p, const Checkpoint *c) {
  p->scratch->len = c->scratch; p->bytes->len = c->bytes; p->inline_statement = c->inline_statement;
  p->inline_return = c->inline_return; p->depth = c->depth + (p->enter_failed ? 1 : 0); p->enter_failed = false;
}

void *parse_finish(Parser *p, size_t m, uint32_t *len, size_t size, size_t align) {
  const size_t bytes = p->scratch->len - m;
  *len = (uint32_t)(bytes / size);
  void *out = ms_arena_alloc(p->arena, bytes ? bytes : 1, align);
  if (bytes != 0) __builtin_memcpy(out, p->scratch->ptr + m, bytes);
  p->scratch->len = m;
  return out;
}

void parse_bytes_append(Parser *p, MsSpan text) { if (text.len != 0) __builtin_memcpy(scratch_list_extend(p->bytes, text.len), text.ptr, text.len); }
static MsSpan parse_bytes_take(Parser *p, size_t mark) { const MsSpan t = ms_arena_copy(p->arena, parse_bytes_since(p, mark)); p->bytes->len = mark; return t; }
MsName parse_numbered_name(Parser *p, const char *prefix, uint32_t number) { return ms_names_intern(p->names, parse_fmt(p, "%s%u", prefix, number)); }

static MsSpan describe_tok(Parser *p, MsToken t, bool specific) {
  switch (t.kind) {
  case MS_T_Newline: return ms_span_of_text("end of line");
  case MS_T_BlockOpen: return ms_span_of_text(specific ? "an unexpected '{'" : "'{'");
  case MS_T_BlockClose: return ms_span_of_text("'}'");
  case MS_T_Eof: return ms_span_of_text("end of file");
  case MS_T_Name: return specific ? parse_fmt(p, "name '%S'", parse_text(p, t)) : ms_span_of_text("a name");
  case MS_T_Number: return specific ? parse_fmt(p, "number %S", parse_text(p, t)) : ms_span_of_text("a number");
  case MS_T_Byte: return specific ? parse_fmt(p, "byte %S", parse_text(p, t)) : ms_span_of_text("a byte literal");
  case MS_T_String: return specific ? parse_fmt(p, "text %S", parse_text(p, t)) : ms_span_of_text("text in double quotes");
  default: return parse_fmt(p, "'%s'", ms_tok_str((MsTok)t.kind));
  }
}
MsSpan parse_describe(Parser *p, MsToken t) { return describe_tok(p, t, true); }

static MsSpan need_hint(Parser *p, MsTok k, MsToken found) {
  const MsTok fk = (MsTok)found.kind;
  if (k == MS_T_LBrace || k == MS_T_RBrace) k = k == MS_T_LBrace ? MS_T_BlockOpen : MS_T_BlockClose;
  if (p->at > 0 && parse_previous(p).kind == MS_T_Question && fk != MS_T_Newline && fk != MS_T_Eof) return ms_span_of_text(TERNARY_HINT);
  if (k == MS_T_BlockOpen && fk == MS_T_Name && parse_text_is(p, found, "is")) return ms_span_of_text(IS_HINT);
  if (k == MS_T_Name) {
    const MsSpan ft = parse_text(p, found);
    if (fk == MS_T_SelfKw) return ms_span_of_text("; 'self' is reserved: a method's receiver is implicit, so leave it out of the parameter list and write self.field in the body; a method that changes it is declared fn var Type.name(...)");
    if (fk == MS_T_LParen) return ms_span_of_text("; give it a name, e.g. fn add(a Int, b Int) Int { ... }");
    if (ms_span_is_text(ft, "_")) return ms_span_of_text("; '_' is a reserved word and cannot be used as a name: loops, parameters and bindings need a real name such as item, unused or ignored");
    if (ms_span_is_text(ft, ms_tok_str(fk)) && ft.len > 0 && ms_ascii_is_alpha(ft.ptr[0])) return parse_fmt(p, "; '%S' is a reserved word and cannot be used as a name", ft);
    return ms_span_of_text("");
  }
  static const struct { uint8_t k; int found; const char *msg; } hints[] = {
      {MS_T_BlockOpen, -1, "; block headers (fn, if, else, for, while, match, type, enum, interface, test) end with '{' on the same line, and the block closes with '}'"},
      {MS_T_RParen, -1, "; close the parenthesis, separating items with commas"},
      {MS_T_RBracket, MS_T_For, "; there are no comprehensions: build the list with map and filter, e.g. items.filter(x => x > 0).map(x => x * 2)"},
      {MS_T_RBracket, -1, "; close the bracket, separating items with commas"},
      {MS_T_BlockClose, -1, "; close the block or map with '}'; map entries are separated with commas"},
      {MS_T_LParen, MS_T_Lt, "; type parameters use square brackets, e.g. fn identity[T](value T) T { ... }"},
      {MS_T_LParen, -1, "; a call or parameter list starts with '('"},
      {MS_T_COUNT, MS_T_Comma, "; to import several names, write import a, b from \"path.ms\", or import (a from \"a.ms\", b from \"b.ms\") for several modules"},
      {MS_T_COUNT, -1, "; imports read: import name from \"path.ms\""},
      {MS_T_In, -1, "; loops read: for item in items { ... }"},
      {MS_T_Assign, MS_T_Newline, "; every binding needs an initial value, e.g. var count Int = 0"},
      {MS_T_ColonAssign, MS_T_Newline, "; a binding needs a value: write name := value, or name Type := value; closure parameters with a type go in parentheses, as in fn(n Int) Int => n + 1"},
      {MS_T_Newline, -1, "; end the statement with a line break"},
  };
  for (size_t i = 0; i < MS_COUNT_OF(hints); i++) if (k == hints[i].k && (hints[i].found < 0 || hints[i].found == (int)fk)) return ms_span_of_text(hints[i].msg);
  return ms_span_of_text("");
}

/* ---- failures, expected tokens, and end-of-statement ---- */

bool parse_fail(Parser *p, MsToken t, MsSpan message) { return parse_fail_code(p, t, 0, message); }
bool parse_fail_code(Parser *p, MsToken t, MsCode code, MsSpan message) {
  MsDiag *d = parse_diag(p, t.pos, message); d->code = code;
  if (t.end.line > 0) { d->has_end = true; d->end = t.end; }
  return false;
}
bool parse_fail_fix_range(Parser *p, MsToken first, MsToken last, MsSpan message, MsSpan replacement) {
  MsDiag *d = parse_diag(p, first.pos, message);
  if (last.end.line > 0) { d->has_end = d->has_fix = true; d->end = d->fix_end = last.end; d->fix_pos = first.pos; d->replacement = replacement; }
  return false;
}
bool parse_fail_fix(Parser *p, MsToken t, MsSpan message, MsSpan replacement) { return parse_fail_fix_range(p, t, t, message, replacement); }

static bool parse_fail_word_operator(Parser *p, MsToken first, MsToken last, MsSpan message, const char *word) {
  MsStrBuild b = ms_strbuild_new();
  if (first.lo > 0 && ms_ascii_is_ident(p->source.ptr[first.lo - 1])) ms_strbuild_append_byte(&b, ' ');
  ms_strbuild_append_text(&b, word);
  if (last.hi < p->source.len && ms_ascii_is_ident(p->source.ptr[last.hi])) ms_strbuild_append_byte(&b, ' ');
  return parse_fail_fix_range(p, first, last, message, ms_message_take_builder(p->arena, &b));
}

bool parse_doubled_operator(Parser *p, MsToken first) {
  if (first.kind != MS_T_Amp && first.kind != MS_T_Pipe) return false;
  const MsToken last = parse_ahead(p, 1);
  if (last.kind != first.kind || last.pos.offset != first.end.offset) return false;
  const bool is_and = first.kind == MS_T_Amp;
  (void)parse_fail_word_operator(p, first, last, ms_span_of_text(is_and ? "'&&' is not an operator; write 'and' for logical and" : "'||' is not an operator; write 'or' for logical or"), is_and ? "and" : "or");
  return true;
}

MS_NODISCARD bool parse_need_token(Parser *p, MsTok k, MsToken *out) {
  const MsToken t = parse_peek(p);
  if (t.kind == k) { p->at++; *out = t; return true; }
  return p->speculative > 0 ? false : parse_fail(p, t, parse_fmt(p, "expected %S, found %S%S", describe_tok(p, (MsToken){.kind = (uint8_t)k}, false), parse_describe(p, t), need_hint(p, k, t)));
}
MS_NODISCARD bool parse_need(Parser *p, MsTok k) { MsToken ignored = {0}; return parse_need_token(p, k, &ignored); }
void parse_newlines(Parser *p) { while (parse_take(p, MS_T_Newline)) {} }

MS_NODISCARD bool parse_link(Parser *p, size_t *links) {
  return ++(*links) <= MS_MAX_CHAIN || parse_fail(p, parse_peek(p), parse_fmt(p, "expression chain exceeds %u operators or accesses; split it into named parts", MS_MAX_CHAIN));
}
MS_NODISCARD bool parse_enter(Parser *p) {
  if (++p->depth <= MS_MAX_NESTING) return true;
  p->enter_failed = true;
  return p->speculative > 0 ? false : parse_fail(p, parse_peek(p), parse_fmt(p, "nesting exceeds %u levels; split the expression, type, or block into named parts", MS_MAX_NESTING));
}

static const char *end_hint(Parser *p, MsToken t) {
  const MsSpan pw = p->at > 0 ? parse_text(p, parse_previous(p)) : ms_span_of_text("");
  if (ms_span_is_text(pw, "def") && t.kind == MS_T_Name) return "; there is no 'def': declare a function with 'fn name(a Int) Int { ... }'";
  if (ms_span_is_text(pw, "lambda")) return "; there is no 'lambda': write an anonymous function as 'x => x + 1'";
  if (ms_span_is_text(pw, "elif")) return "; there is no 'elif': write 'else if <condition> { ... }' for a further branch";
  if (t.kind == MS_T_Name && parse_text_is(p, t, "is")) return IS_HINT;
  if (t.kind == MS_T_Name && p->at > 0 && parse_text_is(p, parse_previous(p), "new")) return "; there is no 'new': construct a value by calling the type, Name(field: value)";
  if (t.kind == MS_T_If) return "; there is no inline conditional expression 'a if c else b': write 'if c { a } else { b }', or use an if statement";
  if (p->at > 0 && parse_previous(p).kind == MS_T_Question) return TERNARY_HINT;
  if (t.kind == MS_T_Question) return "; '?' after a Result call propagates its error, and is not '?\?' or 'c ? a : b': test an nullable with 'if v != null { ... }' or give it a default with 'v or default', chain with 'a?.b', and write a conditional as 'if c { a } else { b }'";
  if (t.kind == MS_T_Comma) return "; commas separate items only inside (), [] or {}: put each field, case, or statement on its own line";
  if (t.kind == MS_T_LBrace) return "; a '{' here would be a map literal; a block opens after a header, as in if c { ... }";
  return "; put one statement per line, and join operands with an operator or a comma inside brackets";
}

MS_NODISCARD bool parse_end(Parser *p) {
  if (p->inline_statement) {
    if (p->at > 0 && parse_previous(p).kind == MS_T_BlockClose) return true;
    const MsTok k = parse_kind(p);
    if (k == MS_T_Newline || k == MS_T_Comma || k == MS_T_RParen || k == MS_T_RBracket || k == MS_T_RBrace || k == MS_T_BlockClose) return true;
    const MsToken t = parse_peek(p);
    return parse_fail(p, t, parse_fmt(p, "expected end of expression, found %S; '=>' takes one expression; for more statements, write the body in braces%s",
                                      parse_describe(p, t), (t.kind == MS_T_Name && parse_text_is(p, t, "is")) ? IS_HINT : ""));
  }
  if (parse_take(p, MS_T_Newline)) { parse_newlines(p); return true; }
  if (parse_kind(p) == MS_T_BlockClose || (p->at > 0 && parse_previous(p).kind == MS_T_BlockClose)) return true;
  const MsToken t = parse_peek(p);
  if (parse_doubled_operator(p, t)) return false;
  if (t.kind == MS_T_Arrow) return parse_fail(p, t, ms_span_of_text("there is no '->'; a closure is written x => x + 1"));
  return parse_fail(p, t, parse_fmt(p, "expected end of statement, found %S%s", parse_describe(p, t), end_hint(p, t)));
}

/* ---- AST constructors and helpers ---- */

MsExpr *parse_mk(Parser *p, MsPos pos, MsExprKind k) {
  MsExpr *e = MS_ARENA_NEW(p->arena, MsExpr);
  *e = (MsExpr){.id = parse_new_id(p), .pos = pos, .end = p->at > 0 ? parse_previous(p).end : pos, .kind = (uint8_t)k};
  return e;
}
MsExpr *parse_mk_name(Parser *p, MsPos pos, MsName name) { MsExpr *e = parse_mk(p, pos, MS_E_NAME); e->u.sym = name; return e; }
MsExpr *parse_mk_member(Parser *p, MsPos pos, MsExpr *left, MsName name) { MsExpr *e = parse_mk(p, pos, MS_E_MEMBER); e->u.member.left = left; e->u.member.name = name; return e; }
MsExpr *parse_mk_call(Parser *p, MsPos pos, MsExpr *callee, MsArg *args, uint32_t nargs) {
  MsExpr *e = parse_mk(p, pos, MS_E_CALL); e->u.call.callee = callee; e->u.call.args.ptr = args; e->u.call.args.len = nargs; return e;
}
MsTypeRef *parse_mk_named_type(Parser *p, MsPos pos, MsName name, MsTypeRefs args) {
  MsTypeRef *t = MS_ARENA_NEW(p->arena, MsTypeRef);
  *t = (MsTypeRef){.id = parse_new_id(p), .pos = pos, .kind = MS_TYPE_NAMED, .name = name, .args = args};
  return t;
}
MsParam *parse_mk_param(Parser *p, MsPos pos, MsName name, MsTypeRef *ty, MsExpr *def, bool is_mutable, bool moving) {
  MsParam *m = MS_ARENA_NEW(p->arena, MsParam);
  *m = (MsParam){.id = parse_new_id(p), .pos = pos, .name = name, .ty = ty, .def = def, .is_mutable = is_mutable, .moving = moving};
  return m;
}
MS_NODISCARD bool parse_need_immutable_bind(Parser *p) { return parse_need(p, MS_T_ColonAssign); }

bool parse_balanced_followed_by(const Parser *p, size_t open_at, MsTok next_kind) {
  size_t depth = 0;
  for (size_t i = open_at; i < p->ntokens; i++) {
    const MsTok k = (MsTok)p->tokens[i].kind;
    if (k == MS_T_LParen || k == MS_T_LBracket || k == MS_T_LBrace) depth++;
    else if (k == MS_T_RParen || k == MS_T_RBracket || k == MS_T_RBrace) {
      if (depth == 0) return false;
      if (--depth == 0) return i + 1 < p->ntokens && p->tokens[i + 1].kind == next_kind;
    } else if (k == MS_T_Newline || k == MS_T_Eof) return false;
  }
  return false;
}

static uint64_t *compute_type_brackets(MsArena *arena, const MsToken *tokens, size_t count) {
  const size_t words = (count + 63) / 64;
  uint64_t *bits = MS_ARENA_NEW_ARRAY(arena, uint64_t, words ? words : 1);
  OpenList open = {0};
  for (size_t at = 0; at < count; at++) {
    const MsTok kind = (MsTok)tokens[at].kind;
    if (kind == MS_T_LBracket) open_list_push(&open, (OpenBracket){at, true});
    else if (kind == MS_T_RBracket) {
      OpenBracket closed;
      if (open_list_pop(&open, &closed)) {
        if (closed.ok) bits[closed.at / 64] |= (uint64_t)1 << (closed.at % 64);
        if (open.len != 0) open_list_last(&open)->ok &= closed.ok;
      }
    } else if ((ms_tok_meta[kind].flags & MS_TF_TYPE) == 0 && open.len != 0) open_list_last(&open)->ok = false;
  }
  open_list_free(&open);
  return bits;
}

/* ---- text literals and nested interpolation ---- */

static MsPos text_pos(MsPos pos, MsSpan full, size_t index, const MsBounds *bounds) {
  size_t last = (size_t)-1; uint32_t nl = 0;
  for (size_t i = 0; i < index; i++) if (full.ptr[i] == '\n') { last = i; nl++; }
  const uint32_t off = (uint32_t)(pos.offset + index);
  const MsPos p = last == (size_t)-1 ? (MsPos){off, pos.line, (uint32_t)(pos.column + index)} : (MsPos){off, pos.line + nl, (uint32_t)(index - last)};
  return ms_bounds_restore_offset(bounds, pos, p);
}

static MsSpan multiline_slice(MsSpan body, size_t *indent, size_t *first) {
  size_t last = 0;
  for (size_t i = body.len; i > 0; i--) if (body.ptr[i - 1] == '\n') { last = i - 1; break; }
  *indent = body.len - last - 1;
  const size_t f = last < 1 ? last : 1;
  if (first != NULL) *first = f;
  return ms_span_of(body.ptr + f, last - f);
}

static MsSpan parse_dedent(Parser *p, MsSpan content, size_t indent) {
  const size_t bm = p->bytes->len; bool line_begin = true;
  for (size_t i = 0; i < content.len;) {
    if (line_begin) { for (size_t blanks = 0; blanks < indent && i < content.len && ms_ascii_is_blank(content.ptr[i]); blanks++) i++; line_begin = false; continue; }
    const uint8_t c = content.ptr[i++]; parse_bytes_byte(p, c); line_begin = c == '\n';
  }
  return parse_bytes_take(p, bm);
}

static void append_escape(Parser *p, const uint8_t *raw, size_t *at) {
  const uint8_t esc = raw[(*at)++];
  if (esc == 'n' || esc == 'r' || esc == 't') { parse_bytes_byte(p, esc == 'n' ? '\n' : esc == 'r' ? '\r' : '\t'); return; }
  if (esc != 'u') { parse_bytes_byte(p, esc); return; }
  const size_t digits = ++(*at);
  while (raw[*at] != '}') (*at)++;
  uint32_t scalar = 0;
  for (size_t k = digits; k < *at; k++) { uint32_t d = 0; if (ms_hex_digit_value(raw[k], &d)) scalar = scalar * 16 + d; }
  uint8_t encoded[4];
  parse_bytes_append(p, ms_span_of(encoded, ms_utf8_encode(scalar, encoded)));
  (*at)++;
}

static MsSpan append_suffix(Parser *p, MsSpan msg, MsSpan suf) { return ms_message_join(p->arena, (MsSpan[]){msg, suf}, 2); }
static MsPos shift_pos(const Parser *p, MsToken tok, size_t at, size_t srclen, MsPos pt) {
  const uint32_t limit = (uint32_t)srclen + 1;
  return text_pos(tok.pos, parse_text(p, tok), at - 1 + (pt.offset < limit ? pt.offset : limit), p->bounds);
}

MS_NODISCARD static bool nested_expression(Parser *p, MsSpan src, const MsToken *tokens, size_t ntokens, size_t origin, MsSpan suffix, bool eof_by_need, MsExpr **out) {
  Parser n = {.arena = p->arena, .names = p->names, .source = src, .tokens = tokens, .ntokens = ntokens, .bounds = p->bounds, .source_origin = origin,
              .depth = p->depth, .next_id = p->next_id, .scratch = p->scratch, .bytes = p->bytes, .diag = p->diag,
              .type_brackets = compute_type_brackets(p->arena, tokens, ntokens)};
  const size_t scratch = n.scratch->len, bytes = n.bytes->len;
  MsExpr *value = NULL;
  bool ok = parse_expression(&n, 0, &value);
  if (ok) {
    parse_newlines(&n);
    if (eof_by_need) ok = parse_need(&n, MS_T_Eof);
    else if (parse_kind(&n) != MS_T_Eof)
      ok = parse_fail(&n, parse_peek(&n), parse_fmt(&n, "an interpolation holds one expression, found %S after it; close the brace after the expression, or bind the rest to a name first", parse_describe(&n, parse_peek(&n))));
  }
  p->next_id = n.next_id;
  if (ok) { *out = value; return true; }
  p->diag->message = append_suffix(p, p->diag->message, suffix);
  p->scratch->len = scratch; p->bytes->len = bytes;
  return false;
}

static MsSpan interp_suffix(Parser *p, uint32_t col) {
  return parse_fmt(p, " ('{' at column %u starts an interpolation in f\"...\" text; write \\{ and \\} for literal braces, or drop the f)", col);
}

MS_NODISCARD static bool parse_interpolation(Parser *p, MsToken token, size_t at, MsSpan source, MsPos position, MsExpr **out) {
  const MsSpan suffix = interp_suffix(p, position.column - 1);
  const size_t origin = p->source_origin + token.lo + at;
  MsToken *tokens; size_t nt; MsDiag ld;
  if (!ms_lex_interpolation(p->arena, source, origin, p->bounds, &tokens, &nt, &ld)) {
    const MsSpan suf2 = interp_suffix(p, text_pos(token.pos, parse_text(p, token), at - 1, p->bounds).column);
    MsLexed lexed;
    if (!ms_lex(p->arena, parse_fmt(p, "(%S)", source), &lexed, &ld)) {
      ld.pos = shift_pos(p, token, at, source.len, ld.pos);
      if (ld.has_end) ld.end = shift_pos(p, token, at, source.len, ld.end);
      if (ld.has_fix) { ld.fix_pos = shift_pos(p, token, at, source.len, ld.fix_pos); ld.fix_end = shift_pos(p, token, at, source.len, ld.fix_end); }
      ld.message = append_suffix(p, ld.message, suf2); *p->diag = ld; return false;
    }
    const size_t closing = lexed.ntokens - 3; MsToken *toks = lexed.tokens;
    __builtin_memmove(toks + closing, toks + closing + 1, (lexed.ntokens - closing - 1) * sizeof(MsToken));
    nt = lexed.ntokens - 2; __builtin_memmove(toks, toks + 1, nt * sizeof(MsToken));
    for (size_t k = 0; k < nt; k++) { toks[k].pos = shift_pos(p, token, at, source.len, toks[k].pos); toks[k].end = shift_pos(p, token, at, source.len, toks[k].end); }
    return nested_expression(p, lexed.source, toks, nt, p->source_origin + token.lo + at - 1, suf2, true, out);
  }
  for (size_t k = 0; k < nt; k++) {
    MsPos *ps[2] = {&tokens[k].pos, &tokens[k].end};
    for (int j = 0; j < 2; j++) { const uint32_t off = ps[j]->offset < source.len ? ps[j]->offset : (uint32_t)source.len; *ps[j] = (MsPos){position.offset + off, position.line, position.column + off}; }
  }
  return nested_expression(p, source, tokens, nt, origin, suffix, false, out);
}

MS_NODISCARD static bool text_parts(Parser *p, MsToken token, MsSpan raw, size_t quotes, bool interpolating, TextParts *out) {
  size_t at = 0, stop = raw.len, indent = 0, bytes = p->bytes->len, parts_start = parse_mark(p), positioned = 0;
  if (quotes >= 3) { const MsSpan body = multiline_slice(raw, &indent, &at); stop = at + body.len; }
  bool line_start = indent > 0; MsPos position = token.pos;
  while (at < stop) {
    if (line_start) { line_start = false; for (size_t sk = 0; sk < indent && at < stop && ms_ascii_is_blank(raw.ptr[at]); sk++) at++; continue; }
    const uint8_t b = raw.ptr[at++];
    if (b == '\\') append_escape(p, raw.ptr, &at);
    else if (interpolating && b == '{') {
      if (p->bytes->len != bytes) parse_push(p, &((MsTextPart){parse_bytes_take(p, bytes), NULL}), sizeof(MsTextPart));
      const size_t start = at, brace = p->source_origin + token.lo + quotes + start - 1, full_at = quotes + start;
      at = ms_bounds_interp_end(p->bounds, brace) - (p->source_origin + token.lo + quotes);
      const MsSpan full = parse_text(p, token);
      position = text_pos(position, ms_span_of(full.ptr + positioned, full.len - positioned), full_at - positioned, p->bounds); positioned = full_at;
      MsExpr *value = NULL;
      if (!parse_interpolation(p, token, full_at, (MsSpan){raw.ptr + start, (uint32_t)(at - 1 - start)}, position, &value)) return false;
      parse_push(p, &((MsTextPart){{NULL, 0}, value}), sizeof(MsTextPart));
    } else { parse_bytes_byte(p, b); line_start = b == '\n' && indent > 0; }
  }
  if (p->bytes->len != bytes) parse_push(p, &((MsTextPart){parse_bytes_take(p, bytes), NULL}), sizeof(MsTextPart));
  TextParts result;
  result.ptr = parse_finish(p, parts_start, &result.len, sizeof(MsTextPart), _Alignof(MsTextPart));
  if (result.len == 0) { result.ptr = MS_ARENA_NEW_ARRAY(p->arena, MsTextPart, 1); result.ptr[0].lit = ms_span_of_text(""); result.len = 1; }
  *out = result;
  return true;
}

static TextParts one_literal(Parser *p, MsSpan s) {
  TextParts out = {MS_ARENA_NEW_ARRAY(p->arena, MsTextPart, 1), 1};
  out.ptr[0] = (MsTextPart){s, NULL};
  return out;
}

MS_NODISCARD bool parse_text_parts_of(Parser *p, MsToken token, TextParts *out) {
  const MsSpan full = parse_text(p, token);
  if (ms_span_starts_with_text(full, "r\"\"\"")) { size_t indent = 0; *out = one_literal(p, parse_dedent(p, multiline_slice(ms_span_of(full.ptr + 4, full.len - 7), &indent, NULL), indent)); return true; }
  if (ms_span_starts_with_text(full, "f\"\"\"")) return text_parts(p, token, ms_span_of(full.ptr + 4, full.len - 7), 4, true, out);
  if (ms_span_starts_with_text(full, "\"\"\"")) return text_parts(p, token, ms_span_of(full.ptr + 3, full.len - 6), 3, false, out);
  if (ms_span_starts_with_text(full, "r\"")) { *out = one_literal(p, ms_span_of(full.ptr + 2, full.len - 3)); return true; }
  if (ms_span_starts_with_text(full, "f\"")) return text_parts(p, token, ms_span_of(full.ptr + 2, full.len - 3), 2, true, out);
  const MsSpan raw = ms_span_of(full.ptr + 1, full.len - 2);
  if (!ms_span_has_byte(raw, '\\')) { *out = one_literal(p, raw); return true; }
  return text_parts(p, token, raw, 1, false, out);
}

MS_NODISCARD bool parse_plain_string(Parser *p, MsToken token, const char *what, const char *interp_err, MsSpan *out) {
  const MsSpan full = parse_text(p, token);
  if (ms_span_starts_with_text(full, "\"\"\"") || ms_span_starts_with_text(full, "r\"\"\"") ||
      ms_span_starts_with_text(full, "f\"\"\""))
    return parse_fail(p, token, parse_fmt(p, "%s are one-line text; write them with a single pair of quotes", what));
  TextParts parts = {0};
  if (!parse_text_parts_of(p, token, &parts)) return false;
  if (parts.len == 1 && parts.ptr[0].expr == NULL) { *out = parts.ptr[0].lit; return true; }
  return parse_fail(p, token, ms_span_of_text(interp_err));
}

/* ---- imports, module loop, and entry points ---- */

typedef struct ImportName { MsToken name, local; bool is_namespace; } ImportName;

MS_NODISCARD static bool import_statement(Parser *p, ImportList *imports) {
  const MsPos pos = parse_previous(p).pos;
  if (parse_kind(p) == MS_T_LBrace || parse_kind(p) == MS_T_BlockOpen)
    return parse_fail(p, parse_peek(p), ms_span_of_text("imports take no braces; write 'import a, b from \"path.ms\"', or 'import (a, b) from \"path.ms\"' to wrap across lines"));
  const bool wrapped = parse_take(p, MS_T_LParen);
  for (;;) {
    const size_t m = parse_mark(p);
    if (parse_kind(p) == MS_T_Star) {
      const MsToken star = parse_next(p);
      if (!(parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "as")))
        return parse_fail(p, star, ms_span_of_text("wildcard imports are unsupported; bind a namespace with 'import * as name from \"./module.ms\"' or import individual exports with 'import Name, OtherName from \"./module.ms\"'"));
      p->at++; ImportName n = {.name = star, .is_namespace = true};
      if (!parse_need_token(p, MS_T_Name, &n.local)) return false;
      parse_push(p, &n, sizeof n);
    } else {
      for (;;) {
        ImportName n = {0};
        if (!parse_need_token(p, MS_T_Name, &n.name)) return false;
        n.local = n.name;
        if (parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "as")) { p->at++; if (!parse_need_token(p, MS_T_Name, &n.local)) return false; }
        parse_push(p, &n, sizeof n);
        if (!parse_take(p, MS_T_Comma) || (wrapped && parse_kind(p) == MS_T_RParen)) break;
      }
    }
    uint32_t n = 0; ImportName *names = parse_finish(p, m, &n, sizeof(ImportName), _Alignof(ImportName));
    const bool close_after = wrapped && parse_kind(p) == MS_T_RParen;
    if (close_after && !parse_need(p, MS_T_RParen)) return false;
    const MsToken from_tok = parse_peek(p); MsToken path_tok = {0};
    if (!(from_tok.kind == MS_T_Name && parse_text_is(p, from_tok, "from")))
      return parse_fail(p, from_tok, parse_fmt(p, "expected 'from', found %S%S", parse_describe(p, from_tok), need_hint(p, MS_T_COUNT, from_tok)));
    p->at++; MsSpan path = {0};
    if (!parse_need_token(p, MS_T_String, &path_tok) || !parse_plain_string(p, path_tok, "import paths", "import paths cannot interpolate; write the path as plain text without {…}", &path)) return false;
    const MsPos clause = names[0].name.pos;
    for (uint32_t i = 0; i < n; i++) {
      import_list_push(imports, ((MsImport){.id = parse_new_id(p), .pos = pos, .clause = clause, .name_pos = names[i].name.pos, .local_pos = names[i].local.pos,
                                            .name = names[i].is_namespace ? MS_NAME_EMPTY : parse_sym(p, names[i].name), .local = parse_sym(p, names[i].local),
                                            .path = path, .is_namespace = names[i].is_namespace}));
    }
    if (!wrapped || close_after) break;
    if (parse_list_stop(p, MS_T_RParen)) { if (!parse_need(p, MS_T_RParen)) return false; break; }
  }
  return parse_end(p);
}

MS_NODISCARD static bool parse_module(Parser *p, ImportList *imports, DeclList *decls) {
  while (parse_kind(p) != MS_T_Eof) {
    parse_newlines(p);
    if (parse_kind(p) == MS_T_Eof) break;
    if (parse_take(p, MS_T_Import)) { if (!import_statement(p, imports)) return false; continue; }
    if (parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "from") && parse_ahead(p, 1).kind == MS_T_String)
      return parse_fail(p, parse_peek(p), ms_span_of_text("imports read: import name, other from \"path.ms\""));
    const MsToken export_tok = parse_peek(p); const bool exported = parse_take(p, MS_T_Export);
    MsDecl *d = NULL;
    if (!parse_declaration(p, &d)) return false;
    if (exported && (d->kind == MS_D_IMPL || d->kind == MS_D_TEST))
      return parse_fail(p, export_tok, ms_span_of_text("only types, enums, interfaces, and named functions can be exported; remove 'export' before this method, test, or bench (a method is exported with its type)"));
    d->is_exported = exported; decl_list_push(decls, d);
  }
  return true;
}

static bool is_import_keyword_at(MsSpan source, size_t at) {
  if (at + 6 > source.len || (at > 0 && ms_ascii_is_ident(source.ptr[at - 1])) || __builtin_memcmp(source.ptr + at, "import", 6) != 0) return false;
  if (at + 6 == source.len) return true;
  const uint8_t nx = source.ptr[at + 6];
  return nx == ' ' || nx == '\t' || nx == '(' || nx == '"' || nx == '*' || nx == '\r' || nx == '\n';
}

bool ms_parse_imports_only(MsArena *arena, MsNames *names, MsSpan source, MsModule *out) {
  size_t pos = 0; int paren = 0; bool in_import = false;
  while (pos < source.len) {
    size_t line_end = pos; while (line_end < source.len && source.ptr[line_end] != '\n') line_end++;
    const size_t next_line = line_end < source.len ? line_end + 1 : line_end; size_t p = pos;
    while (p < line_end && (source.ptr[p] == ' ' || source.ptr[p] == '\t' || source.ptr[p] == '\r')) p++;
    if (!in_import) {
      if (p == line_end || (p + 1 < line_end && source.ptr[p] == '/' && source.ptr[p + 1] == '/')) { pos = next_line; continue; }
      if (!is_import_keyword_at(source, p)) break;
      in_import = true;
    }
    bool in_str = false;
    for (size_t i = p; i < line_end; i++) {
      const uint8_t c = source.ptr[i];
      if (in_str) { if (c == '\\' && i + 1 < line_end) i++; else if (c == '"') in_str = false; }
      else if (c == '/' && i + 1 < line_end && source.ptr[i + 1] == '/') break;
      else if (c == '"') in_str = true;
      else if (c == '(') paren++;
      else if (c == ')' && paren > 0) paren--;
    }
    if (in_str) return false;
    pos = next_line; if (paren == 0) in_import = false;
  }
  if (in_import || paren != 0) return false;
  for (size_t scan = pos; scan + 6 <= source.len;) {
    const uint8_t *hit = __builtin_memchr(source.ptr + scan, 'i', source.len - scan - 5);
    if (hit == NULL) break;
    const size_t at = (size_t)(hit - source.ptr);
    if (is_import_keyword_at(source, at)) return false;
    scan = at + 1;
  }
  MsDiag diag = {0};
  return ms_parse(arena, names, ms_span_of(source.ptr, pos), out, &diag) && out->ndecls == 0;
}

static int64_t compare_ranges(uint8_t *env, const uint8_t *l, const uint8_t *r) {
  (void)env; const MsBodyRange *a = (const void *)l, *b = (const void *)r;
  return a->start != b->start ? (a->start < b->start ? -1 : 1) : (a->first_id < b->first_id ? -1 : a->first_id > b->first_id);
}

typedef struct ParseStacks { ScratchList scratch, bytes; OffsetList redundant; } ParseStacks;
static void init_parser(Parser *p, ParseStacks *st, MsArena *arena, MsNames *names, const MsLexed *lexed, uint32_t next_id, MsDiag *diag) {
  *st = (ParseStacks){0};
  *p = (Parser){.arena = arena, .names = names, .source = lexed->source, .tokens = lexed->tokens, .ntokens = lexed->ntokens, .bounds = &lexed->bounds,
                .type_brackets = compute_type_brackets(arena, lexed->tokens, lexed->ntokens), .scratch = &st->scratch, .bytes = &st->bytes,
                .redundant_error = &st->redundant, .next_id = next_id, .diag = diag};
}
static void free_stacks(ParseStacks *st) { scratch_list_free(&st->scratch); scratch_list_free(&st->bytes); offset_list_free(&st->redundant); }

static bool parse_tokens(MsArena *arena, MsNames *names, const MsLexed *lexed, uint32_t first_id, const MsBodyRange *lazy, size_t nlazy, BodyList *log, MsModule *out, MsDiag *diag) {
  *out = (MsModule){0}; ParseStacks st; Parser p;
  init_parser(&p, &st, arena, names, lexed, first_id, diag);
  p.lazy = lazy; p.nlazy = nlazy; p.log = log;
  ImportList imports = {0}; DeclList decls = {0};
  const bool ok = parse_module(&p, &imports, &decls);
  if (ok) *out = (MsModule){.imports = LEX_COPY(arena, imports.ptr, imports.len, MsImport), .nimports = (uint32_t)imports.len,
                            .decls = LEX_COPY(arena, decls.ptr, decls.len, MsDecl *), .ndecls = (uint32_t)decls.len, .node_count = p.next_id,
                            .redundant_error = LEX_COPY(arena, st.redundant.ptr, st.redundant.len, MsOffsetRange), .nredundant_error = (uint32_t)st.redundant.len};
  free_stacks(&st); import_list_free(&imports); decl_list_free(&decls);
  return ok;
}

static bool parse_file(MsArena *arena, MsNames *names, MsSpan source, MsChunk chunk, const MsBodyRange *lazy, size_t nlazy, BodyList *log, MsModule *out, MsDiag *diag) {
  *out = (MsModule){0}; MsSpan text = source;
  if (nlazy != 0) {
    uint8_t *blank = ms_arena_alloc(arena, source.len, 1); __builtin_memcpy(blank, source.ptr, source.len);
    for (size_t at = 0; at < nlazy; at++) {
      const MsBodyRange *r = &lazy[at];
      for (uint32_t byte = r->start; byte < r->end; byte++) if (blank[byte] != '\n' && blank[byte] != '\r') blank[byte] = ' ';
      blank[r->start] = '{'; blank[r->end - 1] = '}';
    }
    text = ms_span_of(blank, source.len);
  }
  MsLexed lexed;
  return ms_lex_at(arena, text, chunk.base_offset, chunk.base_line, &lexed, diag) && parse_tokens(arena, names, &lexed, chunk.first_id, lazy, nlazy, log, out, diag);
}

bool ms_parse(MsArena *arena, MsNames *names, MsSpan source, MsModule *out, MsDiag *diag) { return parse_file(arena, names, source, (MsChunk){0}, NULL, 0, NULL, out, diag); }
bool ms_parse_lexed(MsArena *arena, MsNames *names, const MsLexed *lexed, MsModule *out, MsDiag *diag) { return parse_tokens(arena, names, lexed, 0, NULL, 0, NULL, out, diag); }
bool ms_parse_chunk(MsArena *arena, MsNames *names, MsSpan source, MsChunk chunk, MsModule *out, MsDiag *diag) { return parse_file(arena, names, source, chunk, NULL, 0, NULL, out, diag); }

bool ms_parse_bodies(MsArena *arena, MsNames *names, MsSpan source, const MsBodyRange *lazy, size_t nlazy, MsBodyRange **log, size_t *nlog, MsModule *module, MsDiag *diag) {
  BodyList seen = {0};
  const bool ok = parse_file(arena, names, source, (MsChunk){0}, lazy, nlazy, log != NULL ? &seen : NULL, module, diag);
  if (ok && log != NULL) {
    size_t kept = 0; ms_sort((uint8_t *)seen.ptr, seen.len, sizeof(MsBodyRange), compare_ranges, NULL);
    for (size_t at = 0; at < seen.len; at++) if (!(at + 1 < seen.len && seen.ptr[at + 1].start == seen.ptr[at].start)) seen.ptr[kept++] = seen.ptr[at];
    *log = LEX_COPY(arena, seen.ptr, kept, MsBodyRange); *nlog = kept;
  }
  body_list_free(&seen);
  return ok;
}

bool ms_parse_body(MsArena *arena, MsNames *names, MsSpan source, MsBodyRange range, MsStmts *out, MsDiag *diag) {
  uint32_t from = range.start; while (from > 0 && source.ptr[from - 1] != '\n') from--;
  const size_t pad = range.start - from;
  uint8_t *buf = ms_arena_alloc(arena, pad + (range.end - range.start), 1);
  __builtin_memset(buf, ' ', pad); __builtin_memcpy(buf + pad, source.ptr + range.start, range.end - range.start);
  MsLexed lexed;
  if (!ms_lex_at(arena, ms_span_of(buf, pad + (range.end - range.start)), from, range.line, &lexed, diag)) return false;
  ParseStacks st; Parser p; init_parser(&p, &st, arena, names, &lexed, range.first_id, diag);
  while (p.at < p.ntokens && p.tokens[p.at].pos.offset < range.start) p.at++;
  bool ok = parse_statement_suite(&p, false, true, out);
  if (ok && p.next_id != range.end_id) ok = parse_fail(&p, parse_peek(&p), ms_span_of_text("the bundled standard library's body index is stale"));
  free_stacks(&st);
  return ok;
}

/* ---- positions, operators, token table, and AST walker ---- */

const MsTokMeta ms_tok_meta[MS_T_COUNT] = {
#define X(name, text, flags, prec) {text, flags, prec},
    MS_TOKENS(X)
#undef X
};

MsTok ms_tok_from_word(MsSpan word) {
  if (word.len > 9 || word.len == 0 ||
      (word.len > 1 && (word.ptr[0] < (uint8_t)ms_tok_meta[MS_T_And].str[0] ||
                        word.ptr[0] > (uint8_t)ms_tok_meta[MS_T_While].str[0])))
    return MS_T_Name;
  if (word.len == 1 && word.ptr[0] == '_') return MS_T_Underscore;
  _Static_assert(MS_T_While - MS_T_And == 25, "keywords contiguous");
  uint8_t first = word.ptr[0];
  size_t low = MS_T_And, high = MS_T_While + 1;
  while (low < high) {
    size_t mid = low + (high - low) / 2;
    if ((uint8_t)ms_tok_meta[mid].str[0] < first) low = mid + 1; else high = mid;
  }
  for (; low <= MS_T_While && (uint8_t)ms_tok_meta[low].str[0] == first; low++) {
    if (ms_span_is_text(word, ms_tok_meta[low].str)) return (MsTok)low;
  }
  return MS_T_Name;
}

static void walk_params(const MsVisitor *v, MsParams params, bool call_hook);

static void walk_type(const MsVisitor *v, const MsTypeRef *t) {
  if (t == NULL || v->params == NULL) return;
  if (t->kind == MS_TYPE_NAMED) {
    for (uint32_t i = 0; i < t->args.len; i++) walk_type(v, t->args.ptr[i]);
  } else if (t->kind == MS_TYPE_ARRAY) {
    walk_type(v, t->result);
    for (uint32_t i = 0; i < t->args.len; i++) walk_type(v, t->args.ptr[i]);
  } else {
    walk_params(v, t->params, true);
    walk_type(v, t->result);
  }
}

static void walk_params(const MsVisitor *v, MsParams params, bool call_hook) {
  if (call_hook && v->params != NULL) v->params(v->ctx, params);
  for (uint32_t i = 0; i < params.len; i++) {
    walk_type(v, params.ptr[i]->ty);
    if (params.ptr[i]->def != NULL) ms_walk_expr(v, params.ptr[i]->def);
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
  case MS_D_ENUM: for (uint32_t i = 0; i < d->u.enumeration.cases.len; i++) walk_params(v, d->u.enumeration.cases.ptr[i]->fields, true); break;
  case MS_D_ALIAS: for (uint32_t i = 0; i < d->u.alias.targets.len; i++) walk_type(v, d->u.alias.targets.ptr[i]); break;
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
  if (value->kind != MS_E_MATCH) { each(ctx, value); return; }
  for (uint32_t arm = 0; arm < value->u.match.arms.len; arm++) ms_each_returned(value->u.match.arms.ptr[arm]->value, each, ctx);
}

void ms_walk_block(const MsVisitor *v, MsStmts body) {
  if (body.len == 0) return;
  if (v->block != NULL) v->block(v->ctx, body);
  for (uint32_t i = 0; i < body.len; i++) ms_walk_stmt(v, body.ptr[i]);
}

void ms_walk_stmt(const MsVisitor *v, const MsStmt *s) {
  if (v->stmt != NULL) v->stmt(v->ctx, s);
  if (v->enter_stmt != NULL && v->enter_stmt(v->ctx, s)) return;
  switch ((MsStmtKind)s->kind) {
  case MS_S_BIND: ms_walk_expr(v, s->u.bind.value); break;
  case MS_S_ASSIGN:
    if (s->u.assign.member_target) ms_walk_expr(v, s->u.assign.target);
    ms_walk_expr(v, s->u.assign.value);
    break;
  case MS_S_CALL: ms_walk_expr(v, s->u.expr); break;
  case MS_S_RETURN: if (s->u.expr != NULL) ms_walk_expr(v, s->u.expr); break;
  case MS_S_BREAK:
  case MS_S_CONTINUE: break;
  case MS_S_IF: ms_walk_expr(v, s->u.branch.cond); ms_walk_block(v, s->u.branch.body); ms_walk_block(v, s->u.branch.else_body); break;
  case MS_S_WHILE: ms_walk_expr(v, s->u.loop.cond); ms_walk_block(v, s->u.loop.body); break;
  case MS_S_FOR: ms_walk_expr(v, s->u.each.iter); ms_walk_block(v, s->u.each.body); break;
  }
}

static void walk_children(const MsVisitor *v, const MsExpr *e);

void ms_walk_expr(const MsVisitor *v, const MsExpr *e) {
  if (v->expr != NULL) v->expr(v->ctx, e);
  if (v->enter_expr != NULL && v->enter_expr(v->ctx, e)) return;
  if (e->kind != MS_E_NUMBER && e->kind != MS_E_BOOL && e->kind != MS_E_VOID && e->kind != MS_E_NAME) walk_children(v, e);
  if (v->leave_expr != NULL) v->leave_expr(v->ctx, e);
}

__attribute__((noinline)) static void walk_children(const MsVisitor *v, const MsExpr *e) {
  switch ((MsExprKind)e->kind) {
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: case MS_E_NAME: break;
  case MS_E_TEXT: for (uint32_t i = 0; i < e->u.text.len; i++) if (e->u.text.ptr[i].expr != NULL) ms_walk_expr(v, e->u.text.ptr[i].expr); break;
  case MS_E_MEMBER: ms_walk_expr(v, e->u.member.left); break;
  case MS_E_APPLY: ms_walk_expr(v, e->u.apply.left); if (e->u.apply.value != NULL) ms_walk_expr(v, e->u.apply.value); break;
  case MS_E_INDEX: case MS_E_BINARY: ms_walk_expr(v, e->u.bin.left); ms_walk_expr(v, e->u.bin.right); break;
  case MS_E_PROBE: case MS_E_UNARY: ms_walk_expr(v, e->u.bin.left); break;
  case MS_E_LIST: for (uint32_t i = 0; i < e->u.list.len; i++) ms_walk_expr(v, e->u.list.ptr[i]); break;
  case MS_E_MAP: for (uint32_t i = 0; i < e->u.map.len; i++) { ms_walk_expr(v, e->u.map.ptr[i].key); ms_walk_expr(v, e->u.map.ptr[i].value); } break;
  case MS_E_LAMBDA: ms_walk_callable(v, e->u.lambda.params, e->u.lambda.body); walk_type(v, e->u.lambda.result); break;
  case MS_E_CALL: ms_walk_expr(v, e->u.call.callee); for (uint32_t i = 0; i < e->u.call.args.len; i++) ms_walk_expr(v, e->u.call.args.ptr[i].value); break;
  case MS_E_MATCH:
    ms_walk_expr(v, e->u.match.scrutinee);
    for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
      ms_walk_block(v, e->u.match.arms.ptr[i]->body);
      if (e->u.match.arms.ptr[i]->value != NULL) ms_walk_expr(v, e->u.match.arms.ptr[i]->value);
    }
    break;
  }
}

void ms_walk_pattern(const MsPattern *p, void (*on_name)(void *ctx, const MsPattern *name), void *ctx) {
  if (p == NULL) return;
  if (p->kind == MS_P_NAME) on_name(ctx, p);
  else if (p->kind == MS_P_LIST) for (uint32_t i = 0; i < p->u.list.len; i++) ms_walk_pattern(p->u.list.ptr[i], on_name, ctx);
  else if (p->kind == MS_P_TYPE) for (uint32_t i = 0; i < p->u.fields.len; i++) ms_walk_pattern(p->u.fields.ptr[i].pattern, on_name, ctx);
}

MsPos ms_expr_start(const MsExpr *e) {
  for (;;) {
    switch ((MsExprKind)e->kind) {
    case MS_E_MEMBER: e = e->u.member.left; break;
    case MS_E_APPLY: e = e->u.apply.left; break;
    case MS_E_INDEX: case MS_E_BINARY: case MS_E_PROBE: e = e->u.bin.left; break;
    case MS_E_CALL: e = e->u.call.callee; break;
    case MS_E_UNARY: if (e->op == MS_U_TRY) { e = e->u.bin.left; break; } return e->pos;
    default: return e->pos;
    }
  }
}

static const uint8_t BIN_OP_TOK[] = {
    [MS_B_OR] = MS_T_Or,       [MS_B_AND] = MS_T_And,     [MS_B_EQ] = MS_T_EqEq,     [MS_B_NE] = MS_T_NotEq,
    [MS_B_LT] = MS_T_Lt,       [MS_B_GT] = MS_T_Gt,       [MS_B_LE] = MS_T_Le,       [MS_B_GE] = MS_T_Ge,
    [MS_B_ADD] = MS_T_Plus,    [MS_B_SUB] = MS_T_Minus,   [MS_B_MUL] = MS_T_Star,    [MS_B_DIV] = MS_T_Slash,
    [MS_B_REM] = MS_T_Percent, [MS_B_BITAND] = MS_T_Amp,  [MS_B_BITOR] = MS_T_Pipe,  [MS_B_BITXOR] = MS_T_Caret,
    [MS_B_SHL] = MS_T_Shl,     [MS_B_SHR] = MS_T_Shr,     [MS_B_USHR] = MS_T_Ushr,
};

bool parse_binary_op(MsTok k, MsBinaryOp *op) {
  for (size_t i = 0; i < MS_COUNT_OF(BIN_OP_TOK); i++) if (BIN_OP_TOK[i] == k) { *op = (MsBinaryOp)i; return true; }
  return false;
}
bool parse_arith_op(MsTok k, MsBinaryOp *op) { return (ms_tok_meta[k].flags & MS_TF_ARITH) != 0 && parse_binary_op(k, op); }
const char *ms_unary_str(MsUnaryOp op) { static const char *const s[] = {"not", "-", "+", "try", "~"}; return op < MS_COUNT_OF(s) ? s[op] : "try"; }
const char *ms_binary_str(MsBinaryOp op) { return ms_tok_meta[BIN_OP_TOK[op]].str; }
int ms_binary_precedence(MsBinaryOp op) { return ms_tok_meta[BIN_OP_TOK[op]].prec; }
