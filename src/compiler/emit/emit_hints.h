/* compiler/emit/emit_hints.h: facts about whole functions that only speed up LLVM. */
#ifndef MS_COMPILER_EMIT_EMIT_HINTS_H
#define MS_COMPILER_EMIT_EMIT_HINTS_H

#include "compiler/emit/emit_cx.h"

typedef struct EmitHints {
  MsArena arena;
  uint8_t *purity; /* per function: 0 unvisited, 1 on the path (recursion: not pure), 2 pure, 3 not */
} EmitHints;

void emit_hints_init(EmitHints *hints, const MirModule *module);
void emit_hints_free(EmitHints *hints);

/* Whether function `index` is a scalar function whose result depends on its arguments alone: no memory, no
 * fault, no loop, and only such callees, so it always returns. LLVM cannot see that across a unit boundary,
 * and a call of it may then be merged or dropped. */
bool emit_hint_pure(EmitCx *cx, EmitHints *hints, uint32_t index);

#endif
