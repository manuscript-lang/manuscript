/* Owns the lexer entry points, layout rules, continuation/skim passes, and exported token arrays. */
#include "base/fatal.h"
#include "base/sort.h"
#include "compiler/syntax/lex_internal.h"

/* ---- layout helpers ---- */

/* Whether the next code line begins with '.', which continues the statement on the current
 * line. Blank and comment-only lines are skipped. */
static bool continues_next(const Scanner *s) {
  size_t n = s->n;
  size_t i = s->offset;
  if (i >= n) {
    return false;
  }
  i++;
  while (i < n) {
    size_t j = i;
    while (j < n && ms_ascii_is_blank(s->src[j])) {
      j++;
    }
    if (j >= n) {
      return false;
    }
    uint8_t c = s->src[j];
    if (c == '\n') {
      i = j + 1;
    } else if (c == '/' && lex_peek(s, j + 1) == '/') {
      while (j < n && s->src[j] != '\n') {
        j++;
      }
      i = j + 1;
    } else if (c == '/' && lex_peek(s, j + 1) == '*') {
      size_t k = j + 2;
      bool found = false;
      while (k + 1 < n) {
        if (s->src[k] == '*' && s->src[k + 1] == '/') {
          found = true;
          break;
        }
        k++;
      }
      if (!found) {
        return false;
      }
      j = k + 2;
      while (j < n && s->src[j] != '\n') {
        j++;
      }
      i = j + 1;
    } else if (c == '.') {
      return j + 1 < n && !ms_ascii_is_digit(s->src[j + 1]) && s->src[j + 1] != '.';
    } else {
      return false;
    }
  }
  return false;
}

/* Skips the blanks at the start of a line; a tab counts as four columns. */
static void read_leading_space(Scanner *s) {
  size_t at = s->offset;
  while (at < s->n && ms_ascii_is_blank(s->src[at])) {
    if (s->src[at] == '\t') {
      s->column += 3;
    }
    at++;
  }
  s->column += (uint32_t)(at - s->offset);
  s->offset = at;
}

/* Consumes a line that holds no code (a comment or an empty line) and sets *skipped. */
static bool skip_blank_line(Scanner *s, bool *skipped) {
  *skipped = true;
  if (lex_at_line_comment(s)) {
    if (!lex_skip_comment(s)) {
      return false;
    }
  } else if (lex_at_block_comment(s)) {
    if (!lex_skip_block_comment(s)) {
      return false;
    }
  } else if (s->src[s->offset] != '\n') {
    *skipped = false;
    return true;
  }
  if (s->offset < s->n) {
    lex_advance(s);
  }
  return true;
}

/* ---- end of a line ---- */

/* The wrapper's closing parenthesis ends an interpolation's tokens. */
static bool close_virtual_paren(Scanner *s) {
  if (!s->virtual_paren || s->offset != s->n) {
    return true;
  }
  if (!(s->delimiters.len == 1 && s->delimiters.ptr[0] == '(')) {
    return lex_fail(s, ms_span_of_text("interpolation leaves a delimiter open"));
  }
  s->delimiters.len--;
  s->opened.len--;
  s->groups.len = 0;
  lex_emit_layout(s, MS_T_RParen);
  return true;
}

/* Ends the line: it continues (`.` or `|` next) or ends its statement. */
static void end_line(Scanner *s, size_t line_start) {
  if (s->tokens.len <= line_start) {
    return;
  }
  if (s->delimiters.len == 0 || s->delimiters.ptr[s->delimiters.len - 1] == 'B') {
    if (lex_last_kind(s) != MS_T_BlockClose && !continues_next(s)) {
      lex_emit_layout(s, MS_T_Newline);
    }
  } else if (s->groups.len != 0 && s->groups.ptr[s->groups.len - 1] == s->delimiters.len) {
    /* A `var (` group holds one binding per line, so its lines end like statements even
     * though a delimiter is open. */
    lex_emit_layout(s, MS_T_Newline);
  }
}

static bool fail_unterminated_delimiter(Scanner *s) {
  s->open_at_end = true;
  uint8_t open = lex_open_char(s->delimiters.ptr[s->delimiters.len - 1]);
  MsPos opener = s->opened.ptr[s->opened.len - 1];
  MsSpan message = ms_message_format(
      s->arena,
      "unterminated delimiter '%c' opened at line %u:%u; add the matching '%c' before the end of the file",
      open, opener.line, opener.column, lex_closer_of(open));
  lex_new_diag(s, lex_pos(s), message)->opener_line = opener.line;
  return false;
}

static bool finish_input(Scanner *s) {
  if (s->delimiters.len != 0) {
    return fail_unterminated_delimiter(s);
  }
  lex_emit_layout(s, MS_T_Eof);
  return true;
}

/* The delimiter stacks at the start of a line, kept so a line that fails to lex can be dropped whole. */
typedef struct Snapshot {
  uint8_t *delimiters;
  MsPos *opened;
  size_t *groups;
  size_t ndelimiters, nopened, ngroups;
} Snapshot;

static Snapshot snapshot_take(Scanner *s) {
  Snapshot copy = {.ndelimiters = s->delimiters.len, .nopened = s->opened.len, .ngroups = s->groups.len};
  copy.delimiters = MS_ARENA_NEW_ARRAY(s->arena, uint8_t, copy.ndelimiters + 1);
  copy.opened = MS_ARENA_NEW_ARRAY(s->arena, MsPos, copy.nopened + 1);
  copy.groups = MS_ARENA_NEW_ARRAY(s->arena, size_t, copy.ngroups + 1);
  __builtin_memcpy(copy.delimiters, s->delimiters.ptr, copy.ndelimiters * sizeof(uint8_t));
  __builtin_memcpy(copy.opened, s->opened.ptr, copy.nopened * sizeof(MsPos));
  __builtin_memcpy(copy.groups, s->groups.ptr, copy.ngroups * sizeof(size_t));
  return copy;
}

static void snapshot_restore(Scanner *s, const Snapshot *copy) {
  s->delimiters.len = 0;
  s->opened.len = 0;
  s->groups.len = 0;
  for (size_t at = 0; at < copy->ndelimiters; at++) {
    byte_list_push(&s->delimiters, copy->delimiters[at]);
  }
  for (size_t at = 0; at < copy->nopened; at++) {
    pos_list_push(&s->opened, copy->opened[at]);
  }
  for (size_t at = 0; at < copy->ngroups; at++) {
    size_list_push(&s->groups, copy->groups[at]);
  }
}

/* Scans the whole source. Returns false with the diagnostic in s->diag on the first error. */
MS_NODISCARD static bool run(Scanner *s) {
  while (s->offset < s->n) {
    read_leading_space(s);
    if (s->offset == s->n) {
      break;
    }
    bool skipped = false;
    if (!skip_blank_line(s, &skipped)) {
      return false;
    }
    if (skipped) {
      continue;
    }
    size_t line_start = s->tokens.len;
    Snapshot before = s->tolerant ? snapshot_take(s) : (Snapshot){0};
    if (!lex_scan_line_tokens(s) || !close_virtual_paren(s)) {
      if (!s->tolerant || s->open_at_end) {
        return false;
      }
      snapshot_restore(s, &before);
      while (s->offset < s->n && s->src[s->offset] != '\n') {
        lex_advance(s);
      }
    }
    end_line(s, line_start);
    if (s->offset < s->n) {
      lex_advance(s);
    }
  }
  return finish_input(s);
}

/* ---- entry points ---- */

static void scanner_init(Scanner *s, MsArena *arena, MsSpan text, const uint32_t *line_offsets, MsDiag *diag) {
  *s = (Scanner){.arena = arena,
                 .src = text.ptr,
                 .n = text.len,
                 .line = 1,
                 .column = 1,
                 .line_offsets = line_offsets,
                 .diag = diag};
}

static void scanner_free(Scanner *s) {
  token_list_free(&s->tokens);
  byte_list_free(&s->delimiters);
  size_list_free(&s->groups);
  pos_list_free(&s->opened);
  pos_list_free(&s->interpolations);
  range_list_free(&s->strings);
  range_list_free(&s->interps);
  range_list_free(&s->blocks);
}

static int64_t compare_ranges(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsByteRange *a = (const void *)left;
  const MsByteRange *b = (const void *)right;
  return a->start < b->start ? -1 : a->start > b->start;
}

static void sort_ranges(RangeList *ranges) {
  if (ranges->len != 0) {
    ms_sort((uint8_t *)ranges->ptr, ranges->len, sizeof(MsByteRange), compare_ranges, NULL);
  }
}

static bool has_crlf(MsSpan source) {
  for (const uint8_t *at = __builtin_memchr(source.ptr, '\r', source.len); at != NULL;
       at = __builtin_memchr(at + 1, '\r', (size_t)(source.ptr + source.len - (at + 1)))) {
    if (at + 1 < source.ptr + source.len && at[1] == '\n') {
      return true;
    }
  }
  return false;
}

size_t ms_lex_count_newlines(MsSpan source) {
  size_t count = 0;
  for (size_t index = 0; index < source.len; index++) {
    count += source.ptr[index] == '\n';
  }
  return count;
}

/* Replaces CRLF with LF and records, per normalised line, how many CR bytes precede it. The result is
 * `source` itself, with no offsets, when the source has no CRLF. */
static MsSpan normalize_source(MsArena *arena, MsSpan source, const uint32_t **offsets) {
  *offsets = NULL;
  if (!has_crlf(source)) {
    return source;
  }
  uint8_t *destination = ms_arena_alloc(arena, source.len + 1, 1);
  uint32_t *line_offsets = MS_ARENA_NEW_ARRAY(arena, uint32_t, ms_lex_count_newlines(source) + 1);
  size_t written = 0, lines = 1;
  uint32_t removed = 0;
  for (size_t index = 0; index < source.len; index++) {
    uint8_t byte = source.ptr[index];
    if (byte == '\r' && index + 1 < source.len && source.ptr[index + 1] == '\n') {
      continue;
    }
    destination[written++] = byte;
    if (byte == '\n') {
      removed += index > 0 && source.ptr[index - 1] == '\r';
      line_offsets[lines++] = removed;
    }
  }
  destination[written] = 0;
  *offsets = line_offsets;
  return ms_span_of(destination, written);
}

/* Copies a scratch list into the arena; the result is never NULL. */
void *ms_lex_copy_out(MsArena *arena, const void *items, size_t count, size_t size, size_t alignment) {
  size_t bytes = 0;
  if (!ms_size_mul(count, size, &bytes)) {
    ms_fatal(MS_FATAL_OVERFLOW, "lexer output size overflows");
  }
  void *copy = ms_arena_alloc(arena, bytes == 0 ? 1 : bytes, alignment);
  if (bytes != 0) {
    __builtin_memcpy(copy, items, bytes);
  }
  return copy;
}

static void export_lexed(Scanner *s, const uint32_t *offsets, MsLexed *out) {
  sort_ranges(&s->strings);
  sort_ranges(&s->interps);
  out->source = ms_span_of(s->src, s->n);
  out->tokens = ms_lex_copy_out(s->arena, s->tokens.ptr, s->tokens.len, sizeof(MsToken), _Alignof(MsToken));
  out->ntokens = s->tokens.len;
  out->blocks = ms_lex_copy_out(s->arena, s->blocks.ptr, s->blocks.len, sizeof(MsByteRange), _Alignof(MsByteRange));
  out->nblocks = s->blocks.len;
  out->bounds.strings =
      ms_lex_copy_out(s->arena, s->strings.ptr, s->strings.len, sizeof(MsByteRange), _Alignof(MsByteRange));
  out->bounds.nstrings = s->strings.len;
  out->bounds.interps =
      ms_lex_copy_out(s->arena, s->interps.ptr, s->interps.len, sizeof(MsByteRange), _Alignof(MsByteRange));
  out->bounds.ninterps = s->interps.len;
  out->bounds.line_offsets = offsets;
}

static bool fail_source(MsDiag *diag, MsPos pos, const char *message) {
  *diag = (MsDiag){.pos = pos, .message = ms_span_of_text(message)};
  return false;
}

bool ms_lex(MsArena *arena, MsSpan source, MsLexed *out, MsDiag *diag) {
  return ms_lex_at(arena, source, 0, 0, out, diag);
}

bool ms_lex_source_ok(MsSpan source, uint32_t base_offset, uint32_t base_line, MsDiag *diag) {
  if (ms_span_starts_with_text(source, "\xEF\xBB\xBF")) {
    return fail_source(diag, (MsPos){base_offset, base_line + 1, 1},
                       "a byte-order mark is not allowed; save the file as UTF-8 without BOM");
  }
  const size_t bad = ms_utf8_invalid_at(source.ptr, source.len);
  if (bad == source.len) {
    return true;
  }
  MsPos at = {base_offset + (uint32_t)bad, base_line + 1, 1};
  bool leading = true;
  for (size_t index = 0; index < bad; index++) {
    const uint8_t byte = source.ptr[index];
    leading = byte == '\n' || (leading && ms_ascii_is_blank(byte));
    at.line += byte == '\n' ? 1u : 0u;
    at.column = byte == '\n' ? 1u : at.column + (leading && byte == '\t' ? 4u : 1u);
  }
  return fail_source(diag, at, "source must be valid UTF-8; re-save the file with UTF-8 encoding");
}

bool ms_lex_at(MsArena *arena, MsSpan source, uint32_t base_offset, uint32_t base_line, MsLexed *out,
               MsDiag *diag) {
  *out = (MsLexed){0};
  if (!ms_lex_source_ok(source, base_offset, base_line, diag)) {
    return false;
  }
  const uint32_t *offsets = NULL;
  MsSpan text = normalize_source(arena, source, &offsets);
  Scanner s;
  scanner_init(&s, arena, text, offsets, diag);
  token_list_reserve(&s.tokens, text.len / 4 + 8);
  s.base_offset = base_offset;
  s.base_line = base_line;
  s.line = base_line + 1;
  bool ok = run(&s);
  if (ok) {
    export_lexed(&s, offsets, out);
    out->bounds.base_line = base_line;
  }
  scanner_free(&s);
  return ok;
}

bool ms_lex_ends_open(MsArena *arena, MsSpan source) {
  MsDiag ignored = {0};
  Scanner s;
  scanner_init(&s, arena, source, NULL, &ignored);
  s.tolerant = true;
  (void)run(&s);
  const bool open = s.open_at_end;
  scanner_free(&s);
  return open;
}

bool ms_lex_interpolation(MsArena *arena, MsSpan source, size_t origin, const MsBounds *bounds,
                          MsToken **tokens, size_t *count, MsDiag *diag) {
  Scanner s;
  scanner_init(&s, arena, source, NULL, diag);
  token_list_reserve(&s.tokens, source.len / 4 + 8);
  s.cached = bounds;
  s.boundary_origin = origin;
  s.virtual_paren = true;
  byte_list_push(&s.delimiters, '(');
  pos_list_push(&s.opened, (MsPos){0, 1, 1});
  if (!run(&s)) {
    scanner_free(&s);
    return false;
  }
  /* Drop the wrapper's closing parenthesis: it sits just before Newline and Eof. */
  size_t closing = s.tokens.len - 3;
  __builtin_memmove(&s.tokens.ptr[closing], &s.tokens.ptr[closing + 1],
                    (s.tokens.len - closing - 1) * sizeof(MsToken));
  s.tokens.len--;
  *tokens = ms_lex_copy_out(arena, s.tokens.ptr, s.tokens.len, sizeof(MsToken), _Alignof(MsToken));
  *count = s.tokens.len;
  scanner_free(&s);
  return true;
}

/* ---- recovery continuations and string/comment skimming ---- */

static bool prefixes_text(const Scanner *s, const char *prefix) {
  return lex_starts_with(s, s->offset, prefix) && !(s->offset > 0 && ms_ascii_is_ident(s->src[s->offset - 1]));
}

static void skip_line_comment(Scanner *s) {
  while (s->offset < s->n && s->src[s->offset] != '\n') {
    lex_advance(s);
  }
}

/* Comments do not nest; malformed comments stay opaque to their closer or EOF so strict lex reports them. */
static void skip_block_comment(Scanner *s) {
  lex_advance(s);
  lex_advance(s);
  while (s->offset < s->n) {
    if (lex_starts_with(s, s->offset, "*/")) {
      lex_advance(s);
      lex_advance(s);
      return;
    }
    lex_advance(s);
  }
}

static void skip_raw_line(Scanner *s) {
  lex_advance(s);
  lex_advance(s);
  while (s->offset < s->n) {
    uint8_t byte = lex_advance(s);
    if (byte == '"' || byte == '\n') {
      return;
    }
  }
}

typedef struct Continuations {
  size_t depth;
  bool invalid_text_header;
  uint32_t leading_line;
  size_t first_token;
} Continuations;

static void skip_multiline(Scanner *s, Continuations *c) {
  bool raw = s->src[s->offset] == 'r';
  if (c->leading_line != s->line) {
    c->leading_line = s->line;
    size_t at = s->offset - (s->column - 1);
    while (at < s->n && ms_ascii_is_blank(s->src[at])) {
      at++;
    }
    c->first_token = at;
  }
  bool standalone = s->offset == c->first_token;
  for (int i = 0; i < (raw ? 4 : 3); i++) {
    lex_advance(s);
  }
  bool body = lex_peek(s, s->offset) == '\n';
  bool closing_invalid = c->invalid_text_header && standalone && !raw && c->depth == 0;
  c->invalid_text_header = !body;
  if (!body || closing_invalid) {
    return;
  }
  while (s->offset < s->n) {
    if (lex_starts_with(s, s->offset, "\"\"\"")) {
      for (int i = 0; i < 3; i++) {
        lex_advance(s);
      }
      return;
    }
    uint8_t byte = lex_advance(s);
    if (!raw && byte == '\\' && s->offset < s->n) {
      lex_advance(s);
    }
  }
}

static void skip_one(Scanner *s, Continuations *c) {
  if (lex_at_line_comment(s)) {
    skip_line_comment(s);
  } else if (lex_at_block_comment(s)) {
    skip_block_comment(s);
  } else if (prefixes_text(s, "f\"")) {
    lex_advance(s);
  } else if (prefixes_text(s, "r\"") && !lex_starts_with(s, s->offset + 2, "\"\"")) {
    skip_raw_line(s);
  } else if (lex_starts_with(s, s->offset, "r\"\"\"") || lex_starts_with(s, s->offset, "\"\"\"")) {
    skip_multiline(s, c);
  } else if (s->src[s->offset] == '"') {
    bool formatted = s->offset > 0 && s->src[s->offset - 1] == 'f' &&
                     !(s->offset > 1 && ms_ascii_is_ident(s->src[s->offset - 2]));
    (void)lex_scan_string(s, formatted);
  } else {
    uint8_t byte = lex_advance(s);
    if (byte == '(' || byte == '[' || byte == '{') {
      c->depth++;
    } else if ((byte == ')' || byte == ']' || byte == '}') && c->depth > 0) {
      c->depth--;
    }
  }
}

bool *ms_lex_continuations(MsArena *arena, MsSpan source, const bool *roots, size_t nroots, size_t *nlines) {
  const uint32_t *offsets = NULL;
  MsSpan text = normalize_source(arena, source, &offsets);
  MsDiag scratch = {0};
  Scanner s;
  scanner_init(&s, arena, text, offsets, &scratch);
  size_t count = ms_lex_count_newlines(source) + 1;
  bool *lines = MS_ARENA_NEW_ARRAY(arena, bool, count);
  Continuations c = {0};
  while (s.offset < s.n) {
    size_t first = s.line - 1;
    if (s.column == 1 && first < nroots && roots[first]) {
      c.depth = 0;
    }
    skip_one(&s, &c);
    size_t last = s.line - 1 - (s.column == 1 ? 1 : 0);
    for (size_t line = first + 1; line <= last && line < count; line++) {
      lines[line] = true;
    }
  }
  scanner_free(&s);
  *nlines = count;
  return lines;
}

static size_t source_offset(const Scanner *s, size_t offset, uint32_t line) {
  return s->line_offsets == NULL ? offset : offset + s->line_offsets[line - 1];
}

MS_LIST_DEFINE(SkimList, skim_list, MsSkimSpan)

size_t ms_lex_skim(MsArena *arena, MsSpan source, MsSkimSpan **out) {
  const uint32_t *offsets = NULL;
  MsSpan text = normalize_source(arena, source, &offsets);
  MsDiag scratch = {0};
  Scanner s;
  scanner_init(&s, arena, text, offsets, &scratch);
  Continuations c = {0};
  SkimList spans = {0};
  while (s.offset < s.n) {
    const size_t start = s.offset;
    const uint32_t line = s.line;
    const bool prefix = prefixes_text(&s, "f\"");
    const bool comment = lex_at_line_comment(&s) || lex_at_block_comment(&s);
    const bool text_start = prefix || s.src[s.offset] == '"' || lex_starts_with(&s, s.offset, "r\"");
    skip_one(&s, &c);
    if (prefix) {
      skip_one(&s, &c);
    }
    if (!comment && !text_start) {
      continue;
    }
    skim_list_push(&spans, ((MsSkimSpan){comment ? MS_SKIM_COMMENT : MS_SKIM_TEXT,
                                         source_offset(&s, start, line), source_offset(&s, s.offset, s.line)}));
  }
  *out = ms_lex_copy_out(arena, spans.ptr, spans.len, sizeof(MsSkimSpan), _Alignof(MsSkimSpan));
  const size_t count = spans.len;
  skim_list_free(&spans);
  scanner_free(&s);
  return count;
}
