/* compiler/project/load.c: a module and the local modules it imports, parsed into one graph. A failure stops the load:
 * the graph then has no modules and one diagnostic. */
#include <errno.h>

#include "base/dir.h"
#include "base/fatal.h"
#include "base/file.h"
#include "base/hash.h"
#include "base/map.h"
#include "base/path.h"
#include "compiler/project/project_internal.h"
#include "compiler/syntax/parse.h"

MS_LIST_DEFINE(ModuleList, module_list, MsGraphModule)
MS_LIST_DEFINE(GraphDiagList, graph_diag_list, MsGraphDiag)

typedef struct ResolveKey {
  MsSpan dir, spec;
} ResolveKey;

static inline uint64_t hash_span_key(const MsSpan *k) { return ms_hash_span(*k); }
static inline bool equal_span_key(const MsSpan *a, const MsSpan *b) { return ms_span_equal(*a, *b); }
static inline uint64_t hash_resolve_key(const ResolveKey *k) {
  return ms_hash_span(k->dir) * UINT64_C(0x9e3779b97f4a7c15) ^ ms_hash_span(k->spec);
}
static inline bool equal_resolve_key(const ResolveKey *a, const ResolveKey *b) {
  return ms_span_equal(a->spec, b->spec) && ms_span_equal(a->dir, b->dir);
}

MS_MAP_DEFINE(LoadedMap, loaded_map, MsSpan, size_t, hash_span_key, equal_span_key)
MS_MAP_DEFINE(ResolveCache, resolve_cache, ResolveKey, MsSpan, hash_resolve_key, equal_resolve_key)

typedef struct Loader {
  MsArena *arena;
  MsNames *names;
  const MsOverlay *overlay;
  const MsManifest *manifest;
  MsSpan root, entry_std_name, entry_canonical;
  ModuleList modules;
  MsSpanList active;
  LoadedMap loaded_map;
  ResolveCache resolve_cache;
  GraphDiagList diagnostics;
  bool recover, imports_only;
} Loader;

static MsPos start_pos(void) {
  return (MsPos){.offset = 0, .line = 1, .column = 1};
}

static MsGraphDiag resolution(MsSpan file, MsPos pos, MsSpan message) {
  return (MsGraphDiag){.file = file, .phase = MS_GRAPH_RESOLUTION, .diag = {.pos = pos, .message = message}};
}

static MsGraphDiag failure_diag(const MsGraphDiag *diag, MsSpan text, bool is_diag, MsSpan file, MsPos pos) {
  return is_diag ? *diag : resolution(file, pos, text);
}

static MsSpan logical_name(Loader *loader, MsSpan canonical) {
  const MsPackage *package = ms_manifest_package_of(loader->manifest, canonical);
  const MsSpan base = package == NULL ? loader->root : package->root;
  const MsSpan rel = ms_project_relative_or(loader->arena, base, canonical, false, true);
  return package == NULL || rel.ptr == canonical.ptr ? rel : ms_message_format(loader->arena, "%S/%S", package->key, rel);
}

static MsSpan checkout_std_name(MsArena *arena, MsSpan canonical) {
  static const char DIR[] = "src/stdlib/";
  MsStdSource source = {0};
  for (size_t at = 0; at + sizeof DIR - 1 < canonical.len; at++) {
    const MsSpan rest = ms_span_of(canonical.ptr + at, canonical.len - at);
    if ((at != 0 && !ms_path_is_separator(canonical.ptr[at - 1])) || !ms_span_starts_with_text(rest, DIR)) {
      continue;
    }
    MsSpan name = ms_span_of(rest.ptr + sizeof DIR - 1, rest.len - (sizeof DIR - 1));
    if (ms_span_starts_with_text(name, "core/")) {
      name = ms_span_of(name.ptr + 5, name.len - 5);
    }
    if (ms_std_source_find(name, &source) &&
        ms_path_kind(ms_message_format(arena, "%Ssrc/layers.txt", ms_span_of(canonical.ptr, at))) == MS_PATH_FILE) {
      return name;
    }
  }
  return (MsSpan){0};
}

static bool fail_diag(MsGraphDiag *out_diag, bool *is_diag, MsSpan file, const MsDiag *diag) {
  *out_diag = (MsGraphDiag){.file = file, .phase = MS_GRAPH_PARSE, .diag = *diag};
  *is_diag = true;
  return false;
}

static bool read_source(Loader *loader, MsSpan canonical, MsSpan *text, MsSpan *err_text) {
  if (ms_project_overlay_find(loader->overlay, canonical, text)) {
    return true;
  }
  MsSpan name = {0}, directory = {0};
  MsProjectError error = {0};
  if (ms_project_embed_of(loader->manifest, canonical, &name, &directory)) {
    if (ms_project_embed_generate(loader->arena, name, directory, text, &error)) {
      return true;
    }
    *err_text = ms_project_error_text(loader->arena, &error);
    return false;
  }
  MsBytes bytes = {0};
  if (!ms_file_read(canonical, &bytes)) {
    (void)ms_project_error_path(&error, "open", canonical, errno);
    *err_text = ms_project_error_text(loader->arena, &error);
    return false;
  }
  *text = ms_arena_copy(loader->arena, ms_bytes_span(&bytes));
  ms_bytes_free(&bytes);
  const MsPackage *package = ms_manifest_package_of(loader->manifest, canonical);
  if (package == NULL) {
    return true;
  }
  const MsSpan rel = ms_project_relative_or(loader->arena, package->root, canonical, false, true);
  if (rel.ptr != canonical.ptr && ms_package_verify_file(loader->arena, package, rel, *text, &error)) {
    return true;
  }
  *err_text = ms_project_error_text(loader->arena, &error);
  return false;
}

static bool parse_source(Loader *loader, MsSpan file, MsSpan text, MsModule *module, MsGraphDiag *out_diag, bool *is_diag) {
  MsDiag diag = {.pos = start_pos()};
  if (!ms_lex_source_ok(text, 0, 0, &diag)) {
    return fail_diag(out_diag, is_diag, file, &diag);
  }
  if (ms_parse(loader->arena, loader->names, text, module, &diag)) {
    return true;
  }
  MsModule kept;
  MsDiag *issues = NULL;
  size_t count = 0;
  (void)ms_parse_partial(loader->arena, loader->names, text, loader->recover ? module : &kept, &issues, &count);
  bool covered = false;
  for (size_t i = 0; i < count; i++) {
    const MsDiag *issue = &issues[i];
    if (issue->pos.line == 0) {
      continue;
    }
    const bool same_place = issue->pos.offset == diag.pos.offset && issue->pos.line == diag.pos.line &&
                            issue->pos.column == diag.pos.column;
    const bool same_opener = diag.opener_line != 0 && issue->opener_line == diag.opener_line;
    if (loader->recover) {
      covered |= same_opener || issue->pos.offset == diag.pos.offset;
      graph_diag_list_push(&loader->diagnostics,
                           (MsGraphDiag){.file = file, .phase = MS_GRAPH_PARSE, .diag = same_opener ? diag : *issue});
    } else if (!same_place && (diag.opener_line == 0 || !same_opener)) {
      graph_diag_list_push(&loader->diagnostics,
                           (MsGraphDiag){.file = file, .phase = MS_GRAPH_PARSE, .diag = *issue});
    }
  }
  if (!loader->recover) {
    return fail_diag(out_diag, is_diag, file, &diag);
  }
  if (!covered) {
    graph_diag_list_push(&loader->diagnostics, (MsGraphDiag){.file = file, .phase = MS_GRAPH_PARSE, .diag = diag});
  }
  return true;
}

static void push_module(Loader *loader, MsSpan canonical, MsGraphModule mod, int32_t *index) {
  *index = (int32_t)loader->modules.len;
  if (canonical.len != 0) {
    loaded_map_put(&loader->loaded_map, canonical, loader->modules.len);
  }
  module_list_push(&loader->modules, mod);
}

static bool visit(Loader *loader, MsSpan canonical, int32_t *index, MsGraphDiag *out_diag, MsSpan *err_text, bool *is_diag);

static bool import_module(Loader *loader, MsSpan importer, MsSpan file, const MsImport *item, int32_t *index,
                          MsGraphDiag *out_diag, MsSpan *err_text, bool *is_diag) {
  MsProjectError error = {0};
  MsSpan target = {0};
  const MsSpan importer_dir = ms_path_parent(importer);
  const MsSpan *cached =
      item->path.len == 0 ? NULL : resolve_cache_get(&loader->resolve_cache, (ResolveKey){importer_dir, item->path});
  if (cached != NULL) {
    target = *cached;
  } else {
    if (!ms_project_resolve_in(loader->arena, loader->manifest, loader->root, loader->overlay, importer, item->path,
                               &target, &error)) {
      if (loader->recover && error.kind == MS_PERR_PATH && error.os_error == ENOENT) {
        graph_diag_list_push(&loader->diagnostics,
                             resolution(file, item->pos, ms_project_explain(loader->arena, &error, item->path, false)));
        const MsSpan canonical = ms_project_join_clean(loader->arena, ms_path_parent(importer), item->path);
        const size_t *at = canonical.len == 0 ? NULL : loaded_map_get(&loader->loaded_map, canonical);
        if (at != NULL) {
          *index = (int32_t)*at;
          return true;
        }
        int32_t *targets = ms_arena_alloc_array(loader->arena, sizeof(int32_t), _Alignof(int32_t), 1);
        push_module(loader, canonical,
                    (MsGraphModule){.name = logical_name(loader, canonical), .path = canonical, .missing = true, .targets = targets},
                    index);
        return true;
      }
      *out_diag = resolution(file, item->pos, ms_project_explain(loader->arena, &error, item->path, true));
      *is_diag = true;
      return false;
    }
    if (item->path.len != 0) {
      resolve_cache_put(&loader->resolve_cache,
                        (ResolveKey){ms_arena_copy(loader->arena, importer_dir), item->path}, target);
    }
  }
  if (visit(loader, target, index, out_diag, err_text, is_diag)) {
    return true;
  }
  if (!*is_diag) {
    *out_diag = resolution(file, item->pos, *err_text);
    *is_diag = true;
  }
  return false;
}

static bool visit(Loader *loader, MsSpan canonical, int32_t *index, MsGraphDiag *out_diag, MsSpan *err_text, bool *is_diag) {
  const MsSpan *active = ms_project_find_key(loader->active.ptr, loader->active.len, sizeof(MsSpan), canonical);
  if (active != NULL) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "cyclic module dependency ");
    for (size_t i = (size_t)(active - loader->active.ptr); i < loader->active.len; i++) {
      ms_strbuild_append(&text, logical_name(loader, loader->active.ptr[i]));
      ms_strbuild_append_text(&text, " -> ");
    }
    ms_strbuild_append(&text, logical_name(loader, canonical));
    ms_strbuild_append_text(&text, "; modules cannot import each other in a loop, so move the shared "
                                   "declarations into a third module that both import");
    *err_text = ms_message_take_builder(loader->arena, &text);
    *is_diag = false;
    return false;
  }
  const size_t *hit = canonical.len == 0 ? NULL : loaded_map_get(&loader->loaded_map, canonical);
  if (hit != NULL) {
    *index = (int32_t)*hit;
    return true;
  }
  const MsSpan file = logical_name(loader, canonical);
  ms_span_list_push(&loader->active, canonical);
  MsSpan text = {0};
  MsModule module = {0};
  bool ok = read_source(loader, canonical, &text, err_text);
  bool deferred = false;
  if (ok) {
    if (loader->imports_only && !loader->recover && ms_parse_imports_only(loader->arena, loader->names, text, &module)) {
      deferred = true;
    } else {
      ok = parse_source(loader, file, text, &module, out_diag, is_diag);
    }
  } else {
    *is_diag = false;
  }
  int32_t *targets = ok ? ms_arena_alloc_array(loader->arena, sizeof(int32_t), _Alignof(int32_t),
                                               module.nimports == 0 ? 1 : module.nimports)
                        : NULL;
  for (uint32_t i = 0; ok && i < module.nimports; i++) {
    targets[i] = MS_NO_MODULE;
    if (!ms_span_starts_with_text(module.imports[i].path, "@std/")) {
      ok = import_module(loader, canonical, file, &module.imports[i], &targets[i], out_diag, err_text, is_diag);
    }
  }
  loader->active.len--;
  if (ok) {
    const MsSpan std_name = loader->entry_std_name.len != 0 && ms_span_equal(canonical, loader->entry_canonical)
                                ? loader->entry_std_name
                                : checkout_std_name(loader->arena, canonical);
    push_module(loader, canonical,
                (MsGraphModule){.name = file, .path = canonical, .source = text, .std_name = std_name,
                                .syntax = module, .targets = targets, .deferred_parse = deferred},
                index);
  }
  return ok;
}

static void fail_diags(Loader *loader, MsGraph *out, MsGraphDiag last, bool has_last) {
  const size_t n = loader ? loader->diagnostics.len : 0;
  out->count = 0;
  out->diagnostic_count = n + has_last;
  out->diagnostics = ms_arena_alloc_array(loader->arena, sizeof(MsGraphDiag), _Alignof(MsGraphDiag), n + has_last == 0 ? 1 : n + has_last);
  if (n > 0) {
    __builtin_memcpy(out->diagnostics, loader->diagnostics.ptr, n * sizeof(MsGraphDiag));
  }
  if (has_last) {
    out->diagnostics[n] = last;
  }
}

static void fail_error(MsArena *arena, MsSpan filename, const MsProjectError *error, MsGraph *out) {
  const MsGraphDiag diag =
      error->kind == MS_PERR_MANIFEST
          ? resolution(error->file, error->position, error->message)
          : resolution(filename, start_pos(), ms_project_explain(arena, error, (MsSpan){0}, true));
  out->count = 0;
  out->diagnostic_count = 1;
  out->diagnostics = MS_PROJECT_DUP(MsGraphDiag, arena, &diag, 1);
}

static void add_discovered(Loader *loader, MsSpan file) {
  MsProjectError error = {0};
  MsSpan canonical = {0}, err_text = {0};
  MsGraphDiag out_diag = {0};
  bool is_diag = false;
  int32_t index = MS_NO_MODULE;
  if (!ms_project_source_path(loader->arena, loader->root, file, loader->overlay, &canonical, &error)) {
    graph_diag_list_push(&loader->diagnostics, resolution(file, start_pos(), ms_project_error_text(loader->arena, &error)));
  } else if (!visit(loader, canonical, &index, &out_diag, &err_text, &is_diag)) {
    graph_diag_list_push(&loader->diagnostics, failure_diag(&out_diag, err_text, is_diag, file, start_pos()));
  }
}

static bool widen_for_extras(Loader *loader, MsSpan filename, const MsLoadOptions *options, bool is_manifest,
                             MsSpanList *files, MsGraph *out) {
  if (options == NULL || options->extra_count == 0 || is_manifest) {
    return true;
  }
  MsProjectError error = {0};
  for (size_t i = 0; i < options->extra_count; i++) {
    MsSpan abs = {0}, dir = {0};
    if (!ms_project_absolute_path(loader->arena, options->extra_files[i], &abs, &error) ||
        !ms_project_real_parent(loader->arena, abs, &dir, &error)) {
      ms_span_list_free(files);
      fail_error(loader->arena, filename, &error, out);
      return false;
    }
    const MsSpan real = ms_project_join(loader->arena, dir, ms_path_file_name(abs));
    ms_span_list_push(files, real);
    while (!ms_project_path_inside(loader->root, ms_path_parent(real))) {
      const MsSpan parent = ms_path_parent(loader->root);
      if (parent.len == 0 || parent.len == loader->root.len) {
        break;
      }
      loader->root = parent;
    }
  }
  out->source_root = loader->root;
  return true;
}

static void load_graph(Loader *loader, MsSpan filename, MsSpan target, bool is_manifest, const MsLoadOptions *options,
                       MsGraph *out) {
  MsProjectError error = {0};
  MsSpan entry = {0}, err_text = {0};
  MsGraphDiag out_diag = {0};
  bool is_diag = false;
  int32_t index = MS_NO_MODULE;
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
    if (!visit(loader, entry, &index, &out_diag, &err_text, &is_diag)) {
      ms_span_list_free(&extras);
      fail_diags(loader, out, failure_diag(&out_diag, err_text, is_diag, filename, start_pos()), true);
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
    MsSpanList files = {0};
    if (!ms_project_discover(loader->arena, loader->manifest->root, loader->manifest->source,
                             target.len == 0 || sources, &files, &error)) {
      const MsSpan message = error.kind == MS_PERR_PATH ? ms_project_explain(loader->arena, &error, (MsSpan){0}, true)
                                                        : ms_project_error_text(loader->arena, &error);
      graph_diag_list_push(&loader->diagnostics, resolution(loader->manifest->file, start_pos(), message));
    }
    for (size_t i = 0; i < files.len; i++) {
      add_discovered(loader, files.ptr[i]);
    }
    ms_span_list_free(&files);
  }
  fail_diags(loader, out, (MsGraphDiag){0}, false);
  out->count = loader->modules.len;
  out->modules = MS_PROJECT_DUP(MsGraphModule, loader->arena, loader->modules.ptr, loader->modules.len);
  for (size_t i = 0; i < loader->modules.len; i++) {
    out->deferred_parse = out->deferred_parse || out->modules[i].deferred_parse;
  }
  out->entry = index == MS_NO_MODULE ? (MsSpan){0} : out->modules[index].name;
}

void ms_project_load(MsArena *arena, MsNames *names, MsSpan filename, const MsLoadOptions *options, MsGraph *out) {
  *out = (MsGraph){0};
  MsProjectError error = {0};
  MsSpan absolute = {0}, root = {0}, man_path = {0};
  MsManifest manifest = {0};
  bool governed = true;
  if (!ms_project_absolute_path(arena, filename, &absolute, &error) ||
      !ms_project_real_parent(arena, absolute, &root, &error)) {
    fail_error(arena, filename, &error, out);
    return;
  }
  man_path = absolute;
  if (!ms_span_is_text(ms_path_file_name(absolute), "ms.toml") &&
      !ms_project_enclosing_manifest(arena, root, &man_path)) {
    governed = false;
  }
  if (governed && (!ms_manifest_read(arena, man_path, &manifest, &error) || !ms_package_attach(arena, &manifest, &error))) {
    out->source_root = manifest.root;
    fail_error(arena, error.kind == MS_PERR_MESSAGE && manifest.file.len != 0 ? manifest.file : filename, &error, out);
    ms_manifest_free(&manifest);
    return;
  }
  Loader loader = {.arena = arena, .names = names, .overlay = options == NULL ? NULL : options->overlay,
                   .manifest = governed ? &manifest : NULL, .root = governed ? manifest.root : root,
                   .recover = options != NULL && options->recover,
                   .imports_only = options != NULL && options->imports_only,
                   .entry_std_name = options == NULL ? (MsSpan){0} : options->entry_std_name};
  out->source_root = loader.root;
  const bool is_manifest = ms_span_is_text(ms_path_file_name(absolute), "ms.toml");
  if (is_manifest) {
    out->project_root = manifest.root;
    out->configuration = manifest.configuration;
    out->library = manifest.entry.len == 0;
    out->manifest_file = manifest.file;
    out->manifest_position = manifest.location;
    if (manifest.link_files.len > 0) {
      MsSpan *files = MS_ARENA_NEW_ARRAY(arena, MsSpan, manifest.link_files.len);
      for (size_t i = 0; i < manifest.link_files.len; i++) {
        files[i] = manifest.link_files.ptr[i].path;
      }
      out->link_files = files;
      out->link_count = manifest.link_files.len;
    }
  }
  if (governed) {
    out->package_count = manifest.npackages;
    out->packages = ms_arena_alloc_array(arena, sizeof(MsGraphPackage), _Alignof(MsGraphPackage),
                                         manifest.npackages == 0 ? 1 : manifest.npackages);
    for (size_t i = 0; i < manifest.npackages; i++) {
      const MsPackage *p = &manifest.packages[i];
      out->packages[i] = (MsGraphPackage){.prefix = ms_message_format(arena, "%S/", p->key), .spec = p->spec,
                                          .effects = p->manifest->effects, .effect_count = p->manifest->neffects,
                                          .member = p->member};
    }
  }
  load_graph(&loader, filename, is_manifest ? manifest.entry : absolute, is_manifest, options, out);
  module_list_free(&loader.modules);
  graph_diag_list_free(&loader.diagnostics);
  ms_span_list_free(&loader.active);
  loaded_map_free(&loader.loaded_map);
  resolve_cache_free(&loader.resolve_cache);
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
    MsGraphDiag out_diag = {0};
    bool is_diag = false;
    if (!parse_source(&loader, m->name, m->source, &full, &out_diag, &is_diag)) {
      fail_diags(&loader, graph, out_diag, true);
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
