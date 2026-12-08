/* syntax/lex_internal.h: the scanner state and the functions its files share. Private to the lexer. */
#ifndef MS_SYNTAX_LEX_INTERNAL_H
#define MS_SYNTAX_LEX_INTERNAL_H

#include <stdarg.h>

#include "base/chars.h"
#include "base/list.h"
#include "base/message.h"
#include "base/utf8.h"
#include "compiler/syntax/lex.h"

typedef struct LinePos {
  size_t at;
  MsPos pos;
} LinePos;

MS_LIST_DEFINE(TokenList, token_list, MsToken)
MS_LIST_DEFINE(ByteList, byte_list, uint8_t)
MS_LIST_DEFINE(SizeList, size_list, size_t)
MS_LIST_DEFINE(PosList, pos_list, MsPos)
MS_LIST_DEFINE(RangeList, range_list, MsByteRange)
MS_LIST_DEFINE(LineList, line_list, LinePos)

typedef struct Scanner {
  MsArena *arena;
  const uint8_t *src;
  size_t n;
  size_t offset;
  uint32_t line, column;
  TokenList tokens;
  ByteList delimiters;
  SizeList groups;
  PosList opened;
  PosList interpolations;
  const uint32_t *line_offsets;       /* NULL when the source had no CRLF */
  RangeList strings, interps, blocks; /* discovered boundaries */
  const MsBounds *cached;
  size_t boundary_origin;
  uint32_t base_offset, base_line; /* where a slice of a larger file starts */
  bool virtual_paren;
  bool tolerant;    /* skip a line that fails to lex, restoring the delimiters it found: only delimiter state matters */
  bool open_at_end; /* the input ended inside an unterminated delimiter or multi-line text */
  MsDiag *diag;
} Scanner;

/* ---- inline scanner predicates and accessors ---- */

static inline int lex_peek(const Scanner *s, size_t i) {
  return i < s->n ? s->src[i] : -1;
}

static inline bool lex_starts_with(const Scanner *s, size_t i, const char *lit) {
  return i <= s->n && ms_span_starts_with_text(ms_span_of(s->src + i, s->n - i), lit);
}

static inline bool lex_at_line_comment(const Scanner *s) {
  return s->src[s->offset] == '/' && lex_peek(s, s->offset + 1) == '/';
}

static inline bool lex_at_block_comment(const Scanner *s) {
  return s->src[s->offset] == '/' && lex_peek(s, s->offset + 1) == '*';
}

static inline int lex_last_kind(const Scanner *s) {
  return s->tokens.len == 0 ? -1 : s->tokens.ptr[s->tokens.len - 1].kind;
}

static inline uint8_t lex_open_char(uint8_t delimiter) {
  return delimiter == 'B' ? '{' : delimiter;
}

static inline uint8_t lex_closer_of(uint8_t open) {
  return open == '(' ? ')' : open == '[' ? ']' : '}';
}

/* ---- cross-file lexer entry points ---- */

uint8_t lex_advance(Scanner *s);
MsPos lex_pos(const Scanner *s);
MsDiag *lex_new_diag(Scanner *s, MsPos pos, MsSpan message);
bool lex_fail(Scanner *s, MsSpan message);
bool lex_fail_at(Scanner *s, MsPos pos, MsSpan message);
bool lex_fail_text(Scanner *s, const char *message);
bool lex_fail_at_text(Scanner *s, MsPos pos, const char *message);
bool lex_fail_previous_byte(Scanner *s, MsSpan message);
bool lex_fail_format_(Scanner *s, const char *format, ...);
#define lex_fail_format(s, ...) lex_fail_format_((s), MS_FMT_ARGS(__VA_ARGS__))
bool lex_fail_at_format_(Scanner *s, MsPos pos, const char *format, ...);
#define lex_fail_at_format(s, pos, ...) lex_fail_at_format_((s), (pos), MS_FMT_ARGS(__VA_ARGS__))

bool lex_bidi_control_at(const Scanner *s, size_t i);
MsSpan lex_quote_rune(Scanner *s, uint32_t scalar);
void lex_emit_layout(Scanner *s, MsTok kind);
MS_NODISCARD bool lex_skip_comment(Scanner *s);
MS_NODISCARD bool lex_skip_block_comment(Scanner *s);
bool lex_scan_line_tokens(Scanner *s);

bool lex_is_debug_escaped(uint32_t scalar);
MS_NODISCARD bool lex_scan_multiline(Scanner *s, bool raw, bool interpolating);
MS_NODISCARD bool lex_scan_raw_line(Scanner *s);
MS_NODISCARD bool lex_scan_string(Scanner *s, bool interpolating);

#endif
