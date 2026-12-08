/* Owns editor recovery parsing: line declaration rules, statement recovery, and independent chunk parsing. */
#include "base/chars.h"
#include "base/list.h"
#include "base/sort.h"
#include "compiler/syntax/parse.h"

MS_LIST_DEFINE(DiagList, diag_list, MsDiag)
MS_LIST_DEFINE(LineList, line_list, MsSpan)
MS_LIST_DEFINE(OffsetList, offset_list, size_t)
MS_LIST_DEFINE(ImportBuf, import_buf, MsImport)
MS_LIST_DEFINE(DeclBuf, decl_buf, MsDecl *)
MS_LIST_DEFINE(RangeBuf, range_buf, MsOffsetRange)

typedef struct Partial {
  MsArena *arena;
  MsNames *names;
} Partial;

/* A probe records the parse of one candidate root: where it ends, and its error. */
typedef struct Probe {
  size_t start, end;
  bool failed;
  MsDiag error;
} Probe;

MS_LIST_DEFINE(ProbeList, probe_list, Probe)

typedef struct Split {
  MsSpan source;
  LineList lines;
  bool *roots;
  bool *continuations;
  OffsetList starts;
  ProbeList probes;
  size_t attempted_start;
  size_t continuation_end;
  size_t last_start_index;
} Split;

enum { MAX_ATTEMPTS = 8, MAX_TRIMS = 3 };

typedef struct Buffer {
  uint8_t *text;    /* the chunk, edited in place; line breaks never move */
  size_t length;
  MsSpanMut *lines; /* each physical line, including its break, as spans of `text` */
  size_t nlines;
} Buffer;

/* ---- line helpers and declaration starts ---- */

static MsSpan slice(MsSpan source, size_t from, size_t to) {
  return ms_span_of(source.ptr + from, to - from);
}

static MsSpan trim_start(MsSpan text) {
  size_t at = 0;
  while (at < text.len && ms_ascii_is_space(text.ptr[at])) {
    at++;
  }
  return ms_span_of(text.ptr + at, text.len - at);
}

static MsSpan trim_end(MsSpan text) {
  size_t end = text.len;
  while (end > 0 && ms_ascii_is_space(text.ptr[end - 1])) {
    end--;
  }
  return ms_span_of(text.ptr, end);
}

static size_t leading_space(MsSpan line) {
  size_t at = 0;
  while (at < line.len && ms_ascii_is_blank(line.ptr[at])) {
    at++;
  }
  return at;
}

static size_t line_width(MsSpan line) {
  size_t width = line.len;
  while (width > 0 && (line.ptr[width - 1] == '\n' || line.ptr[width - 1] == '\r')) {
    width--;
  }
  return width;
}

static bool is_candidate_line(MsSpan line) {
  if (line.len == 0 || ms_ascii_is_blank(line.ptr[0])) {
    return false;
  }
  MsSpan trimmed = ms_span_trim(line);
  return trimmed.len != 0 && !ms_span_starts_with_text(trimmed, "//");
}

/* The text after `keyword` when it ends at a word boundary. */
static bool after_keyword(MsSpan source, const char *keyword, MsSpan *rest) {
  MsSpan word = ms_span_of_text(keyword);
  if (!ms_span_starts_with(source, word)) {
    return false;
  }
  MsSpan tail = ms_span_of(source.ptr + word.len, source.len - word.len);
  if (tail.len != 0 && ms_ascii_is_ident(tail.ptr[0])) {
    return false;
  }
  *rest = tail;
  return true;
}

static size_t identifier_length(MsSpan text) {
  size_t at = 0;
  while (at < text.len && ms_ascii_is_ident(text.ptr[at])) {
    at++;
  }
  return at;
}

/* A module constant starts `name :=` or `name: Type :=`. */
static bool constant_start(MsSpan source) {
  size_t name = identifier_length(source);
  if (name == 0 || ms_ascii_is_digit(source.ptr[0])) {
    return false;
  }
  MsSpan rest = trim_start(ms_span_of(source.ptr + name, source.len - name));
  return ms_span_starts_with_text(rest, ":=");
}

/* A named function needs a parameter or type-parameter list after its name. Inferred callbacks can continue
 * their header on later lines. */
static bool function_start(MsSpan source) {
  MsSpan rest = {0};
  if (!after_keyword(source, "fn", &rest)) {
    return false;
  }
  rest = trim_start(rest);
  if (rest.len == 0 || !ms_ascii_is_ident_start(rest.ptr[0])) {
    return false;
  }
  size_t len = identifier_length(rest);
  MsSpan after = trim_start(ms_span_of(rest.ptr + len, rest.len - len));
  return after.len != 0 && (after.ptr[0] == '(' || after.ptr[0] == '[');
}

static bool opaque_start(MsSpan source) {
  MsSpan rest = {0}, unused = {0};
  if (!after_keyword(source, "opaque", &rest)) {
    return false;
  }
  rest = trim_start(rest);
  return after_keyword(rest, "type", &unused) || after_keyword(rest, "enum", &unused);
}

/* Whether `source` begins with a declaration start, by token boundary. */
static bool root_start(MsSpan source) {
  static const char *const keywords[] = {"import", "export", "extern", "type", "enum", "interface", "test"};
  MsSpan rest = {0};
  for (size_t i = 0; i < MS_COUNT_OF(keywords); i++) {
    if (after_keyword(source, keywords[i], &rest)) {
      return true;
    }
  }
  if (constant_start(source) || function_start(source) || opaque_start(source)) {
    return true;
  }
  if (after_keyword(source, "bench", &rest)) {
    rest = trim_start(rest);
    return rest.len != 0 && rest.ptr[0] == '"';
  }
  return false;
}

static bool is_declaration_line(MsSpan line) {
  return is_candidate_line(line) && root_start(ms_span_trim(line));
}

static bool single_root(const MsModule *module) {
  bool has_root = false;
  uint32_t root = 0;
  for (uint32_t i = 0; i < module->nimports; i++) {
    uint32_t at = module->imports[i].pos.offset;
    if (has_root && root != at) {
      return false;
    }
    has_root = true;
    root = at;
  }
  for (uint32_t i = 0; i < module->ndecls; i++) {
    uint32_t at = module->decls[i]->pos.offset;
    if (has_root && root != at) {
      return false;
    }
    has_root = true;
    root = at;
  }
  return has_root;
}

/* ---- statement recovery ---- */

static size_t count_newlines(MsSpan text) {
  size_t count = 0;
  for (size_t i = 0; i < text.len; i++) {
    count += text.ptr[i] == '\n';
  }
  return count;
}

static void split_lines(const uint8_t *ro, uint8_t *rw, size_t len, LineList *lines, MsSpanMut *mut_lines,
                        size_t *nmut) {
  const uint8_t *bytes = ro != NULL ? ro : rw;
  size_t start = 0;
  for (size_t i = 0; i <= len; i++) {
    if ((i == len && start < len) || (i < len && bytes[i] == '\n')) {
      size_t end = i < len ? i + 1 : len;
      if (lines != NULL) {
        line_list_push(lines, ms_span_of(ro + start, end - start));
      } else {
        mut_lines[(*nmut)++] = ms_span_mut_of(rw + start, end - start);
      }
      start = end;
    }
  }
}

static Buffer buffer_of(Partial *partial, MsSpan chunk) {
  Buffer buffer = {.text = ms_arena_alloc(partial->arena, chunk.len + 1, 1), .length = chunk.len};
  if (chunk.len != 0) {
    __builtin_memcpy(buffer.text, chunk.ptr, chunk.len);
  }
  buffer.lines = MS_ARENA_NEW_ARRAY(partial->arena, MsSpanMut, count_newlines(chunk) + 1);
  split_lines(NULL, buffer.text, buffer.length, NULL, buffer.lines, &buffer.nlines);
  return buffer;
}

static MsSpan buffer_span(const Buffer *buffer) {
  return ms_span_of(buffer->text, buffer->length);
}

static void blank(MsSpanMut line) {
  for (size_t i = 0; i < line.len; i++) {
    if (line.ptr[i] != '\r' && line.ptr[i] != '\n') {
      line.ptr[i] = ' ';
    }
  }
}

static bool parse_ok(Partial *partial, MsSpan text, MsChunk where, MsDiag *error) {
  MsModule module;
  return ms_parse_chunk(partial->arena, partial->names, text, where, &module, error);
}

static bool is_dangling(uint8_t c) {
  return c == '.' || c == '?' || c == '+' || c == '-' || c == '*' || c == '/' || c == '%' || c == '<' ||
         c == '>' || c == '=' || c == '!' || c == ',' || c == '|' || c == ' ';
}

/* Drops a trailing `and`, `or` or `not` word that follows a space. */
static size_t without_word(const uint8_t *code, size_t length) {
  static const char *const suffixes[] = {" and", " or", " not"};
  MsSpan span = ms_span_of(code, length);
  for (size_t i = 0; i < MS_COUNT_OF(suffixes); i++) {
    if (ms_span_ends_with_text(span, suffixes[i])) {
      return length - (ms_span_of_text(suffixes[i]).len - 1);
    }
  }
  return length;
}

/* Removes the dangling tail of line `at` (a trailing `.`, `?.`, operator or separator) until the declaration
 * parses, keeping the line's columns by padding with spaces. */
static bool trim_dangling(Partial *partial, const Buffer *buffer, size_t at, MsSpan *out) {
  MsSpan line = ms_span_view(buffer->lines[at]);
  size_t width = line_width(line);
  size_t length = trim_end(ms_span_of(line.ptr, width)).len;
  for (size_t i = 0; i < length; i++) {
    if (line.ptr[i] == '"' || (line.ptr[i] == '/' && i + 1 < length && line.ptr[i + 1] == '/')) {
      return false;
    }
  }
  uint8_t *code = ms_arena_alloc(partial->arena, line.len + 1, 1);
  __builtin_memcpy(code, line.ptr, length);
  for (int attempt = 0; attempt < MAX_TRIMS; attempt++) {
    size_t kept = length;
    while (kept > 0 && is_dangling(code[kept - 1])) {
      kept--;
    }
    kept = without_word(code, kept);
    if (kept == length || ms_span_trim(ms_span_of(code, kept)).len == 0) {
      return false;
    }
    length = trim_end(ms_span_of(code, kept)).len;
    Buffer trial = buffer_of(partial, buffer_span(buffer));
    __builtin_memcpy(trial.lines[at].ptr, code, length);
    for (size_t i = length; i < width; i++) {
      trial.lines[at].ptr[i] = ' ';
    }
    MsDiag error = {0};
    if (parse_ok(partial, buffer_span(&trial), (MsChunk){0}, &error)) {
      *out = buffer_span(&trial);
      return true;
    }
  }
  return false;
}

static bool is_blank(MsSpan line) {
  return ms_span_trim(line).len == 0;
}

/* The line to drop for `issue`, 1-based within the chunk. */
static size_t offending_line(const Buffer *buffer, const MsDiag *issue, MsChunk where, int attempt) {
  size_t line = issue->pos.line > where.base_line ? issue->pos.line - where.base_line : 0;
  size_t opened = issue->opener_line > where.base_line ? issue->opener_line - where.base_line : 0;
  /* An unterminated delimiter is reported at the end of the chunk; the statement to drop is the one that
   * opened it. Only the first failure is redirected: a delimiter left open by an earlier blanking is a
   * cascade, and the declaration is omitted rather than reported twice. */
  if (opened > 0 && attempt == 0) {
    line = opened;
  }
  /* A misindented line of multi-line text drops the whole statement. */
  if (attempt == 0 && ms_span_starts_with_text(issue->message, "text line is indented less")) {
    while (line > 1 && line <= buffer->nlines &&
           !ms_span_ends_with_text(trim_end(ms_span_view(buffer->lines[line - 1])), "\"\"\"")) {
      line--;
    }
  }
  return line;
}

static bool is_single_statement(const Buffer *buffer, size_t at, size_t indent) {
  for (size_t i = at + 1; i < buffer->nlines; i++) {
    if (!is_blank(ms_span_view(buffer->lines[i]))) {
      return leading_space(ms_span_view(buffer->lines[i])) <= indent;
    }
  }
  return true;
}

static void blank_statement(const Buffer *buffer, size_t at, size_t indent) {
  for (size_t i = at; i < buffer->nlines; i++) {
    if (i > at && !is_blank(ms_span_view(buffer->lines[i])) &&
        leading_space(ms_span_view(buffer->lines[i])) <= indent) {
      return;
    }
    blank(buffer->lines[i]);
  }
}

/* Retries a failed chunk with each offending statement blanked; on success `*out` is the text to parse. */
static bool recover_statements(Partial *partial, MsSpan chunk, MsChunk where, const MsDiag *first, MsSpan *out,
                               DiagList *issues) {
  Buffer buffer = buffer_of(partial, chunk);
  MsDiag issue = *first;
  for (int attempt = 0; attempt < MAX_ATTEMPTS; attempt++) {
    size_t line = offending_line(&buffer, &issue, where, attempt);
    /* The header line (line 1) failing means the signature is unusable. */
    if (line < 2 || line > buffer.nlines) {
      return false;
    }
    diag_list_push(issues, issue);
    size_t at = line - 1;
    size_t indent = leading_space(ms_span_view(buffer.lines[at]));
    if (is_blank(ms_span_view(buffer.lines[at])) || indent == 0) {
      return false;
    }
    if (is_single_statement(&buffer, at, indent) && trim_dangling(partial, &buffer, at, out)) {
      return true;
    }
    blank_statement(&buffer, at, indent);
    MsDiag error = {0};
    if (parse_ok(partial, buffer_span(&buffer), where, &error)) {
      *out = buffer_span(&buffer);
      return true;
    }
    /* Blanking the only statement leaves an empty block; `...` stands in so the declaration survives. */
    if (ms_span_starts_with_text(error.message, "a block cannot be empty")) {
      MsSpanMut target = buffer.lines[at];
      if (line_width(ms_span_view(target)) >= indent + 3) {
        __builtin_memcpy(target.ptr + indent, "...", 3);
        MsDiag again = {0};
        if (parse_ok(partial, buffer_span(&buffer), where, &again)) {
          *out = buffer_span(&buffer);
          return true;
        }
      }
    }
    issue = error;
  }
  return false;
}

/* ---- declaration chunk splitting ---- */

static bool prefix_unterminated(MsSpan prefix) {
  MsArena scratch = ms_arena_new();
  bool open = ms_lex_ends_open(&scratch, prefix);
  ms_arena_free(&scratch);
  return open;
}

static Probe *find_probe(ProbeList *probes, size_t start) {
  for (size_t i = 0; i < probes->len; i++) {
    if (probes->ptr[i].start == start) {
      return &probes->ptr[i];
    }
  }
  return NULL;
}

static void record_probe(ProbeList *probes, Probe probe) {
  Probe *existing = find_probe(probes, probe.start);
  if (existing != NULL) {
    *existing = probe;
  } else {
    probe_list_push(probes, probe);
  }
}

static bool contains_closer(MsSpan text) {
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == ')' || text.ptr[i] == ']' || text.ptr[i] == '}') {
      return true;
    }
  }
  return false;
}

/* Probes the root opened at `last` once, up to the next possible root. A successful single-root parse proves
 * the intervening lines are continuations; failed probes keep the original splitter. */
static void probe_root(Partial *partial, Split *split, size_t index, size_t offset) {
  size_t start = split->starts.ptr[split->starts.len - 1];
  if (!root_start(slice(split->source, start, split->source.len))) {
    return;
  }
  size_t end = offset;
  for (size_t next = index; next < split->lines.len; next++) {
    if (!split->continuations[next] && root_start(split->lines.ptr[next])) {
      break;
    }
    end += split->lines.ptr[next].len;
  }
  size_t start_line = split->last_start_index;
  if (split->starts.len == 1) {
    start = 0; /* the first chunk owns its leading trivia */
    start_line = 0;
  }
  if (!contains_closer(slice(split->source, offset, end))) {
    return;
  }
  MsModule parsed;
  Probe probe = {.start = start, .end = end};
  MsChunk where = {.base_offset = (uint32_t)start, .base_line = (uint32_t)start_line};
  bool ok = ms_parse_chunk(partial->arena, partial->names, slice(split->source, start, end), where, &parsed,
                           &probe.error);
  bool single = ok && single_root(&parsed);
  probe.failed = !ok;
  if (!ok || single) {
    record_probe(&split->probes, probe);
  }
  if (single) {
    split->continuation_end = end;
  }
}

/* Decides where each chunk starts: a candidate line starts one unless it continues an unterminated one. */
static void find_starts(Partial *partial, Split *split) {
  size_t offset = 0;
  for (size_t index = 0; index < split->lines.len; index++) {
    MsSpan line = split->lines.ptr[index];
    if (offset < split->continuation_end || split->continuations[index] || !is_candidate_line(line)) {
      offset += line.len;
      continue;
    }
    if (!is_declaration_line(line) && split->starts.len != 0) {
      size_t last = split->starts.ptr[split->starts.len - 1];
      if (prefix_unterminated(slice(split->source, last, offset))) {
        if (split->attempted_start != last) {
          split->attempted_start = last;
          probe_root(partial, split, index, offset);
        }
        offset += line.len;
        continue;
      }
    }
    offset_list_push(&split->starts, offset);
    split->last_start_index = index;
    offset += line.len;
  }
}

static int64_t compare_issues(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const MsDiag *x = (const void *)a;
  const MsDiag *y = (const void *)b;
  return x->pos.offset < y->pos.offset ? -1 : x->pos.offset > y->pos.offset;
}

typedef struct Result {
  ImportBuf imports;
  DeclBuf decls;
  RangeBuf omitted;
  RangeBuf recovered;
  uint32_t node_count;
  DiagList diags;
} Result;

static void append_parsed(Result *result, const MsModule *parsed) {
  result->node_count = parsed->node_count;
  for (uint32_t i = 0; i < parsed->nimports; i++) {
    import_buf_push(&result->imports, parsed->imports[i]);
  }
  for (uint32_t i = 0; i < parsed->ndecls; i++) {
    decl_buf_push(&result->decls, parsed->decls[i]);
  }
}

/* Parses the chunk again in the merged node-id range so the retained tree needs no rewriting. */
static void keep_chunk(Partial *partial, Result *result, MsSpan text, MsChunk where) {
  where.first_id = result->node_count;
  MsModule parsed;
  MsDiag error = {0};
  if (ms_parse_chunk(partial->arena, partial->names, text, where, &parsed, &error)) {
    append_parsed(result, &parsed);
  }
}

/* The error of one chunk, or false when it parses. When unprobed and valid, fills `*parsed` and sets `*have_parsed`. */
static bool chunk_error(Partial *partial, Split *split, size_t start, size_t end, MsChunk where, MsDiag *error,
                        MsModule *parsed, bool *have_parsed) {
  *have_parsed = false;
  Probe *probe = find_probe(&split->probes, start);
  if (probe != NULL && probe->end == end) {
    *error = probe->error;
    bool failed = probe->failed;
    probe->start = (size_t)-1; /* a probe is used once */
    return failed;
  }
  if (ms_parse_chunk(partial->arena, partial->names, slice(split->source, start, end), where, parsed, error)) {
    *have_parsed = true;
    return false;
  }
  return true;
}

static void parse_chunks(Partial *partial, Split *split, Result *result) {
  size_t previous = 0;
  uint32_t line_offset = 0;
  for (size_t i = 0; i + 1 < split->starts.len; i++) {
    size_t start = split->starts.ptr[i];
    size_t end = split->starts.ptr[i + 1];
    line_offset += (uint32_t)count_newlines(slice(split->source, previous, start));
    previous = start;
    MsSpan chunk = slice(split->source, start, end);
    MsChunk where = {.base_offset = (uint32_t)start, .base_line = line_offset, .first_id = result->node_count};
    MsSpan text = chunk;
    MsDiag error = {0};
    MsModule parsed;
    bool have_parsed = false;
    if (chunk_error(partial, split, start, end, where, &error, &parsed, &have_parsed)) {
      DiagList issues = {0};
      if (!recover_statements(partial, chunk, where, &error, &text, &issues)) {
        range_buf_push(&result->omitted, (MsOffsetRange){(uint32_t)start, (uint32_t)end});
        diag_list_push(&result->diags, error);
        diag_list_free(&issues);
        continue;
      }
      if (issues.len != 0) {
        ms_sort((uint8_t *)issues.ptr, issues.len, sizeof(MsDiag), compare_issues, NULL);
      }
      for (size_t k = 0; k < issues.len; k++) {
        diag_list_push(&result->diags, issues.ptr[k]);
      }
      diag_list_free(&issues);
      range_buf_push(&result->recovered, (MsOffsetRange){(uint32_t)start, (uint32_t)end});
    }
    if (have_parsed) {
      append_parsed(result, &parsed);
    } else {
      keep_chunk(partial, result, text, where);
    }
  }
}

static void *copy_buf(MsArena *arena, const void *items, size_t count, size_t size, size_t alignment) {
  void *copy = ms_arena_alloc(arena, count == 0 ? size : count * size, alignment);
  if (count != 0) {
    __builtin_memcpy(copy, items, count * size);
  }
  return copy;
}

static void export_module(MsArena *arena, const Result *result, MsModule *module) {
  *module = (MsModule){.node_count = result->node_count};
  module->nimports = (uint32_t)result->imports.len;
  module->imports = copy_buf(arena, result->imports.ptr, result->imports.len, sizeof(MsImport), _Alignof(MsImport));
  module->ndecls = (uint32_t)result->decls.len;
  module->decls = copy_buf(arena, result->decls.ptr, result->decls.len, sizeof(MsDecl *), _Alignof(MsDecl *));
  module->nomitted = (uint32_t)result->omitted.len;
  module->omitted =
      copy_buf(arena, result->omitted.ptr, result->omitted.len, sizeof(MsOffsetRange), _Alignof(MsOffsetRange));
  module->nrecovered = (uint32_t)result->recovered.len;
  module->recovered =
      copy_buf(arena, result->recovered.ptr, result->recovered.len, sizeof(MsOffsetRange), _Alignof(MsOffsetRange));
}

bool ms_parse_partial(MsArena *arena, MsNames *names, MsSpan source, MsModule *module, MsDiag **diags,
                      size_t *ndiags) {
  Partial partial = {.arena = arena, .names = names};
  MsDiag first = {0};
  *diags = NULL;
  *ndiags = 0;
  if (ms_parse(arena, names, source, module, &first)) {
    return true;
  }
  Split split = {.source = source, .attempted_start = (size_t)-1};
  Result result = {0};
  split_lines(split.source.ptr, NULL, split.source.len, &split.lines, NULL, NULL);
  split.roots = MS_ARENA_NEW_ARRAY(arena, bool, split.lines.len + 1);
  for (size_t i = 0; i < split.lines.len; i++) {
    split.roots[i] = is_declaration_line(split.lines.ptr[i]);
  }
  size_t nlines = 0;
  split.continuations = ms_lex_continuations(arena, source, split.roots, split.lines.len, &nlines);
  find_starts(&partial, &split);
  if (split.starts.len == 0) {
    diag_list_push(&result.diags, first);
  } else {
    split.starts.ptr[0] = 0;
    offset_list_push(&split.starts, source.len);
    parse_chunks(&partial, &split, &result);
  }
  export_module(arena, &result, module);
  *diags = copy_buf(arena, result.diags.ptr, result.diags.len, sizeof(MsDiag), _Alignof(MsDiag));
  *ndiags = result.diags.len;
  import_buf_free(&result.imports);
  decl_buf_free(&result.decls);
  range_buf_free(&result.omitted);
  range_buf_free(&result.recovered);
  diag_list_free(&result.diags);
  line_list_free(&split.lines);
  offset_list_free(&split.starts);
  probe_list_free(&split.probes);
  return false;
}
