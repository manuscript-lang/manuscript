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

/* Purity for a caller that keys a unit on it: the hint of a function reads the bodies of its callees, so the text of a
 * unit depends on functions it does not hold. One holder serves every unit of a program. */
typedef struct EmitPurity EmitPurity;

/* `module` must outlive the holder; `wide_leaves` and `wide_hide` are the options the units are written with. */
EmitPurity *emit_purity_new(const MirModule *module, uint32_t wide_leaves, bool wide_hide);
bool emit_purity_of(EmitPurity *purity, uint32_t func);
void emit_purity_free(EmitPurity *purity);

#endif
