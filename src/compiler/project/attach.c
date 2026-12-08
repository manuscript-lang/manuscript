/* compiler/project/attach.c: workspaces, package effect checks, and attaching locked/workspace packages. */
#include "compiler/project/project_internal.h"

#include <errno.h>

#include "base/dir.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/sha256.h"
#include "base/sort.h"
#include "base/string.h"

/* ---- workspaces ---- */

static bool fail_message(MsProjectError *error, MsSpan message) {
  ms_project_error_message(error, message);
  return false;
}

static bool within(MsSpan root, MsSpan dir) {
  if (!ms_span_starts_with(dir, root)) {
    return false;
  }
  return dir.len == root.len || dir.ptr[root.len] == '/' || (root.len != 0 && root.ptr[root.len - 1] == '/');
}

static MsSpan relative_or(MsArena *arena, MsSpan root, MsSpan dir) {
  MsStrBuild relative = ms_strbuild_new();
  if (!ms_path_relative(&relative, root, dir) || ms_span_is_text(ms_strbuild_span(&relative), ".")) {
    ms_strbuild_free(&relative);
    return dir;
  }
  return ms_message_take_builder(arena, &relative);
}

static bool member_error(MsArena *arena, MsProjectError *error, MsSpan pattern, const char *why) {
  return fail_message(error, ms_message_format(arena,
                                               "workspace member %S %s; write a directory below the workspace root "
                                               "such as \"app\" or \"libs/*\"",
                                               ms_project_quote(arena, pattern), why));
}

static bool wildcard_members(MsArena *arena, MsSpan root, MsSpan parent, MsSpanList *dirs, MsProjectError *error) {
  MsDirEntryList entries = {0};
  if (!ms_dir_list(parent, &entries)) {
    ms_project_error_path(error, "read directory", parent, errno);
    return false;
  }
  MsSpanList children = {0};
  for (size_t i = 0; i < entries.len; i++) {
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    const MsSpan path = ms_project_join(arena, parent, name);
    MsSpan real = {0};
    if (name.len == 0 || name.ptr[0] == '.' ||
        !ms_file_is_regular(ms_project_join(arena, path, ms_span_of_text("ms.toml")))) {
      continue;
    }
    if (!ms_project_real_path(arena, path, &real, error)) {
      ms_span_list_free(&children);
      ms_dir_entries_free(&entries);
      return false;
    }
    if (within(root, real)) {
      ms_span_list_push(&children, real);
    }
  }
  ms_dir_entries_free(&entries);
  if (children.len > 1) {
    ms_sort((uint8_t *)children.ptr, children.len, sizeof(MsSpan), ms_sort_compare_spans, NULL);
  }
  for (size_t i = 0; i < children.len; i++) {
    ms_span_list_push(dirs, children.ptr[i]);
  }
  ms_span_list_free(&children);
  return true;
}

static bool expand_member(MsArena *arena, MsSpan root, MsSpan pattern, MsSpanList *dirs, MsProjectError *error) {
  const bool wildcard = ms_span_ends_with_text(pattern, "/*");
  const MsSpan base = wildcard ? ms_span_of(pattern.ptr, pattern.len - 2) : pattern;
  bool star = false;
  for (size_t i = 0; i < base.len; i++) {
    star = star || base.ptr[i] == '*';
  }
  if (base.len == 0 || ms_path_is_absolute(base) || ms_path_escapes(base) || star) {
    return member_error(arena, error, pattern, "is not a relative directory inside the workspace");
  }
  MsSpan parent = {0};
  if (!ms_project_real_path(arena, ms_project_join(arena, root, base), &parent, NULL)) {
    return member_error(arena, error, pattern, "does not exist");
  }
  if (!within(root, parent)) {
    return member_error(arena, error, pattern, "leaves the workspace root");
  }
  if (!wildcard) {
    ms_span_list_push(dirs, parent);
    return true;
  }
  return wildcard_members(arena, root, parent, dirs, error);
}

static bool listed(const WorkspaceMemberList *members, MsSpan dir) {
  for (size_t i = 0; i < members->len; i++) {
    if (ms_span_equal(members->ptr[i].root, dir)) {
      return true;
    }
  }
  return false;
}

static bool read_member(MsArena *arena, MsSpan root, MsSpan dir, const WorkspaceMemberList *seen, MsManifest *project,
                        MsProjectError *error) {
  MsProjectError cause = {0};
  const MsSpan shown = relative_or(arena, root, dir);
  if (!ms_manifest_read(arena, ms_project_join(arena, dir, ms_span_of_text("ms.toml")), project, &cause)) {
    return fail_message(error, ms_message_format(arena, "workspace member %S: %S", shown,
                                                 ms_project_error_text(arena, &cause)));
  }
  if (!ms_span_equal(dir, root) && ms_file_is_regular(ms_project_join(arena, dir, ms_span_of_text("ms.lock")))) {
    return fail_message(error, ms_message_format(arena,
                                                 "workspace member %S has its own ms.lock, which is never read; the "
                                                 "workspace keeps one ms.lock at %S, so delete the member's",
                                                 shown, root));
  }
  if (project->name.len == 0) {
    return fail_message(error, ms_message_format(arena,
                                                 "workspace member %S has no [project]; a member is a project with a "
                                                 "name and source",
                                                 shown));
  }
  for (size_t i = 0; i < seen->len; i++) {
    if (ms_span_equal(seen->ptr[i].name, project->name)) {
      return fail_message(error, ms_message_format(arena,
                                                   "workspace members %S and %S are both named %S; rename one in "
                                                   "[project]",
                                                   relative_or(arena, root, seen->ptr[i].root), shown,
                                                   ms_project_quote(arena, project->name)));
    }
  }
  return true;
}

static bool ms_workspace_read(MsArena *arena, const MsManifest *root_project, MsWorkspace *out, MsProjectError *error) {
  *out = (MsWorkspace){.root = root_project->root};
  MsSpanList dirs = {0};
  if (root_project->name.len != 0) {
    ms_span_list_push(&dirs, root_project->root);
  }
  for (size_t i = 0; i < root_project->members.len; i++) {
    if (!expand_member(arena, root_project->root, root_project->members.ptr[i], &dirs, error)) {
      ms_span_list_free(&dirs);
      return false;
    }
  }
  if (dirs.len == 0) {
    ms_span_list_free(&dirs);
    return fail_message(error, ms_span_of_text("workspace lists no members; name each member directory under "
                                               "[workspace], such as members = [\"app\", \"libs/*\"]"));
  }
  bool ok = true;
  for (size_t i = 0; i < dirs.len && ok; i++) {
    if (listed(&out->members, dirs.ptr[i])) {
      continue;
    }
    MsManifest project = {0};
    ok = read_member(arena, root_project->root, dirs.ptr[i], &out->members, &project, error);
    if (ok) {
      workspace_member_list_push(&out->members, (MsWorkspaceMember){.name = project.name, .root = dirs.ptr[i]});
    }
    ms_manifest_free(&project);
  }
  ms_span_list_free(&dirs);
  return ok;
}

static const MsWorkspaceMember *ms_workspace_member_at(const MsWorkspace *workspace, MsSpan dir) {
  for (size_t i = 0; i < workspace->members.len; i++) {
    if (ms_span_equal(workspace->members.ptr[i].root, dir)) {
      return &workspace->members.ptr[i];
    }
  }
  return NULL;
}

MsSpan ms_workspace_manifest(MsArena *arena, const MsWorkspaceMember *member) {
  return ms_project_join(arena, member->root, ms_span_of_text("ms.toml"));
}

void ms_workspace_free(MsWorkspace *workspace) {
  workspace_member_list_free(&workspace->members);
}

bool ms_workspace_find(MsArena *arena, MsSpan manifest, MsWorkspace *out, bool *found, MsProjectError *error) {
  *found = false;
  MsSpan here = {0};
  if (!ms_project_real_path(arena, ms_path_parent(manifest), &here, error)) {
    return false;
  }
  for (MsSpan dir = here;;) {
    const MsSpan candidate = ms_project_join(arena, dir, ms_span_of_text("ms.toml"));
    MsManifest root = {0};
    MsProjectError unused = {0};
    if (ms_file_is_regular(candidate) && ms_manifest_read(arena, candidate, &root, &unused) && root.is_workspace) {
      MsWorkspace workspace = {0};
      const bool ok = ms_workspace_read(arena, &root, &workspace, error);
      const bool mine = ok && (ms_span_equal(dir, here) || ms_workspace_member_at(&workspace, here) != NULL);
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
    const MsSpan parent = ms_path_parent(dir);
    if (parent.len == 0 || parent.len == dir.len) {
      return true;
    }
    dir = parent;
  }
}

bool ms_workspace_root_members(MsArena *arena, MsSpan manifest, MsWorkspace *out, bool *found, MsProjectError *error) {
  *found = false;
  if (!ms_span_is_text(ms_path_file_name(manifest), "ms.toml") || !ms_file_is_regular(manifest)) {
    return true;
  }
  MsManifest root = {0};
  MsProjectError unused = {0};
  const bool readable = ms_manifest_read(arena, manifest, &root, &unused);
  const bool only_members = readable && root.is_workspace && root.name.len == 0;
  const bool ok = !only_members || ms_workspace_read(arena, &root, out, error);
  *found = only_members && ok;
  ms_manifest_free(&root);
  return ok;
}

/* ---- effect checks ---- */

static bool ms_package_pattern_covers(MsSpan allowed, MsSpan declared) {
  if (ms_span_is_text(allowed, "*") || ms_span_equal(allowed, declared)) {
    return true;
  }
  if (ms_span_ends_with_text(allowed, ".*")) {
    const MsSpan prefix = ms_span_of(allowed.ptr, allowed.len - 2);
    return ms_span_equal(declared, prefix) ||
           (ms_span_starts_with(declared, prefix) && declared.len > prefix.len && declared.ptr[prefix.len] == '.');
  }
  if (ms_span_starts_with_text(allowed, "*.")) {
    const MsSpan suffix = ms_span_of(allowed.ptr + 1, allowed.len - 1);
    size_t at = 0;
    return !ms_span_find(declared, ms_span_of_text("*"), &at) && ms_span_ends_with(declared, suffix);
  }
  return false;
}

static bool ms_package_uncovered(const MsSpan *allowed, size_t nallowed, const MsSpan *declared, size_t ndeclared,
                                 MsSpan *missing) {
  for (size_t i = 0; i < ndeclared; i++) {
    bool covered = false;
    for (size_t j = 0; j < nallowed; j++) {
      covered = covered || ms_package_pattern_covers(allowed[j], declared[i]);
    }
    if (!covered) {
      *missing = declared[i];
      return true;
    }
  }
  return false;
}

static const MsAllowedEffects *allowed_for(const MsManifest *scope, MsSpan alias) {
  for (size_t i = 0; i < scope->allowed_effects.len; i++) {
    if (ms_span_equal(scope->allowed_effects.ptr[i].name, alias)) {
      return &scope->allowed_effects.ptr[i];
    }
  }
  return NULL;
}

static MsSpan debug_list(MsArena *arena, const MsSpan *items, size_t count) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_byte(&text, '[');
  for (size_t i = 0; i < count; i++) {
    ms_strbuild_append_text(&text, i == 0 ? "" : ", ");
    ms_strbuild_append(&text, ms_project_quote(arena, items[i]));
  }
  ms_strbuild_append_byte(&text, ']');
  return ms_message_take_builder(arena, &text);
}

static bool attach_check_effects(MsArena *arena, const MsManifest *scope, MsSpan alias, MsSpan id, MsSpan asker,
                                 const MsManifest *package, MsProjectError *error) {
  const MsSpan prefix = ms_span_of_text("workspace/");
  const MsSpan label = ms_span_starts_with(id, prefix)
                           ? ms_message_format(arena, "workspace member %S", ms_span_of(id.ptr + prefix.len, id.len - prefix.len))
                           : ms_message_format(arena, "package %S", id);
  const MsAllowedEffects *allowed = allowed_for(scope, alias);
  MsSpan missing = {0};
  if (ms_package_uncovered(allowed == NULL ? NULL : allowed->patterns, allowed == NULL ? 0 : allowed->count,
                           package->effects, package->neffects, &missing)) {
    ms_project_error_message(
        error, asker.len == 0
                   ? ms_message_format(arena,
                                       "%S may use %S, which this project does not allow; add `%S = [\"%S\"]` under "
                                       "[effects] in ms.toml if you trust it",
                                       label, missing, alias, missing)
                   : ms_message_format(arena,
                                       "%S may use %S, which %S does not allow for %S; %S would have to allow it "
                                       "under [effects], so ask its author, or require a version of %S that does not "
                                       "use %S",
                                       label, missing, asker, alias, asker, id, missing));
    return false;
  }
  if (asker.len != 0 && ms_package_uncovered(scope->effects, scope->neffects, package->effects, package->neffects,
                                             &missing)) {
    ms_project_error_message(error,
                             ms_message_format(arena,
                                               "%S may use %S, but %S declares only %S; a package cannot hand a "
                                               "dependency effects it does not have itself",
                                               label, missing, asker, debug_list(arena, scope->effects, scope->neffects)));
    return false;
  }
  return true;
}

/* ---- package attaching ---- */

enum { kMaxDepth = 8 };

MS_LIST_DEFINE(PackageList, package_list, MsPackage)
MS_LIST_DEFINE(IdList, id_list, MsSpan)

typedef struct Wiring {
  MsArena *arena;
  MsWorkspace workspace;
  bool in_workspace;
  MsLockList lock;
  MsSpan cache;
  PackageList loaded;
  IdList chain;
  MsProjectError *error;
} Wiring;

static bool fail(Wiring *w, MsSpan message) {
  ms_project_error_message(w->error, message);
  return false;
}

static const MsPackage *loaded_id(const Wiring *w, MsSpan id) {
  for (size_t i = 0; i < w->loaded.len; i++) {
    if (ms_span_equal(w->loaded.ptr[i].id, id)) {
      return &w->loaded.ptr[i];
    }
  }
  return NULL;
}

static bool read_index(Wiring *w, MsSpan hash, MsSpan id, MsPackage *package) {
  const MsSpan path = ms_lock_index_path(w->arena, w->cache, hash);
  MsBytes bytes = {0};
  if (!ms_file_read(path, &bytes)) {
    ms_project_error_path(w->error, "open", path, 2);
    return false;
  }
  const MsSpan text = ms_arena_copy(w->arena, ms_bytes_span(&bytes));
  ms_bytes_free(&bytes);
  if (!ms_span_equal(ms_lock_hash_index(w->arena, text), hash)) {
    return fail(w, ms_message_format(w->arena, "the index of package %S does not match ms.lock; run `ms install` to "
                                               "restore it", id));
  }
  size_t lines = 0;
  for (size_t i = 0; i < text.len; i++) {
    lines += text.ptr[i] == '\n' ? 1 : 0;
  }
  package->files = MS_ARENA_NEW_ARRAY(w->arena, MsPackageFile, lines + 1);
  size_t start = 0;
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] != '\n') {
      continue;
    }
    const MsSpan line = ms_span_of(text.ptr + start, i - start);
    start = i + 1;
    size_t zero = 0;
    while (zero < line.len && line.ptr[zero] != 0) {
      zero++;
    }
    if (zero < line.len) {
      package->files[package->nfiles++] = (MsPackageFile){.path = ms_span_of(line.ptr, zero),
                                                          .hash = ms_span_of(line.ptr + zero + 1, line.len - zero - 1)};
    }
  }
  return true;
}

bool ms_package_verify_file(MsArena *arena, const MsPackage *package, MsSpan relative, MsSpan bytes,
                            MsProjectError *error) {
  if (package->member) {
    return true;
  }
  for (size_t i = 0; i < package->nfiles; i++) {
    if (!ms_span_equal(package->files[i].path, relative)) {
      continue;
    }
    uint8_t digest[MS_SHA256_HEX_LEN];
    ms_sha256_hex(bytes, digest);
    if (ms_span_equal(ms_span_of(digest, sizeof(digest)), package->files[i].hash)) {
      return true;
    }
    ms_project_error_message(error, ms_message_format(arena,
                                                      "%S/%S in the cache does not match ms.lock; run `ms install` "
                                                      "to restore it",
                                                      package->key, relative));
    return false;
  }
  ms_project_error_message(error, ms_message_format(arena,
                                                    "%S/%S is not in the locked package; run `ms install` to "
                                                    "restore it",
                                                    package->key, relative));
  return false;
}

static const MsLockEntry *locked_for(Wiring *w, const MsDependency *dep) {
  const MsSpan repo = ms_lock_repo_key(w->arena, dep->url);
  if (dep->kind != MS_SOURCE_VERSION) {
    const MsSpan id = ms_lock_copy_id(w->arena, dep->url, dep->reference);
    for (size_t i = 0; i < w->lock.len; i++) {
      if (ms_span_equal(w->lock.ptr[i].id, id)) {
        return &w->lock.ptr[i];
      }
    }
    return NULL;
  }
  const MsSpan prefix = ms_message_format(w->arena, "%S@", repo);
  const MsBucket bucket = ms_requirement_bucket(&dep->requirement);
  for (size_t i = 0; i < w->lock.len; i++) {
    MsVersion version = {0};
    if (ms_span_starts_with(w->lock.ptr[i].id, prefix) && ms_lock_entry_version(w->arena, &w->lock.ptr[i], &version) &&
        ms_bucket_equal(ms_version_bucket(&version), bucket) && ms_requirement_matches(&dep->requirement, &version)) {
      return &w->lock.ptr[i];
    }
  }
  return NULL;
}

static bool locked_error(Wiring *w, const MsDependency *dep) {
  return fail(w, ms_message_format(w->arena,
                                   "ms.lock has no copy of %S for %S = %S; run `ms install` to resolve and pin it",
                                   ms_lock_repo_key(w->arena, dep->url), dep->name,
                                   ms_dependency_describe(w->arena, dep)));
}

static bool wire(Wiring *w, MsManifest *scope, MsSpan asker);

static MsManifest *read_package_manifest(Wiring *w, MsSpan id, MsSpan manifest_path) {
  MsManifest *package = MS_ARENA_NEW(w->arena, MsManifest);
  MsProjectError cause = {0};
  if (!ms_manifest_read(w->arena, manifest_path, package, &cause)) {
    fail(w, ms_message_format(w->arena, "package %S: %S", id, ms_project_error_text(w->arena, &cause)));
    return NULL;
  }
  return package;
}

static bool check_copy(Wiring *w, MsSpan id, const MsLockEntry *entry, const MsManifest *package) {
  if (package->embeds.len != 0) {
    return fail(w, ms_message_format(w->arena, "package %S declares [embed]; a package holds source only", id));
  }
  MsSpan url = {0}, ref = {0};
  if (ms_project_split_spec(entry->spec, &url, &ref)) {
    MsSpan message = {0};
    if (!ms_resolve_check_version(w->arena, "package", url, ref, package, &message)) {
      return fail(w, message);
    }
  }
  if (package->path_dependencies.len != 0 || package->is_workspace) {
    return fail(w, ms_message_format(w->arena,
                                     "package %S uses a path dependency or [workspace]; a fetched package depends "
                                     "on urls only",
                                     id));
  }
  return true;
}

static bool load_copy(Wiring *w, MsSpan id, const MsLockEntry *entry, MsPackage *out) {
  const MsSpan directory = ms_project_join(w->arena, w->cache, entry->sha256);
  if (!ms_dir_exists(directory)) {
    return fail(w, ms_message_format(w->arena, "package %S (%S) is not in the cache %S; run `ms install` to download it",
                                     id, entry->spec, directory));
  }
  *out = (MsPackage){.id = id, .key = ms_message_format(w->arena, "@%S", id), .spec = entry->spec};
  if (!read_index(w, entry->sha256, id, out) || !ms_project_real_path(w->arena, directory, &out->root, w->error)) {
    return false;
  }
  const MsSpan manifest_path = ms_project_join(w->arena, out->root, ms_span_of_text("ms.toml"));
  MsBytes bytes = {0};
  if (!ms_file_read(manifest_path, &bytes)) {
    ms_project_error_path(w->error, "open", manifest_path, 2);
    return false;
  }
  const bool verified = ms_package_verify_file(w->arena, out, ms_span_of_text("ms.toml"), ms_bytes_span(&bytes), w->error);
  ms_bytes_free(&bytes);
  out->manifest = verified ? read_package_manifest(w, id, manifest_path) : NULL;
  if (out->manifest == NULL || !check_copy(w, id, entry, out->manifest)) {
    return false;
  }
  id_list_push(&w->chain, id);
  const bool wired = wire(w, out->manifest, id);
  w->chain.len--;
  return wired;
}

static bool load_member(Wiring *w, MsSpan alias, MsSpan directory, MsSpan *id) {
  if (!w->in_workspace) {
    return fail(w, ms_message_format(w->arena,
                                     "%S is a path dependency, but no ancestor ms.toml has [workspace] members "
                                     "listing this project; add a workspace root or use a url dependency",
                                     alias));
  }
  const MsWorkspaceMember *member = ms_workspace_member_at(&w->workspace, directory);
  if (member == NULL) {
    return fail(w, ms_message_format(w->arena,
                                     "%S points at %S, which is not a workspace member; list it under [workspace] "
                                     "members in %S/ms.toml",
                                     alias, directory, w->workspace.root));
  }
  *id = ms_message_format(w->arena, "workspace/%S", member->name);
  if (ms_project_span_in(w->chain.ptr, w->chain.len, *id)) {
    return fail(w, ms_message_format(w->arena,
                                     "workspace member %S depends on itself through %S; members cannot form a "
                                     "cycle",
                                     member->name, alias));
  }
  if (loaded_id(w, *id) != NULL) {
    return true;
  }
  MsPackage package = {.id = *id, .key = ms_message_format(w->arena, "@%S", *id),
                       .spec = ms_message_format(w->arena, "workspace member %S", member->name),
                       .root = member->root, .member = true};
  package.manifest = read_package_manifest(w, *id, ms_workspace_manifest(w->arena, member));
  if (package.manifest == NULL) {
    return false;
  }
  id_list_push(&w->chain, *id);
  const bool wired = wire(w, package.manifest, *id);
  w->chain.len--;
  if (wired) {
    package_list_push(&w->loaded, package);
  }
  return wired;
}

static void add_dep(Wiring *w, MsManifest *scope, MsSpan alias, const MsManifest *package) {
  manifest_name_list_push(&scope->deps, (MsManifestName){.name = alias, .target = package->source});
  (void)w;
}

static bool wire_url(Wiring *w, MsManifest *scope, const MsDependency *dep, MsSpan asker) {
  const MsLockEntry *entry = locked_for(w, dep);
  if (entry == NULL) {
    return locked_error(w, dep);
  }
  if (ms_project_span_in(w->chain.ptr, w->chain.len, entry->id)) {
    return fail(w, ms_message_format(w->arena, "package %S depends on itself", entry->id));
  }
  if (loaded_id(w, entry->id) == NULL) {
    MsPackage package = {0};
    if (!load_copy(w, entry->id, entry, &package)) {
      return false;
    }
    package_list_push(&w->loaded, package);
  }
  const MsPackage *package = loaded_id(w, entry->id);
  if (!attach_check_effects(w->arena, scope, dep->name, entry->id, asker, package->manifest, w->error)) {
    return false;
  }
  add_dep(w, scope, dep->name, package->manifest);
  return true;
}

static bool wire(Wiring *w, MsManifest *scope, MsSpan asker) {
  if (w->chain.len >= kMaxDepth) {
    return fail(w, ms_message_format(w->arena, "packages nest more than %u deep at %S", (unsigned)kMaxDepth, asker));
  }
  for (size_t i = 0; i < scope->dependencies.len; i++) {
    if (!wire_url(w, scope, &scope->dependencies.ptr[i], asker)) {
      return false;
    }
  }
  for (size_t i = 0; i < scope->path_dependencies.len; i++) {
    MsSpan id = {0};
    const MsManifestName *dep = &scope->path_dependencies.ptr[i];
    if (!load_member(w, dep->name, dep->target, &id)) {
      return false;
    }
    const MsPackage *package = loaded_id(w, id);
    if (!attach_check_effects(w->arena, scope, dep->name, id, asker, package->manifest, w->error)) {
      return false;
    }
    add_dep(w, scope, dep->name, package->manifest);
  }
  return true;
}

static bool check_alias_collisions(Wiring *w, const MsManifest *project) {
  for (size_t round = 0; round < 2; round++) {
    const size_t count = round == 0 ? project->dependencies.len : project->path_dependencies.len;
    for (size_t i = 0; i < count; i++) {
      const MsSpan alias = round == 0 ? project->dependencies.ptr[i].name : project->path_dependencies.ptr[i].name;
      if (ms_path_kind(ms_project_join(w->arena, project->root, alias)) != MS_PATH_MISSING) {
        return fail(w, ms_message_format(w->arena,
                                         "the project has a file or directory named %S, which is also a dependency "
                                         "name; rename it, names starting with @ are reserved for packages",
                                         alias));
      }
    }
  }
  return true;
}

static int64_t compare_packages(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  return ms_span_compare(((const MsPackage *)(const void *)a)->id, ((const MsPackage *)(const void *)b)->id);
}

static bool attach_in(Wiring *w, MsManifest *project) {
  MsSpan lock_error = {0};
  const MsSpan manifest_path = ms_project_join(w->arena, project->root, ms_span_of_text("ms.toml"));
  if (!ms_workspace_find(w->arena, manifest_path, &w->workspace, &w->in_workspace, w->error) ||
      !check_alias_collisions(w, project)) {
    return false;
  }
  if (!ms_lock_read(w->arena, w->in_workspace ? w->workspace.root : project->root, &w->lock, &lock_error)) {
    return fail(w, lock_error);
  }
  w->cache = ms_lock_cache_dir(w->arena);
  if (!wire(w, project, (MsSpan){0})) {
    return false;
  }
  ms_sort((uint8_t *)w->loaded.ptr, w->loaded.len, sizeof(MsPackage), compare_packages, NULL);
  project->packages = MS_ARENA_NEW_ARRAY(w->arena, MsPackage, w->loaded.len + 1);
  for (size_t i = 0; i < w->loaded.len; i++) {
    project->packages[i] = w->loaded.ptr[i];
  }
  project->npackages = w->loaded.len;
  return true;
}

bool ms_package_attach(MsArena *arena, MsManifest *project, MsProjectError *error) {
  if (project->dependencies.len == 0 && project->path_dependencies.len == 0) {
    return true;
  }
  Wiring w = {.arena = arena, .error = error};
  const bool ok = attach_in(&w, project);
  package_list_free(&w.loaded);
  id_list_free(&w.chain);
  ms_lock_list_free(&w.lock);
  return ok;
}
