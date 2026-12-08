/* The `simplify` pass: constant folding, algebraic identities, strength reduction, trivial
 * block-parameter elimination, branch folding, block merging, jump threading, dominator-scoped
 * value numbering, pattern rewrites (known alts, shields, put-takes, repeated map probes, dead
 * owned constructors) and dead code elimination. Structural passes are in opt_simplify_fold.c and
 * opt_simplify_cfg.c.
 *
 * Checked operations are only weakened when the pass proves they cannot fault (constant operands
 * that do not overflow, a constant divisor other than 0 and -1). Owned droppable values are never
 * merged or deleted unless dead, so ownership stays linear. */
#include "compiler/opt/opt_internal.h"

enum { SD_MAX_ARGS = 64 };

/* Removes every instruction `dead(ctx, inst)` accepts. */
typedef bool (*SmDeadFn)(const void *ctx, const MirInst *inst);

static void sm_remove_if(MirFunc *f, MsArena *arena, SmDeadFn dead, const void *ctx) {
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    uint32_t *list = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)b->insts.len + 1);
    uint32_t n = 0;
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      if (dead(ctx, &b->insts.ptr[ii])) {
        list[n++] = ii;
      }
    }
    if (n > 0) {
      mir_block_remove(b, list, n);
    }
  }
}

static bool sm_operands_plain(MirModule *m, const MirFunc *f, const MirInst *inst) {
  for (uint32_t k = 0; k < inst->nargs; k++) {
    if (mir_needs_drop(m, f->values.ptr[inst->args[k]])) {
      return false;
    }
  }
  return true;
}

static bool sm_defines_substituted(const void *ctx, const MirInst *inst) {
  const OptSubst *s = ctx;
  return inst->res != MIR_NONE && s->to[inst->res] != MIR_NONE;
}

static const MirExtern *sm_extern_of(const MirModule *m, const MirInst *i) {
  return i->op == MOP_CallRt && i->imm.tag == MI_EXT ? &m->externs.ptr[i->imm.a] : NULL;
}

/* ---- known alternatives ---- */

typedef struct SmAlts {
  bool *known;
  uint32_t *kcase, *knargs;
  MirValue **kargs;
  OptSubst subst;
} SmAlts;

static bool sm_alts_collect(MirModule *m, const MirFunc *f, MsArena *arena, SmAlts *a) {
  a->known = MS_ARENA_NEW_ARRAY(arena, bool, f->values.len);
  a->kcase = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->values.len);
  a->kargs = MS_ARENA_NEW_ARRAY(arena, MirValue *, f->values.len);
  a->knargs = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->values.len);
  bool any = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (i->op != MOP_AltNew || i->imm.tag != MI_CASE || i->res == MIR_NONE ||
          !sm_operands_plain(m, f, i)) {
        continue;
      }
      a->known[i->res] = true;
      a->kcase[i->res] = i->imm.b;
      a->kargs[i->res] = i->args;
      a->knargs[i->res] = i->nargs;
      any = true;
    }
  }
  return any;
}

static bool sm_alts_fold(MirFunc *f, SmAlts *a) {
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (i->nargs == 0 || !a->known[i->args[0]]) {
        continue;
      }
      const MirValue alt = i->args[0];
      if (i->op == MOP_AltTag) {
        i->op = MOP_IConst;
        i->imm = mir_imm_int((int64_t)a->kcase[alt]);
        i->nargs = 0;
        changed = true;
      } else if (i->op == MOP_AltGet && i->imm.tag == MI_ALTFIELD &&
                 i->imm.b == a->kcase[alt] && i->res != MIR_NONE &&
                 i->imm.c < a->knargs[alt]) {
        opt_subst_set(&a->subst, i->res, a->kargs[alt][i->imm.c]);
      }
    }
  }
  return changed;
}

/* Folds `alt.tag` and `alt.get` on an alternative built in the same function whose payload needs no drop. */
static bool sm_known_alts(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  SmAlts a = {0};
  bool changed = false;
  if (sm_alts_collect(m, f, &arena, &a)) {
    a.subst = opt_subst_new(&arena, (uint32_t)f->values.len);
    changed = sm_alts_fold(f, &a);
    if (a.subst.count > 0) {
      sm_remove_if(f, &arena, sm_defines_substituted, &a.subst);
      opt_subst_apply(f, &a.subst);
      changed = true;
    }
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- in-place mutators: shields and put-takes ---- */

/* Whether no stop request can arrive inside `inst`: plain operations and leaf runtime calls. */
static bool sm_quiet(const MirModule *m, const MirInst *inst) {
  switch ((MirOp)inst->op) {
  case MOP_CallInd: case MOP_CallMethod: case MOP_Call:
    return false;
  case MOP_CallRt: {
    const MirExtern *d = sm_extern_of(m, inst);
    return d == NULL || d->leaf || d->noreturn;
  }
  default:
    return true;
  }
}

/* Removes a shield pair around code that cannot reach a cancellation point. */
static bool sm_shields(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    uint32_t *list = MS_ARENA_NEW_ARRAY(&arena, uint32_t, b->insts.len + 1);
    bool is_open = false;
    uint32_t at = 0, count = 0;
    for (uint32_t i = 0; i < b->insts.len; i++) {
      const MirExtern *d = sm_extern_of(m, &b->insts.ptr[i]);
      const uint8_t role = d != NULL ? d->role : (uint8_t)MR_NONE;
      if (role == MR_SHIELD_ENTER) {
        is_open = true;
        at = i;
      } else if (role == MR_SHIELD_EXIT && is_open) {
        list[count++] = at;
        list[count++] = i;
        is_open = false;
        changed = true;
      } else if (is_open && !sm_quiet(m, &b->insts.ptr[i])) {
        is_open = false;
      }
    }
    if (count > 0) {
      mir_block_remove(b, list, count);
    }
  }
  ms_arena_free(&arena);
  return changed;
}

static void sm_mark_term_non_private(void *ctx, MirValue v) { ((bool *)ctx)[v] = true; }

/* Marks every value named anywhere outside arg 0 of `put`/`take`: unmarked slots are private to `put`/`take`. */
static bool *sm_non_private_slots(MsArena *arena, const MirFunc *f) {
  bool *non_private = MS_ARENA_NEW_ARRAY(arena, bool, f->values.len + 1);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t k = 0; k < b->insts.len; k++) {
      const MirInst *i = &b->insts.ptr[k];
      for (uint32_t a = 0; a < i->nargs; a++) {
        if (!((i->op == MOP_Put || i->op == MOP_Take) && a == 0)) {
          non_private[i->args[a]] = true;
        }
      }
    }
    mir_term_each_value(&b->term, sm_mark_term_non_private, non_private);
  }
  return non_private;
}

/* Eliminates `put S, v; r = take S` with only pure ops (or any ops for a private slot) between. */
static bool sm_put_takes(MirFunc *f) {
  MsArena arena = ms_arena_new();
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  bool **dead = opt_dead_flags(&arena, f);
  const bool *non_private = NULL;
  bool any = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t pi = 0; pi < b->insts.len; pi++) {
      const MirInst *put = &b->insts.ptr[pi];
      if (put->op != MOP_Put) {
        continue;
      }
      const MirValue slot = put->args[0], v = put->args[1];
      for (uint32_t ti = pi + 1; ti < b->insts.len; ti++) {
        const MirInst *take = &b->insts.ptr[ti];
        if (take->op == MOP_Take && take->args[0] == slot) {
          if (take->res != MIR_NONE && f->values.ptr[take->res] == f->values.ptr[v]) {
            opt_subst_set(&subst, take->res, v);
            dead[bi][pi] = dead[bi][ti] = true;
            any = true;
          }
          break;
        }
        if (opt_inst_uses(take, slot)) {
          break;
        }
        if (mir_op_info[take->op].effects != 0) {
          if (non_private == NULL) {
            non_private = sm_non_private_slots(&arena, f);
          }
          if (non_private[slot]) {
            break;
          }
        }
      }
    }
  }
  if (any) {
    opt_sweep_dead(f, (bool *const *)dead, &arena);
    opt_subst_apply(f, &subst);
  }
  ms_arena_free(&arena);
  return any;
}

/* ---- repeated map probes ---- */

static bool sb_is_map_probe(const MirModule *m, const MirInst *i) {
  const MirExtern *e = sm_extern_of(m, i);
  return e != NULL && mir_name_is(m, e->name, "msrt_map_get_ptr");
}

/* Whether `i` can insert into, remove from or move a map. `type.set` drops the field it replaces, not a map. */
static bool sb_clobbers(const MirInst *i) {
  return (mir_op_info[i->op].effects & (MIR_E_IO | MIR_E_OWNERSHIP | MIR_E_ALLOC)) != 0 && i->op != MOP_TypeSet;
}

typedef struct SbProbe {
  uint32_t ext;
  MirValue a0, a1, a2, key, value;
} SbProbe;

typedef struct SbProbes {
  SbProbe *v;
  uint32_t n, cap;
} SbProbes;

typedef struct SbProbeRun {
  MirModule *m;
  MirFunc *f;
  MsArena *arena;
  OptSubst subst;
  bool **removed;
  OptIdList slots_dropped;
  uint32_t *stamp;
  MirValue *key;
  uint32_t gen;
} SbProbeRun;

static SbProbes sb_probes_copy(MsArena *arena, const SbProbes *src) {
  SbProbes c = {0};
  if (src != NULL && src->n > 0) {
    c.v = MS_ARENA_NEW_ARRAY(arena, SbProbe, src->n);
    __builtin_memcpy(c.v, src->v, sizeof(SbProbe) * src->n);
    c.n = c.cap = src->n;
  }
  return c;
}

static bool sb_probes_get(const SbProbes *t, const SbProbe *key, MirValue *out) {
  for (uint32_t k = 0; k < t->n; k++) {
    const SbProbe *p = &t->v[k];
    if (p->ext == key->ext && p->a0 == key->a0 && p->a1 == key->a1 && p->a2 == key->a2 &&
        p->key == key->key) {
      *out = p->value;
      return true;
    }
  }
  return false;
}

static void sb_note_probe(SbProbeRun *run, SbProbes *table, uint32_t bi, uint32_t ii, const MirInst *inst) {
  MirValue a[4];
  for (uint32_t k = 0; k < 4; k++) {
    a[k] = opt_subst_resolve(&run->subst, inst->args[k]);
  }
  if (run->stamp[a[3]] != run->gen || inst->res == MIR_NONE) {
    return;
  }
  const SbProbe probe = {inst->imm.a, a[0], a[1], a[2], run->key[a[3]], inst->res};
  MirValue prev = 0;
  if (sb_probes_get(table, &probe, &prev)) {
    opt_subst_set(&run->subst, inst->res, prev);
    run->removed[bi][ii] = true;
    opt_id_push(run->arena, &run->slots_dropped, a[3]);
  } else {
    OPT_PUSH(run->arena, table->v, table->n, table->cap, SbProbe, probe);
  }
}

static void sb_probe_inst(SbProbeRun *run, SbProbes *table, uint32_t bi, uint32_t ii) {
  const MirInst *inst = &run->f->blocks.ptr[bi].insts.ptr[ii];
  if (sb_is_map_probe(run->m, inst) && inst->nargs == 4) {
    sb_note_probe(run, table, bi, ii, inst);
    return;
  }
  if (inst->op == MOP_Store || inst->op == MOP_Put || inst->op == MOP_Take) {
    run->stamp[inst->args[0]] = 0;
    if (inst->op == MOP_Store) {
      run->stamp[inst->args[0]] = run->gen;
      run->key[inst->args[0]] = opt_subst_resolve(&run->subst, inst->args[1]);
    }
  } else if (sb_clobbers(inst)) {
    table->n = 0;
    run->gen++;
  }
}

/* Reuses earlier `msrt_map_get_ptr` addresses for the same map and stored slot key when nothing between
 * can change the map's layout. Follows single-predecessor edges and resets at joins or clobbers. */
static bool sm_map_probes(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  const MirPreds preds = mir_preds(&arena, f);
  SbProbes **ends = MS_ARENA_NEW_ARRAY(&arena, SbProbes *, f->blocks.len);
  SbProbeRun run = {
    .m = m,
    .f = f,
    .arena = &arena,
    .subst = opt_subst_new(&arena, (uint32_t)f->values.len),
    .removed = opt_dead_flags(&arena, f),
    .stamp = MS_ARENA_NEW_ARRAY(&arena, uint32_t, f->values.len),
    .key = MS_ARENA_NEW_ARRAY(&arena, MirValue, f->values.len),
  };
  MirBlock *order = NULL;
  const uint32_t count = mir_rpo(&arena, f, &order);
  for (uint32_t k = 0; k < count; k++) {
    const uint32_t bi = order[k];
    const bool single = mir_preds_count(&preds, bi) == 1 && mir_pred(&preds, bi, 0) != bi;
    SbProbes *table = MS_ARENA_NEW(&arena, SbProbes);
    *table = sb_probes_copy(&arena, single ? ends[mir_pred(&preds, bi, 0)] : NULL);
    run.gen++;
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      sb_probe_inst(&run, table, bi, ii);
    }
    ends[bi] = table;
  }
  const bool removed_any = run.slots_dropped.n > 0 || run.subst.count > 0;
  if (removed_any) {
    uint32_t *uses = mir_use_counts(&arena, f);
    bool *dead_slot = MS_ARENA_NEW_ARRAY(&arena, bool, f->values.len);
    for (uint32_t k = 0; k < run.slots_dropped.n; k++) {
      dead_slot[run.slots_dropped.v[k]] = uses[run.slots_dropped.v[k]] == 2;
    }
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
        const bool slot_store = i->op == MOP_Store && dead_slot[i->args[0]];
        const bool slot_def = i->op == MOP_Slot && i->res != MIR_NONE && dead_slot[i->res];
        run.removed[bi][ii] |= slot_store || slot_def;
      }
    }
    opt_sweep_dead(f, (bool *const *)run.removed, &arena);
    opt_subst_apply(f, &run.subst);
  }
  ms_arena_free(&arena);
  return removed_any;
}

/* ---- dead owned constructors ---- */

static bool sd_constructor(const MirModule *m, const MirFunc *f, const MirInst *i) {
  MirMode mode;
  if (i->res == MIR_NONE || !mir_result_mode(m, f, i, &mode) || mode != MM_MOVE || i->nargs > SD_MAX_ARGS) {
    return false;
  }
  switch (i->op) {
  case MOP_AltNew: case MOP_TypeNew: case MOP_Clone: case MOP_ListNew: case MOP_ListLit: case MOP_OptSome:
    return true;
  case MOP_CallRt: {
    const MirExtern *e = sm_extern_of(m, i);
    return e != NULL && e->pure && e->fresh;
  }
  default:
    return false;
  }
}

typedef struct SdCtx {
  const MirModule *m;
  const MirFunc *f;
  bool *cand;
  MirBits owned;
  uint32_t remaining;
  bool have_owned, changed;
} SdCtx;

static void sd_clear(SdCtx *c, MirValue v) {
  if (c->cand[v]) {
    c->cand[v] = false;
    c->remaining--;
    c->changed = true;
  }
}

static void sd_term_use(void *context, MirValue v) { sd_clear(context, v); }

static void sd_sweep(SdCtx *c) {
  const MirFunc *f = c->f;
  for (uint32_t bi = 0; bi < f->blocks.len && c->remaining > 0; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *i = &b->insts.ptr[ii];
      if (i->nargs == 0) {
        continue;
      }
      if (i->nargs > SD_MAX_ARGS) {
        for (uint32_t k = 0; k < i->nargs; k++) {
          sd_clear(c, i->args[k]);
        }
        continue;
      }
      const bool self = i->res != MIR_NONE && c->cand[i->res];
      if (self) {
        if (!c->have_owned) {
          continue;
        }
        MirMode modes[SD_MAX_ARGS];
        mir_arg_modes(c->m, f, i, modes);
        for (uint32_t k = 0; k < i->nargs; k++) {
          const MirValue v = i->args[k];
          if ((i->op == MOP_Drop || i->op == MOP_AltRelease) && c->cand[v]) {
            continue;
          }
          if (modes[k] == MM_MOVE && !c->cand[v] && mir_bits_test(&c->owned, v)) {
            sd_clear(c, i->res);
            break;
          }
        }
      } else if (i->op != MOP_Drop && i->op != MOP_AltRelease) {
        for (uint32_t k = 0; k < i->nargs; k++) {
          sd_clear(c, i->args[k]);
        }
      }
    }
    mir_term_each_value(&b->term, sd_term_use, c);
  }
}

static bool sd_remove(const void *ctx, const MirInst *i) {
  const bool *cand = ctx;
  return ((i->op == MOP_Drop || i->op == MOP_AltRelease) && cand[i->args[0]]) ||
         (i->res != MIR_NONE && cand[i->res]);
}

/* Deletes owned constructors (and trees of them) consumed only by drops, `alt.release`, or other dead ctors. */
static bool sm_dead_owned(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  bool *cand = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)f->values.len + 1);
  uint32_t remaining = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (sd_constructor(m, f, i) && !cand[i->res]) {
        cand[i->res] = true;
        remaining++;
      }
    }
  }
  if (remaining == 0) {
    ms_arena_free(&arena);
    return false;
  }
  SdCtx c = {.m = m, .f = f, .cand = cand, .remaining = remaining};
  for (int pass = 0; pass < 2 && c.remaining > 0; pass++) {
    if (pass == 1) {
      c.owned = mir_owned_values(&arena, m, f, true);
      c.have_owned = true;
    }
    do {
      c.changed = false;
      sd_sweep(&c);
    } while (c.changed && c.remaining > 0);
  }
  const bool any = c.remaining > 0;
  if (any) {
    sm_remove_if(f, &arena, sd_remove, cand);
  }
  ms_arena_free(&arena);
  return any;
}

/* ---- dead code ---- */

static bool sm_dce(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  uint32_t *uses = mir_use_counts(&arena, f);
  uint64_t *removable = MS_ARENA_NEW_ARRAY(&arena, uint64_t, f->values.len); /* position + 1 */
  bool **dead = opt_dead_flags(&arena, f);
  uint32_t total = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    total += f->blocks.ptr[bi].insts.len;
  }
  MirValue *work = MS_ARENA_NEW_ARRAY(&arena, MirValue, (size_t)f->values.len + total + 1);
  uint32_t nwork = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
      if (inst->res == MIR_NONE) {
        continue;
      }
      const uint8_t e = mir_op_info[inst->op].effects;
      MirMode mode = MM_BORROW;
      const bool owned = mir_result_mode(m, f, inst, &mode) && mode == MM_MOVE;
      if ((e & (MIR_E_WRITES | MIR_E_FAULTS | MIR_E_IO | MIR_E_OWNERSHIP)) == 0 && !owned) {
        removable[inst->res] = (((uint64_t)bi << 32) | ii) + 1;
        if (uses[inst->res] == 0) {
          work[nwork++] = inst->res;
        }
      }
    }
  }
  bool changed = false;
  while (nwork > 0) {
    const MirValue r = work[--nwork];
    if (removable[r] == 0) {
      continue;
    }
    const uint32_t bi = (uint32_t)((removable[r] - 1) >> 32), ii = (uint32_t)(removable[r] - 1);
    dead[bi][ii] = true;
    changed = true;
    const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
    for (uint32_t k = 0; k < inst->nargs; k++) {
      if (--uses[inst->args[k]] == 0) {
        work[nwork++] = inst->args[k];
      }
    }
  }
  if (changed) {
    opt_sweep_dead(f, (bool *const *)dead, &arena);
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- driver ---- */

static bool sm_core_round(MirModule *m, MirFunc *f) {
  bool c = opt_simplify_fold(m, f);
  c |= opt_simplify_phis_func(m, f);
  c |= opt_simplify_branches(m, f);
  c |= opt_simplify_cse(m, f);
  c |= sm_dce(m, f);
  return c;
}

enum {
  SM_ALTS = 1u << 0,
  SM_SHIELDS = 1u << 1,
  SM_PUT_TAKES = 1u << 2,
  SM_PROBES = 1u << 3,
  SM_DEAD_OWNED = 1u << 4,
};

static uint32_t sm_present(const MirModule *m, const MirFunc *f) {
  uint32_t mask = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *i = &b->insts.ptr[ii];
      switch ((MirOp)i->op) {
      case MOP_AltNew: mask |= SM_ALTS | SM_DEAD_OWNED; break;
      case MOP_Put: mask |= SM_PUT_TAKES; break;
      case MOP_TypeNew: case MOP_Clone: case MOP_ListNew: case MOP_ListLit: case MOP_OptSome:
        mask |= SM_DEAD_OWNED;
        break;
      case MOP_CallRt: {
        const MirExtern *e = sm_extern_of(m, i);
        if (e != NULL) {
          if (e->role == MR_SHIELD_ENTER) { mask |= SM_SHIELDS; }
          if (e->pure && e->fresh) { mask |= SM_DEAD_OWNED; }
          if (mir_name_is(m, e->name, "msrt_map_get_ptr")) { mask |= SM_PROBES; }
        }
        break;
      }
      default:
        break;
      }
    }
  }
  return mask;
}

static bool sm_run_pattern(uint32_t kind, MirModule *m, MirFunc *f) {
  switch (kind) {
  case SM_ALTS: return sm_known_alts(m, f);
  case SM_SHIELDS: return sm_shields(m, f);
  case SM_PUT_TAKES: return sm_put_takes(f);
  case SM_PROBES: return sm_map_probes(m, f);
  default: return sm_dead_owned(m, f);
  }
}

static bool sm_pattern_round(MirModule *m, MirFunc *f) {
  static const uint32_t order[] = {SM_ALTS, SM_SHIELDS, SM_PUT_TAKES, SM_PROBES, SM_DEAD_OWNED};
  uint32_t mask = sm_present(m, f);
  bool c = false;
  for (size_t k = 0; k < sizeof order / sizeof order[0]; k++) {
    if ((mask & order[k]) != 0 && sm_run_pattern(order[k], m, f)) {
      c = true;
      mask = sm_present(m, f);
    }
  }
  return c;
}

bool opt_simplify_func(MirModule *m, MirFunc *f) {
  bool any = false;
  for (uint32_t round = 0; round < 24; round++) {
    uint32_t inner = 0;
    while (inner++ < 24 && sm_core_round(m, f)) {
      any = true;
    }
    if (!sm_pattern_round(m, f)) {
      break;
    }
    any = true;
  }
  return any;
}

static bool simplify_one(MirModule *view, MirFunc *f, void *context) {
  (void)context;
  return opt_simplify_func(view, f);
}

bool opt_simplify(MirModule *m) {
  return opt_for_each_func(m, simplify_one, NULL);
}
