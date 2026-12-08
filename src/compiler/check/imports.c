/* compiler/check/imports.c: loading the bundled standard modules a program imports, and binding imports.
 *
 * The standard modules a program reaches are parsed once, appended after the graph's modules and declared
 * like any other module. An import of `@std/<path>` names the module `<path>` of the bundled sources; a local
 * import names the graph module the loader resolved. An import binds to the exported symbol of that name; an
 * import that does not resolve binds to symbol 0 so later passes do not report it a second time. */
#include "base/message.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/program.h"
#include "compiler/check/std_cache.h"
#include "compiler/syntax/parse.h"

bool ms_check_std_path(MsSpan path, MsSpan *name) {
  return ms_span_starts_with_text(path, "@std/") && ms_span_slice(path, 5, path.len, name);
}

/* The index of the module with logical path `path`, or false. */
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

/* Parses and adds the bundled module `path` unless it is already loaded; false when there is no such module. */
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
  /* A lazy check leaves the bodies of the bundled functions unparsed until something reaches them (lazy_std.c). */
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

/* Whether a module of the program declares a `test` or `bench` block: the test entry then needs the runner. */
static bool has_tests(const MsCheckProgram *program) {
  for (uint32_t module = 0; module < program->modules.len; module++) {
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      if (tree->decls[index]->kind == MS_D_TEST) {
        return true;
      }
    }
  }
  return false;
}

/* Whether a module of the program declares a `bench` block: the bench runner then needs the bench driver. */
static bool has_bench(const MsCheckProgram *program) {
  for (uint32_t module = 0; module < program->modules.len; module++) {
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      if (tree->decls[index]->kind == MS_D_TEST && tree->decls[index]->u.test.bench) {
        return true;
      }
    }
  }
  return false;
}

/* Whether a module declaring a `test` also declares `make_fixture`: the fixture contract lives in @std/test/test.ms. */
static bool has_fixture(const MsCheckProgram *program) {
  for (uint32_t module = 0; module < program->modules.len; module++) {
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      const MsDecl *decl = tree->decls[index];
      if (decl->kind == MS_D_FN && ms_span_is_text(ms_names_span(program->names, decl->u.fn.name), "make_fixture")) {
        return true;
      }
    }
  }
  return false;
}

void ms_check_load_std(MsCheckProgram *program) {
  for (size_t index = 0; index < MS_COUNT_OF(PRELUDE_MODULES); index++) {
    uint32_t loaded = 0;
    (void)load_std_module(program, (MsSpan){0}, ms_span_of_text(PRELUDE_MODULES[index]), &loaded);
  }
  if (has_tests(program)) {
    uint32_t loaded = 0;
    (void)load_std_module(program, (MsSpan){0}, ms_span_of_text("@std/internal/test_runner.ms"), &loaded);
    if (has_bench(program)) {
      (void)load_std_module(program, (MsSpan){0}, ms_span_of_text("@std/test/bench.ms"), &loaded);
    }
    if (has_fixture(program)) {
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

/* The module an import names, or false when it does not resolve. */
static bool import_target(MsCheckProgram *program, uint32_t module, uint32_t index, uint32_t *target) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  const MsSpan path = info->tree->imports[index].path;
  MsSpan name = {0};
  if (ms_check_std_path(path, &name)) {
    return load_std_module(program, ms_names_span(program->names, info->file), path, target);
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
    if (import_target(program, module, index, &target)) {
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
