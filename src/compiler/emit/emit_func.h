/* compiler/emit/emit_func.h: how one function is written as LLVM IR: blocks, edges and phis. */
#ifndef MS_COMPILER_EMIT_EMIT_FUNC_H
#define MS_COMPILER_EMIT_EMIT_FUNC_H

#include "compiler/emit/emit_cx.h"

/* Writes the terminator of block `from`; false with `cx->why` set when it cannot. */
bool emit_terminator(EmitCx *cx, const MirTerm *term, uint32_t from);
/* The small blocks that carry the repeated edges of `term`. */
void emit_edge_blocks(EmitCx *cx, const MirTerm *term, uint32_t from);
/* The phis of block `block`; `last` is the final piece number of every block. */
void emit_phis(EmitCx *cx, uint32_t block, const uint32_t *last);

/* Plans what the current function carries in 32 bits (`cx->narrow`, `cx->low`; emit_narrow.c). Needs the edge
 * tables and the constants. */
void emit_plan_narrow(EmitCx *cx, MsArena *arena);
/* The `trunc` of what each edge of `term` hands a narrowed parameter. */
void emit_narrow_edges(EmitCx *cx, const MirTerm *term, uint32_t from);


/* Fills the edges-into-each-block tables of `cx` for the current function, in `arena`. */
void emit_index_edges(EmitCx *cx, MsArena *arena);

/* Replaces every use of a value that only copies another register by the register, and drops the copy. */
void emit_forward_copies(MsStrBuild *body);

/* Drops the lines that define a register by a pure operation when nothing names the register. */
void emit_drop_dead_definitions(MsStrBuild *body);

/* Writes function `index` of the module; false with `cx->why` set when it cannot. */
bool emit_function(EmitCx *cx, uint32_t index);

/* Writes an external `declare` for function `index` (used by per-file CGUs for cross-CGU calls). */
void emit_function_decl(EmitCx *cx, uint32_t index);

#endif
