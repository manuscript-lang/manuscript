/* syntax/format.c: syntax helpers, edit application, text masking, paragraph breaks, the line pass, and ms_format. */
#include "compiler/syntax/format.h"
#include "base/alloc.h"
#include "base/sort.h"
#include "compiler/syntax/format_internal.h"
#include "compiler/syntax/walk.h"

/* ---- shared syntax & edit helpers ---- */

static MsStmts fmt_written_body(const MsExpr *lambda) {
  MsStmts body = lambda->u.lambda.body;
  uint32_t heads = 0;
  while (heads < body.len && fmt_is_destructure_head(body.ptr[heads])) {
    heads++;
  }
  body.ptr += heads;
  body.len -= heads;
  return body;
}

bool fmt_block_lambda(const MsExpr *e) {
  return e->kind == MS_E_LAMBDA && fmt_written_body(e).len > 1;
}

const MsExpr *fmt_statement_value(const MsStmt *s) {
  switch ((MsStmtKind)s->kind) {
  case MS_S_BIND:
    return s->u.bind.value;
  case MS_S_ASSIGN:
    return s->u.assign.value;
  case MS_S_CALL:
  case MS_S_RETURN:
    return s->u.expr;
  case MS_S_IF:
    return s->u.branch.cond;
  case MS_S_WHILE:
    return s->u.loop.cond;
  case MS_S_FOR:
    return s->u.each.iter;
  case MS_S_BREAK:
  case MS_S_CONTINUE:
    return NULL;
  }
  return NULL;
}

static bool fmt_is_written_match(const MsExpr *e) {
  return e->kind == MS_E_MATCH && !(e->u.match.arms.len > 0 && e->u.match.arms.ptr[0]->from_if);
}

bool fmt_suite_expression(const MsExpr *e) {
  while (e->kind == MS_E_UNARY) {
    e = e->u.bin.left;
  }
  return e->kind == MS_E_LAMBDA || e->kind == MS_E_MATCH;
}

bool fmt_is_destructure_head(const MsStmt *s) {
  if (s->kind != MS_S_BIND || s->u.bind.has_group) {
    return false;
  }
  const MsPos a = s->u.bind.pattern->pos;
  const MsPos b = s->u.bind.value->pos;
  return a.offset == s->pos.offset && a.line == s->pos.line && a.column == s->pos.column &&
         b.offset == s->pos.offset && b.line == s->pos.line && b.column == s->pos.column;
}

MsSpan fmt_apply_edits(Fmt *f, MsSpan source, const FmtEdit *edits, size_t count) {
  MsStrBuild out = {0};
  size_t cursor = 0;
  for (size_t i = 0; i < count; i++) {
    fmt_put(&out, fmt_slice(source, cursor, edits[i].from));
    fmt_put(&out, edits[i].text);
    cursor = edits[i].to;
  }
  fmt_put(&out, fmt_slice(source, cursor, source.len));
  return fmt_take(f, &out);
}

static int64_t fmt_edit_from_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const FmtEdit *x = (const void *)a;
  const FmtEdit *y = (const void *)b;
  return x->from < y->from ? -1 : x->from > y->from ? 1 : 0;
}

bool fmt_sort_and_apply_edits(Fmt *f, MsSpan source, EditList *edits, MsSpan *out) {
  const size_t count = edits->len;
  if (count == 0) {
    edit_list_free(edits);
    return false;
  }
  FmtEdit *list = edits->ptr;
  if (count > 1) {
    ms_sort((uint8_t *)list, count, sizeof *list, fmt_edit_from_order, NULL);
  }
  size_t kept = 0, cursor = 0;
  for (size_t i = 0; i < count; i++) {
    if (list[i].from < cursor) {
      continue;
    }
    list[kept++] = list[i];
    cursor = list[i].to;
  }
  *out = fmt_apply_edits(f, source, list, kept);
  edit_list_free(edits);
  return true;
}

/* Offsets come from the parser in source order, but a retried parse can repeat one. */
static bool fmt_drop_default_error(Fmt *f, const MsModule *module, MsSpan text, MsSpan *out) {
  if (module->nredundant_error == 0) {
    return false;
  }
  FmtEdit *edits = MS_ARENA_NEW_ARRAY(f->arena, FmtEdit, module->nredundant_error);
  size_t count = 0;
  for (uint32_t i = 0; i < module->nredundant_error; i++) {
    const MsOffsetRange r = module->redundant_error[i];
    if (count > 0 && edits[count - 1].from >= r.start) {
      continue;
    }
    edits[count++] = (FmtEdit){r.start, r.end, ms_span_of_text("")};
  }
  *out = fmt_apply_edits(f, text, edits, count);
  return true;
}

/* ---- strings, lines and tabs ---- */

/* `text` with "\r\n" replaced by "\n". */
static MsSpan fmt_normalize(Fmt *f, MsSpan text) {
  MsStrBuild out = {0};
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '\r' && i + 1 < text.len && text.ptr[i + 1] == '\n') {
      continue;
    }
    ms_strbuild_append_byte(&out, (uint8_t)(text.ptr[i]));
  }
  return fmt_take(f, &out);
}

/* The lines of `text` split at '\n': one more than there are newlines. */
size_t fmt_split_lines(MsSpan text, SpanList *lines) {
  size_t start = 0;
  for (size_t i = 0; i <= text.len; i++) {
    if (i == text.len || text.ptr[i] == '\n') {
      span_list_push(lines, fmt_slice(text, start, i));
      start = i + 1;
    }
  }
  return lines->len;
}

/* The lines joined by '\n'. */
static MsSpan fmt_join_lines(Fmt *f, const MsSpan *lines, size_t count) {
  MsStrBuild out = {0};
  for (size_t i = 0; i < count; i++) {
    if (i > 0) {
      ms_strbuild_append_byte(&out, (uint8_t)('\n'));
    }
    fmt_put(&out, lines[i]);
  }
  return fmt_take(f, &out);
}

/* The columns of leading whitespace in `line`, a tab counting four. */
size_t ms_indent_columns(MsSpan line) {
  size_t columns = 0;
  for (size_t i = 0; i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t'); i++) {
    columns += line.ptr[i] == '\t' ? 4 : 1;
  }
  return columns;
}

/* Writes each full group of four leading spaces as a tab, one token per level; spaces left over
 * align continuation lines. The formatter works in spaces and converts once on exit. */
static MsSpan fmt_tabify(Fmt *f, MsSpan text) {
  MsStrBuild out = {0};
  size_t start = 0;
  for (size_t i = 0; i <= text.len; i++) {
    if (i < text.len && text.ptr[i] != '\n') {
      continue;
    }
    const MsSpan line = fmt_slice(text, start, i);
    const size_t spaces = fmt_indent_of(line);
    if (start > 0) {
      ms_strbuild_append_byte(&out, (uint8_t)('\n'));
    }
    for (size_t tab = 0; tab < spaces / 4; tab++) {
      ms_strbuild_append_byte(&out, (uint8_t)('\t'));
    }
    fmt_put(&out, fmt_slice(line, spaces / 4 * 4, line.len));
    start = i + 1;
  }
  return fmt_take(f, &out);
}

static void collect_multiline_strings(MsSpan source, const MsLexed *lexed, RangeList *out) {
  for (size_t i = 0; i < lexed->ntokens; i++) {
    const MsToken *t = &lexed->tokens[i];
    if (t->kind == MS_T_String && fmt_contains(fmt_token_text(source, t), "\n")) {
      range_list_push(out, ((MsByteRange){t->lo, t->hi}));
    }
  }
}

/* Replaces each tab in a code line's leading whitespace with four spaces, leaving lines inside
 * multi-line text and block comments untouched. */
static bool fmt_expand_indent_tabs(Fmt *f, MsSpan text, MsSpan *out) {
  MsLexed lexed;
  if (!fmt_lex(f, text, &lexed)) {
    return false;
  }
  RangeList string_ranges = {0};
  collect_multiline_strings(text, &lexed, &string_ranges);
  const MsByteRange *strings = string_ranges.ptr;
  const size_t nstrings = string_ranges.len;
  const MsByteRange *blocks = lexed.blocks;
  const size_t nblocks = lexed.nblocks;
  size_t si = 0, bi = 0;
  MsStrBuild result = {0};
  size_t at = 0;
  while (at < text.len) {
    size_t end = at;
    while (end < text.len && text.ptr[end] != '\n') {
      end++;
    }
    if (end < text.len) {
      end++; // the line keeps its newline
    }
    const MsSpan line = fmt_slice(text, at, end);
    while (si < nstrings && strings[si].end <= at) {
      si++;
    }
    while (bi < nblocks && blocks[bi].end <= at) {
      bi++;
    }
    const bool inside = (si < nstrings && strings[si].start < at) || (bi < nblocks && blocks[bi].start < at);
    const MsSpan body = fmt_trim_start_set(line, " \t");
    if (inside || line.ptr[0] != '\t') {
      fmt_put(&result, line);
    } else {
      for (size_t i = 0; i < line.len - body.len; i++) {
        ms_strbuild_append_text(&result, line.ptr[i] == '\t' ? "    " : " ");
      }
      fmt_put(&result, body);
    }
    at = end;
  }
  range_list_free(&string_ranges);
  *out = fmt_take(f, &result);
  return true;
}

/* ---- literal text that the line passes cannot see ---- */

/* Removes `columns` of leading whitespace, a tab counting four; false when the line lacks them or
 * a tab would be split. */
static bool fmt_strip_columns(MsSpan line, size_t columns, MsSpan *rest) {
  size_t taken = 0;
  for (size_t at = 0; at < line.len; at++) {
    if (taken == columns) {
      *rest = fmt_slice(line, at, line.len);
      return true;
    }
    if (line.ptr[at] == ' ') {
      taken += 1;
    } else if (line.ptr[at] == '\t') {
      taken += 4;
    } else {
      return false;
    }
    if (taken > columns) {
      return false;
    }
  }
  *rest = ms_span_of_text("");
  return taken == columns;
}

/* Moves every line after the first of `text` from indentation `before` to `after`; the text is
 * unchanged when a line lacks the indentation to give up. */
static MsSpan fmt_shift_lines(Fmt *f, MsSpan text, size_t before, size_t after) {
  MsStrBuild out = {0};
  size_t start = 0;
  bool first = true;
  for (size_t i = 0; i <= text.len; i++) {
    if (i < text.len && text.ptr[i] != '\n') {
      continue;
    }
    const MsSpan line = fmt_slice(text, start, i);
    start = i + 1;
    if (first) {
      fmt_put(&out, line);
      first = false;
      continue;
    }
    ms_strbuild_append_byte(&out, (uint8_t)('\n'));
    MsSpan rest;
    if (line.len == 0) {
      continue;
    }
    if (after >= before) {
      fmt_spaces(&out, after - before);
      fmt_put(&out, line);
    } else if (fmt_strip_columns(line, before - after, &rest)) {
      fmt_put(&out, rest);
    } else {
      ms_strbuild_free(&out);
      return text;
    }
  }
  return fmt_take(f, &out);
}

typedef struct Span {
  size_t lo, hi;
  bool block;
} Span;
MS_LIST_DEFINE(LitList, lit_list, Span)

static int64_t span_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const Span *x = (const void *)a;
  const Span *y = (const void *)b;
  if (x->lo != y->lo) {
    return x->lo < y->lo ? -1 : 1;
  }
  if (x->hi != y->hi) {
    return x->hi < y->hi ? -1 : 1;
  }
  return (int)x->block - (int)y->block;
}

/* A private-use marker absent from `text`, for placeholders that survive the line passes. */
static MsSpan fmt_marker(Fmt *f, MsSpan text) {
  for (uint32_t c = 0xE000; c <= 0xF8FF; c++) {
    MsStrBuild encoded = {0};
    ms_strbuild_append_utf8(&encoded, c);
    if (fmt_find(text, ms_strbuild_span(&encoded)) == FMT_NONE) {
      return fmt_take(f, &encoded);
    }
    ms_strbuild_free(&encoded);
  }
  for (size_t i = 0;; i++) {
    const MsSpan candidate = ms_message_format(f->arena, "\xee\x80\x80%z\xee\x80\x80", i);
    if (fmt_find(text, candidate) == FMT_NONE) {
      return candidate;
    }
  }
}

static MsSpan fmt_placeholder(Fmt *f, MsSpan marker, size_t index, bool block) {
  return block ? ms_message_format(f->arena, "//%S%z%S", marker, index, marker)
               : ms_message_format(f->arena, "\"%S%z\"", marker, index);
}

/* The multi-line string literals and block comments of `source`, in `spans`. False when the text
 * does not lex. */
static bool fmt_literal_spans(Fmt *f, MsSpan source, LitList *spans) {
  MsLexed lexed;
  if (!fmt_lex(f, source, &lexed)) {
    return false;
  }
  RangeList string_ranges = {0};
  collect_multiline_strings(source, &lexed, &string_ranges);
  for (size_t i = 0; i < string_ranges.len; i++) {
    lit_list_push(spans, ((Span){string_ranges.ptr[i].start, string_ranges.ptr[i].end, false}));
  }
  range_list_free(&string_ranges);
  for (size_t i = 0; i < lexed.nblocks; i++) {
    lit_list_push(spans, ((Span){lexed.blocks[i].start, lexed.blocks[i].end, true}));
  }
  return true;
}

/* `source` with a one-line placeholder in place of each span. */
static MsSpan fmt_mask_spans(Fmt *f, MsSpan source, MsSpan marker, const Span *spans, size_t nspans) {
  MsStrBuild masked = {0};
  size_t copied = 0;
  for (size_t i = 0; i < nspans; i++) {
    fmt_put(&masked, fmt_slice(source, copied, spans[i].lo));
    fmt_put(&masked, fmt_placeholder(f, marker, i, spans[i].block));
    copied = spans[i].hi;
  }
  fmt_put(&masked, fmt_slice(source, copied, source.len));
  return fmt_take(f, &masked);
}

/* `formatted` with each placeholder replaced by the span's original text, shifted to the
 * indentation of the line it landed on. */
static MsSpan fmt_unmask_spans(Fmt *f, MsSpan source, MsSpan formatted, MsSpan marker, const Span *spans,
                               size_t nspans) {
  MsStrBuild result = {0};
  size_t copied = 0;
  for (size_t i = 0; i < nspans; i++) {
    const MsSpan text = fmt_slice(source, spans[i].lo, spans[i].hi);
    const size_t line_break = fmt_rfind_byte(fmt_slice(source, 0, spans[i].lo), '\n');
    const size_t line_start = line_break == FMT_NONE ? 0 : line_break + 1;
    const size_t before = fmt_indent_of(fmt_slice(source, line_start, source.len));
    const MsSpan placeholder = fmt_placeholder(f, marker, i, spans[i].block);
    const size_t at = copied + fmt_find(fmt_slice(formatted, copied, formatted.len), placeholder);
    fmt_put(&result, fmt_slice(formatted, copied, at));
    const MsSpan so_far = fmt_tail(&result, 0);
    const size_t last_break = fmt_rfind_byte(so_far, '\n');
    const size_t result_line_start = last_break == FMT_NONE ? 0 : last_break + 1;
    const size_t after = ms_indent_columns(fmt_slice(so_far, result_line_start, so_far.len));
    fmt_put(&result, fmt_shift_lines(f, text, before, after));
    copied = at + placeholder.len;
  }
  fmt_put(&result, fmt_slice(formatted, copied, formatted.len));
  return fmt_take(f, &result);
}

/* ---- paragraph breaks ---- */

typedef struct Paragraphs {
  Fmt *fmt;
  const MsSpan *lines;
  size_t nlines;
  bool *breaks; /* by line number */
} Paragraphs;

/* Keeps leading comments with the node they describe, ignoring authored blank lines. Stops at code
 * or a different indentation. */
static void para_before(Paragraphs *p, size_t line) {
  const size_t indent = fmt_indent_of(p->lines[line - 1]);
  while (line > 1) {
    const MsSpan previous = p->lines[line - 2];
    if (fmt_is_blank(previous)) {
      line--;
      continue;
    }
    if (!fmt_starts(fmt_trim(previous), "//") || fmt_indent_of(previous) != indent) {
      break;
    }
    line--;
  }
  p->breaks[line] = true;
}

static bool para_leading_comment(const Paragraphs *p, size_t line) {
  const size_t indent = fmt_indent_of(p->lines[line - 1]);
  for (size_t i = line - 1; i > 0; i--) {
    const MsSpan candidate = p->lines[i - 1];
    if (!fmt_is_blank(candidate)) {
      return fmt_starts(fmt_trim_start(candidate), "//") && fmt_indent_of(candidate) == indent;
    }
  }
  return false;
}

/* A binding that names something. `void value` is a binding of `_` and reads as a call. */
static bool para_is_binding(const Paragraphs *p, const MsStmt *s) {
  if (s->kind != MS_S_BIND) {
    return false;
  }
  const MsPattern *pattern = s->u.bind.pattern;
  return !(pattern->kind == MS_P_NAME && fmt_is(ms_names_span(p->fmt->names, pattern->u.name), "_"));
}

/* The line a binding starts on; a binding in a `var (...)` group starts on the group's keyword
 * line so the group moves as one unit. */
static size_t para_statement_line(const MsStmt *s) {
  return s->kind == MS_S_BIND && s->u.bind.has_group ? s->u.bind.group.line : s->pos.line;
}

static bool para_guard_statement(const MsStmt *s) {
  if (s->kind != MS_S_IF || s->u.branch.else_body.len != 0 || s->u.branch.body.len != 1) {
    return false;
  }
  const uint8_t kind = s->u.branch.body.ptr[0]->kind;
  return kind == MS_S_RETURN || kind == MS_S_BREAK || kind == MS_S_CONTINUE;
}

static bool para_block(const MsStmt *s) {
  // Single-step blocks belong to the surrounding cluster. Count syntax, rather than source
  // lines, so wrapping a header cannot add paragraphs on the next formatting pass.
  const MsExpr *value = fmt_statement_value(s);
  if (value != NULL) {
    while (value->kind == MS_E_UNARY) {
      value = value->u.bin.left;
    }
    if (fmt_is_written_match(value) || fmt_block_lambda(value)) {
      return true;
    }
    if (value->kind == MS_E_CALL) {
      for (uint32_t i = 0; i < value->u.call.args.len; i++) {
        if (fmt_block_lambda(value->u.call.args.ptr[i].value)) {
          return true;
        }
      }
    }
  }
  switch ((MsStmtKind)s->kind) {
  case MS_S_IF:
    return !para_guard_statement(s) && (s->u.branch.body.len > 1 || s->u.branch.else_body.len != 0 ||
                                        (s->u.branch.body.len == 1 && para_block(s->u.branch.body.ptr[0])));
  case MS_S_WHILE:
    return s->u.loop.body.len > 1 || (s->u.loop.body.len == 1 && para_block(s->u.loop.body.ptr[0]));
  case MS_S_FOR:
    return s->u.each.body.len > 1 || (s->u.each.body.len == 1 && para_block(s->u.each.body.ptr[0]));
  default:
    return false;
  }
}

static void para_visit_block(void *ctx, MsStmts body) {
  Paragraphs *p = ctx;
  for (uint32_t i = 1; i < body.len; i++) {
    const MsStmt *previous = body.ptr[i - 1];
    const MsStmt *current = body.ptr[i];
    const size_t line = para_statement_line(current);
    if (para_statement_line(previous) == line) {
      continue;
    }
    const bool lone_return = body.len == 2 && current->kind == MS_S_RETURN;
    if (para_block(previous) || para_block(current) ||
        (para_guard_statement(previous) && !para_guard_statement(current) && !lone_return) ||
        (!para_is_binding(p, previous) && para_is_binding(p, current)) || para_leading_comment(p, line)) {
      para_before(p, line);
    }
  }
}

enum { GROUP_NONE, GROUP_CONSTANT, GROUP_ALIAS, GROUP_IMPORT };

/* Breaks between top-level declarations and import sections. */
static void para_top_level(Paragraphs *p, const MsModule *module, size_t nlines) {
  Fmt *f = p->fmt;
  // Imports may be interleaved with declarations. Separate each import section while keeping
  // consecutive imports, constants and aliases together.
  uint8_t *group_of = MS_ARENA_NEW_ARRAY(f->arena, uint8_t, nlines + 2);
  memset(group_of, GROUP_NONE, nlines + 2);
  U32List top_level = {0};
  for (uint32_t i = 0; i < module->ndecls; i++) {
    const MsDecl *d = module->decls[i];
    u32_list_push(&top_level, d->pos.line);
    if (d->kind == MS_D_CONST) {
      group_of[d->pos.line] = GROUP_CONSTANT;
    } else if (d->kind == MS_D_ALIAS) {
      group_of[d->pos.line] = GROUP_ALIAS;
    }
  }
  for (uint32_t i = 0; i < module->nimports; i++) {
    const uint32_t line = module->imports[i].pos.line;
    if (group_of[line] == GROUP_NONE) {
      u32_list_push(&top_level, line);
    }
    group_of[line] = GROUP_IMPORT;
  }
  uint32_t *lines_sorted = top_level.ptr;
  const size_t ntop = top_level.len;
  for (size_t i = 1; i < ntop; i++) {
    const uint32_t key = lines_sorted[i];
    size_t j = i;
    while (j > 0 && lines_sorted[j - 1] > key) {
      lines_sorted[j] = lines_sorted[j - 1];
      j--;
    }
    lines_sorted[j] = key;
  }
  for (size_t i = 1; i < ntop; i++) {
    const uint8_t a = group_of[lines_sorted[i - 1]];
    const uint8_t b = group_of[lines_sorted[i]];
    if (a == GROUP_NONE || a != b) {
      para_before(p, lines_sorted[i]);
    }
  }
  u32_list_free(&top_level);
}

/* Clauses of a grouped import are separated by section. */
static void para_import_clauses(Paragraphs *p, const MsModule *module) {
  Fmt *f = p->fmt;
  for (uint32_t i = 1; i < module->nimports; i++) {
    const MsImport *a = &module->imports[i - 1];
    const MsImport *b = &module->imports[i];
    if (a->pos.offset == b->pos.offset && a->pos.line == b->pos.line && a->pos.column == b->pos.column &&
        (a->clause.offset != b->clause.offset || a->clause.line != b->clause.line ||
         a->clause.column != b->clause.column)) {
      const MsSpan qa = ms_message_format(f->arena, "\"%S", a->path);
      const MsSpan qb = ms_message_format(f->arena, "\"%S", b->path);
      if (fmt_import_section(qa) != fmt_import_section(qb)) {
        para_before(p, b->clause.line);
      }
    }
  }
}

static void fmt_paragraph_breaks(Fmt *f, const MsModule *module, const MsSpan *lines, size_t nlines,
                                 bool *breaks) {
  Paragraphs p = {.fmt = f, .lines = lines, .nlines = nlines, .breaks = breaks};
  para_top_level(&p, module, nlines);
  para_import_clauses(&p, module);
  const MsVisitor visitor = {.ctx = &p, .block = para_visit_block};
  for (uint32_t i = 0; i < module->ndecls; i++) {
    ms_walk_decl(&visitor, module->decls[i]);
  }
}

/* ---- the line pass ---- */

typedef enum LineStep { LINE_FAILED, LINE_DONE, LINE_AGAIN } LineStep;

/* The code tokens of a source (layout tokens left out), grouped by line: line `n` holds the run
 * of `count[n]` tokens starting at `code[first[n]]`. */
typedef struct LineTokens {
  MsToken *code;
  uint32_t *first, *count;
} LineTokens;

static LineTokens fmt_line_tokens(Fmt *f, const MsLexed *lexed, size_t nlines) {
  LineTokens index = {.code = MS_ARENA_NEW_ARRAY(f->arena, MsToken, lexed->ntokens + 1),
                      .first = MS_ARENA_NEW_ARRAY(f->arena, uint32_t, nlines + 3),
                      .count = MS_ARENA_NEW_ARRAY(f->arena, uint32_t, nlines + 3)};
  memset(index.count, 0, (nlines + 3) * sizeof *index.count);
  size_t ncode = 0;
  for (size_t i = 0; i < lexed->ntokens; i++) {
    const MsToken *t = &lexed->tokens[i];
    if (fmt_layout_token((MsTok)t->kind)) {
      continue;
    }
    if (index.count[t->pos.line] == 0) {
      index.first[t->pos.line] = (uint32_t)ncode;
    }
    index.count[t->pos.line]++;
    index.code[ncode++] = *t;
  }
  return index;
}

/* One line of code: token spacing, a wrapped import, and the trailing comment kept. */
static MsSpan fmt_code_line(Fmt *f, MsSpan source, MsSpan line, const MsToken *parts, size_t nparts) {
  MsStrBuild formatted = {0};
  fmt_spaces(&formatted, parts[0].pos.column - 1);
  for (size_t i = 0; i < nparts; i++) {
    if (i > 0 && fmt_token_space(parts, i)) {
      ms_strbuild_append_byte(&formatted, (uint8_t)(' '));
    }
    fmt_put(&formatted, fmt_token_text(source, &parts[i]));
  }
  const MsToken *last = &parts[nparts - 1];
  const size_t tail = last->pos.column - 1 + (last->hi - last->lo);
  MsSpan rows;
  if (fmt_wrap_import(f, parts, nparts, ms_strbuild_span(&formatted), source, &rows)) {
    ms_strbuild_clear(&formatted);
    fmt_put(&formatted, rows);
  }
  if (tail < line.len) {
    const size_t comment = fmt_find(fmt_slice(line, tail, line.len), ms_span_of_text("//"));
    if (comment != FMT_NONE) {
      ms_strbuild_append_text(&formatted, "  ");
      fmt_put(&formatted, fmt_trim_end_set(fmt_slice(line, tail + comment, line.len), " \t"));
    }
  }
  return fmt_take(f, &formatted);
}

/* A comment-only line: indentation snapped down to a multiple of four. */
static MsSpan fmt_comment_line(Fmt *f, MsSpan line) {
  const MsSpan stripped = fmt_trim_start_set(line, " ");
  MsStrBuild text = {0};
  fmt_spaces(&text, (size_t)((line.len - stripped.len) / 4) * 4);
  fmt_put(&text, fmt_trim_end_set(stripped, " \t"));
  return fmt_take(f, &text);
}

/* The formatted lines of `lines`, with paragraph breaks. `*realigned` is set when a comment-only
 * line changed indentation: it can need the blank lines a dedent gets, which only the next pass
 * sees. */
static void fmt_format_lines(Fmt *f, MsSpan source, const MsSpan *lines, size_t nlines, const bool *breaks,
                             const LineTokens *index, SpanList *output, bool *realigned) {
  bool blank = true;
  for (size_t at = 0; at < nlines; at++) {
    const MsSpan line = lines[at];
    if (breaks[at + 1] && !blank) {
      span_list_push(output, ms_span_of_text(""));
      blank = true;
    }
    const size_t nparts = index->count[at + 1];
    if (nparts != 0) {
      span_list_push(output, fmt_code_line(f, source, line, &index->code[index->first[at + 1]], nparts));
      blank = false;
    } else if (!fmt_is_blank(line)) {
      *realigned = *realigned || fmt_indent_of(line) % 4 != 0;
      span_list_push(output, fmt_comment_line(f, line));
      blank = false;
    } else if (!blank && at > 0 && fmt_starts(fmt_trim(lines[at - 1]), "//")) {
      // A blank line after a comment-only line separates the comment block from what follows
      // (a module header from the first declaration's doc).
      span_list_push(output, ms_span_of_text(""));
      blank = true;
    }
  }
}

/* Reflows comments and lays out expressions in the formatted lines; false when the text stops
 * parsing. */
static bool fmt_finish_lines(Fmt *f, const SpanList *output, MsSpan *result) {
  size_t nout = output->len;
  while (nout > 0 && output->ptr[nout - 1].len == 0) {
    nout--;
  }
  if (nout == 0) {
    *result = ms_span_of_text("");
    return true;
  }
  SpanList wrapped = {0};
  fmt_wrap_comments(f, output->ptr, nout, &wrapped);
  MsStrBuild joined = {0};
  for (size_t i = 0; i < wrapped.len; i++) {
    fmt_put(&joined, wrapped.ptr[i]);
    ms_strbuild_append_byte(&joined, (uint8_t)('\n'));
  }
  span_list_free(&wrapped);
  const MsSpan joined_text = fmt_take(f, &joined);
  MsModule module;
  return fmt_expression_layout(f, joined_text, result) && fmt_parse(f, *result, &module);
}

/* The suite headers re-laid out by expression layout move their suites with them: the lines and
 * the lexed tokens are replaced. */
static bool fmt_realign_headers(Fmt *f, SpanList *aligned, MsSpan *normalized, MsLexed *lexed) {
  *normalized = fmt_join_lines(f, aligned->ptr, aligned->len);
  return fmt_lex(f, *normalized, lexed);
}

/* One run of the line passes. LINE_AGAIN means `*out` is a rewritten source to run them on again. */
static LineStep format_lines_step(Fmt *f, MsSpan source, MsSpan *out) {
  MsSpan normalized = fmt_normalize(f, source);
  SpanList line_list = {0};
  size_t nlines = fmt_split_lines(normalized, &line_list);
  const MsSpan *lines = line_list.ptr;
  LineStep step = LINE_FAILED;
  SpanList aligned = {0};
  SpanList output = {0};
  MsModule module;
  MsLexed lexed;
  MsSpan changed;
  if (!fmt_parse(f, normalized, &module)) {
    goto done;
  }
  if (fmt_compact(f, &module, normalized, &changed)) {
    MsModule compacted_module;
    if (fmt_parse(f, changed, &compacted_module)) {
      *out = changed;
      step = LINE_AGAIN;
      goto done;
    }
  }
  if (fmt_drop_default_error(f, &module, normalized, &changed)) {
    *out = changed;
    step = LINE_AGAIN;
    goto done;
  }
  bool *breaks = MS_ARENA_NEW_ARRAY(f->arena, bool, nlines + 2);
  memset(breaks, 0, (nlines + 2) * sizeof *breaks);
  fmt_paragraph_breaks(f, &module, lines, nlines, breaks);
  if (!fmt_lex(f, normalized, &lexed)) {
    goto done;
  }
  if (fmt_normalize_blocks(f, normalized, lexed.tokens, lexed.ntokens, &changed)) {
    *out = changed;
    step = LINE_AGAIN;
    goto done;
  }
  if (fmt_group_names(f, normalized, lexed.tokens, lexed.ntokens, &changed)) {
    *out = changed;
    step = LINE_AGAIN;
    goto done;
  }
  if (fmt_group_imports(f, normalized, lexed.tokens, lexed.ntokens, &changed)) {
    *out = changed;
    step = LINE_AGAIN;
    goto done;
  }
  if (fmt_align_suite_headers(f, lines, nlines, lexed.tokens, lexed.ntokens, &aligned)) {
    nlines = aligned.len;
    lines = aligned.ptr;
    if (!fmt_realign_headers(f, &aligned, &normalized, &lexed)) {
      goto done;
    }
  }
  const LineTokens index = fmt_line_tokens(f, &lexed, nlines);
  bool realigned = false;
  fmt_format_lines(f, normalized, lines, nlines, breaks, &index, &output, &realigned);
  MsSpan result;
  if (!fmt_finish_lines(f, &output, &result)) {
    goto done;
  }
  *out = result;
  step = realigned && !fmt_eq(result, source) ? LINE_AGAIN : LINE_DONE;
done:
  span_list_free(&aligned);
  span_list_free(&output);
  span_list_free(&line_list);
  return step;
}

FmtParsed *fmt_parsed_entry(Fmt *f, MsSpan source) {
  for (size_t index = 0; index < f->nparsed; index++) {
    if (fmt_eq(f->parsed[index].text, source)) {
      return &f->parsed[index];
    }
  }
  if (f->nparsed == f->cap_parsed) {
    const size_t cap = f->cap_parsed == 0 ? 16 : f->cap_parsed * 2;
    FmtParsed *grown = ms_realloc(f->parsed, cap * sizeof *grown);
    f->parsed = grown;
    f->cap_parsed = cap;
  }
  FmtParsed *entry = &f->parsed[f->nparsed++];
  *entry = (FmtParsed){.text = ms_arena_copy(&f->memo, source)};
  return entry;
}

static void fmt_memo_free(Fmt *f) {
  ms_free(f->parsed);
  ms_arena_free(&f->memo);
}

static bool fmt_lines(Fmt *f, MsSpan source, MsSpan *out) {
  for (;;) {
    const LineStep step = format_lines_step(f, source, out);
    if (step != LINE_AGAIN) {
      return step == LINE_DONE;
    }
    source = *out;
  }
}

/* One formatting pass over `source`. */
static bool fmt_once(Fmt *f, MsSpan source, MsSpan *out) {
  MsModule module;
  if (!fmt_parse(f, source, &module)) {
    return false;
  }
  MsSpan normalized = fmt_normalize(f, source);
  if (fmt_contains(normalized, "\t") && !fmt_expand_indent_tabs(f, normalized, &normalized)) {
    return false;
  }
  LitList spans = {0};
  if (!fmt_literal_spans(f, normalized, &spans)) {
    return false;
  }
  const size_t nspans = spans.len;
  Span *list = spans.ptr;
  MsSpan lined;
  if (nspans == 0) {
    lit_list_free(&spans);
    if (!fmt_lines(f, normalized, &lined)) {
      return false;
    }
    *out = fmt_tabify(f, lined);
    return true;
  }
  ms_sort((uint8_t *)list, nspans, sizeof *list, span_order, NULL);
  // The line-based passes cannot see inside a multi-line text literal, so a one-line placeholder
  // stands in for each and the literal text returns afterwards, shifted with the line it lands on.
  const MsSpan marker = fmt_marker(f, normalized);
  const MsSpan masked = fmt_mask_spans(f, normalized, marker, list, nspans);
  const bool formatted_ok = fmt_lines(f, masked, &lined);
  if (formatted_ok) {
    const MsSpan formatted = fmt_tabify(f, lined);
    *out = fmt_unmask_spans(f, normalized, formatted, marker, list, nspans);
  }
  lit_list_free(&spans);
  if (!formatted_ok) {
    return false;
  }
  return fmt_parse(f, *out, &module);
}

/* ---- the entry point ---- */

bool ms_format(MsArena *result_arena, MsSpan source, MsStrBuild *out, MsDiag *diag) {
  MsArena arena = {0};
  MsNames names;
  ms_names_init(&names);
  Fmt f = {.arena = &arena, .names = &names};
  MsSpan text = source;
  bool ok = fmt_once(&f, text, &text);
  // A compound-assignment rewrite is judged on the text of this round, so format again until a
  // round changes nothing. A second run of `ms fmt` then changes nothing.
  for (int round = 0; ok && round < 4; round++) {
    MsModule module;
    MsSpan compacted;
    const bool parsed = fmt_parse(&f, text, &module);
    const bool again = parsed && fmt_compact(&f, &module, text, &compacted);
    ok = parsed;
    if (!again) {
      break;
    }
    ok = fmt_once(&f, text, &text);
  }
  if (ok) {
    ms_strbuild_append(out, text);
  } else {
    *diag = f.diag;
    diag->message = ms_arena_copy(result_arena, f.diag.message);
    diag->replacement = ms_arena_copy(result_arena, f.diag.replacement);
  }
  fmt_memo_free(&f);
  ms_names_free(&names);
  ms_arena_free(&arena);
  return ok;
}
