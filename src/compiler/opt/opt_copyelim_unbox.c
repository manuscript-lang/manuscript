/* opt_copyelim_unbox.c: see opt_copyelim.h. */
#include "compiler/opt/opt_copyelim.h"

/* ---- moving a payload out of a dying shell ---- */


static void cpe_term_find(void *ctx, MirValue v) {
  CpeFind *f = ctx;
  f->hit |= v == f->v;
}

static bool cpe_term_uses(const MirBlockData *b, MirValue v) {
  CpeFind find = {v, false};
  mir_term_each_value(&b->term, cpe_term_find, &find);
  return find.hit;
}

/* Replaces `insts[at]`'s operands by one value. */
static void cpe_set_single_arg(MirModule *m, MirInst *inst, MirValue v) {
  inst->args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, 1);
  inst->args[0] = v;
  inst->nargs = 1;
}

/* Whether the function has an instruction with op `op`: the rewrites below start from one, and without it they
 * would still build the taint, use and drop tables for nothing. */
static bool cpe_block_has_op(const MirBlockData *b, MirOp op) {
  for (uint32_t i = 0; i < b->insts.len; i++) {
    if (b->insts.ptr[i].op == op) {
      return true;
    }
  }
  return false;
}

/* Turns `p = opt.get v; c = clone p; ...; drop v` into `c = opt.unbox v` when `v` is not touched in
 * between and `p` has no other use: the payload moves out and the shell is freed instead of the
 * payload being deep-copied and then dropped with its source. This is the shape of unwrapping a
 * recursive result, which would otherwise copy every subtree once per level. */
bool cpe_unbox_dead_options(MsArena *arena, MirModule *m, MirFunc *f) {
  if (!cpe_has_op(f, MOP_OptGet)) {
    return false;
  }
  const bool *tainted = cpe_view_tainted(arena, m, f);
  const uint32_t *uses = mir_use_counts(arena, f);
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    bool again = cpe_block_has_op(b, MOP_OptGet);
    while (again) {
      again = false;
      const CpeBlockUses idx = cpe_block_uses(arena, b);
      for (uint32_t gi = 0; gi < b->insts.len && !again; gi++) {
        const MirInst *get = &b->insts.ptr[gi];
        if (get->op != MOP_OptGet || get->res == MIR_NONE) {
          continue;
        }
        const MirValue p = get->res, v = get->args[0];
        uint32_t ci = 0, di = 0;
        if (uses[p] != 1 || tainted[v] || !cpe_first_after(&idx, b, p, gi, MOP_Clone, &ci) ||
          !cpe_first_after(&idx, b, v, ci, MOP_Drop, &di)) {
          continue;
        }
        /* The drop must be the only use of `v` after the load (`ci` reads `p`). */
        uint32_t cursor = cpe_after_start(&idx, v, gi), at = 0;
        bool other = cpe_term_uses(b, v);
        while (!other && cpe_after_next(&idx, v, &cursor, &at)) {
          other = at != di;
        }
        if (other) {
          continue;
        }
        b->insts.ptr[ci].op = MOP_OptUnbox;
        cpe_set_single_arg(m, &b->insts.ptr[ci], v);
        const uint32_t dead[2] = {gi, di};
        mir_block_remove(b, dead, 2);
        changed = true;
        again = true;
      }
    }
  }
  return changed;
}

/* `p = opt.get v; c = clone p`, where every path onward reaches `v` only to drop it, on the way out of the function
 * as well (the exits an unwind site adds): `c = opt.unbox v`, and each drop of `v` goes. */
bool cpe_unbox_across(MsArena *arena, MirModule *m, MirFunc *f) {
  if (!cpe_has_op(f, MOP_OptGet)) {
    return false;
  }
  const CpeFlow fl = cpe_flow(arena, m, f);
  const uint32_t *uses = mir_use_counts(arena, f);
  bool *held = cpe_new_flags(arena, f);
  bool *seen = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)f->blocks.len + 1);
  CpePos *work = MS_ARENA_NEW_ARRAY(arena, CpePos, (size_t)f->blocks.len * 2 + 2);
  uint32_t *visited = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->blocks.len + 1);
  MirValue *stack = MS_ARENA_NEW_ARRAY(arena, MirValue, (size_t)f->values.len + (size_t)fl.borrows.start[f->values.len + 1] + 2);
  CpeDead dead = {0};
  bool *touched = cpe_new_flags(arena, f);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t gi = 0; gi < b->insts.len; gi++) {
      const MirInst *get = &b->insts.ptr[gi];
      if (get->op != MOP_OptGet || get->res == MIR_NONE) {
        continue;
      }
      const MirValue p = get->res, v = get->args[0];
      if (uses[p] != 1 || !fl.owned[v] || fl.tainted[v] || touched[v] || gi + 1 >= b->insts.len) {
        continue;
      }
      uint32_t ci = gi + 1;
      while (ci < b->insts.len && !(b->insts.ptr[ci].op == MOP_Clone && b->insts.ptr[ci].args[0] == p)) {
        ci++;
      }
      if (ci == b->insts.len) {
        continue;
      }
      cpe_hold(&fl.borrows, v, (uint32_t)f->values.len, held, stack);
      held[p] = false; /* its one use is the copy */
      uint32_t nvisited = 0;
      CpeDead drops = {0};
      const bool ok = cpe_paths(arena, f, &fl, bi, ci, v, held, seen, work, visited, &nvisited, &drops) &&
                      drops.n != 0 && !cpe_entered_elsewhere(&fl, bi, seen, visited, nvisited);
      for (uint32_t k = 0; k < nvisited; k++) {
        seen[visited[k]] = false;
      }
      if (!ok) {
        continue;
      }
      touched[v] = true;
      b->insts.ptr[ci].op = MOP_OptUnbox;
      cpe_set_single_arg(m, &b->insts.ptr[ci], v);
      cpe_dead_push(arena, &dead, bi, gi);
      for (uint32_t k = 0; k < drops.n; k++) {
        cpe_dead_push(arena, &dead, drops.at[k].block, drops.at[k].index);
      }
    }
  }
  if (dead.n == 0) {
    return false;
  }
  cpe_remove_insts(arena, f, &dead);
  return true;
}

/* The positions after `gi` that use `v` apart from the copy and the drop: each must be an
 * `alt.get` of a field that needs no drop (those are hoisted above the unbox). Collected in
 * `hoist`; false when another use exists, or one comes after the drop. */
static bool cpe_hoistable_loads(const MirBlockData *b, const CpeBlockUses *idx, const bool *nd,
               MirValue v, uint32_t gi, uint32_t ci, uint32_t di, CpeDead *hoist,
               MsArena *arena) {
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
      cpe_dead_push(arena, hoist, 0, k);
    } else {
      ok = false;
    }
  }
  return ok;
}

/* Rebuilds the block with the hoisted loads where the original `alt.get` was and the drop gone:
 * the unbox frees the block. */
static void cpe_hoist_rebuild(MsArena *arena, MirBlockData *b, uint32_t gi, uint32_t di,
              const CpeDead *hoist) {
  MirInst *out = MS_ARENA_NEW_ARRAY(arena, MirInst, (size_t)b->insts.len + 1);
  uint32_t n = 0;
  for (uint32_t k = 0; k < b->insts.len; k++) {
    bool hoisted = false;
    for (uint32_t h = 0; h < hoist->n; h++) {
      hoisted |= hoist->at[h].index == k;
    }
    if (k == gi) {
      for (uint32_t h = 0; h < hoist->n; h++) {
        out[n++] = b->insts.ptr[hoist->at[h].index];
      }
    } else if (k != di && !hoisted) {
      out[n++] = b->insts.ptr[k];
    }
  }
  opt_block_set_insts(b, out, n);
}

/* Turns `p = alt.get f v; c = clone p; ...; drop v` into `c = alt.unbox f v` when `v` is otherwise
 * only read through `alt.get`s of fields that need no drop (those are hoisted above it). This is
 * the shape of `match cur: Link(_, next): cur = next` in a loop, which would otherwise deep-copy
 * the whole tail on every iteration. */
bool cpe_unbox_dead_sources(MsArena *arena, MirModule *m, MirFunc *f) {
  if (!cpe_has_op(f, MOP_AltGet)) {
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
    bool again = cpe_block_has_op(b, MOP_AltGet);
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
        CpeDead hoist = {0};
        if (uses[p] != 1 || !nd[p] || tainted[v] ||
          !cpe_first_after(&idx, b, p, gi, MOP_Clone, &ci) ||
          !cpe_first_after(&idx, b, v, ci, MOP_Drop, &di) ||
          !cpe_hoistable_loads(b, &idx, nd, v, gi, ci, di, &hoist, arena)) {
          continue;
        }
        b->insts.ptr[ci].op = MOP_AltUnbox;
        b->insts.ptr[ci].imm = get->imm;
        cpe_set_single_arg(m, &b->insts.ptr[ci], v);
        cpe_hoist_rebuild(arena, b, gi, di, &hoist);
        changed = true;
        again = true;
      }
    }
  }
  return changed;
}
