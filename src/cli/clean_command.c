/* cli/clean_command.c: see clean_command.h. */
#include "cli/clean_command.h"
#include "driver/cache_root.h"

#include <stdio.h>

#include "base/arena.h"
#include "base/cache.h"
#include "base/cstr.h"
#include "base/dir.h"
#include "base/file.h"
#include "base/path.h"
#include "compiler/project/manifest.h"

enum { STATUS_OK = 0, STATUS_FAILED = 1, STATUS_USAGE = 2 };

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
