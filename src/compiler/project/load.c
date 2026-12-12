/* compiler/project/load.c: workspaces, package effect checks/wiring, and the parsed module graph loader. */
#include <errno.h>
#include <string.h>

#include "base/alloc.h"
#include "base/dir.h"
#include "base/fatal.h"
#include "base/file.h"
#include "base/hash.h"
#include "base/map.h"
#include "base/path.h"
#include "base/sha256.h"
#include "compiler/project/project_internal.h"
#include "compiler/syntax/parse.h"

enum { OS_ENOENT = 2, kMaxDepth = 8 };

/* ---- workspaces ---- */

static bool step_parent(MsSpan *dir) {
  const MsSpan parent = ms_path_parent(*dir);
  if (parent.len == 0 || parent.len == dir->len) return false;
  *dir = parent;
  return true;
}

static const MsWorkspaceMember *workspace_member_by_dir(const WorkspaceMemberList *members, MsSpan dir) {
  for (size_t i = 0; i < members->len; i++) {
    if (ms_span_equal(members->ptr[i].root, dir)) return &members->ptr[i];
  }
  return NULL;
}

static bool expand_member(MsArena *arena, MsSpan root, MsSpan pattern, MsSpanList *dirs, MsProjectError *error) {
  const bool wildcard = ms_span_ends_with_text(pattern, "/*");
  const MsSpan base = wildcard ? ms_span_of(pattern.ptr, pattern.len - 2) : pattern;
  const char *err = NULL;
  MsSpan parent = {0};
  if (base.len == 0 || ms_path_is_absolute(base) || ms_path_escapes(base) || ms_span_has_byte(base, '*')) {
    err = "is not a relative directory inside the workspace";
  } else if (!ms_project_real_path(arena, ms_project_join(arena, root, base), &parent, NULL)) {
    err = "does not exist";
  } else if (!ms_project_path_within(root, parent)) {
    err = "leaves the workspace root";
  }
  if (err != NULL) {
    return ms_project_failf(arena, error,
                            "workspace member %S %s; write a directory below the workspace root "
                            "such as \"app\" or \"libs/*\"",
                            ms_project_quote(arena, pattern), err);
  }
  if (!wildcard) {
    ms_span_list_push(dirs, parent);
    return true;
  }
  MsDirEntryList entries = {0};
  if (!ms_project_dir_list(parent, &entries, error, "read directory")) return false;
  const size_t base_len = dirs->len;
  bool ok = true;
  for (size_t i = 0; ok && i < entries.len; i++) {
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    const MsSpan path = ms_project_join(arena, parent, name);
    MsSpan real = {0};
    if (name.len == 0 || name.ptr[0] == '.' || !ms_file_is_regular(ms_project_manifest_in(arena, path))) continue;
    ok = ms_project_real_path(arena, path, &real, error);
    if (ok && ms_project_path_within(root, real)) ms_span_list_push(dirs, real);
  }
  ms_dir_entries_free(&entries);
  if (ok) ms_project_sort_spans(dirs->ptr + base_len, dirs->len - base_len, sizeof(MsSpan));
  return ok;
}

static bool read_member(MsArena *arena, MsSpan root, MsSpan dir, const WorkspaceMemberList *seen, MsManifest *project,
                        MsProjectError *error) {
  MsProjectError cause = {0};
  const MsSpan shown = ms_project_relative_or(arena, root, dir, false, false);
  if (!ms_manifest_read(arena, ms_project_manifest_in(arena, dir), project, &cause)) {
    return ms_project_failf(arena, error, "workspace member %S: %S", shown, ms_project_error_text(arena, &cause));
  }
  if (!ms_span_equal(dir, root) && ms_file_is_regular(ms_project_join(arena, dir, ms_span_of_text("ms.lock")))) {
    return ms_project_failf(arena, error,
                            "workspace member %S has its own ms.lock, which is never read; the "
                            "workspace keeps one ms.lock at %S, so delete the member's",
                            shown, root);
  }
  if (project->name.len == 0) {
    return ms_project_failf(arena, error,
                            "workspace member %S has no [project]; a member is a project with a name and source", shown);
  }
  const MsWorkspaceMember *dup = ms_project_find_key(seen->ptr, seen->len, sizeof(MsWorkspaceMember), project->name);
  if (dup != NULL) {
    return ms_project_failf(arena, error,
                            "workspace members %S and %S are both named %S; rename one in [project]",
                            ms_project_relative_or(arena, root, dup->root, false, false), shown,
                            ms_project_quote(arena, project->name));
  }
  return true;
}

static bool ms_workspace_read(MsArena *arena, const MsManifest *root_project, MsWorkspace *out, MsProjectError *error) {
  _Static_assert(offsetof(MsWorkspaceMember, name) == 0, "MsWorkspaceMember.name must be at offset 0");
  *out = (MsWorkspace){.root = root_project->root};
  MsSpanList dirs = {0};
  if (root_project->name.len != 0) ms_span_list_push(&dirs, root_project->root);
  for (size_t i = 0; i < root_project->members.len; i++) {
    if (!expand_member(arena, root_project->root, root_project->members.ptr[i], &dirs, error)) {
      ms_span_list_free(&dirs);
      return false;
    }
  }
  if (dirs.len == 0) {
    ms_span_list_free(&dirs);
    return ms_project_error_message(error, ms_span_of_text("workspace lists no members; name each member directory under "
                                                           "[workspace], such as members = [\"app\", \"libs/*\"]"));
  }
  bool ok = true;
  for (size_t i = 0; i < dirs.len && ok; i++) {
    if (workspace_member_by_dir(&out->members, dirs.ptr[i]) != NULL) continue;
    MsManifest project = {0};
    ok = read_member(arena, root_project->root, dirs.ptr[i], &out->members, &project, error);
    if (ok) workspace_member_list_push(&out->members, (MsWorkspaceMember){.name = project.name, .root = dirs.ptr[i]});
    ms_manifest_free(&project);
  }
  ms_span_list_free(&dirs);
  return ok;
}

MsSpan ms_workspace_manifest(MsArena *arena, const MsWorkspaceMember *member) {
  return ms_project_manifest_in(arena, member->root);
}

void ms_workspace_free(MsWorkspace *workspace) { workspace_member_list_free(&workspace->members); }

bool ms_workspace_find(MsArena *arena, MsSpan manifest, MsWorkspace *out, bool *found, MsProjectError *error) {
  *found = false;
  MsSpan here = {0};
  if (!ms_project_real_path(arena, ms_path_parent(manifest), &here, error)) return false;
  for (MsSpan dir = here;;) {
    MsManifest root = {0};
    MsProjectError unused = {0};
    const MsSpan candidate = ms_project_manifest_in(arena, dir);
    if (ms_file_is_regular(candidate) && ms_manifest_read(arena, candidate, &root, &unused) && root.is_workspace) {
      MsWorkspace workspace = {0};
      const bool ok = ms_workspace_read(arena, &root, &workspace, error);
      const bool mine = ok && (ms_span_equal(dir, here) || workspace_member_by_dir(&workspace.members, here) != NULL);
      ms_manifest_free(&root);
      if (!ok || !mine) {
        ms_workspace_free(&workspace);
        return ok;
      }
      *out = workspace;
      *found = true;
      return true;
    }
    ms_manifest_free(&root);
    if (!step_parent(&dir)) return true;
  }
}

bool ms_project_workspace_members(MsArena *arena, MsSpan target, MsSpanList *manifests, bool *found,
                                  MsProjectError *error) {
  *found = false;
  MsSpan absolute = {0};
  if (ms_path_kind(target) == MS_PATH_DIRECTORY) target = ms_project_manifest_in(arena, target);
  if (!ms_span_is_text(ms_path_file_name(target), "ms.toml") || !ms_file_is_regular(target)) return true;
  if (!ms_project_absolute_path(arena, target, &absolute, error)) return false;
  MsManifest root = {0};
  MsProjectError unused = {0};
  MsWorkspace workspace = {0};
  const bool only_members = ms_manifest_read(arena, absolute, &root, &unused) && root.is_workspace && root.name.len == 0;
  const bool ok = !only_members || ms_workspace_read(arena, &root, &workspace, error);
  *found = only_members && ok;
  for (size_t i = 0; *found && i < workspace.members.len; i++) {
    ms_span_list_push(manifests, ms_workspace_manifest(arena, &workspace.members.ptr[i]));
  }
  ms_manifest_free(&root);
  ms_workspace_free(&workspace);
  return ok;
}

/* ---- package effect checks & graph wiring ---- */

static bool pattern_covers(MsSpan allowed, MsSpan declared) {
  if (ms_span_is_text(allowed, "*") || ms_span_equal(allowed, declared)) return true;
  if (ms_span_ends_with_text(allowed, ".*")) {
    const MsSpan prefix = ms_span_of(allowed.ptr, allowed.len - 2);
    return ms_span_equal(declared, prefix) ||
           (ms_span_starts_with(declared, prefix) && declared.len > prefix.len && declared.ptr[prefix.len] == '.');
  }
  return ms_span_starts_with_text(allowed, "*.") && !ms_span_has_byte(declared, '*') &&
         ms_span_ends_with(declared, ms_span_of(allowed.ptr + 1, allowed.len - 1));
}

static bool effects_uncovered(const MsSpan *allowed, size_t nallowed, const MsSpan *declared, size_t ndeclared,
                              MsSpan *missing) {
  for (size_t i = 0; i < ndeclared; i++) {
    bool covered = false;
    for (size_t j = 0; j < nallowed; j++) covered = covered || pattern_covers(allowed[j], declared[i]);
    if (!covered) {
      *missing = declared[i];
      return true;
    }
  }
  return false;
}

static bool attach_check_effects(MsArena *arena, const MsManifest *scope, MsSpan alias, MsSpan id, MsSpan asker,
                                 const MsManifest *package, MsProjectError *error) {
  const MsSpan label = ms_span_starts_with_text(id, "workspace/")
                           ? ms_message_format(arena, "workspace member %S", ms_span_of(id.ptr + 10, id.len - 10))
                           : ms_message_format(arena, "package %S", id);
  const MsAllowedEffects *allowed = ms_project_find_key(scope->allowed_effects.ptr, scope->allowed_effects.len,
                                                        sizeof(MsAllowedEffects), alias);
  MsSpan missing = {0};
  if (effects_uncovered(allowed == NULL ? NULL : allowed->patterns, allowed == NULL ? 0 : allowed->count,
                        package->effects, package->neffects, &missing)) {
    return asker.len == 0
               ? ms_project_failf(arena, error,
                                  "%S may use %S, which this project does not allow; add `%S = [\"%S\"]` under "
                                  "[effects] in ms.toml if you trust it",
                                  label, missing, alias, missing)
               : ms_project_failf(arena, error,
                                  "%S may use %S, which %S does not allow for %S; %S would have to allow it "
                                  "under [effects], so ask its author, or require a version of %S that does not "
                                  "use %S",
                                  label, missing, asker, alias, asker, id, missing);
  }
  if (asker.len != 0 && effects_uncovered(scope->effects, scope->neffects, package->effects, package->neffects, &missing)) {
    return ms_project_failf(arena, error,
                            "%S may use %S, but %S declares only [%S]; a package cannot hand a "
                            "dependency effects it does not have itself",
                            label, missing, asker, ms_project_join_spans(arena, scope->effects, scope->neffects, ", ", true));
  }
  return true;
}

MS_LIST_DEFINE(PackageList, package_list, MsPackage)

typedef struct Wiring {
  MsArena *arena;
  MsWorkspace workspace;
  bool in_workspace;
  MsLockList lock;
  MsSpan cache;
  PackageList loaded;
  MsSpanList chain;
  MsProjectError *error;
} Wiring;

static bool package_verify_file(MsArena *arena, const MsPackage *package, MsSpan relative, const uint8_t *digest,
                                MsProjectError *error) {
  if (package->member) return true;
  const MsPackageFile *f = ms_project_find_key(package->files, package->nfiles, sizeof(MsPackageFile), relative);
  if (f == NULL) {
    return ms_project_failf(arena, error, "%S/%S is not in the locked package; run `ms install` to restore it",
                            package->key, relative);
  }
  return ms_span_equal(ms_span_of(digest, MS_SHA256_HEX_LEN), f->hash) ||
         ms_project_failf(arena, error, "%S/%S in the cache does not match ms.lock; run `ms install` to restore it",
                          package->key, relative);
}

static bool wire(Wiring *w, MsManifest *scope, MsSpan asker);

static bool wire_push(Wiring *w, MsPackage pkg) {
  ms_span_list_push(&w->chain, pkg.id);
  const bool wired = wire(w, pkg.manifest, pkg.id);
  w->chain.len--;
  if (wired) package_list_push(&w->loaded, pkg);
  return wired;
}

static MsManifest *read_package_manifest(Wiring *w, MsSpan id, MsSpan manifest_path) {
  MsManifest *package = MS_ARENA_NEW(w->arena, MsManifest);
  MsProjectError cause = {0};
  if (!ms_manifest_read(w->arena, manifest_path, package, &cause)) {
    (void)ms_project_failf(w->arena, w->error, "package %S: %S", id, ms_project_error_text(w->arena, &cause));
    return NULL;
  }
  return package;
}

static bool load_copy(Wiring *w, MsSpan id, const MsLockEntry *entry) {
  const MsSpan directory = ms_project_join(w->arena, w->cache, entry->sha256);
  if (!ms_dir_exists(directory)) {
    return ms_project_failf(w->arena, w->error,
                            "package %S (%S) is not in the cache %S; run `ms install` to download it",
                            id, entry->spec, directory);
  }
  MsPackage pkg = {.id = id, .key = ms_message_format(w->arena, "@%S", id), .spec = entry->spec};
  const MsSpan idx_path = ms_lock_index_path(w->arena, w->cache, entry->sha256);
  MsSpan text = {0}, man_text = {0};
  if (!ms_project_read_file(w->arena, idx_path, &text, w->error, OS_ENOENT)) return false;
  if (!ms_span_equal(ms_lock_hash_index(w->arena, text), entry->sha256)) {
    return ms_project_failf(w->arena, w->error,
                            "the index of package %S does not match ms.lock; run `ms install` to restore it", id);
  }
  size_t lines = 0;
  for (size_t i = 0; i < text.len; i++) lines += text.ptr[i] == '\n';
  pkg.files = MS_ARENA_NEW_ARRAY(w->arena, MsPackageFile, lines + 1);
  for (size_t i = 0, start = 0; i < text.len; i++) {
    if (text.ptr[i] != '\n') continue;
    MsSpan p = {0}, h = {0};
    if (ms_project_split_byte(ms_span_of(text.ptr + start, i - start), 0, &p, &h)) {
      pkg.files[pkg.nfiles++] = (MsPackageFile){.path = p, .hash = h};
    }
    start = i + 1;
  }
  if (!ms_project_real_path(w->arena, directory, &pkg.root, w->error)) return false;
  const MsSpan manifest_path = ms_project_manifest_in(w->arena, pkg.root);
  if (!ms_project_read_file(w->arena, manifest_path, &man_text, w->error, OS_ENOENT)) return false;
  uint8_t digest[MS_SHA256_HEX_LEN];
  ms_sha256_hex(man_text, digest);
  if (!package_verify_file(w->arena, &pkg, ms_span_of_text("ms.toml"), digest, w->error)) return false;
  pkg.manifest = read_package_manifest(w, id, manifest_path);
  if (pkg.manifest == NULL) return false;
  if (pkg.manifest->embeds.len != 0) {
    return ms_project_failf(w->arena, w->error, "package %S declares [embed]; a package holds source only", id);
  }
  MsSpan url = {0}, ref = {0}, msg = {0};
  if (ms_project_split_byte(entry->spec, '#', &url, &ref) &&
      !ms_package_check_version(w->arena, url, ref, pkg.manifest, &msg)) {
    return ms_project_error_message(w->error, msg);
  }
  if (pkg.manifest->path_dependencies.len != 0 || pkg.manifest->is_workspace) {
    return ms_project_import_failf(w->arena, w->error,
                            "package %S uses a path dependency or [workspace]; a fetched package depends on urls only", id);
  }
  return wire_push(w, pkg);
}

static bool load_member(Wiring *w, MsSpan alias, MsSpan directory, MsSpan *id) {
  if (!w->in_workspace) {
    return ms_project_import_failf(w->arena, w->error,
                                   "%S is a path dependency, but no ancestor ms.toml has [workspace] members "
                                   "listing this project; add a workspace root or use a url dependency",
                                   alias);
  }
  const MsWorkspaceMember *member = workspace_member_by_dir(&w->workspace.members, directory);
  if (member == NULL) {
    return ms_project_failf(w->arena, w->error,
                            "%S points at %S, which is not a workspace member; list it under [workspace] "
                            "members in %S/ms.toml",
                            alias, directory, w->workspace.root);
  }
  *id = ms_message_format(w->arena, "workspace/%S", member->name);
  if (ms_project_span_in(w->chain.ptr, w->chain.len, *id)) {
    return ms_project_failf(w->arena, w->error,
                            "workspace member %S depends on itself through %S; members cannot form a cycle",
                            member->name, alias);
  }
  if (ms_project_find_key(w->loaded.ptr, w->loaded.len, sizeof(MsPackage), *id) != NULL) return true;
  MsPackage package = {.id = *id, .key = ms_message_format(w->arena, "@%S", *id),
                       .spec = ms_message_format(w->arena, "workspace member %S", member->name),
                       .root = member->root, .member = true,
                       .manifest = read_package_manifest(w, *id, ms_workspace_manifest(w->arena, member))};
  return package.manifest != NULL && wire_push(w, package);
}

static const MsLockEntry *wire_locked_for(Wiring *w, const MsDependency *dep) {
  const MsSpan repo = ms_lock_repo_key(w->arena, dep->url);
  if (dep->kind != MS_SOURCE_VERSION) {
    return ms_project_find_key(w->lock.ptr, w->lock.len, sizeof(MsLockEntry),
                               ms_lock_copy_id(w->arena, dep->url, dep->reference));
  }
  const MsSpan prefix = ms_message_format(w->arena, "%S@", repo);
  const MsBucket bucket = ms_version_bucket(&dep->requirement.ver);
  for (size_t i = 0; i < w->lock.len; i++) {
    MsVersion version = {0};
    if (ms_lock_entry_in_bucket(w->arena, &w->lock.ptr[i], prefix, bucket, false, NULL, &version) &&
        ms_requirement_matches(&dep->requirement, &version)) {
      return &w->lock.ptr[i];
    }
  }
  return NULL;
}

static bool finish_wire(Wiring *w, MsManifest *scope, MsSpan alias, MsSpan id, MsSpan asker) {
  const MsPackage *package = ms_project_find_key(w->loaded.ptr, w->loaded.len, sizeof(MsPackage), id);
  if (!attach_check_effects(w->arena, scope, alias, id, asker, package->manifest, w->error)) return false;
  manifest_name_list_push(&scope->deps, (MsManifestName){.name = alias, .target = package->manifest->source});
  return true;
}

static bool wire(Wiring *w, MsManifest *scope, MsSpan asker) {
  if (w->chain.len >= kMaxDepth) {
    return ms_project_failf(w->arena, w->error, "packages nest more than %u deep at %S", (unsigned)kMaxDepth, asker);
  }
  for (size_t i = 0; i < scope->dependencies.len; i++) {
    const MsDependency *dep = &scope->dependencies.ptr[i];
    const MsLockEntry *entry = wire_locked_for(w, dep);
    if (entry == NULL) {
      return ms_project_failf(w->arena, w->error,
                              "ms.lock has no copy of %S for %S = %S; run `ms install` to resolve and pin it",
                              ms_lock_repo_key(w->arena, dep->url), dep->name, ms_dependency_describe(w->arena, dep));
    }
    if (ms_project_span_in(w->chain.ptr, w->chain.len, entry->id)) {
      return ms_project_failf(w->arena, w->error, "package %S depends on itself", entry->id);
    }
    if (ms_project_find_key(w->loaded.ptr, w->loaded.len, sizeof(MsPackage), entry->id) == NULL &&
        !load_copy(w, entry->id, entry)) {
      return false;
    }
    if (!finish_wire(w, scope, dep->name, entry->id, asker)) return false;
  }
  for (size_t i = 0; i < scope->path_dependencies.len; i++) {
    MsSpan id = {0};
    const MsManifestName *dep = &scope->path_dependencies.ptr[i];
    if (!load_member(w, dep->name, dep->target, &id) || !finish_wire(w, scope, dep->name, id, asker)) return false;
  }
  return true;
}

static bool attach_in(Wiring *w, MsManifest *project) {
  _Static_assert(offsetof(MsPackage, id) == 0 && offsetof(MsPackageFile, path) == 0, "key must be at offset 0");
  MsSpan lock_error = {0};
  if (!ms_workspace_find(w->arena, ms_project_manifest_in(w->arena, project->root), &w->workspace, &w->in_workspace, w->error)) {
    return false;
  }
  for (size_t round = 0; round < 2; round++) {
    const size_t count = round == 0 ? project->dependencies.len : project->path_dependencies.len;
    for (size_t i = 0; i < count; i++) {
      const MsSpan alias = round == 0 ? project->dependencies.ptr[i].name : project->path_dependencies.ptr[i].name;
      if (ms_path_kind(ms_project_join(w->arena, project->root, alias)) != MS_PATH_MISSING) {
        return ms_project_failf(w->arena, w->error,
                                "the project has a file or directory named %S, which is also a dependency "
                                "name; rename it, names starting with @ are reserved for packages",
                                alias);
      }
    }
  }
  if (!ms_lock_read(w->arena, w->in_workspace ? w->workspace.root : project->root, &w->lock, &lock_error)) {
    return ms_project_error_message(w->error, lock_error);
  }
  w->cache = ms_lock_cache_dir(w->arena);
  if (!wire(w, project, (MsSpan){0})) return false;
  ms_project_sort_spans(w->loaded.ptr, w->loaded.len, sizeof(MsPackage));
  project->packages = MS_PROJECT_DUP(MsPackage, w->arena, w->loaded.ptr, w->loaded.len);
  project->npackages = w->loaded.len;
  return true;
}

static bool package_attach(MsArena *arena, MsManifest *project, MsProjectError *error) {
  if (project->dependencies.len == 0 && project->path_dependencies.len == 0) return true;
  Wiring w = {.arena = arena, .error = error};
  const bool ok = attach_in(&w, project);
  package_list_free(&w.loaded);
  ms_span_list_free(&w.chain);
  ms_lock_list_free(&w.lock);
  ms_workspace_free(&w.workspace);
  return ok;
}

/* ---- module graph loader ---- */

MS_LIST_DEFINE(ModuleList, module_list, MsGraphModule)
MS_LIST_DEFINE(GraphDiagList, graph_diag_list, MsGraphDiag)

typedef struct ResolveKey { MsSpan dir, spec; } ResolveKey;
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
MS_MAP_DEFINE(SourceMap, source_map, MsSpan, MsSourceFile *, hash_span_key, equal_span_key)

struct MsSources {
  MsArena arena; /* the texts, the trees and the map's keys */
  MsNames names;
  SourceMap files; /* by canonical path */
};

MsSources *ms_sources_new(const MsNames *base) {
  MsSources *sources = ms_alloc_zeroed(sizeof *sources);
  sources->arena = ms_arena_new();
  if (base != NULL) ms_names_init_over(&sources->names, base);
  else ms_names_init(&sources->names);
  return sources;
}

void ms_sources_free(MsSources *sources) {
  if (sources == NULL) return;
  source_map_free(&sources->files);
  ms_names_free(&sources->names);
  ms_arena_free(&sources->arena);
  ms_free(sources);
}

MsNames *ms_sources_names(MsSources *sources) { return &sources->names; }

const uint8_t *ms_source_file_digest(MsSourceFile *file) {
  if (!file->hashed) ms_sha256_hex(file->text, file->digest);
  file->hashed = true;
  return file->digest;
}

static MsSourceFile *new_source(MsArena *arena, MsSpan text, MsArena *keep) {
  MsSourceFile *file = MS_ARENA_NEW(arena, MsSourceFile);
  file->text = text;
  file->keep = keep;
  return file;
}

typedef struct Loader {
  MsArena *arena;
  MsNames *names;
  const MsOverlay *overlay;
  const MsManifest *manifest;
  MsSources *sources;
  MsSpan root, entry_std_name, entry_canonical;
  ModuleList modules;
  MsSpanList active;
  LoadedMap loaded_map;
  ResolveCache resolve_cache;
  GraphDiagList diagnostics;
  bool recover, imports_only;
  MsCode err_code; /* the code of the failure text a visit hands back */
  MsParsePartialFn partial;
} Loader;

static MsPos start_pos(void) { return (MsPos){.offset = 0, .line = 1, .column = 1}; }

static MsGraphDiag resolution(MsSpan file, MsPos pos, MsCode code, MsSpan message) {
  return (MsGraphDiag){.file = file, .phase = MS_GRAPH_RESOLUTION, .diag = {.pos = pos, .code = code, .message = message}};
}

/* The diagnostic of an import that did not resolve. A module that is not there is MS2002, as an error says it is. */
static MsGraphDiag unresolved(Loader *loader, MsSpan file, const MsImport *item, const MsProjectError *error, bool relative) {
  const bool missing = error->kind == MS_PERR_PATH && error->os_error == ENOENT && item->path.len != 0;
  return resolution(file, item->pos, missing ? MS_CODE(2002, 0) : error->code,
                    ms_project_explain(loader->arena, error, item->path, relative));
}

static MsGraphDiag failure_diag(const Loader *loader, const MsGraphDiag *diag, MsSpan text, bool is_diag, MsSpan file, MsPos pos) {
  return is_diag ? *diag : resolution(file, pos, loader->err_code, text);
}

static MsSpan logical_name(Loader *loader, MsSpan canonical) {
  const MsPackage *package = ms_manifest_package_of(loader->manifest, canonical);
  const MsSpan base = package == NULL ? loader->root : package->root;
  const MsSpan rel = ms_project_relative_or(loader->arena, base, canonical, false, true);
  return package == NULL || rel.ptr == canonical.ptr ? rel : ms_message_format(loader->arena, "%S/%S", package->key, rel);
}

static MsSpan checkout_std_name(MsArena *arena, MsSpan canonical) {
  static const char DIR[] = "src/stdlib/";
  for (size_t at = 0; at + sizeof DIR - 1 < canonical.len; at++) {
    const MsSpan rest = ms_span_of(canonical.ptr + at, canonical.len - at);
    if ((at != 0 && !ms_path_is_separator(canonical.ptr[at - 1])) || !ms_span_starts_with_text(rest, DIR)) continue;
    MsSpan name = ms_span_of(rest.ptr + sizeof DIR - 1, rest.len - (sizeof DIR - 1));
    if (ms_span_starts_with_text(name, "core/")) name = ms_span_of(name.ptr + 5, name.len - 5);
    if (ms_path_kind(ms_message_format(arena, "%Ssrc/layers.txt", ms_span_of(canonical.ptr, at))) == MS_PATH_FILE) {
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

/* The disk file at `canonical`, from the load's table when it has one. */
static MsSourceFile *disk_source(Loader *loader, MsSpan canonical, MsProjectError *error) {
  MsSources *kept = loader->sources;
  MsArena *arena = kept != NULL ? &kept->arena : loader->arena;
  MsSourceFile *const *hit = kept != NULL ? source_map_get(&kept->files, canonical) : NULL;
  MsSpan text = {0};
  if (hit != NULL) return *hit;
  if (!ms_project_read_file(arena, canonical, &text, error, 0)) return NULL;
  MsSourceFile *file = new_source(arena, text, kept != NULL ? arena : NULL);
  if (kept != NULL) source_map_put(&kept->files, ms_arena_copy(arena, canonical), file);
  return file;
}

static bool read_source(Loader *loader, MsSpan canonical, MsSourceFile **out, MsSpan *err_text) {
  MsSpan text = {0}, name = {0}, directory = {0};
  MsProjectError error = {0};
  const bool unsaved = ms_project_overlay_find(loader->overlay, canonical, &text);
  const bool embed = !unsaved && ms_project_embed_of(loader->manifest, canonical, &name, &directory);
  if (unsaved || (embed && ms_project_embed_generate(loader->arena, name, directory, &text, &error))) {
    *out = new_source(loader->arena, text, NULL);
    (*out)->generated = embed;
    return true;
  }
  if (!embed && (*out = disk_source(loader, canonical, &error)) != NULL) {
    const MsPackage *package = ms_manifest_package_of(loader->manifest, canonical);
    if (package == NULL) return true;
    const MsSpan rel = ms_project_relative_or(loader->arena, package->root, canonical, false, true);
    if (rel.ptr != canonical.ptr && package_verify_file(loader->arena, package, rel, ms_source_file_digest(*out), &error)) return true;
  }
  *err_text = ms_project_error_text(loader->arena, &error);
  loader->err_code = error.code;
  return false;
}

static bool parse_source(Loader *loader, MsSpan file, MsSourceFile *source, MsModule *module, MsGraphDiag *out_diag, bool *is_diag) {
  const MsSpan text = source->text;
  MsDiag diag = {.pos = start_pos()};
  if (source->parsed) {
    *module = source->tree;
    return true;
  }
  if (!ms_lex_source_ok(text, 0, 0, &diag)) return fail_diag(out_diag, is_diag, file, &diag);
  if (ms_parse(source->keep != NULL ? source->keep : loader->arena, loader->names, text, module, &diag)) {
    source->tree = *module;
    source->parsed = true;
    return true;
  }
  MsModule kept;
  MsDiag *issues = NULL;
  size_t count = 0;
  if (loader->partial == NULL) return fail_diag(out_diag, is_diag, file, &diag);
  (void)loader->partial(loader->arena, loader->names, text, loader->recover ? module : &kept, &issues, &count);
  bool covered = false;
  for (size_t i = 0; i < count; i++) {
    const MsDiag *issue = &issues[i];
    if (issue->pos.line == 0) continue;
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
  if (!loader->recover) return fail_diag(out_diag, is_diag, file, &diag);
  if (!covered) graph_diag_list_push(&loader->diagnostics, (MsGraphDiag){.file = file, .phase = MS_GRAPH_PARSE, .diag = diag});
  return true;
}

static void push_module(Loader *loader, MsSpan canonical, MsGraphModule mod, int32_t *index) {
  *index = (int32_t)loader->modules.len;
  if (canonical.len != 0) loaded_map_put(&loader->loaded_map, canonical, loader->modules.len);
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
                             unresolved(loader, file, item, &error, false));
        const MsSpan canonical = ms_project_join_clean(loader->arena, importer_dir, item->path);
        const size_t *at = canonical.len == 0 ? NULL : loaded_map_get(&loader->loaded_map, canonical);
        if (at != NULL) {
          *index = (int32_t)*at;
          return true;
        }
        int32_t *targets = MS_ARENA_NEW_ARRAY(loader->arena, int32_t, 1);
        push_module(loader, canonical,
                    (MsGraphModule){.name = logical_name(loader, canonical), .path = canonical, .missing = true,
                                    .file = new_source(loader->arena, (MsSpan){0}, NULL), .targets = targets},
                    index);
        return true;
      }
      *out_diag = unresolved(loader, file, item, &error, true);
      *is_diag = true;
      return false;
    }
    if (item->path.len != 0) {
      resolve_cache_put(&loader->resolve_cache,
                        (ResolveKey){ms_arena_copy(loader->arena, importer_dir), item->path}, target);
    }
  }
  if (visit(loader, target, index, out_diag, err_text, is_diag)) return true;
  if (!*is_diag) {
    *out_diag = resolution(file, item->pos, loader->err_code, *err_text);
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
    loader->err_code = MS_CODE(2002, 0);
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
  MsSourceFile *source = NULL;
  MsModule module = {0};
  bool ok = read_source(loader, canonical, &source, err_text), deferred = false;
  if (!ok) *is_diag = false;
  else if (loader->imports_only && !loader->recover && !source->parsed &&
           ms_parse_imports_only(loader->arena, loader->names, source->text, &module)) deferred = true;
  else ok = parse_source(loader, file, source, &module, out_diag, is_diag);
  int32_t *targets = ok ? MS_ARENA_NEW_ARRAY(loader->arena, int32_t, module.nimports == 0 ? 1 : module.nimports) : NULL;
  for (uint32_t i = 0; ok && i < module.nimports; i++) {
    targets[i] = MS_NO_MODULE;
    if (!ms_span_starts_with_text(module.imports[i].path, "@std/")) {
      ok = import_module(loader, canonical, file, &module.imports[i], &targets[i], out_diag, err_text, is_diag);
    }
  }
  loader->active.len--;
  if (ok) {
    const MsSpan std_name = loader->entry_std_name.len != 0 && ms_span_equal(canonical, loader->entry_canonical)
                                ? loader->entry_std_name : checkout_std_name(loader->arena, canonical);
    push_module(loader, canonical,
                (MsGraphModule){.name = file, .path = canonical, .source = source->text, .file = source, .std_name = std_name,
                                .syntax = module, .targets = targets, .deferred_parse = deferred},
                index);
  }
  return ok;
}

static void fail_diags(Loader *loader, MsGraph *out, MsGraphDiag last, bool has_last) {
  const size_t n = loader->diagnostics.len;
  out->count = 0;
  out->diagnostic_count = n + has_last;
  out->diagnostics = MS_ARENA_NEW_ARRAY(loader->arena, MsGraphDiag, n + has_last == 0 ? 1 : n + has_last);
  if (n > 0) __builtin_memcpy(out->diagnostics, loader->diagnostics.ptr, n * sizeof(MsGraphDiag));
  if (has_last) out->diagnostics[n] = last;
}

static void fail_error(MsArena *arena, MsSpan filename, const MsProjectError *error, MsGraph *out) {
  const MsGraphDiag diag = error->kind == MS_PERR_MANIFEST
                               ? resolution(error->file, error->position, error->code, error->message)
                               : resolution(filename, start_pos(), error->code, ms_project_explain(arena, error, (MsSpan){0}, true));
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
    graph_diag_list_push(&loader->diagnostics, resolution(file, start_pos(), error.code, ms_project_error_text(loader->arena, &error)));
  } else if (!visit(loader, canonical, &index, &out_diag, &err_text, &is_diag)) {
    graph_diag_list_push(&loader->diagnostics, failure_diag(loader, &out_diag, err_text, is_diag, file, start_pos()));
  }
}

static bool widen_for_extras(Loader *loader, MsSpan filename, const MsLoadOptions *options, bool is_manifest,
                             MsSpanList *files, MsGraph *out) {
  if (options == NULL || options->extra_count == 0 || is_manifest) return true;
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
    while (!ms_project_path_inside(loader->root, ms_path_parent(real)) && step_parent(&loader->root)) {}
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
  if (!widen_for_extras(loader, filename, options, is_manifest, &extras, out)) return;
  if (target.len != 0) {
    if (!ms_project_source_path(loader->arena, loader->root, target, loader->overlay, &entry, &error)) {
      ms_span_list_free(&extras);
      fail_error(loader->arena, filename, &error, out);
      return;
    }
    loader->entry_canonical = entry;
    if (!visit(loader, entry, &index, &out_diag, &err_text, &is_diag)) {
      ms_span_list_free(&extras);
      fail_diags(loader, out, failure_diag(loader, &out_diag, err_text, is_diag, filename, start_pos()), true);
      return;
    }
  }
  for (size_t i = 0; i < extras.len; i++) add_discovered(loader, extras.ptr[i]);
  ms_span_list_free(&extras);
  const bool tests = options != NULL && options->tests, sources = options != NULL && options->project_sources;
  if (is_manifest && (target.len == 0 || tests || sources)) {
    MsSpanList files = {0};
    if (!ms_project_discover(loader->arena, loader->manifest->root, loader->manifest->source,
                             target.len == 0 || sources, &files, &error)) {
      const MsSpan message = error.kind == MS_PERR_PATH ? ms_project_explain(loader->arena, &error, (MsSpan){0}, true)
                                                        : ms_project_error_text(loader->arena, &error);
      graph_diag_list_push(&loader->diagnostics, resolution(loader->manifest->file, start_pos(), error.code, message));
    }
    for (size_t i = 0; i < files.len; i++) add_discovered(loader, files.ptr[i]);
    ms_span_list_free(&files);
  }
  fail_diags(loader, out, (MsGraphDiag){0}, false);
  out->count = loader->modules.len;
  out->modules = MS_PROJECT_DUP(MsGraphModule, loader->arena, loader->modules.ptr, loader->modules.len);
  for (size_t i = 0; i < loader->modules.len; i++) out->deferred_parse = out->deferred_parse || out->modules[i].deferred_parse;
  out->entry = index == MS_NO_MODULE ? (MsSpan){0} : out->modules[index].name;
}

void ms_project_load(MsArena *arena, MsNames *names, MsSpan filename, const MsLoadOptions *options, MsGraph *out) {
  *out = (MsGraph){.lint = ms_lint_config_default(), .partial = options == NULL ? NULL : options->partial};
  MsProjectError error = {0};
  MsSpan absolute = {0}, root = {0}, man_path = {0};
  MsManifest manifest = {0};
  if (!ms_project_absolute_path(arena, filename, &absolute, &error) ||
      !ms_project_real_parent(arena, absolute, &root, &error)) {
    fail_error(arena, filename, &error, out);
    return;
  }
  const bool is_manifest = ms_span_is_text(ms_path_file_name(absolute), "ms.toml");
  man_path = absolute;
  const bool governed = is_manifest || ms_project_enclosing_manifest(arena, root, &man_path);
  if (governed && (!ms_manifest_read(arena, man_path, &manifest, &error) || !package_attach(arena, &manifest, &error))) {
    out->source_root = manifest.root;
    fail_error(arena, error.kind == MS_PERR_MESSAGE && manifest.file.len != 0 ? manifest.file : filename, &error, out);
    ms_manifest_free(&manifest);
    return;
  }
  if (options != NULL && options->sources != NULL && names != &options->sources->names) {
    ms_fatal(MS_FATAL_INVARIANT, "a load with kept sources must use their names");
  }
  Loader loader = {.arena = arena, .names = names, .overlay = options == NULL ? NULL : options->overlay,
                   .sources = options == NULL ? NULL : options->sources,
                   .manifest = governed ? &manifest : NULL, .root = governed ? manifest.root : root,
                   .partial = options == NULL ? NULL : options->partial,
                   .recover = options != NULL && options->recover && options->partial != NULL,
                   .imports_only = options != NULL && options->imports_only,
                   .entry_std_name = options == NULL ? (MsSpan){0} : options->entry_std_name};
  out->source_root = loader.root;
  if (is_manifest) {
    out->project_root = manifest.root;
    out->configuration = manifest.configuration;
    out->library = manifest.entry.len == 0;
    out->manifest_file = manifest.file;
    out->manifest_position = manifest.location;
    out->lint = manifest.lint;
    if (manifest.lint.rule_count > 0) {
      MsLintSetting *rules = MS_ARENA_NEW_ARRAY(arena, MsLintSetting, manifest.lint.rule_count);
      memcpy(rules, manifest.lint.rules, manifest.lint.rule_count * sizeof *rules);
      out->lint.rules = rules;
    }
    if (manifest.lint.banned_count > 0) {
      MsLintBanned *banned = MS_ARENA_NEW_ARRAY(arena, MsLintBanned, manifest.lint.banned_count);
      memcpy(banned, manifest.lint.banned, manifest.lint.banned_count * sizeof *banned);
      out->lint.banned = banned;
    }
    if (manifest.link_files.len > 0) {
      MsSpan *files = MS_ARENA_NEW_ARRAY(arena, MsSpan, manifest.link_files.len);
      for (size_t i = 0; i < manifest.link_files.len; i++) files[i] = manifest.link_files.ptr[i].path;
      out->link_files = files;
      out->link_count = manifest.link_files.len;
    }
  }
  if (governed) {
    out->package_count = manifest.npackages;
    out->packages = MS_ARENA_NEW_ARRAY(arena, MsGraphPackage, manifest.npackages == 0 ? 1 : manifest.npackages);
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
  if (!graph->deferred_parse) return;
  Loader loader = {.arena = arena, .names = names, .partial = graph->partial};
  for (size_t i = 0; i < graph->count; i++) {
    MsGraphModule *m = &graph->modules[i];
    if (!m->deferred_parse) continue;
    MsModule full = {0};
    MsGraphDiag out_diag = {0};
    bool is_diag = false;
    if (!parse_source(&loader, m->name, m->file, &full, &out_diag, &is_diag)) {
      fail_diags(&loader, graph, out_diag, true);
      graph->deferred_parse = false;
      graph_diag_list_free(&loader.diagnostics);
      return;
    }
    if (full.nimports != m->syntax.nimports) ms_fatal(MS_FATAL_INVARIANT, "deferred parse import count mismatch");
    m->syntax = full;
    m->deferred_parse = false;
  }
  graph->deferred_parse = false;
  graph_diag_list_free(&loader.diagnostics);
}
