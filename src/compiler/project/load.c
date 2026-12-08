/* compiler/project/load.c: a module and the local modules it imports, parsed into one graph. A failure stops the load:
 * the graph then has no modules and one diagnostic. */
#include <errno.h>

#include "base/alloc.h"
#include "base/dir.h"
#include "base/fatal.h"
#include "base/file.h"
#include "base/hash.h"
#include "base/path.h"
#include "base/utf8.h"
#include "base/message.h"
#include "compiler/project/manifest.h"
#include "compiler/project/package.h"
#include "compiler/project/project_internal.h"
#include "compiler/syntax/parse.h"

MS_LIST_DEFINE(ModuleList, module_list, MsGraphModule)
MS_LIST_DEFINE(GraphDiagList, graph_diag_list, MsGraphDiag)

typedef struct LoadedSlot {
  MsSpan key;
  size_t index;
} LoadedSlot;

typedef struct LoadedMap {
  LoadedSlot *slots;
  size_t cap;
  size_t len;
} LoadedMap;

typedef struct ResolveSlot {
  MsSpan dir;
  MsSpan spec;
  MsSpan target;
} ResolveSlot;

typedef struct ResolveCache {
  ResolveSlot *slots;
  size_t cap;
  size_t len;
} ResolveCache;

typedef enum FailureKind {
  FAIL_DIAGNOSTIC, /* a finished diagnostic */
  FAIL_ERROR,      /* a failed system call or rule: it takes the position of the edge that met it */
  FAIL_CYCLE,      /* the same, worded as a cycle */
} FailureKind;

typedef struct Failure {
  FailureKind kind;
  MsGraphDiag diag; /* FAIL_DIAGNOSTIC */
  MsSpan text;      /* FAIL_ERROR: the message; FAIL_CYCLE: the cycle text */
} Failure;

typedef struct Loader {
  MsArena *arena;
  MsNames *names;
  const MsOverlay *overlay;
  const MsManifest *manifest; /* NULL for a file with no ms.toml above it */
  MsSpan root;
  ModuleList modules;
  MsSpanList active;  /* canonical paths being loaded, for cycle text */
  MsSpanList loaded;  /* canonical path of modules[i] */
  LoadedMap loaded_map;
  ResolveCache resolve_cache;
  GraphDiagList diagnostics;
  bool recover;      /* MsLoadOptions.recover */
  bool imports_only; /* MsLoadOptions.imports_only */
  MsSpan entry_std_name;  /* MsLoadOptions.entry_std_name */
  MsSpan entry_canonical; /* the entry file's canonical path, once resolved */
} Loader;

static MsPos start_position(void) {
  return (MsPos){.offset = 0, .line = 1, .column = 1};
}

static MsGraphDiag resolution(MsSpan file, MsPos pos, MsSpan message) {
  return (MsGraphDiag){.file = file, .phase = MS_GRAPH_RESOLUTION, .diag = {.pos = pos, .message = message}};
}

static Failure failure_text(FailureKind kind, MsSpan text) {
  return (Failure){.kind = kind, .text = text};
}

static MsGraphDiag failure_diag(const Failure *failure, MsSpan file, MsPos pos) {
  return failure->kind == FAIL_DIAGNOSTIC ? failure->diag : resolution(file, pos, failure->text);
}

/* The name diagnostics and metadata use for a canonical file: its path from the project root, or `@package/path` for a
 * fetched package. */
static MsSpan logical_name(Loader *loader, MsSpan canonical) {
  const MsPackage *package = ms_manifest_package_of(loader->manifest, canonical);
  MsStrBuild relative = ms_strbuild_new();
  if (!ms_path_relative(&relative, package == NULL ? loader->root : package->root, canonical)) {
    ms_strbuild_free(&relative);
    return canonical;
  }
  if (package == NULL) {
    return ms_message_take_builder(loader->arena, &relative);
  }
  MsStrBuild named = ms_strbuild_new();
  ms_strbuild_append(&named, package->key);
  ms_strbuild_append_byte(&named, '/');
  ms_strbuild_append(&named, ms_strbuild_span(&relative));
  ms_strbuild_free(&relative);
  return ms_message_take_builder(loader->arena, &named);
}

/* The bundled module a file is the checkout copy of: `<repo>/src/stdlib/<name>` (`core/<name>` for the prelude) in a Manuscript checkout, which the
 * `src/layers.txt` beside `src/stdlib` identifies. An editor opens these files; the checker must treat each as the
 * bundled module itself, because a second copy declares every type again and the two never compare equal. */
static MsSpan checkout_std_name(MsSpan canonical) {
  static const char DIRECTORY[] = "src/stdlib/";
  MsStdSource source = {0};
  for (size_t at = 0; at + sizeof DIRECTORY - 1 < canonical.len; at++) {
    const bool boundary = at == 0 || ms_path_is_separator(canonical.ptr[at - 1]);
    const MsSpan rest = ms_span_of(canonical.ptr + at, canonical.len - at);
    if (!boundary || !ms_span_starts_with_text(rest, DIRECTORY)) {
      continue;
    }
    MsSpan name = ms_span_of(rest.ptr + sizeof DIRECTORY - 1, rest.len - (sizeof DIRECTORY - 1));
    if (ms_span_starts_with_text(name, "core/")) {
      name = ms_span_of(name.ptr + 5, name.len - 5); /* the implicit prelude is bundled under flat names */
    }
    if (!ms_std_source_find(name, &source)) {
      continue;
    }
    MsStrBuild marker = ms_strbuild_new();
    ms_strbuild_append(&marker, ms_span_of(canonical.ptr, at));
    ms_strbuild_append_text(&marker, "src/layers.txt");
    const bool checkout = ms_path_kind(ms_strbuild_span(&marker)) == MS_PATH_FILE;
    ms_strbuild_free(&marker);
    return checkout ? name : (MsSpan){0};
  }
  return (MsSpan){0};
}

static Failure cycle_failure(Loader *loader, size_t first, MsSpan canonical) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "cyclic module dependency ");
  for (size_t i = first; i < loader->active.len; i++) {
    ms_strbuild_append(&text, logical_name(loader, loader->active.ptr[i]));
    ms_strbuild_append_text(&text, " -> ");
  }
  ms_strbuild_append(&text, logical_name(loader, canonical));
  ms_strbuild_append_text(&text, "; modules cannot import each other in a loop, so move the shared "
                                 "declarations into a third module that both import");
  return failure_text(FAIL_CYCLE, ms_message_take_builder(loader->arena, &text));
}

static bool find_span(const MsSpanList *list, MsSpan item, size_t *at) {
  for (size_t i = 0; i < list->len; i++) {
    if (ms_span_equal(list->ptr[i], item)) {
      *at = i;
      return true;
    }
  }
  return false;
}

static bool loaded_map_get(const LoadedMap *map, MsSpan key, size_t *out) {
  if (map->cap == 0 || key.len == 0) return false;
  size_t slot = (size_t)ms_hash_span(key) & (map->cap - 1);
  while (map->slots[slot].key.len != 0) {
    if (ms_span_equal(map->slots[slot].key, key)) {
      *out = map->slots[slot].index;
      return true;
    }
    slot = (slot + 1) & (map->cap - 1);
  }
  return false;
}

static void loaded_map_put(LoadedMap *map, MsSpan key, size_t index) {
  if (key.len == 0) return;
  if (map->len * 2 >= map->cap) {
    const size_t ncap = map->cap == 0 ? 64 : map->cap * 2;
    LoadedSlot *nslots = ms_alloc_zeroed(ncap * sizeof *nslots);
    for (size_t i = 0; i < map->cap; i++) {
      if (map->slots[i].key.len == 0) continue;
      size_t s = (size_t)ms_hash_span(map->slots[i].key) & (ncap - 1);
      while (nslots[s].key.len != 0) s = (s + 1) & (ncap - 1);
      nslots[s] = map->slots[i];
    }
    ms_free(map->slots);
    map->slots = nslots;
    map->cap = ncap;
  }
  size_t slot = (size_t)ms_hash_span(key) & (map->cap - 1);
  while (map->slots[slot].key.len != 0) {
    if (ms_span_equal(map->slots[slot].key, key)) {
      map->slots[slot].index = index;
      return;
    }
    slot = (slot + 1) & (map->cap - 1);
  }
  map->slots[slot] = (LoadedSlot){.key = key, .index = index};
  map->len++;
}

static uint64_t hash_dir_spec(MsSpan dir, MsSpan spec) {
  return ms_hash_span(dir) * UINT64_C(0x9e3779b97f4a7c15) ^ ms_hash_span(spec);
}

static bool resolve_cache_get(const ResolveCache *cache, MsSpan dir, MsSpan spec, MsSpan *out) {
  if (cache->cap == 0 || spec.len == 0) return false;
  size_t slot = (size_t)hash_dir_spec(dir, spec) & (cache->cap - 1);
  while (cache->slots[slot].spec.len != 0) {
    if (ms_span_equal(cache->slots[slot].spec, spec) && ms_span_equal(cache->slots[slot].dir, dir)) {
      *out = cache->slots[slot].target;
      return true;
    }
    slot = (slot + 1) & (cache->cap - 1);
  }
  return false;
}

static void resolve_cache_put(ResolveCache *cache, MsSpan dir, MsSpan spec, MsSpan target) {
  if (spec.len == 0) return;
  if (cache->len * 2 >= cache->cap) {
    const size_t ncap = cache->cap == 0 ? 128 : cache->cap * 2;
    ResolveSlot *nslots = ms_alloc_zeroed(ncap * sizeof *nslots);
    for (size_t i = 0; i < cache->cap; i++) {
      if (cache->slots[i].spec.len == 0) continue;
      size_t s = (size_t)hash_dir_spec(cache->slots[i].dir, cache->slots[i].spec) & (ncap - 1);
      while (nslots[s].spec.len != 0) s = (s + 1) & (ncap - 1);
      nslots[s] = cache->slots[i];
    }
    ms_free(cache->slots);
    cache->slots = nslots;
    cache->cap = ncap;
  }
  size_t slot = (size_t)hash_dir_spec(dir, spec) & (cache->cap - 1);
  while (cache->slots[slot].spec.len != 0) {
    if (ms_span_equal(cache->slots[slot].spec, spec) && ms_span_equal(cache->slots[slot].dir, dir)) {
      cache->slots[slot].target = target;
      return;
    }
    slot = (slot + 1) & (cache->cap - 1);
  }
  cache->slots[slot] = (ResolveSlot){.dir = dir, .spec = spec, .target = target};
  cache->len++;
}

static bool overlay_text(const MsOverlay *overlay, MsSpan path, MsSpan *text) {
  for (size_t i = 0; overlay != NULL && i < overlay->count; i++) {
    if (ms_span_equal(overlay->files[i].path, path)) {
      *text = overlay->files[i].text;
      return true;
    }
  }
  return false;
}

/* A package file is checked against the locked index as it is read. */
static bool verify_package_file(Loader *loader, MsSpan canonical, MsSpan text, Failure *failure) {
  const MsPackage *package = ms_manifest_package_of(loader->manifest, canonical);
  if (package == NULL) {
    return true;
  }
  MsStrBuild relative = ms_strbuild_new();
  MsProjectError error = {0};
  const bool ok = ms_path_relative(&relative, package->root, canonical) &&
                  ms_package_verify_file(loader->arena, package, ms_strbuild_span(&relative), text, &error);
  ms_strbuild_free(&relative);
  if (!ok) {
    *failure = failure_text(FAIL_ERROR, ms_project_error_text(loader->arena, &error));
  }
  return ok;
}

static bool read_source(Loader *loader, MsSpan canonical, MsSpan *text, Failure *failure) {
  if (overlay_text(loader->overlay, canonical, text)) {
    return true;
  }
  MsSpan name = {0};
  MsSpan directory = {0};
  if (ms_project_embed_of(loader->arena, loader->manifest, canonical, &name, &directory)) {
    MsProjectError error = {0};
    if (ms_project_embed_generate(loader->arena, name, directory, text, &error)) {
      return true;
    }
    *failure = failure_text(FAIL_ERROR, ms_project_error_text(loader->arena, &error));
    return false;
  }
  MsBytes bytes = {0};
  if (!ms_file_read(canonical, &bytes)) {
    MsProjectError error = {0};
    ms_project_error_path(&error, "open", canonical, errno);
    *failure = failure_text(FAIL_ERROR, ms_project_error_text(loader->arena, &error));
    return false;
  }
  *text = ms_arena_copy(loader->arena, ms_bytes_span(&bytes));
  ms_bytes_free(&bytes);
  return verify_package_file(loader, canonical, *text, failure);
}

static Failure parse_failure(MsSpan file, const MsDiag *diag) {
  Failure failure = {.kind = FAIL_DIAGNOSTIC};
  failure.diag = (MsGraphDiag){.file = file, .phase = MS_GRAPH_PARSE, .diag = *diag};
  return failure;
}

/* Reports every independent syntax error in the file, not only the first, so one run shows all that need fixing.
 * One unclosed delimiter is one mistake: the strict parse reports it at the end of the file and recovery at the
 * next declaration, naming the same opener. */
static void add_secondary(Loader *loader, MsSpan file, MsSpan text, const MsDiag *first) {
  MsModule kept;
  MsDiag *issues = NULL;
  size_t count = 0;
  (void)ms_parse_partial(loader->arena, loader->names, text, &kept, &issues, &count);
  for (size_t i = 0; i < count; i++) {
    const MsDiag *issue = &issues[i];
    const bool same_place = issue->pos.offset == first->pos.offset && issue->pos.line == first->pos.line &&
                            issue->pos.column == first->pos.column;
    const bool same_opener = issue->opener_line != 0 && issue->opener_line == first->opener_line;
    if (!same_place && issue->pos.line > 0 && !same_opener) {
      graph_diag_list_push(&loader->diagnostics,
                           (MsGraphDiag){.file = file, .phase = MS_GRAPH_PARSE, .diag = *issue});
    }
  }
}

static bool parse_source(Loader *loader, MsSpan file, MsSpan text, MsModule *module, Failure *failure) {
  MsDiag diag = {.pos = start_position()};
  if (!ms_lex_source_ok(text, 0, 0, &diag)) { /* the whole file is unreadable: no recovery to report past it */
    *failure = parse_failure(file, &diag);
    return false;
  }
  if (!ms_parse(loader->arena, loader->names, text, module, &diag)) {
    if (loader->recover) {
      /* Keep what parses; the file's problems are the graph's diagnostics. */
      MsDiag *issues = NULL;
      size_t count = 0;
      (void)ms_parse_partial(loader->arena, loader->names, text, module, &issues, &count);
      /* One unclosed delimiter is one mistake, reported where the strict parse (`ms check`) reports it: the end of the
       * file, not the next declaration where recovery noticed it. */
      bool covered = false;
      for (size_t i = 0; i < count; i++) {
        const bool opener = diag.opener_line != 0 && issues[i].opener_line == diag.opener_line;
        covered |= issues[i].pos.line > 0 && (opener || issues[i].pos.offset == diag.pos.offset);
        if (issues[i].pos.line > 0) {
          graph_diag_list_push(&loader->diagnostics,
                               (MsGraphDiag){.file = file, .phase = MS_GRAPH_PARSE, .diag = opener ? diag : issues[i]});
        }
      }
      if (!covered) {
        graph_diag_list_push(&loader->diagnostics, (MsGraphDiag){.file = file, .phase = MS_GRAPH_PARSE, .diag = diag});
      }
      return true;
    }
    add_secondary(loader, file, text, &diag);
    *failure = parse_failure(file, &diag);
    return false;
  }
  return true;
}

static bool visit(Loader *loader, MsSpan canonical, int32_t *index, Failure *failure);

/* A module with no text standing in for a file an import names that does not exist. */
static bool load_missing(Loader *loader, MsSpan importer, const MsImport *item, int32_t *index) {
  MsStrBuild joined = ms_strbuild_new();
  ms_path_join(ms_path_parent(importer), item->path, &joined);
  MsStrBuild cleaned = ms_strbuild_new();
  ms_path_clean(&cleaned, ms_strbuild_span(&joined));
  ms_strbuild_free(&joined);
  const MsSpan canonical = ms_message_take_builder(loader->arena, &cleaned);
  size_t at = 0;
  if (loaded_map_get(&loader->loaded_map, canonical, &at)) {
    *index = (int32_t)at;
    return true;
  }
  int32_t *targets = ms_arena_alloc_array(loader->arena, sizeof(int32_t), _Alignof(int32_t), 1);
  *index = (int32_t)loader->modules.len;
  module_list_push(&loader->modules, (MsGraphModule){.name = logical_name(loader, canonical),
                                                     .path = canonical,
                                                     .source = (MsSpan){0},
                                                     .missing = true,
                                                     .syntax = (MsModule){0},
                                                     .targets = targets});
  loaded_map_put(&loader->loaded_map, canonical, loader->loaded.len);
  ms_span_list_push(&loader->loaded, canonical);
  return true;
}

/* Resolves and loads the module a local import names. */
static bool import_module(Loader *loader, MsSpan importer, MsSpan file, const MsImport *item, int32_t *index,
                          Failure *failure) {
  MsProjectError error = {0};
  MsSpan target = {0};
  const MsSpan importer_dir = ms_path_parent(importer);
  if (!resolve_cache_get(&loader->resolve_cache, importer_dir, item->path, &target)) {
    if (!ms_project_resolve_in(loader->arena, loader->manifest, loader->root, loader->overlay, importer,
                               item->path, &target, &error)) {
      const MsSpan message = ms_project_explain(loader->arena, &error, item->path);
      if (loader->recover && error.kind == MS_PERR_PATH && error.os_error == ENOENT) {
        /* An editor keeps checking: the missing file is a module with nothing in it, and the diagnostic says so. */
        graph_diag_list_push(&loader->diagnostics, resolution(file, item->pos, ms_project_explain_absolute(loader->arena, &error, item->path)));
        return load_missing(loader, importer, item, index);
      }
      failure->kind = FAIL_DIAGNOSTIC;
      failure->diag = resolution(file, item->pos, message);
      return false;
    }
    resolve_cache_put(&loader->resolve_cache, ms_arena_copy(loader->arena, importer_dir), item->path, target);
  }
  if (visit(loader, target, index, failure)) {
    return true;
  }
  if (failure->kind != FAIL_DIAGNOSTIC) {
    failure->diag = resolution(file, item->pos, failure->text);
    failure->kind = FAIL_DIAGNOSTIC;
  }
  return false;
}

static bool load_imports(Loader *loader, MsSpan canonical, MsSpan file, const MsModule *module,
                         int32_t *targets, Failure *failure) {
  for (uint32_t i = 0; i < module->nimports; i++) {
    const MsImport *item = &module->imports[i];
    targets[i] = MS_NO_MODULE;
    if (ms_span_starts_with_text(item->path, "@std/")) {
      continue;
    }
    if (!import_module(loader, canonical, file, item, &targets[i], failure)) {
      return false;
    }
  }
  return true;
}

static bool load(Loader *loader, MsSpan canonical, MsSpan file, int32_t *index, Failure *failure) {
  MsSpan text = {0};
  MsModule module = {0};
  if (!read_source(loader, canonical, &text, failure)) {
    return false;
  }
  bool deferred = false;
  if (loader->imports_only && !loader->recover && ms_parse_imports_only(loader->arena, loader->names, text, &module)) {
    deferred = true;
  } else if (!parse_source(loader, file, text, &module, failure)) {
    return false;
  }
  int32_t *targets = ms_arena_alloc_array(loader->arena, sizeof(int32_t), _Alignof(int32_t),
                                          module.nimports == 0 ? 1 : module.nimports);
  if (!load_imports(loader, canonical, file, &module, targets, failure)) {
    return false;
  }
  *index = (int32_t)loader->modules.len;
  module_list_push(&loader->modules, (MsGraphModule){.name = file,
                                                     .path = canonical,
                                                     .source = text,
                                                     .std_name = loader->entry_std_name.len != 0 && ms_span_equal(canonical, loader->entry_canonical)
                                                                    ? loader->entry_std_name
                                                                    : checkout_std_name(canonical),
                                                     .syntax = module,
                                                     .targets = targets,
                                                     .deferred_parse = deferred});
  loaded_map_put(&loader->loaded_map, canonical, loader->loaded.len);
  ms_span_list_push(&loader->loaded, canonical);
  return true;
}

/* Loads `canonical` unless it is already loaded; a path still being loaded is a cycle. */
static bool visit(Loader *loader, MsSpan canonical, int32_t *index, Failure *failure) {
  size_t at = 0;
  if (find_span(&loader->active, canonical, &at)) {
    *failure = cycle_failure(loader, at, canonical);
    return false;
  }
  if (loaded_map_get(&loader->loaded_map, canonical, &at)) {
    *index = (int32_t)at;
    return true;
  }
  const MsSpan file = logical_name(loader, canonical);
  ms_span_list_push(&loader->active, canonical);
  const bool ok = load(loader, canonical, file, index, failure);
  loader->active.len--;
  return ok;
}

static void finish(Loader *loader, MsGraph *out) {
  out->diagnostic_count = loader->diagnostics.len;
  out->diagnostics = ms_arena_alloc_array(loader->arena, sizeof(MsGraphDiag), _Alignof(MsGraphDiag),
                                          loader->diagnostics.len == 0 ? 1 : loader->diagnostics.len);
  for (size_t i = 0; i < loader->diagnostics.len; i++) {
    out->diagnostics[i] = loader->diagnostics.ptr[i];
  }
  out->count = loader->modules.len;
  out->modules = ms_arena_alloc_array(loader->arena, sizeof(MsGraphModule), _Alignof(MsGraphModule),
                                      loader->modules.len == 0 ? 1 : loader->modules.len);
  bool any_deferred = false;
  for (size_t i = 0; i < loader->modules.len; i++) {
    out->modules[i] = loader->modules.ptr[i];
    any_deferred = any_deferred || out->modules[i].deferred_parse;
  }
  out->deferred_parse = any_deferred;
}

/* A strict load that failed: the diagnostics found on the way, then the failure. */
static void fail_load(Loader *loader, MsGraph *out, MsGraphDiag diag) {
  const size_t found = loader->diagnostics.len;
  out->count = 0;
  out->diagnostic_count = found + 1;
  out->diagnostics = ms_arena_alloc_array(loader->arena, sizeof(MsGraphDiag), _Alignof(MsGraphDiag), found + 1);
  for (size_t i = 0; i < found; i++) {
    out->diagnostics[i] = loader->diagnostics.ptr[i];
  }
  out->diagnostics[found] = diag;
}

static void fail_graph(MsArena *arena, MsGraph *out, MsGraphDiag diag) {
  out->count = 0;
  out->diagnostic_count = 1;
  out->diagnostics = ms_arena_alloc_array(arena, sizeof(MsGraphDiag), _Alignof(MsGraphDiag), 1);
  out->diagnostics[0] = diag;
}

static void fail_error(MsArena *arena, MsSpan filename, const MsProjectError *error, MsGraph *out) {
  if (error->kind == MS_PERR_MANIFEST) {
    fail_graph(arena, out, resolution(error->file, error->position, error->message));
    return;
  }
  fail_graph(arena, out, resolution(filename, start_position(), ms_project_explain(arena, error, (MsSpan){0})));
}

static bool canonical_root(MsArena *arena, MsSpan absolute, MsSpan *root, MsProjectError *error) {
  MsString real = ms_string_empty();
  const MsSpan directory = ms_path_parent(absolute);
  if (!ms_file_real_path(directory.len == 0 ? ms_span_of_text("/") : directory, &real)) {
    ms_project_error_path(error, "lstat", ms_arena_copy(arena, directory), errno);
    return false;
  }
  *root = ms_arena_copy(arena, ms_string_span(&real));
  ms_string_release(&real);
  return true;
}

/* The nearest ms.toml in `directory` or above it, as an absolute path. */
static bool enclosing_manifest(MsArena *arena, MsSpan directory, MsSpan *manifest) {
  for (MsSpan current = directory;;) {
    MsStrBuild candidate = ms_strbuild_new();
    ms_path_append_joined(&candidate, current, ms_span_of_text("ms.toml"));
    if (ms_file_is_regular(ms_strbuild_span(&candidate))) {
      *manifest = ms_message_take_builder(arena, &candidate);
      return true;
    }
    ms_strbuild_free(&candidate);
    const MsSpan parent = ms_path_parent(current);
    if (parent.len == 0 || parent.len == current.len) {
      return false;
    }
    current = parent;
  }
}

/* Reads the manifest that governs `absolute`: the file itself when it is an ms.toml, else the nearest one
 * above it. `found` says whether there was one. */
static bool read_governing_manifest(MsArena *arena, MsSpan absolute, MsSpan root, MsManifest *manifest,
                                    bool *found, MsProjectError *error) {
  MsSpan path = absolute;
  *found = true;
  if (!ms_span_is_text(ms_path_file_name(absolute), "ms.toml") && !enclosing_manifest(arena, root, &path)) {
    *found = false;
    return true;
  }
  return ms_manifest_read(arena, path, manifest, error) && ms_package_attach(arena, manifest, error);
}

static void describe_manifest(MsArena *arena, const MsManifest *manifest, MsGraph *out) {
  out->project_root = manifest->root;
  out->configuration = manifest->configuration;
  out->library = manifest->entry.len == 0;
  out->manifest_file = manifest->file;
  out->manifest_position = manifest->location;
  if (manifest->link_files.len > 0) {
    MsSpan *files = MS_ARENA_NEW_ARRAY(arena, MsSpan, manifest->link_files.len);
    for (size_t i = 0; i < manifest->link_files.len; i++) {
      files[i] = manifest->link_files.ptr[i].path;
    }
    out->link_files = files;
    out->link_count = manifest->link_files.len;
  }
}

/* The packages the graph reaches, with the effects each declares. */
static void describe_packages(MsArena *arena, const MsManifest *manifest, MsGraph *out) {
  out->package_count = manifest->npackages;
  out->packages = ms_arena_alloc_array(arena, sizeof(MsGraphPackage), _Alignof(MsGraphPackage),
                                       manifest->npackages == 0 ? 1 : manifest->npackages);
  for (size_t i = 0; i < manifest->npackages; i++) {
    const MsPackage *package = &manifest->packages[i];
    MsStrBuild prefix = ms_strbuild_new();
    ms_strbuild_append(&prefix, package->key);
    ms_strbuild_append_byte(&prefix, '/');
    out->packages[i] = (MsGraphPackage){.prefix = ms_message_take_builder(arena, &prefix), .spec = package->spec,
                                        .effects = package->manifest->effects,
                                        .effect_count = package->manifest->neffects, .member = package->member};
  }
}

/* Loads one discovered file; a failure is a diagnostic and the load goes on. */
static void add_discovered(Loader *loader, MsSpan file) {
  MsProjectError error = {0};
  MsSpan canonical = {0};
  int32_t index = MS_NO_MODULE;
  Failure failure = {0};
  if (ms_project_source_path(loader->arena, loader->root, file, loader->overlay, &canonical, &error)) {
    if (visit(loader, canonical, &index, &failure)) {
      return;
    }
  } else {
    failure = failure_text(FAIL_ERROR, ms_project_error_text(loader->arena, &error));
  }
  graph_diag_list_push(&loader->diagnostics, failure_diag(&failure, file, start_position()));
}

/* The absolute spelling of `file` with its directory resolved, or false with `error` set. */
static bool real_file(MsArena *arena, MsSpan file, MsSpan *real, MsProjectError *error) {
  MsSpan absolute = {0};
  MsSpan directory = {0};
  if (!ms_project_absolute_path(arena, file, &absolute, error) || !canonical_root(arena, absolute, &directory, error)) {
    return false;
  }
  MsStrBuild joined = ms_strbuild_new();
  ms_path_append_joined(&joined, directory, ms_path_file_name(absolute));
  *real = ms_message_take_builder(arena, &joined);
  return true;
}

/* Collects the extra files and widens the loader's root to hold them all. A standalone file's root is its directory, so
 * files in other directories need their common ancestor. */
static bool widen_for_extras(Loader *loader, MsSpan filename, const MsLoadOptions *options, bool is_manifest,
                             MsSpanList *files, MsGraph *out) {
  if (options == NULL || options->extra_count == 0 || is_manifest) {
    return true;
  }
  MsProjectError error = {0};
  for (size_t i = 0; i < options->extra_count; i++) {
    MsSpan real = {0};
    if (!real_file(loader->arena, options->extra_files[i], &real, &error)) {
      ms_span_list_free(files);
      fail_error(loader->arena, filename, &error, out);
      return false;
    }
    ms_span_list_push(files, real);
    MsStrBuild relative = ms_strbuild_new();
    while (!(ms_path_relative(&relative, loader->root, ms_path_parent(real)) &&
             !ms_path_escapes(ms_strbuild_span(&relative)))) {
      const MsSpan parent = ms_path_parent(loader->root);
      if (parent.len == 0 || parent.len == loader->root.len) {
        break;
      }
      loader->root = parent;
      ms_strbuild_free(&relative);
      relative = ms_strbuild_new();
    }
    ms_strbuild_free(&relative);
  }
  out->source_root = loader->root;
  return true;
}

static void load_discovered(Loader *loader, const MsManifest *manifest, bool include_source) {
  MsSpanList files = {0};
  MsProjectError error = {0};
  if (!ms_project_discover(loader->arena, manifest->root, manifest->source, include_source, &files, &error)) {
    const MsSpan message = error.kind == MS_PERR_PATH ? ms_project_explain(loader->arena, &error, (MsSpan){0})
                                                      : ms_project_error_text(loader->arena, &error);
    graph_diag_list_push(&loader->diagnostics, resolution(manifest->file, start_position(), message));
  }
  for (size_t i = 0; i < files.len; i++) {
    add_discovered(loader, files.ptr[i]);
  }
  ms_span_list_free(&files);
}

static void load_graph(Loader *loader, MsSpan filename, MsSpan target, bool is_manifest, const MsLoadOptions *options,
                       MsGraph *out) {
  MsProjectError error = {0};
  MsSpan entry = {0};
  int32_t index = MS_NO_MODULE;
  Failure failure = {0};
  MsSpanList extras = {0};
  if (!widen_for_extras(loader, filename, options, is_manifest, &extras, out)) {
    return;
  }
  if (target.len != 0) {
    if (!ms_project_source_path(loader->arena, loader->root, target, loader->overlay, &entry, &error)) {
      ms_span_list_free(&extras);
      fail_error(loader->arena, filename, &error, out);
      return;
    }
    loader->entry_canonical = entry;
    if (!visit(loader, entry, &index, &failure)) {
      ms_span_list_free(&extras);
      fail_load(loader, out, failure_diag(&failure, filename, start_position()));
      return;
    }
  }
  for (size_t i = 0; i < extras.len; i++) {
    add_discovered(loader, extras.ptr[i]);
  }
  ms_span_list_free(&extras);
  const bool tests = options != NULL && options->tests;
  const bool sources = options != NULL && options->project_sources;
  if (is_manifest && (target.len == 0 || tests || sources)) {
    load_discovered(loader, loader->manifest, target.len == 0 || sources);
  }
  finish(loader, out);
  out->entry = index == MS_NO_MODULE ? (MsSpan){0} : out->modules[index].name;
}

void ms_project_load(MsArena *arena, MsNames *names, MsSpan filename, const MsLoadOptions *options,
                     MsGraph *out) {
  *out = (MsGraph){0};
  MsProjectError error = {0};
  MsSpan absolute = {0};
  MsSpan root = {0};
  MsManifest manifest = {0};
  bool governed = false;
  if (!ms_project_absolute_path(arena, filename, &absolute, &error) || !canonical_root(arena, absolute, &root, &error) ||
      !read_governing_manifest(arena, absolute, root, &manifest, &governed, &error)) {
    out->source_root = manifest.root;
    /* an error found after the manifest was read (a dependency missing from ms.lock) belongs to that file, named the
     * way the manifest's own errors are, not by the relative argument the user typed */
    fail_error(arena, error.kind == MS_PERR_MESSAGE && manifest.file.len != 0 ? manifest.file : filename, &error, out);
    ms_manifest_free(&manifest);
    return;
  }
  Loader loader = {.arena = arena,
                   .names = names,
                   .overlay = options == NULL ? NULL : options->overlay,
                   .manifest = governed ? &manifest : NULL,
                   .root = governed ? manifest.root : root,
                   .recover = options != NULL && options->recover,
                   .imports_only = options != NULL && options->imports_only,
                   .entry_std_name = options == NULL ? (MsSpan){0} : options->entry_std_name};
  out->source_root = loader.root;
  const bool is_manifest = ms_span_is_text(ms_path_file_name(absolute), "ms.toml");
  if (is_manifest) {
    describe_manifest(arena, &manifest, out);
  }
  if (governed) {
    describe_packages(arena, &manifest, out);
  }
  load_graph(&loader, filename, is_manifest ? manifest.entry : absolute, is_manifest, options, out);
  module_list_free(&loader.modules);
  graph_diag_list_free(&loader.diagnostics);
  ms_span_list_free(&loader.active);
  ms_span_list_free(&loader.loaded);
  ms_free(loader.loaded_map.slots);
  ms_free(loader.resolve_cache.slots);
  ms_manifest_free(&manifest);
}

void ms_project_finish_parse(MsArena *arena, MsNames *names, MsGraph *graph) {
  if (!graph->deferred_parse) {
    return;
  }
  Loader loader = {.arena = arena, .names = names};
  for (size_t i = 0; i < graph->count; i++) {
    MsGraphModule *m = &graph->modules[i];
    if (!m->deferred_parse) {
      continue;
    }
    MsModule full = {0};
    Failure failure = {0};
    if (!parse_source(&loader, m->name, m->source, &full, &failure)) {
      fail_load(&loader, graph, failure_diag(&failure, m->name, start_position()));
      graph->deferred_parse = false;
      graph_diag_list_free(&loader.diagnostics);
      return;
    }
    if (full.nimports != m->syntax.nimports) {
      ms_fatal(MS_FATAL_INVARIANT, "deferred parse import count mismatch");
    }
    m->syntax = full;
    m->deferred_parse = false;
  }
  graph->deferred_parse = false;
  graph_diag_list_free(&loader.diagnostics);
}
