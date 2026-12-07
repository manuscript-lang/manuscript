/* Owns the parser entry point: imports, the module loop and the exported API. */
#include "compiler/syntax/parse_internal.h"
#include "base/sort.h"

MS_LIST_DEFINE(ImportList, import_list, MsImport)
MS_LIST_DEFINE(DeclList, decl_list, MsDecl *)

/* ---- module ---- */

MS_NODISCARD static bool import_path(Parser *p, MsSpan *out) {
  MsToken token = {0};
  if (!parse_need_token(p, MS_T_String, &token))
    return false;
  if (!parse_single_line(p, token, "import paths"))
    return false;
  TextParts parts = {0};
  if (!parse_text_parts_of(p, token, &parts))
    return false;
  MsSpan result;
  if (!parse_plain_text(parts, &result)) {
    parse_fail(p, token,
               ms_span_of_text("import paths cannot interpolate; write the path as plain text without {…}"));
    return false;
  }
  *out = result;
  return true;
}

/* One imported name: `name`, or `name as local` to bind it under another name. */
typedef struct ImportName {
  MsToken name, local;
} ImportName;

MS_NODISCARD static bool import_names(Parser *p, bool wrapped, uint32_t *count, ImportName **out) {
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
  *out = parse_finish(p, m, count, sizeof(ImportName), _Alignof(ImportName));
  return true;
}

static void push_imports(Parser *p, ImportList *imports, MsPos pos, const ImportName *names, uint32_t n,
                         MsSpan path) {
  MsPos clause = names[0].name.pos;
  for (uint32_t i = 0; i < n; i++) {
    MsImport im;
    im.id = parse_new_id(p);
    im.pos = pos;
    im.clause = clause;
    im.name_pos = names[i].name.pos;
    im.name = parse_sym(p, names[i].name);
    im.local_pos = names[i].local.pos;
    im.local = parse_sym(p, names[i].local);
    im.path = path;
    import_list_push(imports, im);
  }
}

/* The rest of an import after `import`: `a, b from "path"`, `(a, b) from "path"`, or a group of
 * clauses `(a, b from "path", c from "other")`. */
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
    if (!import_names(p, wrapped, &n, &names))
      return false;
    if (wrapped && parse_kind(p) == MS_T_RParen) {
      if (!parse_need(p, MS_T_RParen))
        return false;
      if (!parse_need_from(p))
        return false;
      MsSpan path = {0};
      if (!import_path(p, &path))
        return false;
      push_imports(p, imports, pos, names, n, path);
      break;
    }
    if (!parse_need_from(p))
      return false;
    MsSpan path = {0};
    if (!import_path(p, &path))
      return false;
    push_imports(p, imports, pos, names, n, path);
    if (!wrapped) {
      break;
    }
    if (!parse_take(p, MS_T_Comma) || parse_kind(p) == MS_T_RParen) {
      if (!parse_need(p, MS_T_RParen))
        return false;
      break;
    }
  }
  if (!parse_end(p))
    return false;
  return true;
}

MS_NODISCARD static bool parse_module(Parser *p, ImportList *imports, DeclList *decls) {
  while (parse_kind(p) != MS_T_Eof) {
    parse_newlines(p);
    if (parse_kind(p) == MS_T_Eof) {
      break;
    }
    if (parse_take(p, MS_T_Import)) {
      if (!import_statement(p, imports))
        return false;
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
    if (!parse_declaration(p, &d))
      return false;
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

/* Copies a scratch list into the arena; the result is never NULL. */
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

static bool is_ident_byte(uint8_t c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static bool is_import_keyword_at(MsSpan source, size_t at) {
  if (at + 6 > source.len) {
    return false;
  }
  if (at > 0 && is_ident_byte(source.ptr[at - 1])) {
    return false;
  }
  if (__builtin_memcmp(source.ptr + at, "import", 6) != 0) {
    return false;
  }
  if (at + 6 == source.len) {
    return true;
  }
  const uint8_t next = source.ptr[at + 6];
  return next == ' ' || next == '\t' || next == '(' || next == '"' || next == '\r' || next == '\n';
}

/* Scans leading blank lines, `//` comments, and `import ...` statements (including multi-line `import (...)`).
 * Returns false if any standalone `import` keyword appears anywhere in the remainder or if the header looks
 * malformed (caller falls back to full `ms_parse`). */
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
  size_t scan = pos;
  while (scan + 6 <= source.len) {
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
  const MsSpan prefix = ms_span_of(source.ptr, prefix_end);
  if (!ms_parse(arena, names, prefix, out, &diag) || out->ndecls != 0) {
    return false;
  }
  return true;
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

/* The whole-file parse behind ms_parse_chunk and ms_parse_bodies. */
static bool parse_file(MsArena *arena, MsNames *names, MsSpan source, MsChunk chunk, const MsBodyRange *lazy,
                       size_t nlazy, BodyList *log, MsModule *out, MsDiag *diag);

bool ms_parse_chunk(MsArena *arena, MsNames *names, MsSpan source, MsChunk chunk, MsModule *out,
                    MsDiag *diag) {
  return parse_file(arena, names, source, chunk, NULL, 0, NULL, out, diag);
}

bool ms_parse_bodies(MsArena *arena, MsNames *names, MsSpan source, const MsBodyRange *lazy, size_t nlazy,
                     MsBodyRange **log, size_t *nlog, MsModule *module, MsDiag *diag) {
  BodyList seen = {0};
  const bool ok = parse_file(arena, names, source, (MsChunk){0}, lazy, nlazy, log != NULL ? &seen : NULL, module, diag);
  if (ok && log != NULL) {
    /* A backtracked parse can see a body twice; the later sighting, with the higher ids, is the one the file keeps. */
    size_t kept = 0;
    ms_sort((uint8_t *)seen.ptr, seen.len, sizeof(MsBodyRange), compare_ranges, NULL);
    for (size_t at = 0; at < seen.len; at++) {
      if (at + 1 < seen.len && seen.ptr[at + 1].start == seen.ptr[at].start) {
        continue;
      }
      seen.ptr[kept++] = seen.ptr[at];
    }
    *log = MS_ARENA_NEW_ARRAY(arena, MsBodyRange, kept ? kept : 1);
    if (kept != 0) {
      __builtin_memcpy(*log, seen.ptr, kept * sizeof(MsBodyRange));
    }
    *nlog = kept;
  }
  body_list_free(&seen);
  return ok;
}

bool ms_parse_body(MsArena *arena, MsNames *names, MsSpan source, MsBodyRange range, MsStmts *out, MsDiag *diag) {
  /* The text of the line before the body is blanked, not cut: the body's tokens keep their columns, and a
   * signature that spans lines leaves no unmatched `)` behind. */
  uint32_t from = range.start;
  while (from > 0 && source.ptr[from - 1] != '\n') {
    from--;
  }
  const size_t pad = range.start - from;
  uint8_t *buffer = ms_arena_alloc(arena, pad + (range.end - range.start), 1);
  __builtin_memset(buffer, ' ', pad);
  __builtin_memcpy(buffer + pad, source.ptr + range.start, range.end - range.start);
  MsLexed lexed;
  if (!ms_lex_at(arena, (MsSpan){buffer, pad + (range.end - range.start)}, from, range.line, &lexed, diag)) {
    return false;
  }
  ScratchList scratch = {0};
  ScratchList bytes = {0};
  OffsetList redundant = {0};
  Parser p = {.arena = arena,
              .names = names,
              .source = lexed.source,
              .tokens = lexed.tokens,
              .ntokens = lexed.ntokens,
              .bounds = &lexed.bounds,
              .type_brackets = parse_compute_type_brackets(arena, lexed.tokens, lexed.ntokens),
              .scratch = &scratch,
              .bytes = &bytes,
              .redundant_error = &redundant,
              .next_id = range.first_id,
              .diag = diag};
  while (p.at < p.ntokens && p.tokens[p.at].pos.offset < range.start) {
    p.at++;
  }
  bool ok = parse_statement_suite(&p, false, true, out);
  if (ok && p.next_id != range.end_id) {
    parse_fail(&p, parse_peek(&p), ms_span_of_text("the bundled standard library's body index is stale"));
    ok = false;
  }
  scratch_list_free(&scratch);
  scratch_list_free(&bytes);
  offset_list_free(&redundant);
  return ok;
}

static bool parse_file(MsArena *arena, MsNames *names, MsSpan source, MsChunk chunk, const MsBodyRange *lazy,
                       size_t nlazy, BodyList *log, MsModule *out, MsDiag *diag) {
  *out = (MsModule){0};
  MsLexed lexed;
  MsSpan text = source;
  if (nlazy != 0) {
    /* Where a body stood, `{`, blanks and `}`: offsets and line breaks stay, and the lexer has little to read. */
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
    text = (MsSpan){blank, source.len};
  }
  if (!ms_lex_at(arena, text, chunk.base_offset, chunk.base_line, &lexed, diag)) {
    return false;
  }
  ScratchList scratch = {0};
  ScratchList bytes = {0};
  ImportList imports = {0};
  DeclList decls = {0};
  OffsetList redundant = {0};
  Parser p = {.arena = arena,
              .names = names,
              .source = lexed.source,
              .tokens = lexed.tokens,
              .ntokens = lexed.ntokens,
              .bounds = &lexed.bounds,
              .type_brackets = parse_compute_type_brackets(arena, lexed.tokens, lexed.ntokens),
              .scratch = &scratch,
              .bytes = &bytes,
              .redundant_error = &redundant,
              .next_id = chunk.first_id,
              .lazy = lazy,
              .nlazy = nlazy,
              .log = log,
              .diag = diag};
  bool ok = parse_module(&p, &imports, &decls);
  if (ok) {
    out->nimports = (uint32_t)imports.len;
    out->imports = copy_out(arena, imports.ptr, imports.len, sizeof(MsImport), _Alignof(MsImport));
    out->ndecls = (uint32_t)decls.len;
    out->decls = copy_out(arena, decls.ptr, decls.len, sizeof(MsDecl *), _Alignof(MsDecl *));
    out->node_count = p.next_id;
    out->nredundant_error = (uint32_t)redundant.len;
    out->redundant_error = copy_out(arena, redundant.ptr, redundant.len, sizeof(MsOffsetRange), _Alignof(MsOffsetRange));
  }
  scratch_list_free(&scratch);
  scratch_list_free(&bytes);
  import_list_free(&imports);
  decl_list_free(&decls);
  offset_list_free(&redundant);
  return ok;
}
