/* syntax/lex_internal.h: scanner state and syntax-internal lexer/bounds entry points. */
#ifndef MS_SYNTAX_LEX_INTERNAL_H
#define MS_SYNTAX_LEX_INTERNAL_H

#include "base/chars.h"
#include "base/list.h"
#include "base/message.h"
#include "base/utf8.h"
#include "compiler/syntax/lex.h"

typedef struct LinePos {
  size_t at;
  MsPos pos;
} LinePos;

MS_LIST_DEFINE(LexTokenList, lex_token_list, MsToken)
MS_LIST_DEFINE(LexByteList, lex_byte_list, uint8_t)
MS_LIST_DEFINE(LexSizeList, lex_size_list, size_t)
MS_LIST_DEFINE(LexPosList, lex_pos_list, MsPos)
MS_LIST_DEFINE(LexRangeList, lex_range_list, MsByteRange)
MS_LIST_DEFINE(LexLineList, lex_line_list, LinePos)

typedef struct Scanner {
  MsArena *arena;
  const uint8_t *src;
  size_t n, offset;
  uint32_t line, column;
  LexTokenList tokens;
  LexByteList delimiters;
  LexSizeList groups;
  LexPosList opened, interpolations;
  const uint32_t *line_offsets;
  LexRangeList strings, interps, blocks;
  const MsBounds *cached;
  size_t boundary_origin;
  uint32_t base_offset, base_line;
  bool virtual_paren, tolerant, open_at_end;
  MsDiag *diag;
} Scanner;

static inline int lex_peek(const Scanner *s, size_t i) { return i < s->n ? s->src[i] : -1; }
static inline bool lex_starts_with(const Scanner *s, size_t i, const char *lit) {
  return i <= s->n && ms_span_starts_with_text(ms_span_of(s->src + i, s->n - i), lit);
}
static inline bool lex_at_line_comment(const Scanner *s) {
  return s->src[s->offset] == '/' && lex_peek(s, s->offset + 1) == '/';
}
static inline bool lex_at_block_comment(const Scanner *s) {
  return s->src[s->offset] == '/' && lex_peek(s, s->offset + 1) == '*';
}
static inline uint8_t lex_open_char(uint8_t d) { return d == 'B' ? '{' : d; }
static inline uint8_t lex_closer_of(uint8_t open) { return open == '(' ? ')' : open == '[' ? ']' : '}'; }

#define LEX_COPY(arena, items, count, T)                                                                     \
  ((T *)ms_lex_copy_out((arena), (items), (count), sizeof(T), _Alignof(T)))

/* ---- syntax-internal entry points ---- */

bool ms_lex_at(MsArena *arena, MsSpan source, uint32_t base_offset, uint32_t base_line, MsLexed *out,
               MsDiag *diag);
bool *ms_lex_continuations(MsArena *arena, MsSpan source, const bool *roots, size_t nroots, size_t *nlines);
bool ms_lex_ends_open(MsArena *arena, MsSpan source);
bool ms_lex_interpolation(MsArena *arena, MsSpan source, size_t origin, const MsBounds *bounds, MsToken **tokens,
                          size_t *count, MsDiag *diag);
size_t ms_bounds_interp_end(const MsBounds *bounds, size_t start);
MsPos ms_bounds_restore_offset(const MsBounds *bounds, MsPos from, MsPos to);
size_t ms_lex_count_newlines(MsSpan source);
void *ms_lex_copy_out(MsArena *arena, const void *items, size_t count, size_t size, size_t alignment);

/* ---- scanner functions shared between lex.c and lex_scan.c ---- */

uint8_t lex_advance(Scanner *s);
static inline void lex_advance_n(Scanner *s, size_t count) {
  while (count-- > 0) {
    lex_advance(s);
  }
}
MsPos lex_pos(const Scanner *s);
bool lex_fail(Scanner *s, MsSpan message);
MsDiag *lex_new_diag(Scanner *s, MsPos pos, MsSpan message);
void lex_emit_layout(Scanner *s, MsTok kind);
MS_NODISCARD bool lex_skip_comment(Scanner *s);
MS_NODISCARD bool lex_skip_block_comment(Scanner *s);
bool lex_scan_line_tokens(Scanner *s);
MS_NODISCARD bool lex_scan_string(Scanner *s, bool interpolating);

#endif
