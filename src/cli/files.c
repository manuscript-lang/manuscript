/* Owns files.h. */
#define _POSIX_C_SOURCE 200809L /* libuv's headers need the POSIX types under -std=c17 */
#include "cli/files.h"

#include <stdio.h>
#include <uv.h>

#include "base/bytes.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/strbuild.h"

MsSpan ms_cli_read_text(MsArena *arena, MsSpan path) {
  MsBytes bytes = {0};
  MsSpan text = {0};
  if (ms_file_read(path, &bytes)) text = ms_arena_copy(arena, ms_bytes_span(&bytes));
  ms_bytes_free(&bytes);
  return text;
}

int ms_cli_write_output(MsSpan output, MsSpan text) {
  if (output.len == 0) {
    (void)fwrite(text.ptr, 1, text.len, stdout);
    return 0;
  }
  if (!ms_file_write(output, text)) {
    (void)fprintf(stderr, "cannot write %.*s\n", (int)output.len, (const char *)output.ptr);
    return 1;
  }
  return 0;
}

MsSpan ms_cli_absolute(MsArena *arena, MsSpan path) {
  MsString cwd = ms_string_empty();
  MsStrBuild joined = ms_strbuild_new();
  if (ms_path_is_absolute(path) || !ms_dir_current(&cwd)) ms_strbuild_append(&joined, path);
  else ms_path_append_joined(&joined, ms_string_span(&cwd), path);
  ms_string_release(&cwd);
  MsStrBuild cleaned = ms_strbuild_new();
  ms_path_clean(&cleaned, ms_strbuild_span(&joined));
  const MsSpan result = ms_arena_copy(arena, ms_strbuild_span(&cleaned));
  ms_strbuild_free(&joined);
  ms_strbuild_free(&cleaned);
  return result;
}

MsSpan ms_cli_joined(MsArena *arena, MsSpan left, MsSpan right) {
  MsStrBuild path = ms_strbuild_new();
  ms_path_append_joined(&path, left, right);
  return ms_message_take_builder(arena, &path);
}

uint64_t clock_now_ms(void) {
  uv_timeval64_t now;
  (void)uv_gettimeofday(&now);
  return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_usec / 1000;
}

bool ms_display_physical(MsArena *arena, MsSpan path, MsSpan *out) {
  MsStrBuild joined = ms_strbuild_new();
  if (ms_path_is_absolute(path)) {
    ms_strbuild_append(&joined, path);
  } else {
    MsString cwd = ms_string_empty();
    if (!ms_dir_current(&cwd)) {
      ms_strbuild_free(&joined);
      return false;
    }
    ms_path_append_joined(&joined, ms_string_span(&cwd), path);
    ms_string_release(&cwd);
  }
  MsString real = ms_string_empty();
  const bool ok = ms_file_real_path(ms_strbuild_span(&joined), &real);
  ms_strbuild_free(&joined);
  if (ok) {
    *out = ms_arena_copy(arena, ms_string_span(&real));
    ms_string_release(&real);
  }
  return ok;
}

MsSpan ms_display_of(MsArena *arena, MsSpan path) {
  MsSpan absolute = path;
  MsString cwd = ms_string_empty();
  MsSpan real_cwd = {0};
  if (!ms_dir_current(&cwd) || !ms_display_physical(arena, ms_string_span(&cwd), &real_cwd)) {
    ms_string_release(&cwd);
    return path;
  }
  ms_string_release(&cwd);
  (void)ms_display_physical(arena, path, &absolute);
  MsStrBuild relative = ms_strbuild_new();
  if (!ms_path_relative(&relative, real_cwd, absolute) || ms_path_escapes(ms_strbuild_span(&relative))) {
    ms_strbuild_free(&relative);
    return absolute;
  }
  if (relative.bytes.len > 0 && relative.bytes.ptr[0] == '-') {
    MsStrBuild dotted = ms_strbuild_new();
    ms_strbuild_append_text(&dotted, "./");
    ms_strbuild_append(&dotted, ms_strbuild_span(&relative));
    ms_strbuild_free(&relative);
    return ms_message_take_builder(arena, &dotted);
  }
  return ms_message_take_builder(arena, &relative);
}

MsSpan ms_display_path_message(MsArena *arena, const MsProjectError *error, MsSpan shown) {
  if (error->os_error == 2) {
    return ms_message_format(arena, "file not found: %S; check the path and run from the directory that contains it",
                             shown, (MsSpan){0});
  }
  MsProjectError named = *error;
  named.path = shown;
  return ms_project_error_text(arena, &named);
}
