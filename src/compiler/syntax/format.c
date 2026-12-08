/* syntax/format.c: formatter core: syntax helpers, edit splicer, delimiter pairing, token rendering, masking,
 * paragraph breaks, line pass, and ms_format. */
#include "compiler/syntax/format.h"
#include "base/alloc.h"
#include "base/sort.h"
#include "compiler/syntax/format_internal.h"
#include "compiler/syntax/walk.h"

/* ---- shared syntax & edit helpers ---- */

bool fmt_block_lambda(const MsExpr *e) {
  if (e->kind != MS_E_LAMBDA) {
    return false;
  }
  MsStmts body = e->u.lambda.body;
  uint32_t heads = 0;
  while (heads < body.len && fmt_is_destructure_head(body.ptr[heads])) {
    heads++;
  }
  return body.len - heads > 1;
}

const MsExpr *fmt_statement_value(const MsStmt *s) {
  switch ((MsStmtKind)s->kind) {
  case MS_S_BIND: return s->u.bind.value;
  case MS_S_ASSIGN: return s->u.assign.value;
  case MS_S_CALL:
  case MS_S_RETURN: return s->u.expr;
  case MS_S_IF: return s->u.branch.cond;
  case MS_S_WHILE: return s->u.loop.cond;
  case MS_S_FOR: return s->u.each.iter;
  case MS_S_BREAK:
  case MS_S_CONTINUE: return NULL;
  }
  return NULL;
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
  const MsPos a = s->u.bind.pattern->pos, b = s->u.bind.value->pos;
  return a.offset == s->pos.offset && a.line == s->pos.line && a.column == s->pos.column &&
         b.offset == s->pos.offset && b.line == s->pos.line && b.column == s->pos.column;
}

MsSpan fmt_apply_edits(Fmt *f, MsSpan source, const FmtEdit *edits, size_t count) {
  MsStrBuild out = {0};
  size_t cursor = 0;
  for (size_t i = 0; i < count; i++) {
    ms_strbuild_append(&out, fmt_slice(source, cursor, edits[i].from));
    ms_strbuild_append(&out, edits[i].text);
    cursor = edits[i].to;
  }
  ms_strbuild_append(&out, fmt_slice(source, cursor, source.len));
  return fmt_take(f, &out);
}

static int64_t fmt_edit_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const FmtEdit *x = (const FmtEdit *)(const void *)a, *y = (const FmtEdit *)(const void *)b;
  if (x->from != y->from) {
    return x->from < y->from ? -1 : 1;
  }
  if (x->to != y->to) {
    return x->to < y->to ? -1 : 1;
  }
  return x->order < y->order ? -1 : x->order > y->order ? 1 : ms_span_compare(x->text, y->text);
}

bool fmt_apply_edit_list(Fmt *f, MsSpan source, EditList *edits, bool merge_inserts, MsSpan *out) {
  const size_t count = edits->len;
  if (count == 0) {
    edit_list_free(edits);
    *out = source;
    return false;
  }
  FmtEdit *list = edits->ptr;
  if (count > 1) {
    ms_sort((uint8_t *)list, count, sizeof *list, fmt_edit_order, NULL);
  }
  if (merge_inserts) {
    FmtEdit *merged = MS_ARENA_NEW_ARRAY(f->arena, FmtEdit, count + 1);
    size_t nmerged = 0;
    for (size_t i = 0; i < count;) {
      size_t end = i;
      MsStrBuild text = {0};
      while (end < count && list[end].from == list[i].from) {
        if (list[end].close) {
          ms_strbuild_append(&text, list[end].text);
        }
        end++;
      }
      for (size_t k = i; k < end; k++) {
        if (!list[k].close) {
          ms_strbuild_append(&text, list[k].text);
        }
      }
      merged[nmerged++] = (FmtEdit){.from = list[i].from, .to = list[i].from, .text = fmt_take(f, &text)};
      i = end;
    }
    *out = fmt_apply_edits(f, source, merged, nmerged);
  } else {
    size_t kept = 0, cursor = 0;
    for (size_t i = 0; i < count; i++) {
      if (list[i].from >= cursor) {
        list[kept++] = list[i];
        cursor = list[i].to;
      }
    }
    *out = fmt_apply_edits(f, source, list, kept);
  }
  edit_list_free(edits);
  return true;
}

static bool fmt_drop_default_error(Fmt *f, const MsModule *module, MsSpan text, MsSpan *out) {
  if (module->nredundant_error == 0) {
    return false;
  }
  FmtEdit *edits = MS_ARENA_NEW_ARRAY(f->arena, FmtEdit, module->nredundant_error);
  size_t count = 0;
  for (uint32_t i = 0; i < module->nredundant_error; i++) {
    const MsOffsetRange r = module->redundant_error[i];
    if (count == 0 || edits[count - 1].from < r.start) {
      edits[count++] = (FmtEdit){.from = r.start, .to = r.end};
    }
  }
  *out = fmt_apply_edits(f, text, edits, count);
  return true;
}

bool fmt_match_pairs(const MsToken *tokens, size_t ntokens, bool include_blocks, size_t *pairs) {
  for (size_t i = 0; i < ntokens; i++) {
    pairs[i] = FMT_NONE;
  }
  IndexList stack = {0};
  bool ok = true;
  for (size_t i = 0; i < ntokens && ok; i++) {
    const MsTok k = (MsTok)tokens[i].kind;
    if (FMT_HAS(k, MS_TF_OPEN) || (include_blocks && k == MS_T_BlockOpen)) {
      index_list_push(&stack, i);
    } else if (FMT_HAS(k, MS_TF_CLOSE) || (include_blocks && k == MS_T_BlockClose)) {
      if (stack.len == 0) {
        ok = false;
        break;
      }
      const size_t open = stack.ptr[--stack.len];
      const MsTok okind = (MsTok)tokens[open].kind;
      const bool match = (okind == MS_T_LParen && k == MS_T_RParen) ||
                         (okind == MS_T_LBracket && k == MS_T_RBracket) ||
                         (okind == MS_T_LBrace && k == MS_T_RBrace) ||
                         (okind == MS_T_BlockOpen && k == MS_T_BlockClose);
      if (!match) {
        ok = false;
        break;
      }
      pairs[open] = i;
      pairs[i] = open;
    }
  }
  ok = ok && stack.len == 0;
  index_list_free(&stack);
  return ok;
}

/* ---- token spacing and flat token rendering ---- */

static int fmt_closes_parameter_list(const MsToken *tokens, size_t count) {
  int depth = 0;
  size_t at = FMT_NONE;
  for (size_t index = count; index > 0; index--) {
    const MsTok kind = (MsTok)tokens[index - 1].kind;
    if (kind == MS_T_RParen) {
      depth++;
    } else if (kind == MS_T_LParen && --depth == 0) {
      at = index - 1;
      break;
    }
  }
  if (at == FMT_NONE) {
    return -1;
  }
  if (at > 0 && tokens[at - 1].kind == MS_T_RBracket) {
    depth = 0;
    while (at > 0) {
      at--;
      if (tokens[at].kind == MS_T_RBracket) {
        depth++;
      } else if (tokens[at].kind == MS_T_LBracket && --depth == 0) {
        break;
      }
    }
  }
  return (at >= 1 && tokens[at - 1].kind == MS_T_Fn) ||
         (at >= 2 && tokens[at - 1].kind == MS_T_Name && tokens[at - 2].kind == MS_T_Fn);
}

static bool minus_is_unary(const MsToken *tokens, size_t at) {
  return at == 1 || (ms_tok_meta[tokens[at - 2].kind].flags & MS_TF_END_OPERAND) == 0;
}

bool fmt_token_space(const MsToken *tokens, size_t at) {
  const MsTok current = (MsTok)tokens[at].kind, previous = (MsTok)tokens[at - 1].kind;
  if (previous == MS_T_Bang && current == MS_T_Name && tokens[at].lo == tokens[at - 1].hi) {
    return false;
  }
  if (current == MS_T_Assign && FMT_HAS(previous, MS_TF_ARITH) &&
      tokens[at - 1].end.offset == tokens[at].pos.offset) {
    return false;
  }
  if (previous == MS_T_Amp && at == 1) {
    return tokens[at].lo > tokens[at - 1].hi;
  }
  if (previous == MS_T_Amp && at >= 2) {
    return !minus_is_unary(tokens, at) &&
           (tokens[at].lo > tokens[at - 1].hi || tokens[at - 1].lo == tokens[at - 2].hi);
  }
  if (current == MS_T_DotDot || previous == MS_T_DotDot || previous == MS_T_Amp) {
    return false;
  }
  switch (current) {
  case MS_T_RParen:
  case MS_T_RBracket:
  case MS_T_RBrace:
  case MS_T_Comma:
  case MS_T_Dot:
  case MS_T_Colon:
  case MS_T_Question:
  case MS_T_Bang:
    return false;
  default:
    break;
  }
  if (previous == MS_T_LParen || previous == MS_T_LBracket || previous == MS_T_LBrace || previous == MS_T_Dot) {
    return false;
  }
  if (current == MS_T_LParen &&
      (previous == MS_T_Name || previous == MS_T_RParen || previous == MS_T_RBracket || previous == MS_T_Fn)) {
    if (previous == MS_T_Name) {
      return tokens[at].lo != tokens[at - 1].hi;
    }
    if (previous != MS_T_RParen) {
      return false;
    }
    const int closes = fmt_closes_parameter_list(tokens, at);
    return closes < 0 ? tokens[at].lo != tokens[at - 1].hi : closes == 1;
  }
  if (previous == MS_T_RBracket && current == MS_T_Name && at >= 3 &&
      tokens[at - 3].kind == MS_T_LBracket && tokens[at - 2].kind == MS_T_Number) {
    return false;
  }
  if (current == MS_T_LBracket && (previous == MS_T_Name || previous == MS_T_SelfKw ||
                                   previous == MS_T_RBracket || previous == MS_T_RParen)) {
    return previous == MS_T_Name && tokens[at].lo != tokens[at - 1].hi;
  }
  if ((previous == MS_T_Minus || previous == MS_T_Tilde) && minus_is_unary(tokens, at)) {
    return false;
  }
  return true;
}

void fmt_tokens_flat(MsSpan source, const MsToken *tokens, size_t from, size_t to, MsStrBuild *out) {
  TokenList code = {0};
  for (size_t i = from; i < to; i++) {
    if (FMT_HAS(tokens[i].kind, MS_TF_LAYOUT)) {
      continue;
    }
    token_list_push(&code, tokens[i]);
    if (code.len > 1 && fmt_token_space(code.ptr, code.len - 1)) {
      ms_strbuild_append_byte(out, ' ');
    }
    ms_strbuild_append(out, fmt_token_text(source, &tokens[i]));
  }
  token_list_free(&code);
}

/* ---- lines, indentation, tab expansion, and literal masking ---- */

static MsSpan fmt_normalize(Fmt *f, MsSpan text) {
  if (!ms_span_has_byte(text, '\r')) {
    return text;
  }
  MsStrBuild out = {0};
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '\r' && i + 1 < text.len && text.ptr[i + 1] == '\n') {
      continue;
    }
    ms_strbuild_append_byte(&out, text.ptr[i]);
  }
  return fmt_take(f, &out);
}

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

size_t ms_indent_columns(MsSpan line) {
  size_t columns = 0;
  for (size_t i = 0; i < line.len && ms_ascii_is_blank(line.ptr[i]); i++) {
    columns += line.ptr[i] == '\t' ? 4 : 1;
  }
  return columns;
}

bool fmt_apply_line_shifts(Fmt *f, const MsSpan *lines, size_t nlines, const int64_t *shift, bool preserve_blank,
                           SpanList *out) {
  bool changed = false;
  for (size_t i = 0; i < nlines; i++) {
    const MsSpan line = lines[i];
    const int64_t delta = shift[i + 1];
    if (preserve_blank && fmt_is_blank(line)) {
      span_list_push(out, line);
    } else if (delta > 0 && !fmt_is_blank(line)) {
      MsStrBuild buf = {0};
      fmt_spaces(&buf, (size_t)delta);
      ms_strbuild_append(&buf, line);
      span_list_push(out, fmt_take(f, &buf));
      changed = true;
    } else if (delta < 0) {
      const size_t indent = fmt_indent_of(line);
      const size_t cut = (size_t)-delta < indent ? (size_t)-delta : indent;
      span_list_push(out, fmt_slice(line, cut, line.len));
      changed = changed || cut != 0;
    } else {
      span_list_push(out, line);
    }
  }
  return changed;
}

/* Expands leading `\t` to four spaces on `text` where multi-line strings and block comments are masked. */
static MsSpan fmt_expand_masked_tabs(Fmt *f, MsSpan text) {
  if (!ms_span_has_byte(text, '\t')) {
    return text;
  }
  MsStrBuild result = {0};
  for (size_t at = 0; at < text.len;) {
    size_t end = at;
    while (end < text.len && text.ptr[end] != '\n') {
      end++;
    }
    if (end < text.len) {
      end++;
    }
    const MsSpan line = fmt_slice(text, at, end);
    const MsSpan body = fmt_trim_start_set(line, " \t");
    if (line.ptr[0] != '\t') {
      ms_strbuild_append(&result, line);
    } else {
      for (size_t i = 0; i < line.len - body.len; i++) {
        ms_strbuild_append_text(&result, line.ptr[i] == '\t' ? "    " : " ");
      }
      ms_strbuild_append(&result, body);
    }
    at = end;
  }
  return fmt_take(f, &result);
}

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
      ms_strbuild_append_byte(&out, '\n');
    }
    for (size_t tab = 0; tab < spaces / 4; tab++) {
      ms_strbuild_append_byte(&out, '\t');
    }
    ms_strbuild_append(&out, fmt_slice(line, spaces / 4 * 4, line.len));
    start = i + 1;
  }
  return fmt_take(f, &out);
}

static bool fmt_strip_columns(MsSpan line, size_t columns, MsSpan *rest) {
  size_t taken = 0;
  for (size_t at = 0; at < line.len; at++) {
    if (taken == columns) {
      *rest = fmt_slice(line, at, line.len);
      return true;
    }
    if (!ms_ascii_is_blank(line.ptr[at])) {
      return false;
    }
    taken += line.ptr[at] == '\t' ? 4 : 1;
    if (taken > columns) {
      return false;
    }
  }
  *rest = (MsSpan){0};
  return taken == columns;
}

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
      ms_strbuild_append(&out, line);
      first = false;
      continue;
    }
    ms_strbuild_append_byte(&out, '\n');
    MsSpan rest;
    if (line.len == 0) {
      continue;
    }
    if (after >= before) {
      fmt_spaces(&out, after - before);
      ms_strbuild_append(&out, line);
    } else if (fmt_strip_columns(line, before - after, &rest)) {
      ms_strbuild_append(&out, rest);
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
  const Span *x = (const Span *)(const void *)a, *y = (const Span *)(const void *)b;
  if (x->lo != y->lo) {
    return x->lo < y->lo ? -1 : 1;
  }
  return x->hi != y->hi ? (x->hi < y->hi ? -1 : 1) : (int)x->block - (int)y->block;
}

static MsSpan fmt_marker(Fmt *f, MsSpan text) {
  for (uint32_t c = 0xE000; c <= 0xF8FF; c++) {
    MsStrBuild encoded = {0};
    ms_strbuild_append_utf8(&encoded, c);
    const MsSpan cand = ms_strbuild_span(&encoded);
    if (ms_find(text.ptr, text.len, cand.ptr, cand.len) == FMT_NONE) {
      return fmt_take(f, &encoded);
    }
    ms_strbuild_free(&encoded);
  }
  for (size_t i = 0;; i++) {
    const MsSpan cand = ms_message_format(f->arena, "\xee\x80\x80%z\xee\x80\x80", i);
    if (ms_find(text.ptr, text.len, cand.ptr, cand.len) == FMT_NONE) {
      return cand;
    }
  }
}

static MsSpan fmt_placeholder(Fmt *f, MsSpan marker, size_t index, bool block) {
  return ms_message_format(f->arena, block ? "//%S%z%S" : "\"%S%z\"", marker, index, marker);
}

static MsSpan fmt_unmask_spans(Fmt *f, MsSpan source, MsSpan formatted, MsSpan marker, const Span *spans,
                               size_t nspans) {
  MsStrBuild result = {0};
  size_t copied = 0;
  for (size_t i = 0; i < nspans; i++) {
    const MsSpan text = fmt_slice(source, spans[i].lo, spans[i].hi);
    const size_t line_break = ms_rfind(source.ptr, spans[i].lo, (const uint8_t *)"\n", 1);
    const size_t line_start = line_break == FMT_NONE ? 0 : line_break + 1;
    const size_t before = ms_indent_columns(fmt_slice(source, line_start, source.len));
    const MsSpan placeholder = fmt_placeholder(f, marker, i, spans[i].block);
    const size_t at = copied + ms_find(formatted.ptr + copied, formatted.len - copied, placeholder.ptr, placeholder.len);
    ms_strbuild_append(&result, fmt_slice(formatted, copied, at));
    const MsSpan so_far = ms_strbuild_span(&result);
    const size_t last_break = ms_rfind(so_far.ptr, so_far.len, (const uint8_t *)"\n", 1);
    const size_t result_line_start = last_break == FMT_NONE ? 0 : last_break + 1;
    const size_t after = ms_indent_columns(fmt_slice(so_far, result_line_start, so_far.len));
    ms_strbuild_append(&result, fmt_shift_lines(f, text, before, after));
    copied = at + placeholder.len;
  }
  ms_strbuild_append(&result, fmt_slice(formatted, copied, formatted.len));
  return fmt_take(f, &result);
}

/* ---- paragraph breaks ---- */

typedef struct Paragraphs {
  Fmt *fmt;
  const MsSpan *lines;
  size_t nlines;
  bool *breaks;
} Paragraphs;

static void para_before(Paragraphs *p, size_t line) {
  const size_t indent = fmt_indent_of(p->lines[line - 1]);
  while (line > 1) {
    const MsSpan previous = p->lines[line - 2];
    if (fmt_is_blank(previous)) {
      line--;
      continue;
    }
    if (!ms_span_starts_with_text(fmt_trim(previous), "//") || fmt_indent_of(previous) != indent) {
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
      return ms_span_starts_with_text(fmt_trim_start(candidate), "//") && fmt_indent_of(candidate) == indent;
    }
  }
  return false;
}

static bool para_is_binding(const Paragraphs *p, const MsStmt *s) {
  if (s->kind != MS_S_BIND) {
    return false;
  }
  const MsPattern *pattern = s->u.bind.pattern;
  return !(pattern->kind == MS_P_NAME && ms_span_is_text(ms_names_span(p->fmt->names, pattern->u.name), "_"));
}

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
  const MsExpr *value = fmt_statement_value(s);
  if (value != NULL) {
    while (value->kind == MS_E_UNARY) {
      value = value->u.bin.left;
    }
    if ((value->kind == MS_E_MATCH && !(value->u.match.arms.len > 0 && value->u.match.arms.ptr[0]->from_if)) ||
        fmt_block_lambda(value)) {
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
  if (s->kind == MS_S_IF) {
    return !para_guard_statement(s) && (s->u.branch.body.len > 1 || s->u.branch.else_body.len != 0 ||
                                        (s->u.branch.body.len == 1 && para_block(s->u.branch.body.ptr[0])));
  }
  if (s->kind == MS_S_WHILE || s->kind == MS_S_FOR) {
    const MsStmts b = s->kind == MS_S_WHILE ? s->u.loop.body : s->u.each.body;
    return b.len > 1 || (b.len == 1 && para_block(b.ptr[0]));
  }
  return false;
}

static void para_visit_block(void *ctx, MsStmts body) {
  Paragraphs *p = ctx;
  for (uint32_t i = 1; i < body.len; i++) {
    const MsStmt *previous = body.ptr[i - 1], *current = body.ptr[i];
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

MS_LIST_DEFINE(U32List, u32_list, uint32_t)

static int64_t u32_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const uint32_t x = *(const uint32_t *)(const void *)a, y = *(const uint32_t *)(const void *)b;
  return (x > y) - (x < y);
}

static void fmt_paragraph_breaks(Fmt *f, const MsModule *module, const MsSpan *lines, size_t nlines,
                                 bool *breaks) {
  Paragraphs p = {.fmt = f, .lines = lines, .nlines = nlines, .breaks = breaks};
  uint8_t *group_of = MS_ARENA_NEW_ARRAY(f->arena, uint8_t, nlines + 2);
  memset(group_of, GROUP_NONE, nlines + 2);
  U32List top_level = {0};
  for (uint32_t i = 0; i < module->ndecls; i++) {
    const MsDecl *d = module->decls[i];
    u32_list_push(&top_level, d->pos.line);
    group_of[d->pos.line] = d->kind == MS_D_CONST ? GROUP_CONSTANT : d->kind == MS_D_ALIAS ? GROUP_ALIAS : GROUP_NONE;
  }
  for (uint32_t i = 0; i < module->nimports; i++) {
    const uint32_t line = module->imports[i].pos.line;
    if (group_of[line] == GROUP_NONE) {
      u32_list_push(&top_level, line);
    }
    group_of[line] = GROUP_IMPORT;
  }
  if (top_level.len > 1) {
    ms_sort((uint8_t *)top_level.ptr, top_level.len, sizeof *top_level.ptr, u32_order, NULL);
  }
  for (size_t i = 1; i < top_level.len; i++) {
    const uint8_t a = group_of[top_level.ptr[i - 1]], b = group_of[top_level.ptr[i]];
    if (a == GROUP_NONE || a != b) {
      para_before(&p, top_level.ptr[i]);
    }
  }
  u32_list_free(&top_level);
  for (uint32_t i = 1; i < module->nimports; i++) {
    const MsImport *a = &module->imports[i - 1], *b = &module->imports[i];
    if (a->pos.offset == b->pos.offset && a->pos.line == b->pos.line && a->pos.column == b->pos.column &&
        (a->clause.offset != b->clause.offset || a->clause.line != b->clause.line || a->clause.column != b->clause.column) &&
        fmt_import_section(a->path) != fmt_import_section(b->path)) {
      para_before(&p, b->clause.line);
    }
  }
  const MsVisitor visitor = {.ctx = &p, .block = para_visit_block};
  for (uint32_t i = 0; i < module->ndecls; i++) {
    ms_walk_decl(&visitor, module->decls[i]);
  }
}

/* ---- the line pass & ms_format ---- */

typedef enum LineStep { LINE_FAILED, LINE_DONE, LINE_AGAIN } LineStep;

typedef struct LineTokens {
  MsToken *code;
  uint32_t *first, *count;
} LineTokens;

static MsSpan fmt_code_line(Fmt *f, MsSpan source, MsSpan line, const MsToken *parts, size_t nparts) {
  MsStrBuild formatted = {0};
  fmt_spaces(&formatted, parts[0].pos.column - 1);
  fmt_tokens_flat(source, parts, 0, nparts, &formatted);
  const MsToken *last = &parts[nparts - 1];
  const size_t tail = last->pos.column - 1 + (last->hi - last->lo);
  MsSpan rows;
  if (fmt_wrap_import(f, parts, nparts, ms_strbuild_span(&formatted), source, &rows)) {
    ms_strbuild_clear(&formatted);
    ms_strbuild_append(&formatted, rows);
  }
  if (tail < line.len) {
    const size_t comment = fmt_find_text(fmt_slice(line, tail, line.len), "//");
    if (comment != FMT_NONE) {
      ms_strbuild_append_text(&formatted, "  ");
      ms_strbuild_append(&formatted, fmt_trim_end_set(fmt_slice(line, tail + comment, line.len), " \t"));
    }
  }
  return fmt_take(f, &formatted);
}

static LineStep format_lines_step(Fmt *f, MsSpan source, MsSpan *out) {
  SpanList line_list = {0};
  size_t nlines = fmt_split_lines(source, &line_list);
  const MsSpan *lines = line_list.ptr;
  LineStep step = LINE_FAILED;
  SpanList aligned = {0}, output = {0};
  MsModule module;
  MsLexed lexed;
  MsSpan changed, current = source;
  if (!fmt_parse(f, current, &module)) {
    goto done;
  }
  if (fmt_compact(f, &module, current, &changed)) {
    MsModule compacted_module;
    if (fmt_parse(f, changed, &compacted_module)) {
      *out = changed;
      step = LINE_AGAIN;
      goto done;
    }
  }
  if (fmt_drop_default_error(f, &module, current, &changed)) {
    *out = changed;
    step = LINE_AGAIN;
    goto done;
  }
  bool *breaks = MS_ARENA_NEW_ARRAY(f->arena, bool, nlines + 2);
  memset(breaks, 0, (nlines + 2) * sizeof *breaks);
  fmt_paragraph_breaks(f, &module, lines, nlines, breaks);
  if (!fmt_lex(f, current, &lexed)) {
    goto done;
  }
  if (fmt_normalize_blocks(f, current, lexed.tokens, lexed.ntokens, &changed) ||
      fmt_group_names(f, current, lexed.tokens, lexed.ntokens, &changed) ||
      fmt_group_imports(f, current, lexed.tokens, lexed.ntokens, &changed)) {
    *out = changed;
    step = LINE_AGAIN;
    goto done;
  }
  if (fmt_align_suite_headers(f, lines, nlines, lexed.tokens, lexed.ntokens, &aligned)) {
    nlines = aligned.len;
    lines = aligned.ptr;
    MsStrBuild joined = {0};
    for (size_t i = 0; i < nlines; i++) {
      if (i > 0) {
        ms_strbuild_append_byte(&joined, '\n');
      }
      ms_strbuild_append(&joined, lines[i]);
    }
    current = fmt_take(f, &joined);
    if (!fmt_lex(f, current, &lexed)) {
      goto done;
    }
  }
  LineTokens idx = {.code = MS_ARENA_NEW_ARRAY(f->arena, MsToken, lexed.ntokens + 1),
                    .first = MS_ARENA_NEW_ARRAY(f->arena, uint32_t, nlines + 3),
                    .count = MS_ARENA_NEW_ARRAY(f->arena, uint32_t, nlines + 3)};
  memset(idx.count, 0, (nlines + 3) * sizeof *idx.count);
  size_t ncode = 0;
  for (size_t i = 0; i < lexed.ntokens; i++) {
    const MsToken *t = &lexed.tokens[i];
    if (FMT_HAS(t->kind, MS_TF_LAYOUT)) {
      continue;
    }
    if (idx.count[t->pos.line] == 0) {
      idx.first[t->pos.line] = (uint32_t)ncode;
    }
    idx.count[t->pos.line]++;
    idx.code[ncode++] = *t;
  }
  bool blank = true, realigned = false;
  for (size_t at = 0; at < nlines; at++) {
    const MsSpan line = lines[at];
    if (breaks[at + 1] && !blank) {
      span_list_push(&output, ms_span_of_text(""));
      blank = true;
    }
    const size_t nparts = idx.count[at + 1];
    if (nparts != 0) {
      span_list_push(&output, fmt_code_line(f, current, line, &idx.code[idx.first[at + 1]], nparts));
      blank = false;
    } else if (!fmt_is_blank(line)) {
      realigned = realigned || fmt_indent_of(line) % 4 != 0;
      const MsSpan stripped = fmt_trim_start_set(line, " ");
      MsStrBuild cm = {0};
      fmt_spaces(&cm, ((line.len - stripped.len) / 4) * 4);
      ms_strbuild_append(&cm, fmt_trim_end_set(stripped, " \t"));
      span_list_push(&output, fmt_take(f, &cm));
      blank = false;
    } else if (!blank && at > 0 && ms_span_starts_with_text(fmt_trim(lines[at - 1]), "//")) {
      span_list_push(&output, ms_span_of_text(""));
      blank = true;
    }
  }
  size_t nout = output.len;
  while (nout > 0 && output.ptr[nout - 1].len == 0) {
    nout--;
  }
  MsSpan result;
  if (nout == 0) {
    result = ms_span_of_text("");
  } else {
    SpanList wrapped = {0};
    fmt_wrap_comments(f, output.ptr, nout, &wrapped);
    MsStrBuild joined = {0};
    for (size_t i = 0; i < wrapped.len; i++) {
      ms_strbuild_append(&joined, wrapped.ptr[i]);
      ms_strbuild_append_byte(&joined, '\n');
    }
    span_list_free(&wrapped);
    if (!fmt_expression_layout(f, fmt_take(f, &joined), &result) || !fmt_parse(f, result, &module)) {
      goto done;
    }
  }
  *out = result;
  step = realigned && !ms_span_equal(result, source) ? LINE_AGAIN : LINE_DONE;
done:
  span_list_free(&aligned);
  span_list_free(&output);
  span_list_free(&line_list);
  return step;
}

FmtParsed *fmt_parsed_entry(Fmt *f, MsSpan source) {
  for (size_t i = 0; i < f->nparsed; i++) {
    if (ms_span_equal(f->parsed[i].text, source)) {
      return &f->parsed[i];
    }
  }
  if (f->nparsed == f->cap_parsed) {
    const size_t cap = f->cap_parsed == 0 ? 16 : f->cap_parsed * 2;
    f->parsed = ms_realloc(f->parsed, cap * sizeof *f->parsed);
    f->cap_parsed = cap;
  }
  FmtParsed *entry = &f->parsed[f->nparsed++];
  *entry = (FmtParsed){.text = ms_arena_copy(&f->memo, source)};
  return entry;
}

static bool fmt_once(Fmt *f, MsSpan source, MsSpan *out) {
  MsModule module;
  MsLexed lexed;
  if (!fmt_parse(f, source, &module)) {
    return false;
  }
  const MsSpan normalized = fmt_normalize(f, source);
  if (!fmt_lex(f, normalized, &lexed)) {
    return false;
  }
  LitList spans = {0};
  for (size_t i = 0; i < lexed.ntokens; i++) {
    const MsToken *t = &lexed.tokens[i];
    if (t->kind == MS_T_String && ms_span_has_byte(fmt_token_text(normalized, t), '\n')) {
      lit_list_push(&spans, ((Span){t->lo, t->hi, false}));
    }
  }
  for (size_t i = 0; i < lexed.nblocks; i++) {
    lit_list_push(&spans, ((Span){lexed.blocks[i].start, lexed.blocks[i].end, true}));
  }
  MsSpan cur = normalized, marker = {0}, lined = {0};
  if (spans.len > 0) {
    ms_sort((uint8_t *)spans.ptr, spans.len, sizeof *spans.ptr, span_order, NULL);
    marker = fmt_marker(f, normalized);
    MsStrBuild masked_buf = {0};
    size_t copied = 0;
    for (size_t i = 0; i < spans.len; i++) {
      ms_strbuild_append(&masked_buf, fmt_slice(normalized, copied, spans.ptr[i].lo));
      ms_strbuild_append(&masked_buf, fmt_placeholder(f, marker, i, spans.ptr[i].block));
      copied = spans.ptr[i].hi;
    }
    ms_strbuild_append(&masked_buf, fmt_slice(normalized, copied, normalized.len));
    cur = fmt_take(f, &masked_buf);
  }
  cur = fmt_expand_masked_tabs(f, cur);
  bool ok = true;
  for (;;) {
    const LineStep step = format_lines_step(f, cur, &lined);
    if (step != LINE_AGAIN) {
      ok = step == LINE_DONE;
      break;
    }
    cur = lined;
  }
  const size_t nspans = spans.len;
  if (ok) {
    const MsSpan tabified = fmt_tabify(f, lined);
    *out = nspans > 0 ? fmt_unmask_spans(f, normalized, tabified, marker, spans.ptr, nspans) : tabified;
  }
  lit_list_free(&spans);
  return ok && (nspans == 0 || fmt_parse(f, *out, &module));
}

bool ms_format(MsArena *result_arena, MsSpan source, MsStrBuild *out, MsDiag *diag) {
  MsArena arena = {0};
  MsNames names;
  ms_names_init(&names);
  Fmt f = {.arena = &arena, .names = &names};
  MsSpan text = source;
  bool ok = fmt_once(&f, text, &text);
  for (int round = 0; ok && round < 4; round++) {
    MsModule module;
    MsSpan compacted;
    if (!fmt_parse(&f, text, &module)) {
      ok = false;
      break;
    }
    if (!fmt_compact(&f, &module, text, &compacted)) {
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
  ms_free(f.parsed);
  ms_arena_free(&f.memo);
  ms_names_free(&names);
  ms_arena_free(&arena);
  return ok;
}
