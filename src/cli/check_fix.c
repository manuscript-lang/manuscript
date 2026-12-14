/* Owns `ms check` input selection and `--fix` edit application (check_fix.h). */
#include "cli/check_fix.h"

#include "base/bytes.h"
#include "base/dir.h"
#include "base/file.h"
#include "base/hash.h"
#include "base/message.h"
#include "base/path.h"
#include "base/sort.h"
#include "cli/files.h"

/* ---- Input selection ---- */

static int64_t order_inputs(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  return ms_sort_compare_spans(NULL, (const uint8_t *)&((const CheckInput *)(const void *)a)->display,
                               (const uint8_t *)&((const CheckInput *)(const void *)b)->display);
}

static void report_problem(MsArena *arena, CheckSelection *out, MsSpan path, MsSpan message) {
  check_problem_list_push(&out->problems, (CheckProblem){.display = ms_display_of(arena, path), .message = message});
}

static void add_input(MsArena *arena, CheckSelection *out, MsSpan path) {
  if (!out->collection) {
    check_input_list_push(&out->inputs, (CheckInput){.path = path, .display = path});
    return;
  }
  MsSpan canonical = {0};
  if (!ms_display_physical(arena, path, &canonical)) {
    report_problem(arena, out, path,
                   ms_message_format(arena, "file not found: %S; check the path and run from the directory that contains it",
                                     ms_display_of(arena, path)));
    return;
  }
  if (ms_span_is_text(ms_path_file_name(path), "ms.toml")) {
    MsSpan parent = {0};
    if (ms_display_physical(arena, ms_path_parent(path), &parent)) {
      canonical = ms_cli_joined(arena, parent, ms_span_of_text("ms.toml"));
    }
  }
  for (size_t i = 0; i < out->inputs.len; i++) {
    if (ms_span_equal(out->inputs.ptr[i].path, canonical)) return;
  }
  check_input_list_push(&out->inputs, (CheckInput){.path = canonical, .display = ms_display_of(arena, canonical)});
}

typedef struct Walked {
  MsSpan name;
  bool is_dir;
} Walked;

static int64_t order_walked(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const Walked *x = (const Walked *)(const void *)a;
  const Walked *y = (const Walked *)(const void *)b;
  const int64_t by_name = ms_sort_compare_spans(NULL, (const uint8_t *)&x->name, (const uint8_t *)&y->name);
  return by_name != 0 ? by_name : (int64_t)x->is_dir - (int64_t)y->is_dir;
}

static bool walk_dir(MsArena *arena, MsSpan directory, MsSpanList *files, MsSpan *error) {
  MsDirEntryList entries = {0};
  if (!ms_dir_list(directory, &entries)) {
    *error = ms_message_format(arena, "open %S: cannot read the directory", directory);
    return false;
  }
  Walked *chosen = MS_ARENA_NEW_ARRAY(arena, Walked, entries.len + 1);
  size_t count = 0;
  for (size_t i = 0; i < entries.len; i++) {
    const MsDirEntry *entry = &entries.ptr[i];
    const MsSpan name = ms_string_span(&entry->name);
    const bool is_dir = entry->kind == MS_PATH_DIRECTORY;
    const bool ok = is_dir ? (!ms_project_skips_name(name) &&
                              ms_path_kind(ms_cli_joined(arena, ms_cli_joined(arena, directory, name),
                                                         ms_span_of_text("ms.toml"))) == MS_PATH_MISSING)
                           : (!(entry->kind == MS_PATH_SYMLINK && ms_dir_exists(ms_cli_joined(arena, directory, name))) &&
                              ms_span_ends_with_text(name, ".ms"));
    if (ok) chosen[count++] = (Walked){.name = ms_arena_copy(arena, name), .is_dir = is_dir};
  }
  ms_dir_entries_free(&entries);
  ms_sort((uint8_t *)chosen, count, sizeof(Walked), order_walked, NULL);
  for (size_t i = 0; i < count; i++) {
    const MsSpan path = ms_cli_joined(arena, directory, chosen[i].name);
    if (!chosen[i].is_dir) ms_span_list_push(files, path);
    else if (!walk_dir(arena, path, files, error)) return false;
  }
  return true;
}

void check_select_inputs(MsArena *arena, const MsSpan *targets, size_t count, CheckSelection *out) {
  *out = (CheckSelection){.collection = count > 1};
  for (size_t i = 0; i < count; i++) {
    if (!ms_dir_exists(targets[i])) {
      add_input(arena, out, targets[i]);
      continue;
    }
    const MsSpan manifest = ms_cli_joined(arena, targets[i], ms_span_of_text("ms.toml"));
    if (ms_path_kind(manifest) != MS_PATH_MISSING) {
      add_input(arena, out, manifest);
      continue;
    }
    out->collection = true;
    MsSpan root = {0};
    if (!ms_display_physical(arena, targets[i], &root)) {
      report_problem(arena, out, targets[i],
                     ms_message_format(arena, "file not found: %S; check the path and run from the directory that contains it",
                                       ms_display_of(arena, targets[i])));
      continue;
    }
    MsSpanList files = {0};
    MsSpan error = {0};
    if (!walk_dir(arena, root, &files, &error)) report_problem(arena, out, targets[i], error);
    for (size_t j = 0; j < files.len; j++) add_input(arena, out, files.ptr[j]);
    ms_span_list_free(&files);
  }
  ms_sort((uint8_t *)out->inputs.ptr, out->inputs.len, sizeof(CheckInput), order_inputs, NULL);
}

void check_selection_free(CheckSelection *selection) {
  check_input_list_free(&selection->inputs);
  check_problem_list_free(&selection->problems);
}

/* ---- `--fix` edit application ---- */

static int64_t order_fixes(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const CheckFix *x = (const CheckFix *)(const void *)a;
  const CheckFix *y = (const CheckFix *)(const void *)b;
  const int by_path = ms_span_compare(x->path, y->path);
  if (by_path != 0) return by_path;
  if (x->start != y->start) return x->start < y->start ? -1 : 1;
  if (x->end != y->end) return x->end < y->end ? -1 : 1;
  return ms_span_compare(x->replacement, y->replacement);
}

static bool equal_fix(const CheckFix *a, const CheckFix *b) {
  return ms_span_equal(a->path, b->path) && a->start == b->start && a->end == b->end &&
         ms_span_equal(a->replacement, b->replacement);
}

static bool seen_before(CheckFixRun *run, MsSpan path, MsSpan text) {
  const uint64_t hash = ms_hash_span(text);
  for (size_t i = 0; i < run->seen.len; i++) {
    if (run->seen.ptr[i].hash == hash && ms_span_equal(run->seen.ptr[i].path, path)) return true;
  }
  check_fix_seen_list_push(&run->seen, (CheckFixSeen){.hash = hash, .path = path});
  return false;
}

static size_t fix_file(MsArena *arena, CheckFixRun *run, const CheckFix *fixes, size_t count) {
  const MsSpan path = fixes[0].path;
  MsBytes bytes = {0};
  if (!ms_file_read(path, &bytes)) {
    check_fix_problem_list_push(
        &run->problems,
        (CheckFixProblem){path, ms_span_of_text("cannot read this file for --fix; check that it exists and is readable, "
                                                "then re-run the command")});
    return 0;
  }
  const MsSpan text = ms_arena_copy(arena, ms_bytes_span(&bytes));
  ms_bytes_free(&bytes);
  bool *chosen = MS_ARENA_NEW_ARRAY(arena, bool, count);
  size_t picked = 0;
  uint32_t last_end = 0;
  for (size_t i = 0; i < count; i++) {
    if (fixes[i].start <= fixes[i].end && fixes[i].end <= text.len && (picked == 0 || fixes[i].start >= last_end)) {
      last_end = fixes[i].end;
      chosen[i] = true;
      picked++;
    }
  }
  if (picked == 0) return 0;
  (void)seen_before(run, path, text);
  MsStrBuild out = ms_strbuild_new();
  size_t at = 0;
  for (size_t i = 0; i < count; i++) {
    if (!chosen[i]) continue;
    ms_strbuild_append(&out, ms_span_of(text.ptr + at, fixes[i].start - at));
    ms_strbuild_append(&out, fixes[i].replacement);
    at = fixes[i].end;
  }
  ms_strbuild_append(&out, ms_span_of(text.ptr + at, text.len - at));
  const MsSpan result = ms_message_take_builder(arena, &out);
  if (seen_before(run, path, result)) {
    check_fix_problem_list_push(
        &run->problems,
        (CheckFixProblem){path, ms_span_of_text("--fix would return this file to an earlier state because two fixes undo "
                                                "each other; leaving it as it is, so report the pair as a bug and apply "
                                                "one of them by hand")});
    return 0;
  }
  if (!ms_file_write(path, result)) {
    check_fix_problem_list_push(
        &run->problems,
        (CheckFixProblem){path, ms_span_of_text("cannot write this file for --fix; check that it is writable, then "
                                                "re-run the command")});
    return 0;
  }
  bool known = false;
  for (size_t i = 0; i < run->edited.len && !known; i++) known = ms_span_equal(run->edited.ptr[i], path);
  if (!known) ms_span_list_push(&run->edited, path);
  return picked;
}

size_t check_apply_fixes(MsArena *arena, CheckFixRun *run, CheckFixList *fixes) {
  ms_sort((uint8_t *)fixes->ptr, fixes->len, sizeof(CheckFix), order_fixes, NULL);
  size_t applied = 0;
  for (size_t start = 0; start < fixes->len;) {
    size_t end = start, distinct = 0;
    CheckFix *file = fixes->ptr + start;
    while (end < fixes->len && ms_span_equal(fixes->ptr[end].path, file[0].path)) {
      if (end == start || !equal_fix(&fixes->ptr[end], &fixes->ptr[end - 1])) {
        fixes->ptr[start + distinct++] = fixes->ptr[end];
      }
      end++;
    }
    bool failed = false;
    for (size_t i = 0; i < run->problems.len && !failed; i++) failed = ms_span_equal(run->problems.ptr[i].path, file[0].path);
    if (!failed) applied += fix_file(arena, run, file, distinct);
    start = end;
  }
  run->fixes += applied;
  return applied;
}

void check_fix_run_free(CheckFixRun *run) {
  check_fix_problem_list_free(&run->problems);
  ms_span_list_free(&run->edited);
  check_fix_seen_list_free(&run->seen);
  *run = (CheckFixRun){0};
}
