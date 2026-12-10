/* range: list length-origin propagation and goal-directed bounds/wrap proofs. */
#include "compiler/opt/opt_range.h"

/* ---- length origins ---- */

#define RL_UNKNOWN UINT32_MAX
#define RL_MIXED (UINT32_MAX - 1)

typedef struct RlEdge {
  uint32_t from, to;
} RlEdge;

typedef struct RgLen {
  const MirModule *m;
  const MirFunc *f;
  MsArena *a;
  uint32_t nv, total;
  uint32_t *pair_base, *slot_base, *slot_nf;
  MirBits slots, candidates, escaped, flows;
  MirValue *loaded_from;
  uint32_t *first_read, *facts, *seeds;
  RlEdge *edges;
  uint32_t ne, cape, nseeds, cseeds;
  OptCache reads;
} RgLen;

static const MirTyData *rl_ty(const RgLen *c, MirValue v) { return mir_ty_data(c->m, c->f->values.ptr[v]); }

static bool rl_is_list(const RgLen *c, MirValue v) {
  const MirTyData *d = rl_ty(c, v);
  return d->kind == MK_LIST || (d->is_opt && mir_ty_data(c->m, d->elem)->kind == MK_LIST);
}

static const MirTypeDef *rl_def(const RgLen *c, MirValue v) {
  const MirTyData *d = rl_ty(c, v);
  return d->kind == MK_TYPE ? &c->m->type_defs.ptr[d->id] : NULL;
}

static bool rl_list_field(const RgLen *c, const MirTypeDef *def, uint32_t k) {
  return mir_ty_data(c->m, def->fields[k].ty)->kind == MK_LIST;
}

static uint32_t rl_nlistf(const RgLen *c, MirValue v) {
  const MirTypeDef *def = rl_def(c, v);
  uint32_t n = 0;
  for (uint32_t k = 0; def != NULL && k < def->nfields; k++) n += rl_list_field(c, def, k) ? 1u : 0u;
  return n;
}

static uint32_t rl_node(const RgLen *c, MirValue v, uint32_t k) {
  const MirTypeDef *def = rl_def(c, v);
  if (def == NULL) return k < c->slot_nf[v] ? c->slot_base[v] + k : MIR_NONE;
  if (k >= def->nfields || !rl_list_field(c, def, k)) return MIR_NONE;
  uint32_t rank = 0;
  for (uint32_t j = 0; j < k; j++) rank += rl_list_field(c, def, j) ? 1u : 0u;
  return c->pair_base[v] + rank;
}

static void rl_edge(RgLen *c, uint32_t from, uint32_t to) {
  if (from != MIR_NONE && to != MIR_NONE) {
    OPT_PUSH(c->a, c->edges, c->ne, c->cape, RlEdge, ((RlEdge){from, to}));
  }
}

static void rl_seed(RgLen *c, uint32_t node, uint32_t fact) {
  c->facts[node] = fact;
  OPT_PUSH(c->a, c->seeds, c->nseeds, c->cseeds, uint32_t, node);
}

static bool rl_whole_access(const MirInst *i) {
  return i->op == MOP_Load || i->op == MOP_Take || i->op == MOP_Put || i->op == MOP_Store;
}

static bool rl_last_read(const MirBlockData *b, uint32_t ii, MirValue a) {
  for (uint32_t j = ii + 1; j < b->insts.len; j++) {
    if (opt_inst_uses(&b->insts.ptr[j], a)) return false;
  }
  return true;
}

static void rl_slots(RgLen *c) {
  const MirFunc *f = c->f;
  for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) {
    mir_bits_set(&c->slots, f->blocks.ptr[0].params.ptr[p].value);
  }
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (i->op == MOP_Slot && i->res != MIR_NONE) mir_bits_set(&c->slots, i->res);
    }
  }
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if ((i->op == MOP_Load || i->op == MOP_Take) && i->res != MIR_NONE &&
          mir_bits_test(&c->slots, i->args[0]) && rl_nlistf(c, i->res) != 0) {
        mir_bits_set(&c->candidates, i->args[0]);
        c->loaded_from[i->res] = i->args[0];
      }
    }
  }
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    const bool returns = b->term.kind == MT_RET;
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *i = &b->insts.ptr[ii];
      for (uint32_t n = 0; n < i->nargs; n++) {
        const MirValue a = i->args[n];
        if (!mir_bits_test(&c->candidates, a) || (rl_whole_access(i) && n == 0)) continue;
        if (!(mir_call_fn(i) && returns && rl_last_read(b, ii, a))) mir_bits_set(&c->escaped, a);
      }
    }
    if (rg_term_has_val(&b->term) && mir_bits_test(&c->candidates, b->term.value)) {
      mir_bits_set(&c->escaped, b->term.value);
    }
    for (uint32_t t = 0; t < mir_term_ntargets(&b->term); t++) {
      const MirTarget *tg = mir_term_target_const(&b->term, t);
      for (uint32_t j = 0; j < tg->nargs; j++) {
        if (mir_bits_test(&c->candidates, tg->args[j])) mir_bits_set(&c->escaped, tg->args[j]);
      }
    }
  }
  for (uint32_t p = 0; p < c->nv; p++) {
    if (mir_bits_test(&c->escaped, p)) mir_bits_clear(&c->candidates, p);
  }
  for (uint32_t r = 0; r < c->nv; r++) {
    const MirValue p = c->loaded_from[r];
    const MirTypeDef *def = rl_def(c, r);
    if (p == MIR_NONE || !mir_bits_test(&c->candidates, p) || def == NULL) continue;
    for (uint32_t k = 0; k < def->nfields; k++) {
      if (rl_list_field(c, def, k) && c->slot_nf[p] < k + 1) c->slot_nf[p] = k + 1;
    }
  }
  for (uint32_t p = 0; p < c->nv; p++) { c->slot_base[p] = c->total; c->total += c->slot_nf[p]; }
}

static void rl_copy_fields(RgLen *c, MirValue from, MirValue to) {
  const MirTypeDef *def = rl_def(c, to);
  for (uint32_t k = 0; def != NULL && k < def->nfields; k++) rl_edge(c, rl_node(c, from, k), rl_node(c, to, k));
}

static void rl_inst(RgLen *c, const MirInst *i) {
  if ((i->op == MOP_Put || i->op == MOP_Store) && i->nargs >= 2 && mir_bits_test(&c->candidates, i->args[0])) {
    const MirTypeDef *def = rl_def(c, i->args[1]);
    for (uint32_t k = 0; def != NULL && k < def->nfields; k++) {
      rl_edge(c, rl_node(c, i->args[1], k), rl_node(c, i->args[0], k));
    }
    return;
  }
  const MirValue r = i->res;
  if (r == MIR_NONE) return;
  if ((i->op == MOP_Load || i->op == MOP_Take) && c->loaded_from[r] != MIR_NONE &&
      mir_bits_test(&c->candidates, c->loaded_from[r])) {
    mir_bits_set(&c->flows, r);
    rl_copy_fields(c, c->loaded_from[r], r);
    return;
  }
  if (i->op == MOP_TypeNew) {
    mir_bits_set(&c->flows, r);
    if (i->imm.tag != MI_TYPE) return;
    const MirTypeDef *def = &c->m->type_defs.ptr[i->imm.a];
    for (uint32_t k = 0; k < def->nfields && k < i->nargs; k++) {
      if (rl_list_field(c, def, k)) rl_edge(c, i->args[k], rl_node(c, r, k));
    }
  } else if (i->op == MOP_TypeSet) {
    mir_bits_set(&c->flows, r);
    if (i->imm.tag != MI_FIELD) return;
    const MirTypeDef *def = rl_def(c, r);
    for (uint32_t k = 0; def != NULL && k < def->nfields; k++) {
      const uint32_t to = rl_node(c, r, k);
      if (to != MIR_NONE) rl_edge(c, k == i->imm.b ? i->args[1] : rl_node(c, i->args[0], k), to);
    }
  } else if (i->op == MOP_Clone && rl_nlistf(c, r) != 0) {
    mir_bits_set(&c->flows, r);
    rl_copy_fields(c, i->args[0], r);
  } else if (i->op == MOP_TypeGet && rl_is_list(c, r)) {
    if (i->imm.tag != MI_FIELD) return;
    const uint32_t k = i->imm.b, node = rl_node(c, i->args[0], k);
    if (node != MIR_NONE && c->first_read[node] == MIR_NONE) c->first_read[node] = r;
    const MirValue p = c->loaded_from[i->args[0]];
    const uint32_t slot = p != MIR_NONE ? rl_node(c, p, k) : MIR_NONE;
    if (slot != MIR_NONE && c->first_read[slot] == MIR_NONE) c->first_read[slot] = r;
    rl_edge(c, node, r);
  } else if (rl_is_list(c, r) && i->nargs > 0) {
    const bool opt_flow = rl_ty(c, r)->is_opt || rl_ty(c, i->args[0])->is_opt;
    switch ((MirOp)i->op) {
    case MOP_AltNew: case MOP_AltView: case MOP_AltGet: case MOP_AltUnbox:
      if (opt_flow) { rl_edge(c, i->args[0], r); return; }
      break;
    case MOP_ListSetU: case MOP_MoveOut: case MOP_Clone: case MOP_Conv:
      rl_edge(c, i->args[0], r);
      return;
    default: break;
    }
    uint32_t origin = r;
    if ((i->op == MOP_ListGet || i->op == MOP_ListGetU) && i->nargs > 1) {
      const uint64_t key[2] = {i->args[0], i->args[1]};
      origin = opt_cache_get(&c->reads, key, 2);
      if (origin == MIR_NONE) {
        origin = r;
        opt_cache_put(c->a, &c->reads, key, 2, r);
      }
    }
    rl_seed(c, r, origin);
  }
}

static void rl_csr(MsArena *a, uint32_t total, const RlEdge *edges, uint32_t ne,
                   uint32_t **start, uint32_t **list, bool rev) {
  uint32_t *s = RG_ZNEW(a, uint32_t, (size_t)total + 2);
  for (uint32_t e = 0; e < ne; e++) s[(rev ? edges[e].to : edges[e].from) + 1]++;
  uint32_t *fill = opt_csr_prefix(a, s, total);
  uint32_t *l = RG_ZNEW(a, uint32_t, (size_t)ne + 1);
  for (uint32_t e = 0; e < ne; e++) {
    l[fill[rev ? edges[e].to : edges[e].from]++] = rev ? edges[e].from : edges[e].to;
  }
  *start = s;
  *list = l;
}

static uint32_t rl_join(uint32_t old, uint32_t incoming) {
  return old == RL_UNKNOWN ? incoming : (old == incoming ? old : RL_MIXED);
}

static void rl_propagate(RgLen *c, const uint32_t *ustart, const uint32_t *users, const uint32_t *sstart,
                         const uint32_t *sources, const uint32_t *seeded, const MirBits *pinned,
                         const uint32_t *params, uint32_t nparams, uint32_t *work) {
  __builtin_memcpy(c->facts, seeded, (size_t)c->total * sizeof *seeded);
  uint32_t nw = 0;
  for (uint32_t s = 0; s < c->nseeds; s++) work[nw++] = c->seeds[s];
  for (uint32_t i = 0; i < nparams; i++) {
    if (mir_bits_test(pinned, params[i])) { c->facts[params[i]] = params[i]; work[nw++] = params[i]; }
  }
  for (bool again = true; again;) {
    while (nw != 0) {
      const uint32_t v = work[--nw];
      for (uint32_t k = ustart[v]; k < ustart[v + 1]; k++) {
        const uint32_t u = users[k];
        if (u < c->nv && mir_bits_test(pinned, u)) continue;
        const uint32_t next = rl_join(c->facts[u], c->facts[v]);
        if (next != c->facts[u]) { c->facts[u] = next; work[nw++] = u; }
      }
    }
    again = false;
    for (uint32_t i = 0; i < nparams; i++) {
      const uint32_t p = params[i];
      for (uint32_t k = sstart[p]; c->facts[p] != RL_UNKNOWN && c->facts[p] != RL_MIXED &&
                                   !mir_bits_test(pinned, p) && k < sstart[p + 1];
           k++) {
        if (c->facts[sources[k]] == RL_UNKNOWN) {
          c->facts[p] = RL_MIXED;
          work[nw++] = p;
          again = true;
          break;
        }
      }
    }
  }
}

MirValue *rg_length_origins(MsArena *arena, const MirModule *m, const MirFunc *f) {
  MsArena scratch = ms_arena_new();
  RgLen c = {.m = m, .f = f, .a = &scratch, .nv = (uint32_t)f->values.len};
  c.total = c.nv;
  c.pair_base = RG_ZNEW(&scratch, uint32_t, c.nv);
  c.slot_base = RG_ZNEW(&scratch, uint32_t, c.nv);
  c.slot_nf = RG_ZNEW(&scratch, uint32_t, c.nv);
  c.loaded_from = opt_new_u32_none(&scratch, c.nv);
  for (uint32_t v = 0; v < c.nv; v++) {
    const uint32_t n = rl_nlistf(&c, v);
    c.pair_base[v] = n != 0 ? c.total : MIR_NONE;
    c.total += n;
  }
  c.slots = mir_bits_new(&scratch, c.nv);
  c.candidates = mir_bits_new(&scratch, c.nv);
  c.escaped = mir_bits_new(&scratch, c.nv);
  c.flows = mir_bits_new(&scratch, c.nv);
  rl_slots(&c);
  c.first_read = opt_new_u32_none(&scratch, c.total);
  c.facts = opt_new_u32_none(&scratch, c.total);
  for (uint32_t bi = 1; bi < f->blocks.len; bi++) {
    for (uint32_t p = 0; p < f->blocks.ptr[bi].params.len; p++) {
      mir_bits_set(&c.flows, f->blocks.ptr[bi].params.ptr[p].value);
    }
  }
  for (uint32_t p = 0; p < c.nv; p++) {
    if (mir_bits_test(&c.candidates, p)) mir_bits_set(&c.flows, p);
  }
  for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) {
    const MirValue v = f->blocks.ptr[0].params.ptr[p].value;
    if (rl_is_list(&c, v)) rl_seed(&c, v, v);
  }
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) rl_inst(&c, &f->blocks.ptr[bi].insts.ptr[ii]);
    const MirTerm *term = &f->blocks.ptr[bi].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirTarget *tg = mir_term_target_const(term, t);
      const MirBlockData *to = &f->blocks.ptr[tg->block];
      for (uint32_t j = 0; j < tg->nargs && j < to->params.len; j++) {
        const MirValue a = tg->args[j], p = to->params.ptr[j].value;
        if (rl_is_list(&c, p)) rl_edge(&c, a, p);
        rl_copy_fields(&c, a, p);
      }
    }
  }
  for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) {
    const MirValue q = f->blocks.ptr[0].params.ptr[p].value;
    for (uint32_t k = 0; mir_bits_test(&c.candidates, q) && k < c.slot_nf[q]; k++) {
      const uint32_t node = c.slot_base[q] + k;
      if (c.first_read[node] != MIR_NONE) rl_seed(&c, node, c.first_read[node]);
    }
  }
  for (uint32_t v = 0; v < c.nv; v++) {
    const MirTypeDef *def = rl_def(&c, v);
    for (uint32_t k = 0; def != NULL && !mir_bits_test(&c.flows, v) && k < def->nfields; k++) {
      const uint32_t node = rl_node(&c, v, k);
      if (node != MIR_NONE) rl_seed(&c, node, c.first_read[node] != MIR_NONE ? c.first_read[node] : v);
    }
  }
  uint32_t *ustart, *users, *sstart, *sources;
  rl_csr(&scratch, c.total, c.edges, c.ne, &ustart, &users, false);
  rl_csr(&scratch, c.total, c.edges, c.ne, &sstart, &sources, true);
  uint32_t *params = RG_ZNEW(&scratch, uint32_t, c.nv), nparams = 0;
  for (uint32_t bi = 1; bi < f->blocks.len; bi++) {
    for (uint32_t p = 0; p < f->blocks.ptr[bi].params.len; p++) {
      const MirValue v = f->blocks.ptr[bi].params.ptr[p].value;
      if (rl_is_list(&c, v)) params[nparams++] = v;
    }
  }
  uint32_t *seeded = RG_ZNEW(&scratch, uint32_t, c.total);
  if (c.total > 0) __builtin_memcpy(seeded, c.facts, (size_t)c.total * sizeof *seeded);
  uint32_t *work = RG_ZNEW(&scratch, uint32_t, (size_t)c.nseeds + (size_t)c.total * 3 + 8);
  MirBits pinned = mir_bits_new(&scratch, c.nv);
  for (uint32_t round = 0, npinned = 0; round < 6; round++) {
    rl_propagate(&c, ustart, users, sstart, sources, seeded, &pinned, params, nparams, work);
    const uint32_t before = npinned;
    MirBits now = mir_bits_new(&scratch, c.nv);
    for (uint32_t i = 0; i < nparams; i++) {
      const uint32_t p = params[i];
      for (uint32_t k = sstart[p]; c.facts[p] == RL_MIXED && k < sstart[p + 1]; k++) {
        if (c.facts[sources[k]] != RL_MIXED) { mir_bits_set(&now, p); break; }
      }
    }
    for (uint32_t i = 0; i < nparams; i++) {
      if (mir_bits_test(&now, params[i]) && !mir_bits_test(&pinned, params[i])) {
        mir_bits_set(&pinned, params[i]);
        npinned++;
      }
    }
    if (round == 5 || npinned == before) break;
  }
  MirValue *out = RG_ZNEW(arena, MirValue, c.nv + 1);
  for (uint32_t v = 0; v < c.nv; v++) {
    out[v] = c.facts[v] != RL_UNKNOWN && c.facts[v] != RL_MIXED ? c.facts[v] : v;
  }
  ms_arena_free(&scratch);
  return out;
}

/* ---- proof search ---- */

enum { RGP_FUEL = 200, RGP_ASSUMED = 256 };

typedef struct RgGoal {
  bool is_len;
  MirValue v;
} RgGoal;

typedef struct RgAssumed {
  MirValue v;
  RgGoal goal;
  RgWide d;
} RgAssumed;

typedef struct RgProof {
  RgFa *fa;
  uint32_t fuel, nassumed;
  RgAssumed assumed[RGP_ASSUMED];
} RgProof;

void rg_rel_known(const RgFa *fa, MirValue a, MirValue b, const RgEnv *env, bool *lt, bool *le) {
  *lt = false;
  *le = rg_same_value(fa, a, b);
  for (uint32_t i = 0; i < env->nrel; i++) {
    const RgRel *r = &env->rel[i];
    if (!r->uns && rg_same_value(fa, r->a, a) && rg_same_value(fa, r->b, b)) {
      *lt = *lt || r->strict;
      *le = true;
    }
  }
}

static bool rg_no_wrap(const RgFa *fa, const MirInst *d, const RgEnv *env) {
  if (mir_key(d) == MOP_IAddChk || mir_key(d) == MOP_ISubChk || mir_key(d) == MOP_IMulChk) return true;
  RgItv x, y;
  if (!rg_get(fa, d->args[0], env, &x) || !rg_get(fa, d->args[1], env, &y)) return false;
  RgWide lo, hi;
  if (mir_key(d) == MOP_IAdd || mir_key(d) == MOP_UAddChk) { lo = (RgWide)x.lo + y.lo; hi = (RgWide)x.hi + y.hi; }
  else if (mir_key(d) == MOP_ISub || mir_key(d) == MOP_USubChk) { lo = (RgWide)x.lo - y.hi; hi = (RgWide)x.hi - y.lo; }
  else if (mir_key(d) == MOP_IMul || mir_key(d) == MOP_UMulChk) rg_corners(RG_MUL, x, y, &lo, &hi);
  else return false;
  return rg_fits(lo, hi);
}

static bool rg_goal_matches(const RgFa *fa, MirValue v, RgGoal goal) {
  return goal.is_len ? fa->lenof[v] == goal.v : (v == goal.v || rg_same_value(fa, v, goal.v));
}

static bool rg_offset_of(const RgFa *fa, const MirInst *def, bool sub, MirValue *x, RgWide *c) {
  int64_t k = 0;
  if (rg_constant(fa, def->args[1], &k)) { *x = def->args[0]; *c = sub ? -(RgWide)k : (RgWide)k; return true; }
  if (!sub && rg_constant(fa, def->args[0], &k)) { *x = def->args[1]; *c = k; return true; }
  return false;
}

static void rg_normalize_goal(const RgFa *fa, RgGoal *goal, RgWide *d, const RgEnv *env) {
  for (int step = 0; step < 4 && !goal->is_len; step++) {
    goal->v = rg_unconv(fa, goal->v);
    const MirInst *def = rg_def_inst(fa, goal->v);
    MirValue x = 0;
    RgWide c = 0;
    const bool sub = def != NULL && (mir_key(def) == MOP_ISub || mir_key(def) == MOP_ISubChk || mir_key(def) == MOP_USubChk);
    if (def == NULL ||
        (mir_key(def) != MOP_IAdd && mir_key(def) != MOP_IAddChk && mir_key(def) != MOP_UAddChk && !sub) ||
        !rg_no_wrap(fa, def, env) || !rg_offset_of(fa, def, sub, &x, &c)) {
      return;
    }
    goal->v = x;
    *d += c;
  }
}

static bool rg_prove_le(RgProof *p, MirValue v, RgGoal goal, RgWide d, const RgEnv *env);

static void rg_carry_goal_facts(const RgFa *fa, RgGoal goal, uint32_t bi, const RgEnv *env, RgEnv *edge) {
  for (uint32_t i = 0; i < env->nent; i++) {
    const MirValue v = env->ent[i].v;
    if (!rg_goal_matches(fa, v, goal) || (fa->def_inst[v] == NULL && fa->param_blk[v] == MIR_NONE) ||
        fa->def_blk[v] == MIR_NONE) {
      continue;
    }
    if (mir_tree_dominates(&fa->dom, fa->def_blk[v], bi)) {
      rg_env_narrow(edge, v, env->ent[i].itv.lo, env->ent[i].itv.hi);
    }
  }
}

static bool rg_prove_param(RgProof *p, MirValue v, RgGoal goal, RgWide d, const RgEnv *env) {
  RgFa *fa = p->fa;
  const uint32_t bi = fa->param_blk[v];
  if (bi == MIR_NONE || fa->in_start[bi] == fa->in_start[bi + 1] || p->nassumed == RGP_ASSUMED) return false;
  const uint32_t pi = fa->param_idx[v];
  p->assumed[p->nassumed++] = (RgAssumed){v, goal, d};
  bool all = true;
  for (uint32_t k = fa->in_start[bi]; all && k < fa->in_start[bi + 1]; k++) {
    RgEnv edge = rg_edge_env(fa, rg_tmp(fa), &fa->in[k]);
    rg_carry_goal_facts(fa, goal, bi, env, &edge);
    all = rg_prove_le(p, fa->in[k].args[pi], goal, d, &edge);
  }
  p->nassumed--;
  return all;
}

static bool rg_lo_at_least(const RgFa *fa, MirValue v, int64_t least, const RgEnv *env) {
  RgItv i;
  return rg_get(fa, v, env, &i) && i.lo >= least;
}

static bool rg_prove_scaled(const RgFa *fa, const MirInst *def, RgGoal goal, RgWide d, const RgEnv *env) {
  int64_t c = 0;
  MirValue u = 0;
  if (rg_constant(fa, def->args[1], &c)) u = def->args[0];
  else if (rg_constant(fa, def->args[0], &c)) u = def->args[1];
  else return false;
  if (c < 1) return false;
  for (uint32_t i = 0; i < env->nrel; i++) {
    const RgRel *r = &env->rel[i];
    if (r->uns) continue;
    const MirInst *q = rg_def_inst(fa, r->b);
    int64_t qc = 0;
    if (!rg_same_value(fa, r->a, u) || q == NULL || (mir_key(q) != MOP_SDiv && mir_key(q) != MOP_SDivChk) ||
        !rg_constant(fa, q->args[1], &qc) || qc != c) {
      continue;
    }
    const MirValue x = q->args[0];
    if ((goal.is_len ? fa->lenof[x] == goal.v : x == goal.v) && rg_lo_at_least(fa, x, 0, env) &&
        -(RgWide)(r->strict ? 1 : 0) * c <= d) {
      return true;
    }
  }
  return false;
}

static bool rg_prove_def(RgProof *p, MirValue v, RgGoal goal, RgWide d, const RgEnv *env) {
  const RgFa *fa = p->fa;
  const MirInst *def = rg_def_inst(fa, v);
  if (def == NULL) return false;
  const MirValue x = def->nargs > 0 ? def->args[0] : MIR_NONE;
  const MirValue y = def->nargs > 1 ? def->args[1] : MIR_NONE;
  RgItv hx, hy;
  int64_t c = 0;
  switch (mir_key(def)) {
  case MOP_Conv:
    return rg_tracked(fa->f->values.ptr[def->res]) && rg_tracked(fa->f->values.ptr[x]) && rg_prove_le(p, x, goal, d, env);
  case MOP_IAdd: case MOP_IAddChk: case MOP_UAddChk:
    return rg_no_wrap(fa, def, env) &&
           ((rg_get(fa, y, env, &hy) && rg_prove_le(p, x, goal, d - hy.hi, env)) ||
            (rg_get(fa, x, env, &hx) && rg_prove_le(p, y, goal, d - hx.hi, env)));
  case MOP_ISub: case MOP_ISubChk: case MOP_USubChk:
    return rg_no_wrap(fa, def, env) && rg_get(fa, y, env, &hy) && rg_prove_le(p, x, goal, d + hy.lo, env);
  case MOP_SDiv: case MOP_SDivChk: case MOP_UDivChk:
    return rg_constant(fa, y, &c) && c >= 1 && rg_lo_at_least(fa, x, 0, env) && rg_prove_le(p, x, goal, d, env);
  case MOP_SRem: case MOP_SRemChk: case MOP_URemChk:
    return rg_lo_at_least(fa, x, 0, env) && rg_lo_at_least(fa, y, 1, env) &&
           (rg_prove_le(p, x, goal, d, env) || rg_prove_le(p, y, goal, d + 1, env));
  case MOP_And:
    return (rg_lo_at_least(fa, x, 0, env) && rg_prove_le(p, x, goal, d, env)) ||
           (rg_lo_at_least(fa, y, 0, env) && rg_prove_le(p, y, goal, d, env));
  case MOP_Select:
    return rg_prove_le(p, def->args[1], goal, d, env) && rg_prove_le(p, def->args[2], goal, d, env);
  case MOP_IMul: case MOP_IMulChk:
    return rg_no_wrap(fa, def, env) && rg_prove_scaled(fa, def, goal, d, env);
  default: return false;
  }
}

static bool rg_prove_by_interval(const RgProof *p, MirValue v, RgGoal goal, RgWide d, const RgEnv *env) {
  const RgFa *fa = p->fa;
  RgItv i, g;
  if (!rg_get(fa, v, env, &i)) return false;
  RgWide floor = 0;
  if (goal.is_len) {
    for (uint32_t k = 0; k < env->nent; k++) {
      if (rg_goal_matches(fa, env->ent[k].v, goal)) {
        const RgWide lo = env->ent[k].itv.lo > 0 ? env->ent[k].itv.lo : 0;
        if (lo > floor) floor = lo;
      }
    }
  } else {
    if (!rg_get(fa, goal.v, env, &g)) return false;
    floor = g.lo;
  }
  return (RgWide)i.hi <= floor + d;
}

static bool rg_prove_le(RgProof *p, MirValue v, RgGoal goal, RgWide d, const RgEnv *env) {
  const RgFa *fa = p->fa;
  if (p->fuel == 0) return false;
  p->fuel--;
  rg_normalize_goal(fa, &goal, &d, env);
  if (rg_goal_matches(fa, v, goal) && d >= 0) return true;
  if (rg_prove_by_interval(p, v, goal, d, env)) return true;
  for (uint32_t i = 0; i < p->nassumed; i++) {
    if (p->assumed[i].v == v && p->assumed[i].goal.is_len == goal.is_len &&
        p->assumed[i].goal.v == goal.v && p->assumed[i].d <= d) {
      return true;
    }
  }
  for (uint32_t i = 0; i < env->nrel; i++) {
    const RgRel *r = &env->rel[i];
    if (!r->uns && rg_same_value(fa, r->a, v) && rg_prove_le(p, r->b, goal, d + (r->strict ? 1 : 0), env)) return true;
  }
  for (uint32_t i = 0; i < env->nrel; i++) {
    const RgRel *r = &env->rel[i];
    const MirInst *shifted = r->uns ? NULL : rg_def_inst(fa, r->a);
    MirValue x = 0;
    RgWide c = 0;
    if (shifted != NULL && (mir_key(shifted) == MOP_IAdd || mir_key(shifted) == MOP_IAddChk || mir_key(shifted) == MOP_UAddChk) &&
        rg_no_wrap(fa, shifted, env) && rg_offset_of(fa, shifted, false, &x, &c) &&
        rg_same_value(fa, x, v) && rg_prove_le(p, r->b, goal, d + (r->strict ? 1 : 0) + c, env)) {
      return true;
    }
  }
  return rg_prove_param(p, v, goal, d, env) || rg_prove_def(p, v, goal, d, env);
}

static bool rg_prove(RgFa *fa, MirValue v, RgGoal goal, RgWide d, const RgEnv *env) {
  RgProof *p = RG_ZNEW(rg_tmp(fa), RgProof, 1);
  p->fa = fa;
  p->fuel = RGP_FUEL;
  return rg_prove_le(p, v, goal, d, env);
}

static bool rg_access_before(const RgFa *fa, MirValue idx, MirValue l, uint32_t bi, uint32_t ii) {
  const MirValue origin = fa->lengths[l];
  if (origin == MIR_NONE) return false;
  for (uint32_t a = fa->acc_head[idx]; a != MIR_NONE; a = fa->accesses[a].next) {
    const RgAccess *access = &fa->accesses[a];
    if (access->origin != origin) continue;
    if (access->block == bi ? access->index < ii : mir_tree_dominates(&fa->dom, access->block, bi)) return true;
  }
  return false;
}

bool rg_index_in_bounds(RgFa *fa, MirValue idx, MirValue list, uint32_t bi, uint32_t ii, const RgEnv *env) {
  const MirInst *d = rg_def_inst(fa, idx);
  const bool nonneg = rg_lo_at_least(fa, idx, 0, env) ||
                      (d != NULL && (mir_key(d) == MOP_ISub || mir_key(d) == MOP_ISubChk) && rg_no_wrap(fa, d, env) &&
                       rg_prove(fa, d->args[1], (RgGoal){false, d->args[0]}, 0, env));
  if (!nonneg) return false;
  RgItv i;
  int64_t n = 0;
  return (rg_get(fa, idx, env, &i) && rg_list_length(fa, list, &n) && i.hi < n) ||
         rg_prove(fa, idx, (RgGoal){true, fa->lengths[list]}, -1, env) ||
         rg_access_before(fa, idx, list, bi, ii);
}

/* ---- the row-major index idiom ---- */

static bool rg_square_fits(const RgFa *fa, MirValue y, uint32_t bi, uint32_t ii) {
  for (uint32_t s = fa->sq_head[y]; s != MIR_NONE; s = fa->squares[s].next) {
    const uint32_t sb = fa->squares[s].block;
    if (sb == bi ? fa->squares[s].index < ii : mir_tree_dominates(&fa->dom, sb, bi)) return true;
  }
  return false;
}

static bool rg_index_below(const RgFa *fa, MirValue v, MirValue n, const RgEnv *env) {
  RgItv iv, in;
  bool lt, le;
  if (!rg_get(fa, v, env, &iv) || iv.lo < 0) return false;
  rg_rel_known(fa, v, n, env, &lt, &le);
  return lt || (rg_get(fa, n, env, &in) && iv.hi < in.lo);
}

static bool rg_flat_row(const RgFa *fa, MirValue x, MirValue n, uint32_t bi, uint32_t ii, const RgEnv *env) {
  return rg_index_below(fa, x, n, env) && rg_square_fits(fa, n, bi, ii);
}

static bool rg_flat_product(const RgFa *fa, MirValue q, const MirValue *j, uint32_t bi, uint32_t ii,
                            const RgEnv *env) {
  const MirInst *d = rg_def_inst(fa, q);
  if (d == NULL || (mir_key(d) != MOP_IMul && mir_key(d) != MOP_IMulChk) || !rg_no_wrap(fa, d, env)) return false;
  for (int k = 0; k < 2; k++) {
    const MirValue x = d->args[k], n = d->args[1 - k];
    if (rg_flat_row(fa, x, n, bi, ii, env) && (j == NULL || rg_index_below(fa, *j, n, env))) return true;
  }
  return false;
}

bool rg_flat_index_fits(const RgFa *fa, const MirInst *inst, uint32_t bi, uint32_t ii, const RgEnv *env) {
  if (mir_key(inst) == MOP_IMulChk) {
    return rg_flat_row(fa, inst->args[0], inst->args[1], bi, ii, env) ||
           rg_flat_row(fa, inst->args[1], inst->args[0], bi, ii, env);
  }
  if (mir_key(inst) == MOP_IAddChk) {
    return rg_flat_product(fa, inst->args[0], &inst->args[1], bi, ii, env) ||
           rg_flat_product(fa, inst->args[1], &inst->args[0], bi, ii, env);
  }
  return false;
}
