/* opt_lastuse.c: moves drops of plain-memory owned values directly behind their last family use. */
#include "compiler/opt/opt_internal.h"
#include "base/sort.h"

typedef struct LuList {
  uint64_t *v;
  uint32_t n, cap;
} LuList;

typedef struct LuPos {
  uint64_t idx;
  uint32_t after;
} LuPos;

typedef struct LuGroup {
  uint64_t anchor;
  MirValue *v;
  uint32_t n, cap;
} LuGroup;

typedef struct LuPending {
  LuGroup *g;
  uint32_t n, cap;
} LuPending;

typedef struct LuCtx {
  MirModule *m;
  MirFunc *f;
  MsArena *arena;
  MirMode *modes;
  uint32_t nvcap, nbcap;
  LuList *uses, *term_uses, *pending_blocks, *preds;
  bool *slots, **removed;
  LuPending *pending;
  uint32_t *fam_gen, *lid_gen, *lid, *drop_gen, *drop_at, *cons_gen, *cons_at;
  uint32_t *order_scratch, *stack_scratch;
  uint32_t gen;
} LuCtx;

typedef struct LuTermCtx {
  LuCtx *x;
  uint32_t block;
} LuTermCtx;

typedef struct LuFamily {
  MsArena *arena;
  MirValue *v, *work;
  uint32_t n, vcap, nwork, wcap;
} LuFamily;

typedef struct LuPlace {
  uint32_t block;
  LuPos pos;
} LuPlace;

typedef struct LuRegion {
  uint32_t nb, *order;
  LuPos *end, *lo, *last;
  bool *any, *has_last;
} LuRegion;

typedef struct LuRun {
  LuCtx *x;
  MsArena *ca;
  MirValue v;
  uint32_t db, di, nexisting, dl;
  LuFamily fam;
  uint64_t *existing;
  LuRegion r;
  bool *live_in, *live_out, *owned_in, *owned_out, *consumed;
} LuRun;

typedef struct LuPlan {
  LuPlace *place;
  uint64_t *edges;
  uint32_t nplace, nedges;
} LuPlan;

typedef struct LuCand {
  MirValue v;
  uint32_t block, inst;
} LuCand;

/* ---- arena arrays and positions ---- */

static void *lu_regrow(MsArena *a, void *old, uint32_t oldn, uint32_t newcap, size_t elem) {
  void *p = ms_arena_alloc_zeroed(a, elem * ((size_t)newcap + 1), 16);
  if (oldn > 0) {
    __builtin_memcpy(p, old, elem * oldn);
  }
  return p;
}

static inline LuPos lu_at(uint32_t i) { return (LuPos){(uint64_t)i + 1, 0}; }
static inline LuPos lu_start(void) { return (LuPos){0, 0}; }
static inline uint32_t lu_blk(uint64_t u) { return (uint32_t)(u >> 32); }
static inline uint32_t lu_idx(uint64_t u) { return (uint32_t)u; }
static inline bool lu_live(const LuCtx *x, uint32_t bi, uint32_t ii) { return !x->removed[bi][ii]; }

static int lu_cmp(LuPos a, LuPos b) {
  return a.idx != b.idx ? (a.idx < b.idx ? -1 : 1) : (a.after != b.after ? (a.after < b.after ? -1 : 1) : 0);
}

static void lu_push(MsArena *a, LuList *l, uint64_t x) { OPT_PUSH(a, l->v, l->n, l->cap, uint64_t, x); }

static bool lu_has(const LuList *l, uint64_t x) {
  for (uint32_t i = 0; i < l->n; i++) {
    if (l->v[i] == x) {
      return true;
    }
  }
  return false;
}

static void lu_fit(LuCtx *x) {
  const MirFunc *f = x->f;
  if (f->values.len > x->nvcap) {
    const uint32_t cap = (uint32_t)(f->values.len + f->values.len / 2 + 8);
    x->uses = lu_regrow(x->arena, x->uses, x->nvcap, cap, sizeof(LuList));
    x->term_uses = lu_regrow(x->arena, x->term_uses, x->nvcap, cap, sizeof(LuList));
    x->pending_blocks = lu_regrow(x->arena, x->pending_blocks, x->nvcap, cap, sizeof(LuList));
    x->slots = lu_regrow(x->arena, x->slots, x->nvcap, cap, sizeof(bool));
    x->fam_gen = lu_regrow(x->arena, x->fam_gen, x->nvcap, cap, sizeof(uint32_t));
    x->nvcap = cap;
  }
  if (f->blocks.len > x->nbcap) {
    const uint32_t cap = (uint32_t)(f->blocks.len + f->blocks.len / 2 + 8);
    x->removed = lu_regrow(x->arena, x->removed, x->nbcap, cap, sizeof(bool *));
    x->pending = lu_regrow(x->arena, x->pending, x->nbcap, cap, sizeof(LuPending));
    x->preds = lu_regrow(x->arena, x->preds, x->nbcap, cap, sizeof(LuList));
    x->lid_gen = lu_regrow(x->arena, x->lid_gen, x->nbcap, cap, sizeof(uint32_t));
    x->lid = lu_regrow(x->arena, x->lid, x->nbcap, cap, sizeof(uint32_t));
    x->drop_gen = lu_regrow(x->arena, x->drop_gen, x->nbcap, cap, sizeof(uint32_t));
    x->drop_at = lu_regrow(x->arena, x->drop_at, x->nbcap, cap, sizeof(uint32_t));
    x->cons_gen = lu_regrow(x->arena, x->cons_gen, x->nbcap, cap, sizeof(uint32_t));
    x->cons_at = lu_regrow(x->arena, x->cons_at, x->nbcap, cap, sizeof(uint32_t));
    x->order_scratch = lu_regrow(x->arena, x->order_scratch, x->nbcap, cap, sizeof(uint32_t));
    x->stack_scratch = lu_regrow(x->arena, x->stack_scratch, x->nbcap, cap, sizeof(uint32_t));
    x->nbcap = cap;
  }
}

static void lu_note_term_use(void *ctx, MirValue v) {
  LuTermCtx *t = ctx;
  lu_push(t->x->arena, &t->x->term_uses[v], t->block);
}

static void lu_index(LuCtx *x) {
  MirFunc *f = x->f;
  uint32_t maxargs = 1;
  lu_fit(x);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    x->removed[bi] = MS_ARENA_NEW_ARRAY(x->arena, bool, (size_t)b->insts.len + 1);
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *inst = &b->insts.ptr[ii];
      maxargs = inst->nargs > maxargs ? inst->nargs : maxargs;
      if (inst->op == MOP_Slot && inst->res != MIR_NONE) {
        x->slots[inst->res] = true;
      }
      for (uint32_t k = 0; k < inst->nargs; k++) {
        lu_push(x->arena, &x->uses[inst->args[k]], ((uint64_t)bi << 32) | ii);
      }
    }
    LuTermCtx tc = {x, bi};
    mir_term_each_value(&b->term, lu_note_term_use, &tc);
    for (uint32_t s = 0; s < mir_term_ntargets(&b->term); s++) {
      lu_push(x->arena, &x->preds[mir_term_target_const(&b->term, s)->block], bi);
    }
  }
  x->modes = MS_ARENA_NEW_ARRAY(x->arena, MirMode, maxargs);
}

static LuGroup *lu_group(MsArena *a, LuPending *p, uint64_t anchor) {
  uint32_t lo = 0, hi = p->n;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    if (p->g[mid].anchor < anchor) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  if (lo < p->n && p->g[lo].anchor == anchor) {
    return &p->g[lo];
  }
  if (p->n == p->cap) {
    p->g = opt_grow(a, p->g, p->n, &p->cap, sizeof(LuGroup));
  }
  __builtin_memmove(&p->g[lo + 1], &p->g[lo], sizeof(LuGroup) * (p->n - lo));
  p->g[lo] = (LuGroup){anchor, NULL, 0, 0};
  p->n++;
  return &p->g[lo];
}

static void lu_insert_pending(LuCtx *x, uint32_t bi, LuPos pos, MirValue v) {
  LuGroup *g = lu_group(x->arena, &x->pending[bi], pos.idx);
  if (g->n == g->cap) {
    g->v = opt_grow(x->arena, g->v, g->n, &g->cap, sizeof(MirValue));
  }
  const uint32_t at = pos.after < g->n ? pos.after : g->n;
  __builtin_memmove(&g->v[at + 1], &g->v[at], sizeof(MirValue) * (g->n - at));
  g->v[at] = v;
  g->n++;
  if (!lu_has(&x->pending_blocks[v], bi)) {
    lu_push(x->arena, &x->pending_blocks[v], bi);
  }
}

static MirInst lu_drop_inst(MirModule *m, MirValue v, MirLoc loc) {
  return opt_inst_make(m, MOP_Drop, &v, 1, mir_imm_none(), MIR_NONE, loc);
}

static void lu_apply(LuCtx *x) {
  MirModule *m = x->m;
  MirFunc *f = x->f;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    const LuPending *p = &x->pending[bi];
    bool any_removed = false;
    for (uint32_t k = 0; k < b->insts.len; k++) {
      any_removed |= x->removed[bi][k];
    }
    if (p->n == 0 && !any_removed) {
      continue;
    }
    uint32_t total = (uint32_t)b->insts.len;
    for (uint32_t gi = 0; gi < p->n; gi++) {
      total += p->g[gi].n;
    }
    MirInst *out = MS_ARENA_NEW_ARRAY(x->arena, MirInst, total);
    uint32_t n = 0, gi = 0;
    if (gi < p->n && p->g[gi].anchor == 0) {
      for (uint32_t d = 0; d < p->g[gi].n; d++) {
        out[n++] = lu_drop_inst(m, p->g[gi].v[d], b->term_loc);
      }
      gi++;
    }
    for (uint32_t k = 0; k < b->insts.len; k++) {
      const MirInst inst = b->insts.ptr[k];
      if (!x->removed[bi][k]) {
        out[n++] = inst;
      }
      if (gi < p->n && p->g[gi].anchor == (uint64_t)k + 1) {
        for (uint32_t d = 0; d < p->g[gi].n; d++) {
          out[n++] = lu_drop_inst(m, p->g[gi].v[d], inst.loc);
        }
        gi++;
      }
    }
    opt_block_set_insts(b, out, n);
  }
}

/* ---- classification and family ---- */

static bool lu_plain(const MirModule *m, MirTy t, uint32_t *seen, uint32_t gen) {
  const MirTyData *d = mir_ty_data(m, t);
  switch ((MirTyKind)d->kind) {
  case MK_VOID: case MK_BOOL: case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64: case MK_FLOAT:
  case MK_FLOAT32: case MK_STR: case MK_BYTES:
    return true;
  case MK_PTR: case MK_FN: case MK_IFACE:
    return false;
  case MK_LIST: case MK_OPT:
    return lu_plain(m, d->elem, seen, gen);
  case MK_OBJ:
    if (d->obj_class == MIR_OBJ_HANDLE) {
      return false;
    }
    for (uint32_t i = 0; i < d->nargs; i++) {
      if (!lu_plain(m, d->args[i], seen, gen)) {
        return false;
      }
    }
    return true;
  case MK_TYPE:
    if (seen[t] == gen) {
      return true;
    }
    seen[t] = gen;
    for (uint32_t i = 0; i < m->type_defs.ptr[d->id].nfields; i++) {
      if (!lu_plain(m, m->type_defs.ptr[d->id].fields[i].ty, seen, gen)) {
        return false;
      }
    }
    return true;
  case MK_ALT:
    if (seen[t] == gen) {
      return true;
    }
    seen[t] = gen;
    for (uint32_t c = 0; c < m->alts.ptr[d->id].ncases; c++) {
      for (uint32_t i = 0; i < m->alts.ptr[d->id].cases[c].nfields; i++) {
        if (!lu_plain(m, m->alts.ptr[d->id].cases[c].fields[i].ty, seen, gen)) {
          return false;
        }
      }
    }
    return true;
  }
  return false;
}

static inline bool lu_is_scalar(const MirModule *m, MirTy t) {
  return mir_ty_data(m, t)->kind == MK_VOID || mir_is_scalar(m, t);
}

static void lu_add(LuCtx *x, LuFamily *fam, MirValue r) {
  if (x->fam_gen[r] == x->gen) {
    return;
  }
  x->fam_gen[r] = x->gen;
  OPT_PUSH(fam->arena, fam->v, fam->n, fam->vcap, MirValue, r);
  OPT_PUSH(fam->arena, fam->work, fam->nwork, fam->wcap, MirValue, r);
}

static inline bool lu_store_view(const LuCtx *x, const MirInst *i, MirValue w) {
  return i->op == MOP_Store && i->nargs > 1 && i->args[1] == w && x->slots[i->args[0]];
}

static void lu_family_call(LuCtx *x, LuFamily *fam, const MirInst *i) {
  const MirModule *m = x->m;
  const MirFunc *f = x->f;
  const bool fresh = i->imm.tag == MI_EXT && m->externs.ptr[i->imm.a].fresh;
  if (!fresh) {
    for (uint32_t a = 0; a < i->nargs; a++) {
      if (x->slots[i->args[a]]) {
        lu_add(x, fam, i->args[a]);
      }
    }
  }
  MirMode mode = MM_MOVE;
  const bool has_mode = mir_result_mode(m, f, i, &mode);
  const bool borrowed = (has_mode && mode == MM_BORROW && (i->op == MOP_Call || i->op == MOP_CallMethod)) ||
                        mir_result_views(m, f, i);
  if (((i->op == MOP_CallRt && !fresh) || borrowed) && i->res != MIR_NONE &&
      !lu_is_scalar(m, f->values.ptr[i->res])) {
    lu_add(x, fam, i->res);
  }
}

static void lu_family(LuCtx *x, MsArena *ca, LuFamily *fam, MirValue v, uint32_t param_of) {
  const MirModule *m = x->m;
  const MirFunc *f = x->f;
  *fam = (LuFamily){.arena = ca};
  lu_add(x, fam, v);
  if (param_of != MIR_NONE) {
    const MirBlockData *pb = &f->blocks.ptr[param_of];
    for (uint32_t k = 0; k < pb->params.len; k++) {
      const MirValue pv = pb->params.ptr[k].value;
      if (pv != v && !lu_is_scalar(m, f->values.ptr[pv])) {
        lu_add(x, fam, pv);
      }
    }
  }
  while (fam->nwork > 0) {
    const MirValue w = fam->work[--fam->nwork];
    for (uint32_t k = 0; k < x->uses[w].n; k++) {
      const uint32_t bi = lu_blk(x->uses[w].v[k]), ii = lu_idx(x->uses[w].v[k]);
      if (!lu_live(x, bi, ii)) {
        continue;
      }
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (i->op == MOP_Drop || i->op == MOP_Clone) {
        continue;
      }
      if (mir_op_is_call(i->op)) {
        lu_family_call(x, fam, i);
      } else if (lu_store_view(x, i, w)) {
        lu_add(x, fam, i->args[0]);
      } else if (i->res != MIR_NONE && !lu_is_scalar(m, f->values.ptr[i->res])) {
        lu_add(x, fam, i->res);
      }
    }
    for (uint32_t k = 0; k < x->term_uses[w].n; k++) {
      const MirTerm *t = &f->blocks.ptr[x->term_uses[w].v[k]].term;
      for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
        const MirTarget *tg = mir_term_target_const(t, s);
        for (uint32_t a = 0; a < tg->nargs; a++) {
          if (tg->args[a] == w) {
            lu_add(x, fam, f->blocks.ptr[tg->block].params.ptr[a].value);
          }
        }
      }
    }
  }
}

/* ---- edges ---- */

static bool lu_edge_consumes(const MirFunc *f, uint32_t bi, uint32_t slot, MirValue v) {
  const MirTarget *tg = mir_term_target_const(&f->blocks.ptr[bi].term, slot);
  for (uint32_t k = 0; k < tg->nargs; k++) {
    if (tg->args[k] == v && f->blocks.ptr[tg->block].params.ptr[k].mode == MM_MOVE) {
      return true;
    }
  }
  return false;
}

static void lu_add_edge(LuCtx *x, MirValue v, uint32_t pred, uint32_t slot) {
  MirModule *m = x->m;
  MirFunc *f = x->f;
  const MirBlock dest = mir_term_target(&f->blocks.ptr[pred].term, slot)->block;
  const MirLoc loc = f->blocks.ptr[pred].term_loc;
  const uint32_t np = (uint32_t)f->blocks.ptr[dest].params.len;
  MirTy *tys = MS_ARENA_NEW_ARRAY(x->arena, MirTy, np + 1);
  uint8_t *modes = MS_ARENA_NEW_ARRAY(x->arena, uint8_t, np + 1);
  for (uint32_t k = 0; k < np; k++) {
    tys[k] = f->values.ptr[f->blocks.ptr[dest].params.ptr[k].value];
    modes[k] = f->blocks.ptr[dest].params.ptr[k].mode;
  }
  const MirBlock nbk = mir_new_block(f);
  lu_fit(x);
  lu_push(x->arena, &x->preds[nbk], pred);
  for (uint32_t k = 0; k < x->preds[dest].n; k++) {
    if (x->preds[dest].v[k] == pred) {
      x->preds[dest].v[k] = nbk;
      break;
    }
  }
  MirValue *fwd = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, np + 1);
  for (uint32_t k = 0; k < np; k++) {
    const MirValue val = mir_new_value(f, tys[k]);
    lu_fit(x);
    lu_push(x->arena, &x->term_uses[val], nbk);
    mir_block_param_list_push(&f->blocks.ptr[nbk].params, (MirBlockParam){val, modes[k]});
    fwd[k] = val;
  }
  MirBlockData *nb = &f->blocks.ptr[nbk];
  mir_inst_list_push(&nb->insts, lu_drop_inst(m, v, loc));
  x->removed[nbk] = MS_ARENA_NEW_ARRAY(x->arena, bool, 1);
  lu_push(x->arena, &x->uses[v], ((uint64_t)nbk << 32) | 0);
  opt_term_set_br(&nb->term, (MirTarget){dest, fwd, np});
  nb->term_loc = loc;
  mir_term_target(&f->blocks.ptr[pred].term, slot)->block = nbk;
}

/* ---- per-candidate region analysis ---- */

static int64_t lu_cmp_u32(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const uint32_t x = *(const uint32_t *)(const void *)a, y = *(const uint32_t *)(const void *)b;
  return (x > y) - (x < y);
}

static inline uint32_t lu_local(const LuCtx *x, uint32_t b) { return x->lid_gen[b] == x->gen ? x->lid[b] : MIR_NONE; }

static inline bool lu_ret_of(const MirFunc *f, uint32_t bi, MirValue v) {
  return f->blocks.ptr[bi].term.kind == MT_RET && f->blocks.ptr[bi].term.value == v;
}

static void lu_note_use(LuRegion *r, uint32_t l, LuPos p) {
  if (lu_cmp(p, r->end[l]) >= 0) {
    return;
  }
  r->any[l] = true;
  if (lu_cmp(p, r->lo[l]) >= 0 && (!r->has_last[l] || lu_cmp(p, r->last[l]) > 0)) {
    r->last[l] = p;
    r->has_last[l] = true;
  }
}

static bool lu_passes(const LuCtx *x, uint32_t bi) {
  const MirTerm *t = &x->f->blocks.ptr[bi].term;
  for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
    const MirTarget *tg = mir_term_target_const(t, s);
    for (uint32_t a = 0; a < tg->nargs; a++) {
      if (x->fam_gen[tg->args[a]] == x->gen) {
        return true;
      }
    }
  }
  return false;
}

static bool lu_leaks(const LuRun *run) {
  const LuCtx *x = run->x;
  for (uint32_t fi = 0; fi < run->fam.n; fi++) {
    const MirValue w = run->fam.v[fi];
    for (uint32_t k = 0; k < x->uses[w].n; k++) {
      const uint32_t bi = lu_blk(x->uses[w].v[k]), ii = lu_idx(x->uses[w].v[k]);
      if (!lu_live(x, bi, ii)) {
        continue;
      }
      const MirInst *i = &x->f->blocks.ptr[bi].insts.ptr[ii];
      if (i->op == MOP_Store || i->op == MOP_Put) {
        if ((w == run->v || !lu_store_view(x, i, w)) && i->nargs > 1 && i->args[1] == w &&
            (w != run->v || i->op == MOP_Store)) {
          return true;
        }
      } else if (i->op == MOP_DropIf || i->op == MOP_ClosureNew || i->op == MOP_IfaceNew) {
        return true;
      }
    }
  }
  return false;
}

static void lu_scan_drops(LuRun *run) {
  LuCtx *x = run->x;
  const MirValue v = run->v;
  run->existing = MS_ARENA_NEW_ARRAY(run->ca, uint64_t, x->uses[v].n + 1);
  for (uint32_t k = 0; k < x->uses[v].n; k++) {
    const uint32_t bi = lu_blk(x->uses[v].v[k]), ii = lu_idx(x->uses[v].v[k]);
    if (!lu_live(x, bi, ii)) {
      continue;
    }
    const MirInst *i = &x->f->blocks.ptr[bi].insts.ptr[ii];
    if (i->op == MOP_Drop) {
      run->existing[run->nexisting++] = x->uses[v].v[k];
      if (x->drop_gen[bi] != x->gen || ii < x->drop_at[bi]) {
        x->drop_gen[bi] = x->gen;
        x->drop_at[bi] = ii;
      }
      continue;
    }
    mir_arg_modes(x->m, x->f, i, x->modes);
    bool consumes = false;
    for (uint32_t a = 0; a < i->nargs; a++) {
      consumes |= i->args[a] == v && x->modes[a] == MM_MOVE;
    }
    if (consumes && (x->cons_gen[bi] != x->gen || ii < x->cons_at[bi])) {
      x->cons_gen[bi] = x->gen;
      x->cons_at[bi] = ii;
    }
  }
}

static void lu_enter(LuRun *run, uint32_t *stack, uint32_t *nstack, uint32_t b) {
  LuCtx *x = run->x;
  if (x->lid_gen[b] != x->gen) {
    x->lid_gen[b] = x->gen;
    run->r.order[run->r.nb++] = b;
    stack[(*nstack)++] = b;
  }
}

static void lu_walk_region(LuRun *run) {
  LuCtx *x = run->x;
  const MirFunc *f = x->f;
  LuRegion *r = &run->r;
  r->order = x->order_scratch;
  uint32_t *stack = x->stack_scratch, nstack = 0;
  r->order[r->nb++] = run->db;
  x->lid_gen[run->db] = x->gen;
  for (uint32_t fi = 0; fi < run->fam.n; fi++) {
    const MirValue w = run->fam.v[fi];
    for (uint32_t k = 0; k < x->uses[w].n; k++) {
      const uint32_t bi = lu_blk(x->uses[w].v[k]), ii = lu_idx(x->uses[w].v[k]);
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (lu_live(x, bi, ii) && !(i->op == MOP_Drop && i->args[0] == run->v)) {
        lu_enter(run, stack, &nstack, bi);
      }
    }
    for (uint32_t k = 0; k < x->pending_blocks[w].n; k++) {
      lu_enter(run, stack, &nstack, (uint32_t)x->pending_blocks[w].v[k]);
    }
    for (uint32_t k = 0; k < x->term_uses[w].n; k++) {
      lu_enter(run, stack, &nstack, (uint32_t)x->term_uses[w].v[k]);
    }
  }
  while (nstack > 0) {
    const uint32_t b = stack[--nstack];
    for (uint32_t k = 0; k < x->preds[b].n; k++) {
      const uint32_t p = (uint32_t)x->preds[b].v[k];
      if (p != run->db && x->drop_gen[p] != x->gen && x->cons_gen[p] != x->gen) {
        lu_enter(run, stack, &nstack, p);
      }
    }
  }
  ms_sort((uint8_t *)r->order, r->nb, sizeof(uint32_t), lu_cmp_u32, NULL);
  for (uint32_t l = 0; l < r->nb; l++) {
    x->lid[r->order[l]] = l;
  }
  run->dl = x->lid[run->db];
}

static void lu_fill_uses(LuRun *run) {
  LuCtx *x = run->x;
  LuRegion *r = &run->r;
  const uint32_t nb = r->nb;
  r->end = MS_ARENA_NEW_ARRAY(run->ca, LuPos, nb);
  r->lo = MS_ARENA_NEW_ARRAY(run->ca, LuPos, nb);
  r->last = MS_ARENA_NEW_ARRAY(run->ca, LuPos, nb);
  r->any = MS_ARENA_NEW_ARRAY(run->ca, bool, nb);
  r->has_last = MS_ARENA_NEW_ARRAY(run->ca, bool, nb);
  for (uint32_t l = 0; l < nb; l++) {
    const uint32_t bi = r->order[l];
    r->end[l] = x->drop_gen[bi] == x->gen ? lu_at(x->drop_at[bi]) : (LuPos){UINT64_MAX, UINT32_MAX};
    r->lo[l] = bi == run->db ? lu_at(run->di == MIR_NONE ? 0 : run->di + 1) : lu_start();
    r->last[l] = lu_start();
  }
  for (uint32_t fi = 0; fi < run->fam.n; fi++) {
    const MirValue w = run->fam.v[fi];
    for (uint32_t k = 0; k < x->uses[w].n; k++) {
      const uint32_t bi = lu_blk(x->uses[w].v[k]), ii = lu_idx(x->uses[w].v[k]), l = lu_local(x, bi);
      if (!lu_live(x, bi, ii) || l == MIR_NONE) {
        continue;
      }
      const MirInst *i = &x->f->blocks.ptr[bi].insts.ptr[ii];
      if (!(i->op == MOP_Drop && i->args[0] == run->v)) {
        lu_note_use(r, l, lu_at(ii));
      }
    }
    for (uint32_t k = 0; k < x->pending_blocks[w].n; k++) {
      const uint32_t bi = (uint32_t)x->pending_blocks[w].v[k], l = lu_local(x, bi);
      const LuPending *p = &x->pending[bi];
      for (uint32_t gi = 0; l != MIR_NONE && gi < p->n; gi++) {
        for (uint32_t d = 0; d < p->g[gi].n; d++) {
          if (p->g[gi].v[d] == w) {
            lu_note_use(r, l, (LuPos){p->g[gi].anchor, d + 1});
          }
        }
      }
    }
  }
}

static void lu_liveness(LuRun *run) {
  const LuCtx *x = run->x;
  const uint32_t nb = run->r.nb;
  run->live_in = MS_ARENA_NEW_ARRAY(run->ca, bool, nb);
  run->live_out = MS_ARENA_NEW_ARRAY(run->ca, bool, nb);
  for (bool again = true; again;) {
    again = false;
    for (uint32_t l = nb; l-- > 0;) {
      const uint32_t bi = run->r.order[l];
      bool out = false;
      if (x->drop_gen[bi] != x->gen) {
        out = lu_passes(x, bi);
        const MirTerm *t = &x->f->blocks.ptr[bi].term;
        for (uint32_t s = 0; s < mir_term_ntargets(t) && !out; s++) {
          const uint32_t sl = lu_local(x, mir_term_target_const(t, s)->block);
          out = sl != MIR_NONE && run->live_in[sl];
        }
      }
      const bool inn = l != run->dl && (out || run->r.any[l] || lu_ret_of(x->f, bi, run->v));
      if (out != run->live_out[l] || inn != run->live_in[l]) {
        run->live_out[l] = out;
        run->live_in[l] = inn;
        again = true;
      }
    }
  }
}

static void lu_ownership(LuRun *run) {
  const LuCtx *x = run->x;
  const uint32_t nb = run->r.nb;
  run->owned_in = MS_ARENA_NEW_ARRAY(run->ca, bool, nb);
  run->owned_out = MS_ARENA_NEW_ARRAY(run->ca, bool, nb);
  run->consumed = MS_ARENA_NEW_ARRAY(run->ca, bool, nb);
  for (uint32_t l = 0; l < nb; l++) {
    const uint32_t bi = run->r.order[l];
    run->consumed[l] = x->cons_gen[bi] == x->gen || lu_ret_of(x->f, bi, run->v);
  }
  run->owned_out[run->dl] = !run->consumed[run->dl] && x->drop_gen[run->db] != x->gen;
  uint32_t *st = MS_ARENA_NEW_ARRAY(run->ca, uint32_t, (size_t)nb + 2);
  for (uint32_t p = 0; p < nb; p++) {
    const MirTerm *t = &x->f->blocks.ptr[run->r.order[p]].term;
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      const uint32_t sl = lu_local(x, mir_term_target_const(t, s)->block);
      if (sl != MIR_NONE) {
        st[sl + 1]++;
      }
    }
  }
  for (uint32_t l = 0; l < nb; l++) {
    st[l + 1] += st[l];
  }
  uint32_t *fill = MS_ARENA_NEW_ARRAY(run->ca, uint32_t, (size_t)nb + 1);
  __builtin_memcpy(fill, st, sizeof(uint32_t) * nb);
  uint64_t *edge = MS_ARENA_NEW_ARRAY(run->ca, uint64_t, (size_t)st[nb] + 1);
  for (uint32_t p = 0; p < nb; p++) {
    const MirTerm *t = &x->f->blocks.ptr[run->r.order[p]].term;
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      const uint32_t sl = lu_local(x, mir_term_target_const(t, s)->block);
      if (sl != MIR_NONE) {
        edge[fill[sl]++] = ((uint64_t)p << 32) | s;
      }
    }
  }
  for (bool again = true; again;) {
    again = false;
    for (uint32_t l = 0; l < nb; l++) {
      bool inn = false;
      for (uint32_t k = st[l]; l != run->dl && !inn && k < st[l + 1]; k++) {
        const uint32_t p = lu_blk(edge[k]), si = lu_idx(edge[k]);
        inn = run->owned_out[p] && !lu_edge_consumes(x->f, run->r.order[p], si, run->v);
      }
      const bool out = (inn || l == run->dl) && !run->consumed[l] && x->drop_gen[run->r.order[l]] != x->gen;
      if (inn != run->owned_in[l] || out != run->owned_out[l]) {
        run->owned_in[l] = inn;
        run->owned_out[l] = out;
        again = true;
      }
    }
  }
}

static bool lu_candidate(LuCtx *x, MirValue v, uint32_t db, uint32_t di) {
  MsArena ca = ms_arena_new();
  LuRun run = {.x = x, .ca = &ca, .v = v, .db = db, .di = di};
  bool result = false;
  x->gen++;
  lu_fit(x);
  lu_family(x, &ca, &run.fam, v, di == MIR_NONE ? db : MIR_NONE);
  if (!lu_leaks(&run)) {
    lu_scan_drops(&run);
  }
  if (run.nexisting > 0) {
    lu_walk_region(&run);
    lu_fill_uses(&run);
    lu_liveness(&run);
    lu_ownership(&run);
    uint32_t total_succ = 0;
    for (uint32_t l = 0; l < run.r.nb; l++) {
      total_succ += mir_term_ntargets(&x->f->blocks.ptr[run.r.order[l]].term);
    }
    LuPlan plan = {MS_ARENA_NEW_ARRAY(&ca, LuPlace, (size_t)run.r.nb + 1),
                   MS_ARENA_NEW_ARRAY(&ca, uint64_t, (size_t)total_succ + 1), 0, 0};
    for (uint32_t l = 0; l < run.r.nb; l++) {
      const uint32_t bi = run.r.order[l];
      if (!(l == run.dl || (run.owned_in[l] && run.live_in[l])) || run.consumed[l]) {
        continue;
      }
      if (!run.live_out[l]) {
        const uint8_t tk = x->f->blocks.ptr[bi].term.kind;
        if (tk != MT_FAULT && tk != MT_UNREACHABLE) {
          if (run.r.has_last[l]) {
            plan.place[plan.nplace++] = (LuPlace){bi, run.r.last[l]};
          } else if (bi == run.db) {
            plan.place[plan.nplace++] = (LuPlace){bi, run.di == MIR_NONE ? lu_start() : lu_at(run.di)};
          }
        }
        continue;
      }
      const MirTerm *t = &x->f->blocks.ptr[bi].term;
      for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
        const uint32_t sl = lu_local(x, mir_term_target_const(t, s)->block);
        if (!(sl != MIR_NONE && run.live_in[sl]) && !lu_edge_consumes(x->f, bi, s, run.v)) {
          plan.edges[plan.nedges++] = ((uint64_t)bi << 32) | s;
        }
      }
    }
    for (uint32_t k = 0; k < run.nexisting; k++) {
      x->removed[lu_blk(run.existing[k])][lu_idx(run.existing[k])] = true;
    }
    for (uint32_t k = 0; k < plan.nplace; k++) {
      lu_insert_pending(x, plan.place[k].block, plan.place[k].pos, v);
    }
    for (uint32_t k = 0; k < plan.nedges; k++) {
      lu_add_edge(x, v, lu_blk(plan.edges[k]), lu_idx(plan.edges[k]));
    }
    result = true;
  }
  ms_arena_free(&ca);
  return result;
}

/* ---- public entry ---- */

bool opt_lastuse_func(MirModule *m, MirFunc *f) {
  if (f->blocks.len == 0) {
    return false;
  }
  MsArena arena = ms_arena_new();
  bool changed = false;
  bool *dropped = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)f->values.len + 1);
  uint32_t ncands = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
      if (inst->op == MOP_Drop) {
        dropped[inst->args[0]] = true;
      }
      ncands += inst->res != MIR_NONE;
    }
    ncands += f->blocks.ptr[bi].params.len;
  }
  LuCand *cands = MS_ARENA_NEW_ARRAY(&arena, LuCand, (size_t)ncands + 1);
  uint32_t *seen = MS_ARENA_NEW_ARRAY(&arena, uint32_t, (size_t)m->types.kinds.len + 1);
  uint32_t stamp = 0, n = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t k = 0; k < b->params.len; k++) {
      const MirValue p = b->params.ptr[k].value;
      const MirTy t = f->values.ptr[p];
      if (b->params.ptr[k].mode == MM_MOVE && dropped[p] && lu_plain(m, t, seen, ++stamp) && mir_needs_drop(m, t)) {
        cands[n++] = (LuCand){p, bi, MIR_NONE};
      }
    }
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *inst = &b->insts.ptr[ii];
      MirMode mode = MM_BORROW;
      if (inst->res == MIR_NONE || !dropped[inst->res] || !mir_result_mode(m, f, inst, &mode) || mode != MM_MOVE) {
        continue;
      }
      const MirTy t = f->values.ptr[inst->res];
      if (lu_plain(m, t, seen, ++stamp) && mir_needs_drop(m, t)) {
        cands[n++] = (LuCand){inst->res, bi, ii};
      }
    }
  }
  if (n > 0) {
    LuCtx x = {.m = m, .f = f, .arena = &arena};
    lu_index(&x);
    for (uint32_t k = n; k-- > 0;) {
      changed |= lu_candidate(&x, cands[k].v, cands[k].block, cands[k].inst);
    }
    lu_apply(&x);
  }
  ms_arena_free(&arena);
  return changed;
}

static bool lastuse_step(MirModule *view, MirFunc *f, void *context) {
  (void)context;
  return opt_lastuse_func(view, f);
}

bool opt_lastuse(MirModule *m) { return opt_for_each_func(m, lastuse_step, NULL); }
