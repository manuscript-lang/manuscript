/* opt_copyelim.c: eliminates read-only clones, moves from dying sources, and unboxing clones. */
#include "compiler/opt/opt_internal.h"
#include "base/sort.h"

typedef struct CpePos {
  uint32_t block, index;
} CpePos;

typedef struct CpeUses {
  uint32_t *start;
  CpePos *at;
} CpeUses;

typedef struct CpeBlockUses {
  uint64_t *keys;
  uint32_t n;
} CpeBlockUses;

typedef struct CpeBorrows {
  uint32_t *start;
  MirValue *list;
} CpeBorrows;

typedef struct CpeTaken {
  uint32_t get, copy, field;
} CpeTaken;

static inline uint32_t cpe_nuses(const CpeUses *u, MirValue v) { return u->start[v + 1] - u->start[v]; }
static inline CpePos cpe_use(const CpeUses *u, MirValue v, uint32_t k) { return u->at[u->start[v] + k]; }

/* ---- shared facts ---- */

static CpeUses cpe_operand_uses(MsArena *arena, const MirFunc *f) {
  CpeUses u = {MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->values.len + 2), NULL};
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      for (uint32_t k = 0; k < inst->nargs; k++) {
        u.start[inst->args[k] + 1]++;
      }
    }
  }
  for (uint32_t v = 0; v <= f->values.len; v++) {
    u.start[v + 1] += u.start[v];
  }
  u.at = MS_ARENA_NEW_ARRAY(arena, CpePos, (size_t)u.start[f->values.len + 1] + 1);
  uint32_t *fill = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->values.len + 1);
  __builtin_memcpy(fill, u.start, sizeof(uint32_t) * ((size_t)f->values.len + 1));
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      for (uint32_t k = 0; k < inst->nargs; k++) {
        u.at[fill[inst->args[k]]++] = (CpePos){b, i};
      }
    }
  }
  return u;
}

static bool cpe_next_use(const CpeUses *u, MirValue v, uint32_t bi, uint32_t i, CpePos *out) {
  for (uint32_t k = 0; k < cpe_nuses(u, v); k++) {
    const CpePos p = cpe_use(u, v, k);
    if (p.block > bi || (p.block == bi && p.index > i)) {
      *out = p;
      return true;
    }
  }
  return false;
}

static int64_t cpe_cmp_key(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const uint64_t x = *(const uint64_t *)(const void *)a, y = *(const uint64_t *)(const void *)b;
  return (x > y) - (x < y);
}

static CpeBlockUses cpe_block_uses(MsArena *arena, const MirBlockData *b) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < b->insts.len; i++) {
    n += b->insts.ptr[i].nargs;
  }
  CpeBlockUses u = {MS_ARENA_NEW_ARRAY(arena, uint64_t, (size_t)n + 1), 0};
  for (uint32_t i = 0; i < b->insts.len; i++) {
    for (uint32_t k = 0; k < b->insts.ptr[i].nargs; k++) {
      u.keys[u.n++] = ((uint64_t)b->insts.ptr[i].args[k] << 32) | i;
    }
  }
  if (u.n > 1) {
    ms_sort((uint8_t *)u.keys, u.n, sizeof(uint64_t), cpe_cmp_key, NULL);
  }
  return u;
}

static uint32_t cpe_after_start(const CpeBlockUses *u, MirValue v, uint32_t i) {
  const uint64_t key = ((uint64_t)v << 32) | i;
  uint32_t lo = 0, hi = u->n;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    if (u->keys[mid] <= key) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo;
}

static bool cpe_after_next(const CpeBlockUses *u, MirValue v, uint32_t *cursor, uint32_t *at) {
  if (*cursor >= u->n || (MirValue)(u->keys[*cursor] >> 32) != v) {
    return false;
  }
  *at = (uint32_t)(u->keys[*cursor] & 0xFFFFFFFFu);
  (*cursor)++;
  return true;
}

static bool cpe_first_after(const CpeBlockUses *u, const MirBlockData *b, MirValue v, uint32_t i, MirOp op,
                            uint32_t *out) {
  uint32_t cursor = cpe_after_start(u, v, i), at = 0;
  while (cpe_after_next(u, v, &cursor, &at)) {
    if (b->insts.ptr[at].op == op) {
      *out = at;
      return true;
    }
  }
  return false;
}

static inline bool cpe_inst_borrows(const MirModule *m, const MirFunc *f, const MirInst *inst, bool strict) {
  if (inst->res == MIR_NONE || inst->nargs == 0) {
    return false;
  }
  MirMode mode = MM_BORROW;
  const bool has = mir_result_mode(m, f, inst, &mode);
  return strict ? has && (mode != MM_MOVE || mir_result_views(m, f, inst))
                : (has && mode != MM_MOVE) || mir_result_views(m, f, inst);
}

static CpeBorrows cpe_borrows_of(MsArena *arena, const MirModule *m, const MirFunc *f, bool strict) {
  CpeBorrows br = {MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->values.len + 2), NULL};
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (!cpe_inst_borrows(m, f, inst, strict)) {
        continue;
      }
      for (uint32_t k = 0; k < inst->nargs; k++) {
        br.start[inst->args[k] + 1]++;
      }
    }
  }
  for (uint32_t v = 0; v <= f->values.len; v++) {
    br.start[v + 1] += br.start[v];
  }
  const uint32_t total = br.start[f->values.len + 1];
  if (total == 0) {
    return br;
  }
  br.list = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirValue, (size_t)total + 1);
  uint32_t *fill = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)f->values.len + 1);
  __builtin_memcpy(fill, br.start, sizeof(uint32_t) * ((size_t)f->values.len + 1));
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (!cpe_inst_borrows(m, f, inst, strict)) {
        continue;
      }
      for (uint32_t k = 0; k < inst->nargs; k++) {
        br.list[fill[inst->args[k]]++] = inst->res;
      }
    }
  }
  return br;
}

static void cpe_hold(const CpeBorrows *br, MirValue v, uint32_t nvalues, bool *held, MirValue *stack) {
  __builtin_memset(held, 0, sizeof(bool) * ((size_t)nvalues + 1));
  uint32_t top = 0;
  stack[top++] = v;
  while (top > 0) {
    const MirValue x = stack[--top];
    if (held[x]) {
      continue;
    }
    held[x] = true;
    for (uint32_t k = br->start[x]; k < br->start[x + 1]; k++) {
      stack[top++] = br->list[k];
    }
  }
}

static bool *cpe_view_tainted(MsArena *arena, const MirModule *m, const MirFunc *f) {
  bool *tainted = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)f->values.len + 1);
  bool any = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (inst->op == MOP_CallRt && inst->imm.tag == MI_EXT && m->externs.ptr[inst->imm.a].role == MR_VIEW_RESULT) {
        for (uint32_t k = 0; k < inst->nargs; k++) {
          if (mir_value_ty(f, inst->args[k]) == MIR_PTR) {
            tainted[inst->args[k]] = true;
            any = true;
          }
        }
      }
      if (inst->res != MIR_NONE && mir_result_views(m, f, inst)) {
        tainted[inst->res] = true;
        any = true;
      }
    }
  }
  if (!any) {
    return tainted;
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirBlockData *blk = &f->blocks.ptr[b];
      for (uint32_t i = 0; i < blk->insts.len; i++) {
        const MirInst *inst = &blk->insts.ptr[i];
        if ((inst->op == MOP_Put || inst->op == MOP_Store) && inst->nargs >= 2 && tainted[inst->args[1]] &&
            !tainted[inst->args[0]]) {
          tainted[inst->args[0]] = true;
          changed = true;
        }
        if (inst->res != MIR_NONE && !tainted[inst->res] && inst->op != MOP_Clone && !mir_op_is_call((MirOp)inst->op)) {
          for (uint32_t k = 0; k < inst->nargs; k++) {
            if (tainted[inst->args[k]]) {
              tainted[inst->res] = true;
              changed = true;
              break;
            }
          }
        }
      }
      for (uint32_t t = 0; t < mir_term_ntargets(&blk->term); t++) {
        const MirTarget *target = mir_term_target_const(&blk->term, t);
        const MirBlockData *dest = &f->blocks.ptr[target->block];
        for (uint32_t k = 0; k < target->nargs && k < dest->params.len; k++) {
          if (tainted[target->args[k]] && !tainted[dest->params.ptr[k].value]) {
            tainted[dest->params.ptr[k].value] = true;
            changed = true;
          }
        }
      }
    }
  }
  return tainted;
}

static void cpe_rename_term(void *ctx, MirValue *v) {
  const MirValue *rename = ctx;
  if (rename[*v] != MIR_NONE) {
    *v = rename[*v];
  }
}

static void cpe_apply_rename(MirFunc *f, MirValue *rename, bool terms) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      for (uint32_t k = 0; k < blk->insts.ptr[i].nargs; k++) {
        const MirValue s = rename[blk->insts.ptr[i].args[k]];
        if (s != MIR_NONE) {
          blk->insts.ptr[i].args[k] = s;
        }
      }
    }
    if (terms) {
      mir_term_each_use(&blk->term, cpe_rename_term, rename);
    }
  }
}

static MirValue *cpe_new_values(MsArena *arena, const MirFunc *f, MirValue fill) {
  MirValue *v = MS_ARENA_NEW_ARRAY(arena, MirValue, (size_t)f->values.len + 1);
  for (uint32_t i = 0; i <= f->values.len; i++) {
    v[i] = fill;
  }
  return v;
}

static bool *cpe_new_flags(MsArena *arena, const MirFunc *f) {
  return MS_ARENA_NEW_ARRAY(arena, bool, (size_t)f->values.len + 1);
}

/* ---- a copy of a value that never changes ---- */

static bool *cpe_stable_values(MsArena *arena, const MirFunc *f) {
  bool *stable = cpe_new_flags(arena, f);
  for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) {
    stable[f->blocks.ptr[0].params.ptr[p].value] = f->blocks.ptr[0].params.ptr[p].mode == MM_BORROW;
  }
  MirBlock *order = NULL;
  const uint32_t n = mir_rpo(arena, f, &order);
  for (uint32_t k = 0; k < n; k++) {
    const MirBlockData *b = &f->blocks.ptr[order[k]];
    for (uint32_t i = 0; i < b->insts.len; i++) {
      const MirInst *inst = &b->insts.ptr[i];
      const bool projection = inst->op == MOP_TypeGet || inst->op == MOP_AltGet || inst->op == MOP_OptGet ||
                              inst->op == MOP_ListGet || inst->op == MOP_ListGetU;
      if (projection && inst->res != MIR_NONE && stable[inst->args[0]]) {
        stable[inst->res] = true;
      }
    }
  }
  return stable;
}

static void cpe_prune_aliases(MsArena *arena, const MirModule *m, const MirFunc *f, MirValue *alias) {
  uint32_t widest = 1;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      widest = f->blocks.ptr[b].insts.ptr[i].nargs > widest ? f->blocks.ptr[b].insts.ptr[i].nargs : widest;
    }
  }
  MirMode *modes = MS_ARENA_NEW_ARRAY(arena, MirMode, (size_t)widest + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      mir_arg_modes(m, f, inst, modes);
      for (uint32_t k = 0; k < inst->nargs; k++) {
        if (alias[inst->args[k]] != MIR_NONE && modes[k] != MM_BORROW && inst->op != MOP_Drop) {
          alias[inst->args[k]] = MIR_NONE;
        }
      }
      if (inst->op == MOP_DropIf && inst->nargs > 1) {
        alias[inst->args[1]] = MIR_NONE;
      }
    }
  }
}

static void cpe_clear_term(void *ctx, MirValue v) { ((MirValue *)ctx)[v] = MIR_NONE; }

static bool cpe_alias_stable(MsArena *arena, const MirModule *m, MirFunc *f) {
  const bool *stable = cpe_stable_values(arena, f);
  MirValue *alias = cpe_new_values(arena, f, MIR_NONE);
  bool any = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      if (inst->op == MOP_Clone && inst->res != MIR_NONE && stable[inst->args[0]]) {
        alias[inst->res] = inst->args[0];
        any = true;
      }
    }
  }
  if (!any) {
    return false;
  }
  cpe_prune_aliases(arena, m, f, alias);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    mir_term_each_value(&f->blocks.ptr[b].term, cpe_clear_term, alias);
  }
  bool changed = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b];
    uint32_t kept = 0;
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      const bool gone = (inst->op == MOP_Clone && inst->res != MIR_NONE && alias[inst->res] != MIR_NONE) ||
                        (inst->op == MOP_Drop && alias[inst->args[0]] != MIR_NONE);
      changed |= gone;
      if (!gone) {
        blk->insts.ptr[kept++] = *inst;
      }
    }
    blk->insts.len = kept;
  }
  cpe_apply_rename(f, alias, false);
  return changed;
}

/* ---- a copy of a source that dies right after ---- */

static bool cpe_reads_held(const MirBlockData *b, uint32_t i, uint32_t j, MirValue v, const bool *held) {
  for (uint32_t k = i + 1; k < j; k++) {
    for (uint32_t a = 0; a < b->insts.ptr[k].nargs; a++) {
      const MirValue arg = b->insts.ptr[k].args[a];
      if (arg != v && held[arg]) {
        return true;
      }
    }
  }
  return false;
}

static bool cpe_move_dead_sources(MsArena *arena, const MirModule *m, MirFunc *f) {
  const CpeBorrows borrows = cpe_borrows_of(arena, m, f, false);
  bool *tainted = cpe_view_tainted(arena, m, f);
  MirValue *rename = cpe_new_values(arena, f, MIR_NONE);
  bool *touched = cpe_new_flags(arena, f), *held = cpe_new_flags(arena, f);
  MirValue *stack = MS_ARENA_NEW_ARRAY(arena, MirValue, (size_t)f->values.len + (size_t)borrows.start[f->values.len + 1] + 2);
  bool **dead = opt_dead_flags(arena, f), any = false;
  const CpeUses at = cpe_operand_uses(arena, f);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t i = 0; i < b->insts.len; i++) {
      const MirInst *inst = &b->insts.ptr[i];
      if (inst->op != MOP_Clone || inst->res == MIR_NONE) {
        continue;
      }
      const MirValue c = inst->res, v = inst->args[0];
      CpePos next = {0, 0};
      if (touched[c] || touched[v] || tainted[v] || !cpe_next_use(&at, v, bi, i, &next) || next.block != bi ||
          b->insts.ptr[next.index].op != MOP_Drop) {
        continue;
      }
      cpe_hold(&borrows, v, (uint32_t)f->values.len, held, stack);
      if (cpe_reads_held(b, i, next.index, v, held)) {
        continue;
      }
      touched[c] = touched[v] = true;
      rename[c] = v;
      dead[bi][i] = dead[bi][next.index] = any = true;
    }
  }
  if (!any) {
    return false;
  }
  opt_sweep_dead(f, dead, arena);
  cpe_apply_rename(f, rename, true);
  return true;
}

/* ---- a copy that is the last use of its source on every path ---- */

typedef enum CpeScan { CE_SCAN_PASSES, CE_SCAN_DROP, CE_SCAN_READ } CpeScan;

typedef struct CpeHeld {
  const bool *held;
  bool used;
} CpeHeld;

typedef struct CpeFlow {
  bool *owned, *tainted;
  uint32_t *home;
  CpeBorrows borrows;
  MirPreds preds;
} CpeFlow;

static CpeScan cpe_scan(const MirBlockData *blk, uint32_t from, MirValue v, const bool *held, uint32_t *drop_at) {
  for (uint32_t k = from; k < blk->insts.len; k++) {
    const MirInst *n = &blk->insts.ptr[k];
    if (n->op == MOP_Drop && n->args[0] == v) {
      *drop_at = k;
      return CE_SCAN_DROP;
    }
    for (uint32_t a = 0; a < n->nargs; a++) {
      if (held[n->args[a]]) {
        return CE_SCAN_READ;
      }
    }
  }
  return CE_SCAN_PASSES;
}

static void cpe_term_reads(void *ctx, MirValue v) {
  CpeHeld *h = ctx;
  h->used |= h->held[v];
}

static CpeFlow cpe_flow(MsArena *arena, const MirModule *m, const MirFunc *f) {
  CpeFlow fl = {cpe_new_flags(arena, f), NULL, MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->values.len + 1), {0},
                {0}};
  for (uint32_t v = 0; v <= f->values.len; v++) {
    fl.home[v] = UINT32_MAX;
  }
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t p = 0; p < b->params.len; p++) {
      fl.home[b->params.ptr[p].value] = bi;
      fl.owned[b->params.ptr[p].value] = b->params.ptr[p].mode == MM_MOVE;
    }
    for (uint32_t i = 0; i < b->insts.len; i++) {
      if (b->insts.ptr[i].res != MIR_NONE) {
        fl.home[b->insts.ptr[i].res] = bi;
        MirMode mode = MM_BORROW;
        if (mir_result_mode(m, f, &b->insts.ptr[i], &mode) && mode == MM_MOVE) {
          fl.owned[b->insts.ptr[i].res] = true;
        }
      }
    }
  }
  fl.borrows = cpe_borrows_of(arena, m, f, true);
  fl.tainted = cpe_view_tainted(arena, m, f);
  fl.preds = mir_preds(arena, f);
  return fl;
}

static bool cpe_paths(MsArena *arena, const MirFunc *f, const CpeFlow *fl, uint32_t bc, uint32_t i, MirValue v,
                      const bool *held, bool *seen, CpePos *work, uint32_t *visited, uint32_t *nvisited,
                      CpePos **drops, uint32_t *ndrops, uint32_t *cdrops) {
  uint32_t top = 0;
  *nvisited = 0;
  work[top++] = (CpePos){bc, i + 1};
  while (top > 0) {
    const CpePos w = work[--top];
    const MirBlockData *blk = &f->blocks.ptr[w.block];
    uint32_t drop_at = 0;
    const CpeScan scan = cpe_scan(blk, w.index, v, held, &drop_at);
    if (scan == CE_SCAN_READ) {
      return false;
    }
    if (scan == CE_SCAN_DROP) {
      OPT_PUSH(arena, *drops, *ndrops, *cdrops, CpePos, ((CpePos){w.block, drop_at}));
      continue;
    }
    CpeHeld h = {held, false};
    mir_term_each_value(&blk->term, cpe_term_reads, &h);
    if (h.used || blk->term.kind == MT_RET) {
      return false;
    }
    for (uint32_t t = 0; t < mir_term_ntargets(&blk->term); t++) {
      const uint32_t s = mir_term_target_const(&blk->term, t)->block;
      if (s == bc || s == fl->home[v]) {
        return false;
      }
      if (!seen[s]) {
        seen[s] = true;
        visited[(*nvisited)++] = s;
        work[top++] = (CpePos){s, 0};
      }
    }
  }
  return true;
}

static bool cpe_entered_elsewhere(const CpeFlow *fl, uint32_t bc, const bool *seen, const uint32_t *visited,
                                  uint32_t nvisited) {
  for (uint32_t vi = 0; vi < nvisited; vi++) {
    const uint32_t x = visited[vi];
    for (uint32_t k = 0; k < mir_preds_count(&fl->preds, x); k++) {
      const MirBlock p = mir_pred(&fl->preds, x, k);
      if (p != bc && !seen[p]) {
        return true;
      }
    }
  }
  return false;
}

static bool cpe_move_across(MsArena *arena, const MirModule *m, MirFunc *f) {
  const CpeFlow fl = cpe_flow(arena, m, f);
  bool *touched = cpe_new_flags(arena, f), *held = cpe_new_flags(arena, f);
  MirValue *rename = cpe_new_values(arena, f, MIR_NONE);
  MirValue *stack = MS_ARENA_NEW_ARRAY(arena, MirValue, (size_t)f->values.len + (size_t)fl.borrows.start[f->values.len + 1] + 2);
  bool *seen = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)f->blocks.len + 1);
  CpePos *work = MS_ARENA_NEW_ARRAY(arena, CpePos, (size_t)f->blocks.len * 2 + 2);
  uint32_t *visited = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->blocks.len + 1);
  bool **dead = opt_dead_flags(arena, f), any = false;
  for (uint32_t bc = 0; bc < f->blocks.len; bc++) {
    for (uint32_t i = 0; i < f->blocks.ptr[bc].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[bc].insts.ptr[i];
      if (inst->op != MOP_Clone || inst->res == MIR_NONE) {
        continue;
      }
      const MirValue c = inst->res, v = inst->args[0];
      if (!fl.owned[v] || fl.tainted[v] || touched[v] || touched[c]) {
        continue;
      }
      cpe_hold(&fl.borrows, v, (uint32_t)f->values.len, held, stack);
      uint32_t nvisited = 0, ndrops = 0, cdrops = 0;
      CpePos *drops = NULL;
      const bool ok = cpe_paths(arena, f, &fl, bc, i, v, held, seen, work, visited, &nvisited, &drops, &ndrops, &cdrops) &&
                      ndrops != 0 && !cpe_entered_elsewhere(&fl, bc, seen, visited, nvisited);
      for (uint32_t k = 0; k < nvisited; k++) {
        seen[visited[k]] = false;
      }
      if (!ok) {
        continue;
      }
      touched[v] = touched[c] = true;
      rename[c] = v;
      dead[bc][i] = any = true;
      for (uint32_t k = 0; k < ndrops; k++) {
        dead[drops[k].block][drops[k].index] = true;
      }
    }
  }
  if (!any) {
    return false;
  }
  opt_sweep_dead(f, dead, arena);
  cpe_apply_rename(f, rename, true);
  return true;
}

/* ---- moving a payload out of a dying shell ---- */

static bool cpe_hoistable_loads(const MirBlockData *b, const CpeBlockUses *idx, const bool *nd, MirValue v, uint32_t gi,
                                uint32_t ci, uint32_t di, OptIdList *hoist, MsArena *arena) {
  bool ok = true;
  uint32_t cursor = cpe_after_start(idx, v, gi), k = 0, last = UINT32_MAX;
  while (cpe_after_next(idx, v, &cursor, &k)) {
    if (last == k) {
      continue;
    }
    last = k;
    if (k > di) {
      return false;
    }
    if (k == ci || k == di) {
      continue;
    }
    const MirInst *n = &b->insts.ptr[k];
    if (n->op == MOP_AltGet && n->res != MIR_NONE && !nd[n->res]) {
      opt_id_push(arena, hoist, k);
    } else {
      ok = false;
    }
  }
  return ok;
}

static void cpe_hoist_rebuild(MsArena *arena, MirBlockData *b, uint32_t gi, uint32_t di, const OptIdList *hoist) {
  MirInst *out = MS_ARENA_NEW_ARRAY(arena, MirInst, (size_t)b->insts.len + 1);
  uint32_t n = 0;
  for (uint32_t k = 0; k < b->insts.len; k++) {
    bool hoisted = false;
    for (uint32_t h = 0; h < hoist->n; h++) {
      hoisted |= hoist->v[h] == k;
    }
    if (k == gi) {
      for (uint32_t h = 0; h < hoist->n; h++) {
        out[n++] = b->insts.ptr[hoist->v[h]];
      }
    } else if (k != di && !hoisted) {
      out[n++] = b->insts.ptr[k];
    }
  }
  opt_block_set_insts(b, out, n);
}

static bool cpe_unbox_dead_sources(MsArena *arena, MirModule *m, MirFunc *f) {
  if (!opt_func_has_op(f, MOP_AltGet)) {
    return false;
  }
  const bool *tainted = cpe_view_tainted(arena, m, f);
  const uint32_t *uses = mir_use_counts(arena, f);
  bool *nd = cpe_new_flags(arena, f);
  for (uint32_t v = 0; v < f->values.len; v++) {
    nd[v] = mir_needs_drop(m, f->values.ptr[v]);
  }
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    bool again = false;
    for (uint32_t i = 0; i < b->insts.len && !again; i++) {
      again = b->insts.ptr[i].op == MOP_AltGet;
    }
    while (again) {
      again = false;
      const CpeBlockUses idx = cpe_block_uses(arena, b);
      for (uint32_t gi = 0; gi < b->insts.len && !again; gi++) {
        const MirInst *get = &b->insts.ptr[gi];
        if (get->op != MOP_AltGet || get->res == MIR_NONE) {
          continue;
        }
        const MirValue p = get->res, v = get->args[0];
        uint32_t ci = 0, di = 0;
        OptIdList hoist = {0};
        if (uses[p] != 1 || !nd[p] || tainted[v] || !cpe_first_after(&idx, b, p, gi, MOP_Clone, &ci) ||
            !cpe_first_after(&idx, b, v, ci, MOP_Drop, &di) ||
            !cpe_hoistable_loads(b, &idx, nd, v, gi, ci, di, &hoist, arena)) {
          continue;
        }
        b->insts.ptr[ci].op = MOP_AltUnbox;
        b->insts.ptr[ci].imm = get->imm;
        b->insts.ptr[ci].args = mir_args_copy(m, &v, 1);
        b->insts.ptr[ci].nargs = 1;
        cpe_hoist_rebuild(arena, b, gi, di, &hoist);
        changed = again = true;
      }
    }
  }
  return changed;
}

/* ---- taking fields out of a dying type ---- */

static inline uint32_t cpe_field_of(const MirInst *inst) { return inst->imm.tag == MI_FIELD ? inst->imm.b : UINT32_MAX; }

static bool cpe_type_gets(const MirBlockData *b, MirValue v, uint32_t di, uint32_t *gets, uint32_t *ngets) {
  *ngets = 0;
  for (uint32_t k = 0; k < di; k++) {
    if (!opt_inst_uses(&b->insts.ptr[k], v)) {
      continue;
    }
    if (b->insts.ptr[k].op != MOP_TypeGet) {
      return false;
    }
    gets[(*ngets)++] = k;
  }
  if (*ngets == 0) {
    return false;
  }
  for (uint32_t k = gets[0]; k < di; k++) {
    if (b->insts.ptr[k].op != MOP_TypeGet && b->insts.ptr[k].op != MOP_Clone) {
      return false;
    }
  }
  return true;
}

static uint32_t cpe_taken_fields(const MirBlockData *b, const CpeBlockUses *idx, const uint32_t *uses, const bool *nd,
                                 const uint32_t *gets, uint32_t ngets, uint32_t di, CpeTaken *taken) {
  uint32_t n = 0;
  for (uint32_t g = 0; g < ngets; g++) {
    const uint32_t gi = gets[g];
    const MirValue p = b->insts.ptr[gi].res;
    uint32_t ci = 0;
    if (p == MIR_NONE || uses[p] != 1 || !nd[p] || !cpe_first_after(idx, b, p, gi, MOP_Clone, &ci)) {
      continue;
    }
    const uint32_t fld = cpe_field_of(&b->insts.ptr[gi]);
    uint32_t same = 0;
    for (uint32_t h = 0; h < ngets; h++) {
      same += cpe_field_of(&b->insts.ptr[gets[h]]) == fld ? 1u : 0u;
    }
    if (ci < di && same == 1) {
      taken[n++] = (CpeTaken){gi, ci, fld};
    }
  }
  return n;
}

static bool cpe_take_type_fields(MsArena *arena, MirModule *m, MirFunc *f) {
  if (!opt_func_has_op(f, MOP_Drop)) {
    return false;
  }
  const bool *tainted = cpe_view_tainted(arena, m, f);
  const uint32_t *uses = mir_use_counts(arena, f);
  bool *nd = cpe_new_flags(arena, f);
  for (uint32_t v = 0; v < f->values.len; v++) {
    nd[v] = mir_needs_drop(m, f->values.ptr[v]);
  }
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    bool has_drop = false;
    for (uint32_t di = 0; di < b->insts.len && !has_drop; di++) {
      has_drop = b->insts.ptr[di].op == MOP_Drop && b->insts.ptr[di].nargs != 0;
    }
    if (!has_drop) {
      continue;
    }
    const CpeBlockUses idx = cpe_block_uses(arena, b);
    uint32_t *gets = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)b->insts.len + 1);
    CpeTaken *taken = MS_ARENA_NEW_ARRAY(arena, CpeTaken, (size_t)b->insts.len + 1);
    for (uint32_t di = 0; di < b->insts.len; di++) {
      const MirInst *drop = &b->insts.ptr[di];
      if (drop->op != MOP_Drop || drop->nargs == 0) {
        continue;
      }
      const MirValue v = drop->args[0];
      uint32_t ngets = 0, cursor = cpe_after_start(&idx, v, di), at = 0;
      if (mir_ty_data(m, mir_value_ty(f, v))->kind != MK_TYPE || tainted[v] ||
          cpe_after_next(&idx, v, &cursor, &at) || !cpe_type_gets(b, v, di, gets, &ngets)) {
        continue;
      }
      const uint32_t n = cpe_taken_fields(b, &idx, uses, nd, gets, ngets, di, taken);
      if (n == 0 || b->insts.ptr[taken[0].get].imm.tag != MI_FIELD) {
        continue;
      }
      const uint32_t type = b->insts.ptr[taken[0].get].imm.a;
      const uint32_t nwords = (m->type_defs.ptr[type].nfields + 31u) / 32u;
      uint32_t inline_word = 0;
      uint32_t *words = nwords <= 1 ? &inline_word : MS_ARENA_NEW_ARRAY(arena, uint32_t, nwords);
      for (uint32_t k = 0; k < n; k++) {
        b->insts.ptr[taken[k].copy].op = MOP_MoveOut;
        words[taken[k].field / 32u] |= UINT32_C(1) << (taken[k].field % 32u);
      }
      b->insts.ptr[di].op = MOP_TypeRelease;
      b->insts.ptr[di].imm = mir_type_mask_make(m, type, words, nwords);
      return true;
    }
  }
  return false;
}

/* ---- public entries ---- */

bool opt_copyelim_func(MirModule *m, MirFunc *f) {
  if (!opt_func_has_op(f, MOP_Clone)) {
    return false;
  }
  MsArena arena = ms_arena_new();
  bool changed = cpe_alias_stable(&arena, m, f);
  changed |= cpe_move_dead_sources(&arena, m, f);
  changed |= cpe_move_across(&arena, m, f);
  changed |= cpe_unbox_dead_sources(&arena, m, f);
  ms_arena_free(&arena);
  return changed;
}

static bool copyelim_step(MirModule *view, MirFunc *f, void *context) {
  (void)context;
  return opt_copyelim_func(view, f);
}

bool opt_copyelim(MirModule *m) { return opt_for_each_func(m, copyelim_step, NULL); }

bool opt_copyelim_takes(MirModule *m) {
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    for (;;) {
      MsArena arena = ms_arena_new();
      const bool took = cpe_take_type_fields(&arena, m, &m->funcs.ptr[fi]);
      ms_arena_free(&arena);
      if (!took) {
        break;
      }
      changed = true;
    }
  }
  return changed;
}
