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

typedef struct LuVal {
  LuList uses, term_uses, pending_blocks;
  bool slot;
  uint32_t fam_gen;
} LuVal;

typedef struct LuBlk {
  bool *removed;
  LuPending pending;
  LuList preds;
  uint32_t lid_gen, lid, drop_gen, drop_at, cons_gen, cons_at;
} LuBlk;

typedef struct LuCtx {
  MirModule *m;
  MirFunc *f;
  MsArena *arena;
  MirMode *modes;
  uint32_t nvcap, nbcap, gen;
  LuVal *val;
  LuBlk *blk;
} LuCtx;

typedef struct LuFamily {
  MsArena *arena;
  MirValue *v, *work;
  uint32_t n, vcap, nwork, wcap;
} LuFamily;

typedef struct LuPlace {
  uint32_t block;
  LuPos pos;
} LuPlace;

typedef struct LuRegBlk {
  LuPos end, lo, last;
  bool any, has_last;
} LuRegBlk;

typedef struct LuRegion {
  uint32_t nb, *order;
  LuRegBlk *rb;
} LuRegion;

enum { LU_LIVE_IN = 1, LU_LIVE_OUT = 2, LU_OWNED_IN = 4, LU_OWNED_OUT = 8, LU_CONSUMED = 16 };

typedef struct LuRun {
  LuCtx *x;
  MsArena *ca;
  MirValue v;
  uint32_t db, di, nexisting, dl;
  LuFamily fam;
  uint64_t *existing;
  LuRegion r;
  uint8_t *st;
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
static inline bool lu_live(const LuCtx *x, uint32_t bi, uint32_t ii) { return !x->blk[bi].removed[ii]; }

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
    x->val = lu_regrow(x->arena, x->val, x->nvcap, cap, sizeof(LuVal));
    x->nvcap = cap;
  }
  if (f->blocks.len > x->nbcap) {
    const uint32_t cap = (uint32_t)(f->blocks.len + f->blocks.len / 2 + 8);
    x->blk = lu_regrow(x->arena, x->blk, x->nbcap, cap, sizeof(LuBlk));
    x->nbcap = cap;
  }
}

static void lu_index(LuCtx *x) {
  MirFunc *f = x->f;
  uint32_t maxargs = 1;
  lu_fit(x);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    x->blk[bi].removed = MS_ARENA_NEW_ARRAY(x->arena, bool, (size_t)b->insts.len + 1);
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *inst = &b->insts.ptr[ii];
      maxargs = inst->nargs > maxargs ? inst->nargs : maxargs;
      if (inst->op == MOP_Slot && inst->res != MIR_NONE) {
        x->val[inst->res].slot = true;
      }
      for (uint32_t k = 0; k < inst->nargs; k++) {
        lu_push(x->arena, &x->val[inst->args[k]].uses, ((uint64_t)bi << 32) | ii);
      }
    }
    const MirTerm *t = &b->term;
    if ((t->kind == MT_RET || t->kind == MT_CONDBR || t->kind == MT_SWITCH) && t->value != MIR_NONE) {
      lu_push(x->arena, &x->val[t->value].term_uses, bi);
    }
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      const MirTarget *tg = mir_term_target_const(t, s);
      for (uint32_t a = 0; a < tg->nargs; a++) {
        lu_push(x->arena, &x->val[tg->args[a]].term_uses, bi);
      }
      lu_push(x->arena, &x->blk[tg->block].preds, bi);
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
  LuGroup *g = lu_group(x->arena, &x->blk[bi].pending, pos.idx);
  if (g->n == g->cap) {
    g->v = opt_grow(x->arena, g->v, g->n, &g->cap, sizeof(MirValue));
  }
  const uint32_t at = pos.after < g->n ? pos.after : g->n;
  __builtin_memmove(&g->v[at + 1], &g->v[at], sizeof(MirValue) * (g->n - at));
  g->v[at] = v;
  g->n++;
  if (!lu_has(&x->val[v].pending_blocks, bi)) {
    lu_push(x->arena, &x->val[v].pending_blocks, bi);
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
    const LuPending *p = &x->blk[bi].pending;
    bool any_removed = false;
    for (uint32_t k = 0; k < b->insts.len; k++) {
      any_removed |= x->blk[bi].removed[k];
    }
    if (p->n == 0 && !any_removed) {
      continue;
    }
    uint32_t total = (uint32_t)b->insts.len;
    for (uint32_t gi = 0; gi < p->n; gi++) {
      total += p->g[gi].n;
    }
    MirInst *out = MS_ARENA_NEW_ARRAY(x->arena, MirInst, total);
    /* A drop at the start of the function still follows its `depth.enter`, which stays first. */
    const uint32_t lead = bi == 0 ? mir_entry_insert_at(f) : 0;
    uint32_t n = 0, gi = 0;
    if (lead != 0) {
      out[n++] = b->insts.ptr[0];
    }
    for (; gi < p->n && p->g[gi].anchor <= lead; gi++) {
      for (uint32_t d = 0; d < p->g[gi].n; d++) {
        out[n++] = lu_drop_inst(m, p->g[gi].v[d], b->term_loc);
      }
    }
    for (uint32_t k = lead; k < b->insts.len; k++) {
      const MirInst inst = b->insts.ptr[k];
      if (!x->blk[bi].removed[k]) {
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

static inline bool lu_is_scalar(const MirModule *m, MirTy t) {
  return mir_ty_data(m, t)->kind == MK_VOID || mir_is_scalar(m, t);
}

static void lu_add(LuCtx *x, LuFamily *fam, MirValue r) {
  if (x->val[r].fam_gen == x->gen) {
    return;
  }
  x->val[r].fam_gen = x->gen;
  OPT_PUSH(fam->arena, fam->v, fam->n, fam->vcap, MirValue, r);
  OPT_PUSH(fam->arena, fam->work, fam->nwork, fam->wcap, MirValue, r);
}

static inline bool lu_store_view(const LuCtx *x, const MirInst *i, MirValue w) {
  return i->op == MOP_Store && i->nargs > 1 && i->args[1] == w && x->val[i->args[0]].slot;
}

static void lu_family_call(LuCtx *x, LuFamily *fam, const MirInst *i) {
  const MirModule *m = x->m;
  const MirFunc *f = x->f;
  const bool fresh = i->imm.tag == MI_EXT && m->externs.ptr[i->imm.a].fresh;
  if (!fresh) {
    for (uint32_t a = 0; a < i->nargs; a++) {
      if (x->val[i->args[a]].slot) {
        lu_add(x, fam, i->args[a]);
      }
    }
  }
  MirMode mode = MM_MOVE;
  const bool has_mode = mir_result_mode(m, f, i, &mode);
  const bool borrowed = (has_mode && mode == MM_BORROW && (mir_call_fn(i) || mir_call_method(i))) ||
                        mir_result_views(m, f, i);
  if (((mir_call_ext(i) && !fresh) || borrowed) && i->res != MIR_NONE &&
      !lu_is_scalar(m, f->values.ptr[i->res])) {
    lu_add(x, fam, i->res);
  }
  /* A function that returns an address returns one inside what its arguments are or point at. */
  if (mir_call_fn(i) && i->res != MIR_NONE && m->funcs.ptr[i->imm.a].ret == MIR_PTR) {
    lu_add(x, fam, i->res);
  }
}

/* The result is an address of, or inside, what the argument is or points at: a read through it is a use. */
static inline bool lu_address_of(const MirInst *i) {
  return i->op == MOP_PtrOf || i->op == MOP_PtrField || i->op == MOP_PtrAlt || i->op == MOP_PtrAdd;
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
    const LuVal *vw = &x->val[w];
    for (uint32_t k = 0; k < vw->uses.n; k++) {
      const uint32_t bi = lu_blk(vw->uses.v[k]), ii = lu_idx(vw->uses.v[k]);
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
      } else if (i->res != MIR_NONE && (!lu_is_scalar(m, f->values.ptr[i->res]) || lu_address_of(i))) {
        lu_add(x, fam, i->res);
      }
    }
    for (uint32_t k = 0; k < vw->term_uses.n; k++) {
      const MirTerm *t = &f->blocks.ptr[vw->term_uses.v[k]].term;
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
  lu_push(x->arena, &x->blk[nbk].preds, pred);
  for (uint32_t k = 0; k < x->blk[dest].preds.n; k++) {
    if (x->blk[dest].preds.v[k] == pred) {
      x->blk[dest].preds.v[k] = nbk;
      break;
    }
  }
  MirValue *fwd = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, np + 1);
  for (uint32_t k = 0; k < np; k++) {
    const MirValue val = mir_new_value(f, tys[k]);
    lu_fit(x);
    lu_push(x->arena, &x->val[val].term_uses, nbk);
    mir_block_param_list_push(&f->blocks.ptr[nbk].params, (MirBlockParam){val, modes[k]});
    fwd[k] = val;
  }
  MirBlockData *nb = &f->blocks.ptr[nbk];
  mir_inst_list_push(&nb->insts, lu_drop_inst(m, v, loc));
  x->blk[nbk].removed = MS_ARENA_NEW_ARRAY(x->arena, bool, 1);
  lu_push(x->arena, &x->val[v].uses, ((uint64_t)nbk << 32) | 0);
  opt_term_set_br(&nb->term, (MirTarget){dest, fwd, np});
  nb->term_loc = loc;
  mir_term_target(&f->blocks.ptr[pred].term, slot)->block = nbk;
}

/* ---- per-candidate region analysis ---- */

static inline uint32_t lu_local(const LuCtx *x, uint32_t b) {
  return x->blk[b].lid_gen == x->gen ? x->blk[b].lid : MIR_NONE;
}

static inline bool lu_ret_of(const MirFunc *f, uint32_t bi, MirValue v) {
  return f->blocks.ptr[bi].term.kind == MT_RET && f->blocks.ptr[bi].term.value == v;
}

static void lu_note_use(LuRegion *r, uint32_t l, LuPos p) {
  LuRegBlk *rb = &r->rb[l];
  if (lu_cmp(p, rb->end) >= 0) {
    return;
  }
  rb->any = true;
  if (lu_cmp(p, rb->lo) >= 0 && (!rb->has_last || lu_cmp(p, rb->last) > 0)) {
    rb->last = p;
    rb->has_last = true;
  }
}

static bool lu_passes(const LuCtx *x, uint32_t bi) {
  const MirTerm *t = &x->f->blocks.ptr[bi].term;
  for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
    const MirTarget *tg = mir_term_target_const(t, s);
    for (uint32_t a = 0; a < tg->nargs; a++) {
      if (x->val[tg->args[a]].fam_gen == x->gen) {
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
    const LuList *u = &x->val[w].uses;
    for (uint32_t k = 0; k < u->n; k++) {
      const uint32_t bi = lu_blk(u->v[k]), ii = lu_idx(u->v[k]);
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
  const LuList *u = &x->val[v].uses;
  run->existing = MS_ARENA_NEW_ARRAY(run->ca, uint64_t, u->n + 1);
  for (uint32_t k = 0; k < u->n; k++) {
    const uint32_t bi = lu_blk(u->v[k]), ii = lu_idx(u->v[k]);
    if (!lu_live(x, bi, ii)) {
      continue;
    }
    const MirInst *i = &x->f->blocks.ptr[bi].insts.ptr[ii];
    LuBlk *b = &x->blk[bi];
    if (i->op == MOP_Drop) {
      run->existing[run->nexisting++] = u->v[k];
      if (b->drop_gen != x->gen || ii < b->drop_at) {
        b->drop_gen = x->gen;
        b->drop_at = ii;
      }
      continue;
    }
    mir_arg_modes(x->m, x->f, i, x->modes);
    bool consumes = false;
    for (uint32_t a = 0; a < i->nargs; a++) {
      consumes |= i->args[a] == v && x->modes[a] == MM_MOVE;
    }
    if (consumes && (b->cons_gen != x->gen || ii < b->cons_at)) {
      b->cons_gen = x->gen;
      b->cons_at = ii;
    }
  }
}

static void lu_enter(LuRun *run, uint32_t *stack, uint32_t *nstack, uint32_t b) {
  LuCtx *x = run->x;
  if (x->blk[b].lid_gen != x->gen) {
    x->blk[b].lid_gen = x->gen;
    run->r.order[run->r.nb++] = b;
    stack[(*nstack)++] = b;
  }
}

static void lu_walk_region(LuRun *run) {
  LuCtx *x = run->x;
  const MirFunc *f = x->f;
  LuRegion *r = &run->r;
  r->order = MS_ARENA_NEW_ARRAY_UNINIT(run->ca, uint32_t, f->blocks.len + 1);
  uint32_t *stack = MS_ARENA_NEW_ARRAY_UNINIT(run->ca, uint32_t, f->blocks.len + 1), nstack = 0;
  r->order[r->nb++] = run->db;
  x->blk[run->db].lid_gen = x->gen;
  for (uint32_t fi = 0; fi < run->fam.n; fi++) {
    const LuVal *vw = &x->val[run->fam.v[fi]];
    for (uint32_t k = 0; k < vw->uses.n; k++) {
      const uint32_t bi = lu_blk(vw->uses.v[k]), ii = lu_idx(vw->uses.v[k]);
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (lu_live(x, bi, ii) && !(i->op == MOP_Drop && i->args[0] == run->v)) {
        lu_enter(run, stack, &nstack, bi);
      }
    }
    for (uint32_t k = 0; k < vw->pending_blocks.n; k++) {
      lu_enter(run, stack, &nstack, (uint32_t)vw->pending_blocks.v[k]);
    }
    for (uint32_t k = 0; k < vw->term_uses.n; k++) {
      lu_enter(run, stack, &nstack, (uint32_t)vw->term_uses.v[k]);
    }
  }
  while (nstack > 0) {
    const uint32_t b = stack[--nstack];
    const LuList *preds = &x->blk[b].preds;
    for (uint32_t k = 0; k < preds->n; k++) {
      const uint32_t p = (uint32_t)preds->v[k];
      if (p != run->db && x->blk[p].drop_gen != x->gen && x->blk[p].cons_gen != x->gen) {
        lu_enter(run, stack, &nstack, p);
      }
    }
  }
  ms_sort((uint8_t *)r->order, r->nb, sizeof(uint32_t), opt_cmp_u32, NULL);
  for (uint32_t l = 0; l < r->nb; l++) {
    x->blk[r->order[l]].lid = l;
  }
  run->dl = x->blk[run->db].lid;
}

static void lu_fill_uses(LuRun *run) {
  LuCtx *x = run->x;
  LuRegion *r = &run->r;
  const uint32_t nb = r->nb;
  r->rb = MS_ARENA_NEW_ARRAY(run->ca, LuRegBlk, nb);
  for (uint32_t l = 0; l < nb; l++) {
    const uint32_t bi = r->order[l];
    r->rb[l].end = x->blk[bi].drop_gen == x->gen ? lu_at(x->blk[bi].drop_at) : (LuPos){UINT64_MAX, UINT32_MAX};
    r->rb[l].lo = bi == run->db ? lu_at(run->di == MIR_NONE ? 0 : run->di + 1) : lu_start();
    r->rb[l].last = lu_start();
  }
  for (uint32_t fi = 0; fi < run->fam.n; fi++) {
    const MirValue w = run->fam.v[fi];
    const LuVal *vw = &x->val[w];
    for (uint32_t k = 0; k < vw->uses.n; k++) {
      const uint32_t bi = lu_blk(vw->uses.v[k]), ii = lu_idx(vw->uses.v[k]), l = lu_local(x, bi);
      if (!lu_live(x, bi, ii) || l == MIR_NONE) {
        continue;
      }
      const MirInst *i = &x->f->blocks.ptr[bi].insts.ptr[ii];
      if (!(i->op == MOP_Drop && i->args[0] == run->v)) {
        lu_note_use(r, l, lu_at(ii));
      }
    }
    for (uint32_t k = 0; k < vw->pending_blocks.n; k++) {
      const uint32_t bi = (uint32_t)vw->pending_blocks.v[k], l = lu_local(x, bi);
      const LuPending *p = &x->blk[bi].pending;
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
  run->st = MS_ARENA_NEW_ARRAY(run->ca, uint8_t, nb);
  for (bool again = true; again;) {
    again = false;
    for (uint32_t l = nb; l-- > 0;) {
      const uint32_t bi = run->r.order[l];
      bool out = false;
      if (x->blk[bi].drop_gen != x->gen) {
        out = lu_passes(x, bi);
        const MirTerm *t = &x->f->blocks.ptr[bi].term;
        for (uint32_t s = 0; s < mir_term_ntargets(t) && !out; s++) {
          const uint32_t sl = lu_local(x, mir_term_target_const(t, s)->block);
          out = sl != MIR_NONE && (run->st[sl] & LU_LIVE_IN) != 0;
        }
      }
      const bool inn = l != run->dl && (out || run->r.rb[l].any || lu_ret_of(x->f, bi, run->v));
      const uint8_t bits = (uint8_t)((inn ? LU_LIVE_IN : 0) | (out ? LU_LIVE_OUT : 0));
      if ((run->st[l] & (LU_LIVE_IN | LU_LIVE_OUT)) != bits) {
        run->st[l] = (uint8_t)((run->st[l] & ~(LU_LIVE_IN | LU_LIVE_OUT)) | bits);
        again = true;
      }
    }
  }
}

static void lu_ownership(LuRun *run) {
  const LuCtx *x = run->x;
  const uint32_t nb = run->r.nb;
  for (uint32_t l = 0; l < nb; l++) {
    const uint32_t bi = run->r.order[l];
    if (x->blk[bi].cons_gen == x->gen || lu_ret_of(x->f, bi, run->v)) {
      run->st[l] |= LU_CONSUMED;
    }
  }
  if (!(run->st[run->dl] & LU_CONSUMED) && x->blk[run->db].drop_gen != x->gen) {
    run->st[run->dl] |= LU_OWNED_OUT;
  }
  uint32_t *st = MS_ARENA_NEW_ARRAY(run->ca, uint32_t, (size_t)nb + 2), *fill = NULL;
  uint64_t *edge = NULL;
  for (uint32_t pass = 0; pass < 2; pass++) {
    for (uint32_t p = 0; p < nb; p++) {
      const MirTerm *t = &x->f->blocks.ptr[run->r.order[p]].term;
      for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
        const uint32_t sl = lu_local(x, mir_term_target_const(t, s)->block);
        if (sl == MIR_NONE) {
          continue;
        }
        if (pass == 0) {
          st[sl + 1]++;
        } else {
          edge[fill[sl]++] = ((uint64_t)p << 32) | s;
        }
      }
    }
    if (pass == 0) {
      fill = opt_csr_prefix(run->ca, st, nb);
      edge = MS_ARENA_NEW_ARRAY(run->ca, uint64_t, (size_t)st[nb] + 1);
    }
  }
  for (bool again = true; again;) {
    again = false;
    for (uint32_t l = 0; l < nb; l++) {
      bool inn = false;
      for (uint32_t k = st[l]; l != run->dl && !inn && k < st[l + 1]; k++) {
        const uint32_t p = lu_blk(edge[k]), si = lu_idx(edge[k]);
        inn = (run->st[p] & LU_OWNED_OUT) && !lu_edge_consumes(x->f, run->r.order[p], si, run->v);
      }
      const bool out =
          (inn || l == run->dl) && !(run->st[l] & LU_CONSUMED) && x->blk[run->r.order[l]].drop_gen != x->gen;
      const uint8_t bits = (uint8_t)((inn ? LU_OWNED_IN : 0) | (out ? LU_OWNED_OUT : 0));
      if ((run->st[l] & (LU_OWNED_IN | LU_OWNED_OUT)) != bits) {
        run->st[l] = (uint8_t)((run->st[l] & ~(LU_OWNED_IN | LU_OWNED_OUT)) | bits);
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
      if (!(l == run.dl || (run.st[l] & (LU_OWNED_IN | LU_LIVE_IN)) == (LU_OWNED_IN | LU_LIVE_IN)) ||
          (run.st[l] & LU_CONSUMED)) {
        continue;
      }
      if (!(run.st[l] & LU_LIVE_OUT)) {
        const uint8_t tk = x->f->blocks.ptr[bi].term.kind;
        if (tk != MT_FAULT && tk != MT_UNREACHABLE) {
          if (run.r.rb[l].has_last) {
            plan.place[plan.nplace++] = (LuPlace){bi, run.r.rb[l].last};
          } else if (bi == run.db) {
            plan.place[plan.nplace++] = (LuPlace){bi, run.di == MIR_NONE ? lu_start() : lu_at(run.di)};
          }
        }
        continue;
      }
      const MirTerm *t = &x->f->blocks.ptr[bi].term;
      for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
        const uint32_t sl = lu_local(x, mir_term_target_const(t, s)->block);
        if (!(sl != MIR_NONE && (run.st[sl] & LU_LIVE_IN)) && !lu_edge_consumes(x->f, bi, s, run.v)) {
          plan.edges[plan.nedges++] = ((uint64_t)bi << 32) | s;
        }
      }
    }
    for (uint32_t k = 0; k < run.nexisting; k++) {
      x->blk[lu_blk(run.existing[k])].removed[lu_idx(run.existing[k])] = true;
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
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
      if (inst->op == MOP_Drop) {
        dropped[inst->args[0]] = true;
      }
    }
  }
  LuCand *cands = NULL;
  uint32_t n = 0, cap = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t k = 0; k < b->params.len; k++) {
      const MirValue p = b->params.ptr[k].value;
      const MirTy t = f->values.ptr[p];
      if (b->params.ptr[k].mode == MM_MOVE && dropped[p] && mir_is_plain_memory(m, t, false) && mir_needs_drop(m, t)) {
        OPT_PUSH(&arena, cands, n, cap, LuCand, ((LuCand){p, bi, MIR_NONE}));
      }
    }
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *inst = &b->insts.ptr[ii];
      MirMode mode = MM_BORROW;
      if (inst->res == MIR_NONE || !dropped[inst->res] || !mir_result_mode(m, f, inst, &mode) || mode != MM_MOVE) {
        continue;
      }
      const MirTy t = f->values.ptr[inst->res];
      if (mir_is_plain_memory(m, t, false) && mir_needs_drop(m, t)) {
        OPT_PUSH(&arena, cands, n, cap, LuCand, ((LuCand){inst->res, bi, ii}));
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
