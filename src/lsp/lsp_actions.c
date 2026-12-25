/* lsp/lsp_actions.c: code actions over one checked document. */
#include "lsp/lsp_actions.h"

#include "base/chars.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/sort.h"
#include "tooling/findings.h"
#include "lsp/lsp_workspace.h"
#include "compiler/syntax/parse.h"
#include "tooling/inspect.h"
#include "tooling/format.h"
#include "tooling/lint.h"

typedef struct Actions {
  const LspDocList *docs;
  const LspDoc *doc;
  MsSpan source;
  LspRange requested;
  const MsSpan *only;
  size_t only_count;
  MsStrBuild *out;
  bool first;
} Actions;

static bool wanted(const Actions *actions, const char *kind) {
  if (actions->only_count == 0) return true;
  const MsSpan have = ms_span_of_text(kind);
  for (size_t i = 0; i < actions->only_count; i++) {
    const MsSpan want = actions->only[i];
    if (ms_span_equal(have, want)) return true;
    if (have.len > want.len && ms_span_starts_with(have, want) && have.ptr[want.len] == '.') return true;
  }
  return false;
}

static bool eligible(const Actions *actions, LspRange range) {
  return range.start.line <= actions->requested.end.line && range.end.line >= actions->requested.start.line;
}

/* One text edit as JSON. */
static void append_edit(MsStrBuild *edits, LspRange range, MsSpan text) {
  if (ms_strbuild_span(edits).len > 0) ms_strbuild_append_byte(edits, ',');
  ms_strbuild_append_text(edits, "{\"range\":");
  lsp_json_range(edits, range);
  ms_strbuild_append_text(edits, ",\"newText\":");
  lsp_json_string(edits, text);
  ms_strbuild_append_byte(edits, '}');
}

/* A diagnostic as the server published it, for an action to pair with. */
static void append_diagnostic(MsStrBuild *out, LspRange range, MsSpan message, MsSpan code, const char *source) {
  ms_strbuild_append_text(out, "{\"range\":");
  lsp_json_range(out, range);
  ms_strbuild_append_text(out, ",\"message\":");
  lsp_json_string(out, message);
  ms_strbuild_append_text(out, ",\"code\":");
  lsp_json_string(out, code);
  ms_strbuild_append_text(out, ",\"source\":");
  lsp_json_string(out, ms_span_of_text(source));
  ms_strbuild_append_byte(out, '}');
}

static void emit_with(Actions *actions, MsSpan title, const char *kind, MsSpan edits, MsSpan diagnostic, bool preferred) {
  if (!wanted(actions, kind)) return;
  MsStrBuild *out = actions->out;
  if (!actions->first) ms_strbuild_append_byte(out, ',');
  actions->first = false;
  ms_strbuild_append_text(out, "{\"title\":");
  lsp_json_string(out, title);
  ms_strbuild_append_text(out, ",\"kind\":");
  lsp_json_string(out, ms_span_of_text(kind));
  ms_strbuild_append_text(out, ",\"edit\":{\"documentChanges\":[{\"textDocument\":{\"uri\":");
  lsp_json_string(out, ms_string_span(&actions->doc->uri));
  ms_strbuild_printf(out, ",\"version\":%lld},\"edits\":[", (long long)actions->doc->version);
  ms_strbuild_append(out, edits);
  ms_strbuild_append_text(out, "]}]}");
  if (diagnostic.len > 0) {
    ms_strbuild_append_text(out, ",\"diagnostics\":[");
    ms_strbuild_append(out, diagnostic);
    ms_strbuild_append_text(out, preferred ? "],\"isPreferred\":true" : "],\"isPreferred\":false");
  }
  ms_strbuild_append_byte(out, '}');
}

static void emit(Actions *actions, MsSpan title, const char *kind, MsSpan edits, MsSpan diagnostic) {
  emit_with(actions, title, kind, edits, diagnostic, true);
}

static void format_action(Actions *actions) {
  MsArena arena = ms_arena_new();
  MsStrBuild formatted = ms_strbuild_new();
  MsDiag diag;
  if (ms_format(&arena, actions->source, &formatted, &diag) && !ms_span_equal(ms_strbuild_span(&formatted), actions->source)) {
    MsStrBuild edits = ms_strbuild_new();
    append_edit(&edits, (LspRange){{0, 0}, lsp_position(actions->source, actions->source.len)}, ms_strbuild_span(&formatted));
    emit(actions, ms_span_of_text("Format Manuscript document"), "source.fixAll.manuscript", ms_strbuild_span(&edits), (MsSpan){0});
    ms_strbuild_free(&edits);
  }
  ms_strbuild_free(&formatted);
  ms_arena_free(&arena);
}

static LspRange fix_range(const LspLines *lines, const MsDiag *diag) {
  return (LspRange){lsp_lines_position(lines, diag->fix_pos.offset), lsp_lines_position(lines, diag->fix_end.offset)};
}

/* The checker's machine-applicable fixes, the edits `ms check --fix` applies. */
static void checker_fixes(Actions *actions, LspAnalysis *analysis, MsArena *scratch) {
  if (analysis->checked.findings.len == 0) return;
  LspLines lines;
  lsp_lines_init(&lines, actions->source);
  LspTokenList tokens = {0};
  lsp_scan_tokens(actions->source, &tokens);
  for (size_t i = 0; i < analysis->checked.findings.len; i++) {
    const Finding *finding = &analysis->checked.findings.ptr[i];
    if (finding->lint_code != NULL || !finding->diag.has_fix) continue;
    const MsSpan file = lsp_absolute_file(scratch, analysis->checked.graph.source_root, finding->file);
    if (!ms_span_equal(file, ms_string_span(&actions->doc->path))) continue;
    const MsDiag *diag = &finding->diag;
    const MsSpan code = ms_span_of_text(finding_code(finding, (char[MS_CODE_TEXT]){0}));
    const bool prelude = ms_span_is_text(code, "MS2003");
    if (!prelude && ms_span_starts_with_text(diag->replacement, "import ")) continue; /* its own action */
    LspRange shown;
    if (prelude) {
      if (!diag->has_end) continue;
      shown = (LspRange){lsp_lines_position(&lines, diag->pos.offset), lsp_lines_position(&lines, diag->end.offset)};
    } else {
      shown = lsp_diagnostic_range_in(&lines, &tokens, diag->pos.offset);
    }
    if (!eligible(actions, shown)) continue;
    MsStrBuild title = ms_strbuild_new();
    if (prelude) {
      ms_strbuild_append_text(&title, "Remove redundant prelude import");
    } else if (diag->replacement.len == 0) {
      ms_strbuild_append_text(&title, "Remove the flagged text");
    } else {
      ms_strbuild_append_text(&title, diag->fix_pos.offset == diag->fix_end.offset ? "Insert `" : "Replace with `");
      ms_strbuild_append(&title, diag->replacement);
      ms_strbuild_append_byte(&title, '`');
    }
    MsStrBuild edits = ms_strbuild_new(), diagnostic = ms_strbuild_new();
    append_edit(&edits, fix_range(&lines, diag), diag->replacement);
    append_diagnostic(&diagnostic, shown, diag->message, code, "manuscript");
    emit(actions, ms_strbuild_span(&title), "quickfix", ms_strbuild_span(&edits), ms_strbuild_span(&diagnostic));
    ms_strbuild_free(&title);
    ms_strbuild_free(&edits);
    ms_strbuild_free(&diagnostic);
  }
  lsp_token_list_free(&tokens);
  lsp_lines_free(&lines);
}

/* Trailing whitespace and the missing final newline. */
static void lexical_fixes(Actions *actions, MsArena *arena) {
  MsLintFindingList lint = {0};
  ms_lint_source(arena, ms_string_span(&actions->doc->path), actions->source, &lint);
  LspLines lines = {0};
  if (lint.len > 0) lsp_lines_init(&lines, actions->source);
  for (size_t i = 0; i < lint.len; i++) {
    const MsLintFinding *item = &lint.ptr[i];
    const bool trailing = ms_span_is_text(ms_span_of_text(item->code), "MSL001");
    if (!trailing && !ms_span_is_text(ms_span_of_text(item->code), "MSL002")) continue;
    const LspPosition at = lsp_lines_position(&lines, item->pos.offset);
    if (!eligible(actions, (LspRange){at, at})) continue;
    LspPosition end = at;
    const char *title = "Insert final newline";
    MsSpan text = ms_span_of_text("\n");
    if (trailing) {
      title = "Remove trailing whitespace";
      size_t n = item->pos.offset;
      while (n < actions->source.len && actions->source.ptr[n] != '\n') n++;
      if (n > item->pos.offset && actions->source.ptr[n - 1] == '\r') n--;
      end = lsp_lines_position(&lines, n);
      text = ms_span_of_text("");
    }
    MsStrBuild edits = ms_strbuild_new(), diagnostic = ms_strbuild_new();
    append_edit(&edits, (LspRange){at, end}, text);
    append_diagnostic(&diagnostic, (LspRange){at, at}, item->message, ms_span_of_text(item->code), "manuscript-lint");
    emit(actions, ms_span_of_text(title), "quickfix", ms_strbuild_span(&edits), ms_strbuild_span(&diagnostic));
    ms_strbuild_free(&edits);
    ms_strbuild_free(&diagnostic);
  }
  if (lint.len > 0) lsp_lines_free(&lines);
  ms_lint_finding_list_free(&lint);
}

static void unused_imports(Actions *actions, LspAnalysis *analysis, MsArena *scratch) {
  MsLintFindingList lint = {0};
  ms_lint_modules(scratch, &analysis->checked.program, &analysis->checked.graph.lint, &lint);
  LspLines lines = {0};
  if (lint.len > 0) lsp_lines_init(&lines, actions->source);
  for (size_t i = 0; i < lint.len; i++) {
    const MsLintFinding *item = &lint.ptr[i];
    const MsSpan code = ms_span_of_text(item->code);
    const bool unused = ms_span_is_text(code, "MSL102");
    const bool effect = ms_span_is_text(code, "MSL116");
    if (!item->has_fix || (!unused && !effect)) continue;
    const MsSpan file = lsp_absolute_file(scratch, analysis->checked.graph.source_root, item->file);
    if (!ms_span_equal(file, ms_string_span(&actions->doc->path))) continue;
    const LspPosition at = lsp_lines_position(&lines, item->pos.offset);
    if (!eligible(actions, (LspRange){at, at})) continue;
    MsSpan title = ms_span_of_text("Remove unused import");
    if (effect) {
      const MsSpan directive = ms_span_trim(item->replacement);
      size_t dummy = 0;
      const bool header = ms_span_find(item->message, ms_span_of_text("in the file header"), &dummy);
      title = header ? ms_message_format(scratch, "Add `%S` to file header", directive)
                     : ms_message_format(scratch, "Add `%S`", directive);
    }
    MsStrBuild edits = ms_strbuild_new(), diagnostic = ms_strbuild_new();
    append_edit(&edits,
                (LspRange){lsp_lines_position(&lines, item->fix_pos.offset), lsp_lines_position(&lines, item->fix_end.offset)},
                item->replacement);
    append_diagnostic(&diagnostic, (LspRange){at, at}, item->message, code, "manuscript-lint");
    emit(actions, title, "quickfix", ms_strbuild_span(&edits), ms_strbuild_span(&diagnostic));
    ms_strbuild_free(&edits);
    ms_strbuild_free(&diagnostic);
  }
  if (lint.len > 0) lsp_lines_free(&lines);
  ms_lint_finding_list_free(&lint);
}

/* ---- organize imports & import insertion ---- */

typedef struct Statement {
  MsSpan text, path;
} Statement;

MS_LIST_DEFINE(SizeList, size_list, size_t)
MS_LIST_DEFINE(StmtList, stmt_list, Statement)

static int64_t compare_statement(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const Statement *a = (const Statement *)(const void *)left, *b = (const Statement *)(const void *)right;
  const int by_path = ms_span_compare(a->path, b->path);
  return by_path != 0 ? by_path : ms_span_compare(a->text, b->text);
}

static int64_t compare_offset(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const size_t a = *(const size_t *)(const void *)left, b = *(const size_t *)(const void *)right;
  return a == b ? 0 : (a < b ? -1 : 1);
}

static bool has_crlf(MsSpan source) {
  for (size_t i = 1; i < source.len; i++) {
    if (source.ptr[i] == '\n' && source.ptr[i - 1] == '\r') return true;
  }
  return false;
}

static void build_line_starts(MsSpan source, SizeList *starts) {
  size_list_push(starts, 0);
  for (size_t i = 0; i < source.len; i++) {
    if (source.ptr[i] == '\n' && i + 1 < source.len) size_list_push(starts, i + 1);
  }
  if (source.len > 0) size_list_push(starts, source.len);
}

static MsSpan import_path(MsSpan statement) {
  MsSpan path = {0}, rest = statement;
  size_t at;
  while (ms_span_find(rest, ms_span_of_text(" from "), &at)) {
    rest = ms_span_of(rest.ptr + at + 6, rest.len - at - 6);
    path = rest;
  }
  return ms_span_trim(path);
}

/* For each import statement of the module, the last line it occupies, indexed by its first line; SIZE_MAX elsewhere. */
static void import_end_lines(MsSpan source, const MsModule *module, size_t line_count, SizeList *ends) {
  for (size_t i = 0; i <= line_count; i++) size_list_push(ends, (size_t)-1);
  SizeList boundaries = {0};
  for (uint32_t i = 0; i < module->nimports; i++) size_list_push(&boundaries, module->imports[i].pos.offset);
  for (uint32_t i = 0; i < module->ndecls; i++) size_list_push(&boundaries, module->decls[i]->pos.offset);
  size_list_push(&boundaries, source.len);
  ms_sort((uint8_t *)boundaries.ptr, boundaries.len, sizeof(size_t), compare_offset, NULL);
  for (uint32_t i = 0; i < module->nimports; i++) {
    const size_t start = module->imports[i].pos.offset;
    const size_t line = module->imports[i].pos.line - 1;
    if (line >= line_count || ends->ptr[line] != (size_t)-1) continue;
    size_t end = source.len;
    bool found = false;
    for (size_t b = 0; b < boundaries.len && !found; b++) {
      if (boundaries.ptr[b] > start) {
        end = boundaries.ptr[b];
        found = true;
      }
    }
    if (!found || start > source.len) continue;
    LspTokenList tokens = {0};
    lsp_scan_tokens(ms_span_of(source.ptr + start, end - start), &tokens);
    size_t depth = 0;
    bool grouped = false;
    for (size_t t = 0; t < tokens.len; t++) {
      const LspEditorToken *tok = &tokens.ptr[t];
      if (tok->kind == LSP_TOKEN_CHAR && tok->end > tok->start) {
        const uint8_t ch = source.ptr[start + tok->start];
        if (ch == '(') depth++;
        else if (ch == ')' && depth > 0) {
          depth--;
          if (depth == 0 && grouped) {
            ends->ptr[line] = lsp_position(source, start + tok->end).line;
            break;
          }
        }
      } else if (tok->kind == LSP_TOKEN_STRING) {
        if (depth > 0) {
          grouped = true;
        } else {
          ends->ptr[line] = lsp_position(source, start + tok->end).line;
          break;
        }
      }
    }
    lsp_token_list_free(&tokens);
  }
  size_list_free(&boundaries);
}

static void organize_imports(Actions *actions, const MsModule *module) {
  const MsSpan source = actions->source;
  SizeList starts = {0}, ends = {0};
  build_line_starts(source, &starts);
  const size_t line_count = starts.len > 0 ? starts.len - 1 : 0;
  import_end_lines(source, module, line_count, &ends);
  MsStrBuild edits = ms_strbuild_new();
  const bool crlf = has_crlf(source);
  for (size_t at = 0; at < line_count;) {
    if (ends.ptr[at] == (size_t)-1) {
      at++;
      continue;
    }
    const size_t start = at;
    StmtList block = {0};
    while (at < line_count && ends.ptr[at] != (size_t)-1 && ends.ptr[at] < line_count) {
      const size_t end = ends.ptr[at];
      const MsSpan text = ms_span_of(source.ptr + starts.ptr[at], starts.ptr[end + 1] - starts.ptr[at]);
      stmt_list_push(&block, (Statement){text, import_path(text)});
      at = end + 1;
    }
    const size_t from = starts.ptr[start], to = starts.ptr[at];
    const MsSpan before = ms_span_of(source.ptr + from, to - from);
    const bool missing = before.len > 0 && before.ptr[before.len - 1] != '\n';
    ms_sort((uint8_t *)block.ptr, block.len, sizeof(Statement), compare_statement, NULL);
    MsStrBuild after = ms_strbuild_new();
    for (size_t i = 0; i < block.len; i++) {
      ms_strbuild_append(&after, block.ptr[i].text);
      if (missing && block.ptr[i].text.len > 0 && block.ptr[i].text.ptr[block.ptr[i].text.len - 1] != '\n') {
        ms_strbuild_append_text(&after, crlf ? "\r\n" : "\n");
      }
    }
    MsSpan result = ms_strbuild_span(&after);
    if (missing && result.len > 0) result.len -= result.len > 1 && result.ptr[result.len - 2] == '\r' ? 2 : 1;
    if (!ms_span_equal(result, before)) {
      append_edit(&edits, (LspRange){lsp_position(source, from), lsp_position(source, to)}, result);
    }
    ms_strbuild_free(&after);
    stmt_list_free(&block);
  }
  if (ms_strbuild_span(&edits).len > 0) emit(actions, ms_span_of_text("Organize imports"), "source.organizeImports", ms_strbuild_span(&edits), (MsSpan){0});
  ms_strbuild_free(&edits);
  size_list_free(&ends);
  size_list_free(&starts);
}

/* Where an import goes: after the leading run of imports, else after a file header of comments ending in a blank line. */
LspImportSite lsp_import_site(MsSpan source, const MsModule *module) {
  LspImportSite site = {.newline = has_crlf(source) ? "\r\n" : "\n"};
  SizeList starts = {0}, ends = {0};
  build_line_starts(source, &starts);
  const size_t line_count = starts.len > 0 ? starts.len - 1 : 0;
  if (module != NULL) import_end_lines(source, module, line_count, &ends);
  bool have_last = false;
  size_t last = 0;
  for (size_t index = 0; index < line_count;) {
    const MsSpan trimmed = ms_span_trim(ms_span_of(source.ptr + starts.ptr[index], starts.ptr[index + 1] - starts.ptr[index]));
    if (ends.len > 0 && ends.ptr[index] != (size_t)-1 && ends.ptr[index] < line_count) {
      last = ends.ptr[index];
      have_last = true;
      index = last + 1;
    } else if (trimmed.len == 0 || ms_span_starts_with_text(trimmed, "//") || ms_span_starts_with_text(trimmed, "/*")) {
      index++;
    } else {
      break;
    }
  }
  if (have_last) {
    site.at = lsp_position(source, starts.ptr[last + 1]);
    site.break_first = starts.ptr[last + 1] > starts.ptr[last] && source.ptr[starts.ptr[last + 1] - 1] != '\n';
  } else {
    size_t offset = 0, comments = 0, header = 0;
    for (size_t i = 0; i < line_count; i++) {
      const MsSpan row = ms_span_of(source.ptr + starts.ptr[i], starts.ptr[i + 1] - starts.ptr[i]);
      const MsSpan bare = ms_span_trim(row);
      size_t lead = 0;
      while (lead < row.len && (row.ptr[lead] == ' ' || row.ptr[lead] == '\t')) lead++;
      if (ms_span_starts_with_text(ms_span_of(row.ptr + lead, row.len - lead), "//")) {
        offset += row.len;
        comments++;
      } else if (comments > 0 && bare.len == 0) {
        header = offset + row.len;
        break;
      } else {
        break;
      }
    }
    site.at = lsp_position(source, header);
  }
  size_list_free(&ends);
  size_list_free(&starts);
  return site;
}

/* The text that inserts `statement` at the site. */
void lsp_import_text(const LspImportSite *site, MsSpan statement, MsStrBuild *text) {
  if (site->break_first) ms_strbuild_append_text(text, site->newline);
  ms_strbuild_append(text, statement);
  ms_strbuild_append_text(text, site->newline);
}

void lsp_import_insertion(MsSpan source, const MsModule *module, MsSpan statement, LspPosition *at, MsStrBuild *text) {
  const LspImportSite site = lsp_import_site(source, module);
  *at = site.at;
  lsp_import_text(&site, statement, text);
}

/* The name an `unknown binding NAME` or `unknown type NAME` diagnostic is about. */
static bool unresolved_name(MsSpan message, MsSpan *name, bool *types_only) {
  static const char *const PREFIXES[2] = {"unknown binding ", "unknown type "};
  for (size_t i = 0; i < 2; i++) {
    const MsSpan prefix = ms_span_of_text(PREFIXES[i]);
    if (!ms_span_starts_with(message, prefix)) continue;
    MsSpan rest = ms_span_of(message.ptr + prefix.len, message.len - prefix.len);
    size_t stop = 0;
    while (stop < rest.len && rest.ptr[stop] != ';') stop++;
    rest = ms_span_trim(ms_span_of(rest.ptr, stop));
    if (rest.len == 0) return false;
    for (size_t k = 0; k < rest.len; k++) {
      const uint8_t b = rest.ptr[k];
      if (!((b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || b == '_')) return false;
    }
    *name = rest;
    *types_only = i == 1;
    return true;
  }
  return false;
}

bool lsp_relative_import(MsArena *arena, MsSpan from_dir, MsSpan file, MsSpan *path) {
  MsStrBuild relative = ms_strbuild_new();
  bool ok = ms_path_relative(&relative, from_dir, file);
  const MsSpan text = ms_strbuild_span(&relative);
  for (size_t k = 0; ok && k < text.len; k++) ok = text.ptr[k] != '"' && text.ptr[k] != '\\';
  ok = ok && text.len > 0;
  if (ok) {
    *path = ms_span_starts_with_text(text, "../") ? ms_arena_copy(arena, text) : ms_message_format(arena, "./%S", text, (MsSpan){0});
  }
  ms_strbuild_free(&relative);
  return ok;
}

/* The import statements of the other project files that export `name`, as `import NAME from "./path.ms"`, sorted. */
static void project_imports(Actions *actions, MsArena *arena, MsSpan name, bool types_only, MsSpanList *out) {
  MsSpanList files = {0};
  lsp_workspace_files(arena, ms_string_span(&actions->doc->path), &files);
  MsStrBuild base = ms_strbuild_new();
  ms_path_dir(ms_string_span(&actions->doc->path), &base);
  for (size_t i = 0; i < files.len; i++) {
    if (ms_span_equal(files.ptr[i], ms_string_span(&actions->doc->path))) continue;
    MsBytes bytes = {0};
    MsSpan text = {0};
    for (size_t d = 0; d < actions->docs->len; d++) {
      if (ms_span_equal(ms_string_span(&actions->docs->ptr[d].path), files.ptr[i])) text = ms_string_span(&actions->docs->ptr[d].text);
    }
    const bool on_disk = text.ptr == NULL && ms_file_read(files.ptr[i], &bytes);
    if (on_disk) text = ms_bytes_span(&bytes);
    if (text.ptr == NULL || !ms_span_find(text, name, &(size_t){0})) {
      if (on_disk) ms_bytes_free(&bytes);
      continue;
    }
    MsArena parse_arena = ms_arena_new();
    MsNames names;
    ms_names_init(&names);
    MsModule module;
    MsDiag diag;
    bool exported = false;
    if (ms_parse(&parse_arena, &names, text, &module, &diag)) {
      for (uint32_t d = 0; d < module.ndecls && !exported; d++) {
        MsName declared;
        const MsDecl *decl = module.decls[d];
        if (!decl->is_exported || !ms_decl_name(decl, &declared) || !ms_span_equal(ms_names_span(&names, declared), name)) continue;
        exported = !types_only || decl->kind == MS_D_TYPE || decl->kind == MS_D_ENUM || decl->kind == MS_D_ALIAS || decl->kind == MS_D_INTERFACE;
      }
    }
    ms_names_free(&names);
    ms_arena_free(&parse_arena);
    if (on_disk) ms_bytes_free(&bytes);
    if (!exported) continue;
    MsSpan path;
    if (lsp_relative_import(arena, ms_strbuild_span(&base), files.ptr[i], &path)) {
      ms_span_list_push(out, ms_message_format(arena, "import %S from \"%S\"", name, path));
    }
  }
  ms_strbuild_free(&base);
  ms_span_list_free(&files);
  if (out->len > 1) ms_sort((uint8_t *)out->ptr, out->len, sizeof(MsSpan), ms_sort_compare_spans, NULL);
}

/* A quick fix per way to import an unresolved name: a project file that exports it, then the standard library. */
static void add_imports(Actions *actions, LspAnalysis *analysis, MsArena *scratch, const MsModule *module) {
  for (size_t i = 0; i < analysis->checked.findings.len; i++) {
    const Finding *finding = &analysis->checked.findings.ptr[i];
    if (finding->lint_code != NULL) continue;
    const MsSpan file = lsp_absolute_file(scratch, analysis->checked.graph.source_root, finding->file);
    MsSpan name;
    bool types_only;
    if (!ms_span_equal(file, ms_string_span(&actions->doc->path)) || !unresolved_name(finding->diag.message, &name, &types_only)) continue;
    const size_t start = finding->diag.pos.offset;
    const LspRange shown = {lsp_position(actions->source, start), lsp_position(actions->source, start + name.len)};
    if (!eligible(actions, shown)) continue;
    MsSpanList statements = {0};
    project_imports(actions, scratch, name, types_only, &statements);
    /* The checker's own fix names the standard module that exports it. */
    if (finding->diag.has_fix && ms_span_starts_with_text(finding->diag.replacement, "import ")) {
      MsSpan statement = ms_span_trim(finding->diag.replacement);
      ms_span_list_push(&statements, statement);
    }
    for (size_t k = 0; k < statements.len; k++) {
      LspPosition at;
      MsStrBuild text = ms_strbuild_new();
      lsp_import_insertion(actions->source, module, statements.ptr[k], &at, &text);
      MsStrBuild title = ms_strbuild_new(), edits = ms_strbuild_new(), diagnostic = ms_strbuild_new();
      ms_strbuild_append_text(&title, "Add `");
      ms_strbuild_append(&title, statements.ptr[k]);
      ms_strbuild_append_byte(&title, '`');
      append_edit(&edits, (LspRange){at, at}, ms_strbuild_span(&text));
      append_diagnostic(&diagnostic, shown, finding->diag.message, ms_span_of_text(finding_code(finding, (char[MS_CODE_TEXT]){0})), "manuscript");
      emit_with(actions, ms_strbuild_span(&title), "quickfix", ms_strbuild_span(&edits), ms_strbuild_span(&diagnostic), k == 0);
      ms_strbuild_free(&title);
      ms_strbuild_free(&edits);
      ms_strbuild_free(&diagnostic);
      ms_strbuild_free(&text);
    }
    ms_span_list_free(&statements);
  }
}

void lsp_code_actions(const LspDocList *docs, const LspDoc *doc, LspRange requested, const MsSpan *only, size_t count,
                      MsStrBuild *out) {
  Actions actions = {docs, doc, ms_string_span(&doc->text), requested, only, count, out, true};
  ms_strbuild_append_byte(out, '[');
  format_action(&actions);
  LspAnalysis analysis;
  lsp_analyze(docs, doc, &analysis);
  MsArena scratch = ms_arena_new();
  checker_fixes(&actions, &analysis, &scratch);
  const MsModule *tree = NULL;
  const MsCheckProgram *program = &analysis.checked.program;
  for (uint32_t m = 0; analysis.resolved && m < program->user_modules; m++) {
    if (ms_span_equal(analysis.paths[m], ms_string_span(&doc->path))) tree = program->modules.ptr[m].tree;
  }
  if (tree != NULL) add_imports(&actions, &analysis, &scratch, tree);
  lexical_fixes(&actions, &scratch);
  if (analysis.resolved) unused_imports(&actions, &analysis, &scratch);
  if (tree != NULL) organize_imports(&actions, tree);
  ms_arena_free(&scratch);
  lsp_analysis_release(&analysis);
  ms_strbuild_append_byte(out, ']');
}
