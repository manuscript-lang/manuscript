/* lsp/lsp_workspace.c: the files of a project and workspace symbols. */
#include "lsp/lsp_workspace.h"

#include <stdlib.h>

#include "base/dir.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "tooling/partial.h"
#include "lsp/lsp_analysis.h"
#include "lsp/lsp_nav.h"
#include "tooling/inspect.h"

static uint8_t lower(uint8_t byte) { return byte >= 'A' && byte <= 'Z' ? (uint8_t)(byte + 32) : byte; }

bool lsp_text_mentions(MsSpan text, MsSpan needle) {
  if (needle.len == 0) return true;
  for (size_t i = 0; i + needle.len <= text.len; i++) {
    size_t k = 0;
    while (k < needle.len && lower(text.ptr[i + k]) == lower(needle.ptr[k])) k++;
    if (k == needle.len) return true;
  }
  return false;
}

static void walk(MsArena *arena, MsSpan dir, MsSpanList *out) {
  MsDirEntryList entries = {0};
  if (!ms_dir_list(dir, &entries)) return;
  for (size_t i = 0; i < entries.len; i++) {
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    if (name.len == 0 || name.ptr[0] == '.') continue;
    if (entries.ptr[i].kind == MS_PATH_DIRECTORY &&
        (ms_span_is_text(name, "node_modules") || ms_span_is_text(name, "vendor"))) {
      continue;
    }
    const MsSpan path = ms_message_format(arena, "%S/%S", dir, name);
    if (entries.ptr[i].kind == MS_PATH_DIRECTORY) {
      walk(arena, path, out);
    } else if (entries.ptr[i].kind == MS_PATH_FILE && name.len > 3 && ms_span_ends_with_text(name, ".ms")) {
      ms_span_list_push(out, path);
    }
  }
  ms_dir_entries_free(&entries);
}

static int compare_path(const void *left, const void *right) {
  const int64_t cmp = ms_span_compare(*(const MsSpan *)left, *(const MsSpan *)right);
  return cmp < 0 ? -1 : cmp > 0 ? 1 : 0;
}

/* The nearest ancestor directory of `dir` that holds `ms.toml`, or `dir` itself. */
MsSpan lsp_project_root(MsArena *arena, MsSpan dir) {
  MsSpan at = dir;
  while (at.len > 0) {
    const bool has_sep = ms_path_is_separator(at.ptr[at.len - 1]);
    const MsSpan manifest = ms_message_format(arena, has_sep ? "%Sms.toml" : "%S/ms.toml", at, (MsSpan){0});
    if (ms_path_kind(manifest) == MS_PATH_FILE) return at;
    at = ms_path_parent(at);
  }
  return dir;
}

void lsp_workspace_files(MsArena *arena, MsSpan file, MsSpanList *out) {
  /* A bundled module's stand-in file sits in the temporary directory, which is no project. */
  if (ms_span_starts_with_text(ms_path_base(file), LSP_BUNDLED_PREFIX)) return;
  MsStrBuild dir = ms_strbuild_new();
  ms_path_dir(file, &dir);
  const MsSpan start = ms_message_take_builder(arena, &dir);
  const size_t first = out->len;
  walk(arena, lsp_project_root(arena, start), out);
  if (out->len - first > 1) qsort(out->ptr + first, out->len - first, sizeof(MsSpan), compare_path);
}

/* ---- workspace symbols ---- */

typedef struct Symbol {
  MsSpan name, uri;
  int kind;
  LspRange range;
} Symbol;

MS_LIST_DEFINE(SymbolList, symbol_list, Symbol)

static int compare_symbol(const void *left, const void *right) {
  const Symbol *a = left, *b = right;
  if (a->kind != b->kind) return a->kind < b->kind ? -1 : 1;
  const int64_t by_uri = ms_span_compare(a->uri, b->uri);
  if (by_uri != 0) return by_uri < 0 ? -1 : 1;
  if (a->range.start.line != b->range.start.line) return a->range.start.line < b->range.start.line ? -1 : 1;
  if (a->range.start.character != b->range.start.character) return a->range.start.character < b->range.start.character ? -1 : 1;
  const int64_t by_name = ms_span_compare(a->name, b->name);
  return by_name == 0 ? 0 : (by_name < 0 ? -1 : 1);
}

static int declaration_kind(const MsDecl *decl) {
  switch (decl->kind) {
    case MS_D_TYPE:
    case MS_D_ALIAS:
      return 5;
    case MS_D_ENUM:
      return 10;
    case MS_D_INTERFACE:
      return 11;
    case MS_D_CONST:
      return 14;
    default:
      return 12;
  }
}

typedef struct FileSymbols {
  MsArena *arena;
  MsSpan source;
  MsSpan query;
  SymbolList *found;
  MsSpan uri;
  LspLines lines;
} FileSymbols;

static void add_symbol(FileSymbols *file, MsSpan name, int kind, size_t offset) {
  if (!lsp_text_mentions(name, file->query)) return;
  size_t at = offset;
  (void)lsp_header(file->source, offset, name, &at);
  Symbol symbol = {.name = ms_arena_copy(file->arena, name), .uri = file->uri, .kind = kind,
                   .range = {lsp_lines_position(&file->lines, at), lsp_lines_position(&file->lines, at + name.len)}};
  symbol_list_push(file->found, symbol);
}

static void add_methods(FileSymbols *file, const MsNames *names, MsMethod *const *methods, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) {
    add_symbol(file, ms_names_span(names, methods[i]->func.name), 6, methods[i]->pos.offset);
  }
}

/* The declarations of one file, read from its syntax alone: a workspace symbol needs names and places, not types, so no file
 * is checked and the cost is one parse of each file naming the query. */
static void file_symbols(FileSymbols *file) {
  MsArena arena = ms_arena_new();
  MsNames names;
  ms_names_init(&names);
  MsModule tree = {0};
  MsDiag *issues = NULL;
  size_t count = 0;
  lsp_lines_init(&file->lines, file->source);
  (void)ms_parse_partial(&arena, &names, file->source, &tree, &issues, &count);
  for (uint32_t i = 0; i < tree.ndecls; i++) {
    const MsDecl *decl = tree.decls[i];
    if (decl->kind == MS_D_IMPL) {
      add_methods(file, &names, decl->u.impl.methods.ptr, decl->u.impl.methods.len);
    } else if (decl->kind != MS_D_TEST) {
      MsName declared = 0;
      (void)ms_decl_name(decl, &declared);
      add_symbol(file, ms_names_span(&names, declared), declaration_kind(decl), decl->pos.offset);
    }
  }
  lsp_lines_free(&file->lines);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void add_unique_root(MsSpanList *roots, MsSpan root) {
  if (root.len > 0 && !ms_span_list_contains(roots, root)) {
    ms_span_list_push(roots, root);
  }
}

void lsp_workspace_symbols(const LspDocList *docs, const MsSpan *roots, size_t root_count, MsSpan query, MsStrBuild *out) {
  MsArena arena = ms_arena_new();
  MsSpanList unique_roots = {0};
  for (size_t i = 0; i < docs->len; i++) {
    const MsSpan path = ms_string_span(&docs->ptr[i].path);
    if (ms_span_starts_with_text(ms_path_base(path), LSP_BUNDLED_PREFIX)) continue;
    MsStrBuild dir = ms_strbuild_new();
    ms_path_dir(path, &dir);
    add_unique_root(&unique_roots, lsp_project_root(&arena, ms_message_take_builder(&arena, &dir)));
  }
  for (size_t i = 0; i < root_count; i++) {
    add_unique_root(&unique_roots, lsp_project_root(&arena, roots[i]));
  }
  MsSpanList paths = {0};
  for (size_t i = 0; i < unique_roots.len; i++) {
    walk(&arena, unique_roots.ptr[i], &paths);
  }
  ms_span_list_free(&unique_roots);
  if (paths.len > 1) {
    qsort(paths.ptr, paths.len, sizeof(MsSpan), compare_path);
    size_t kept = 1;
    for (size_t i = 1; i < paths.len; i++) {
      if (!ms_span_equal(paths.ptr[i], paths.ptr[kept - 1])) {
        paths.ptr[kept++] = paths.ptr[i];
      }
    }
    paths.len = kept;
  }
  SymbolList found = {0};
  for (size_t i = 0; i < paths.len; i++) {
    const LspDoc *open = NULL;
    for (size_t d = 0; d < docs->len && open == NULL; d++) {
      if (ms_span_equal(ms_string_span(&docs->ptr[d].path), paths.ptr[i])) open = &docs->ptr[d];
    }
    MsBytes bytes = {0};
    MsSpan text;
    if (open != NULL) {
      text = ms_string_span(&open->text);
    } else if (ms_file_read(paths.ptr[i], &bytes)) {
      text = ms_bytes_span(&bytes);
    } else {
      continue;
    }
    if (lsp_text_mentions(text, query)) {
      FileSymbols file = {.arena = &arena, .source = text, .query = query, .found = &found,
                          .uri = lsp_path_uri(docs, &arena, paths.ptr[i])};
      file_symbols(&file);
    }
    if (open == NULL) ms_bytes_free(&bytes);
  }
  if (found.len > 1) qsort(found.ptr, found.len, sizeof(Symbol), compare_symbol);
  ms_strbuild_append_byte(out, '[');
  for (size_t i = 0; i < found.len; i++) {
    const Symbol *symbol = &found.ptr[i];
    if (i > 0) ms_strbuild_append_byte(out, ',');
    ms_strbuild_append_text(out, "{\"name\":");
    lsp_json_string(out, symbol->name);
    ms_strbuild_printf(out, ",\"kind\":%d,\"location\":{\"uri\":", symbol->kind);
    lsp_json_string(out, symbol->uri);
    ms_strbuild_printf(out, ",\"range\":{\"start\":{\"line\":%zu,\"character\":%zu},\"end\":{\"line\":%zu,\"character\":%zu}}}}",
                       symbol->range.start.line, symbol->range.start.character, symbol->range.end.line, symbol->range.end.character);
  }
  ms_strbuild_append_byte(out, ']');
  symbol_list_free(&found);
  ms_span_list_free(&paths);
  ms_arena_free(&arena);
}

typedef struct Hint {
  LspPosition at;
  MsSpan label;
} Hint;

MS_LIST_DEFINE(HintList, hint_list, Hint)

static int compare_hint(const void *left, const void *right) {
  const Hint *a = left, *b = right;
  if (a->at.line != b->at.line) return a->at.line < b->at.line ? -1 : 1;
  return a->at.character == b->at.character ? 0 : (a->at.character < b->at.character ? -1 : 1);
}

/* Whether the text after a binding's name starts a plain binding (`:=` or `=`), which has no written type. */
static bool binds_inferred(MsSpan source, size_t end) {
  while (end < source.len && (source.ptr[end] == ' ' || source.ptr[end] == '\t')) end++;
  if (end >= source.len) return false;
  if (source.ptr[end] == ':') return end + 1 < source.len && source.ptr[end + 1] == '=';
  return source.ptr[end] == '=' && !(end + 1 < source.len && source.ptr[end + 1] == '=');
}

void lsp_nav_inlay_hints(const LspDocList *docs, const LspDoc *doc, LspRange range, MsStrBuild *out) {
  LspAnalysis analysis;
  lsp_analyze(docs, doc, &analysis);
  HintList hints = {0};
  MsArena scratch = ms_arena_new();
  const MsCheckProgram *program = &analysis.checked.program;
  LspLines lines = {0};
  const MsSpan doc_src = ms_string_span(&doc->text);
  if (analysis.resolved) lsp_lines_init(&lines, doc_src);
  for (size_t i = 0; analysis.resolved && i < analysis.index.len; i++) {
    const MsOccurrence *entry = &analysis.index.ptr[i];
    if (!entry->declaration || entry->id.kind != MS_ID_BINDING ||
        !ms_span_equal(analysis.paths[entry->module], ms_string_span(&doc->path)))
      continue;
    const MsSpan source = analysis.checked.program.modules.ptr[entry->module].source;
    if (entry->ty == MS_TY_NONE || ms_ty_is_invalid(&program->types, entry->ty) || !binds_inferred(source, entry->end)) continue;
    const LspPosition at = source.ptr == doc_src.ptr && source.len == doc_src.len ? lsp_lines_position(&lines, entry->end)
                                                                                  : lsp_position(source, entry->end);
    const bool after_start = at.line > range.start.line || (at.line == range.start.line && at.character >= range.start.character);
    const bool before_end = at.line < range.end.line || (at.line == range.end.line && at.character <= range.end.character);
    if (!after_start || !before_end) continue;
    MsStrBuild label = ms_strbuild_new();
    ms_strbuild_append_text(&label, " ");
    ms_ty_show(&label, program->names, &program->types, entry->ty);
    hint_list_push(&hints, (Hint){at, ms_arena_copy(&scratch, ms_strbuild_span(&label))});
    ms_strbuild_free(&label);
  }
  if (analysis.resolved) lsp_lines_free(&lines);
  if (hints.len > 1) qsort(hints.ptr, hints.len, sizeof(Hint), compare_hint);
  ms_strbuild_append_byte(out, '[');
  for (size_t i = 0; i < hints.len; i++) {
    if (i > 0) ms_strbuild_append_byte(out, ',');
    ms_strbuild_printf(out, "{\"position\":{\"line\":%zu,\"character\":%zu},\"label\":", hints.ptr[i].at.line,
                       hints.ptr[i].at.character);
    lsp_json_string(out, hints.ptr[i].label);
    ms_strbuild_append_text(out, ",\"kind\":1,\"paddingLeft\":false,\"paddingRight\":false}");
  }
  ms_strbuild_append_byte(out, ']');
  hint_list_free(&hints);
  ms_arena_free(&scratch);
  lsp_analysis_release(&analysis);
}
