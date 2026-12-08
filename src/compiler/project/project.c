/* compiler/project/project.c: errors, shared path helpers, stdlib lookup, CLI file targets, and module discovery. */
#include "compiler/project/project_internal.h"

#include <errno.h>

#include "base/dir.h"
#include "base/file.h"
#include "base/message.h"
#include "base/ostext.h"
#include "base/path.h"
#include "base/sort.h"
#include "base/utf8.h"

/* ---- errors, helpers & stdlib ---- */

void ms_project_error_message(MsProjectError *error, MsSpan message) {
  *error = (MsProjectError){.kind = MS_PERR_MESSAGE, .message = message};
}

void ms_project_error_path(MsProjectError *error, const char *op, MsSpan path, int os_error) {
  *error = (MsProjectError){
      .kind = MS_PERR_PATH, .op = ms_span_of_text(op), .path = path, .os_error = os_error};
}

/* Go spells an error number in lower case with no trailing detail. */
static void append_errno_text(MsStrBuild *out, int os_error) {
  const size_t start = ms_strbuild_length(out);
  ms_os_error_text(os_error, out);
  if (ms_strbuild_length(out) > start && out->bytes.ptr[start] >= 'A' && out->bytes.ptr[start] <= 'Z') {
    out->bytes.ptr[start] = (uint8_t)(out->bytes.ptr[start] + ('a' - 'A'));
  }
}

MsSpan ms_project_error_text(MsArena *arena, const MsProjectError *error) {
  if (error->kind == MS_PERR_NONE) {
    return (MsSpan){0};
  }
  if (error->kind == MS_PERR_MESSAGE) {
    return error->message;
  }
  if (error->kind == MS_PERR_MANIFEST) {
    return ms_message_format(arena, "%S:%u:%u: %S", error->file, (unsigned)error->position.line,
                             (unsigned)error->position.column, error->message);
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, error->op);
  ms_strbuild_append_byte(&text, ' ');
  ms_strbuild_append(&text, error->path);
  ms_strbuild_append_text(&text, ": ");
  append_errno_text(&text, error->os_error);
  return ms_message_take_builder(arena, &text);
}

MsSpan ms_project_join(MsArena *arena, MsSpan base, MsSpan name) {
  MsStrBuild path = ms_strbuild_new();
  ms_path_append_joined(&path, base, name);
  return ms_message_take_builder(arena, &path);
}

bool ms_project_real_path(MsArena *arena, MsSpan path, MsSpan *out, MsProjectError *error) {
  MsString real = ms_string_empty();
  if (!ms_file_real_path(path, &real)) {
    if (error != NULL) {
      ms_project_error_path(error, "lstat", path, errno);
    }
    return false;
  }
  *out = ms_arena_copy(arena, ms_string_span(&real));
  ms_string_release(&real);
  return true;
}

MsSpan ms_project_strip_bom(MsSpan text, size_t *bom) {
  const bool has = text.len >= 3 && text.ptr[0] == 0xEF && text.ptr[1] == 0xBB && text.ptr[2] == 0xBF;
  if (bom != NULL) {
    *bom = has ? 3 : 0;
  }
  return has ? ms_span_of(text.ptr + 3, text.len - 3) : text;
}

bool ms_project_split_byte(MsSpan text, uint8_t sep, MsSpan *before, MsSpan *after) {
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == sep) {
      *before = ms_span_of(text.ptr, i);
      *after = ms_span_of(text.ptr + i + 1, text.len - i - 1);
      return true;
    }
  }
  return false;
}

MsSpan ms_project_unquote(MsSpan text) {
  while (text.len > 0 && text.ptr[0] == '"') {
    text = ms_span_of(text.ptr + 1, text.len - 1);
  }
  while (text.len > 0 && text.ptr[text.len - 1] == '"') {
    text.len--;
  }
  return text;
}

bool ms_project_has_control(MsSpan text, bool reject_space) {
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    if (b < 0x20 || b == 0x7f || (reject_space && b == ' ')) {
      return true;
    }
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
  if (!ms_path_relative(&relative, base, path)) {
    ms_strbuild_free(&relative);
    return path;
  }
  const MsSpan rel = ms_strbuild_span(&relative);
  if ((inside_only && ms_path_escapes(rel)) || (!keep_dot && ms_span_is_text(rel, "."))) {
    ms_strbuild_free(&relative);
    return path;
  }
  return ms_message_take_builder(arena, &relative);
}

MsSpan ms_project_dir_of(MsSpan path) {
  const MsSpan parent = ms_path_parent(path);
  return parent.len == 0 && ms_path_is_absolute(path) ? ms_span_of_text("/") : parent;
}

bool ms_project_real_parent(MsArena *arena, MsSpan absolute, MsSpan *dir, MsProjectError *error) {
  const MsSpan parent = ms_path_parent(absolute);
  const MsSpan target = parent.len == 0 ? ms_span_of_text("/") : parent;
  if (!ms_project_real_path(arena, target, dir, NULL)) {
    if (error != NULL) {
      ms_project_error_path(error, "lstat", ms_arena_copy(arena, target), errno);
    }
    return false;
  }
  return true;
}

bool ms_project_overlay_find(const MsOverlay *overlay, MsSpan path, MsSpan *text_out) {
  for (size_t i = 0; overlay != NULL && i < overlay->count; i++) {
    if (ms_span_equal(overlay->files[i].path, path)) {
      if (text_out != NULL) {
        *text_out = overlay->files[i].text;
      }
      return true;
    }
  }
  return false;
}

MsSpan ms_project_join_spans(MsArena *arena, const MsSpan *items, size_t count, const char *sep, bool quote) {
  MsStrBuild text = ms_strbuild_new();
  for (size_t i = 0; i < count; i++) {
    if (i > 0) {
      ms_strbuild_append_text(&text, sep);
    }
    ms_strbuild_append(&text, quote ? ms_project_quote(arena, items[i]) : items[i]);
  }
  return ms_message_take_builder(arena, &text);
}

bool ms_project_enclosing_manifest(MsArena *arena, MsSpan dir, MsSpan *manifest) {
  for (MsSpan current = dir;;) {
    const MsSpan candidate = ms_project_join(arena, current, ms_span_of_text("ms.toml"));
    if (ms_file_is_regular(candidate)) {
      *manifest = candidate;
      return true;
    }
    const MsSpan parent = ms_path_parent(current);
    if (parent.len == 0 || parent.len == current.len) {
      return false;
    }
    current = parent;
  }
}

bool ms_project_span_in(const MsSpan *items, size_t count, MsSpan item) {
  for (size_t i = 0; i < count; i++) {
    if (ms_span_equal(items[i], item)) {
      return true;
    }
  }
  return false;
}

/* Whether `name` is `<module>_<suffix>.ms` for a suffix an import tries on some target (`_posix`, `_linux`, `_windows_arm64`):
 * a variant of `<module>.ms` that one target loads in its place. */
static bool is_target_variant(MsSpan name) {
  static const char *const SUFFIXES[] = {"posix", "linux", "macos", "windows", "linux_amd64", "linux_arm64", "macos_amd64",
                                         "macos_arm64", "windows_amd64", "windows_arm64"};
  if (!ms_span_ends_with(name, ms_span_of_text(".ms"))) {
    return false;
  }
  const MsSpan stem = ms_span_of(name.ptr, name.len - 3);
  for (size_t at = 0; at < MS_COUNT_OF(SUFFIXES); at++) {
    const MsSpan suffix = ms_span_of_text(SUFFIXES[at]);
    if (stem.len > suffix.len + 1 && stem.ptr[stem.len - suffix.len - 1] == '_' &&
        ms_span_equal(ms_span_of(stem.ptr + stem.len - suffix.len, suffix.len), suffix)) {
      return true;
    }
  }
  return false;
}

bool ms_std_source_listed(MsSpan name) {
  return !ms_span_starts_with_text(name, "internal/") && !is_target_variant(name);
}

bool ms_std_source_find(MsSpan name, MsStdSource *out) {
  size_t count = 0;
  const MsStdSource *sources = ms_std_sources(&count);
  size_t lo = 0;
  size_t hi = count;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    const int cmp = ms_span_compare(sources[mid].name, name);
    if (cmp == 0) {
      *out = sources[mid];
      return true;
    }
    if (cmp < 0) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return false;
}

MsSpan ms_project_quote(MsArena *arena, MsSpan text) {
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append_byte(&out, '"');
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    if (b == '"' || b == '\\') {
      ms_strbuild_append_byte(&out, '\\');
      ms_strbuild_append_byte(&out, b);
    } else if (b == '\n' || b == '\r' || b == '\t' || b == 0) {
      ms_strbuild_append_byte(&out, '\\');
      ms_strbuild_append_byte(&out, b == '\n' ? 'n' : b == '\r' ? 'r' : b == '\t' ? 't' : '0');
    } else if (b < 0x20 || b == 0x7f) {
      ms_strbuild_append_text(&out, "\\u{");
      if (b >= 0x10) {
        ms_strbuild_append_byte(&out, (uint8_t)"0123456789abcdef"[b >> 4]);
      }
      ms_strbuild_append_byte(&out, (uint8_t)"0123456789abcdef"[b & 15]);
      ms_strbuild_append_byte(&out, '}');
    } else {
      ms_strbuild_append_byte(&out, b);
    }
  }
  ms_strbuild_append_byte(&out, '"');
  return ms_message_take_builder(arena, &out);
}

/* ---- paths & CLI targets ---- */

static bool stat_failure(MsArena *arena, MsSpan target, MsProjectError *error) {
  MsString real = ms_string_empty();
  const bool exists = ms_file_real_path(target, &real);
  const int os_error = exists ? 0 : errno;
  ms_string_release(&real);
  ms_project_error_path(error, "stat", ms_arena_copy(arena, target), os_error);
  return false;
}

/* The absolute, cleaned spelling of `target`, against the working directory. */
bool ms_project_absolute_path(MsArena *arena, MsSpan target, MsSpan *absolute, MsProjectError *error) {
  MsStrBuild joined = ms_strbuild_new();
  if (ms_path_is_absolute(target)) {
    ms_strbuild_append(&joined, target);
  } else {
    MsString cwd = ms_string_empty();
    if (!ms_dir_current(&cwd)) {
      ms_strbuild_free(&joined);
      ms_project_error_path(error, "getwd", ms_span_of_text("."), errno);
      return false;
    }
    ms_path_append_joined(&joined, ms_string_span(&cwd), target);
    ms_string_release(&cwd);
  }
  MsStrBuild cleaned = ms_strbuild_new();
  ms_path_clean(&cleaned, ms_strbuild_span(&joined));
  ms_strbuild_free(&joined);
  *absolute = ms_message_take_builder(arena, &cleaned);
  return true;
}

/* Confines each found path to `root`: a discovered link must stay inside the selected project. */
static bool confine(MsArena *arena, MsSpan root, const MsSpanList *found, MsSpanList *paths,
                    MsProjectError *error) {
  for (size_t i = 0; i < found->len; i++) {
    MsSpan canonical = {0};
    if (!ms_project_source_path(arena, root, found->ptr[i], NULL, &canonical, error)) {
      return false;
    }
    ms_span_list_push(paths, canonical);
  }
  return true;
}

bool ms_project_format_files(MsArena *arena, MsSpan target, MsSpanList *paths, MsProjectError *error) {
  const bool directory = ms_dir_exists(target);
  const bool manifest = ms_span_is_text(ms_path_file_name(target), "ms.toml");
  if (!directory && !ms_file_is_regular(target) && !manifest) {
    return stat_failure(arena, target, error);
  }
  if (!directory && !manifest) {
    ms_span_list_push(paths, ms_arena_copy(arena, target));
    return true;
  }
  MsSpan absolute = {0};
  MsManifest config = {0};
  MsSpan root = {0};
  MsSpan source = {0};
  MsSpan entry = {0};
  if (!ms_project_absolute_path(arena, target, &absolute, error)) {
    return false;
  }
  if (directory) {
    if (!ms_project_real_path(arena, absolute, &root, error)) {
      return false;
    }
    source = root;
  } else {
    if (!ms_manifest_read(arena, absolute, &config, error)) {
      ms_manifest_free(&config);
      return false;
    }
    root = config.root;
    source = config.source;
    entry = config.entry;
    ms_manifest_free(&config);
  }
  MsSpanList found = {0};
  bool ok = ms_project_discover(arena, root, source, true, &found, error);
  if (ok && entry.len != 0) {
    ms_span_list_push(&found, entry);
  }
  ok = ok && confine(arena, root, &found, paths, error);
  ms_span_list_free(&found);
  return ok;
}

bool ms_project_workspace_members(MsArena *arena, MsSpan target, MsSpanList *manifests, bool *found,
                                  MsProjectError *error) {
  *found = false;
  MsSpan absolute = {0};
  if (ms_path_kind(target) == MS_PATH_DIRECTORY) { /* a directory stands for its manifest */
    target = ms_message_format(arena, "%S/ms.toml", target);
  }
  if (!ms_span_is_text(ms_path_file_name(target), "ms.toml") || !ms_file_is_regular(target)) {
    return true;
  }
  if (!ms_project_absolute_path(arena, target, &absolute, error)) {
    return false;
  }
  MsWorkspace workspace = {0};
  if (!ms_workspace_root_members(arena, absolute, &workspace, found, error)) {
    return false;
  }
  for (size_t i = 0; *found && i < workspace.members.len; i++) {
    ms_span_list_push(manifests, ms_workspace_manifest(arena, &workspace.members.ptr[i]));
  }
  ms_workspace_free(&workspace);
  return true;
}

/* ---- discovery & nested project hints ---- */

typedef struct Scan {
  MsArena *arena;
  MsSpan root;   /* the project root */
  MsSpan source; /* the source directory */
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

static bool is_nested_project(MsArena *arena, MsSpan directory) {
  return ms_file_is_regular(ms_project_join(arena, directory, ms_span_of_text("ms.toml")));
}

/* A link to a directory is never followed. */
static bool is_directory_link(MsSpan path, MsPathKind kind) {
  return kind == MS_PATH_SYMLINK && ms_dir_exists(path);
}

static int64_t entry_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const MsDirEntry *x = (const void *)a;
  const MsDirEntry *y = (const void *)b;
  const int by_name = ms_span_compare(ms_string_span(&x->name), ms_string_span(&y->name));
  return by_name != 0 ? by_name : (x->kind == MS_PATH_DIRECTORY) - (y->kind == MS_PATH_DIRECTORY);
}

bool ms_project_dir_list(MsSpan dir, MsDirEntryList *out, MsProjectError *error, const char *op) {
  if (!ms_dir_list(dir, out)) {
    if (error != NULL) {
      ms_project_error_path(error, op, dir, errno);
    }
    ms_dir_entries_free(out);
    return false;
  }
  ms_sort((uint8_t *)out->ptr, out->len, sizeof(MsDirEntry), entry_order, NULL);
  return true;
}

enum { NESTED_DEPTH = 6, NESTED_SHOWN = 4 };

static void collect_nested(MsArena *arena, MsSpan dir, MsSpan prefix, size_t depth, MsSpanList *found) {
  MsDirEntryList entries = {0};
  if (depth > NESTED_DEPTH || !ms_project_dir_list(dir, &entries, NULL, NULL)) {
    return;
  }
  for (size_t i = 0; i < entries.len; i++) {
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    if (entries.ptr[i].kind != MS_PATH_DIRECTORY || ms_project_skips_name(name)) {
      continue;
    }
    const MsSpan path = ms_message_format(arena, "%S/%S", dir, name);
    const MsSpan shown = prefix.len == 0 ? name : ms_message_format(arena, "%S/%S", prefix, name);
    if (is_nested_project(arena, path)) {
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
  if (found.len == 0) {
    return (MsSpan){0};
  }
  const size_t shown = found.len < NESTED_SHOWN ? found.len : NESTED_SHOWN;
  const MsSpan listed = ms_project_join_spans(arena, found.ptr, shown, ", ", false);
  const MsSpan extra =
      found.len > NESTED_SHOWN ? ms_message_format(arena, " and %z more", found.len - NESTED_SHOWN) : (MsSpan){0};
  ms_span_list_free(&found);
  return ms_message_format(arena, "; it holds the projects %S%S, so name one's ms.toml or run the command inside one",
                           listed, extra);
}

static bool enters(const Scan *scan, MsSpan scan_root, bool all, MsSpan path, MsSpan name) {
  if (scan->include_source && !all && ms_span_equal(path, scan->source)) {
    return false;
  }
  return ms_span_equal(path, scan_root) || ms_span_equal(path, scan->root) ||
         !(ms_project_skips_name(name) || is_nested_project(scan->arena, path));
}

static bool walk_entry(Scan *scan, MsSpan scan_root, bool all, MsSpan path, MsSpan name, bool is_dir);

static bool walk_children(Scan *scan, MsSpan scan_root, bool all, MsSpan path) {
  MsDirEntryList entries = {0};
  if (!ms_project_dir_list(path, &entries, scan->error, "open")) {
    if (scan->error != NULL) {
      scan->error->path = ms_arena_copy(scan->arena, scan->error->path);
    }
    return false;
  }
  bool ok = true;
  for (size_t i = 0; ok && i < entries.len; i++) {
    const MsDirEntry *entry = &entries.ptr[i];
    const MsSpan name = ms_string_span(&entry->name);
    const MsSpan full = ms_project_join(scan->arena, path, name);
    if (is_directory_link(full, entry->kind)) {
      continue;
    }
    if (!ms_utf8_is_valid(name.ptr, name.len)) {
      if (!(entry->kind == MS_PATH_DIRECTORY ? name.ptr[0] == '.'
                                             : !(is_test_name(name) || (all && ms_span_ends_with_text(name, ".ms"))))) {
        ms_project_error_message(
            scan->error,
            ms_message_format(scan->arena,
                              "discovered source path \"%S\" is not valid UTF-8; rename the file or directory using valid UTF-8",
                              full));
        ok = false;
      }
      continue;
    }
    ok = walk_entry(scan, scan_root, all, full, ms_arena_copy(scan->arena, name), entry->kind == MS_PATH_DIRECTORY);
  }
  ms_dir_entries_free(&entries);
  return ok;
}

static bool walk_entry(Scan *scan, MsSpan scan_root, bool all, MsSpan path, MsSpan name, bool is_dir) {
  if (!is_dir) {
    if ((all && ms_span_is_text(ms_path_ext(name), ".ms")) || is_test_name(name)) {
      ms_span_list_push(scan->files, path);
    }
    return true;
  }
  return !enters(scan, scan_root, all, path, name) || walk_children(scan, scan_root, all, path);
}

static bool scan_tree(Scan *scan, MsSpan root, bool all) {
  const MsPathKind kind = ms_path_kind(root);
  if (kind == MS_PATH_MISSING) {
    ms_project_error_path(scan->error, "lstat", root, errno == 0 ? 2 : errno);
    return false;
  }
  if (is_directory_link(root, kind)) {
    return true;
  }
  return walk_entry(scan, root, all, root, ms_path_file_name(root), kind == MS_PATH_DIRECTORY);
}

bool ms_project_discover(MsArena *arena, MsSpan root, MsSpan source, bool include_source, MsSpanList *files,
                         MsProjectError *error) {
  MsSpanList found = {0};
  Scan scan = {.arena = arena, .root = root, .source = source, .include_source = include_source,
               .files = &found, .error = error};
  const bool ok = (!include_source || scan_tree(&scan, source, true)) && scan_tree(&scan, root, false);
  ms_sort((uint8_t *)found.ptr, found.len, sizeof(MsSpan), ms_sort_compare_spans, NULL);
  for (size_t i = 0; ok && i < found.len; i++) {
    if (i == 0 || !ms_span_equal(found.ptr[i - 1], found.ptr[i])) {
      ms_span_list_push(files, found.ptr[i]);
    }
  }
  ms_span_list_free(&found);
  return ok;
}
