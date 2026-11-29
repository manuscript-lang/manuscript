/* compiler/check/effects_directives.c: reading effect directives out of comment lines. */
#include <stdint.h>
#include "compiler/check/effects_directives.h"
#include "base/chars.h"

void ms_directives_free(MsDirectives *directives) {
  ms_span_list_free(&directives->declared);
  ms_span_list_free(&directives->allow);
  ms_span_list_free(&directives->words);
  ms_directive_bad_list_free(&directives->bad);
}

static MsSpan after(MsSpan text, const char *prefix) {
  return ms_span_of(text.ptr + ms_span_of_text(prefix).len, text.len - ms_span_of_text(prefix).len);
}

static bool is_known_internal_directive(MsSpan rest) {
  return ms_span_is_text(rest, "data") || ms_span_is_text(rest, "clonable") ||
         ms_span_starts_with_text(rest, "status ") || ms_span_starts_with_text(rest, "words ");
}

/* Records the directive on one comment line, if it is one. */
static void read_line(MsDirectives *directives, MsSpan line, size_t offset, uint32_t line_no) {
  const MsSpan text = ms_span_trim(line);
  if (!ms_span_starts_with_text(text, "// ms:")) {
    return;
  }
  const MsSpan rest = ms_span_trim(after(text, "// ms:"));
  if (ms_span_starts_with_text(rest, "allow_effect ")) {
    const MsSpan arg = ms_span_trim(after(rest, "allow_effect "));
    if (arg.len == 0) {
      ms_directive_bad_list_push(&directives->bad, (MsDirectiveBad){.pos = {(uint32_t)offset, line_no, 1}, .text = rest});
      return;
    }
    ms_span_list_push(&directives->allow, arg);
    directives->has_allow = true;
  } else if (ms_span_starts_with_text(rest, "words ")) {
    ms_span_list_push(&directives->words, ms_span_trim(after(rest, "words ")));
  } else if (ms_span_starts_with_text(rest, "effect ")) {
    const MsSpan arg = ms_span_trim(after(rest, "effect "));
    if (arg.len == 0) {
      ms_directive_bad_list_push(&directives->bad, (MsDirectiveBad){.pos = {(uint32_t)offset, line_no, 1}, .text = rest});
      return;
    }
    ms_span_list_push(&directives->declared, arg);
  } else if (!is_known_internal_directive(rest)) {
    ms_directive_bad_list_push(&directives->bad, (MsDirectiveBad){.pos = {(uint32_t)offset, line_no, 1}, .text = rest});
  }
}

/* The line starting at `at` without its newline (and CR); `next` is where the following line starts. */
static MsSpan line_at(MsSpan source, size_t at, size_t *next) {
  size_t end = at;
  while (end < source.len && source.ptr[end] != '\n') {
    end++;
  }
  *next = end < source.len ? end + 1 : source.len + 1;
  size_t length = end - at;
  if (length > 0 && source.ptr[at + length - 1] == '\r') {
    length--;
  }
  return ms_span_of(source.ptr + at, length);
}

static bool is_comment(MsSpan line) {
  return ms_span_starts_with_text(ms_span_trim(line), "//");
}

/* The offset just past the leading comment lines of the file, or 0 when the file does not start with one. */
static size_t comment_block_end(MsSpan source) {
  size_t at = 0;
  size_t next = 0;
  while (at <= source.len && is_comment(line_at(source, at, &next))) {
    at = next;
  }
  return at;
}

MsDirectives ms_directives_header(MsSpan source) {
  MsDirectives found = {0};
  const size_t end = comment_block_end(source);
  size_t next = 0;
  if (end == 0 || end > source.len || ms_span_trim(line_at(source, end, &next)).len != 0) {
    return found;
  }
  uint32_t line_no = 1;
  for (size_t cursor = 0; cursor < end; line_no++) {
    read_line(&found, line_at(source, cursor, &next), cursor, line_no);
    cursor = next;
  }
  return found;
}

uint32_t *ms_line_starts(MsArena *arena, MsSpan source, uint32_t *count) {
  uint32_t lines = 1;
  for (size_t at = 0; at < source.len; at++) {
    lines += source.ptr[at] == '\n' ? 1u : 0u;
  }
  uint32_t *starts = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, lines);
  uint32_t line = 1;
  starts[0] = 0;
  for (size_t at = 0; at < source.len; at++) {
    if (source.ptr[at] == '\n') {
      starts[line++] = (uint32_t)at + 1;
    }
  }
  *count = lines;
  return starts;
}

MsDirectives ms_directives_above(MsSpan source, const uint32_t *line_starts, uint32_t line_count, uint32_t line) {
  MsDirectives found = {0};
  const size_t above = line > 0 ? line - 1 : 0; /* the 0-based index of the line above the declaration, plus one */
  if (above == 0) {
    return found;
  }
  uint32_t cur_line = (uint32_t)above;
  size_t start = above - 1 < line_count ? line_starts[above - 1] : SIZE_MAX;
  while (start != SIZE_MAX) {
    size_t next = 0;
    const MsSpan text = line_at(source, start, &next);
    if (!ms_span_starts_with_text(ms_span_trim(text), "//")) {
      break;
    }
    read_line(&found, text, start, cur_line);
    if (start == 0) {
      break;
    }
    start--; /* the newline that ends the line above */
    while (start > 0 && source.ptr[start - 1] != '\n') {
      start--;
    }
    if (cur_line > 1) {
      cur_line--;
    }
  }
  return found;
}

bool ms_effect_matches(MsSpan pattern, MsSpan effect) {
  if (ms_span_is_text(pattern, "*")) {
    return true;
  }
  if (ms_span_ends_with_text(pattern, ".*")) {
    const MsSpan prefix = ms_span_of(pattern.ptr, pattern.len - 2);
    return ms_span_starts_with(effect, prefix) && effect.len > prefix.len && effect.ptr[prefix.len] == '.';
  }
  if (ms_span_starts_with_text(pattern, "*.")) {
    const MsSpan suffix = ms_span_of(pattern.ptr + 2, pattern.len - 2);
    size_t dot = effect.len;
    while (dot > 0 && effect.ptr[dot - 1] != '.') {
      dot--;
    }
    return dot > 0 && ms_span_equal(ms_span_of(effect.ptr + dot, effect.len - dot), suffix);
  }
  return ms_span_equal(pattern, effect);
}
