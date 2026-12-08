/* The `copyelim` pass: removes deep copies that only feed read-only uses.
 *
 * Lowering copies a value when it binds a pattern payload or a field out of a borrowed parameter,
 * then drops the copy at scope end. When every use of the copy is a borrowing operand, the copy is
 * the same value as its source for the whole function, provided the source cannot change or die
 * before the copy would: a borrowed parameter is neither mutated nor released by its callee, and
 * neither is anything projected out of one. The pass also turns a copy of a dying source into a
 * move, and a copy of a payload of a dying alternative, option or type into a move out of it. */

#include "compiler/opt/opt_copyelim.h"

#include "base/sort.h"

/* ---- shared facts ---- */



CpeUses cpe_operand_uses(MsArena *arena, const MirFunc *f) {
  CpeUses u = {MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->values.len + 2), NULL};
  __builtin_memset(u.start, 0, sizeof(uint32_t) * ((size_t)f->values.len + 2));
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


/* The first use of `v` after instruction `i` of block `bi`; false when there is none. */
bool cpe_next_use(const CpeUses *u, MirValue v, uint32_t bi, uint32_t i, CpePos *out) {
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
  if (x == y) {
    return 0;
  }
  return x < y ? -1 : 1;
}

CpeBlockUses cpe_block_uses(MsArena *arena, const MirBlockData *b) {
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

/* The index of the first key above `(v, i)`. */
uint32_t cpe_after_start(const CpeBlockUses *u, MirValue v, uint32_t i) {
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

/* The next position after `*cursor` that uses `v`, advancing it. */
bool cpe_after_next(const CpeBlockUses *u, MirValue v, uint32_t *cursor, uint32_t *at) {
  if (*cursor >= u->n || (MirValue)(u->keys[*cursor] >> 32) != v) {
    return false;
  }
  *at = (uint32_t)(u->keys[*cursor] & 0xFFFFFFFFu);
  (*cursor)++;
  return true;
}

/* The first use of `v` after instruction `i` that is an `op`; false when there is none. */
bool cpe_first_after(const CpeBlockUses *u, const MirBlockData *b, MirValue v, uint32_t i,
             MirOp op, uint32_t *out) {
  uint32_t cursor = cpe_after_start(u, v, i), at = 0;
  while (cpe_after_next(u, v, &cursor, &at)) {
    if (b->insts.ptr[at].op == op) {
      *out = at;
      return true;
    }
  }
  return false;
}


CpeBorrows cpe_borrows_of(MsArena *arena, const MirModule *m, const MirFunc *f,
               bool strict) {
  CpeBorrows br = {MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->values.len + 2), NULL};
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (inst->res == MIR_NONE || inst->nargs == 0) {
        continue;
      }
      MirMode mode = MM_BORROW;
      const bool has = mir_result_mode(m, f, inst, &mode);
      /* A result that borrows, or (loosely) an owned view; strictly, only an owned one that
       * has a result mode at all. */
      const bool borrows = strict ? has && (mode != MM_MOVE || mir_result_views(m, f, inst))
                    : (has && mode != MM_MOVE) || mir_result_views(m, f, inst);
      if (!borrows) {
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
      if (inst->res == MIR_NONE || inst->nargs == 0) {
        continue;
      }
      MirMode mode = MM_BORROW;
      const bool has = mir_result_mode(m, f, inst, &mode);
      const bool borrows = strict ? has && (mode != MM_MOVE || mir_result_views(m, f, inst))
                    : (has && mode != MM_MOVE) || mir_result_views(m, f, inst);
      if (!borrows) {
        continue;
      }
      for (uint32_t k = 0; k < inst->nargs; k++) {
        br.list[fill[inst->args[k]]++] = inst->res;
      }
    }
  }
  return br;
}

/* Marks `v` and everything transitively borrowed out of it in `held` (cleared first). */
void cpe_hold(const CpeBorrows *br, MirValue v, uint32_t nvalues, bool *held,
          MirValue *stack) {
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

/* Values that may be interface views (`iface.borrow`, `iface.view`, a view returner's result) or
 * hold one: an owned value whose payload is borrowed from elsewhere. A copy of such a value owns
 * its payload, so the copy is never turned into a move or a take of the source. */
static bool cpe_taint_seed(const MirModule *m, const MirFunc *f, bool *tainted) {
  bool any = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (inst->op == MOP_CallRt && inst->imm.tag == MI_EXT &&
          m->externs.ptr[inst->imm.a].role == MR_VIEW_RESULT) {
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
  return any;
}

static bool cpe_taint_inst(const MirInst *inst, bool *tainted) {
  bool changed = false;
  if ((inst->op == MOP_Put || inst->op == MOP_Store) && inst->nargs >= 2 &&
    tainted[inst->args[1]] && !tainted[inst->args[0]]) {
    tainted[inst->args[0]] = true;
    changed = true;
  }
  if (inst->res == MIR_NONE || tainted[inst->res]) {
    return changed;
  }
  if (inst->op != MOP_Clone && !mir_op_is_call((MirOp)inst->op)) {
    for (uint32_t k = 0; k < inst->nargs; k++) {
      if (tainted[inst->args[k]]) {
        tainted[inst->res] = true;
        return true;
      }
    }
  }
  return changed;
}

static bool cpe_taint_block(const MirFunc *f, const MirBlockData *blk, bool *tainted) {
  bool changed = false;
  for (uint32_t i = 0; i < blk->insts.len; i++) {
    changed |= cpe_taint_inst(&blk->insts.ptr[i], tainted);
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
  return changed;
}

bool *cpe_view_tainted(MsArena *arena, const MirModule *m, const MirFunc *f) {
  bool *tainted = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)f->values.len + 1);
  if (!cpe_taint_seed(m, f, tainted)) {
    return tainted;
  }
  bool changed = true;
  while (changed) {
    changed = false;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      changed |= cpe_taint_block(f, &f->blocks.ptr[b], tainted);
    }
  }
  return tainted;
}

/* ---- editing ---- */

static int64_t cpe_cmp_pos(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const CpePos *x = (const void *)a, *y = (const void *)b;
  if (x->block != y->block) {
    return x->block < y->block ? -1 : 1;
  }
  if (x->index == y->index) {
    return 0;
  }
  return x->index < y->index ? -1 : 1;
}


void cpe_dead_push(MsArena *arena, CpeDead *d, uint32_t block, uint32_t index) {
  if (d->n == d->cap) {
    const uint32_t next = d->cap ? d->cap * 2 : 16;
    CpePos *grown = MS_ARENA_NEW_ARRAY(arena, CpePos, next);
    if (d->n > 0) {
      __builtin_memcpy(grown, d->at, sizeof(CpePos) * d->n);
    }
    d->at = grown;
    d->cap = next;
  }
  d->at[d->n++] = (CpePos){block, index};
}

/* Removes the instructions at the positions in `dead`. */
void cpe_remove_insts(MsArena *arena, MirFunc *f, CpeDead *dead) {
  if (dead->n > 1) {
    ms_sort((uint8_t *)dead->at, dead->n, sizeof(CpePos), cpe_cmp_pos, NULL);
  }
  uint32_t *ks = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)dead->n + 1);
  uint32_t k = 0;
  while (k < dead->n) {
    const uint32_t block = dead->at[k].block;
    uint32_t n = 0;
    for (; k < dead->n && dead->at[k].block == block; k++) {
      if (n == 0 || ks[n - 1] != dead->at[k].index) {
        ks[n++] = dead->at[k].index;
      }
    }
    mir_block_remove(&f->blocks.ptr[block], ks, n);
  }
}

static void cpe_rename_term(void *ctx, MirValue *v) {
  const MirValue *rename = ctx;
  if (rename[*v] != MIR_NONE) {
    *v = rename[*v];
  }
}

/* Rewrites every operand with a rename (and, with `terms`, the terminators' too). */
void cpe_apply_rename(MirFunc *f, MirValue *rename, bool terms) {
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

MirValue *cpe_new_values(MsArena *arena, const MirFunc *f, MirValue fill) {
  MirValue *v = MS_ARENA_NEW_ARRAY(arena, MirValue, (size_t)f->values.len + 1);
  for (uint32_t i = 0; i <= f->values.len; i++) {
    v[i] = fill;
  }
  return v;
}

bool *cpe_new_flags(MsArena *arena, const MirFunc *f) {
  bool *v = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)f->values.len + 1);
  __builtin_memset(v, 0, sizeof(bool) * ((size_t)f->values.len + 1));
  return v;
}

/* ---- the pass ---- */

/* Whether the function holds an instruction of `op`. */
bool cpe_has_op(const MirFunc *f, MirOp op) {
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirInstList *insts = &f->blocks.ptr[bi].insts;
    for (uint32_t i = 0; i < insts->len; i++) {
      if (insts->ptr[i].op == op) {
        return true;
      }
    }
  }
  return false;
}

/* ---- a copy of a value that never changes ---- */

/* Values that stay valid and unchanged for the whole function: borrowed parameters and borrowed
 * projections of them. */
static bool *cpe_stable_values(MsArena *arena, const MirFunc *f) {
  bool *stable = cpe_new_flags(arena, f);
  for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) {
    stable[f->blocks.ptr[0].params.ptr[p].value] = f->blocks.ptr[0].params.ptr[p].mode == MM_BORROW;
  }
  MirBlock *order = NULL;
  const uint32_t n = mir_rpo(arena, f, &order);
  /* Definitions precede uses in reverse post-order, so one sweep suffices. */
  for (uint32_t k = 0; k < n; k++) {
    const MirBlockData *b = &f->blocks.ptr[order[k]];
    for (uint32_t i = 0; i < b->insts.len; i++) {
      const MirInst *inst = &b->insts.ptr[i];
      const bool projection = inst->op == MOP_TypeGet || inst->op == MOP_AltGet ||
                  inst->op == MOP_OptGet || inst->op == MOP_ListGet ||
                  inst->op == MOP_ListGetNn || inst->op == MOP_ListGetU;
      if (projection && inst->res != MIR_NONE && stable[inst->args[0]]) {
        stable[inst->res] = true;
      }
    }
  }
  return stable;
}

/* Keeps an alias only while every use of the copy is a read-only operand or one of its drops. */
static void cpe_prune_aliases(MsArena *arena, const MirModule *m, const MirFunc *f,
              MirValue *alias) {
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
        if (alias[inst->args[k]] != MIR_NONE && modes[k] != MM_BORROW &&
          inst->op != MOP_Drop) {
          alias[inst->args[k]] = MIR_NONE;
        }
      }
      if (inst->op == MOP_DropIf && inst->nargs > 1) {
        alias[inst->args[1]] = MIR_NONE;
      }
    }
  }
}

static void cpe_clear_term(void *ctx, MirValue v) {
  ((MirValue *)ctx)[v] = MIR_NONE;
}

/* Replaces each copy of a stable value by its source and removes the copies and their drops. */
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
      const bool gone = (inst->op == MOP_Clone && inst->res != MIR_NONE &&
               alias[inst->res] != MIR_NONE) ||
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

bool opt_copyelim_func(MirModule *m, MirFunc *f) {
  if (!cpe_has_op(f, MOP_Clone)) { /* every rewrite below starts at a clone */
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

bool opt_copyelim(MirModule *m) {
  return opt_for_each_func(m, copyelim_step, NULL);
}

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
