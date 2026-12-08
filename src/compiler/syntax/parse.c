/* Owns the parser entry point, imports, text literal decoding/interpolation, and the module loop. */
#include "base/search.h"
#include "base/sort.h"
#include "compiler/syntax/parse_internal.h"

MS_LIST_DEFINE(ImportList, import_list, MsImport)
MS_LIST_DEFINE(DeclList, decl_list, MsDecl *)

/* ---- text literals and nested interpolation ---- */

static MsPos text_pos(MsPos pos, MsSpan full, size_t index, const MsBounds *bounds) {
  size_t last = (size_t)-1;
  uint32_t newline_count = 0;
  for (size_t i = 0; i < index; i++) {
    if (full.ptr[i] == '\n') {
      last = i;
      newline_count++;
    }
  }
  uint32_t offset = (uint32_t)(pos.offset + index);
  MsPos position = last == (size_t)-1
                       ? (MsPos){offset, pos.line, (uint32_t)(pos.column + index)}
                       : (MsPos){offset, pos.line + newline_count, (uint32_t)(index - last)};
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

MS_NODISCARD static bool interpolation(Parser *p, MsToken token, size_t at, MsSpan source, MsPos position,
                                       MsExpr **out);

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
  switch (escape) {
  case 'n':
    parse_bytes_byte(p, '\n');
    return;
  case 'r':
    parse_bytes_byte(p, '\r');
    return;
  case 't':
    parse_bytes_byte(p, '\t');
    return;
  case 'u':
    break;
  default:
    parse_bytes_byte(p, escape);
    return;
  }
  size_t digits = c->at + 1;
  c->at = digits;
  while (c->raw[c->at] != '}') {
    c->at++;
  }
  uint32_t scalar = 0;
  for (size_t k = digits; k < c->at; k++) {
    uint32_t digit = 0;
    if (ms_hex_digit_value(c->raw[k], &digit)) {
      scalar = scalar * 16 + digit;
    }
  }
  uint8_t encoded[4];
  size_t width = ms_utf8_encode(scalar, encoded);
  parse_bytes_append(p, ms_span_of(encoded, width));
  c->at++;
}

MS_NODISCARD static bool text_interpolation(Parser *p, MsToken token, MsSpan raw, size_t quotes, TextCursor *c,
                                            MsPos *position, size_t *positioned) {
  size_t start = c->at;
  size_t brace = p->source_origin + token.lo + quotes + start - 1;
  size_t close = ms_bounds_interp_end(p->bounds, brace);
  c->at = close - (p->source_origin + token.lo + quotes);
  MsSpan source = {raw.ptr + start, (uint32_t)(c->at - 1 - start)};
  size_t at = quotes + start;
  MsSpan full = parse_text(p, token);
  MsSpan rest = {full.ptr + *positioned, (uint32_t)(full.len - *positioned)};
  *position = text_pos(*position, rest, at - *positioned, p->bounds);
  *positioned = at;
  MsExpr *value = NULL;
  if (!interpolation(p, token, at, source, *position, &value)) {
    return false;
  }
  MsTextPart part = {{NULL, 0}, value};
  parse_push(p, &part, sizeof part);
  return true;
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
      if (!text_interpolation(p, token, raw, quotes, &c, &position, &positioned)) {
        return false;
      }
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
    MsSpan body = {full.ptr + 4, full.len - 7};
    MsSpan content;
    size_t indent, f;
    multiline_body(body, &content, &indent, &f);
    *out = one_literal(p, parse_dedent(p, content, indent));
    return true;
  }
  if (ms_span_starts_with_text(full, "f\"\"\"")) {
    return text_parts(p, token, ms_span_of(full.ptr + 4, full.len - 7), 4, true, out);
  }
  if (ms_span_starts_with_text(full, "\"\"\"")) {
    return text_parts(p, token, ms_span_of(full.ptr + 3, full.len - 6), 3, false, out);
  }
  if (ms_span_starts_with_text(full, "r\"")) {
    *out = one_literal(p, ms_span_of(full.ptr + 2, full.len - 3));
    return true;
  }
  if (ms_span_starts_with_text(full, "f\"")) {
    return text_parts(p, token, ms_span_of(full.ptr + 2, full.len - 3), 2, true, out);
  }
  MsSpan raw = ms_span_of(full.ptr + 1, full.len - 2);
  if (ms_find(raw.ptr, raw.len, (const uint8_t *)"\\", 1) == SIZE_MAX) {
    *out = one_literal(p, raw);
    return true;
  }
  return text_parts(p, token, raw, 1, false, out);
}

static MsSpan append_suffix(Parser *p, MsSpan message, MsSpan suffix) {
  MsSpan parts[] = {message, suffix};
  return ms_message_join(p->arena, parts, MS_COUNT_OF(parts));
}

static MsSpan interpolation_suffix(Parser *p, uint32_t brace_column) {
  return parse_fmt(p,
                   " ('{' at column %u starts an interpolation in f\"...\" text; write \\{ and \\} "
                   "for literal braces, or drop the f)",
                   brace_column);
}

MS_NODISCARD static bool nested_body(Parser *n, bool eof_by_need, MsExpr **out) {
  if (!parse_expression(n, 0, out)) {
    return false;
  }
  parse_newlines(n);
  if (eof_by_need) {
    return parse_need(n, MS_T_Eof);
  }
  if (parse_kind(n) != MS_T_Eof) {
    MsToken at = parse_peek(n);
    parse_fail(n, at,
               parse_fmt(n,
                         "an interpolation holds one expression, found %S after it; close the brace after "
                         "the expression, or bind the rest to a name first",
                         parse_describe(n, at)));
    return false;
  }
  return true;
}

MS_NODISCARD static bool nested_expression(Parser *p, MsSpan src, const MsToken *tokens, size_t ntokens,
                                           size_t origin, MsSpan suffix, bool eof_by_need, MsExpr **out) {
  Parser n = {0};
  n.arena = p->arena;
  n.names = p->names;
  n.source = src;
  n.tokens = tokens;
  n.ntokens = ntokens;
  n.bounds = p->bounds;
  n.source_origin = origin;
  n.depth = p->depth;
  n.next_id = p->next_id;
  n.scratch = p->scratch;
  n.bytes = p->bytes;
  n.diag = p->diag;
  n.type_brackets = parse_compute_type_brackets(p->arena, tokens, ntokens);
  size_t scratch = n.scratch->len, bytes = n.bytes->len;
  MsExpr *value = NULL;
  bool ok = nested_body(&n, eof_by_need, &value);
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

static MsPos shift_position(const Parser *p, MsToken token, size_t at, size_t source_length, MsPos point) {
  MsSpan full = parse_text(p, token);
  uint32_t limit = (uint32_t)source_length + 1;
  return text_pos(token.pos, full, at - 1 + (point.offset < limit ? point.offset : limit), p->bounds);
}

MS_NODISCARD static bool interpolation_wrapped(Parser *p, MsToken token, size_t at, MsSpan source, MsExpr **out) {
  MsPos open_pos = text_pos(token.pos, parse_text(p, token), at - 1, p->bounds);
  MsSpan suffix = interpolation_suffix(p, open_pos.column);
  MsSpan wrapped = ms_message_format(p->arena, "(%S)", source);
  MsLexed lexed;
  MsDiag ld;
  if (!ms_lex(p->arena, wrapped, &lexed, &ld)) {
    ld.pos = shift_position(p, token, at, source.len, ld.pos);
    if (ld.has_end) {
      ld.end = shift_position(p, token, at, source.len, ld.end);
    }
    if (ld.has_fix) {
      ld.fix_pos = shift_position(p, token, at, source.len, ld.fix_pos);
      ld.fix_end = shift_position(p, token, at, source.len, ld.fix_end);
    }
    ld.message = append_suffix(p, ld.message, suffix);
    *p->diag = ld;
    return false;
  }
  size_t closing = lexed.ntokens - 3;
  MsToken *toks = lexed.tokens;
  __builtin_memmove(toks + closing, toks + closing + 1, (lexed.ntokens - closing - 1) * sizeof(MsToken));
  size_t nt = lexed.ntokens - 1;
  __builtin_memmove(toks, toks + 1, (nt - 1) * sizeof(MsToken));
  nt--;
  for (size_t k = 0; k < nt; k++) {
    toks[k].pos = shift_position(p, token, at, source.len, toks[k].pos);
    toks[k].end = shift_position(p, token, at, source.len, toks[k].end);
  }
  return nested_expression(p, lexed.source, toks, nt, p->source_origin + token.lo + at - 1, suffix, true, out);
}

MS_NODISCARD static bool interpolation(Parser *p, MsToken token, size_t at, MsSpan source, MsPos position,
                                       MsExpr **out) {
  MsSpan suffix = interpolation_suffix(p, position.column - 1);
  size_t origin = p->source_origin + token.lo + at;
  MsToken *tokens;
  size_t nt;
  MsDiag ld;
  if (!ms_lex_interpolation(p->arena, source, origin, p->bounds, &tokens, &nt, &ld)) {
    return interpolation_wrapped(p, token, at, source, out);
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

/* ---- imports and module loop ---- */

MS_NODISCARD static bool import_path(Parser *p, MsSpan *out) {
  MsToken token = {0};
  if (!parse_need_token(p, MS_T_String, &token) || !parse_single_line(p, token, "import paths")) {
    return false;
  }
  TextParts parts = {0};
  if (!parse_text_parts_of(p, token, &parts)) {
    return false;
  }
  if (!parse_plain_text(parts, out)) {
    parse_fail(p, token,
               ms_span_of_text("import paths cannot interpolate; write the path as plain text without {…}"));
    return false;
  }
  return true;
}

typedef struct ImportName {
  MsToken name, local;
} ImportName;

MS_NODISCARD static bool import_names(Parser *p, bool wrapped, uint32_t *count, ImportName **out) {
  size_t m = parse_mark(p);
  for (;;) {
    ImportName n = {0};
    if (!parse_need_token(p, MS_T_Name, &n.name)) {
      return false;
    }
    n.local = n.name;
    if (parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "as")) {
      (void)parse_next(p);
      if (!parse_need_token(p, MS_T_Name, &n.local)) {
        return false;
      }
    }
    parse_push(p, &n, sizeof n);
    if (!parse_take(p, MS_T_Comma) || (wrapped && parse_kind(p) == MS_T_RParen)) {
      break;
    }
  }
  *out = parse_finish(p, m, count, sizeof(ImportName), _Alignof(ImportName));
  return true;
}

static void push_imports(Parser *p, ImportList *imports, MsPos pos, const ImportName *names, uint32_t n,
                         MsSpan path) {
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
}

MS_NODISCARD static bool import_statement(Parser *p, ImportList *imports) {
  MsPos pos = parse_previous(p).pos;
  if (parse_kind(p) == MS_T_Star) {
    parse_fail(p, parse_peek(p),
               ms_span_of_text("namespace and wildcard imports are unsupported; import individual exports "
                               "with 'import Name, OtherName from \"./module.ms\"'"));
    return false;
  }
  if (parse_kind(p) == MS_T_LBrace || parse_kind(p) == MS_T_BlockOpen) {
    parse_fail(p, parse_peek(p),
               ms_span_of_text("imports take no braces; write 'import a, b from \"path.ms\"', or 'import (a, "
                               "b) from \"path.ms\"' to wrap across lines"));
    return false;
  }
  bool wrapped = parse_take(p, MS_T_LParen);
  for (;;) {
    uint32_t n;
    ImportName *names = NULL;
    if (!import_names(p, wrapped, &n, &names)) {
      return false;
    }
    bool close_after = wrapped && parse_kind(p) == MS_T_RParen;
    if (close_after && !parse_need(p, MS_T_RParen)) {
      return false;
    }
    MsSpan path = {0};
    if (!parse_need_from(p) || !import_path(p, &path)) {
      return false;
    }
    push_imports(p, imports, pos, names, n, path);
    if (!wrapped || close_after) {
      break;
    }
    if (parse_list_stop(p, MS_T_RParen)) {
      if (!parse_need(p, MS_T_RParen)) {
        return false;
      }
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
      parse_fail(p, parse_peek(p), ms_span_of_text("imports read: import name, other from \"path.ms\""));
      return false;
    }
    MsToken export_tok = parse_peek(p);
    bool exported = parse_take(p, MS_T_Export);
    MsDecl *d = NULL;
    if (!parse_declaration(p, &d)) {
      return false;
    }
    if (exported && (d->kind == MS_D_IMPL || d->kind == MS_D_TEST)) {
      parse_fail(
          p, export_tok,
          ms_span_of_text("only types, enums, interfaces, and named functions can be exported; remove "
                          "'export' before this method, test, or bench (a method is exported with its type)"));
      return false;
    }
    d->is_exported = exported;
    decl_list_push(decls, d);
  }
  return true;
}

static void *copy_out(MsArena *arena, const void *items, size_t count, size_t size, size_t alignment) {
  size_t bytes = 0;
  if (!ms_size_mul(count, size, &bytes)) {
    ms_fatal(MS_FATAL_OVERFLOW, "module size overflows");
  }
  void *copy = ms_arena_alloc(arena, bytes ? bytes : 1, alignment);
  if (bytes != 0) {
    __builtin_memcpy(copy, items, bytes);
  }
  return copy;
}

bool ms_parse(MsArena *arena, MsNames *names, MsSpan source, MsModule *out, MsDiag *diag) {
  return ms_parse_chunk(arena, names, source, (MsChunk){0}, out, diag);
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

static bool find_imports_prefix_end(MsSpan source, size_t *end_out) {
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
        continue;
      }
      if (c == '/' && i + 1 < line_end && source.ptr[i + 1] == '/') {
        break;
      }
      if (c == '"') {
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
  *end_out = pos;
  return true;
}

bool ms_parse_imports_only(MsArena *arena, MsNames *names, MsSpan source, MsModule *out) {
  size_t prefix_end = 0;
  if (!find_imports_prefix_end(source, &prefix_end)) {
    return false;
  }
  MsDiag diag = {0};
  return ms_parse(arena, names, ms_span_of(source.ptr, prefix_end), out, &diag) && out->ndecls == 0;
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
    out->imports = copy_out(arena, imports.ptr, imports.len, sizeof(MsImport), _Alignof(MsImport));
    out->ndecls = (uint32_t)decls.len;
    out->decls = copy_out(arena, decls.ptr, decls.len, sizeof(MsDecl *), _Alignof(MsDecl *));
    out->node_count = p.next_id;
    out->nredundant_error = (uint32_t)st.redundant.len;
    out->redundant_error = copy_out(arena, st.redundant.ptr, st.redundant.len, sizeof(MsOffsetRange),
                                    _Alignof(MsOffsetRange));
  }
  free_stacks(&st);
  import_list_free(&imports);
  decl_list_free(&decls);
  return ok;
}

bool ms_parse_chunk(MsArena *arena, MsNames *names, MsSpan source, MsChunk chunk, MsModule *out,
                    MsDiag *diag) {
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
    *log = copy_out(arena, seen.ptr, kept, sizeof(MsBodyRange), _Alignof(MsBodyRange));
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
    parse_fail(&p, parse_peek(&p), ms_span_of_text("the bundled standard library's body index is stale"));
    ok = false;
  }
  free_stacks(&st);
  return ok;
}
