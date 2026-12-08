/* syntax/format_internal.h: shared formatter state, span/token helpers, edit splicer, and pass entry points. */
#ifndef MS_SYNTAX_FORMAT_INTERNAL_H
#define MS_SYNTAX_FORMAT_INTERNAL_H

#include <string.h>

#include "base/chars.h"
#include "base/list.h"
#include "base/message.h"
#include "base/search.h"
#include "base/strbuild.h"
#include "base/utf8.h"
#include "compiler/syntax/ast.h"
#include "compiler/syntax/lex.h"
#include "compiler/syntax/parse.h"

enum { FMT_WIDTH = 88 };
#define FMT_NONE SIZE_MAX
#define FMT_HAS(kind, flag) ((ms_tok_meta[(MsTok)(kind)].flags & (flag)) != 0)
#define fmt_has_text(hay, needle)                                                                                    \
  (ms_find((hay).ptr, (hay).len, (const uint8_t *)(needle), __builtin_strlen(needle)) != FMT_NONE)
#define fmt_find_text(hay, needle)                                                                                   \
  ms_find((hay).ptr, (hay).len, (const uint8_t *)(needle), __builtin_strlen(needle))

typedef struct FmtParsed {
  MsSpan text;
  MsModule module;
  MsLexed lexed;
  bool has_module, has_lexed;
} FmtParsed;

typedef struct Fmt {
  MsArena *arena;
  MsNames *names;
  MsDiag diag;
  MsArena memo;
  FmtParsed *parsed;
  size_t nparsed, cap_parsed;
} Fmt;

MS_LIST_DEFINE(SpanList, span_list, MsSpan)
MS_LIST_DEFINE(TokenList, token_list, MsToken)
MS_LIST_DEFINE(IndexList, index_list, size_t)

typedef struct FmtEdit {
  size_t from, to, order;
  bool close;
  MsSpan text;
} FmtEdit;
MS_LIST_DEFINE(EditList, edit_list, FmtEdit)

FmtParsed *fmt_parsed_entry(Fmt *f, MsSpan source);

static inline MsSpan fmt_slice(MsSpan s, size_t from, size_t to) {
  return from >= to ? (MsSpan){0} : ms_span_of(s.ptr + from, to - from);
}

static inline MsSpan fmt_token_text(MsSpan source, const MsToken *t) {
  return fmt_slice(source, t->lo, t->hi);
}

static inline size_t fmt_chars(MsSpan s) {
  size_t count = 0;
  for (size_t i = 0; i < s.len; i++) {
    count += !ms_utf8_is_continuation(s.ptr[i]);
  }
  return count;
}

static inline size_t fmt_scalar_at(MsSpan s, size_t at, uint32_t *scalar) {
  const MsRune rune = ms_utf8_decode(s.ptr + at, s.len - at);
  *scalar = rune.rune;
  return rune.width;
}

static inline MsSpan fmt_trim_start_set(MsSpan s, const char *set) {
  const MsSpan members = ms_span_of_text(set);
  size_t from = 0;
  while (from < s.len && s.ptr[from] != 0 && ms_span_has_byte(members, s.ptr[from])) {
    from++;
  }
  return fmt_slice(s, from, s.len);
}

static inline MsSpan fmt_trim_end_set(MsSpan s, const char *set) {
  const MsSpan members = ms_span_of_text(set);
  size_t to = s.len;
  while (to > 0 && s.ptr[to - 1] != 0 && ms_span_has_byte(members, s.ptr[to - 1])) {
    to--;
  }
  return fmt_slice(s, 0, to);
}

static inline MsSpan fmt_trim_start(MsSpan s) {
  size_t from = 0;
  while (from < s.len) {
    uint32_t scalar = 0;
    const size_t w = fmt_scalar_at(s, from, &scalar);
    if (!ms_utf8_is_space(scalar)) {
      break;
    }
    from += w;
  }
  return fmt_slice(s, from, s.len);
}

static inline MsSpan fmt_trim_end(MsSpan s) {
  size_t to = s.len;
  while (to > 0) {
    size_t from = to - 1;
    while (from > 0 && ms_utf8_is_continuation(s.ptr[from])) {
      from--;
    }
    if (!ms_utf8_is_space(ms_utf8_decode(s.ptr + from, to - from).rune)) {
      break;
    }
    to = from;
  }
  return fmt_slice(s, 0, to);
}

static inline MsSpan fmt_trim(MsSpan s) {
  return fmt_trim_end(fmt_trim_start(s));
}

static inline bool fmt_is_blank(MsSpan s) {
  return fmt_trim(s).len == 0;
}

static inline size_t fmt_indent_of(MsSpan line) {
  return line.len - fmt_trim_start_set(line, " ").len;
}

static inline MsSpan fmt_take(Fmt *f, MsStrBuild *builder) {
  return ms_message_take_builder(f->arena, builder);
}

static inline void fmt_spaces(MsStrBuild *builder, size_t count) {
  for (size_t i = 0; i < count; i++) {
    ms_strbuild_append_byte(builder, ' ');
  }
}

static inline MsSpan fmt_tail(const MsStrBuild *builder, size_t from) {
  const MsSpan all = ms_strbuild_span(builder);
  return from == 0 ? all : fmt_slice(all, from, all.len);
}

static inline bool fmt_failed(Fmt *f) {
  f->diag.message = ms_arena_copy(f->arena, f->diag.message);
  f->diag.replacement = ms_arena_copy(f->arena, f->diag.replacement);
  return false;
}

static inline bool fmt_parse(Fmt *f, MsSpan source, MsModule *module) {
  FmtParsed *entry = fmt_parsed_entry(f, source);
  if (!entry->has_module) {
    if (!ms_parse(&f->memo, f->names, entry->text, &entry->module, &f->diag)) {
      return fmt_failed(f);
    }
    entry->has_module = true;
  }
  *module = entry->module;
  return true;
}

static inline bool fmt_lex(Fmt *f, MsSpan source, MsLexed *lexed) {
  FmtParsed *entry = fmt_parsed_entry(f, source);
  if (!entry->has_lexed) {
    if (!ms_lex(&f->memo, entry->text, &entry->lexed, &f->diag)) {
      return fmt_failed(f);
    }
    entry->has_lexed = true;
  }
  *lexed = entry->lexed;
  return true;
}

/* ---- shared formatter helpers & passes ---- */

bool fmt_block_lambda(const MsExpr *e);
const MsExpr *fmt_statement_value(const MsStmt *s);
bool fmt_suite_expression(const MsExpr *e);
bool fmt_is_destructure_head(const MsStmt *s);

MsSpan fmt_apply_edits(Fmt *f, MsSpan source, const FmtEdit *edits, size_t count);
bool fmt_apply_edit_list(Fmt *f, MsSpan source, EditList *edits, bool merge_inserts, MsSpan *out);
bool fmt_match_pairs(const MsToken *tokens, size_t ntokens, bool include_blocks, size_t *pairs);
bool fmt_token_space(const MsToken *tokens, size_t at);
void fmt_tokens_flat(MsSpan source, const MsToken *tokens, size_t from, size_t to, MsStrBuild *out);
size_t fmt_split_lines(MsSpan text, SpanList *lines);
bool fmt_apply_line_shifts(Fmt *f, const MsSpan *lines, size_t nlines, const int64_t *shift, bool preserve_blank,
                           SpanList *out);

bool fmt_compact(Fmt *f, const MsModule *module, MsSpan source, MsSpan *out);
bool fmt_normalize_blocks(Fmt *f, MsSpan text, const MsToken *tokens, size_t ntokens, MsSpan *out);
bool fmt_group_names(Fmt *f, MsSpan text, const MsToken *tokens, size_t ntokens, MsSpan *out);
int fmt_import_section(MsSpan path);
bool fmt_group_imports(Fmt *f, MsSpan source, const MsToken *tokens, size_t ntokens, MsSpan *out);
bool fmt_wrap_import(Fmt *f, const MsToken *parts, size_t nparts, MsSpan flat, MsSpan source, MsSpan *out);
void fmt_wrap_comments(Fmt *f, const MsSpan *lines, size_t count, SpanList *out);
bool fmt_align_suite_headers(Fmt *f, const MsSpan *lines, size_t nlines, const MsToken *tokens,
                             size_t ntokens, SpanList *out);
bool fmt_group_statement_expressions(Fmt *f, MsSpan source, bool strip, MsSpan *out);
bool fmt_expression_layout(Fmt *f, MsSpan source, MsSpan *out);

#endif
