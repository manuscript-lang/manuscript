/* Owns decl_header.h. */
#include "tooling/decl_header.h"

#include "base/message.h"
#include "base/strbuild.h"
#include "tooling/format.h"

static bool is_word_byte(uint8_t c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* Whether `fn` stands as a word in `text`. */
static bool has_fn_word(MsSpan text) {
  for (size_t i = 0; i + 1 < text.len; i++) {
    if (text.ptr[i] != 'f' || text.ptr[i + 1] != 'n') continue;
    if (i > 0 && is_word_byte(text.ptr[i - 1])) continue;
    if (i + 2 < text.len && is_word_byte(text.ptr[i + 2])) continue;
    return true;
  }
  return false;
}

static bool is_ws(uint8_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* Advances past a line or block comment starting at `i`, returning the byte offset after it (or `i` if none). */
static size_t skip_comment(MsSpan s, size_t i) {
  if (i + 1 >= s.len || s.ptr[i] != '/') return i;
  if (s.ptr[i + 1] == '/') {
    i += 2;
    while (i < s.len && s.ptr[i] != '\n') i++;
    return i;
  }
  if (s.ptr[i + 1] == '*') {
    i += 2;
    while (i + 1 < s.len && !(s.ptr[i] == '*' && s.ptr[i + 1] == '/')) i++;
    return i + 1 < s.len ? i + 2 : s.len;
  }
  return i;
}

static size_t skip_ws_and_comments(MsSpan s, size_t i) {
  for (;;) {
    while (i < s.len && is_ws(s.ptr[i])) i++;
    const size_t next = skip_comment(s, i);
    if (next == i) return i;
    i = next;
  }
}

/* Where the header ends: the body's `{` or `...`, or the end of the line, outside brackets, comments and strings. */
static size_t header_end(MsSpan source, size_t from) {
  int depth = 0;
  for (size_t i = from; i < source.len; i++) {
    const size_t after = skip_comment(source, i);
    if (after > i) {
      i = after - 1;
      continue;
    }
    const uint8_t c = source.ptr[i];
    if (c == '"') {
      const bool raw = i > from && source.ptr[i - 1] == 'r' && (i < from + 2 || !is_word_byte(source.ptr[i - 2]));
      for (i++; i < source.len && source.ptr[i] != '"' && source.ptr[i] != '\n'; i++) {
        if (!raw && source.ptr[i] == '\\' && i + 1 < source.len) i++;
      }
    } else if (c == '\'') {
      for (i++; i < source.len && source.ptr[i] != '\'' && source.ptr[i] != '\n'; i++) {
        if (source.ptr[i] == '\\' && i + 1 < source.len) i++;
      }
    } else if (c == '(' || c == '[') {
      depth++;
    } else if (c == ')' || c == ']') {
      if (depth > 0) depth--;
    } else if (depth == 0 && (c == '{' || c == '\n')) {
      return i;
    } else if (depth == 0 && c == '=' && i + 1 < source.len && source.ptr[i + 1] == '>') {
      return i;
    } else if (depth == 0 && c == '.' && i + 2 < source.len && source.ptr[i + 1] == '.' && source.ptr[i + 2] == '.') {
      return i;
    }
  }
  return source.len;
}

static MsSpan trim(MsSpan s) {
  size_t from = 0;
  size_t to = s.len;
  while (from < to && is_ws(s.ptr[from])) from++;
  while (to > from && is_ws(s.ptr[to - 1])) to--;
  return ms_span_of(s.ptr + from, to - from);
}

/* The header laid out by the formatter: wrapped in an empty body so it parses as a declaration. A header with no body
 * (an interface operation) is not a module, so it keeps its source words. */
static MsSpan formatted(MsArena *arena, MsSpan header) {
  MsStrBuild wrapped = ms_strbuild_new();
  ms_strbuild_append(&wrapped, header);
  ms_strbuild_append_text(&wrapped, " {\n}\n");
  MsStrBuild out = ms_strbuild_new();
  MsDiag diag = {0};
  MsSpan result = header;
  if (ms_format(arena, ms_strbuild_span(&wrapped), &out, &diag)) {
    MsSpan text = trim(ms_strbuild_span(&out));
    while (text.len > 0 && text.ptr[text.len - 1] != '{') text.len--;
    if (text.len > 0) {
      text.len--;
      result = trim(text);
    }
  }
  const MsSpan kept = ms_arena_copy(arena, result);
  ms_strbuild_free(&wrapped);
  ms_strbuild_free(&out);
  return kept;
}

/* The written header of the function declared on the line holding `offset`, and where `offset` falls in it. Empty when the
 * line declares no function. */
static MsSpan raw_header(MsSpan source, size_t offset) {
  if (offset > source.len) return ms_span_of(NULL, 0);
  size_t start = offset;
  while (start > 0 && source.ptr[start - 1] != '\n') start--;
  while (start < offset && (source.ptr[start] == ' ' || source.ptr[start] == '\t')) start++;
  if (!has_fn_word(ms_span_of(source.ptr + start, offset - start))) return ms_span_of(NULL, 0);
  const size_t end = header_end(source, offset);
  return ms_span_of(source.ptr + start, end - start);
}

MsSpan ms_declaration_header(MsArena *arena, MsSpan source, size_t offset) {
  const MsSpan raw = raw_header(source, offset);
  return raw.len == 0 ? raw : formatted(arena, trim(raw));
}

static bool is_modifier(MsSpan word) {
  return ms_span_is_text(word, "move") || ms_span_is_text(word, "var") || ms_span_is_text(word, "hold");
}

/* The written type of one parameter `segment` (`move name Type = default`): its start and end, or false when it has none. */
static bool parameter_type(MsSpan segment, size_t *from, size_t *to) {
  size_t at = 0;
  for (;;) {
    at = skip_ws_and_comments(segment, at);
    size_t word_end = at;
    while (word_end < segment.len && is_word_byte(segment.ptr[word_end])) word_end++;
    if (word_end == at) return false;
    if (!is_modifier(ms_span_of(segment.ptr + at, word_end - at))) {
      at = word_end; /* past the name */
      break;
    }
    at = word_end;
  }
  at = skip_ws_and_comments(segment, at);
  if (at >= segment.len || segment.ptr[at] == '=') return false;
  size_t end = at;
  int depth = 0;
  for (size_t i = at; i < segment.len; i++) {
    const size_t after = skip_comment(segment, i);
    if (after > i) {
      i = after - 1;
      continue;
    }
    const uint8_t c = segment.ptr[i];
    if (c == '"' || c == '\'') {
      const bool raw = c == '"' && i > at && segment.ptr[i - 1] == 'r' && (i < at + 2 || !is_word_byte(segment.ptr[i - 2]));
      for (i++; i < segment.len && segment.ptr[i] != c && segment.ptr[i] != '\n'; i++) {
        if (!raw && segment.ptr[i] == '\\' && i + 1 < segment.len) i++;
      }
      end = i < segment.len ? i + 1 : segment.len;
      continue;
    }
    depth += (c == '(' || c == '[') - (c == ')' || c == ']');
    if (depth == 0 && c == '=') break;
    if (!is_ws(c)) end = i + 1;
  }
  *from = at;
  *to = end;
  return end > at;
}

/* Where `name` stands in `text` as a declared name: after a space or `.`, before `(` or `[`. SIZE_MAX when it does not. */
static size_t name_at(MsSpan text, MsSpan name) {
  for (size_t i = 0; i + name.len < text.len; i++) {
    if (!ms_span_equal(ms_span_of(text.ptr + i, name.len), name) || (i > 0 && text.ptr[i - 1] != ' ' && text.ptr[i - 1] != '.')) continue;
    const uint8_t next = text.ptr[i + name.len];
    if (next == '(' || next == '[') return i;
  }
  return SIZE_MAX;
}

/* The written header with `types` in place of its parameter and result types. */
static void substitute(MsStrBuild *out, MsSpan raw, size_t rel, MsSpan name, const MsSigTypes *types) {
  size_t open = rel + name.len;
  while (open < raw.len && raw.ptr[open] != '(') {
    const size_t after = skip_comment(raw, open);
    if (after > open) {
      open = after;
      continue;
    }
    if (raw.ptr[open] == '[') {
      int depth = 0;
      for (; open < raw.len; open++) {
        const size_t c_after = skip_comment(raw, open);
        if (c_after > open) {
          open = c_after - 1;
          continue;
        }
        depth += (raw.ptr[open] == '[') - (raw.ptr[open] == ']');
        if (depth == 0) break;
      }
    }
    open++;
  }
  if (open >= raw.len) {
    ms_strbuild_append(out, raw);
    return;
  }
  ms_strbuild_append(out, ms_span_of(raw.ptr, open + 1));
  size_t at = open + 1;
  size_t index = 0;
  int depth = 0;
  uint8_t quote = 0;
  bool raw_str = false;
  bool escape = false;
  size_t segment_start = at;
  for (; at <= raw.len; at++) {
    const uint8_t c = at < raw.len ? raw.ptr[at] : ')';
    if (quote != 0 && at < raw.len) {
      if (escape) escape = false;
      else if (!raw_str && c == '\\') escape = true;
      else if (c == quote) {
        quote = 0;
        raw_str = false;
      }
      continue;
    }
    if (at < raw.len) {
      const size_t after = skip_comment(raw, at);
      if (after > at) {
        at = after - 1;
        continue;
      }
    }
    if (at < raw.len && (c == '"' || c == '\'')) {
      quote = c;
      raw_str = c == '"' && at > 0 && raw.ptr[at - 1] == 'r' && (at < 2 || !is_word_byte(raw.ptr[at - 2]));
      continue;
    }
    if (c == '(' || c == '[' || c == '{') depth++;
    const bool close = c == ')' && depth == 0;
    if (c == ')' || c == ']' || c == '}') depth--;
    if (!close && !(c == ',' && depth == 0)) continue;
    const MsSpan segment = ms_span_of(raw.ptr + segment_start, at - segment_start);
    size_t from, to;
    if (index < types->count && types->params[index].len > 0 && parameter_type(segment, &from, &to)) {
      ms_strbuild_append(out, ms_span_of(segment.ptr, from));
      if (segment.ptr[from] == '&' && types->params[index].ptr[0] != '&') ms_strbuild_append_byte(out, '&');
      ms_strbuild_append(out, types->params[index]);
      ms_strbuild_append(out, ms_span_of(segment.ptr + to, segment.len - to));
    } else {
      ms_strbuild_append(out, segment);
    }
    index++;
    if (close) break;
    ms_strbuild_append_byte(out, ',');
    segment_start = at + 1;
  }
  ms_strbuild_append_byte(out, ')');
  const size_t rest_from = at + 1 < raw.len ? at + 1 : raw.len;
  const size_t rest_code = skip_ws_and_comments(raw, rest_from);
  MsSpan rest = trim(ms_span_of(raw.ptr + rest_code, raw.len - rest_code));
  ms_strbuild_append_byte(out, ' ');
  if (types->result.len > 0 && rest.len > 0) {
    if (rest.ptr[0] == '&') ms_strbuild_append_byte(out, '&');
    ms_strbuild_append(out, types->result);
  } else {
    ms_strbuild_append(out, trim(ms_span_of(raw.ptr + rest_from, raw.len - rest_from)));
  }
}

MsSpan ms_signature_text(MsArena *arena, MsSpan raw, MsSpan name, const MsSigTypes *types) {
  const size_t rel = name_at(raw, name);
  if (rel == SIZE_MAX) return ms_span_of(NULL, 0);
  MsStrBuild written = ms_strbuild_new();
  if (types != NULL) {
    substitute(&written, raw, rel, name, types);
  } else {
    ms_strbuild_append(&written, raw);
  }
  const MsSpan header = formatted(arena, trim(ms_strbuild_span(&written)));
  ms_strbuild_free(&written);
  const size_t at = name_at(header, name);
  return at == SIZE_MAX ? ms_span_of(NULL, 0) : ms_span_of(header.ptr + at + name.len, header.len - at - name.len);
}

MsSpan ms_declaration_signature(MsArena *arena, MsSpan source, size_t offset, MsSpan name, const MsSigTypes *types) {
  const MsSpan raw = raw_header(source, offset);
  return raw.len == 0 ? raw : ms_signature_text(arena, raw, name, types);
}
