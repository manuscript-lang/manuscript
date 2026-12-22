/* lsp/lsp_symbols.c: the outline: one symbol per declaration with its fields, cases and methods as children. */
#include "lsp/lsp_internal.h"
#include "lsp/lsp_symbols.h"
#include "base/alloc.h"

#include <stdlib.h>
#include <string.h>

#include "compiler/check/program.h"
#include "compiler/syntax/ast.h"
#include "tooling/format.h"
#include "compiler/syntax/lex.h"
#include "tooling/decl_header.h"

enum { KIND_FUNCTION = 12, KIND_CONSTANT = 14, KIND_CLASS = 5, KIND_ENUM = 10, KIND_INTERFACE = 11, KIND_METHOD = 6,
       KIND_FIELD = 8, KIND_ENUM_MEMBER = 22 };

typedef struct Outline {
  const MsCheckProgram *program;
  MsSpan source;
  LspLines lines; /* the lines of `source`: positions by binary search */
  MsArena *arena; /* holds the declaration headers shown as details */
} Outline;

static void write_range(MsStrBuild *out, LspPosition start, LspPosition end) {
  ms_strbuild_printf(out, "{\"start\":{\"line\":%zu,\"character\":%zu},\"end\":{\"line\":%zu,\"character\":%zu}}", start.line,
                     start.character, end.line, end.character);
}

/* The range of `name` on the declaration's line, else an empty range at the offset. */
static void selection(const Outline *outline, MsStrBuild *out, size_t offset, MsSpan name) {
  size_t at;
  if (lsp_header(outline->source, offset, name, &at)) {
    write_range(out, lsp_lines_position(&outline->lines, at), lsp_lines_position(&outline->lines, at + name.len));
  } else {
    const LspPosition position = lsp_lines_position(&outline->lines, offset);
    write_range(out, position, position);
  }
}

/* The end of the block that precedes `next`, without trailing blank space. */
static size_t block_end(const Outline *outline, size_t next) {
  const MsSpan text = outline->source;
  if (next > text.len) next = text.len;
  if (next < text.len) {
    while (next > 0 && text.ptr[next - 1] != '\n') next--;
  }
  while (next > 0 && (text.ptr[next - 1] == ' ' || text.ptr[next - 1] == '\t' || text.ptr[next - 1] == '\r' ||
                      text.ptr[next - 1] == '\n')) {
    next--;
  }
  return next;
}

static MsSpan name_text(const Outline *outline, MsName name) {
  return ms_names_span(outline->program->names, name);
}

static void write_method(const Outline *outline, MsStrBuild *out, bool *first, const MsMethod *method, size_t end) {
  const MsSpan name = name_text(outline, method->func.name);
  const size_t offset = method->pos.offset;
  if (!*first) ms_strbuild_append_byte(out, ',');
  *first = false;
  ms_strbuild_append_text(out, "{\"name\":");
  lsp_json_string(out, name);
  ms_strbuild_printf(out, ",\"detail\":\"\",\"kind\":%d,\"range\":", KIND_METHOD);
  write_range(out, lsp_lines_position(&outline->lines, offset), lsp_lines_position(&outline->lines, end > offset ? end : offset));
  ms_strbuild_append_text(out, ",\"selectionRange\":");
  selection(outline, out, offset, name);
  ms_strbuild_append_byte(out, '}');
}

static void write_methods(const Outline *outline, MsStrBuild *out, bool *first, MsMethod *const *methods, uint32_t count,
                          size_t decl_end) {
  for (uint32_t i = 0; i < count; i++) {
    const size_t end = i + 1 < count ? block_end(outline, methods[i + 1]->pos.offset) : decl_end;
    write_method(outline, out, first, methods[i], end);
  }
}

static const MsSymbol *symbol_of(const Outline *outline, uint32_t module, const MsDecl *decl, MsName name) {
  const MsSymbolId *id = ms_scope_get(&outline->program->modules.ptr[module].scope, name);
  if (id == NULL || *id == 0) return NULL;
  const MsSymbol *symbol = &outline->program->symbols.ptr[*id];
  return symbol->decl == decl ? symbol : NULL;
}

static void write_declaration(const Outline *outline, MsStrBuild *out, uint32_t module, const MsDecl *decl, size_t end) {
  MsStrBuild name = ms_strbuild_new();
  MsStrBuild detail = ms_strbuild_new();
  int kind = KIND_FUNCTION;
  MsSpan selection_name = {0};
  MsName declared = 0;
  (void)ms_decl_name(decl, &declared);
  if (decl->kind != MS_D_IMPL && decl->kind != MS_D_TEST) {
    selection_name = name_text(outline, declared);
    ms_strbuild_append(&name, selection_name);
    const MsSymbol *symbol = symbol_of(outline, module, decl, declared);
    if (symbol != NULL && decl->kind == MS_D_FN && lsp_function_detail(outline->arena, &detail, outline->source, decl->pos.offset, selection_name)) {
      /* The parameters and result as the formatter writes the declaration. */
    } else if (symbol != NULL && (decl->kind == MS_D_FN || decl->kind == MS_D_CONST) && symbol->ty != MS_TY_NONE &&
        !ms_ty_is_invalid(&outline->program->types, symbol->ty)) {
      ms_ty_show(&detail, outline->program->names, &outline->program->types, symbol->ty);
    }
    if (decl->kind == MS_D_CONST) kind = KIND_CONSTANT;
  }
  switch (decl->kind) {
  case MS_D_TYPE:
  case MS_D_ALIAS: kind = KIND_CLASS; break;
  case MS_D_ENUM: kind = KIND_ENUM; break;
  case MS_D_INTERFACE: kind = KIND_INTERFACE; break;
  case MS_D_IMPL:
    kind = KIND_CLASS;
    ms_strbuild_append(&name, name_text(outline, decl->u.impl.receiver->name));
    break;
  case MS_D_TEST:
    ms_strbuild_append_text(&name, decl->u.test.verify ? "verify " : decl->u.test.bench ? "bench " : "test ");
    ms_strbuild_append(&name, decl->u.test.name);
    break;
  default: break;
  }
  ms_strbuild_append_text(out, "{\"name\":");
  lsp_json_string(out, ms_strbuild_span(&name));
  ms_strbuild_append_text(out, ",\"detail\":");
  lsp_json_string(out, ms_strbuild_span(&detail));
  ms_strbuild_printf(out, ",\"kind\":%d,\"range\":", kind);
  write_range(out, lsp_lines_position(&outline->lines, decl->pos.offset), lsp_lines_position(&outline->lines, end));
  ms_strbuild_append_text(out, ",\"selectionRange\":");
  selection(outline, out, decl->pos.offset, selection_name);
  MsStrBuild children = ms_strbuild_new();
  bool first = true;
  if (decl->kind == MS_D_TYPE) {
    for (uint32_t i = 0; i < decl->u.type.fields.len; i++) {
      const MsParam *field = decl->u.type.fields.ptr[i];
      const MsSpan field_name = name_text(outline, field->name);
      size_t line_end = field->pos.offset;
      while (line_end < outline->source.len && outline->source.ptr[line_end] != '\n') line_end++;
      if (line_end > field->pos.offset && outline->source.ptr[line_end - 1] == '\r') line_end--;
      if (!first) ms_strbuild_append_byte(&children, ',');
      first = false;
      ms_strbuild_append_text(&children, "{\"name\":");
      lsp_json_string(&children, field_name);
      ms_strbuild_printf(&children, ",\"kind\":%d,\"range\":", KIND_FIELD);
      size_t at = field->pos.offset;
      (void)lsp_header(outline->source, field->pos.offset, field_name, &at);
      write_range(&children, lsp_lines_position(&outline->lines, at), lsp_lines_position(&outline->lines, line_end));
      ms_strbuild_append_text(&children, ",\"selectionRange\":");
      selection(outline, &children, field->pos.offset, field_name);
      ms_strbuild_append_byte(&children, '}');
    }
  } else if (decl->kind == MS_D_ENUM) {
    for (uint32_t i = 0; i < decl->u.enumeration.cases.len; i++) {
      const MsCase *item = decl->u.enumeration.cases.ptr[i];
      const MsSpan case_name = name_text(outline, item->name);
      if (!first) ms_strbuild_append_byte(&children, ',');
      first = false;
      ms_strbuild_append_text(&children, "{\"name\":");
      lsp_json_string(&children, case_name);
      ms_strbuild_printf(&children, ",\"kind\":%d,\"range\":", KIND_ENUM_MEMBER);
      selection(outline, &children, item->pos.offset, case_name);
      ms_strbuild_append_text(&children, ",\"selectionRange\":");
      selection(outline, &children, item->pos.offset, case_name);
      ms_strbuild_append_byte(&children, '}');
    }
  } else if (decl->kind == MS_D_INTERFACE) {
    write_methods(outline, &children, &first, decl->u.iface.methods.ptr, decl->u.iface.methods.len, end);
  } else if (decl->kind == MS_D_IMPL) {
    write_methods(outline, &children, &first, decl->u.impl.methods.ptr, decl->u.impl.methods.len, end);
  }
  if (!first) {
    ms_strbuild_append_text(out, ",\"children\":[");
    ms_strbuild_append(out, ms_strbuild_span(&children));
    ms_strbuild_append_byte(out, ']');
  }
  ms_strbuild_append_byte(out, '}');
  ms_strbuild_free(&name);
  ms_strbuild_free(&detail);
  ms_strbuild_free(&children);
}

void lsp_document_symbols(const LspDocList *docs, const LspDoc *doc, MsStrBuild *out) {
  LspAnalysis analysis;
  lsp_analyze(docs, doc, &analysis);
  MsArena scratch = ms_arena_new();
  ms_strbuild_append_byte(out, '[');
  const MsCheckProgram *program = &analysis.checked.program;
  for (uint32_t m = 0; analysis.resolved && m < program->user_modules; m++) {
    if (!ms_span_equal(analysis.paths[m], ms_string_span(&doc->path))) continue;
    Outline outline = {.program = program, .source = program->modules.ptr[m].source, .arena = &scratch};
    lsp_lines_init(&outline.lines, outline.source);
    const MsModule *tree = program->modules.ptr[m].tree;
    bool first = true;
    for (uint32_t i = 0; i < tree->ndecls; i++) {
      const MsDecl *decl = tree->decls[i];
      size_t next = i + 1 < tree->ndecls ? tree->decls[i + 1]->pos.offset : outline.source.len;
      /* A declaration that did not parse is not in the tree, but it still ends this one. */
      for (uint32_t k = 0; k < tree->nomitted; k++) {
        if (tree->omitted[k].start > decl->pos.offset && tree->omitted[k].start < next) next = tree->omitted[k].start;
      }
      size_t end = block_end(&outline, next);
      if (end < decl->pos.offset) end = decl->pos.offset;
      if (!first) ms_strbuild_append_byte(out, ',');
      first = false;
      write_declaration(&outline, out, m, decl, end);
    }
    lsp_lines_free(&outline.lines);
  }
  ms_strbuild_append_byte(out, ']');
  ms_arena_free(&scratch);
  lsp_analysis_release(&analysis);
}

bool lsp_format_document(const LspDoc *doc, MsStrBuild *out, MsStrBuild *error) {
  MsArena arena = ms_arena_new();
  MsStrBuild formatted = ms_strbuild_new();
  MsDiag diag;
  const MsSpan source = ms_string_span(&doc->text);
  const bool ok = ms_format(&arena, source, &formatted, &diag);
  if (!ok) {
    ms_strbuild_append(error, ms_string_span(&doc->path));
    ms_strbuild_printf(error, ":%u:%u: parse: ", diag.pos.line, diag.pos.column);
    ms_strbuild_append(error, diag.message);
  } else {
    ms_strbuild_append_text(out, "[{\"range\":");
    write_range(out, (LspPosition){0, 0}, lsp_position(source, source.len));
    ms_strbuild_append_text(out, ",\"newText\":");
    lsp_json_string(out, ms_strbuild_span(&formatted));
    ms_strbuild_append_text(out, "}]");
  }
  ms_strbuild_free(&formatted);
  ms_arena_free(&arena);
  return ok;
}

typedef struct Fold {
  size_t start, end;
  bool imports; /* the leading import statements, reported as kind "imports" so editors can fold them on open */
} Fold;

MS_LIST_DEFINE(FoldList, fold_list, Fold)
MS_LIST_DEFINE(LineStack, line_stack, size_t)

static int compare_fold(const void *left, const void *right) {
  const Fold *a = left, *b = right;
  if (a->start != b->start) return a->start < b->start ? -1 : 1;
  return a->end == b->end ? 0 : (a->end < b->end ? -1 : 1);
}

static size_t indent_columns(MsSpan line) {
  size_t columns = 0;
  for (size_t i = 0; i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t'); i++) columns += line.ptr[i] == '\t' ? 4 : 1;
  return columns;
}

static bool blank(MsSpan line) {
  for (size_t i = 0; i < line.len; i++) {
    if (line.ptr[i] != ' ' && line.ptr[i] != '\t' && line.ptr[i] != '\r') return false;
  }
  return true;
}

/* Source that does not lex keeps forgiving folding by indentation. */
static void fold_by_indentation(MsSpan source, FoldList *folds) {
  LineStack starts = {0}; /* line start offsets */
  size_t at = 0;
  while (at <= source.len) {
    line_stack_push(&starts, at);
    const uint8_t *newline = at < source.len ? memchr(source.ptr + at, '\n', source.len - at) : NULL;
    if (newline == NULL) break;
    at = (size_t)(newline - source.ptr) + 1;
  }
  for (size_t start = 0; start < starts.len; start++) {
    const size_t from = starts.ptr[start];
    size_t to = start + 1 < starts.len ? starts.ptr[start + 1] - 1 : source.len;
    const MsSpan line = ms_span_of(source.ptr + from, to - from);
    if (!lsp_line_opens_suite(line)) continue;
    const size_t level = indent_columns(line);
    size_t end = start;
    for (size_t next = start + 1; next < starts.len; next++) {
      const size_t next_from = starts.ptr[next];
      const size_t next_to = next + 1 < starts.len ? starts.ptr[next + 1] - 1 : source.len;
      const MsSpan content = ms_span_of(source.ptr + next_from, next_to - next_from);
      if (blank(content)) continue;
      if (indent_columns(content) <= level) break;
      end = next;
    }
    if (end > start) fold_list_push(folds, (Fold){start, end, false});
  }
  line_stack_free(&starts);
}

void lsp_folding_ranges(const LspDoc *doc, MsStrBuild *out) {
  MsArena arena = ms_arena_new();
  MsLexed lexed;
  MsDiag diag;
  FoldList folds = {0};
  const MsSpan source = ms_string_span(&doc->text);
  if (ms_lex(&arena, source, &lexed, &diag)) {
    /* Blocks end at their last code token before the closing brace, excluding trailing comments. */
    LineStack starts = {0};
    size_t last = 0;
    size_t import_depth = 0, import_start = 0, import_end = 0;
    bool in_import = false, has_imports = false, imports_done = false;
    for (size_t i = 0; i < lexed.ntokens; i++) {
      const MsToken *token = &lexed.tokens[i];
      if (!in_import && has_imports && token->kind != MS_T_Import && token->kind != MS_T_Comment && token->kind != MS_T_Newline) imports_done = true;
      if (token->kind == MS_T_Import && starts.len == 0 && !imports_done) {
        if (!has_imports) import_start = token->pos.line - 1;
        has_imports = in_import = true;
      }
      if (in_import) {
        if (token->kind == MS_T_LParen) import_depth++;
        if (token->kind == MS_T_RParen && import_depth > 0) import_depth--;
        if (token->kind == MS_T_Newline && import_depth == 0) in_import = false;
        else if (token->kind != MS_T_Comment && token->kind != MS_T_Newline) import_end = token->end.line - 1;
      }
      if (token->kind == MS_T_BlockOpen) {
        line_stack_push(&starts, token->pos.line - 1);
      } else if (token->kind == MS_T_BlockClose) {
        if (starts.len > 0) {
          const size_t start = starts.ptr[--starts.len];
          if (last > start) fold_list_push(&folds, (Fold){start, last, false});
        }
      } else if (token->kind != MS_T_Comment && token->kind != MS_T_Newline && token->kind != MS_T_Eof) {
        last = token->end.line - 1;
      }
    }
    line_stack_free(&starts);
    if (has_imports && import_end > import_start) fold_list_push(&folds, (Fold){import_start, import_end, true});
  } else {
    fold_by_indentation(source, &folds);
  }
  if (folds.len > 1) qsort(folds.ptr, folds.len, sizeof(Fold), compare_fold);
  ms_strbuild_append_byte(out, '[');
  for (size_t i = 0; i < folds.len; i++) {
    if (i > 0) ms_strbuild_append_byte(out, ',');
    ms_strbuild_printf(out, "{\"startLine\":%zu,\"endLine\":%zu,\"kind\":\"%s\"}", folds.ptr[i].start, folds.ptr[i].end, folds.ptr[i].imports ? "imports" : "region");
  }
  ms_strbuild_append_byte(out, ']');
  fold_list_free(&folds);
  ms_arena_free(&arena);
}

/* ---- Semantic tokens (merged from lsp_semantic.c) ---- */
/* lsp/lsp_semantic.c: semantic tokens. Every token of the text is classified from its lexeme; names the checker
 * resolved take the kind of what they denote. Text that does not lex falls back to the forgiving scanner. */



enum { TOK_KIND_KEYWORD, TOK_KIND_VARIABLE, TOK_KIND_NUMBER, TOK_KIND_STRING, TOK_KIND_COMMENT, TOK_KIND_FUNCTION, TOK_KIND_TYPE, TOK_KIND_PROPERTY,
       TOK_KIND_PARAMETER, TOK_KIND_ENUM_MEMBER, TOK_TOK_KIND_TYPE_PARAMETER };

typedef enum Lex { LEX_NAME, LEX_NUMBER, LEX_STRING, LEX_COMMENT, LEX_KEYWORD, LEX_SKIP } Lex;

typedef struct SemanticToken {
  Lex kind;
  bool previous_fn, previous_type;
  bool receiver; /* the receiver type of `fn Type.method` or `fn Type[T].method` */
  bool bound;    /* a capitalized name inside the brackets of such a receiver: a bound on its parameter */
  size_t start, end;
} SemanticToken;

MS_LIST_DEFINE(SemanticList, semantic_list, SemanticToken)

static bool is_keyword_text(MsSpan text) {
  const MsTok kind = ms_tok_from_word(text);
  return kind != MS_T_Name && kind != MS_T_Underscore; /* `_` is a name to the editor */
}

static MsSpan lexeme(MsSpan source, const SemanticToken *token) {
  return ms_span_of(source.ptr + token->start, token->end - token->start);
}

/* `opaque` is contextual: a keyword only in front of `type` or `enum`. */
static void mark_opaque(MsSpan source, SemanticList *tokens) {
  for (size_t i = 1; i < tokens->len; i++) {
    SemanticToken *previous = &tokens->ptr[i - 1];
    if (previous->kind == LEX_NAME && ms_span_is_text(lexeme(source, previous), "opaque") &&
        tokens->ptr[i].kind == LEX_KEYWORD &&
        (ms_span_is_text(lexeme(source, &tokens->ptr[i]), "type") || ms_span_is_text(lexeme(source, &tokens->ptr[i]), "enum"))) {
      previous->kind = LEX_KEYWORD;
    }
  }
}

static bool word_is(MsSpan source, const SemanticList *tokens, size_t at, const char *word) {
  return at < tokens->len && ms_span_is_text(lexeme(source, &tokens->ptr[at]), word);
}

/* `move` and `hold` are contextual: a keyword only before a name, `var` or `fn` (the parser's mode rule). */
static void mark_modes(MsSpan source, SemanticList *tokens) {
  for (size_t i = 0; i + 1 < tokens->len; i++) {
    SemanticToken *token = &tokens->ptr[i];
    if (token->kind != LEX_NAME) continue;
    const MsSpan text = lexeme(source, token);
    if (!ms_span_is_text(text, "move") && !ms_span_is_text(text, "hold")) continue;
    const SemanticToken *next = &tokens->ptr[i + 1];
    if (next->kind == LEX_NAME || word_is(source, tokens, i + 1, "var") || word_is(source, tokens, i + 1, "fn")) {
      token->kind = LEX_KEYWORD;
    }
  }
}

/* Whether the name at `i` follows `fn`, optionally with `var` or `move` between. */
static bool receiver_position(MsSpan source, const SemanticList *tokens, size_t i) {
  if (i >= 1 && word_is(source, tokens, i - 1, "fn")) return true;
  return i >= 2 && (word_is(source, tokens, i - 1, "var") || word_is(source, tokens, i - 1, "move")) &&
         word_is(source, tokens, i - 2, "fn");
}

/* Marks the receiver name of `fn [var|move] Type[...].method`: a type, not the function. */
static void mark_receivers(MsSpan source, SemanticList *tokens) {
  for (size_t i = 0; i < tokens->len; i++) {
    if (tokens->ptr[i].kind != LEX_NAME || !receiver_position(source, tokens, i)) continue;
    size_t next = i + 1;
    size_t bounds[64];
    size_t bound_count = 0;
    if (word_is(source, tokens, next, "[")) {
      size_t depth = 0;
      while (next < tokens->len) {
        const MsSpan text = lexeme(source, &tokens->ptr[next]);
        if (ms_span_is_text(text, "[")) depth++;
        else if (ms_span_is_text(text, "]")) depth--;
        else if (tokens->ptr[next].kind == LEX_NAME && text.len > 0 && text.ptr[0] >= 'A' && text.ptr[0] <= 'Z' &&
                 bound_count < 64) bounds[bound_count++] = next;
        next++;
        if (depth == 0) break;
      }
    }
    if (word_is(source, tokens, next, ".")) {
      tokens->ptr[i].receiver = true;
      for (size_t b = 0; b < bound_count; b++) tokens->ptr[bounds[b]].bound = true;
    }
  }
}

static int compare_start(const void *left, const void *right) {
  const SemanticToken *a = left, *b = right;
  return a->start == b->start ? 0 : (a->start < b->start ? -1 : 1);
}

static void scan(MsSpan source, SemanticList *tokens) {
  MsArena arena = ms_arena_new();
  MsLexed lexed;
  MsDiag diag;
  if (ms_lex(&arena, source, &lexed, &diag)) {
    MsTok previous = MS_T_Eof;
    for (size_t i = 0; i < lexed.ntokens; i++) {
      const MsToken *t = &lexed.tokens[i];
      Lex kind;
      switch ((MsTok)t->kind) {
      case MS_T_Name: kind = LEX_NAME; break;
      case MS_T_Number:
      case MS_T_Byte: kind = LEX_NUMBER; break;
      case MS_T_String: kind = LEX_STRING; break;
      case MS_T_Comment: kind = LEX_COMMENT; break;
      case MS_T_Newline:
      case MS_T_BlockOpen:
      case MS_T_BlockClose:
      case MS_T_Eof: kind = LEX_SKIP; break;
      default: {
        const char first = ms_tok_str((MsTok)t->kind)[0];
        kind = first >= 'a' && first <= 'z' ? LEX_KEYWORD : LEX_SKIP;
      }
      }
      const bool zero_width = t->end.offset <= t->pos.offset;
      const MsTok before = previous;
      previous = (MsTok)t->kind;
      /* Newline and Eof take no source text and share their offset with the next token; qsort leaves
       * equal keys in any order, and where one landed between `fn` and its receiver the receiver lost its kind. */
      if (zero_width) continue;
      semantic_list_push(tokens, (SemanticToken){.kind = kind,
                                                 .previous_fn = before == MS_T_Fn,
                                                 .previous_type = before == MS_T_Type || before == MS_T_Enum,
                                                 .start = t->pos.offset,
                                                 .end = t->end.offset});
    }
    /* The strict lexer drops comments, as the oracle's does: only the forgiving scan below colours them. */
    if (tokens->len > 1) qsort(tokens->ptr, tokens->len, sizeof(SemanticToken), compare_start);
  } else {
    /* The text does not lex: fall back to the forgiving scanner. */
    LspTokenList scanned = {0};
    lsp_scan_tokens(source, &scanned);
    MsSpan previous = {0};
    for (size_t i = 0; i < scanned.len; i++) {
      const LspEditorToken *t = &scanned.ptr[i];
      const MsSpan text = ms_span_of(source.ptr + t->start, t->end - t->start);
      Lex kind = LEX_SKIP;
      if (t->kind == LSP_TOKEN_NAME) {
        kind = is_keyword_text(text) ? LEX_KEYWORD : (text.ptr[0] >= '0' && text.ptr[0] <= '9' ? LEX_NUMBER : LEX_NAME);
      } else if (t->kind == LSP_TOKEN_STRING) {
        kind = LEX_STRING;
      } else if (t->kind == LSP_TOKEN_COMMENT) {
        kind = LEX_COMMENT;
      }
      semantic_list_push(tokens, (SemanticToken){.kind = kind,
                                                 .previous_fn = ms_span_is_text(previous, "fn"),
                                                 .previous_type = ms_span_is_text(previous, "type") || ms_span_is_text(previous, "enum"),
                                                 .start = t->start,
                                                 .end = t->end});
      previous = t->kind == LSP_TOKEN_NAME ? text : (MsSpan){0};
    }
    lsp_token_list_free(&scanned);
  }
  ms_arena_free(&arena);
  mark_opaque(source, tokens);
  mark_modes(source, tokens);
  mark_receivers(source, tokens);
}

static uint8_t kind_of(const MsCheckProgram *program, const MsOccurrence *entry) {
  if (entry->id.kind == MS_ID_FIELD) return TOK_KIND_PROPERTY;
  if (entry->id.kind == MS_ID_PARAMETER) return TOK_KIND_PARAMETER;
  if (entry->id.kind == MS_ID_CASE) return TOK_KIND_ENUM_MEMBER;
  /* A bare standard constructor (`null`, `ok`) is a native; only its type tells it from a native function. */
  if (entry->id.kind == MS_ID_NATIVE && entry->ty != MS_TY_NONE && ms_ty_kind(&program->types, entry->ty) != MS_TY_FUNCTION) {
    return TOK_KIND_ENUM_MEMBER;
  }
  if (entry->id.kind == MS_ID_TYPE_PARAMETER) return TOK_TOK_KIND_TYPE_PARAMETER;
  const MsSymbol *symbol = entry->symbol != 0 ? &program->symbols.ptr[entry->symbol] : NULL;
  if (symbol != NULL && symbol->kind == MS_SYMBOL_TYPE) return TOK_KIND_TYPE;
  const bool constant = symbol != NULL && symbol->decl != NULL && symbol->decl->kind == MS_D_CONST;
  if (entry->ty != MS_TY_NONE && ms_ty_kind(&program->types, entry->ty) == MS_TY_FUNCTION && !constant) return TOK_KIND_FUNCTION;
  return TOK_KIND_VARIABLE;
}


void lsp_semantic_tokens(const LspDocList *docs, const LspDoc *doc, MsStrBuild *out) {
  const MsSpan source = ms_string_span(&doc->text);
  SemanticList tokens = {0};
  scan(source, &tokens);
  LspAnalysis analysis;
  lsp_analyze(docs, doc, &analysis);
  /* The kind of the name starting at each byte offset, plus one; 0 when nothing resolved there. A table by offset
   * answers in one load where a scan of the list per name made a file's tokens quadratic. */
  uint8_t *resolved = ms_alloc_zeroed(source.len + 1);
  for (size_t i = 0; analysis.resolved && i < analysis.index.len; i++) {
    const MsOccurrence *entry = &analysis.index.ptr[i];
    if (entry->offset > source.len || !ms_span_equal(analysis.paths[entry->module], ms_string_span(&doc->path))) continue;
    const uint8_t kind = kind_of(&analysis.checked.program, entry);
    /* A bare constructor has an occurrence per identity (its case and its native); the case colours it. */
    if (resolved[entry->offset] == 0 || kind == TOK_KIND_ENUM_MEMBER) resolved[entry->offset] = (uint8_t)(kind + 1);
  }
  /* A written type is a type even when it has no declaration to index, like `Int`. */
  for (size_t i = 0; i < analysis.written.len; i++) {
    const MsWrittenType *site = &analysis.written.ptr[i];
    if (site->offset > source.len || !ms_span_equal(analysis.paths[site->module], ms_string_span(&doc->path)) || resolved[site->offset] != 0) continue;
    const bool variable = ms_ty_kind(&analysis.checked.program.types, site->ty) == MS_TY_VARIABLE;
    resolved[site->offset] = (uint8_t)((variable ? TOK_TOK_KIND_TYPE_PARAMETER : TOK_KIND_TYPE) + 1);
  }
  LspLines lines;
  lsp_lines_init(&lines, source);
  ms_strbuild_append_text(out, "{\"data\":[");
  size_t line = 0, character = 0;
  bool first = true;
  for (size_t i = 0; i < tokens.len; i++) {
    const SemanticToken *token = &tokens.ptr[i];
    int64_t kind;
    switch (token->kind) {
    case LEX_NAME: kind = TOK_KIND_VARIABLE; break;
    case LEX_NUMBER: kind = TOK_KIND_NUMBER; break;
    case LEX_STRING: kind = TOK_KIND_STRING; break;
    case LEX_COMMENT: kind = TOK_KIND_COMMENT; break;
    case LEX_KEYWORD: kind = TOK_KIND_KEYWORD; break;
    default: continue;
    }
    if (token->kind == LEX_NAME) {
      if (token->start <= source.len && resolved[token->start] != 0) kind = resolved[token->start] - 1;
      if (token->previous_fn) kind = TOK_KIND_FUNCTION;
      if (token->previous_type || token->receiver || (token->bound && kind == TOK_KIND_VARIABLE)) kind = TOK_KIND_TYPE;
    }
    /* A token that spans lines is reported one line at a time. */
    size_t at = token->start;
    while (at < token->end) {
      size_t stop = at;
      while (stop < token->end && source.ptr[stop] != '\n') stop++;
      size_t body = stop;
      if (body > at && source.ptr[body - 1] == '\r') body--;
      const LspPosition start = lsp_lines_position(&lines, at), end = lsp_lines_position(&lines, body);
      if (end.character > start.character) {
        const int64_t length = (int64_t)(end.character - start.character);
        int64_t delta = (int64_t)start.character;
        if (start.line == line) delta -= (int64_t)character;
        if (!first) ms_strbuild_append_byte(out, ',');
        first = false;
        ms_strbuild_printf(out, "%lld,%lld,%lld,%lld,0", (long long)((int64_t)start.line - (int64_t)line), (long long)delta,
                           (long long)length, (long long)kind);
        line = start.line;
        character = start.character;
      }
      at = stop + 1;
    }
  }
  ms_strbuild_append_text(out, "]}");
  lsp_lines_free(&lines);
  ms_free(resolved);
  semantic_list_free(&tokens);
  lsp_analysis_release(&analysis);
}
