/* compiler/project/project.c: errors, path helpers, CLI targets, discovery, import resolution, and [embed] codegen. */
#include "compiler/project/project_internal.h"

#include <errno.h>

#include "base/chars.h"
#include "base/dir.h"
#include "base/file.h"
#include "base/ostext.h"
#include "base/path.h"
#include "base/utf8.h"

enum { OS_ENOENT = 2, OS_EACCES = 13, OS_ENOTDIR = 20, MAX_FILE_MIB = 16, MAX_TOTAL_MIB = 64, MIB = 1024 * 1024 };

/* ---- errors & shared helpers ---- */

bool ms_project_error_message(MsProjectError *error, MsSpan message) {
  *error = (MsProjectError){.kind = MS_PERR_MESSAGE, .message = message};
  return false;
}

bool ms_project_import_error(MsProjectError *error, MsSpan message) {
  *error = (MsProjectError){.kind = MS_PERR_MESSAGE, .code = MS_CODE(2002, 0), .message = message};
  return false;
}

bool ms_project_error_path(MsProjectError *error, const char *op, MsSpan path, int os_error) {
  if (error != NULL) {
    *error = (MsProjectError){.kind = MS_PERR_PATH, .op = ms_span_of_text(op), .path = path, .os_error = os_error};
  }
  return false;
}

bool ms_project_fail_span(MsSpan *error, MsSpan message) {
  *error = message;
  return false;
}

const void *ms_project_find_key(const void *base, size_t len, size_t stride, MsSpan key) {
  const uint8_t *p = base;
  for (size_t i = 0; i < len; i++, p += stride) {
    MsSpan k;
    __builtin_memcpy(&k, p, sizeof k);
    if (ms_span_equal(k, key)) return p;
  }
  return NULL;
}

void *ms_project_dup(MsArena *arena, const void *src, size_t bytes, size_t align) {
  void *dst = ms_arena_alloc_array(arena, bytes == 0 ? 1 : bytes, align, 1);
  if (bytes > 0) __builtin_memcpy(dst, src, bytes);
  return dst;
}

bool ms_project_read_file(MsArena *arena, MsSpan path, MsSpan *out, MsProjectError *error, int fixed_err) {
  MsBytes bytes = {0};
  if (!ms_file_read(path, &bytes)) {
    return error != NULL && ms_project_error_path(error, "open", path, fixed_err != 0 ? fixed_err : errno);
  }
  *out = ms_arena_copy(arena, ms_bytes_span(&bytes));
  ms_bytes_free(&bytes);
  return true;
}

MsSpan ms_project_error_text(MsArena *arena, const MsProjectError *error) {
  if (error->kind == MS_PERR_NONE) return (MsSpan){0};
  if (error->kind == MS_PERR_MESSAGE) return error->message;
  if (error->kind == MS_PERR_MANIFEST) {
    return ms_message_format(arena, "%S:%u:%u: %S", error->file, (unsigned)error->position.line,
                             (unsigned)error->position.column, error->message);
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, error->op);
  ms_strbuild_append_byte(&text, ' ');
  ms_strbuild_append(&text, error->path);
  ms_strbuild_append_text(&text, ": ");
  const size_t start = ms_strbuild_length(&text);
  ms_os_error_text(error->os_error, &text); /* Go spells an errno in lower case */
  if (ms_strbuild_length(&text) > start) text.bytes.ptr[start] = ms_ascii_to_lower(text.bytes.ptr[start]);
  return ms_message_take_builder(arena, &text);
}

MsSpan ms_project_join(MsArena *arena, MsSpan base, MsSpan name) {
  MsStrBuild path = ms_strbuild_new();
  ms_path_append_joined(&path, base, name);
  return ms_message_take_builder(arena, &path);
}

MsSpan ms_project_join_clean(MsArena *arena, MsSpan base, MsSpan rel) {
  MsStrBuild joined = ms_strbuild_new(), cleaned = ms_strbuild_new();
  ms_path_append_joined(&joined, base, rel);
  ms_path_clean(&cleaned, ms_strbuild_span(&joined));
  ms_strbuild_free(&joined);
  return ms_message_take_builder(arena, &cleaned);
}

bool ms_project_real_path(MsArena *arena, MsSpan path, MsSpan *out, MsProjectError *error) {
  MsString real = ms_string_empty();
  if (!ms_file_real_path(path, &real)) return ms_project_error_path(error, "lstat", path, errno);
  *out = ms_arena_copy(arena, ms_string_span(&real));
  ms_string_release(&real);
  return true;
}

MsSpan ms_project_strip_bom(MsSpan text, size_t *bom) {
  const bool has = text.len >= 3 && text.ptr[0] == 0xEF && text.ptr[1] == 0xBB && text.ptr[2] == 0xBF;
  if (bom != NULL) *bom = has ? 3 : 0;
  return has ? ms_span_of(text.ptr + 3, text.len - 3) : text;
}

bool ms_project_split_byte(MsSpan text, uint8_t sep, MsSpan *before, MsSpan *after) {
  size_t i = 0;
  if (!ms_span_find_byte(text, sep, &i)) return false;
  *before = ms_span_of(text.ptr, i);
  *after = ms_span_of(text.ptr + i + 1, text.len - i - 1);
  return true;
}

MsSpan ms_project_unquote(MsSpan text) {
  while (text.len > 0 && text.ptr[0] == '"') text = ms_span_of(text.ptr + 1, text.len - 1);
  while (text.len > 0 && text.ptr[text.len - 1] == '"') text.len--;
  return text;
}

bool ms_project_has_control(MsSpan text, bool reject_space) {
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] < 0x20 || text.ptr[i] == 0x7f || (reject_space && text.ptr[i] == ' ')) return true;
  }
  return false;
}

bool ms_project_path_within(MsSpan root, MsSpan path) {
  return ms_span_starts_with(path, root) &&
         (path.len == root.len || path.ptr[root.len] == '/' || (root.len != 0 && root.ptr[root.len - 1] == '/'));
}

bool ms_project_path_inside(MsSpan root, MsSpan path) {
  MsStrBuild relative = ms_strbuild_new();
  const bool inside = ms_path_relative(&relative, root, path) && !ms_path_escapes(ms_strbuild_span(&relative));
  ms_strbuild_free(&relative);
  return inside;
}

MsSpan ms_project_relative_or(MsArena *arena, MsSpan base, MsSpan path, bool inside_only, bool keep_dot) {
  MsStrBuild relative = ms_strbuild_new();
  if (!ms_path_relative(&relative, base, path) || (inside_only && ms_path_escapes(ms_strbuild_span(&relative))) ||
      (!keep_dot && ms_span_is_text(ms_strbuild_span(&relative), "."))) {
    ms_strbuild_free(&relative);
    return path;
  }
  return ms_message_take_builder(arena, &relative);
}

bool ms_project_real_parent(MsArena *arena, MsSpan absolute, MsSpan *dir, MsProjectError *error) {
  const MsSpan parent = ms_path_parent(absolute), target = parent.len == 0 ? ms_span_of_text("/") : parent;
  return ms_project_real_path(arena, target, dir, NULL) ||
         (error != NULL && ms_project_error_path(error, "lstat", ms_arena_copy(arena, target), errno));
}

bool ms_project_overlay_find(const MsOverlay *overlay, MsSpan path, MsSpan *text_out) {
  _Static_assert(offsetof(MsOverlayFile, path) == 0, "MsOverlayFile.path must be at offset 0");
  const MsOverlayFile *hit =
      overlay == NULL ? NULL : ms_project_find_key(overlay->files, overlay->count, sizeof(MsOverlayFile), path);
  if (hit == NULL) return false;
  if (text_out != NULL) *text_out = hit->text;
  return true;
}

MsSpan ms_project_join_spans(MsArena *arena, const MsSpan *items, size_t count, const char *sep, bool quote) {
  MsStrBuild text = ms_strbuild_new();
  for (size_t i = 0; i < count; i++) {
    if (i > 0) ms_strbuild_append_text(&text, sep);
    ms_strbuild_append(&text, quote ? ms_project_quote(arena, items[i]) : items[i]);
  }
  return ms_message_take_builder(arena, &text);
}

bool ms_project_enclosing_manifest(MsArena *arena, MsSpan dir, MsSpan *manifest) {
  for (MsSpan current = dir;;) {
    const MsSpan candidate = ms_project_manifest_in(arena, current);
    if (ms_file_is_regular(candidate)) {
      *manifest = candidate;
      return true;
    }
    const MsSpan parent = ms_path_parent(current);
    if (parent.len == 0 || parent.len == current.len) return false;
    current = parent;
  }
}

bool ms_project_span_in(const MsSpan *items, size_t count, MsSpan item) {
  return ms_project_find_key(items, count, sizeof *items, item) != NULL;
}

const MsPackage *ms_manifest_package_of(const MsManifest *manifest, MsSpan path) {
  const MsPackage *best = NULL;
  for (size_t i = 0; manifest != NULL && i < manifest->npackages; i++) {
    const MsSpan root = manifest->packages[i].root;
    if (ms_project_path_within(root, path) && (best == NULL || root.len > best->root.len)) best = &manifest->packages[i];
  }
  return best;
}

static const MsManifest *manifest_scope(const MsManifest *manifest, MsSpan importer) {
  const MsPackage *package = ms_manifest_package_of(manifest, importer);
  return package == NULL ? manifest : package->manifest;
}

bool ms_std_source_listed(MsSpan name) {
  static const char *const SUFFIXES[] = {"posix", "linux", "macos", "windows", "linux_amd64", "linux_arm64",
                                         "macos_amd64", "macos_arm64", "windows_amd64", "windows_arm64"};
  if (ms_span_starts_with_text(name, "internal/")) return false;
  if (!ms_span_ends_with_text(name, ".ms")) return true;
  const MsSpan stem = ms_span_of(name.ptr, name.len - 3);
  for (size_t i = 0; i < MS_COUNT_OF(SUFFIXES); i++) {
    const MsSpan sfx = ms_span_of_text(SUFFIXES[i]);
    if (stem.len > sfx.len + 1 && stem.ptr[stem.len - sfx.len - 1] == '_' && ms_span_ends_with(stem, sfx)) return false;
  }
  return true;
}

bool ms_std_source_find(MsSpan name, MsStdSource *out) {
  size_t lo = 0, hi = 0;
  const MsStdSource *sources = ms_std_sources(&hi);
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    const int cmp = ms_span_compare(sources[mid].name, name);
    if (cmp == 0) {
      *out = sources[mid];
      return true;
    }
    if (cmp < 0) lo = mid + 1;
    else hi = mid;
  }
  return false;
}

void ms_std_path(MsStrBuild *out, MsSpan name) {
  ms_strbuild_clear(out);
  ms_strbuild_append_text(out, "@std/");
  ms_strbuild_append(out, name);
}

MsSpan ms_project_quote(MsArena *arena, MsSpan text) {
  static const char FROM[] = "\"\\\n\r\t\0", TO[] = "\"\\nrt0";
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append_byte(&out, '"');
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    size_t k = 0;
    if (ms_span_find_byte(ms_span_of((const uint8_t *)FROM, 6), b, &k)) {
      ms_strbuild_append_byte(&out, '\\');
      ms_strbuild_append_byte(&out, (uint8_t)TO[k]);
    } else if (b < 0x20 || b == 0x7f) {
      ms_strbuild_append_text(&out, "\\u{");
      ms_strbuild_append_u64_radix(&out, b, 16);
      ms_strbuild_append_byte(&out, '}');
    } else {
      ms_strbuild_append_byte(&out, b);
    }
  }
  ms_strbuild_append_byte(&out, '"');
  return ms_message_take_builder(arena, &out);
}

/* ---- paths, CLI targets & discovery ---- */

bool ms_project_absolute_path(MsArena *arena, MsSpan target, MsSpan *absolute, MsProjectError *error) {
  if (ms_path_is_absolute(target)) {
    MsStrBuild cleaned = ms_strbuild_new();
    ms_path_clean(&cleaned, target);
    *absolute = ms_message_take_builder(arena, &cleaned);
    return true;
  }
  MsString cwd = ms_string_empty();
  if (!ms_dir_current(&cwd)) return ms_project_error_path(error, "getwd", ms_span_of_text("."), errno);
  *absolute = ms_project_join_clean(arena, ms_string_span(&cwd), target);
  ms_string_release(&cwd);
  return true;
}

bool ms_project_format_files(MsArena *arena, MsSpan target, MsSpanList *paths, MsProjectError *error) {
  const bool directory = ms_dir_exists(target), manifest = ms_span_is_text(ms_path_file_name(target), "ms.toml");
  if (!directory && !ms_file_is_regular(target) && !manifest) {
    MsString real = ms_string_empty();
    const int os_error = ms_file_real_path(target, &real) ? 0 : errno;
    ms_string_release(&real);
    return ms_project_error_path(error, "stat", ms_arena_copy(arena, target), os_error);
  }
  if (!directory && !manifest) {
    ms_span_list_push(paths, ms_arena_copy(arena, target));
    return true;
  }
  MsSpan absolute = {0}, root = {0}, source = {0}, entry = {0};
  if (!ms_project_absolute_path(arena, target, &absolute, error)) return false;
  if (directory) {
    if (!ms_project_real_path(arena, absolute, &root, error)) return false;
    source = root;
  } else {
    MsManifest config = {0};
    const bool ok = ms_manifest_read(arena, absolute, &config, error);
    root = config.root;
    source = config.source;
    entry = config.entry;
    ms_manifest_free(&config);
    if (!ok) return false;
  }
  MsSpanList found = {0};
  bool ok = ms_project_discover(arena, root, source, true, &found, error);
  if (ok && entry.len != 0) ms_span_list_push(&found, entry);
  for (size_t i = 0; ok && i < found.len; i++) {
    MsSpan canonical = {0};
    ok = ms_project_source_path(arena, root, found.ptr[i], NULL, &canonical, error);
    if (ok) ms_span_list_push(paths, canonical);
  }
  ms_span_list_free(&found);
  return ok;
}

typedef struct Scan {
  MsArena *arena;
  MsSpan root, source;
  bool include_source;
  MsSpanList *files;
  MsProjectError *error;
} Scan;

static bool is_test_name(MsSpan name) {
  return ms_span_is_text(name, "test.ms") || ms_span_ends_with_text(name, "_test.ms") ||
         ms_span_is_text(name, "bench.ms") || ms_span_ends_with_text(name, "_bench.ms");
}

bool ms_project_skips_name(MsSpan name) {
  return (name.len > 0 && name.ptr[0] == '.') || ms_span_is_text(name, "vendor") ||
         ms_span_is_text(name, "node_modules");
}

static int64_t entry_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const MsDirEntry *x = (const MsDirEntry *)(const void *)a, *y = (const MsDirEntry *)(const void *)b;
  const int cmp = ms_span_compare(ms_string_span(&x->name), ms_string_span(&y->name));
  return cmp != 0 ? cmp : (x->kind == MS_PATH_DIRECTORY) - (y->kind == MS_PATH_DIRECTORY);
}

bool ms_project_dir_list(MsSpan dir, MsDirEntryList *out, MsProjectError *error, const char *op) {
  if (!ms_dir_list(dir, out)) {
    ms_dir_entries_free(out);
    return ms_project_error_path(error, op, dir, errno);
  }
  ms_sort((uint8_t *)out->ptr, out->len, sizeof(MsDirEntry), entry_order, NULL);
  return true;
}

enum { NESTED_DEPTH = 6, NESTED_SHOWN = 4 };

static void collect_nested(MsArena *arena, MsSpan dir, MsSpan prefix, size_t depth, MsSpanList *found) {
  MsDirEntryList entries = {0};
  if (depth > NESTED_DEPTH || !ms_project_dir_list(dir, &entries, NULL, NULL)) return;
  for (size_t i = 0; i < entries.len; i++) {
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    if (entries.ptr[i].kind != MS_PATH_DIRECTORY || ms_project_skips_name(name)) continue;
    const MsSpan path = ms_message_format(arena, "%S/%S", dir, name);
    const MsSpan shown = prefix.len == 0 ? name : ms_message_format(arena, "%S/%S", prefix, name);
    if (ms_file_is_regular(ms_project_manifest_in(arena, path))) {
      ms_span_list_push(found, ms_arena_copy(arena, shown));
    } else {
      collect_nested(arena, path, shown, depth + 1, found);
    }
  }
  ms_dir_entries_free(&entries);
}

MsSpan ms_project_nested_hint(MsArena *arena, MsSpan dir) {
  MsSpanList found = {0};
  collect_nested(arena, dir, (MsSpan){0}, 0, &found);
  if (found.len == 0) return (MsSpan){0};
  const size_t shown = found.len < NESTED_SHOWN ? found.len : NESTED_SHOWN;
  const MsSpan listed = ms_project_join_spans(arena, found.ptr, shown, ", ", false);
  const MsSpan extra =
      found.len > NESTED_SHOWN ? ms_message_format(arena, " and %z more", found.len - NESTED_SHOWN) : (MsSpan){0};
  ms_span_list_free(&found);
  return ms_message_format(arena, "; it holds the projects %S%S, so name one's ms.toml or run the command inside one",
                           listed, extra);
}

static bool walk_entry(Scan *scan, MsSpan scan_root, bool all, MsSpan path, MsSpan name, bool is_dir) {
  if (!is_dir) {
    if ((all && ms_span_is_text(ms_path_ext(name), ".ms")) || is_test_name(name)) ms_span_list_push(scan->files, path);
    return true;
  }
  if ((scan->include_source && !all && ms_span_equal(path, scan->source)) ||
      (!ms_span_equal(path, scan_root) && !ms_span_equal(path, scan->root) &&
       (ms_project_skips_name(name) || ms_file_is_regular(ms_project_manifest_in(scan->arena, path))))) {
    return true;
  }
  MsDirEntryList entries = {0};
  if (!ms_project_dir_list(path, &entries, scan->error, "open")) {
    if (scan->error != NULL) scan->error->path = ms_arena_copy(scan->arena, scan->error->path);
    return false;
  }
  bool ok = true;
  for (size_t i = 0; ok && i < entries.len; i++) {
    const MsDirEntry *e = &entries.ptr[i];
    const MsSpan child = ms_string_span(&e->name), full = ms_project_join(scan->arena, path, child);
    if (e->kind == MS_PATH_SYMLINK && ms_dir_exists(full)) continue;
    if (!ms_utf8_is_valid(child.ptr, child.len)) {
      const bool skip = e->kind == MS_PATH_DIRECTORY ? child.ptr[0] == '.'
                                                     : !(is_test_name(child) || (all && ms_span_ends_with_text(child, ".ms")));
      ok = skip || ms_project_import_failf(scan->arena, scan->error,
                                    "discovered source path \"%S\" is not valid UTF-8; rename the file or directory using valid UTF-8",
                                    full);
      continue;
    }
    ok = walk_entry(scan, scan_root, all, full, ms_arena_copy(scan->arena, child), e->kind == MS_PATH_DIRECTORY);
  }
  ms_dir_entries_free(&entries);
  return ok;
}

static bool scan_tree(Scan *scan, MsSpan root, bool all) {
  const MsPathKind kind = ms_path_kind(root);
  if (kind == MS_PATH_MISSING) return ms_project_error_path(scan->error, "lstat", root, errno == 0 ? 2 : errno);
  return (kind == MS_PATH_SYMLINK && ms_dir_exists(root)) ||
         walk_entry(scan, root, all, root, ms_path_file_name(root), kind == MS_PATH_DIRECTORY);
}

bool ms_project_discover(MsArena *arena, MsSpan root, MsSpan source, bool include_source, MsSpanList *files,
                         MsProjectError *error) {
  MsSpanList found = {0};
  Scan scan = {.arena = arena, .root = root, .source = source, .include_source = include_source,
               .files = &found, .error = error};
  const bool ok = (!include_source || scan_tree(&scan, source, true)) && scan_tree(&scan, root, false);
  ms_project_sort_spans(found.ptr, found.len, sizeof(MsSpan));
  for (size_t i = 0; ok && i < found.len; i++) {
    if (i == 0 || !ms_span_equal(found.ptr[i - 1], found.ptr[i])) ms_span_list_push(files, found.ptr[i]);
  }
  ms_span_list_free(&found);
  return ok;
}

/* ---- import resolution & target suffixes ---- */

static MsSpan project_dir_of(MsSpan path) {
  const MsSpan parent = ms_path_parent(path);
  return parent.len == 0 && ms_path_is_absolute(path) ? ms_span_of_text("/") : parent;
}

static bool relative_target(MsArena *arena, MsSpan importer, MsSpan path, MsSpan *target, MsProjectError *error) {
  const MsSpan last = ms_path_file_name(path);
  if (last.len == 0 || ms_span_is_text(last, ".") || ms_span_is_text(last, "..")) {
    return ms_project_import_failf(arena, error,
                            "import path \"%S\" names a directory, not a module; end it with a file such as \"./name.ms\"",
                            path);
  }
  const MsSpan ext = ms_path_ext(path);
  if (!ms_span_is_text(ext, ".ms")) {
    return ms_project_import_failf(arena, error, "import path requires .ms extension; write \"%S.ms\"",
                            ms_span_of(path.ptr, path.len - ext.len));
  }
  *target = ms_project_join_clean(arena, project_dir_of(importer), path);
  return true;
}

static bool unknown_alias(MsArena *arena, const MsManifest *manifest, MsSpan alias, MsProjectError *error) {
  const size_t total = manifest == NULL ? 0 : manifest->aliases.len + manifest->deps.len;
  MsSpan *names = MS_ARENA_NEW_ARRAY(arena, MsSpan, total + 1);
  size_t count = 0;
  for (size_t i = 0; i < total; i++) {
    const MsSpan name = i < manifest->aliases.len ? manifest->aliases.ptr[i].name
                                                  : manifest->deps.ptr[i - manifest->aliases.len].name;
    if (!ms_project_span_in(names, count, name)) names[count++] = name;
  }
  ms_project_sort_spans(names, count, sizeof(MsSpan));
  if (count == 0) {
    return ms_project_import_failf(arena, error,
                            "unknown import alias %S; this project declares none, so add one under [aliases] in ms.toml, e.g. "
                            "\"@lib\" = \"./src/lib\" (use @std/... for the standard library)",
                            alias);
  }
  return ms_project_import_failf(arena, error, "unknown import alias %S; declared aliases: %S", alias,
                          ms_project_join_spans(arena, names, count, ", ", false));
}

static MsSpan embed_module_path(MsArena *arena, MsSpan root, MsSpan name) {
  const MsSpan tail = name.len > 0 && name.ptr[0] == '@' ? ms_span_of(name.ptr + 1, name.len - 1) : name;
  return ms_message_format(arena, "%S/.ms-embed/%S.ms", root, tail);
}

static bool alias_import(MsArena *arena, const MsManifest *manifest, MsSpan path, MsSpan *target,
                         MsProjectError *error) {
  MsSpan alias = path, remainder = {0}, base = {0};
  (void)ms_project_split_byte(path, '/', &alias, &remainder);
  if (manifest != NULL && ms_manifest_find(&manifest->embeds, alias, &base)) {
    if (remainder.len != 0) {
      return ms_project_import_failf(arena, error, "embed %S names a generated module, so import it as \"%S\" alone",
                              alias, alias);
    }
    *target = embed_module_path(arena, manifest->root, alias);
    return true;
  }
  if (manifest == NULL ||
      !(ms_manifest_find(&manifest->aliases, alias, &base) || ms_manifest_find(&manifest->deps, alias, &base))) {
    return unknown_alias(arena, manifest, alias, error);
  }
  if (ms_dir_exists(base)) {
    if (remainder.len == 0 || !ms_span_is_text(ms_path_ext(remainder), ".ms")) {
      return ms_project_import_failf(arena, error, "directory alias requires a .ms path; write \"%S/<file>.ms\"", alias);
    }
    *target = ms_project_join_clean(arena, base, remainder);
    return true;
  }
  if (!ms_file_is_regular(base)) return ms_project_error_path(error, "stat", base, OS_ENOENT);
  if (remainder.len != 0 || !ms_span_is_text(ms_path_ext(base), ".ms")) {
    return ms_project_import_failf(arena, error,
                            "file alias does not accept a suffix; alias %S names one file, so import it as \"%S\" alone",
                            alias, alias);
  }
  *target = base;
  return true;
}

static bool import_target(MsArena *arena, const MsManifest *manifest, MsSpan importer, MsSpan path, MsSpan *target,
                          MsProjectError *error) {
  if (ms_span_has_byte(path, '\\')) {
    return ms_project_import_error(
        error, ms_span_of_text("import paths use / separators; write \"./dir/file.ms\" instead of backslashes"));
  }
  if (ms_span_starts_with_text(path, "./") || ms_span_starts_with_text(path, "../")) {
    return relative_target(arena, importer, path, target, error);
  }
  if (ms_span_starts_with_text(path, "@")) return alias_import(arena, manifest, path, target, error);
  if (ms_span_starts_with_text(path, "/")) {
    return ms_project_import_error(
        error, ms_span_of_text("absolute import paths are not supported; write a relative path such as \"../name.ms\" "
                               "from this file, or declare an alias under [aliases] in ms.toml"));
  }
  const bool placeholder = path.len == 0 || ms_span_is_text(path, ".") || ms_span_is_text(path, "..");
  return ms_project_import_failf(arena, error,
                          "imports require a relative path or alias; write \"./%S\" for a file next to this one, "
                          "\"@std/name.ms\" for the standard library, or declare an alias under [aliases] in ms.toml",
                          placeholder ? ms_span_of_text("name.ms") : path);
}

static MsSpan missing_prefix(MsSpan path) {
  for (size_t end = 1; end <= path.len; end++) {
    if (end != path.len && path.ptr[end] != '/') continue;
    MsString real = ms_string_empty();
    const MsSpan prefix = ms_span_of(path.ptr, end);
    if (!ms_file_real_path(prefix, &real)) return prefix;
    ms_string_release(&real);
  }
  return path;
}

static bool overlay_path(MsArena *arena, MsSpan path, const MsOverlay *overlay, MsSpan *canonical) {
  MsSpan parent = {0};
  if (!ms_project_real_parent(arena, path, &parent, NULL)) return false;
  *canonical = ms_project_join(arena, parent, ms_path_file_name(path));
  return ms_project_overlay_find(overlay, path, NULL) || ms_project_overlay_find(overlay, *canonical, NULL);
}

bool ms_project_source_path(MsArena *arena, MsSpan root, MsSpan path, const MsOverlay *overlay,
                            MsSpan *canonical, MsProjectError *error) {
  const MsSpan full = ms_path_is_absolute(path) ? path : ms_project_join(arena, root, path);
  if (!ms_project_real_path(arena, full, canonical, NULL)) {
    const int os_error = errno;
    if (!(os_error == OS_ENOENT && overlay != NULL && overlay->count != 0 && overlay_path(arena, full, overlay, canonical))) {
      const MsSpan named = os_error == OS_ENOENT ? missing_prefix(full) : full;
      return ms_project_error_path(error, "lstat", os_error == OS_ENOTDIR ? full : ms_arena_copy(arena, named), os_error);
    }
  }
  if (!ms_project_path_inside(root, *canonical)) {
    return ms_project_import_failf(arena, error,
                            "path escapes project root: %S; keep imported files inside the directory containing ms.toml "
                            "(or the entry file's directory)",
                            full);
  }
  return true;
}

MsSpan ms_project_explain(MsArena *arena, const MsProjectError *error, MsSpan import_path, bool relative) {
  if (error->kind != MS_PERR_PATH) return ms_project_error_text(arena, error);
  MsSpan name = error->path;
  if (relative) {
    MsString cwd = ms_string_empty();
    if (ms_dir_current(&cwd)) {
      name = ms_project_relative_or(arena, ms_string_span(&cwd), error->path, true, true);
      ms_string_release(&cwd);
    }
  }
  if (error->os_error == OS_ENOENT && import_path.len != 0) {
    return ms_message_format(arena,
                             "cannot find module %S (looked for %S); check the spelling, make sure the file exists, "
                             "and that the path is relative to the importing file",
                             import_path, name);
  }
  if (error->os_error == OS_ENOENT) {
    return ms_message_format(arena,
                             "file not found: %S; check the path, pass a .ms file or a project ms.toml, and run from "
                             "the directory that contains it",
                             name);
  }
  if (error->os_error == OS_EACCES) {
    return ms_message_format(arena, "permission denied reading %S; make the file readable", name);
  }
  return ms_project_error_text(arena, error);
}

#if defined(_WIN32)
#define TARGET_FAMILY NULL
#else
#define TARGET_FAMILY "posix"
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
#define TARGET_ARCH "arm64"
#else
#define TARGET_ARCH "amd64"
#endif

size_t ms_target_suffixes(const char *suffixes[3]) {
  size_t count = 0;
  suffixes[count++] = MS_PROJECT_HOST_OS "_" TARGET_ARCH;
  suffixes[count++] = MS_PROJECT_HOST_OS;
  if (TARGET_FAMILY != NULL) suffixes[count++] = TARGET_FAMILY;
  return count;
}

bool ms_project_resolve_in(MsArena *arena, const MsManifest *manifest, MsSpan root, const MsOverlay *overlay,
                           MsSpan importer, MsSpan path, MsSpan *canonical, MsProjectError *error) {
  MsSpan target = {0}, name = {0}, directory = {0};
  if (!import_target(arena, manifest_scope(manifest, importer), importer, path, &target, error)) return false;
  if (ms_project_embed_of(manifest, target, &name, &directory)) {
    *canonical = target;
    return true;
  }
  const MsPackage *own = ms_manifest_package_of(manifest, importer);
  const MsPackage *holder = ms_span_starts_with_text(path, "@") ? ms_manifest_package_of(manifest, target) : NULL;
  const MsSpan base = holder != NULL ? holder->root : (own != NULL ? own->root : root);
  MsSpan resolved = ms_path_is_absolute(target) ? target : ms_project_join(arena, base, target);
  if (ms_span_ends_with_text(resolved, ".ms")) {
    const char *suffixes[3];
    const size_t n = ms_target_suffixes(suffixes);
    const MsSpan stem = ms_span_of(resolved.ptr, resolved.len - 3);
    for (size_t i = 0; i < n; i++) {
      const MsSpan candidate = ms_message_format(arena, "%S_%s.ms", stem, suffixes[i]);
      if (ms_file_is_regular(candidate)) {
        resolved = candidate;
        break;
      }
    }
  }
  return ms_project_source_path(arena, base, resolved, overlay, canonical, error);
}

/* ---- [embed] generated modules ---- */

typedef struct Found {
  MsSpan path, source;
  bool directory;
} Found;

MS_LIST_DEFINE(FoundList, found_list, Found)

static bool walk_directory(MsArena *arena, MsSpan root, MsSpan relative, FoundList *found, MsProjectError *error) {
  const MsSpan dir = relative.len == 0 ? root : ms_project_join(arena, root, relative);
  MsDirEntryList entries = {0};
  if (!ms_project_dir_list(dir, &entries, error, "read directory")) return false;
  bool ok = true;
  for (size_t i = 0; ok && i < entries.len; i++) {
    const MsDirEntry *e = &entries.ptr[i];
    const MsSpan child = ms_string_span(&e->name);
    if (!ms_utf8_is_valid(child.ptr, child.len)) {
      ok = ms_project_failf(arena, error, "embedded name in %S is not valid UTF-8; rename it", dir);
      continue;
    }
    const MsSpan path = relative.len == 0 ? ms_arena_copy(arena, child) : ms_project_join(arena, relative, child);
    if (e->kind == MS_PATH_SYMLINK) {
      ok = ms_project_failf(arena, error,
                            "embedded %S is a symbolic link; copy the file into the directory instead, since links are not followed",
                            path);
    } else if (e->kind != MS_PATH_FILE && e->kind != MS_PATH_DIRECTORY) {
      ok = ms_project_failf(arena, error, "embedded %S is neither a file nor a directory; remove it", path);
    } else {
      const bool is_dir = e->kind == MS_PATH_DIRECTORY;
      found_list_push(found, (Found){.path = path, .source = ms_project_join(arena, root, path), .directory = is_dir});
      ok = !is_dir || walk_directory(arena, root, path, found, error);
    }
  }
  ms_dir_entries_free(&entries);
  return ok;
}

static int64_t compare_folded_path(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  const Found *found = (const Found *)(const void *)env;
  const MsSpan a = found[*(const size_t *)(const void *)left].path;
  const MsSpan b = found[*(const size_t *)(const void *)right].path;
  for (size_t i = 0; i < a.len && i < b.len; i++) {
    const uint8_t x = ms_ascii_to_lower(a.ptr[i]), y = ms_ascii_to_lower(b.ptr[i]);
    if (x != y) return x < y ? -1 : 1;
  }
  return (a.len > b.len) - (a.len < b.len);
}

static void append_base64(MsStrBuild *out, MsSpan data) {
  static const char ALPHA[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (size_t at = 0; at < data.len; at += 3) {
    const size_t left = data.len - at;
    const uint32_t n = ((uint32_t)data.ptr[at] << 16) | ((left > 1 ? (uint32_t)data.ptr[at + 1] : 0) << 8) |
                       (left > 2 ? (uint32_t)data.ptr[at + 2] : 0);
    for (size_t i = 0; i < 4; i++) {
      ms_strbuild_append_byte(out, i <= left ? (uint8_t)ALPHA[(n >> (18 - 6 * i)) & 63] : '=');
    }
  }
}

enum { DISPATCH_LEAF = 32 };

static void emit_halves(MsStrBuild *out, size_t first, size_t last, size_t depth) {
  ms_strbuild_append_indent(out, depth * 2);
  if (last - first == 1) {
    ms_strbuild_printf(out, "return file_%zu()\n", first);
    return;
  }
  const size_t middle = first + (last - first) / 2;
  ms_strbuild_printf(out, "if index < %zu {\n", middle);
  emit_halves(out, first, middle, depth + 1);
  ms_strbuild_append_indent(out, depth * 2);
  ms_strbuild_append_text(out, "}\n");
  emit_halves(out, middle, last, depth);
}

static void emit_load(MsStrBuild *out, size_t first, size_t last) {
  const size_t middle = first + (last - first) / 2;
  if (last - first > DISPATCH_LEAF) {
    emit_load(out, first, middle);
    emit_load(out, middle, last);
    ms_strbuild_printf(out,
                       "fn load_%zu_%zu(index Int) Bytes {\n    if index < %zu {\n"
                       "        return load_%zu_%zu(index)\n    }\n    return load_%zu_%zu(index)\n}\n\n",
                       first, last, middle, first, middle, middle, last);
  } else {
    ms_strbuild_printf(out, "fn load_%zu_%zu(index Int) Bytes {\n", first, last);
    emit_halves(out, first, last, 1);
    ms_strbuild_append_text(out, "}\n\n");
  }
}

bool ms_project_embed_generate(MsArena *arena, MsSpan name, MsSpan directory, MsSpan *source,
                               MsProjectError *error) {
  static const char PRELUDE[] =
      "import (\n\tBytes from \"@std/bytes.ms\",\n\tmsstd_embed_bytes from \"@std/internal/abi/fs.ms\",\n\tEmbeddedTree, embedded_tree from \"@std/os/tree.ms\",\n)\n"
      "// Generated from an [embed] table of ms.toml; edit the files in the directory, not this\n"
      "// module. The compiler places the bytes of each file in the program's read-only data;\n"
      "// making the tree costs one map entry per file, and a read copies only the file asked\n"
      "// for.\n";
  FoundList found = {0};
  MsStrBuild loads = ms_strbuild_new(), paths = ms_strbuild_new(), dirs = ms_strbuild_new();
  size_t files = 0, directories = 0;
  uint64_t total = 0;
  bool ok = walk_directory(arena, directory, (MsSpan){0}, &found, error);
  if (ok && found.len >= 2) {
    size_t *order = MS_ARENA_NEW_ARRAY(arena, size_t, found.len);
    for (size_t i = 0; i < found.len; i++) order[i] = i;
    ms_sort((uint8_t *)order, found.len, sizeof(size_t), compare_folded_path, (uint8_t *)found.ptr);
    for (size_t i = 1; i < found.len; i++) {
      if (compare_folded_path((uint8_t *)found.ptr, (const uint8_t *)&order[i - 1], (const uint8_t *)&order[i]) == 0) {
        const size_t first = order[i - 1] < order[i] ? order[i] : order[i - 1];
        const size_t second = order[i - 1] < order[i] ? order[i - 1] : order[i];
        ok = ms_project_failf(arena, error,
                              "embedded %S and %S differ only by letter case; rename one so the program behaves the same on every filesystem",
                              found.ptr[first].path, found.ptr[second].path);
        break;
      }
    }
  }
  for (size_t i = 0; ok && i < found.len; i++) {
    const Found *item = &found.ptr[i];
    if (ms_project_has_control(item->path, false)) {
      ok = ms_project_failf(arena, error, "embedded name \"%S\" has a control character; rename it", item->path);
      break;
    }
    MsStrBuild *dest = item->directory ? &dirs : &paths;
    if ((item->directory ? directories++ : files) > 0) ms_strbuild_append_text(dest, "\\n");
    for (size_t j = 0; j < item->path.len; j++) {
      if (item->path.ptr[j] == '"' || item->path.ptr[j] == '\\') ms_strbuild_append_byte(dest, '\\');
      ms_strbuild_append_byte(dest, item->path.ptr[j]);
    }
    if (item->directory) continue;
    MsBytes data = {0};
    if (!ms_file_read(item->source, &data)) {
      ok = ms_project_error_path(error, "read", item->source, errno);
      break;
    }
    total += data.len;
    if (data.len > (uint64_t)MAX_FILE_MIB * MIB || total > (uint64_t)MAX_TOTAL_MIB * MIB) {
      const bool one = data.len > (uint64_t)MAX_FILE_MIB * MIB;
      ms_bytes_free(&data);
      ok = ms_project_failf(arena, error,
                            one ? "embedded %S is larger than 16 MiB; keep large data outside the program"
                                : "embedded %S holds more than 64 MiB; keep large data outside the program",
                            one ? item->path : name);
      break;
    }
    ms_strbuild_printf(&loads, "fn file_%zu() Bytes {\n    return msstd_embed_bytes(\"", files++);
    append_base64(&loads, ms_bytes_span(&data));
    ms_strbuild_append_text(&loads, "\")\n}\n\n");
    ms_bytes_free(&data);
  }
  if (ok) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, PRELUDE);
    ms_strbuild_append(&text, ms_strbuild_span(&loads));
    if (files > 0) {
      emit_load(&text, 0, files);
      ms_strbuild_printf(&text, "fn load(index Int) Bytes {\n    return load_0_%zu(index)\n}\n", files);
    } else {
      ms_strbuild_append_text(&text, "fn load(index Int) Bytes {\n    return msstd_embed_bytes(\"\")\n}\n");
    }
    ms_strbuild_append_text(&text, "\nexport fn files() EmbeddedTree {\n"
                                   "    var indexes = Map[String, Int]()\n    var directories = Set[String]()\n"
                                   "    directories.add(\"\")\n");
    if (files > 0) {
      ms_strbuild_append_text(&text, "    var number = 0\n    for path in \"");
      ms_strbuild_append(&text, ms_strbuild_span(&paths));
      ms_strbuild_append_text(&text, "\".split(\"\\n\") {\n        indexes.add(path, number)\n        number += 1\n    }\n");
    }
    if (directories > 0) {
      ms_strbuild_append_text(&text, "    for path in \"");
      ms_strbuild_append(&text, ms_strbuild_span(&dirs));
      ms_strbuild_append_text(&text, "\".split(\"\\n\") {\n        directories.add(path)\n    }\n");
    }
    ms_strbuild_append_text(&text, "    return embedded_tree(indexes, directories, load)\n}\n");
    *source = ms_message_take_builder(arena, &text);
  }
  ms_strbuild_free(&loads);
  ms_strbuild_free(&paths);
  ms_strbuild_free(&dirs);
  found_list_free(&found);
  return ok;
}

bool ms_project_embed_of(const MsManifest *manifest, MsSpan canonical, MsSpan *name, MsSpan *directory) {
  static const char MID[] = "/.ms-embed/";
  const size_t mid_len = sizeof MID - 1;
  if (manifest == NULL || canonical.len < manifest->root.len + mid_len + 3 || !ms_span_starts_with(canonical, manifest->root) ||
      !ms_span_ends_with_text(canonical, ".ms") || !ms_span_is_text(ms_span_of(canonical.ptr + manifest->root.len, mid_len), MID)) {
    return false;
  }
  const size_t pre = manifest->root.len + mid_len;
  const MsSpan stem = ms_span_of(canonical.ptr + pre, canonical.len - pre - 3);
  for (size_t i = 0; i < manifest->embeds.len; i++) {
    const MsManifestName *e = &manifest->embeds.ptr[i];
    const MsSpan tail = e->name.len > 0 && e->name.ptr[0] == '@' ? ms_span_of(e->name.ptr + 1, e->name.len - 1) : e->name;
    if (ms_span_equal(tail, stem)) {
      *name = e->name;
      *directory = e->target;
      return true;
    }
  }
  return false;
}

bool ms_manifest_find(const ManifestNameList *list, MsSpan name, MsSpan *target) {
  const MsManifestName *hit = ms_project_find_key(list->ptr, list->len, sizeof(MsManifestName), name);
  if (hit != NULL) *target = hit->target;
  return hit != NULL;
}

void ms_manifest_free(MsManifest *manifest) {
  for (size_t i = 0; i < manifest->npackages; i++) ms_manifest_free(manifest->packages[i].manifest);
  manifest_name_list_free(&manifest->deps);
  manifest_name_list_free(&manifest->aliases);
  manifest_name_list_free(&manifest->embeds);
  link_file_list_free(&manifest->link_files);
  dependency_list_free(&manifest->dependencies);
  manifest_name_list_free(&manifest->path_dependencies);
  allowed_effects_list_free(&manifest->allowed_effects);
  manifest_span_list_free(&manifest->members);
  lint_setting_list_free(&manifest->lint_settings);
  lint_banned_list_free(&manifest->lint_banned);
}
