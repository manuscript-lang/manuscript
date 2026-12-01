/* Owns the arithmetic carried in 32 bits.
 *
 * A loop-carried `Int` that the program masks to 32 bits on every pass (`bit_and(x, 0xFFFF_FFFF)`) is a 32-bit
 * wrapping value that happens to sit in an `i64`. LLVM does not shrink such a recurrence itself, and a masked
 * `i64` recurrence is not a reduction, so the loop stays scalar. Two things are written in 32 bits instead:
 *
 *  - a block parameter that only receives values below 2^32 and some of them masks: an `i32` phi, widened where
 *    it is read (`narrow`);
 *  - an `iadd`, `isub`, `imul`, `and`, `or` or `xor` whose every use is another such operation or an `and` with
 *    a constant below 2^32 (`low`): the low 32 bits of the result depend only on the low 32 bits of the operands,
 *    so it is computed on `i32`, and the `and` is the one widening.
 *
 * The loop is then the plain `i32` reduction the vectorizer knows, in `i32` lanes. */
#include "compiler/emit/emit_func.h"
#include "compiler/mir/mir_analysis.h"

#include <stdio.h>

/* A mask that wraps a value at 16 to 32 bits: `2^k - 1` for `k` from 16 to 32. A narrower mask picks a field out of a
 * word, which is not a wrapped sum. */
static bool is_mask32(const EmitCx *cx, MirValue value) {
  if (!cx->is_iconst[value]) {
    return false;
  }
  const int64_t mask = cx->iconst[value];
  return mask >= 0xFFFF && mask <= UINT32_MAX && (mask & (mask + 1)) == 0;
}

/* Whether `value` is below 2^32 by how it is made: a constant, or an `and` with one. */
static bool fits_32(const EmitCx *cx, const MirInst *def, bool *masked) {
  if (def == NULL) {
    return false;
  }
  if (def->op == MOP_IConst) {
    return def->imm.i >= 0 && def->imm.i <= UINT32_MAX;
  }
  if (def->op != MOP_And) {
    return false;
  }
  for (uint32_t side = 0; side < 2; side++) {
    const MirValue mask = def->args[side];
    if (cx->is_iconst[mask] && cx->iconst[mask] >= 0 && cx->iconst[mask] <= UINT32_MAX) {
      *masked = *masked || is_mask32(cx, mask);
      return true;
    }
  }
  return false;
}

static const char *low_operation(uint8_t op) {
  switch ((MirOp)op) {
  case MOP_IAdd: return "add";
  case MOP_ISub: return "sub";
  case MOP_IMul: return "mul";
  case MOP_And: return "and";
  case MOP_Or: return "or";
  case MOP_Xor: return "xor";
  default: return NULL;
  }
}

/* Whether `inst` may read operand `value` through its low 32 bits only. */
static bool reads_low(const EmitCx *cx, const MirInst *inst) {
  if (low_operation(inst->op) == NULL || inst->nargs != 2) {
    return false;
  }
  return cx->low[inst->res] || (inst->op == MOP_And && (is_mask32(cx, inst->args[0]) || is_mask32(cx, inst->args[1])));
}

typedef struct LowScan {
  bool *low;
  bool changed;
} LowScan;

static void forbid_low(void *context, MirValue value) {
  LowScan *scan = context;
  scan->changed = scan->changed || scan->low[value];
  scan->low[value] = false;
}

/* Which results are computed on 32 bits: every operation of the kinds above, then each one dropped that has a use
 * reading more than its low 32 bits (a terminator, another kind of instruction), until none changes. */
static void plan_low(EmitCx *cx, MsArena *arena) {
  const MirFunc *func = cx->func;
  LowScan scan = {MS_ARENA_NEW_ARRAY(arena, bool, (size_t)func->values.len + 1), true};
  __builtin_memset(scan.low, 0, sizeof *scan.low * ((size_t)func->values.len + 1));
  bool any = false;
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t at = 0; at < data->insts.len; at++) {
      const MirInst *inst = &data->insts.ptr[at];
      if (inst->res != MIR_NONE && low_operation(inst->op) != NULL && inst->nargs == 2 && func->values.ptr[inst->res] == MIR_INT) {
        scan.low[inst->res] = true;
        any = true;
      }
    }
  }
  cx->low = any ? scan.low : NULL;
  while (any && scan.changed) {
    scan.changed = false;
    for (uint32_t block = 0; block < func->blocks.len; block++) {
      const MirBlockData *data = &func->blocks.ptr[block];
      for (uint32_t at = 0; at < data->insts.len; at++) {
        const MirInst *inst = &data->insts.ptr[at];
        if (inst->res != MIR_NONE && low_operation(inst->op) != NULL && inst->nargs == 2 && reads_low(cx, inst)) {
          continue;
        }
        for (uint32_t arg = 0; arg < inst->nargs; arg++) {
          forbid_low(&scan, inst->args[arg]);
        }
      }
      mir_term_each_value(&data->term, forbid_low, &scan);
    }
  }
}

void emit_plan_narrow(EmitCx *cx, MsArena *arena) {
  plan_low(cx, arena);
  const MirFunc *func = cx->func;
  const size_t count = (size_t)func->values.len + 1;
  const MirInst **def = MS_ARENA_NEW_ARRAY(arena, const MirInst *, count);
  bool *narrow = MS_ARENA_NEW_ARRAY(arena, bool, count);
  bool *wrapped = MS_ARENA_NEW_ARRAY(arena, bool, count); /* some value it receives is masked, or comes from one that is */
  __builtin_memset(def, 0, sizeof *def * count);
  __builtin_memset(narrow, 0, sizeof *narrow * count);
  __builtin_memset(wrapped, 0, sizeof *wrapped * count);
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t at = 0; at < data->insts.len; at++) {
      if (data->insts.ptr[at].res != MIR_NONE) {
        def[data->insts.ptr[at].res] = &data->insts.ptr[at];
      }
    }
    for (uint32_t index = 0; block != 0 && index < data->params.len; index++) {
      const MirValue param = data->params.ptr[index].value;
      MsSpan leaves = emit_value_leaves(cx, param);
      narrow[param] = func->values.ptr[param] == MIR_INT && leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_I64 &&
                      !emit_wide_held(cx, param) && cx->into_start[block + 1] > cx->into_start[block];
    }
  }
  /* Start from every integer parameter and drop those that receive a value that may not fit, until none changes. */
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t block = 1; block < func->blocks.len; block++) {
      const MirBlockData *data = &func->blocks.ptr[block];
      for (uint32_t index = 0; index < data->params.len; index++) {
        const MirValue param = data->params.ptr[index].value;
        for (uint32_t at = cx->into_start[block]; narrow[param] && at < cx->into_start[block + 1]; at++) {
          const MirTarget *target = mir_term_target_const(&func->blocks.ptr[cx->into_from[at]].term, cx->into_edge[at]);
          const MirValue arg = target->args[index];
          bool masked = false;
          if (!narrow[arg] && !fits_32(cx, def[arg], &masked)) {
            narrow[param] = false;
            changed = true;
          }
          if (!wrapped[param] && (masked || (narrow[arg] && wrapped[arg]))) {
            wrapped[param] = true;
            changed = true;
          }
        }
      }
    }
  }
  for (uint32_t value = 0; value < count; value++) {
    narrow[value] = narrow[value] && wrapped[value];
  }
  cx->narrow = narrow;
}

/* `%nt<block>_<edge>_<index> = trunc ...` for each narrowed parameter of the blocks `term` leads to. */
void emit_narrow_edges(EmitCx *cx, const MirTerm *term, uint32_t from) {
  if (cx->narrow == NULL) {
    return;
  }
  for (uint32_t edge = 0; edge < mir_term_ntargets(term); edge++) {
    const MirTarget *target = mir_term_target_const(term, edge);
    const MirBlockData *to = &cx->func->blocks.ptr[target->block];
    for (uint32_t index = 0; index < to->params.len; index++) {
      if (cx->narrow[to->params.ptr[index].value]) {
        ms_strbuild_printf(cx->out, "  %%nt%u_%u_%u = trunc i64 %%v%u to i32\n", from, edge, index, target->args[index]);
      }
    }
  }
}

/* The `i32` name of operand `arg` of `inst`: a literal, the 32-bit result it is, or a `trunc` written first. */
static void operand32(EmitCx *cx, const MirInst *inst, uint32_t arg, char *name, size_t size) {
  const MirValue value = inst->args[arg];
  if (cx->is_iconst[value]) {
    snprintf(name, size, "%d", (int)(uint32_t)cx->iconst[value]);
  } else if (cx->low != NULL && cx->low[value]) {
    snprintf(name, size, "%%v%u.n", value);
  } else {
    snprintf(name, size, "%%tl%u_%u", inst->res, arg);
    ms_strbuild_printf(cx->out, "  %s = trunc i64 %%v%u to i32\n", name, value);
  }
}

bool emit_narrow_inst(EmitCx *cx, const MirInst *inst) {
  if (cx->low == NULL || inst->res == MIR_NONE || low_operation(inst->op) == NULL || inst->nargs != 2 ||
      !reads_low(cx, inst) || (!cx->low[inst->res] && !cx->low[inst->args[0]] && !cx->low[inst->args[1]])) {
    return false;
  }
  char a[32], b[32];
  operand32(cx, inst, 0, a, sizeof a);
  operand32(cx, inst, 1, b, sizeof b);
  const char *operation = low_operation(inst->op);
  if (cx->low[inst->res]) {
    ms_strbuild_printf(cx->out, "  %%v%u.n = %s i32 %s, %s\n", inst->res, operation, a, b);
  } else { /* the `and` that widens */
    ms_strbuild_printf(cx->out, "  %%v%u.a = and i32 %s, %s\n  %%v%u = zext i32 %%v%u.a to i64\n", inst->res, a, b, inst->res, inst->res);
  }
  return true;
}
