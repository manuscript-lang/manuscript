/* Unit tests for tooling/search_text.h and tooling/guide.h search accuracy. */
#include "tooling/guide.h"
#include "tooling/search_text.h"

#include <stdio.h>
#include <stdlib.h>

static void expect_true(bool cond, const char *msg) {
  if (!cond) {
    (void)fprintf(stderr, "FAIL: %s\n", msg);
    exit(1);
  }
}

static void expect_first(MsArena *arena, const MsGuide *guide, const char *query, const char *want_path) {
  const MsGuideMatches m = ms_guide_search(arena, guide, ms_span_of_text(query), 5);
  if (m.len == 0) {
    (void)fprintf(stderr, "FAIL: query \"%s\" returned 0 matches (wanted \"%s\")\n", query, want_path);
    exit(1);
  }
  if (!ms_span_is_text(m.ptr[0].path, want_path)) {
    (void)fprintf(stderr, "FAIL: query \"%s\" ranked \"%.*s\" first (wanted \"%s\")\n", query, (int)m.ptr[0].path.len,
                  (const char *)m.ptr[0].path.ptr, want_path);
    exit(1);
  }
}

int main(void) {
  /* Inflection helper tests. */
  expect_true(ms_text_is_inflection(ms_span_of_text("files"), ms_span_of_text("file")), "files/file");
  expect_true(ms_text_is_inflection(ms_span_of_text("file"), ms_span_of_text("files")), "file/files");
  expect_true(ms_text_is_inflection(ms_span_of_text("entries"), ms_span_of_text("entry")), "entries/entry");
  expect_true(ms_text_is_inflection(ms_span_of_text("sorting"), ms_span_of_text("sort")), "sorting/sort");
  expect_true(ms_text_is_inflection(ms_span_of_text("keys"), ms_span_of_text("key")), "keys/key");
  expect_true(!ms_text_is_inflection(ms_span_of_text("as"), ms_span_of_text("a")), "short word guard");
  expect_true(!ms_text_is_inflection(ms_span_of_text("file"), ms_span_of_text("file")), "identical not inflection");
  expect_true(!ms_text_is_inflection(ms_span_of_text("filesystem"), ms_span_of_text("file")), "long suffix rejected");

  MsArena arena = ms_arena_new();
  MsNames names;
  ms_names_init(&names);
  MsGuide guide = {0};
  ms_guide_build(&arena, &names, &guide);

  /* Ranking accuracy regressions. */
  expect_first(&arena, &guide, "read_file", "fs.read_file");
  expect_first(&arena, &guide, "read files", "fs.read_file");
  expect_first(&arena, &guide, "map keys", "prelude.Map.keys");
  expect_first(&arena, &guide, "parse json", "json.parse");
  expect_first(&arena, &guide, "sort list", "prelude.List.sort");

  /* Multi-word partial matches should not wipe out strong partial matches. */
  const MsGuideMatches lines = ms_guide_search(&arena, &guide, ms_span_of_text("read file lines"), 5);
  expect_true(lines.len >= 2, "read file lines returns multiple relevant results");
  expect_true(ms_span_is_text(lines.ptr[0].path, "fs.FileHandle.read_lines"), "read file lines ranks read_lines first");

  ms_names_free(&names);
  ms_arena_free(&arena);
  return 0;
}
