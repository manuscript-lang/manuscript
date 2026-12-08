/* compiler/check/imports.c: loading bundled standard modules, binding imports, import diagnostics, and stdlib export index. */
#include "abi/prelude.h"
#include "base/intern.h"
#include "base/list.h"
#include "base/message.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/program.h"
#include "compiler/check/std_cache.h"
#include "compiler/syntax/parse.h"

#include <stdatomic.h>

/* ---- loading and binding ---- */

bool ms_check_std_path(MsSpan path, MsSpan *name) {
  return ms_span_starts_with_text(path, "@std/") && ms_span_slice(path, 5, path.len, name);
}

/* The index of the module with logical path `file`, or false. */
static bool find_module(const MsCheckProgram *program, MsName file, uint32_t *out) {
  for (uint32_t index = 0; index < program->modules.len; index++) {
    if (program->modules.ptr[index].id == file) {
      *out = index;
      return true;
    }
  }
  return false;
}

static bool try_std_suffixes(MsCheckProgram *program, MsSpan path, const char *const *suffixes, size_t count,
                             MsName *chosen) {
  const MsSpan extension = ms_span_of_text(".ms");
  MsStdSource source = {0};
  for (size_t index = 0; index < count; index++) {
    MsStrBuild variant = ms_strbuild_new();
    ms_strbuild_append(&variant, ms_span_of(path.ptr, path.len - extension.len));
    ms_strbuild_append_byte(&variant, '_');
    ms_strbuild_append_text(&variant, suffixes[index]);
    ms_strbuild_append(&variant, extension);
    const MsSpan found = ms_strbuild_span(&variant);
    MsSpan found_name = {0};
    const bool exists = ms_check_std_path(found, &found_name) && ms_std_source_find(found_name, &source);
    const MsName resolved = exists ? ms_names_intern(program->names, found) : 0;
    ms_strbuild_free(&variant);
    if (exists) {
      *chosen = resolved;
      return true;
    }
  }
  return false;
}

/* When checking or hovering a target-variant file (such as `*_posix.ms` on Windows) whose `@std/` import has no plain
 * file, fall back to the target family implied by the importing file's suffix. Returns 0 for non-variant files. */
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
  static const struct {
    const char *tag;
    const char *const *list;
    size_t count;
  } CASES[] = {
      {"_linux_amd64", LINUX_AMD64, MS_COUNT_OF(LINUX_AMD64)},
      {"_linux_arm64", LINUX_ARM64, MS_COUNT_OF(LINUX_ARM64)},
      {"_macos_amd64", MACOS_AMD64, MS_COUNT_OF(MACOS_AMD64)},
      {"_macos_arm64", MACOS_ARM64, MS_COUNT_OF(MACOS_ARM64)},
      {"_windows_amd64", WINDOWS_AMD64, MS_COUNT_OF(WINDOWS_AMD64)},
      {"_windows_arm64", WINDOWS_ARM64, MS_COUNT_OF(WINDOWS_ARM64)},
      {"_linux", LINUX, MS_COUNT_OF(LINUX)},
      {"_macos", MACOS, MS_COUNT_OF(MACOS)},
      {"_posix", POSIX, MS_COUNT_OF(POSIX)},
      {"_windows", WINDOWS, MS_COUNT_OF(WINDOWS)},
  };
  const MsSpan extension = ms_span_of_text(".ms");
  if (importer.len <= extension.len || !ms_span_ends_with(importer, extension)) {
    return 0;
  }
  const MsSpan stem = ms_span_of(importer.ptr, importer.len - extension.len);
  for (size_t i = 0; i < MS_COUNT_OF(CASES); i++) {
    const MsSpan tag = ms_span_of_text(CASES[i].tag);
    if (stem.len > tag.len && ms_span_ends_with(stem, tag)) {
      const uint8_t before = stem.ptr[stem.len - tag.len - 1];
      if (before == '/' || before == '\\') {
        continue;
      }
      for (size_t j = 0; j < CASES[i].count; j++) {
        suffixes[j] = CASES[i].list[j];
      }
      return CASES[i].count;
    }
  }
  return 0;
}

/* The bundled module an import of `path` loads on this target: `name_<os>_<arch>.ms`, `name_<os>.ms`, `name_posix.ms`,
 * then `name.ms`, whichever the bundle holds first (falling back to the importer's suffix target when needed). */
static MsName target_std_file(MsCheckProgram *program, MsSpan importer, MsSpan path) {
  MsSpan name = {0};
  MsStdSource source = {0};
  const MsSpan extension = ms_span_of_text(".ms");
  if (!ms_check_std_path(path, &name) || name.len <= extension.len ||
      !ms_span_equal(ms_span_of(name.ptr + name.len - extension.len, extension.len), extension)) {
    return ms_names_intern(program->names, path);
  }
  const char *host_suffixes[3];
  const size_t host_count = ms_target_suffixes(host_suffixes);
  MsName chosen = 0;
  if (try_std_suffixes(program, path, host_suffixes, host_count, &chosen)) {
    return chosen;
  }
  if (ms_std_source_find(name, &source)) {
    return ms_names_intern(program->names, path);
  }
  if (importer.len > 0) {
    const char *fallback[4];
    const size_t fallback_count = importer_target_suffixes(importer, fallback);
    if (fallback_count > 0 && try_std_suffixes(program, path, fallback, fallback_count, &chosen)) {
      return chosen;
    }
  }
  return ms_names_intern(program->names, path);
}

/* Parses and adds the bundled module `requested` unless it is already loaded; false when there is no such module. */
static bool load_std_module(MsCheckProgram *program, MsSpan importer, MsSpan requested, uint32_t *out) {
  const MsName file = target_std_file(program, importer, requested);
  if (find_module(program, file, out)) {
    return true;
  }
  const MsSpan path = ms_names_span(program->names, file);
  MsSpan name = {0};
  MsStdSource source = {0};
  if (!ms_check_std_path(path, &name) || !ms_std_source_find(name, &source)) {
    return false;
  }
  const MsModule *cached = program->std_cache != NULL ? ms_std_cache_tree(program->std_cache, file) : NULL;
  if (cached != NULL) {
    /* A lazy check sets bodies aside in the functions of its own copy: the cache's trees stay whole between programs. */
    *out = ms_check_add_module(program, file, program->lazy_std ? ms_check_clone_for_deferral(program, cached) : cached);
    program->modules.ptr[*out].source = source.text;
    return true;
  }
  MsModule *tree = MS_ARENA_NEW(&program->arena, MsModule);
  MsDiag diag = {0};
  /* A lazy check leaves the bodies of the bundled functions unparsed until something reaches them (check.c). */
  const bool parsed = program->lazy_std && source.bodies != NULL
                          ? ms_parse_bodies(&program->arena, program->names, source.text, source.bodies, *source.nbodies, NULL,
                                            NULL, tree, &diag)
                          : ms_parse(&program->arena, program->names, source.text, tree, &diag);
  if (!parsed) {
    *tree = (MsModule){0}; /* an empty module keeps the importer's bindings; the parse error is reported below */
  }
  *out = ms_check_add_module(program, file, tree);
  program->modules.ptr[*out].source = source.text;
  if (!parsed) {
    ms_check_report(program, *out, diag.pos, MS_CHECK_RESOLUTION,
                    ms_string_from_span(ms_message_format(&program->arena, "parse: %S (in the bundled standard library)", diag.message, (MsSpan){0})));
  }
  return true;
}

/* The modules whose types every module sees without an import. */
static const char *const PRELUDE_MODULES[] = {"@std/core.ms", "@std/collections/collections.ms", "@std/intrinsics.ms", "@std/collections/ordering.ms"};

static void scan_test_needs(const MsCheckProgram *program, bool *tests, bool *bench, bool *fixture) {
  *tests = false;
  *bench = false;
  *fixture = false;
  for (uint32_t module = 0; module < program->modules.len; module++) {
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      const MsDecl *decl = tree->decls[index];
      if (decl->kind == MS_D_TEST) {
        *tests = true;
        *bench = *bench || decl->u.test.bench;
      } else if (decl->kind == MS_D_FN && ms_span_is_text(ms_names_span(program->names, decl->u.fn.name), "make_fixture")) {
        *fixture = true;
      }
    }
  }
}

void ms_check_load_std(MsCheckProgram *program) {
  for (size_t index = 0; index < MS_COUNT_OF(PRELUDE_MODULES); index++) {
    uint32_t loaded = 0;
    (void)load_std_module(program, (MsSpan){0}, ms_span_of_text(PRELUDE_MODULES[index]), &loaded);
  }
  bool need_tests = false, need_bench = false, need_fixture = false;
  scan_test_needs(program, &need_tests, &need_bench, &need_fixture);
  if (need_tests) {
    uint32_t loaded = 0;
    (void)load_std_module(program, (MsSpan){0}, ms_span_of_text("@std/internal/test_runner.ms"), &loaded);
    if (need_bench) {
      (void)load_std_module(program, (MsSpan){0}, ms_span_of_text("@std/test/bench.ms"), &loaded);
    }
    if (need_fixture) {
      (void)load_std_module(program, (MsSpan){0}, ms_span_of_text("@std/test/test.ms"), &loaded);
    }
  }
  if (program->all_std) {
    size_t count = 0;
    const MsStdSource *sources = ms_std_sources(&count);
    for (size_t index = 0; index < count; index++) {
      MsStrBuild path = ms_strbuild_new();
      ms_strbuild_append_text(&path, "@std/");
      ms_strbuild_append(&path, sources[index].name);
      uint32_t loaded = 0;
      (void)load_std_module(program, (MsSpan){0}, ms_strbuild_span(&path), &loaded);
      ms_strbuild_free(&path);
    }
  }
  for (uint32_t module = 0; module < program->modules.len; module++) {
    const MsModule *tree = program->modules.ptr[module].tree;
    const MsSpan importer = ms_names_span(program->names, program->modules.ptr[module].file);
    for (uint32_t index = 0; index < tree->nimports; index++) {
      MsSpan name = {0};
      uint32_t loaded = 0;
      if (ms_check_std_path(tree->imports[index].path, &name)) {
        (void)load_std_module(program, importer, tree->imports[index].path, &loaded);
      }
    }
    if (module + 1 == program->modules.len) {
      uint32_t loaded = 0;
      (void)load_std_module(program, (MsSpan){0}, ms_span_of_text("@std/string.ms"), &loaded);
    }
  }
}

/* The module an import names (`load` loads missing std targets), or false when it does not resolve. */
static bool import_target(MsCheckProgram *program, uint32_t module, uint32_t index, bool load, uint32_t *target) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  const MsSpan path = info->tree->imports[index].path;
  MsSpan name = {0};
  if (ms_check_std_path(path, &name)) {
    return load ? load_std_module(program, ms_names_span(program->names, info->file), path, target)
                : find_module(program, ms_names_intern(program->names, path), target);
  }
  if (info->targets == NULL || info->targets[index] < 0) {
    return false;
  }
  *target = (uint32_t)info->targets[index];
  return true;
}

/* A second import of a name this module already imported. */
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

void ms_check_bind_imports(MsCheckProgram *program, uint32_t module) {
  const MsModule *tree = program->modules.ptr[module].tree;
  for (uint32_t index = 0; index < tree->nimports; index++) {
    const MsImport *import = &tree->imports[index];
    MsSymbolId symbol = 0;
    uint32_t target = 0;
    if (import_target(program, module, index, true, &target)) {
      const MsSymbolId *found = ms_scope_get(&program->modules.ptr[target].scope, import->name);
      if (found != NULL && program->symbols.ptr[*found].module == target &&
          program->symbols.ptr[*found].exported) {
        symbol = *found;
      }
    }
    const MsSymbolId *earlier = ms_scope_get(&program->modules.ptr[module].imports, import->local);
    if (earlier != NULL && ms_check_is_user_module(program, module)) {
      report_collision(program, module, import, *earlier);
    }
    ms_scope_put(&program->modules.ptr[module].imports, import->local, symbol);
  }
}

/* ---- bundled stdlib export index ---- */

/* The exporters of every standard name, built from one parse of each bundled module the first time a name is
 * asked for and kept for the process: a diagnostic for a mistyped name (a language server meets one per keystroke)
 * no longer parses the whole library. `any` and `types` are indexed by the id of a name in `names`; -1 means no
 * module, otherwise the first module in name order. */
MS_LIST_DEFINE(ExportModuleList, export_module_list, int32_t)

typedef struct ExportIndex {
  MsNames names;
  ExportModuleList any, types;
  bool built;
} ExportIndex;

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

static bool declared_name(const MsDecl *decl, const MsNames *names, MsSpan *name, bool *is_type) {
  MsName declared = MS_NAME_EMPTY;
  if (!ms_decl_name(decl, &declared)) return false;
  *is_type = decl->kind != MS_D_FN && decl->kind != MS_D_CONST;
  if (!decl->is_exported || declared == MS_NAME_EMPTY) return false;
  *name = ms_names_span(names, declared);
  return true;
}

static void index_module(MsCheckProgram *program, MsStdSource source, int32_t module) {
  MsArena arena = ms_arena_new();
  MsModule tree = {0};
  MsDiag diag = {0};
  if (ms_parse(&arena, program->names, source.text, &tree, &diag)) {
    for (uint32_t index = 0; index < tree.ndecls; index++) {
      MsSpan name;
      bool is_type;
      if (declared_name(tree.decls[index], program->names, &name, &is_type)) {
        record_export(ms_names_intern(&export_index.names, name), module, is_type);
      }
    }
  }
  ms_arena_free(&arena);
}

static void build_index(MsCheckProgram *program, const MsStdSource *sources, size_t count) {
  ms_names_init(&export_index.names);
  for (size_t index = 0; index < count; index++) {
    if (ms_span_starts_with_text(sources[index].name, "internal/")) continue;
    index_module(program, sources[index], (int32_t)index);
  }
  export_index.built = true;
}

bool ms_std_exporter(MsCheckProgram *program, MsSpan name, bool types_only, MsStrBuild *out) {
  size_t count = 0;
  const MsStdSource *sources = ms_std_sources(&count);
  while (atomic_flag_test_and_set_explicit(&export_lock, memory_order_acquire)) {
  }
  if (!export_index.built) build_index(program, sources, count);
  int32_t module = -1;
  MsName id;
  if (ms_names_find(&export_index.names, name, &id) && id < export_index.any.len) {
    module = types_only ? export_index.types.ptr[id] : export_index.any.ptr[id];
  }
  atomic_flag_clear_explicit(&export_lock, memory_order_release);
  if (module < 0) return false;
  ms_strbuild_append_text(out, "@std/");
  ms_strbuild_append(out, sources[module].name);
  return true;
}

/* ---- import error and redundant prelude import reporting ---- */

/* The public bundled modules, by name below `@std/`, in sorted order. */
static void std_module_names(MsSpanList *out) {
  size_t count = 0;
  const MsStdSource *sources = ms_std_sources(&count);
  for (size_t index = 0; index < count; index++) {
    if (!ms_span_starts_with_text(sources[index].name, "internal/")) {
      ms_span_list_push(out, sources[index].name);
    }
  }
}

static MsSpan trim_suffix(MsSpan text, const char *suffix) {
  const MsSpan tail = ms_span_of_text(suffix);
  return ms_span_ends_with(text, tail) ? ms_span_of(text.ptr, text.len - tail.len) : text;
}

static MsSpan after_last_slash(MsSpan text) {
  size_t start = 0;
  for (size_t index = 0; index < text.len; index++) {
    start = text.ptr[index] == '/' ? index + 1 : start;
  }
  return ms_span_of(text.ptr + start, text.len - start);
}

/* The module name without its package folder and extension: `net/http.ms` is `http`. */
static MsSpan module_stem(MsSpan name) {
  static const char *const PACKAGES[] = {"collections/", "concurrency/", "data/", "io/", "math/", "net/", "os/"};
  const MsSpan path = trim_suffix(name, ".ms");
  if (ms_span_is_text(path, "test/test") || ms_span_is_text(path, "test/bench")) {
    return after_last_slash(path);
  }
  for (size_t index = 0; index < MS_COUNT_OF(PACKAGES); index++) {
    if (ms_span_starts_with_text(path, PACKAGES[index])) {
      const size_t skip = ms_span_of_text(PACKAGES[index]).len;
      return ms_span_of(path.ptr + skip, path.len - skip);
    }
  }
  return path;
}

/* Whether the bundled module `module` (a name below `@std/`) exports a declaration called `name`. */
static bool std_exports(MsCheckProgram *program, MsSpan module, MsName name) {
  MsStdSource source = {0};
  MsModule parsed = {0};
  const MsModule *tree = NULL;
  if (!ms_std_source_find(module, &source)) {
    return false;
  }
  if (program->std_cache != NULL) { /* the parsed bundled modules are shared: no parse per suggestion */
    MsStrBuild file = ms_strbuild_new();
    ms_strbuild_append_text(&file, "@std/");
    ms_strbuild_append(&file, module);
    tree = ms_std_cache_tree(program->std_cache, ms_names_intern(program->names, ms_strbuild_span(&file)));
    ms_strbuild_free(&file);
  }
  MsDiag diag = {0};
  if (tree == NULL) {
    if (!ms_parse(&program->arena, program->names, source.text, &parsed, &diag)) {
      return false;
    }
    tree = &parsed;
  }
  for (uint32_t index = 0; index < tree->ndecls; index++) {
    MsName declared = 0;
    if (tree->decls[index]->is_exported && ms_decl_name(tree->decls[index], &declared) && declared == name) {
      return true;
    }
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

/* The module name that replaces a renamed standard module, or false. */
static bool renamed_module(MsSpan path, MsSpan *replacement) {
  if (ms_span_is_text(path, "@std/concurrency/flow.ms")) {
    *replacement = ms_span_of_text("@std/concurrency/resilience.ms");
    return true;
  }
  return false;
}

typedef struct ImportView {
  MsCheckProgram *program;
  uint32_t module;
  const MsImport *import;
  MsSpan name; /* the imported name */
  MsSpan path; /* the module path as written */
} ImportView;

/* The suggestion for a module path that no bundled module has: a path with the extension, the same file under
 * another folder, or the closest spelling. Appends nothing when there is none. */
static bool suggest_module(const ImportView *view, const MsSpanList *modules, MsSpan *chosen) {
  MsSpan written = {0};
  (void)ms_check_std_path(view->path, &written);
  MsSpanList stems = {0};
  for (size_t index = 0; index < modules->len; index++) {
    ms_span_list_push(&stems, module_stem(modules->ptr[index]));
  }
  MsSpan stem = {0};
  bool found = ms_suggest_closest(module_stem(written), &stems, &stem);
  const MsSpan base = after_last_slash(written);
  *chosen = (MsSpan){0};
  for (size_t index = 0; index < modules->len && !found; index++) {
    if (ms_span_equal(after_last_slash(modules->ptr[index]), base)) {
      *chosen = modules->ptr[index];
      found = true;
    }
  }
  for (size_t index = 0; index < modules->len && chosen->len == 0; index++) {
    if (ms_span_equal(module_stem(modules->ptr[index]), stem)) {
      *chosen = modules->ptr[index];
    }
  }
  ms_span_list_free(&stems);
  return found;
}

/* Whether a bundled module is called `path` plus the extension. */
static bool std_has_module_with_extension(const MsSpanList *modules, MsSpan path) {
  for (size_t index = 0; index < modules->len; index++) {
    const MsSpan name = modules->ptr[index];
    if (name.len == path.len + 3 && ms_span_starts_with(name, path) && ms_span_ends_with_text(name, ".ms")) {
      return true;
    }
  }
  return false;
}

/* The explanation of an import of a bundled module that does not exist. */
static MsString unknown_module_message(const ImportView *view) {
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(view->program, &text, "unknown standard module %S", view->path);
  MsSpan replacement = {0};
  MsSpan written = {0};
  (void)ms_check_std_path(view->path, &written);
  MsSpanList modules = {0};
  std_module_names(&modules);
  MsSpan chosen = {0};
  MsStrBuild elsewhere = ms_strbuild_new();
  if (renamed_module(view->path, &replacement)) {
    ms_check_appendf(view->program, &text, "; it was renamed: import '%S'", replacement);
  } else if (std_has_module_with_extension(&modules, written)) {
    ms_check_appendf(view->program, &text, "; did you mean '%S.ms'? Import paths end in .ms", view->path);
  } else {
    const bool suggested = suggest_module(view, &modules, &chosen);
    const MsName name = ms_names_intern(view->program->names, view->name);
    const bool suggestion_exports = suggested && std_exports(view->program, chosen, name);
    if (!suggestion_exports && exported_elsewhere(view->program, view->name, &elsewhere)) {
      ms_check_appendf(view->program, &text, "; %S is exported by another standard module, so write: ", view->name);
      append_statement(&text, view->name, ms_strbuild_span(&elsewhere));
    } else if (suggested) {
      ms_check_appendf(view->program, &text, "; did you mean '@std/%S'?", chosen);
    }
  }
  ms_strbuild_free(&elsewhere);
  ms_span_list_free(&modules);
  return ms_strbuild_finish(&text);
}

/* The exported names of `target`; sets *private_name when `name` is declared there without `export`. */
static void module_exports(const MsCheckProgram *program, uint32_t target, MsName name, MsSpanList *exports,
                           bool *private_name) {
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    const MsSymbol *symbol = &program->symbols.ptr[id];
    if (symbol->module != target || symbol->decl == NULL) {
      continue;
    }
    if (symbol->exported) {
      ms_span_list_push(exports, ms_names_span(program->names, symbol->name));
    } else if (symbol->name == name) {
      *private_name = true;
    }
  }
}

/* The explanation of a name that module `target` does not export. */
static MsString export_message(const ImportView *view, uint32_t target) {
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(view->program, &text, "module does not export %S", view->name);
  MsSpanList exports = {0};
  bool private_name = false;
  module_exports(view->program, target, view->import->name, &exports, &private_name);
  MsSpan written = {0};
  private_name = private_name && !ms_check_std_path(view->path, &written); /* a standard module's private names are not seen */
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
  const bool prelude_module = ms_span_is_text(file, "@std/core.ms") || ms_span_is_text(file, "@std/collections/collections.ms");
  return prelude_module && ms_is_prelude_type(name);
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

static void report_redundant(const ImportView *view, uint32_t index, MsSpan source) {
  MsCheckProgram *program = view->program;
  ms_check_reportf(program, view->module, view->import->name_pos, MS_CHECK_RESOLUTION,
                   "redundant prelude import %S; remove %S from this import and use its prelude declaration directly",
                   view->name, view->name);
  ms_check_attach_end(program, name_end(view->import, view->name));
  MsImportFix fix = {0};
  if (ms_import_fix(&program->arena, program->modules.ptr[view->module].tree, index, source, &fix)) {
    ms_check_attach_fix(program, fix.pos, fix.end, fix.text);
  }
}

bool ms_check_imported_from_missing(const MsCheckProgram *program, uint32_t module, MsName name) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  for (uint32_t index = 0; info->targets != NULL && index < info->tree->nimports; index++) {
    const int32_t target = info->targets[index];
    if (info->tree->imports[index].local == name && target >= 0 && program->modules.ptr[target].missing) return true;
  }
  return false;
}

static MsSpan text_from(MsSpan source, uint32_t offset) {
  return offset <= source.len ? ms_span_of(source.ptr + offset, source.len - offset) : (MsSpan){0};
}

/* The text up to the end of its first line. */
static MsSpan line_of(MsSpan text) {
  size_t end = 0;
  while (end < text.len && text.ptr[end] != '\n') {
    end++;
  }
  return ms_span_of(text.ptr, end);
}

static void report_unresolved(const ImportView *view, uint32_t index, MsSpan source) {
  uint32_t target = 0;
  MsString message = {0};
  MsSpan written = {0};
  const bool standard = ms_check_std_path(view->path, &written);
  if (import_target(view->program, view->module, index, false, &target)) {
    if (view->program->modules.ptr[target].missing) return; /* the import of a missing file is reported once, where it is written */
    message = export_message(view, target);
  } else if (standard) {
    message = unknown_module_message(view);
  } else {
    return;
  }
  ms_check_report(view->program, view->module, view->import->name_pos, MS_CHECK_RESOLUTION, message);
  ms_check_attach_end(view->program, name_end(view->import, view->name));
  MsSpan replacement = {0};
  if (renamed_module(view->path, &replacement)) {
    const MsSpan quoted_path = view->path;
    size_t at = 0;
    const MsSpan from = text_from(source, view->import->clause.offset);
    MsStrBuild old = ms_strbuild_new();
    ms_strbuild_append_byte(&old, '"');
    ms_strbuild_append(&old, quoted_path);
    ms_strbuild_append_byte(&old, '"');
    if (ms_span_find(line_of(from), ms_strbuild_span(&old), &at)) {
      MsPos start = view->import->clause;
      start.offset += (uint32_t)at;
      start.column += (uint32_t)at;
      MsPos end = start;
      end.offset += (uint32_t)old.bytes.len;
      end.column += (uint32_t)old.bytes.len;
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_printf(&text, "\"%.*s\"", (int)replacement.len, (const char *)replacement.ptr);
      ms_check_attach_fix(view->program, start, end, ms_strbuild_finish(&text));
    }
    ms_strbuild_free(&old);
  }
}

void ms_check_report_imports(MsCheckProgram *program, uint32_t module, MsSpan source) {
  const MsModule *tree = program->modules.ptr[module].tree;
  for (uint32_t index = 0; index < tree->nimports; index++) {
    const MsImport *import = &tree->imports[index];
    const ImportView view = {.program = program, .module = module, .import = import,
                             .name = ms_names_span(program->names, import->name), .path = import->path};
    const MsSymbolId *found = ms_scope_get(&program->modules.ptr[module].imports, import->local);
    if (found == NULL) {
      continue;
    }
    if (*found == 0) {
      report_unresolved(&view, index, source);
    } else if (import->local == import->name && ms_check_is_prelude_symbol(program, &program->symbols.ptr[*found])) {
      report_redundant(&view, index, source);
    }
  }
}
