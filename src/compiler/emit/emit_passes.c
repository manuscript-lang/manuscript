#include "compiler/emit/emit_cx.h"

#include "base/alloc.h"
#include "base/hash.h"
#include "compiler/mir/mir_analysis.h"
#include <stdio.h>

/* ---- 32-bit wrapped recurrences ---- */

static bool is_mask32(const EmitCx *cx, MirValue value) {
  if (!cx->is_iconst[value]) return false;
  const int64_t mask = cx->iconst[value];
  return mask >= 0xFFFF && mask <= UINT32_MAX && (mask & (mask + 1)) == 0;
}

static bool fits_32(const EmitCx *cx, const MirInst *def, bool *masked) {
  if (def == NULL) return false;
  if (mir_const_int(def)) return def->imm.i >= 0 && def->imm.i <= UINT32_MAX;
  if (mir_key(def) != MOP_And) return false;
  for (uint32_t side = 0; side < 2; side++) {
    const MirValue mask = def->args[side];
    if (cx->is_iconst[mask] && cx->iconst[mask] >= 0 && cx->iconst[mask] <= UINT32_MAX) {
      *masked = *masked || is_mask32(cx, mask);
      return true;
    }
  }
  return false;
}

const char *emit_ibin_mnemonic(const MirInst *inst) {
  static const char *const MNEMONICS[MIB_COUNT] = {"add", "sub", "mul", "and", "or", "xor", NULL, "sdiv", "srem"}; /* by MirIBin */
  return inst->op == MOP_IBin ? MNEMONICS[inst->imm.a] : NULL;
}

/* The operations whose low 32 bits depend only on the operands' low 32 bits. */
static const char *low_operation(const MirInst *inst) {
  return inst->op == MOP_IBin && inst->imm.a <= MIB_XOR ? emit_ibin_mnemonic(inst) : NULL;
}

static bool reads_low(const EmitCx *cx, const MirInst *inst) {
  if (low_operation(inst) == NULL || inst->nargs != 2) return false;
  return cx->low[inst->res] || (mir_key(inst) == MOP_And && (is_mask32(cx, inst->args[0]) || is_mask32(cx, inst->args[1])));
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

static void plan_low(EmitCx *cx, MsArena *arena) {
  const MirFunc *func = cx->func;
  LowScan scan = {MS_ARENA_NEW_ARRAY(arena, bool, (size_t)func->values.len + 1), true};
  bool any = false;
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t at = 0; at < data->insts.len; at++) {
      const MirInst *inst = &data->insts.ptr[at];
      if (inst->res != MIR_NONE && low_operation(inst) != NULL && inst->nargs == 2 &&
          func->values.ptr[inst->res] == MIR_INT) {
        scan.low[inst->res] = any = true;
      }
    }
  }
  cx->low = any ? scan.low : NULL;
  while (any && scan.changed) {
    scan.changed = false;
    for (uint32_t b = 0; b < func->blocks.len; b++) {
      const MirBlockData *data = &func->blocks.ptr[b];
      for (uint32_t at = 0; at < data->insts.len; at++) {
        const MirInst *inst = &data->insts.ptr[at];
        if (inst->res != MIR_NONE && low_operation(inst) != NULL && inst->nargs == 2 && reads_low(cx, inst)) {
          continue;
        }
        for (uint32_t arg = 0; arg < inst->nargs; arg++) forbid_low(&scan, inst->args[arg]);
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
  bool *wrapped = MS_ARENA_NEW_ARRAY(arena, bool, count);
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t at = 0; at < data->insts.len; at++) {
      if (data->insts.ptr[at].res != MIR_NONE) def[data->insts.ptr[at].res] = &data->insts.ptr[at];
    }
    for (uint32_t index = 0; b != 0 && index < data->params.len; index++) {
      const MirValue param = data->params.ptr[index].value;
      MsSpan leaves = emit_value_leaves(cx, param);
      narrow[param] = func->values.ptr[param] == MIR_INT && leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_I64 &&
                      !emit_wide_held(cx, param) && cx->into_start[b + 1] > cx->into_start[b];
    }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t b = 1; b < func->blocks.len; b++) {
      const MirBlockData *data = &func->blocks.ptr[b];
      for (uint32_t index = 0; index < data->params.len; index++) {
        const MirValue param = data->params.ptr[index].value;
        for (uint32_t at = cx->into_start[b]; narrow[param] && at < cx->into_start[b + 1]; at++) {
          const MirTarget *target = mir_term_target_const(&func->blocks.ptr[cx->into_from[at]].term, cx->into_edge[at]);
          const MirValue arg = target->args[index];
          bool masked = false;
          if (!narrow[arg] && !fits_32(cx, def[arg], &masked)) {
            narrow[param] = false;
            changed = true;
          }
          if (!wrapped[param] && (masked || (narrow[arg] && wrapped[arg]))) {
            wrapped[param] = changed = true;
          }
        }
      }
    }
  }
  for (uint32_t v = 0; v < count; v++) narrow[v] = narrow[v] && wrapped[v];
  cx->narrow = narrow;
}

void emit_narrow_edges(EmitCx *cx, const MirTerm *term, uint32_t from) {
  if (cx->narrow == NULL) return;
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
  if (cx->low == NULL || inst->res == MIR_NONE || low_operation(inst) == NULL || inst->nargs != 2 ||
      !reads_low(cx, inst) || (!cx->low[inst->res] && !cx->low[inst->args[0]] && !cx->low[inst->args[1]])) {
    return false;
  }
  char a[32], b[32];
  operand32(cx, inst, 0, a, sizeof a);
  operand32(cx, inst, 1, b, sizeof b);
  const char *op = low_operation(inst);
  if (cx->low[inst->res]) {
    ms_strbuild_printf(cx->out, "  %%v%u.n = %s i32 %s, %s\n", inst->res, op, a, b);
  } else {
    ms_strbuild_printf(cx->out, "  %%v%u.a = and i32 %s, %s\n  %%v%u = zext i32 %%v%u.a to i64\n",
                       inst->res, a, b, inst->res, inst->res);
  }
  return true;
}
