/* cli/clean_command.c: see clean_command.h. */
#include "cli/clean_command.h"

#include <stdio.h>

#include "base/arena.h"
#include "base/cache.h"
#include "base/cstr.h"
#include "base/dir.h"
#include "base/file.h"
#include "base/path.h"
#include "compiler/project/workspace.h"

enum { STATUS_OK = 0, STATUS_FAILED = 1, STATUS_USAGE = 2, MAX_ANCESTOR_STEPS = 64 };

/* Walks upward from `start_dir` for an enclosing `ms.toml`, returning its canonical directory
 * (or the enclosing workspace root when the manifest belongs to a workspace). */
static bool find_project_or_workspace_root(MsSpan start_dir, MsStrBuild *out) {
  MsString dir = ms_string_empty();
  if (!ms_file_real_path(start_dir, &dir)) {
    dir = ms_string_from_span(start_dir);
  }
  bool found_manifest = false;
  MsString manifest_path = ms_string_empty();
  for (int step = 0; step < MAX_ANCESTOR_STEPS; step++) {
    const MsSpan current = ms_string_span(&dir);
    if (current.len == 0) break;
    MsStrBuild probe = ms_strbuild_new();
    ms_path_append_joined(&probe, current, ms_span_of_text("ms.toml"));
    if (ms_file_is_regular(ms_strbuild_span(&probe))) {
      manifest_path = ms_strbuild_finish(&probe);
      found_manifest = true;
      break;
    }
    ms_strbuild_free(&probe);
    const MsSpan parent = ms_path_parent(current);
    if (parent.len == 0 || ms_span_equal(parent, current)) break;
    MsString next = ms_string_from_span(parent);
    ms_string_release(&dir);
    dir = next;
  }
  ms_string_release(&dir);
  if (!found_manifest) return false;

  MsArena arena = ms_arena_new();
  MsWorkspace workspace = {0};
  MsProjectError err = {0};
  bool in_workspace = false;
  if (ms_workspace_find(&arena, ms_string_span(&manifest_path), &workspace, &in_workspace, &err) && in_workspace &&
      workspace.root.len > 0) {
    ms_strbuild_append(out, workspace.root);
    ms_workspace_free(&workspace);
  } else {
    ms_strbuild_append(out, ms_path_parent(ms_string_span(&manifest_path)));
  }
  ms_arena_free(&arena);
  ms_string_release(&manifest_path);
  return true;
}

void ms_cli_cache_root(MsSpan target_path, MsStrBuild *out) {
  MsString cwd = ms_string_empty();
  MsString resolved = ms_string_empty();
  MsSpan start = target_path;
  if (start.len == 0) {
    start = ms_dir_current(&cwd) ? ms_string_span(&cwd) : ms_span_of_text(".");
  } else {
    if (ms_file_real_path(start, &resolved)) {
      start = ms_string_span(&resolved);
    }
    if (!ms_dir_exists(start)) {
      const MsSpan parent = ms_path_parent(start);
      if (parent.len > 0) {
        start = parent;
      } else {
        start = ms_dir_current(&cwd) ? ms_string_span(&cwd) : ms_span_of_text(".");
      }
    }
  }
  MsStrBuild project_root = ms_strbuild_new();
  if (find_project_or_workspace_root(start, &project_root)) {
    ms_cache_resolve_root(ms_strbuild_span(&project_root), out);
  } else {
    ms_cache_resolve_root(ms_span_of(NULL, 0), out);
  }
  ms_strbuild_free(&project_root);
  ms_string_release(&resolved);
  ms_string_release(&cwd);
}

int ms_clean_command(int argc, char **argv) {
  bool user_cache = false;
  MsSpan target = ms_span_of(NULL, 0);
  for (int i = 0; i < argc; i++) {
    if (ms_cstr_equal(argv[i], "--user")) {
      user_cache = true;
    } else if (argv[i][0] == '-') {
      (void)fprintf(stderr, "ms clean: unknown option %s; run 'ms help clean' for its options\n", argv[i]);
      return STATUS_USAGE;
    } else if (target.len == 0) {
      target = ms_span_of_text(argv[i]);
    } else {
      (void)fprintf(stderr, "ms clean: expected at most one target path; run 'ms help clean'\n");
      return STATUS_USAGE;
    }
  }
  if (user_cache && target.len > 0) {
    (void)fprintf(stderr, "ms clean: --user does not take a target path; remove the path or drop --user\n");
    return STATUS_USAGE;
  }
  if (target.len > 0 && ms_path_kind(target) == MS_PATH_MISSING) {
    (void)fprintf(stderr, "ms clean: path does not exist: %.*s\n", (int)target.len, (const char *)target.ptr);
    return STATUS_FAILED;
  }
  MsStrBuild root = ms_strbuild_new();
  if (user_cache) {
    ms_cache_user_dir(&root);
  } else {
    ms_cli_cache_root(target, &root);
  }
  const MsSpan path = ms_strbuild_span(&root);
  bool existed = false;
  const bool ok = ms_cache_clean(path, &existed);
  if (!ok) {
    (void)fprintf(stderr, "ms clean: cannot remove cache directory %.*s\n", (int)path.len, (const char *)path.ptr);
    ms_strbuild_free(&root);
    return STATUS_FAILED;
  }
  if (existed) {
    (void)printf("Cleaned %.*s\n", (int)path.len, (const char *)path.ptr);
  } else {
    (void)printf("Cache already clean (%.*s)\n", (int)path.len, (const char *)path.ptr);
  }
  ms_strbuild_free(&root);
  return STATUS_OK;
}
