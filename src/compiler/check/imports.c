/* compiler/check/imports.c: std module loading, import binding/diagnostics, std export index, and source edits. */
#include "abi/prelude.h"
#include "base/chars.h"
#include "base/intern.h"
#include "base/list.h"
#include "base/message.h"
#include "base/sort.h"
#include "base/strbuild.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/program.h"
#include "compiler/check/scope_walk.h"
#include "compiler/check/std_cache.h"
#include "compiler/syntax/lex.h"
#include "compiler/syntax/parse.h"
#include "compiler/syntax/walk.h"

#include <stdatomic.h>

/* ---- loading and binding ---- */

bool ms_check_std_path(MsSpan path, MsSpan *name) {
  return ms_span_starts_with_text(path, "@std/") && ms_span_slice(path, 5, path.len, name);
}

static bool find_module(const MsCheckProgram *program, MsName file, uint32_t *out) {
  for (uint32_t i = 0; i < program->modules.len; i++) {
    if (program->modules.ptr[i].id == file) { *out = i; return true; }
  }
  return false;
}

static bool try_std_suffixes(MsCheckProgram *program, MsSpan path, const char *const *suffixes, size_t count, MsName *chosen) {
  const MsSpan ext = ms_span_of_text(".ms");
  MsStdSource source = {0};
  for (size_t i = 0; i < count; i++) {
    MsStrBuild variant = ms_strbuild_new();
    ms_strbuild_append(&variant, ms_span_of(path.ptr, path.len - ext.len));
    ms_strbuild_append_byte(&variant, '_');
    ms_strbuild_append_text(&variant, suffixes[i]);
    ms_strbuild_append(&variant, ext);
    MsSpan found_name = {0};
    const MsSpan found = ms_strbuild_span(&variant);
    const bool exists = ms_check_std_path(found, &found_name) && ms_std_source_find(found_name, &source);
    const MsName resolved = exists ? ms_names_intern(program->names, found) : 0;
    ms_strbuild_free(&variant);
    if (exists) { *chosen = resolved; return true; }
  }
  return false;
}

static size_t importer_target_suffixes(MsSpan importer, const char *suffixes[4]) {
  static const char *const LINUX_AMD64[] = {"linux_amd64", "linux", "posix"};
  static const char *const LINUX_ARM64[] = {"linux_arm64", "linux", "posix"};
  static const char *const MACOS_AMD64[] = {"macos_amd64", "macos", "posix"};
  static const char *const MACOS_ARM64[] = {"macos_arm64", "macos", "posix"};
  static const char *const WINDOWS_AMD64[] = {"windows_amd64", "windows"};
  static const char *const WINDOWS_ARM64[] = {"windows_arm64", "windows"};
  static const char *const LINUX[] = {"linux_amd64", "linux_arm64", "linux", "posix"};
  static const char *const MACOS[] = {"macos_arm64", "macos_amd64", "macos", "posix"};
  static const char *const POSIX[] = {"posix", "linux", "linux_amd64", "macos"};
  static const char *const WINDOWS[] = {"windows_amd64", "windows_arm64", "windows"};
  static const struct { const char *tag; const char *const *list; size_t count; } CASES[] = {
      {"_linux_amd64", LINUX_AMD64, MS_COUNT_OF(LINUX_AMD64)}, {"_linux_arm64", LINUX_ARM64, MS_COUNT_OF(LINUX_ARM64)},
      {"_macos_amd64", MACOS_AMD64, MS_COUNT_OF(MACOS_AMD64)}, {"_macos_arm64", MACOS_ARM64, MS_COUNT_OF(MACOS_ARM64)},
      {"_windows_amd64", WINDOWS_AMD64, MS_COUNT_OF(WINDOWS_AMD64)}, {"_windows_arm64", WINDOWS_ARM64, MS_COUNT_OF(WINDOWS_ARM64)},
      {"_linux", LINUX, MS_COUNT_OF(LINUX)}, {"_macos", MACOS, MS_COUNT_OF(MACOS)},
      {"_posix", POSIX, MS_COUNT_OF(POSIX)}, {"_windows", WINDOWS, MS_COUNT_OF(WINDOWS)},
  };
  const MsSpan ext = ms_span_of_text(".ms");
  if (importer.len <= ext.len || !ms_span_ends_with(importer, ext)) return 0;
  const MsSpan stem = ms_span_of(importer.ptr, importer.len - ext.len);
  for (size_t i = 0; i < MS_COUNT_OF(CASES); i++) {
    const MsSpan tag = ms_span_of_text(CASES[i].tag);
    if (stem.len > tag.len && ms_span_ends_with(stem, tag)) {
      const uint8_t before = stem.ptr[stem.len - tag.len - 1];
      if (before == '/' || before == '\\') continue;
      for (size_t j = 0; j < CASES[i].count; j++) suffixes[j] = CASES[i].list[j];
      return CASES[i].count;
    }
  }
  return 0;
}

static MsName target_std_file(MsCheckProgram *program, MsSpan importer, MsSpan path) {
  MsSpan name = {0};
  MsStdSource source = {0};
  const MsSpan ext = ms_span_of_text(".ms");
  if (!ms_check_std_path(path, &name) || name.len <= ext.len ||
      !ms_span_equal(ms_span_of(name.ptr + name.len - ext.len, ext.len), ext)) {
    return ms_names_intern(program->names, path);
  }
  const char *host_suffixes[3];
  const size_t host_count = ms_target_suffixes(host_suffixes);
  MsName chosen = 0;
  if (try_std_suffixes(program, path, host_suffixes, host_count, &chosen)) return chosen;
  if (ms_std_source_find(name, &source)) return ms_names_intern(program->names, path);
  if (importer.len > 0) {
    const char *fallback[4];
    const size_t fallback_count = importer_target_suffixes(importer, fallback);
    if (fallback_count > 0 && try_std_suffixes(program, path, fallback, fallback_count, &chosen)) return chosen;
  }
  return ms_names_intern(program->names, path);
}

static bool load_std_module(MsCheckProgram *program, MsSpan importer, MsSpan requested, uint32_t *out) {
  const MsName file = target_std_file(program, importer, requested);
  if (find_module(program, file, out)) return true;
  const MsSpan path = ms_names_span(program->names, file);
  MsSpan name = {0};
  MsStdSource source = {0};
  if (!ms_check_std_path(path, &name) || !ms_std_source_find(name, &source)) return false;
  const MsModule *cached = program->std_cache != NULL ? ms_std_cache_tree(program->std_cache, file) : NULL;
  if (cached != NULL) {
    *out = ms_check_add_module(program, file, program->lazy_std ? ms_check_clone_for_deferral(program, cached) : cached);
    program->modules.ptr[*out].source = source.text;
    return true;
  }
  MsModule *tree = MS_ARENA_NEW(&program->arena, MsModule);
  MsDiag diag = {0};
  const bool parsed = program->lazy_std && source.bodies != NULL
                          ? ms_parse_bodies(&program->arena, program->names, source.text, source.bodies, *source.nbodies,
                                            NULL, NULL, tree, &diag)
                          : ms_parse(&program->arena, program->names, source.text, tree, &diag);
  if (!parsed) *tree = (MsModule){0};
  *out = ms_check_add_module(program, file, tree);
  program->modules.ptr[*out].source = source.text;
  if (!parsed) {
    ms_check_report(program, *out, diag.pos, MS_CHECK_RESOLUTION,
                    ms_string_from_span(ms_message_format(&program->arena, "parse: %S (in the bundled standard library)", diag.message, (MsSpan){0})));
  }
  return true;
}

static const char *const PRELUDE_MODULES[] = {"@std/core.ms", "@std/collections/collections.ms", "@std/intrinsics.ms", "@std/collections/ordering.ms", "@std/collections/map.ms", "@std/collections/set.ms"};

static void scan_test_needs(const MsCheckProgram *program, bool *tests, bool *bench, bool *fixture) {
  *tests = *bench = *fixture = false;
  for (uint32_t m = 0; m < program->modules.len; m++) {
    const MsModule *tree = program->modules.ptr[m].tree;
    for (uint32_t i = 0; i < tree->ndecls; i++) {
      const MsDecl *d = tree->decls[i];
      if (d->kind == MS_D_TEST) { *tests = true; *bench = *bench || d->u.test.bench; }
      else if (d->kind == MS_D_FN && ms_span_is_text(ms_names_span(program->names, d->u.fn.name), "make_fixture")) *fixture = true;
    }
  }
}

void ms_check_load_std(MsCheckProgram *program) {
  uint32_t loaded = 0;
  for (size_t i = 0; i < MS_COUNT_OF(PRELUDE_MODULES); i++) {
    (void)load_std_module(program, (MsSpan){0}, ms_span_of_text(PRELUDE_MODULES[i]), &loaded);
  }
  bool need_tests = false, need_bench = false, need_fixture = false;
  scan_test_needs(program, &need_tests, &need_bench, &need_fixture);
  if (need_tests) {
    (void)load_std_module(program, (MsSpan){0}, ms_span_of_text("@std/internal/test_runner.ms"), &loaded);
    if (need_bench) (void)load_std_module(program, (MsSpan){0}, ms_span_of_text("@std/test/bench.ms"), &loaded);
    if (need_fixture) (void)load_std_module(program, (MsSpan){0}, ms_span_of_text("@std/test/test.ms"), &loaded);
  }
  if (program->all_std) {
    size_t count = 0;
    const MsStdSource *sources = ms_std_sources(&count);
    for (size_t i = 0; i < count; i++) {
      MsStrBuild path = ms_strbuild_new();
      ms_strbuild_append_text(&path, "@std/");
      ms_strbuild_append(&path, sources[i].name);
      (void)load_std_module(program, (MsSpan){0}, ms_strbuild_span(&path), &loaded);
      ms_strbuild_free(&path);
    }
  }
  for (uint32_t m = 0; m < program->modules.len; m++) {
    const MsModule *tree = program->modules.ptr[m].tree;
    const MsSpan importer = ms_names_span(program->names, program->modules.ptr[m].file);
    for (uint32_t i = 0; i < tree->nimports; i++) {
      MsSpan name = {0};
      if (ms_check_std_path(tree->imports[i].path, &name)) (void)load_std_module(program, importer, tree->imports[i].path, &loaded);
    }
    if (m + 1 == program->modules.len) (void)load_std_module(program, (MsSpan){0}, ms_span_of_text("@std/string.ms"), &loaded);
  }
}

static bool import_target(MsCheckProgram *program, uint32_t module, uint32_t index, bool load, uint32_t *target) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  const MsSpan path = info->tree->imports[index].path;
  MsSpan name = {0};
  if (ms_check_std_path(path, &name)) {
    return load ? load_std_module(program, ms_names_span(program->names, info->file), path, target)
                : find_module(program, ms_names_intern(program->names, path), target);
  }
  if (info->targets == NULL || info->targets[index] < 0) return false;
  *target = (uint32_t)info->targets[index];
  return true;
}

static void report_collision(MsCheckProgram *program, uint32_t module, const MsImport *import, MsSymbolId earlier) {
  const uint8_t stage = program->stage;
  program->stage = MS_STAGE_DECLARATIONS;
  if (earlier != 0 && !ms_check_is_prelude_symbol(program, &program->symbols.ptr[earlier])) {
    ms_check_reportf(program, module, import->local_pos, MS_CHECK_RESOLUTION,
                     "import %N collides with another %N in this module; rename one with 'import %N as other_name from ...'",
                     import->local, import->local, import->name);
  } else {
    ms_check_reportf(program, module, import->local_pos, MS_CHECK_RESOLUTION,
                     "duplicate or intrinsic name %N; this name is already declared, imported, or built in, so rename one of them",
                     import->local);
  }
  program->stage = stage;
}

/* A prelude name imported from a prelude module that no longer declares it (Map and Set moved out of
 * collections.ms): the declaration in another prelude module, so the import is still reported as redundant. */
static MsSymbolId prelude_symbol_elsewhere(MsCheckProgram *program, uint32_t target, MsName name) {
  for (size_t i = 0; i < MS_COUNT_OF(PRELUDE_MODULES); i++) {
    uint32_t other = 0;
    if (!find_module(program, ms_names_intern(program->names, ms_span_of_text(PRELUDE_MODULES[i])), &other) || other == target) continue;
    const MsSymbolId *found = ms_scope_get(&program->modules.ptr[other].scope, name);
    if (found != NULL && program->symbols.ptr[*found].module == other && program->symbols.ptr[*found].exported &&
        ms_check_is_prelude_symbol(program, &program->symbols.ptr[*found])) {
      return *found;
    }
  }
  return 0;
}

static bool is_prelude_module(const MsCheckProgram *program, uint32_t module) {
  const MsSpan id = ms_names_span(program->names, program->modules.ptr[module].id);
  for (size_t i = 0; i < MS_COUNT_OF(PRELUDE_MODULES); i++) {
    if (ms_span_is_text(id, PRELUDE_MODULES[i])) return true;
  }
  return false;
}

void ms_check_bind_imports(MsCheckProgram *program, uint32_t module) {
  const MsModule *tree = program->modules.ptr[module].tree;
  for (uint32_t i = 0; i < tree->nimports; i++) {
    const MsImport *import = &tree->imports[i];
    MsSymbolId symbol = 0;
    uint32_t target = 0;
    if (import_target(program, module, i, true, &target)) {
      const MsSymbolId *found = ms_scope_get(&program->modules.ptr[target].scope, import->name);
      if (found != NULL && program->symbols.ptr[*found].module == target && program->symbols.ptr[*found].exported) symbol = *found;
      if (symbol == 0 && is_prelude_module(program, target)) symbol = prelude_symbol_elsewhere(program, target, import->name);
    }
    const MsSymbolId *earlier = ms_scope_get(&program->modules.ptr[module].imports, import->local);
    if (earlier != NULL && ms_check_is_user_module(program, module)) report_collision(program, module, import, *earlier);
    ms_scope_put(&program->modules.ptr[module].imports, import->local, symbol);
  }
}

/* ---- bundled stdlib export index ---- */

MS_LIST_DEFINE(ExportModuleList, export_module_list, int32_t)
typedef struct ExportIndex { MsNames names; ExportModuleList any, types; bool built; } ExportIndex;
static ExportIndex export_index;
static atomic_flag export_lock = ATOMIC_FLAG_INIT;

static void record_export(MsName name, int32_t module, bool is_type) {
  while (export_index.any.len <= name) {
    export_module_list_push(&export_index.any, -1);
    export_module_list_push(&export_index.types, -1);
  }
  if (export_index.any.ptr[name] < 0) export_index.any.ptr[name] = module;
  if (is_type && export_index.types.ptr[name] < 0) export_index.types.ptr[name] = module;
}

static void index_module(MsCheckProgram *program, MsStdSource source, int32_t module) {
  MsArena arena = ms_arena_new();
  MsModule tree = {0};
  MsDiag diag = {0};
  if (ms_parse(&arena, program->names, source.text, &tree, &diag)) {
    for (uint32_t i = 0; i < tree.ndecls; i++) {
      MsName declared = MS_NAME_EMPTY;
      if (tree.decls[i]->is_exported && ms_decl_name(tree.decls[i], &declared) && declared != MS_NAME_EMPTY) {
        const bool is_type = tree.decls[i]->kind != MS_D_FN && tree.decls[i]->kind != MS_D_CONST;
        record_export(ms_names_intern(&export_index.names, ms_names_span(program->names, declared)), module, is_type);
      }
    }
  }
  ms_arena_free(&arena);
}

bool ms_std_exporter(MsCheckProgram *program, MsSpan name, bool types_only, MsStrBuild *out) {
  size_t count = 0;
  const MsStdSource *sources = ms_std_sources(&count);
  while (atomic_flag_test_and_set_explicit(&export_lock, memory_order_acquire)) {}
  if (!export_index.built) {
    ms_names_init(&export_index.names);
    for (size_t i = 0; i < count; i++) {
      if (!ms_span_starts_with_text(sources[i].name, "internal/")) index_module(program, sources[i], (int32_t)i);
    }
    export_index.built = true;
  }
  int32_t module = -1;
  MsName id = 0;
  if (ms_names_find(&export_index.names, name, &id) && id < export_index.any.len) {
    module = types_only ? export_index.types.ptr[id] : export_index.any.ptr[id];
  }
  atomic_flag_clear_explicit(&export_lock, memory_order_release);
  if (module < 0) return false;
  ms_strbuild_append_text(out, "@std/");
  ms_strbuild_append(out, sources[module].name);
  return true;
}

/* ---- import removal edit ---- */

typedef struct FixInput {
  MsSpan source;
  const MsToken *tokens;
  size_t count;
  const MsModule *tree;
  const MsImport *item;
  size_t at, last;
} FixInput;

static bool all_space(MsSpan text) {
  for (size_t i = 0; i < text.len; i++) {
    if (!ms_ascii_is_blank(text.ptr[i]) && text.ptr[i] != '\n' && text.ptr[i] != '\r') return false;
  }
  return true;
}

static MsSpan text_between(MsSpan source, uint32_t from, uint32_t to) {
  MsSpan out = {0};
  return from <= to && ms_span_slice(source, from, to, &out) ? out : (MsSpan){0};
}

static bool has_comment(MsSpan trivia) {
  size_t at = 0;
  return ms_span_find(trivia, ms_span_of_text("//"), &at) || ms_span_find(trivia, ms_span_of_text("/*"), &at);
}

static MsPos position_at(MsSpan source, uint32_t offset) {
  MsPos pos = {.offset = offset, .line = 1, .column = 1};
  for (uint32_t i = 0; i < offset; i++) {
    if (source.ptr[i] == '\n') { pos.line++; pos.column = 1; } else pos.column++;
  }
  return pos;
}

static size_t statement_start(const FixInput *in) {
  size_t first = 0;
  while (first < in->count && in->tokens[first].pos.offset < in->item->pos.offset) first++;
  return first;
}

static bool in_group(const FixInput *in) {
  const size_t first = statement_start(in);
  if (first + 1 >= in->count || in->tokens[first + 1].kind != MS_T_LParen) return false;
  for (size_t i = first + 2; i < in->count && in->tokens[i].kind != MS_T_RParen; i++) {
    const MsToken *tok = &in->tokens[i];
    if (tok->kind == MS_T_Name && ms_span_is_text(text_between(in->source, tok->pos.offset, tok->end.offset), "from")) return true;
  }
  return false;
}

static bool statement_end(const FixInput *in, uint32_t *end) {
  size_t depth = 0;
  for (size_t i = statement_start(in) + 1; i < in->count; i++) {
    const MsTok kind = (MsTok)in->tokens[i].kind;
    depth += kind == MS_T_LParen;
    if (kind == MS_T_RParen) {
      if (depth == 0) return false;
      if (--depth == 0) { *end = in->tokens[i].end.offset; return true; }
    }
  }
  return false;
}

static bool clause_end(const FixInput *in, uint32_t *end) {
  size_t i = statement_start(in);
  while (i < in->count && in->tokens[i].pos.offset < in->item->clause.offset) i++;
  while (i < in->count && in->tokens[i].kind != MS_T_String) i++;
  if (i == in->count) return false;
  uint32_t at = in->tokens[i].end.offset;
  while (at < in->source.len && ms_ascii_is_blank(in->source.ptr[at])) at++;
  *end = at < in->source.len && in->source.ptr[at] == ',' ? at + 1 : at;
  return true;
}

static bool group_removal(const FixInput *in, bool statement, uint32_t *from, uint32_t *to) {
  const uint32_t start = statement ? in->item->pos.offset : in->item->clause.offset;
  uint32_t end = 0;
  if (!(statement ? statement_end(in, &end) : clause_end(in, &end))) return false;
  uint32_t line_start = start, line_end = end;
  while (line_start > 0 && in->source.ptr[line_start - 1] != '\n') line_start--;
  while (line_end < in->source.len && in->source.ptr[line_end] != '\n') line_end++;
  const bool alone = all_space(text_between(in->source, line_start, start)) && all_space(text_between(in->source, end, line_end));
  *from = alone ? line_start : start;
  *to = alone ? (line_end < in->source.len ? line_end + 1 : line_end) : end;
  return true;
}

static MsString kept_comments(const FixInput *in, uint32_t from, uint32_t to) {
  const MsSpan trivia = text_between(in->source, from, to);
  return has_comment(trivia) ? ms_string_from_span(trivia) : ms_string_empty();
}

/* Widens an edit that empties its line to the whole line, so no blank or indent-only line is left behind. */
static void take_whole_line(const FixInput *in, MsImportFix *fix) {
  const MsSpan source = in->source;
  uint32_t start = fix->pos.offset, end = fix->end.offset;
  while (start > 0 && ms_ascii_is_blank(source.ptr[start - 1])) start--;
  while (end < source.len && ms_ascii_is_blank(source.ptr[end])) end++;
  if (ms_string_span(&fix->text).len != 0 || (start > 0 && source.ptr[start - 1] != '\n')) return;
  if (end < source.len && source.ptr[end] == '\r') end++;
  if (end < source.len && source.ptr[end] != '\n') return;
  fix->pos = (MsPos){.offset = start, .line = fix->pos.line, .column = 1};
  fix->end = end < source.len ? (MsPos){.offset = end + 1, .line = fix->end.line + 1, .column = 1}
                              : (MsPos){.offset = end, .line = fix->end.line, .column = fix->end.column + end - fix->end.offset};
}

static bool fix_among(const FixInput *in, MsImportFix *fix) {
  const MsToken *tokens = in->tokens;
  const size_t at = in->at, last = in->last;
  const bool final = last + 2 >= in->count || tokens[last + 2].kind == MS_T_RParen;
  const bool prev_comma = at > 0 && tokens[at - 1].kind == MS_T_Comma;
  if (last + 1 < in->count && tokens[last + 1].kind == MS_T_Comma && !(final && prev_comma)) {
    const MsToken *comma = &tokens[last + 1];
    MsPos end = comma->end;
    if (last + 2 < in->count && tokens[last + 2].pos.line == comma->end.line) end = tokens[last + 2].pos;
    *fix = (MsImportFix){.pos = tokens[at].pos, .end = end, .text = kept_comments(in, tokens[last].end.offset, comma->pos.offset)};
    take_whole_line(in, fix);
    return true;
  }
  if (!prev_comma) return false;
  const MsToken *comma = &tokens[at - 1];
  const MsPos end = last + 1 < in->count && tokens[last + 1].kind == MS_T_Comma ? tokens[last + 1].end : tokens[last].end;
  *fix = (MsImportFix){.pos = comma->pos, .end = end, .text = kept_comments(in, comma->end.offset, tokens[at].pos.offset)};
  return true;
}

static bool fix_statement(const FixInput *in, MsImportFix *fix) {
  MsPos end = in->tokens[in->at].end;
  MsStrBuild comments = ms_strbuild_new();
  uint32_t previous = in->item->pos.offset;
  for (size_t i = 0; i < in->count; i++) {
    const MsToken *tok = &in->tokens[i];
    if (tok->pos.offset < in->item->pos.offset) continue;
    const MsSpan trivia = text_between(in->source, previous, tok->pos.offset);
    if (has_comment(trivia)) ms_strbuild_append(&comments, trivia);
    previous = tok->end.offset;
    if (tok->kind == MS_T_String) { end = tok->end; break; }
  }
  const bool kept = ms_strbuild_length(&comments) != 0;
  *fix = (MsImportFix){.pos = in->item->pos, .end = end, .text = ms_strbuild_finish(&comments)};
  if (!kept) {
    const MsSpan tail = text_between(in->source, fix->end.offset, (uint32_t)in->source.len);
    size_t first = 0;
    while (first < tail.len && tail.ptr[first] != '\n') first++;
    if (first < tail.len && all_space(ms_span_of(tail.ptr, first))) {
      fix->end.offset += (uint32_t)first + 1;
      fix->end.line += 1;
      fix->end.column = 1;
    } else if (all_space(tail)) {
      fix->end.offset = (uint32_t)in->source.len;
      fix->end.column += (uint32_t)tail.len;
    }
  }
  return true;
}

bool ms_check_import_fix(const MsModule *tree, uint32_t index, MsSpan source, const MsToken *tokens, size_t count,
                         const bool *removed, MsImportFix *fix) {
  FixInput in = {.source = source, .tokens = tokens, .count = count, .tree = tree, .item = &tree->imports[index]};
  while (in.at < in.count && in.tokens[in.at].pos.offset != in.item->name_pos.offset) in.at++;
  if (in.at == in.count) return false;
  in.last = in.item->local_pos.offset != in.item->name_pos.offset ? in.at + 2 : in.at;
  if (in.last >= in.count) return false;
  uint32_t siblings = 0;
  bool single_clause = true;
  for (uint32_t other = 0; other < tree->nimports; other++) {
    if (other != index && removed != NULL && removed[other]) continue;
    siblings += tree->imports[other].clause.offset == in.item->clause.offset;
    single_clause = single_clause && !(tree->imports[other].pos.offset == in.item->pos.offset &&
                                      tree->imports[other].clause.offset != in.item->clause.offset);
  }
  if (siblings == 1 && in_group(&in)) {
    uint32_t from = 0, to = 0;
    if (!group_removal(&in, single_clause, &from, &to)) return false;
    *fix = (MsImportFix){.pos = position_at(in.source, from), .end = position_at(in.source, to), .text = ms_string_empty()};
    return true;
  }
  return siblings > 1 ? fix_among(&in, fix) : fix_statement(&in, fix);
}

/* ---- import error and redundant prelude import reporting ---- */

static MsSpan trim_suffix(MsSpan text, const char *suffix) {
  const MsSpan tail = ms_span_of_text(suffix);
  return ms_span_ends_with(text, tail) ? ms_span_of(text.ptr, text.len - tail.len) : text;
}

static MsSpan after_last_slash(MsSpan text) {
  size_t start = 0;
  for (size_t i = 0; i < text.len; i++) start = text.ptr[i] == '/' ? i + 1 : start;
  return ms_span_of(text.ptr + start, text.len - start);
}

static MsSpan module_stem(MsSpan name) {
  static const char *const PACKAGES[] = {"collections/", "concurrency/", "data/", "io/", "math/", "net/", "os/"};
  const MsSpan path = trim_suffix(name, ".ms");
  if (ms_span_is_text(path, "test/test") || ms_span_is_text(path, "test/bench")) return after_last_slash(path);
  for (size_t i = 0; i < MS_COUNT_OF(PACKAGES); i++) {
    if (ms_span_starts_with_text(path, PACKAGES[i])) {
      const size_t skip = ms_span_of_text(PACKAGES[i]).len;
      return ms_span_of(path.ptr + skip, path.len - skip);
    }
  }
  return path;
}

static bool std_exports(MsCheckProgram *program, MsSpan module, MsName name) {
  MsStdSource source = {0};
  MsModule parsed = {0};
  const MsModule *tree = NULL;
  if (!ms_std_source_find(module, &source)) return false;
  if (program->std_cache != NULL) {
    MsStrBuild file = ms_strbuild_new();
    ms_strbuild_append_text(&file, "@std/");
    ms_strbuild_append(&file, module);
    tree = ms_std_cache_tree(program->std_cache, ms_names_intern(program->names, ms_strbuild_span(&file)));
    ms_strbuild_free(&file);
  }
  MsDiag diag = {0};
  if (tree == NULL) {
    if (!ms_parse(&program->arena, program->names, source.text, &parsed, &diag)) return false;
    tree = &parsed;
  }
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    MsName declared = 0;
    if (tree->decls[i]->is_exported && ms_decl_name(tree->decls[i], &declared) && declared == name) return true;
  }
  return false;
}

static bool exported_elsewhere(MsCheckProgram *program, MsSpan name, MsStrBuild *found_path) {
  return !ms_is_prelude_type(name) && ms_std_exporter(program, name, false, found_path);
}

static void append_statement(MsStrBuild *text, MsSpan name, MsSpan module_path) {
  ms_strbuild_append_text(text, "import ");
  ms_strbuild_append(text, name);
  ms_strbuild_append_text(text, " from \"");
  ms_strbuild_append(text, module_path);
  ms_strbuild_append_text(text, "\"");
}

static bool renamed_module(MsSpan path, MsSpan *replacement) {
  if (ms_span_is_text(path, "@std/concurrency/flow.ms")) {
    *replacement = ms_span_of_text("@std/concurrency/resilience.ms");
    return true;
  }
  return false;
}

typedef struct ImportView { MsCheckProgram *program; uint32_t module; const MsImport *import; MsSpan name, path; } ImportView;

static bool suggest_module(const ImportView *view, const MsSpanList *modules, MsSpan *chosen) {
  MsSpan written = {0};
  (void)ms_check_std_path(view->path, &written);
  MsSpanList stems = {0};
  for (size_t i = 0; i < modules->len; i++) ms_span_list_push(&stems, module_stem(modules->ptr[i]));
  MsSpan stem = {0};
  bool found = ms_suggest_closest(module_stem(written), &stems, &stem);
  const MsSpan base = after_last_slash(written);
  *chosen = (MsSpan){0};
  for (size_t i = 0; i < modules->len && !found; i++) {
    if (ms_span_equal(after_last_slash(modules->ptr[i]), base)) { *chosen = modules->ptr[i]; found = true; }
  }
  for (size_t i = 0; i < modules->len && chosen->len == 0; i++) {
    if (ms_span_equal(module_stem(modules->ptr[i]), stem)) *chosen = modules->ptr[i];
  }
  ms_span_list_free(&stems);
  return found;
}

static bool std_has_module_with_extension(const MsSpanList *modules, MsSpan path) {
  for (size_t i = 0; i < modules->len; i++) {
    const MsSpan name = modules->ptr[i];
    if (name.len == path.len + 3 && ms_span_starts_with(name, path) && ms_span_ends_with_text(name, ".ms")) return true;
  }
  return false;
}

static MsString unknown_module_message(const ImportView *view) {
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(view->program, &text, "unknown standard module %S", view->path);
  MsSpan replacement = {0}, written = {0}, chosen = {0};
  (void)ms_check_std_path(view->path, &written);
  MsSpanList modules = {0};
  size_t count = 0;
  const MsStdSource *sources = ms_std_sources(&count);
  for (size_t i = 0; i < count; i++) {
    if (!ms_span_starts_with_text(sources[i].name, "internal/")) ms_span_list_push(&modules, sources[i].name);
  }
  MsStrBuild elsewhere = ms_strbuild_new();
  if (renamed_module(view->path, &replacement)) {
    ms_check_appendf(view->program, &text, "; it was renamed: import '%S'", replacement);
  } else if (std_has_module_with_extension(&modules, written)) {
    ms_check_appendf(view->program, &text, "; did you mean '%S.ms'? Import paths end in .ms", view->path);
  } else {
    const bool suggested = suggest_module(view, &modules, &chosen);
    const MsName name = ms_names_intern(view->program->names, view->name);
    if (!(suggested && std_exports(view->program, chosen, name)) && exported_elsewhere(view->program, view->name, &elsewhere)) {
      ms_check_appendf(view->program, &text, "; %S is exported by another standard module, so write: ", view->name);
      append_statement(&text, view->name, ms_strbuild_span(&elsewhere));
    } else if (suggested) ms_check_appendf(view->program, &text, "; did you mean '@std/%S'?", chosen);
  }
  ms_strbuild_free(&elsewhere);
  ms_span_list_free(&modules);
  return ms_strbuild_finish(&text);
}

static MsString export_message(const ImportView *view, uint32_t target) {
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(view->program, &text, "module does not export %S", view->name);
  MsSpanList exports = {0};
  bool private_name = false;
  for (MsSymbolId id = 1; id < view->program->symbols.len; id++) {
    const MsSymbol *sym = &view->program->symbols.ptr[id];
    if (sym->module != target || sym->decl == NULL) continue;
    if (sym->exported) ms_span_list_push(&exports, ms_names_span(view->program->names, sym->name));
    else if (sym->name == view->import->name) private_name = true;
  }
  MsSpan written = {0};
  private_name = private_name && !ms_check_std_path(view->path, &written);
  MsStrBuild elsewhere = ms_strbuild_new();
  const MsSpan stem = trim_suffix(after_last_slash(view->path), ".ms");
  if (private_name) {
    ms_check_appendf(view->program, &text, "; it is declared in %S but not exported, so write 'export' before its declaration", view->path);
  } else if (ms_span_equal(stem, view->name) && exports.len != 0) {
    ms_check_appendf(view->program, &text, "; %S is that module, and namespace imports are unsupported, so import what it exports by name: ", view->path);
    ms_suggest_list(&text, &exports, 12);
  } else if (!ms_suggest_did_you_mean(&text, view->name, &exports)) {
    if (exported_elsewhere(view->program, view->name, &elsewhere)) {
      ms_strbuild_append_text(&text, "; another standard module exports it, so replace this import with: ");
      append_statement(&text, view->name, ms_strbuild_span(&elsewhere));
    } else if (exports.len == 0) {
      ms_check_appendf(view->program, &text, "; %S exports nothing; namespace imports are unsupported, so import individual exported declarations", view->path);
    } else {
      ms_check_appendf(view->program, &text, "; %S exports: ", view->path);
      ms_suggest_list(&text, &exports, 12);
      ms_check_appendf(view->program, &text, "; namespace imports are unsupported, so import individual exports with 'import Name, OtherName from \"%S\"'", view->path);
    }
  }
  ms_strbuild_free(&elsewhere);
  ms_span_list_free(&exports);
  return ms_strbuild_finish(&text);
}

bool ms_check_is_prelude_declaration(MsSpan file, MsSpan name) {
  return (ms_span_is_text(file, "@std/core.ms") || ms_span_is_text(file, "@std/collections/collections.ms") ||
          ms_span_is_text(file, "@std/collections/map.ms") || ms_span_is_text(file, "@std/collections/set.ms")) &&
         ms_is_prelude_type(name);
}

bool ms_check_is_prelude_symbol(const MsCheckProgram *program, const MsSymbol *symbol) {
  return ms_check_is_prelude_declaration(ms_names_span(program->names, program->modules.ptr[symbol->module].id),
                                         ms_names_span(program->names, symbol->name));
}

static MsPos name_end(const MsImport *import, MsSpan name) {
  MsPos end = import->name_pos;
  end.offset += (uint32_t)name.len;
  end.column += (uint32_t)name.len;
  return end;
}

bool ms_check_imported_from_missing(const MsCheckProgram *program, uint32_t module, MsName name) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  for (uint32_t i = 0; info->targets != NULL && i < info->tree->nimports; i++) {
    const int32_t target = info->targets[i];
    if (info->tree->imports[i].local == name && target >= 0 && program->modules.ptr[target].missing) return true;
  }
  return false;
}

static MsSpan text_from(MsSpan source, uint32_t offset) {
  return offset <= source.len ? ms_span_of(source.ptr + offset, source.len - offset) : (MsSpan){0};
}

static MsSpan line_of(MsSpan text) {
  size_t end = 0;
  while (end < text.len && text.ptr[end] != '\n') end++;
  return ms_span_of(text.ptr, end);
}

static void report_unresolved(const ImportView *view, uint32_t index, MsSpan source) {
  uint32_t target = 0;
  MsString message = {0};
  MsSpan written = {0};
  const bool standard = ms_check_std_path(view->path, &written);
  if (import_target(view->program, view->module, index, false, &target)) {
    if (view->program->modules.ptr[target].missing) return;
    message = export_message(view, target);
  } else if (standard) message = unknown_module_message(view);
  else return;
  ms_check_report(view->program, view->module, view->import->name_pos, MS_CHECK_RESOLUTION, message);
  ms_check_attach_end(view->program, name_end(view->import, view->name));
  MsSpan replacement = {0};
  if (renamed_module(view->path, &replacement)) {
    size_t at = 0;
    const MsSpan from = text_from(source, view->import->clause.offset);
    MsStrBuild old = ms_strbuild_new();
    ms_strbuild_append_byte(&old, '"');
    ms_strbuild_append(&old, view->path);
    ms_strbuild_append_byte(&old, '"');
    if (ms_span_find(line_of(from), ms_strbuild_span(&old), &at)) {
      MsPos start = view->import->clause;
      start.offset += (uint32_t)at;
      start.column += (uint32_t)at;
      MsPos end = {.offset = start.offset + (uint32_t)old.bytes.len, .line = start.line,
                   .column = start.column + (uint32_t)old.bytes.len};
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_printf(&text, "\"%.*s\"", (int)replacement.len, (const char *)replacement.ptr);
      ms_check_attach_fix(view->program, start, end, ms_strbuild_finish(&text));
    }
    ms_strbuild_free(&old);
  }
}

void ms_check_report_imports(MsCheckProgram *program, uint32_t module, MsSpan source) {
  const MsModule *tree = program->modules.ptr[module].tree;
  for (uint32_t i = 0; i < tree->nimports; i++) {
    const MsImport *import = &tree->imports[i];
    const ImportView view = {.program = program, .module = module, .import = import,
                             .name = ms_names_span(program->names, import->name), .path = import->path};
    const MsSymbolId *found = ms_scope_get(&program->modules.ptr[module].imports, import->local);
    if (found == NULL) continue;
    if (*found == 0) report_unresolved(&view, i, source);
    else if (import->local == import->name && ms_check_is_prelude_symbol(program, &program->symbols.ptr[*found])) {
      ms_check_reportf(program, module, import->name_pos, MS_CHECK_RESOLUTION,
                       "redundant prelude import %S; remove %S from this import and use its prelude declaration directly",
                       view.name, view.name);
      ms_check_attach_end(program, name_end(import, view.name));
      MsLexed lexed = {0};
      MsDiag diag = {0};
      MsImportFix fix = {0};
      if (ms_lex(&program->arena, source, &lexed, &diag) &&
          ms_check_import_fix(tree, i, source, lexed.tokens, lexed.ntokens, NULL, &fix)) {
        ms_check_attach_fix(program, fix.pos, fix.end, fix.text);
      }
    }
  }
}

/* ---- redundant label removal ---- */

enum { MAX_PARAMS = 64 };
typedef struct LabelCut { size_t from, to; } LabelCut;
MS_LIST_DEFINE(CutList, cut_list, LabelCut)
typedef struct LabelScan { const MsCheckProgram *program; const MsFacts *facts; MsSpan source; CutList cuts; } LabelScan;

static int64_t cut_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const LabelCut *x = (const void *)a, *y = (const void *)b;
  return x->from == y->from ? 0 : (x->from < y->from ? -1 : 1);
}

static void drop_label(LabelScan *scan, size_t from, size_t to, size_t name_len) {
  const MsSpan gap = ms_span_of(scan->source.ptr + from, to - from);
  bool commented = false;
  for (size_t i = 0; i + 1 < gap.len; i++) commented = commented || (gap.ptr[i] == '/' && (gap.ptr[i + 1] == '/' || gap.ptr[i + 1] == '*'));
  if (!commented) { cut_list_push(&scan->cuts, (LabelCut){from, to}); return; }
  size_t colon = name_len;
  while (colon < gap.len && gap.ptr[colon] != ':') {
    if (gap.ptr[colon] == '/' && colon + 1 < gap.len && gap.ptr[colon + 1] == '/') {
      while (colon < gap.len && gap.ptr[colon] != '\n') colon++;
    } else if (gap.ptr[colon] == '/' && colon + 1 < gap.len && gap.ptr[colon + 1] == '*') {
      colon += 2;
      while (colon + 1 < gap.len && !(gap.ptr[colon] == '*' && gap.ptr[colon + 1] == '/')) colon++;
      colon += 2;
    } else colon++;
  }
  if (colon >= gap.len) return;
  size_t spaces = colon + 1;
  while (spaces < gap.len && (gap.ptr[spaces] == ' ' || gap.ptr[spaces] == '\t')) spaces++;
  cut_list_push(&scan->cuts, (LabelCut){from, from + name_len});
  cut_list_push(&scan->cuts, (LabelCut){from + colon, from + spaces});
}

static int parameter_of(const MsCall *call, MsNode node) {
  for (uint32_t p = 0; p < call->arg_count; p++) {
    if (call->args[p].source == MS_ARG_WRITTEN && call->args[p].node.node == node) return (int)p;
  }
  return -1;
}

static void label_scan_expr(void *ctx, const MsExpr *expr) {
  LabelScan *scan = ctx;
  if (expr->kind != MS_E_CALL) return;
  const MsCall *call = ms_facts_call(scan->facts, expr->id);
  if (call == NULL || call->callee.kind == MS_REF_CASE || call->arg_count > MAX_PARAMS) return;
  bool supplied[MAX_PARAMS] = {false};
  for (uint32_t p = 0; p < call->arg_count; p++) {
    bool written = false;
    for (uint32_t a = 0; a < expr->u.call.args.len; a++) written = written || call->args[p].node.node == expr->u.call.args.ptr[a].value->id;
    supplied[p] = call->args[p].source == MS_ARG_WRITTEN && !written;
  }
  for (uint32_t a = 0; a < expr->u.call.args.len; a++) {
    const MsArg *arg = &expr->u.call.args.ptr[a];
    const int p = parameter_of(call, arg->value->id);
    if (p < 0) continue;
    uint32_t first = 0;
    while (first < call->arg_count && supplied[first]) first++;
    const MsSpan label = arg->has_name ? ms_names_span(scan->program->names, arg->name) : (MsSpan){0};
    if (arg->has_name && first == (uint32_t)p && arg->value->kind == MS_E_NAME && arg->value->u.sym == arg->name &&
        arg->pos.offset < arg->value->pos.offset && arg->value->pos.offset <= scan->source.len) {
      drop_label(scan, arg->pos.offset, arg->value->pos.offset, label.len);
    }
    supplied[p] = true;
  }
}

MsSpan ms_drop_redundant_labels(MsArena *arena, const MsCheckProgram *program, uint32_t module, MsSpan source) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  LabelScan scan = {.program = program, .facts = &info->facts, .source = source};
  const MsVisitor visitor = {.ctx = &scan, .expr = label_scan_expr};
  for (uint32_t i = 0; i < info->tree->ndecls; i++) ms_walk_decl(&visitor, info->tree->decls[i]);
  if (scan.cuts.len == 0) { cut_list_free(&scan.cuts); return source; }
  ms_sort((uint8_t *)scan.cuts.ptr, scan.cuts.len, sizeof(LabelCut), cut_order, NULL);
  MsStrBuild edited = ms_strbuild_new();
  size_t cursor = 0;
  for (size_t i = 0; i < scan.cuts.len; i++) {
    ms_strbuild_append(&edited, ms_span_of(source.ptr + cursor, scan.cuts.ptr[i].from - cursor));
    cursor = scan.cuts.ptr[i].to;
  }
  ms_strbuild_append(&edited, ms_span_of(source.ptr + cursor, source.len - cursor));
  const MsSpan result = ms_message_take_builder(arena, &edited);
  cut_list_free(&scan.cuts);
  return result;
}

/* ---- immutable binding `var` edit ---- */

static size_t find_walrus(MsSpan line) {
  for (size_t i = 0; i + 1 < line.len; i++) if (line.ptr[i] == ':' && line.ptr[i + 1] == '=') return i;
  return SIZE_MAX;
}

static bool has_stop(MsSpan text) {
  for (size_t i = 0; i < text.len; i++) if (text.ptr[i] == ',' || text.ptr[i] == ')') return true;
  return false;
}

static MsSpan trim_end_spaces(MsSpan text) {
  size_t end = text.len;
  while (end > 0 && ms_ascii_is_space(text.ptr[end - 1])) end--;
  return ms_span_of(text.ptr, end);
}

static bool var_rewrite(MsSpan name, MsSpan after, size_t *length, MsStrBuild *text) {
  size_t spaces = 0;
  while (spaces < after.len && after.ptr[spaces] == ' ') spaces++;
  const MsSpan rest = ms_span_of(after.ptr + spaces, after.len - spaces);
  if (ms_span_starts_with_text(rest, ":=")) {
    *length = name.len + spaces + 2;
    ms_strbuild_append_text(text, "var ");
    ms_strbuild_append(text, name);
    ms_strbuild_append_text(text, " =");
    return true;
  }
  if (rest.len == 0 || rest.ptr[0] != ':') return false;
  size_t line_len = 0;
  while (line_len < after.len && after.ptr[line_len] != '\n') line_len++;
  const MsSpan line = ms_span_of(after.ptr, line_len);
  const size_t walrus = find_walrus(line);
  ms_strbuild_append_text(text, "var ");
  ms_strbuild_append(text, name);
  if (walrus == SIZE_MAX || has_stop(ms_span_of(line.ptr, walrus))) { *length = name.len; return true; }
  ms_strbuild_append(text, trim_end_spaces(ms_span_of(after.ptr, walrus)));
  ms_strbuild_append_text(text, " =");
  *length = name.len + walrus + 2;
  return true;
}

bool ms_var_fix(MsSpan source, MsPos decl, MsVarFix *fix) {
  if (decl.offset >= source.len) return false;
  const MsSpan from = ms_span_of(source.ptr + decl.offset, source.len - decl.offset);
  size_t name_len = 0;
  while (name_len < from.len && (ms_ascii_is_alnum(from.ptr[name_len]) || from.ptr[name_len] == '_')) name_len++;
  if (name_len == 0) return false;
  MsStrBuild text = ms_strbuild_new();
  size_t length = 0;
  if (!var_rewrite(ms_span_of(from.ptr, name_len), ms_span_of(from.ptr + name_len, from.len - name_len), &length, &text)) {
    ms_strbuild_free(&text);
    return false;
  }
  fix->pos = decl;
  fix->end = (MsPos){.offset = decl.offset + (uint32_t)length, .line = decl.line, .column = decl.column + (uint32_t)length};
  fix->replacement = ms_strbuild_finish(&text);
  return true;
}
