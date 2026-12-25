/* lsp/lsp_text.c: UTF-16 positions and the forgiving token scanner behind diagnostic ranges. Text may be malformed: an invalid byte counts as one UTF-16 unit. */
#include <string.h>

#include "base/alloc.h"
#include "compiler/syntax/lex.h"
#include "base/utf8.h"
#include "lsp/lsp_internal.h"
#include "base/path.h"
#include "base/message.h"
#include "base/cstr.h"
#include "base/chars.h"
#include <stdlib.h>
#include <stdio.h>
#include "tooling/decl_header.h"

static bool is_identifier(uint8_t b) {
  return b == '_' || (b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z');
}

/* The UTF-16 width and byte size of the first rune of `bytes`; an invalid byte is one unit and one byte. */
static void rune_width(const uint8_t *bytes, size_t length, size_t *width, size_t *size) {
  const MsRune rune = ms_utf8_decode(bytes, length);
  *size = rune.width;
  *width = (rune.rune == MS_RUNE_ERROR && rune.width == 1) ? 1 : (rune.rune >= 0x10000 ? 2 : 1);
}

static size_t lsp_utf16_length(MsSpan bytes) {
  size_t length = 0;
  for (size_t at = 0; at < bytes.len;) {
    size_t width, size;
    rune_width(bytes.ptr + at, bytes.len - at, &width, &size);
    length += width;
    at += size;
  }
  return length;
}

LspPosition lsp_position(MsSpan source, size_t offset) {
  if (offset > source.len) offset = source.len;
  size_t line = 0, start = 0;
  for (size_t i = 0; i < offset; i++) {
    if (source.ptr[i] == '\n') {
      line++;
      start = i + 1;
    }
  }
  return (LspPosition){line, lsp_utf16_length(ms_span_of(source.ptr + start, offset - start))};
}

void lsp_lines_init(LspLines *lines, MsSpan source) {
  size_t count = 1;
  for (size_t i = 0; i < source.len; i++) {
    count += source.ptr[i] == '\n' ? 1u : 0u;
  }
  lines->source = source;
  lines->count = count;
  lines->starts = ms_alloc(sizeof(size_t) * count);
  size_t line = 1;
  lines->starts[0] = 0;
  for (size_t i = 0; i < source.len; i++) {
    if (source.ptr[i] == '\n') {
      lines->starts[line++] = i + 1;
    }
  }
}

void lsp_lines_free(LspLines *lines) {
  ms_free(lines->starts);
  *lines = (LspLines){0};
}

LspPosition lsp_lines_position(const LspLines *lines, size_t offset) {
  if (offset > lines->source.len) offset = lines->source.len;
  size_t low = 0, high = lines->count; /* the last line starting at or before the offset */
  while (high - low > 1) {
    const size_t mid = low + (high - low) / 2;
    if (lines->starts[mid] <= offset) low = mid;
    else high = mid;
  }
  const size_t start = lines->starts[low];
  return (LspPosition){low, lsp_utf16_length(ms_span_of(lines->source.ptr + start, offset - start))};
}

bool lsp_offset(MsSpan source, LspPosition position, bool clamp, size_t *offset) {
  size_t at = 0;
  for (size_t line = 0; line < position.line; line++) {
    const uint8_t *newline = at < source.len ? memchr(source.ptr + at, '\n', source.len - at) : NULL;
    if (newline == NULL) {
      if (!clamp) return false;
      *offset = source.len;
      return true;
    }
    at = (size_t)(newline - source.ptr) + 1;
  }
  size_t column = 0;
  while (at < source.len && source.ptr[at] != '\n' && source.ptr[at] != '\r') {
    if (column == position.character) {
      *offset = at;
      return true;
    }
    size_t width, size;
    rune_width(source.ptr + at, source.len - at, &width, &size);
    column += width;
    at += size;
    if (column > position.character) return false;
  }
  if (column != position.character && !clamp) return false;
  *offset = at;
  return true;
}

static bool starts(MsSpan source, size_t at, const char *text) {
  return ms_span_starts_with_text(ms_span_of(source.ptr + at, source.len - at), text);
}

/* One comment token per line, so clients that do not take multi-line tokens still color it. */
static void push_comment(LspTokenList *tokens, MsSpan source, size_t start, size_t end) {
  size_t line = start;
  while (line < end) {
    size_t stop = line;
    while (stop < end && source.ptr[stop] != '\n') stop++;
    if (stop > line) lsp_token_list_push(tokens, (LspEditorToken){LSP_TOKEN_COMMENT, line, stop});
    line = stop + 1;
  }
}

/* Names and other characters in `source[at, end)`, which holds no comment or text. */
static void push_plain(LspTokenList *tokens, MsSpan source, size_t at, size_t end) {
  while (at < end) {
    const size_t start = at;
    const uint8_t b = source.ptr[at];
    if (b == ' ' || b == '\r' || b == '\t') {
      at++;
    } else if (is_identifier(b)) {
      while (at < end && is_identifier(source.ptr[at])) at++;
      lsp_token_list_push(tokens, (LspEditorToken){LSP_TOKEN_NAME, start, at});
    } else {
      size_t width, size;
      rune_width(source.ptr + at, end - at, &width, &size);
      at += size;
      lsp_token_list_push(tokens, (LspEditorToken){LSP_TOKEN_CHAR, start, at});
    }
  }
}

/* The tokens of `source`, forgiving of anything that does not lex. The lexer decides where comments and text
 * literals end, so this cannot disagree with the compiler about them. */
void lsp_scan_tokens(MsSpan source, LspTokenList *tokens) {
  MsArena arena = ms_arena_new();
  MsSkimSpan *spans = NULL;
  const size_t count = ms_lex_skim(&arena, source, &spans);
  size_t at = 0;
  for (size_t i = 0; i < count; i++) {
    push_plain(tokens, source, at, spans[i].start);
    if (spans[i].kind == MS_SKIM_COMMENT) push_comment(tokens, source, spans[i].start, spans[i].end);
    else lsp_token_list_push(tokens, (LspEditorToken){LSP_TOKEN_STRING, spans[i].start, spans[i].end});
    at = spans[i].end;
  }
  push_plain(tokens, source, at, source.len);
  ms_arena_free(&arena);
}

bool lsp_literal_closed(MsSpan source, const LspEditorToken *token) {
  size_t open = 1;
  if (source.ptr[token->start] == 'r' || source.ptr[token->start] == 'f') open = 2;
  const size_t length = token->end - token->start;
  const bool triple = length >= open + 2 && source.ptr[token->start + open] == '"' && source.ptr[token->start + open + 1] == '"' &&
                      (open == 1 || source.ptr[token->start + open - 1] == '"');
  if (source.ptr[token->start] == '"' && length >= 3 && source.ptr[token->start + 1] == '"' && source.ptr[token->start + 2] == '"') {
    return length >= 6 && source.ptr[token->end - 1] == '"' && source.ptr[token->end - 2] == '"' && source.ptr[token->end - 3] == '"';
  }
  if (triple || (open == 2 && length >= 4 && source.ptr[token->start + 2] == '"' && source.ptr[token->start + 3] == '"')) {
    return length >= 7 && source.ptr[token->end - 1] == '"' && source.ptr[token->end - 2] == '"' && source.ptr[token->end - 3] == '"';
  }
  if (length < open + 1 || source.ptr[token->end - 1] != '"') return false;
  if (source.ptr[token->start] == 'r') return true;
  size_t slashes = 0;
  while (token->end - 2 - slashes > token->start + open - 1 && source.ptr[token->end - 2 - slashes] == '\\') slashes++;
  return slashes % 2 == 0;
}

/* Where a diagnostic at `offset` inside `token` ends. A text literal is one token, but a diagnostic inside its
 * interpolation (`{name}`) covers only the name there, not the rest of the literal. */
static size_t diagnostic_end(MsSpan source, const LspEditorToken *token, size_t offset) {
  if (token->kind != LSP_TOKEN_STRING || offset == token->start) return token->end;
  size_t name = 0;
  while (offset + name < token->end && is_identifier(source.ptr[offset + name])) name++;
  return name == 0 ? token->end : offset + name;
}

LspRange lsp_diagnostic_range_in(const LspLines *lines, const LspTokenList *tokens, size_t offset) {
  const LspPosition start = lsp_lines_position(lines, offset);
  LspRange range = {start, start};
  size_t lo = 0, hi = tokens->len;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    const LspEditorToken *token = &tokens->ptr[mid];
    if (offset < token->start) hi = mid;
    else if (offset >= token->end) lo = mid + 1;
    else {
      range.end = lsp_lines_position(lines, diagnostic_end(lines->source, token, offset));
      break;
    }
  }
  return range;
}

LspRange lsp_diagnostic_range(MsSpan source, size_t offset) {
  LspLines lines;
  lsp_lines_init(&lines, source);
  LspTokenList tokens = {0};
  lsp_scan_tokens(source, &tokens);
  const LspRange range = lsp_diagnostic_range_in(&lines, &tokens, offset);
  lsp_token_list_free(&tokens);
  lsp_lines_free(&lines);
  return range;
}

bool lsp_header(MsSpan source, size_t offset, MsSpan name, size_t *at) {
  if (offset > source.len || name.len == 0) return false;
  size_t start = offset;
  if (starts(source, start, "\r\n")) start += 2;
  else if (starts(source, start, "\n")) start += 1;
  size_t end = start;
  while (end < source.len && source.ptr[end] != '\n') end++;
  const MsSpan line = ms_span_of(source.ptr + start, end - start);
  LspTokenList tokens = {0};
  lsp_scan_tokens(line, &tokens);
  bool found = false;
  for (size_t i = 0; i < tokens.len && !found; i++) {
    const LspEditorToken *token = &tokens.ptr[i];
    if (token->kind == LSP_TOKEN_NAME && ms_span_equal(ms_span_of(line.ptr + token->start, token->end - token->start), name)) {
      *at = start + token->start;
      found = true;
    }
  }
  lsp_token_list_free(&tokens);
  return found;
}

bool lsp_line_opens_suite(MsSpan line) {
  LspTokenList tokens = {0};
  lsp_scan_tokens(line, &tokens);
  bool opens = false;
  for (size_t i = tokens.len; i > 0; i--) {
    const LspEditorToken *token = &tokens.ptr[i - 1];
    if (token->kind == LSP_TOKEN_COMMENT) continue;
    opens = token->kind == LSP_TOKEN_CHAR && line.ptr[token->start] == '{';
    break;
  }
  lsp_token_list_free(&tokens);
  return opens;
}

bool lsp_function_detail(MsArena *arena, MsStrBuild *detail, MsSpan source, size_t offset, MsSpan name) {
  size_t at;
  if (name.len == 0 || !lsp_header(source, offset, name, &at)) return false;
  const MsSpan signature = ms_declaration_signature(arena, source, at, name, NULL);
  ms_strbuild_append(detail, signature);
  return signature.len > 0;
}

/* ---- JSON-RPC framing (merged from lsp_frame.c) ---- */
/* lsp/lsp_frame.c: `Content-Length` framing and JSON text for `ms lsp`. */
#include <ctype.h>



enum { MAX_HEADER = 8192, MAX_BODY = 16 << 20 };

/* Reads one header line without its terminator into `line`; false at end of input with nothing read. */
static LspFrameStatus read_line(FILE *input, MsStrBuild *line, size_t *header_size, const char **error) {
  size_t read = 0;
  for (;;) {
    const int c = fgetc(input);
    if (c == EOF) {
      if (read == 0 && *header_size == 0) return LSP_FRAME_EOF;
      *error = "unexpected EOF";
      return LSP_FRAME_FAILED;
    }
    read++;
    (*header_size)++;
    if (*header_size > MAX_HEADER) {
      *error = "protocol header exceeds 8192 bytes";
      return LSP_FRAME_FAILED;
    }
    if (c == '\n') return LSP_FRAME_OK;
    ms_strbuild_append_byte(line, (uint8_t)c);
  }
}

static bool header_is_length(const uint8_t *key, size_t length) {
  static const char NAME[] = "content-length";
  if (length != sizeof NAME - 1) return false;
  for (size_t i = 0; i < length; i++) {
    if (tolower(key[i]) != NAME[i]) return false;
  }
  return true;
}

LspFrameStatus lsp_read_frame(FILE *input, MsStrBuild *body, const char **error) {
  bool have_length = false;
  size_t length = 0, header_size = 0;
  for (;;) {
    MsStrBuild line = ms_strbuild_new();
    const LspFrameStatus status = read_line(input, &line, &header_size, error);
    if (status != LSP_FRAME_OK) {
      ms_strbuild_free(&line);
      return status;
    }
    const MsSpan text = ms_span_trim(ms_strbuild_span(&line));
    if (text.len == 0) {
      ms_strbuild_free(&line);
      break;
    }
    const uint8_t *colon = memchr(text.ptr, ':', text.len);
    if (colon == NULL) {
      ms_strbuild_free(&line);
      *error = "malformed protocol header";
      return LSP_FRAME_FAILED;
    }
    const size_t key_len = (size_t)(colon - text.ptr);
    if (key_len == 14 && header_is_length(text.ptr, key_len)) {
      if (have_length) {
        ms_strbuild_free(&line);
        *error = "duplicate Content-Length";
        return LSP_FRAME_FAILED;
      }
      const MsSpan value = ms_span_trim(ms_span_of(colon + 1, text.len - key_len - 1));
      size_t number = 0;
      bool valid = value.len > 0 && value.len < 12;
      for (size_t i = 0; valid && i < value.len; i++) {
        if (value.ptr[i] < '0' || value.ptr[i] > '9') valid = false;
        else number = number * 10 + (size_t)(value.ptr[i] - '0');
      }
      if (!valid || number > MAX_BODY) {
        ms_strbuild_free(&line);
        *error = "invalid Content-Length";
        return LSP_FRAME_FAILED;
      }
      have_length = true;
      length = number;
    }
    ms_strbuild_free(&line);
  }
  if (!have_length) {
    *error = "invalid Content-Length";
    return LSP_FRAME_FAILED;
  }
  ms_strbuild_clear(body);
  if (length > 0) {
    uint8_t *dst = ms_list_extend(&body->bytes, 1, length);
    size_t got = 0;
    while (got < length) {
      const size_t n = fread(dst + got, 1, length - got, input);
      if (n == 0) {
        body->bytes.len = got;
        *error = "unexpected EOF";
        return LSP_FRAME_FAILED;
      }
      got += n;
    }
  }
  return LSP_FRAME_OK;
}

void lsp_write_frame(FILE *output, MsSpan body) {
  (void)fprintf(output, "Content-Length: %zu\r\n\r\n", body.len);
  (void)fwrite(body.ptr, 1, body.len, output);
  (void)fflush(output);
}

/* A range as the JSON object LSP carries. */
void lsp_json_range(MsStrBuild *out, LspRange range) {
  ms_strbuild_printf(out, "{\"start\":{\"line\":%zu,\"character\":%zu},\"end\":{\"line\":%zu,\"character\":%zu}}",
                     range.start.line, range.start.character, range.end.line, range.end.character);
}

void lsp_json_string(MsStrBuild *out, MsSpan text) {
  ms_strbuild_append_byte(out, '"');
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t c = text.ptr[i];
    if (c == '"' || c == '\\') {
      ms_strbuild_append_byte(out, '\\');
      ms_strbuild_append_byte(out, c);
    } else if (c == '\n') {
      ms_strbuild_append_text(out, "\\n");
    } else if (c == '\r') {
      ms_strbuild_append_text(out, "\\r");
    } else if (c == '\t') {
      ms_strbuild_append_text(out, "\\t");
    } else if (c < 0x20) {
      ms_strbuild_printf(out, "\\u%04x", (unsigned)c);
    } else {
      ms_strbuild_append_byte(out, c);
    }
  }
  ms_strbuild_append_byte(out, '"');
}

/* ---- URI conversion (merged from lsp_uri.c) ---- */
/* lsp/lsp_uri.c: `file:` and `manuscript-stdlib:` URIs. */
#include <ctype.h>

#include "base/utf8.h"

bool lsp_uri_is_standard_library(MsSpan uri) {
  return ms_span_starts_with_text(uri, "manuscript-stdlib:");
}

bool lsp_uri_standard_module(MsSpan uri, MsSpan *name) {
  const MsSpan scheme = ms_span_of_text("manuscript-stdlib:");
  if (!ms_span_starts_with(uri, scheme)) return false;
  size_t skip = scheme.len;
  if (ms_span_starts_with_text(ms_span_of(uri.ptr + skip, uri.len - skip), "///")) {
    skip += 3;
  } else if (ms_span_starts_with_text(ms_span_of(uri.ptr + skip, uri.len - skip), "/") &&
             !ms_span_starts_with_text(ms_span_of(uri.ptr + skip, uri.len - skip), "//")) {
    skip += 1;
  } else {
    return false;
  }
  *name = ms_span_of(uri.ptr + skip, uri.len - skip);
  return true;
}

void lsp_normalize_uris(MsArena *arena, MsJson *node) {
  if (node == NULL) return;
  for (size_t i = 0; i < node->count; i++) {
    MsJson *child = node->items[i];
    if (node->kind == MS_JSON_OBJECT && child->kind == MS_JSON_STRING && ms_span_is_text(node->keys[i], "uri")) {
      MsSpan name = {0};
      if (!lsp_uri_standard_module(child->text, &name)) continue;
      MsStrBuild canonical = ms_strbuild_new();
      ms_strbuild_append_text(&canonical, "manuscript-stdlib:///");
      ms_strbuild_append(&canonical, name);
      child->text = ms_arena_copy(arena, ms_strbuild_span(&canonical));
      ms_strbuild_free(&canonical);
    } else {
      lsp_normalize_uris(arena, child);
    }
  }
}

/* Percent-decodes `text` into `out`; false for a bad escape or bytes that are not UTF-8. */
static bool unescape(MsSpan text, MsStrBuild *out) {
  for (size_t at = 0; at < text.len;) {
    if (text.ptr[at] != '%') {
      ms_strbuild_append_byte(out, text.ptr[at++]);
      continue;
    }
    if (at + 3 > text.len) return false;
    const int high = ms_hex_value(text.ptr[at + 1]), low = ms_hex_value(text.ptr[at + 2]);
    if (high < 0 || low < 0) return false;
    ms_strbuild_append_byte(out, (uint8_t)(high * 16 + low));
    at += 3;
  }
  const MsSpan decoded = ms_strbuild_span(out);
  return ms_utf8_is_valid(decoded.ptr, decoded.len);
}

static bool is_file_scheme(const uint8_t *text, size_t length) {
  if (length != 4) return false;
  for (size_t i = 0; i < 4; i++) {
    if (tolower(text[i]) != "file"[i]) return false;
  }
  return true;
}

typedef struct Url {
  bool scheme_file;
  MsSpan host;
  MsStrBuild path;
} Url;

/* Parses a URI the way Go's url.Parse does for the shapes editors send. False when it is malformed. */
static bool parse(MsSpan raw, Url *url) {
  *url = (Url){.path = ms_strbuild_new()};
  MsSpan rest = raw;
  const uint8_t *colon = memchr(rest.ptr, ':', rest.len);
  bool has_scheme = false;
  if (colon != NULL) {
    const size_t length = (size_t)(colon - rest.ptr);
    bool valid = length > 0 && isalpha(rest.ptr[0]);
    for (size_t i = 0; valid && i < length; i++) {
      const uint8_t c = rest.ptr[i];
      valid = isalnum(c) || c == '+' || c == '-' || c == '.';
    }
    if (valid) {
      has_scheme = true;
      url->scheme_file = is_file_scheme(rest.ptr, length);
      rest = ms_span_of(colon + 1, rest.len - length - 1);
    } else if (length == 0) {
      return false;
    }
  }
  const uint8_t *cut = memchr(rest.ptr, '#', rest.len);
  if (cut != NULL) rest.len = (size_t)(cut - rest.ptr);
  cut = memchr(rest.ptr, '?', rest.len);
  if (cut != NULL) rest.len = (size_t)(cut - rest.ptr);
  if (rest.len >= 2 && rest.ptr[0] == '/' && rest.ptr[1] == '/') {
    const MsSpan after = ms_span_of(rest.ptr + 2, rest.len - 2);
    const uint8_t *slash = memchr(after.ptr, '/', after.len);
    const size_t end = slash == NULL ? after.len : (size_t)(slash - after.ptr);
    url->host = ms_span_of(after.ptr, end);
    rest = ms_span_of(after.ptr + end, after.len - end);
  } else if (!has_scheme && memchr(rest.ptr, ':', rest.len) != NULL) {
    const uint8_t *slash = memchr(rest.ptr, '/', rest.len);
    const size_t first = slash == NULL ? rest.len : (size_t)(slash - rest.ptr);
    if (memchr(rest.ptr, ':', first) != NULL) return false;
  }
  return unescape(rest, &url->path);
}

bool lsp_uri_is_malformed_file(MsSpan uri) {
  if (uri.len < 5) return false;
  for (size_t i = 0; i < 5; i++) {
    if (tolower(uri.ptr[i]) != "file:"[i]) return false;
  }
  Url url;
  const bool ok = parse(uri, &url);
  ms_strbuild_free(&url.path);
  return !ok;
}

void lsp_uri_filename(MsSpan uri, MsStrBuild *out) {
  Url url;
  if (!parse(uri, &url) || !url.scheme_file) {
    ms_strbuild_append(out, uri);
    ms_strbuild_free(&url.path);
    return;
  }
  MsSpan path = ms_strbuild_span(&url.path);
#ifdef _WIN32
  if (url.host.len > 0) {
    ms_strbuild_append_text(out, "//");
    ms_strbuild_append(out, url.host);
    ms_strbuild_append(out, path);
  } else {
    /* `/D:/dir` is the drive path `D:/dir`. */
    const bool drive = path.len >= 3 && path.ptr[0] == '/' && isalpha(path.ptr[1]) && path.ptr[2] == ':' &&
                       (path.len == 3 || path.ptr[3] == '/');
    ms_strbuild_append(out, drive ? ms_span_of(path.ptr + 1, path.len - 1) : path);
  }
#else
  ms_strbuild_append(out, path);
#endif
  ms_strbuild_free(&url.path);
}

static void escape_path(MsStrBuild *out, MsSpan path) {
  for (size_t i = 0; i < path.len; i++) {
    const uint8_t b = path.ptr[i];
    if (isalnum(b) || (b != 0 && memchr("-_.~$&+,/:;=@", b, 13) != NULL)) ms_strbuild_append_byte(out, b);
    else ms_strbuild_printf(out, "%%%02X", (unsigned)b);
  }
}

void lsp_file_uri(MsSpan path, MsStrBuild *out) {
  ms_strbuild_append_text(out, "file://");
#ifdef _WIN32
  MsStrBuild fixed = ms_strbuild_new();
  for (size_t i = 0; i < path.len; i++) ms_strbuild_append_byte(&fixed, path.ptr[i] == '\\' ? '/' : path.ptr[i]);
  MsSpan p = ms_strbuild_span(&fixed);
  if (ms_span_starts_with_text(p, "//?/UNC/")) {
    escape_path(out, ms_span_of(p.ptr + 8, p.len - 8));
    ms_strbuild_free(&fixed);
    return;
  }
  if (ms_span_starts_with_text(p, "//?/")) {
    p = ms_span_of(p.ptr + 4, p.len - 4);
  } else if (ms_span_starts_with_text(p, "//")) {
    escape_path(out, ms_span_of(p.ptr + 2, p.len - 2));
    ms_strbuild_free(&fixed);
    return;
  }
  if (p.len >= 2 && p.ptr[0] != '/' && p.ptr[1] == ':') ms_strbuild_append_byte(out, '/');
  escape_path(out, p);
  ms_strbuild_free(&fixed);
#else
  escape_path(out, path);
#endif
}
