/* compiler/project/resolve.c: local import paths to canonical files inside the project root, and [embed] modules. */
#include <errno.h>

#include "base/alloc.h"
#include "base/dir.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/sort.h"
#include "base/utf8.h"
#include "compiler/project/project_internal.h"

enum { OS_ENOENT = 2, OS_EACCES = 13, OS_ENOTDIR = 20, MAX_FILE_MIB = 16, MAX_TOTAL_MIB = 64, MIB = 1024 * 1024 };

static bool message(MsArena *arena, MsProjectError *error, MsStrBuild *text) {
  ms_project_error_message(error, ms_message_take_builder(arena, text));
  return false;
}

static bool fail_text(MsArena *arena, MsProjectError *error, const char *text) {
  ms_project_error_message(error, ms_arena_copy(arena, ms_span_of_text(text)));
  return false;
}

static MsSpan directory_of(MsSpan path) {
  const MsSpan parent = ms_path_parent(path);
  return parent.len == 0 && ms_path_is_absolute(path) ? ms_span_of_text("/") : parent;
}

static bool last_element_is_name(MsSpan path) {
  const MsSpan last = ms_path_file_name(path);
  return last.len != 0 && !ms_span_is_text(last, ".") && !ms_span_is_text(last, "..");
}

static bool relative_target(MsArena *arena, MsSpan importer, MsSpan path, MsSpan *target,
                            MsProjectError *error) {
  MsStrBuild text = ms_strbuild_new();
  if (!last_element_is_name(path)) {
    ms_strbuild_append_text(&text, "import path \"");
    ms_strbuild_append(&text, path);
    ms_strbuild_append_text(&text, "\" names a directory, not a module; end it with a file such as \"./name.ms\"");
    return message(arena, error, &text);
  }
  const MsSpan ext = ms_path_ext(path);
  if (!ms_span_is_text(ext, ".ms")) {
    ms_strbuild_append_text(&text, "import path requires .ms extension; write \"");
    ms_strbuild_append(&text, ms_span_of(path.ptr, path.len - ext.len));
    ms_strbuild_append_text(&text, ".ms\"");
    return message(arena, error, &text);
  }
  MsStrBuild joined = ms_strbuild_new();
  ms_path_append_joined(&joined, directory_of(importer), path);
  ms_path_clean(&text, ms_strbuild_span(&joined));
  ms_strbuild_free(&joined);
  *target = ms_message_take_builder(arena, &text);
  return true;
}

/* The declared alias names (aliases and dependencies), each once, in byte order. */
static size_t declared_names(MsArena *arena, const MsManifest *manifest, MsSpan **names) {
  const size_t total = manifest == NULL ? 0 : manifest->aliases.len + manifest->deps.len;
  MsSpan *all = MS_ARENA_NEW_ARRAY(arena, MsSpan, total + 1);
  size_t count = 0;
  for (size_t i = 0; i < total; i++) {
    const MsSpan name = i < manifest->aliases.len ? manifest->aliases.ptr[i].name
                                                  : manifest->deps.ptr[i - manifest->aliases.len].name;
    if (!ms_project_span_in(all, count, name)) {
      all[count++] = name;
    }
  }
  for (size_t i = 1; i < count; i++) {
    for (size_t j = i; j > 0 && ms_span_compare(all[j], all[j - 1]) < 0; j--) {
      const MsSpan swap = all[j];
      all[j] = all[j - 1];
      all[j - 1] = swap;
    }
  }
  *names = all;
  return count;
}

static bool unknown_alias(MsArena *arena, const MsManifest *manifest, MsSpan alias, MsProjectError *error) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "unknown import alias ");
  ms_strbuild_append(&text, alias);
  MsSpan *names = NULL;
  const size_t count = declared_names(arena, manifest, &names);
  if (count == 0) {
    ms_strbuild_append_text(&text, "; this project declares none, so add one under [aliases] in ms.toml, e.g. "
                                   "\"@lib\" = \"./src/lib\" (use @std/... for the standard library)");
    return message(arena, error, &text);
  }
  ms_strbuild_append_text(&text, "; declared aliases: ");
  for (size_t i = 0; i < count; i++) {
    ms_strbuild_append_text(&text, i == 0 ? "" : ", ");
    ms_strbuild_append(&text, names[i]);
  }
  return message(arena, error, &text);
}

/* `target` for alias `alias` naming `base`: a directory takes `/<file>.ms`, a file takes nothing. */
static bool alias_target(MsArena *arena, MsSpan alias, MsSpan base, MsSpan remainder, MsSpan *target,
                         MsProjectError *error) {
  MsStrBuild text = ms_strbuild_new();
  if (ms_dir_exists(base)) {
    if (remainder.len == 0 || !ms_span_is_text(ms_path_ext(remainder), ".ms")) {
      ms_strbuild_append_text(&text, "directory alias requires a .ms path; write \"");
      ms_strbuild_append(&text, alias);
      ms_strbuild_append_text(&text, "/<file>.ms\"");
      return message(arena, error, &text);
    }
    ms_path_append_joined(&text, base, remainder);
    MsStrBuild cleaned = ms_strbuild_new();
    ms_path_clean(&cleaned, ms_strbuild_span(&text));
    ms_strbuild_free(&text);
    *target = ms_message_take_builder(arena, &cleaned);
    return true;
  }
  if (!ms_file_is_regular(base)) {
    ms_strbuild_free(&text);
    ms_project_error_path(error, "stat", base, OS_ENOENT);
    return false;
  }
  if (remainder.len != 0 || !ms_span_is_text(ms_path_ext(base), ".ms")) {
    ms_strbuild_append_text(&text, "file alias does not accept a suffix; alias ");
    ms_strbuild_append(&text, alias);
    ms_strbuild_append_text(&text, " names one file, so import it as \"");
    ms_strbuild_append(&text, alias);
    ms_strbuild_append_text(&text, "\" alone");
    return message(arena, error, &text);
  }
  ms_strbuild_free(&text);
  *target = base;
  return true;
}

static bool alias_import(MsArena *arena, const MsManifest *manifest, MsSpan path, MsSpan *target,
                         MsProjectError *error) {
  MsSpan alias = path;
  MsSpan remainder = {0};
  size_t slash = 0;
  if (ms_span_find(path, ms_span_of_text("/"), &slash)) {
    alias = ms_span_of(path.ptr, slash);
    remainder = ms_span_of(path.ptr + slash + 1, path.len - slash - 1);
  }
  MsSpan base = {0};
  if (manifest != NULL && ms_manifest_find(&manifest->embeds, alias, &base)) {
    if (remainder.len == 0) {
      *target = ms_project_embed_module_path(arena, manifest->root, alias);
      return true;
    }
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "embed ");
    ms_strbuild_append(&text, alias);
    ms_strbuild_append_text(&text, " names a generated module, so import it as \"");
    ms_strbuild_append(&text, alias);
    ms_strbuild_append_text(&text, "\" alone");
    return message(arena, error, &text);
  }
  if (manifest == NULL ||
      !(ms_manifest_find(&manifest->aliases, alias, &base) || ms_manifest_find(&manifest->deps, alias, &base))) {
    return unknown_alias(arena, manifest, alias, error);
  }
  return alias_target(arena, alias, base, remainder, target, error);
}

static bool bare_error(MsArena *arena, MsSpan path, MsProjectError *error) {
  const bool placeholder = path.len == 0 || ms_span_is_text(path, ".") || ms_span_is_text(path, "..");
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "imports require a relative path or alias; write \"./");
  ms_strbuild_append(&text, placeholder ? ms_span_of_text("name.ms") : path);
  ms_strbuild_append_text(&text, "\" for a file next to this one, \"@std/name.ms\" for the standard library, "
                                 "or declare an alias under [aliases] in ms.toml");
  return message(arena, error, &text);
}

/* The path an import `path` written in `importer` names, before symbolic links are resolved. `manifest` holds
 * the aliases and embeds, or is NULL for a standalone file. */
static bool ms_project_import_target(MsArena *arena, const MsManifest *manifest, MsSpan importer, MsSpan path,
                                     MsSpan *target, MsProjectError *error) {
  size_t at = 0;
  if (ms_span_find(path, ms_span_of_text("\\"), &at)) {
    return fail_text(arena, error,
                     "import paths use / separators; write \"./dir/file.ms\" instead of backslashes");
  }
  if (ms_span_starts_with_text(path, "./") || ms_span_starts_with_text(path, "../")) {
    return relative_target(arena, importer, path, target, error);
  }
  if (ms_span_starts_with_text(path, "@")) {
    return alias_import(arena, manifest, path, target, error);
  }
  if (ms_span_starts_with_text(path, "/")) {
    return fail_text(arena, error,
                     "absolute import paths are not supported; write a relative path such as \"../name.ms\" "
                     "from this file, or declare an alias under [aliases] in ms.toml");
  }
  return bare_error(arena, path, error);
}

/* The first component of `path` that does not exist, as a prefix of it. */
static MsSpan missing_prefix(MsSpan path) {
  for (size_t end = 1; end <= path.len; end++) {
    if (end != path.len && path.ptr[end] != '/') {
      continue;
    }
    MsString real = ms_string_empty();
    const MsSpan prefix = ms_span_of(path.ptr, end);
    if (ms_file_real_path(prefix, &real)) {
      ms_string_release(&real);
      continue;
    }
    return prefix;
  }
  return path;
}

static void real_path_error(MsArena *arena, MsSpan path, int os_error, MsProjectError *error) {
  if (os_error == OS_ENOTDIR) {
    ms_project_error_path(error, "lstat", path, os_error);
    return;
  }
  const MsSpan named = os_error == OS_ENOENT ? missing_prefix(path) : path;
  ms_project_error_path(error, "lstat", ms_arena_copy(arena, named), os_error);
}

static bool overlay_has(const MsOverlay *overlay, MsSpan path) {
  for (size_t i = 0; overlay != NULL && i < overlay->count; i++) {
    if (ms_span_equal(overlay->files[i].path, path)) {
      return true;
    }
  }
  return false;
}

/* A file the overlay holds that is not on disk lies beneath an existing directory. */
static bool overlay_path(MsArena *arena, MsSpan path, const MsOverlay *overlay, MsSpan *canonical) {
  MsString parent = ms_string_empty();
  if (!ms_file_real_path(directory_of(path), &parent)) {
    return false;
  }
  *canonical = ms_project_join(arena, ms_string_span(&parent), ms_path_file_name(path));
  ms_string_release(&parent);
  return overlay_has(overlay, path) || overlay_has(overlay, *canonical);
}

static bool escapes_root(MsArena *arena, MsSpan root, MsSpan canonical, MsSpan path, MsProjectError *error) {
  MsStrBuild relative = ms_strbuild_new();
  const bool inside = ms_path_relative(&relative, root, canonical) && !ms_path_escapes(ms_strbuild_span(&relative));
  ms_strbuild_free(&relative);
  if (inside) {
    return false;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "path escapes project root: ");
  ms_strbuild_append(&text, path);
  ms_strbuild_append_text(&text, "; keep imported files inside the directory containing ms.toml (or the entry "
                                 "file's directory)");
  (void)message(arena, error, &text);
  return true;
}

bool ms_project_source_path(MsArena *arena, MsSpan root, MsSpan path, const MsOverlay *overlay,
                            MsSpan *canonical, MsProjectError *error) {
  const MsSpan full = ms_path_is_absolute(path) ? path : ms_project_join(arena, root, path);
  if (!ms_project_real_path(arena, full, canonical, NULL)) {
    const int os_error = errno;
    const bool absent = os_error == OS_ENOENT && overlay != NULL && overlay->count != 0;
    if (!absent || !overlay_path(arena, full, overlay, canonical)) {
      real_path_error(arena, full, os_error, error);
      return false;
    }
  }
  return !escapes_root(arena, root, *canonical, full, error);
}

static MsSpan relative_to_cwd(MsArena *arena, MsSpan path) {
  MsString cwd = ms_string_empty();
  if (!ms_dir_current(&cwd)) {
    return path;
  }
  MsStrBuild relative = ms_strbuild_new();
  const bool inside = ms_path_relative(&relative, ms_string_span(&cwd), path) &&
                      !ms_path_escapes(ms_strbuild_span(&relative));
  ms_string_release(&cwd);
  if (!inside) {
    ms_strbuild_free(&relative);
    return path;
  }
  return ms_message_take_builder(arena, &relative);
}

static MsSpan explain(MsArena *arena, const MsProjectError *error, MsSpan import_path, bool relative) {
  if (error->kind != MS_PERR_PATH) {
    return ms_project_error_text(arena, error);
  }
  const MsSpan name = relative ? relative_to_cwd(arena, error->path) : error->path;
  MsStrBuild text = ms_strbuild_new();
  if (error->os_error == OS_ENOENT && import_path.len != 0) {
    ms_strbuild_append_text(&text, "cannot find module ");
    ms_strbuild_append(&text, import_path);
    ms_strbuild_append_text(&text, " (looked for ");
    ms_strbuild_append(&text, name);
    ms_strbuild_append_text(&text, "); check the spelling, make sure the file exists, and that the path is "
                                   "relative to the importing file");
  } else if (error->os_error == OS_ENOENT) {
    ms_strbuild_append_text(&text, "file not found: ");
    ms_strbuild_append(&text, name);
    ms_strbuild_append_text(&text, "; check the path, pass a .ms file or a project ms.toml, and run from the "
                                   "directory that contains it");
  } else if (error->os_error == OS_EACCES) {
    ms_strbuild_append_text(&text, "permission denied reading ");
    ms_strbuild_append(&text, name);
    ms_strbuild_append_text(&text, "; make the file readable");
  } else {
    ms_strbuild_free(&text);
    return ms_project_error_text(arena, error);
  }
  return ms_message_take_builder(arena, &text);
}

MsSpan ms_project_explain(MsArena *arena, const MsProjectError *error, MsSpan import_path) {
  return explain(arena, error, import_path, true);
}

MsSpan ms_project_explain_absolute(MsArena *arena, const MsProjectError *error, MsSpan import_path) {
  return explain(arena, error, import_path, false);
}

/* The directory an import may not leave: the package holding `target` for an `@` import, otherwise the importer's own
 * project or package. */
static MsSpan confinement_root(const MsManifest *manifest, MsSpan root, MsSpan importer, MsSpan path, MsSpan target) {
  const MsPackage *own = ms_manifest_package_of(manifest, importer);
  const MsSpan own_root = own == NULL ? root : own->root;
  if (!ms_span_starts_with_text(path, "@")) {
    return own_root;
  }
  const MsPackage *holder = ms_manifest_package_of(manifest, target);
  return holder == NULL ? own_root : holder->root;
}

#if defined(_WIN32)
#define TARGET_OS "windows"
#define TARGET_FAMILY NULL
#elif defined(__APPLE__)
#define TARGET_OS "macos"
#define TARGET_FAMILY "posix"
#else
#define TARGET_OS "linux"
#define TARGET_FAMILY "posix"
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
#define TARGET_ARCH "arm64"
#else
#define TARGET_ARCH "amd64"
#endif

/* `dir/name.ms` with `suffix` before the extension, when that file exists. */
static bool suffixed_file(MsArena *arena, MsSpan target, const char *suffix, MsSpan *found) {
  const MsSpan extension = ms_span_of_text(".ms");
  if (target.len <= extension.len || !ms_span_equal(ms_span_of(target.ptr + target.len - extension.len, extension.len), extension)) {
    return false;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, ms_span_of(target.ptr, target.len - extension.len));
  ms_strbuild_append_byte(&text, '_');
  ms_strbuild_append_text(&text, suffix);
  ms_strbuild_append(&text, extension);
  const MsSpan candidate = ms_message_take_builder(arena, &text);
  if (!ms_file_is_regular(candidate)) {
    return false;
  }
  *found = candidate;
  return true;
}

size_t ms_target_suffixes(const char *suffixes[3]) {
  size_t count = 0;
  suffixes[count++] = TARGET_OS "_" TARGET_ARCH;
  suffixes[count++] = TARGET_OS;
  if (TARGET_FAMILY != NULL) {
    suffixes[count++] = TARGET_FAMILY;
  }
  return count;
}

/* The module an import of `target` loads on this target: `name_<os>_<arch>.ms`, `name_<os>.ms`, `name_posix.ms`
 * (Linux and macOS), then `name.ms` itself, whichever exists first. A module with no suffixed file is unchanged. */
static MsSpan target_file(MsArena *arena, MsSpan root, MsSpan original) {
  const MsSpan target = ms_path_is_absolute(original) ? original : ms_project_join(arena, root, original);
  MsSpan found = {0};
  const char *suffixes[3];
  const size_t count = ms_target_suffixes(suffixes);
  for (size_t index = 0; index < count; index++) {
    if (suffixed_file(arena, target, suffixes[index], &found)) {
      return found;
    }
  }
  return original;
}

bool ms_project_resolve_in(MsArena *arena, const MsManifest *manifest, MsSpan root, const MsOverlay *overlay,
                           MsSpan importer, MsSpan path, MsSpan *canonical, MsProjectError *error) {
  MsSpan target = {0};
  if (!ms_project_import_target(arena, ms_manifest_scope(manifest, importer), importer, path, &target, error)) {
    return false;
  }
  MsSpan name = {0};
  MsSpan directory = {0};
  if (ms_project_embed_of(arena, manifest, target, &name, &directory)) {
    *canonical = target; /* generated on load: no file exists to canonicalise */
    return true;
  }
  const MsSpan base = confinement_root(manifest, root, importer, path, target);
  return ms_project_source_path(arena, base, target_file(arena, base, target), overlay, canonical, error);
}

/* ---- [embed] generated modules ---- */

static const char PRELUDE[] =
    "import (\n"
    "\tBytes from \"@std/bytes.ms\",\n"
    "\tEmbeddedTree, embedded_tree, msstd_embed_bytes from \"@std/os/tree.ms\",\n"
    ")\n"
    "// Generated from an [embed] table of ms.toml; edit the files in the directory, not this\n"
    "// module. The compiler places the bytes of each file in the program's read-only data;\n"
    "// making the tree costs one map entry per file, and a read copies only the file asked\n"
    "// for.\n";

typedef struct Found {
  MsSpan path;   /* below the embedded root */
  MsSpan source; /* on disk */
  bool directory;
} Found;

MS_LIST_DEFINE(FoundList, found_list, Found)

typedef struct Walk {
  MsArena *arena;
  FoundList found;
  MsProjectError *error;
} Walk;

static bool walk_failure(Walk *w, MsStrBuild *text) {
  ms_project_error_message(w->error, ms_message_take_builder(w->arena, text));
  return false;
}

static int64_t entry_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const MsDirEntry *x = (const void *)a;
  const MsDirEntry *y = (const void *)b;
  return ms_span_compare(ms_string_span(&x->name), ms_string_span(&y->name));
}

static bool walk_directory(Walk *w, MsSpan root, MsSpan relative);

static bool walk_entry(Walk *w, MsSpan root, MsSpan relative, const MsDirEntry *entry) {
  const MsSpan name = ms_string_span(&entry->name);
  const MsSpan path = relative.len == 0 ? ms_arena_copy(w->arena, name) : ms_project_join(w->arena, relative, name);
  const MsSpan source = ms_project_join(w->arena, root, path);
  MsStrBuild text = ms_strbuild_new();
  if (entry->kind == MS_PATH_SYMLINK) {
    ms_strbuild_append_text(&text, "embedded ");
    ms_strbuild_append(&text, path);
    ms_strbuild_append_text(&text, " is a symbolic link; copy the file into the directory instead, since links are not followed");
    return walk_failure(w, &text);
  }
  if (entry->kind != MS_PATH_FILE && entry->kind != MS_PATH_DIRECTORY) {
    ms_strbuild_append_text(&text, "embedded ");
    ms_strbuild_append(&text, path);
    ms_strbuild_append_text(&text, " is neither a file nor a directory; remove it");
    return walk_failure(w, &text);
  }
  ms_strbuild_free(&text);
  const bool directory = entry->kind == MS_PATH_DIRECTORY;
  found_list_push(&w->found, (Found){.path = path, .source = source, .directory = directory});
  return !directory || walk_directory(w, root, path);
}

static bool walk_directory(Walk *w, MsSpan root, MsSpan relative) {
  const MsSpan directory = relative.len == 0 ? root : ms_project_join(w->arena, root, relative);
  MsDirEntryList entries = {0};
  if (!ms_dir_list(directory, &entries)) {
    ms_project_error_path(w->error, "read directory", directory, errno);
    ms_dir_entries_free(&entries);
    return false;
  }
  ms_sort((uint8_t *)entries.ptr, entries.len, sizeof(MsDirEntry), entry_order, NULL);
  bool ok = true;
  for (size_t i = 0; ok && i < entries.len; i++) {
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    if (!ms_utf8_is_valid(name.ptr, name.len)) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "embedded name in ");
      ms_strbuild_append(&text, directory);
      ms_strbuild_append_text(&text, " is not valid UTF-8; rename it");
      ok = walk_failure(w, &text);
    } else {
      ok = walk_entry(w, root, relative, &entries.ptr[i]);
    }
  }
  ms_dir_entries_free(&entries);
  return ok;
}

static int64_t compare_folded_path(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  const Found *found = (const Found *)(const void *)env;
  const MsSpan a = found[*(const size_t *)(const void *)left].path;
  const MsSpan b = found[*(const size_t *)(const void *)right].path;
  const size_t n = a.len < b.len ? a.len : b.len;
  for (size_t i = 0; i < n; i++) {
    const uint8_t x = a.ptr[i] >= 'A' && a.ptr[i] <= 'Z' ? (uint8_t)(a.ptr[i] + 32) : a.ptr[i];
    const uint8_t y = b.ptr[i] >= 'A' && b.ptr[i] <= 'Z' ? (uint8_t)(b.ptr[i] + 32) : b.ptr[i];
    if (x != y) {
      return x < y ? -1 : 1;
    }
  }
  return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

static bool check_case(Walk *w) {
  if (w->found.len < 2) {
    return true;
  }
  size_t *order = ms_alloc_zeroed(w->found.len * sizeof(size_t));
  for (size_t i = 0; i < w->found.len; i++) {
    order[i] = i;
  }
  ms_sort((uint8_t *)order, w->found.len, sizeof(size_t), compare_folded_path, (uint8_t *)w->found.ptr);
  bool ok = true;
  for (size_t i = 1; i < w->found.len; i++) {
    if (compare_folded_path((uint8_t *)w->found.ptr, (const uint8_t *)&order[i - 1], (const uint8_t *)&order[i]) == 0) {
      const size_t first = order[i - 1] < order[i] ? order[i] : order[i - 1];
      const size_t second = order[i - 1] < order[i] ? order[i - 1] : order[i];
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "embedded ");
      ms_strbuild_append(&text, w->found.ptr[first].path);
      ms_strbuild_append_text(&text, " and ");
      ms_strbuild_append(&text, w->found.ptr[second].path);
      ms_strbuild_append_text(&text, " differ only by letter case; rename one so the program behaves the same on every filesystem");
      ok = walk_failure(w, &text);
      break;
    }
  }
  ms_free(order);
  return ok;
}

static void append_base64(MsStrBuild *out, MsSpan data) {
  static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (size_t at = 0; at < data.len; at += 3) {
    const size_t left = data.len - at;
    const uint32_t n = ((uint32_t)data.ptr[at] << 16) | ((left > 1 ? (uint32_t)data.ptr[at + 1] : 0) << 8) |
                       (left > 2 ? (uint32_t)data.ptr[at + 2] : 0);
    for (size_t i = 0; i < 4; i++) {
      ms_strbuild_append_byte(out, i <= left ? (uint8_t)alphabet[(n >> (18 - 6 * i)) & 63] : '=');
    }
  }
}

static bool append_escaped(MsStrBuild *out, MsSpan text, MsString *refusal) {
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t c = text.ptr[i];
    if (c < 0x20 || c == 0x7f) {
      MsStrBuild msg = ms_strbuild_new();
      ms_strbuild_append_text(&msg, "embedded name \"");
      ms_strbuild_append(&msg, text);
      ms_strbuild_append_text(&msg, "\" has a control character; rename it");
      *refusal = ms_strbuild_finish(&msg);
      return false;
    }
    if (c == '"' || c == '\\') {
      ms_strbuild_append_byte(out, '\\');
    }
    ms_strbuild_append_byte(out, c);
  }
  return true;
}

typedef struct Emit {
  MsStrBuild loads;
  MsStrBuild paths;
  MsStrBuild dirs;
  size_t files, directories;
  uint64_t total;
} Emit;

static bool emit_failure(Walk *w, const char *head, MsSpan name, const char *tail) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, head);
  ms_strbuild_append(&text, name);
  ms_strbuild_append_text(&text, tail);
  return walk_failure(w, &text);
}

static bool emit_file(Walk *w, Emit *emit, const Found *item, MsSpan path_literal, MsSpan name) {
  MsBytes data = {0};
  if (!ms_file_read(item->source, &data)) {
    ms_project_error_path(w->error, "read", item->source, errno);
    return false;
  }
  const bool too_big = data.len > (uint64_t)MAX_FILE_MIB * MIB;
  emit->total += data.len;
  if (too_big || emit->total > (uint64_t)MAX_TOTAL_MIB * MIB) {
    ms_bytes_free(&data);
    return too_big ? emit_failure(w, "embedded ", item->path, " is larger than 16 MiB; keep large data outside the program")
                   : emit_failure(w, "embedded ", name, " holds more than 64 MiB; keep large data outside the program");
  }
  ms_strbuild_printf(&emit->loads, "fn file_%zu() Bytes {\n    return msstd_embed_bytes(\"", emit->files);
  append_base64(&emit->loads, ms_bytes_span(&data));
  ms_strbuild_append_text(&emit->loads, "\")\n}\n\n");
  ms_strbuild_append_text(&emit->paths, emit->files == 0 ? "" : "\\n");
  ms_strbuild_append(&emit->paths, path_literal);
  emit->files++;
  ms_bytes_free(&data);
  return true;
}

static bool emit_item(Walk *w, Emit *emit, const Found *item, MsSpan name) {
  MsStrBuild literal = ms_strbuild_new();
  MsString refusal = ms_string_empty();
  if (!append_escaped(&literal, item->path, &refusal)) {
    ms_strbuild_free(&literal);
    ms_project_error_message(w->error, ms_arena_copy(w->arena, ms_string_span(&refusal)));
    ms_string_release(&refusal);
    return false;
  }
  bool ok = true;
  if (item->directory) {
    ms_strbuild_append_text(&emit->dirs, emit->directories++ == 0 ? "" : "\\n");
    ms_strbuild_append(&emit->dirs, ms_strbuild_span(&literal));
  } else {
    ok = emit_file(w, emit, item, ms_strbuild_span(&literal), name);
  }
  ms_strbuild_free(&literal);
  return ok;
}

enum { DISPATCH_LEAF = 32 };

static void emit_halves(MsStrBuild *out, size_t first, size_t last, size_t depth) {
  if (last - first == 1) {
    for (size_t i = 0; i < depth; i++) {
      ms_strbuild_append_text(out, "    ");
    }
    ms_strbuild_printf(out, "return file_%zu()\n", first);
    return;
  }
  const size_t middle = first + (last - first) / 2;
  for (size_t i = 0; i < depth; i++) {
    ms_strbuild_append_text(out, "    ");
  }
  ms_strbuild_printf(out, "if index < %zu {\n", middle);
  emit_halves(out, first, middle, depth + 1);
  for (size_t i = 0; i < depth; i++) {
    ms_strbuild_append_text(out, "    ");
  }
  ms_strbuild_append_text(out, "}\n");
  emit_halves(out, middle, last, depth);
}

static void emit_load(MsStrBuild *out, size_t first, size_t last) {
  const size_t middle = first + (last - first) / 2;
  if (last - first > DISPATCH_LEAF) {
    emit_load(out, first, middle);
    emit_load(out, middle, last);
  }
  ms_strbuild_printf(out, "fn load_%zu_%zu(index Int) Bytes {\n", first, last);
  if (last - first > DISPATCH_LEAF) {
    ms_strbuild_printf(out, "    if index < %zu {\n        return load_%zu_%zu(index)\n    }\n    return load_%zu_%zu(index)\n}\n\n",
                       middle, first, middle, middle, last);
  } else {
    emit_halves(out, first, last, 1);
    ms_strbuild_append_text(out, "}\n\n");
  }
}

bool ms_project_embed_generate(MsArena *arena, MsSpan name, MsSpan directory, MsSpan *source,
                               MsProjectError *error) {
  Walk walk = {.arena = arena, .error = error};
  Emit emit = {.loads = ms_strbuild_new(), .paths = ms_strbuild_new(), .dirs = ms_strbuild_new()};
  bool ok = walk_directory(&walk, directory, (MsSpan){0}) && check_case(&walk);
  for (size_t i = 0; ok && i < walk.found.len; i++) {
    ok = emit_item(&walk, &emit, &walk.found.ptr[i], name);
  }
  if (ok) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, PRELUDE);
    ms_strbuild_append(&text, ms_strbuild_span(&emit.loads));
    if (emit.files > 0) {
      emit_load(&text, 0, emit.files);
      ms_strbuild_printf(&text, "fn load(index Int) Bytes {\n    return load_0_%zu(index)\n}\n", emit.files);
    } else {
      ms_strbuild_append_text(&text, "fn load(index Int) Bytes {\n    return msstd_embed_bytes(\"\")\n}\n");
    }
    ms_strbuild_append_text(&text, "\nexport fn files() EmbeddedTree {\n"
                                   "    var indexes = Map[String, Int]()\n    var directories = Set[String]()\n"
                                   "    directories.add(\"\")\n");
    if (emit.files > 0) {
      ms_strbuild_append_text(&text, "    var number = 0\n    for path in \"");
      ms_strbuild_append(&text, ms_strbuild_span(&emit.paths));
      ms_strbuild_append_text(&text, "\".split(\"\\n\") {\n        indexes.add(path, number)\n        number += 1\n    }\n");
    }
    if (emit.directories > 0) {
      ms_strbuild_append_text(&text, "    for path in \"");
      ms_strbuild_append(&text, ms_strbuild_span(&emit.dirs));
      ms_strbuild_append_text(&text, "\".split(\"\\n\") {\n        directories.add(path)\n    }\n");
    }
    ms_strbuild_append_text(&text, "    return embedded_tree(indexes, directories, load)\n}\n");
    *source = ms_message_take_builder(arena, &text);
  }
  ms_strbuild_free(&emit.loads);
  ms_strbuild_free(&emit.paths);
  ms_strbuild_free(&emit.dirs);
  found_list_free(&walk.found);
  return ok;
}

MsSpan ms_project_embed_module_path(MsArena *arena, MsSpan root, MsSpan name) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, root);
  ms_strbuild_append_text(&text, "/.ms-embed/");
  ms_strbuild_append(&text, ms_span_of(name.ptr + (name.len > 0 && name.ptr[0] == '@' ? 1 : 0),
                                       name.len - (name.len > 0 && name.ptr[0] == '@' ? 1 : 0)));
  ms_strbuild_append_text(&text, ".ms");
  return ms_message_take_builder(arena, &text);
}

bool ms_project_embed_of(MsArena *arena, const MsManifest *manifest, MsSpan canonical, MsSpan *name,
                         MsSpan *directory) {
  for (size_t i = 0; manifest != NULL && i < manifest->embeds.len; i++) {
    const MsManifestName *embed = &manifest->embeds.ptr[i];
    if (ms_span_equal(ms_project_embed_module_path(arena, manifest->root, embed->name), canonical)) {
      *name = embed->name;
      *directory = embed->target;
      return true;
    }
  }
  return false;
}
