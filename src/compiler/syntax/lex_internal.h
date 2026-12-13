/* syntax/lex_internal.h: syntax-internal lexer and bounds entry points. */
#ifndef MS_SYNTAX_LEX_INTERNAL_H
#define MS_SYNTAX_LEX_INTERNAL_H

#include "compiler/syntax/lex.h"

#define LEX_COPY(arena, items, count, T)                                                                     \
  ((T *)ms_lex_copy_out((arena), (items), (count), sizeof(T), _Alignof(T)))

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

#endif
