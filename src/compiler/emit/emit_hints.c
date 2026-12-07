/* Owns the purity hint (see emit_hints.h). */
#include "compiler/emit/emit_hints.h"

#include "base/alloc.h"
#include "compiler/mir/mir_analysis.h"

void emit_hints_init(EmitHints *hints, const MirModule *module) {
  size_t count = module->funcs.len;
  hints->arena = ms_arena_new();
  hints->purity = MS_ARENA_NEW_ARRAY(&hints->arena, uint8_t, count);
}

void emit_hints_free(EmitHints *hints) {
  ms_arena_free(&hints->arena);
}

/* Whether every block reachable from `block` leads on without a cycle. `color`: 0 new, 1 on the path, 2 done. */
static bool acyclic_from(const MirFunc *func, uint8_t *color, MirBlock block) {
  if (color[block] != 0) {
    return color[block] == 2;
  }
  color[block] = 1;
  const MirTerm *term = &func->blocks.ptr[block].term;
  for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
    if (!acyclic_from(func, color, mir_term_target_const(term, k)->block)) {
      return false;
    }
  }
  color[block] = 2;
  return true;
}

static bool pure_block(EmitCx *cx, EmitHints *hints, const MirBlockData *block) {
  if (block->term.kind != MT_BR && block->term.kind != MT_CONDBR && block->term.kind != MT_SWITCH &&
      block->term.kind != MT_RET) {
    return false;
  }
  for (uint32_t index = 0; index < block->insts.len; index++) {
    const MirInst *inst = &block->insts.ptr[index];
    bool pure = inst->op == MOP_Call ? emit_hint_pure(cx, hints, inst->imm.a)
                                     : mir_op_info[inst->op].effects == 0 && !mir_op_is_call((MirOp)inst->op);
    if (!pure) {
      return false;
    }
  }
  return true;
}

bool emit_hint_pure(EmitCx *cx, EmitHints *hints, uint32_t index) {
  if (hints->purity[index] != 0) {
    return hints->purity[index] == 2;
  }
  hints->purity[index] = 1;
  const MirFunc *func = &cx->module->funcs.ptr[index];
  bool pure = emit_leaves(cx, func->ret).len <= 1;
  for (uint32_t param = 0; pure && param < func->nparams; param++) {
    pure = !emit_is_indirect(cx, func->params[param].ty);
  }
  for (uint32_t block = 0; pure && block < func->blocks.len; block++) {
    pure = pure_block(cx, hints, &func->blocks.ptr[block]);
  }
  if (pure) {
    uint8_t *color = MS_ARENA_NEW_ARRAY(&hints->arena, uint8_t, func->blocks.len ? func->blocks.len : 1);
    pure = acyclic_from(func, color, 0);
  }
  hints->purity[index] = pure ? 2 : 3;
  return pure;
}

struct EmitPurity {
  MirLayouts layouts;
  EmitCx cx;
  EmitHints hints;
};

EmitPurity *emit_purity_new(const MirModule *module, uint32_t wide_leaves, bool wide_hide) {
  EmitPurity *purity = ms_alloc_zeroed(sizeof *purity);
  mir_layouts_init(&purity->layouts, module);
  purity->cx.module = module;
  purity->cx.layouts = &purity->layouts;
  purity->cx.wide_leaves = wide_leaves;
  purity->cx.wide_hide = wide_hide;
  emit_hints_init(&purity->hints, module);
  return purity;
}

bool emit_purity_of(EmitPurity *purity, uint32_t func) {
  return emit_hint_pure(&purity->cx, &purity->hints, func);
}

void emit_purity_free(EmitPurity *purity) {
  emit_hints_free(&purity->hints);
  mir_layouts_free(&purity->layouts);
  ms_free(purity);
}
