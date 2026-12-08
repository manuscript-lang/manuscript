/* The `simplify` pass, repeated map probes. */
#include "compiler/opt/opt_simplify.h"

/* ---- repeated map probes ---- */

static bool sb_name_eq(const MirModule *m, MsName sym, const char *text) {
  const MsSpan s = ms_names_span(&m->names, sym);
  return ms_span_equal(s, ms_span_of_text(text));
}

/* The runtime function a call instruction names; NULL when it is not a runtime call. */
static const MirExtern *sb_extern_of(const MirModule *m, const MirInst *i) {
  return i->op == MOP_CallRt && i->imm.tag == MI_EXT ? &m->externs.ptr[i->imm.a] : NULL;
}

/* The runtime lookups that return the address of a map entry (or null). */
bool opt_simplify_is_map_probe(const MirModule *m, const MirInst *i) {
  const MirExtern *e = sb_extern_of(m, i);
  return e != NULL && sb_name_eq(m, e->name, "msrt_map_get_ptr");
}

/* Whether `i` can insert into, remove from or move a map. A type update drops the field it
 * replaces, never a map being probed. */
static bool sb_clobbers(const MirInst *i) {
  const uint8_t e = mir_op_info[i->op].effects;
  return (e & (MIR_E_IO | MIR_E_OWNERSHIP | MIR_E_ALLOC)) != 0 && i->op != MOP_TypeSet;
}

typedef struct SbProbe {
  uint32_t ext;
  MirValue a0, a1, a2, key, value;
} SbProbe;

/* The probes of one point in a block and the entry each found. */
typedef struct SbProbes {
  SbProbe *v;
  uint32_t n, cap;
} SbProbes;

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

static void sb_probes_add(MsArena *arena, SbProbes *t, SbProbe p) {
  if (t->n == t->cap) {
    const uint32_t cap = t->cap ? t->cap * 2 : 4;
    SbProbe *grown = MS_ARENA_NEW_ARRAY(arena, SbProbe, cap);
    if (t->n > 0) {
      __builtin_memcpy(grown, t->v, sizeof(SbProbe) * t->n);
    }
    t->v = grown;
    t->cap = cap;
  }
  t->v[t->n++] = p;
}

/* The value stored into each key slot of the block so far: a stamp per slot, valid while it equals
 * the current generation. */
typedef struct SbStored {
  uint32_t *stamp;
  MirValue *key;
  uint32_t gen;
} SbStored;

typedef struct SbProbeRun {
  MirModule *m;
  MirFunc *f;
  MsArena *arena;
  OptSubst subst;
  bool **removed;
  OptIdList slots_dropped;
  SbStored stored;
} SbProbeRun;

static void sb_stored_set(SbStored *s, MirValue slot, MirValue key) {
  s->stamp[slot] = s->gen;
  s->key[slot] = key;
}

static bool sb_stored_get(const SbStored *s, MirValue slot, MirValue *key) {
  if (s->stamp[slot] != s->gen) {
    return false;
  }
  *key = s->key[slot];
  return true;
}

/* A probe of a map seen before in the block, with the key it was stored under: reuse the earlier
 * address, or record this probe. */
static void sb_note_probe(SbProbeRun *run, SbProbes *table, uint32_t bi, uint32_t ii,
             const MirInst *inst) {
  MirValue a[4];
  for (uint32_t k = 0; k < 4; k++) {
    a[k] = opt_subst_resolve(&run->subst, inst->args[k]);
  }
  MirValue key = 0;
  if (!sb_stored_get(&run->stored, a[3], &key) || inst->res == MIR_NONE) {
    return;
  }
  const SbProbe probe = {inst->imm.a, a[0], a[1], a[2], key, inst->res};
  MirValue prev = 0;
  if (sb_probes_get(table, &probe, &prev)) {
    opt_subst_set(&run->subst, inst->res, prev);
    run->removed[bi][ii] = true;
    opt_id_push(run->arena, &run->slots_dropped, a[3]);
  } else {
    sb_probes_add(run->arena, table, probe);
  }
}

static void sb_probe_inst(SbProbeRun *run, SbProbes *table, uint32_t bi, uint32_t ii) {
  const MirInst *inst = &run->f->blocks.ptr[bi].insts.ptr[ii];
  if (opt_simplify_is_map_probe(run->m, inst) && inst->nargs == 4) {
    sb_note_probe(run, table, bi, ii, inst);
    return;
  }
  if (inst->op == MOP_Store || inst->op == MOP_Put || inst->op == MOP_Take) {
    run->stored.stamp[inst->args[0]] = 0;
    if (inst->op == MOP_Store) {
      sb_stored_set(&run->stored, inst->args[0],
             opt_subst_resolve(&run->subst, inst->args[1]));
    }
  } else if (sb_clobbers(inst)) {
    table->n = 0;
    run->stored.gen++;
  }
}

/* A probe of the same map for the same key, with nothing between that can change the map's
 * layout, finds the same entry: the later call reuses the earlier address. The key reaches the
 * runtime through a stack slot filled just before the call, so the key is the value stored there.
 * The table follows a block into its only successor (a fault branch or an `if` arm) and is dropped
 * at a join or loop header, and at any instruction that calls out, drops, clones or allocates. */
bool opt_simplify_map_probes(MirModule *m, MirFunc *f) {
  bool any = false;
  for (uint32_t bi = 0; bi < f->blocks.len && !any; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len && !any; ii++) {
      any = opt_simplify_is_map_probe(m, &f->blocks.ptr[bi].insts.ptr[ii]);
    }
  }
  if (!any) {
    return false;
  }
  MsArena arena = ms_arena_new();
  const MirPreds preds = mir_preds(&arena, f);
  SbProbes **ends = MS_ARENA_NEW_ARRAY(&arena, SbProbes *, f->blocks.len);
  SbProbeRun run = {.m = m, .f = f, .arena = &arena};
  run.subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  run.removed = opt_dead_flags(&arena, f);
  run.stored.stamp = MS_ARENA_NEW_ARRAY(&arena, uint32_t, f->values.len);
  run.stored.key = MS_ARENA_NEW_ARRAY(&arena, MirValue, f->values.len);
  MirBlock *order = NULL;
  const uint32_t count = mir_rpo(&arena, f, &order);
  bool removed_any = false;
  for (uint32_t k = 0; k < count; k++) {
    const uint32_t bi = order[k];
    const bool single = mir_preds_count(&preds, bi) == 1 && mir_pred(&preds, bi, 0) != bi;
    SbProbes *table = MS_ARENA_NEW(&arena, SbProbes);
    *table = sb_probes_copy(&arena, single ? ends[mir_pred(&preds, bi, 0)] : NULL);
    run.stored.gen++;
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      sb_probe_inst(&run, table, bi, ii);
    }
    ends[bi] = table;
  }
  removed_any = run.slots_dropped.n > 0 || run.subst.count > 0;
  if (removed_any) {
    /* The key slot of a removed probe is only filled and never read again: drop both. */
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

