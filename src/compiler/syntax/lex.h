/* syntax/lex.h: the lexer with layout. Scans UTF-8 source and emits Newline/Indent/Dedent tokens. */
#ifndef MS_SYNTAX_LEX_H
#define MS_SYNTAX_LEX_H

#include "base/strbuild.h"
#include "compiler/syntax/pos.h"
#include "compiler/syntax/token.h"

typedef struct MsByteRange {
  size_t start, end;
} MsByteRange;

typedef struct MsBounds {
  const MsByteRange *strings, *interps;
  size_t nstrings, ninterps;
  const uint32_t *line_offsets;
  uint32_t base_line;
} MsBounds;

typedef struct MsLexed {
  MsSpan source;
  MsToken *tokens;
  size_t ntokens;
  const MsByteRange *blocks;
  size_t nblocks;
  MsBounds bounds;
} MsLexed;

bool ms_lex(MsArena *arena, MsSpan source, MsLexed *out, MsDiag *diag);
bool ms_lex_source_ok(MsSpan source, uint32_t base_offset, uint32_t base_line, MsDiag *diag);

typedef enum MsSkimKind { MS_SKIM_COMMENT, MS_SKIM_TEXT } MsSkimKind;
typedef struct MsSkimSpan {
  MsSkimKind kind;
  size_t start, end;
} MsSkimSpan;

size_t ms_lex_skim(MsArena *arena, MsSpan source, MsSkimSpan **out);

#endif
