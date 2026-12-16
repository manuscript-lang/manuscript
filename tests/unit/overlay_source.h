/* In-memory sources use canonical host paths, just like editor overlays. */
#ifndef MS_TEST_OVERLAY_SOURCE_H
#define MS_TEST_OVERLAY_SOURCE_H

#include "base/arena.h"
#include "base/file.h"
#include "base/path.h"

static MsSpan test_overlay_path(MsArena *arena, const char *name) {
  MsString temp = ms_temp_dir(), root = {0};
  MsStrBuild path = ms_strbuild_new();
  if (ms_file_real_path(ms_string_span(&temp), &root))
    ms_path_append_joined(&path, ms_string_span(&root), ms_span_of_text(name));
  const MsSpan result = ms_arena_copy(arena, ms_strbuild_span(&path));
  ms_strbuild_free(&path);
  ms_string_release(&root);
  ms_string_release(&temp);
  return result;
}

#endif
