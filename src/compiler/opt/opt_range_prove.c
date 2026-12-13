/* range: list length-origin propagation, goal-directed bounds/wrap proofs, and entry_ranges seeding. */
#include "base/parallel.h"
#include "compiler/opt/opt_internal.h"

/* ---- length origins ---- */

#define RL_UNKNOWN UINT32_MAX
#define RL_MIXED (UINT32_MAX - 1)

typedef struct RlEdge { uint32_t from, to; } RlEdge;

typedef struct RgLen {
  const MirModule *m;
  const MirFunc *f;
  MsArena *a;
  uint32_t nv, total, ne, cape, nseeds, cseeds;
  uint32_t *pair_base, *slot_base, *slot_nf, *first_read, *facts, *seeds;
  MirBits slots, candidates, escaped, flows;
  MirValue *loaded_from;
  RlEdge *edges;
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
  if (from != MIR_NONE && to != MIR_NONE) OPT_PUSH(c->a, c->edges, c->ne, c->cape, RlEdge, ((RlEdge){from, to}));
}
static void rl_seed(RgLen *c, uint32_t node, uint32_t fact) {
  c->facts[node] = fact;
  OPT_PUSH(c->a, c->seeds, c->nseeds, c->cseeds, uint32_t, node);
}
static bool rl_whole_access(const MirInst *i) {
  return i->op == MOP_Load || i->op == MOP_Take || i->op == MOP_Put || i->op == MOP_Store;
}
static bool rl_last_read(const MirBlockData *b, uint32_t ii, MirValue a) {
  for (uint32_t j = ii + 1; j < b->insts.len; j++) if (opt_inst_uses(&b->insts.ptr[j], a)) return false;
  return true;
}

static void rl_slots(RgLen *c) {
  const MirFunc *f = c->f;
  for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) mir_bits_set(&c->slots, f->blocks.ptr[0].params.ptr[p].value);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (i->op == MOP_Slot && i->res != MIR_NONE) mir_bits_set(&c->slots, i->res);
    }
  }
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if ((i->op == MOP_Load || i->op == MOP_Take) && i->res != MIR_NONE && mir_bits_test(&c->slots, i->args[0]) && rl_nlistf(c, i->res) != 0) {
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
    if (opt_term_has_val(&b->term) && mir_bits_test(&c->candidates, b->term.value)) mir_bits_set(&c->escaped, b->term.value);
    for (uint32_t t = 0; t < mir_term_ntargets(&b->term); t++) {
      const MirTarget *tg = mir_term_target_const(&b->term, t);
      for (uint32_t j = 0; j < tg->nargs; j++) if (mir_bits_test(&c->candidates, tg->args[j])) mir_bits_set(&c->escaped, tg->args[j]);
    }
  }
  for (uint32_t p = 0; p < c->nv; p++) if (mir_bits_test(&c->escaped, p)) mir_bits_clear(&c->candidates, p);
  for (uint32_t r = 0; r < c->nv; r++) {
    const MirValue p = c->loaded_from[r];
    const MirTypeDef *def = rl_def(c, r);
    if (p == MIR_NONE || !mir_bits_test(&c->candidates, p) || def == NULL) continue;
    for (uint32_t k = 0; k < def->nfields; k++) if (rl_list_field(c, def, k) && c->slot_nf[p] < k + 1) c->slot_nf[p] = k + 1;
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
    for (uint32_t k = 0; def != NULL && k < def->nfields; k++) rl_edge(c, rl_node(c, i->args[1], k), rl_node(c, i->args[0], k));
    return;
  }
  const MirValue r = i->res;
  if (r == MIR_NONE) return;
  if ((i->op == MOP_Load || i->op == MOP_Take) && c->loaded_from[r] != MIR_NONE && mir_bits_test(&c->candidates, c->loaded_from[r])) {
    mir_bits_set(&c->flows, r);
    rl_copy_fields(c, c->loaded_from[r], r);
    return;
  }
  if (i->op == MOP_TypeNew) {
    mir_bits_set(&c->flows, r);
    if (i->imm.tag != MI_TYPE) return;
    const MirTypeDef *def = &c->m->type_defs.ptr[i->imm.a];
    for (uint32_t k = 0; k < def->nfields && k < i->nargs; k++) if (rl_list_field(c, def, k)) rl_edge(c, i->args[k], rl_node(c, r, k));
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
      rl_edge(c, i->args[0], r); return;
    default: break;
    }
    uint32_t origin = r;
    if (i->op == MOP_ListGetU && i->nargs > 1) {
      const uint64_t key[2] = {i->args[0], i->args[1]};
      origin = opt_cache_get(&c->reads, key, 2);
      if (origin == MIR_NONE) { origin = r; opt_cache_put(c->a, &c->reads, key, 2, r); }
    }
    rl_seed(c, r, origin);
  }
}

static void rl_csr(MsArena *a, uint32_t total, const RlEdge *edges, uint32_t ne, uint32_t **start, uint32_t **list, bool rev) {
  uint32_t *s = RG_ZNEW(a, uint32_t, (size_t)total + 2);
  for (uint32_t e = 0; e < ne; e++) s[(rev ? edges[e].to : edges[e].from) + 1]++;
  uint32_t *fill = opt_csr_prefix(a, s, total);
  uint32_t *l = RG_ZNEW(a, uint32_t, (size_t)ne + 1);
  for (uint32_t e = 0; e < ne; e++) l[fill[rev ? edges[e].to : edges[e].from]++] = rev ? edges[e].from : edges[e].to;
  *start = s; *list = l;
}

static void rl_propagate(RgLen *c, const uint32_t *ustart, const uint32_t *users, const uint32_t *sstart,
                         const uint32_t *sources, const uint32_t *seeded, const MirBits *pinned,
                         const uint32_t *params, uint32_t nparams, uint32_t *work) {
  __builtin_memcpy(c->facts, seeded, (size_t)c->total * sizeof *seeded);
  uint32_t nw = 0;
  for (uint32_t s = 0; s < c->nseeds; s++) work[nw++] = c->seeds[s];
  for (uint32_t i = 0; i < nparams; i++) if (mir_bits_test(pinned, params[i])) { c->facts[params[i]] = params[i]; work[nw++] = params[i]; }
  for (bool again = true; again;) {
    while (nw != 0) {
      const uint32_t v = work[--nw];
      for (uint32_t k = ustart[v]; k < ustart[v + 1]; k++) {
        const uint32_t u = users[k];
        if (u < c->nv && mir_bits_test(pinned, u)) continue;
        const uint32_t next = c->facts[u] == RL_UNKNOWN ? c->facts[v] : (c->facts[u] == c->facts[v] ? c->facts[u] : RL_MIXED);
        if (next != c->facts[u]) { c->facts[u] = next; work[nw++] = u; }
      }
    }
    again = false;
    for (uint32_t i = 0; i < nparams; i++) {
      const uint32_t p = params[i];
      for (uint32_t k = sstart[p]; c->facts[p] != RL_UNKNOWN && c->facts[p] != RL_MIXED && !mir_bits_test(pinned, p) && k < sstart[p + 1]; k++) {
        if (c->facts[sources[k]] == RL_UNKNOWN) { c->facts[p] = RL_MIXED; work[nw++] = p; again = true; break; }
      }
    }
  }
}

MirValue *rg_length_origins(MsArena *arena, const MirModule *m, const MirFunc *f) {
  MsArena scratch = ms_arena_new();
  RgLen c = {.m = m, .f = f, .a = &scratch, .nv = (uint32_t)f->values.len, .total = (uint32_t)f->values.len};
  c.pair_base = RG_ZNEW(&scratch, uint32_t, c.nv);
  c.slot_base = RG_ZNEW(&scratch, uint32_t, c.nv);
  c.slot_nf = RG_ZNEW(&scratch, uint32_t, c.nv);
  c.loaded_from = opt_new_u32_none(&scratch, c.nv);
  for (uint32_t v = 0; v < c.nv; v++) { const uint32_t n = rl_nlistf(&c, v); c.pair_base[v] = n != 0 ? c.total : MIR_NONE; c.total += n; }
  c.slots = mir_bits_new(&scratch, c.nv); c.candidates = mir_bits_new(&scratch, c.nv);
  c.escaped = mir_bits_new(&scratch, c.nv); c.flows = mir_bits_new(&scratch, c.nv);
  rl_slots(&c);
  c.first_read = opt_new_u32_none(&scratch, c.total);
  c.facts = opt_new_u32_none(&scratch, c.total);
  for (uint32_t bi = 1; bi < f->blocks.len; bi++) {
    for (uint32_t p = 0; p < f->blocks.ptr[bi].params.len; p++) mir_bits_set(&c.flows, f->blocks.ptr[bi].params.ptr[p].value);
  }
  for (uint32_t p = 0; p < c.nv; p++) if (mir_bits_test(&c.candidates, p)) mir_bits_set(&c.flows, p);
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
      if (mir_bits_test(&now, params[i]) && !mir_bits_test(&pinned, params[i])) { mir_bits_set(&pinned, params[i]); npinned++; }
    }
    if (round == 5 || npinned == before) break;
  }
  MirValue *out = RG_ZNEW(arena, MirValue, c.nv + 1);
  for (uint32_t v = 0; v < c.nv; v++) out[v] = c.facts[v] != RL_UNKNOWN && c.facts[v] != RL_MIXED ? c.facts[v] : v;
  ms_arena_free(&scratch);
  return out;
}

/* ---- proof search ---- */

enum { RGP_FUEL = 200, RGP_ASSUMED = 256 };
typedef struct RgGoal { bool is_len; MirValue v; } RgGoal;
typedef struct RgAssumed { MirValue v; RgGoal goal; RgWide d; } RgAssumed;
typedef struct RgProof { RgFa *fa; uint32_t fuel, nassumed; RgAssumed assumed[RGP_ASSUMED]; } RgProof;

static bool rg_const(const RgFa *fa, MirValue v, int64_t *out) { return v < fa->nv && opt_is_ic(fa->def_inst, v, out); }

void rg_rel_known(const RgFa *fa, MirValue a, MirValue b, const RgEnv *env, bool *lt, bool *le) {
  *lt = false; *le = rg_same_value(fa, a, b);
  for (uint32_t i = 0; i < env->nrel; i++) {
    const RgRel *r = &env->rel[i];
    if (!r->uns && rg_same_value(fa, r->a, a) && rg_same_value(fa, r->b, b)) { *lt = *lt || r->strict; *le = true; }
  }
}

static bool rg_no_wrap(const RgFa *fa, const MirInst *d, const RgEnv *env) {
  const MirOp op = mir_key(d);
  if (op == MOP_IAddChk || op == MOP_ISubChk || op == MOP_IMulChk) return true;
  RgItv x, y;
  if (!rg_get(fa, d->args[0], env, &x) || !rg_get(fa, d->args[1], env, &y)) return false;
  RgWide lo, hi;
  if (op == MOP_IAdd || op == MOP_UAddChk) { lo = (RgWide)x.lo + y.lo; hi = (RgWide)x.hi + y.hi; }
  else if (op == MOP_ISub || op == MOP_USubChk) { lo = (RgWide)x.lo - y.hi; hi = (RgWide)x.hi - y.lo; }
  else if (op == MOP_IMul || op == MOP_UMulChk) rg_corners(RG_MUL, x, y, &lo, &hi);
  else return false;
  return rg_fits(lo, hi);
}

static bool rg_goal_matches(const RgFa *fa, MirValue v, RgGoal goal) {
  return goal.is_len ? fa->lenof[v] == goal.v : (v == goal.v || rg_same_value(fa, v, goal.v));
}

static bool rg_offset_of(const RgFa *fa, const MirInst *def, bool sub, MirValue *x, RgWide *c) {
  int64_t k = 0;
  if (rg_const(fa, def->args[1], &k)) { *x = def->args[0]; *c = sub ? -(RgWide)k : (RgWide)k; return true; }
  if (!sub && rg_const(fa, def->args[0], &k)) { *x = def->args[1]; *c = k; return true; }
  return false;
}

static bool rg_lo_at_least(const RgFa *fa, MirValue v, int64_t least, const RgEnv *env) {
  RgItv i;
  return rg_get(fa, v, env, &i) && i.lo >= least;
}

static bool rg_prove_le(RgProof *p, MirValue v, RgGoal goal, RgWide d, const RgEnv *env);

static bool rg_prove_param(RgProof *p, MirValue v, RgGoal goal, RgWide d, const RgEnv *env) {
  RgFa *fa = p->fa;
  const uint32_t bi = fa->param_blk[v];
  if (bi == MIR_NONE || fa->in_start[bi] == fa->in_start[bi + 1] || p->nassumed == RGP_ASSUMED) return false;
  const uint32_t pi = fa->param_idx[v];
  p->assumed[p->nassumed++] = (RgAssumed){v, goal, d};
  bool all = true;
  for (uint32_t k = fa->in_start[bi]; all && k < fa->in_start[bi + 1]; k++) {
    RgEnv edge = rg_edge_env(fa, rg_tmp(fa), &fa->in[k]);
    for (uint32_t i = 0; i < env->nent; i++) {
      const MirValue ev = env->ent[i].v;
      if (rg_goal_matches(fa, ev, goal) && (fa->def_inst[ev] != NULL || fa->param_blk[ev] != MIR_NONE) &&
          fa->def_blk[ev] != MIR_NONE && mir_tree_dominates(&fa->dom, fa->def_blk[ev], bi)) {
        rg_env_narrow(&edge, ev, env->ent[i].itv.lo, env->ent[i].itv.hi);
      }
    }
    all = rg_prove_le(p, fa->in[k].args[pi], goal, d, &edge);
  }
  p->nassumed--;
  return all;
}

static bool rg_prove_scaled(const RgFa *fa, const MirInst *def, RgGoal goal, RgWide d, const RgEnv *env) {
  int64_t c = 0;
  MirValue u = 0;
  if (rg_const(fa, def->args[1], &c)) u = def->args[0];
  else if (rg_const(fa, def->args[0], &c)) u = def->args[1];
  else return false;
  if (c < 1) return false;
  for (uint32_t i = 0; i < env->nrel; i++) {
    const RgRel *r = &env->rel[i];
    if (r->uns) continue;
    const MirInst *q = rg_def_inst(fa, r->b);
    int64_t qc = 0;
    if (!rg_same_value(fa, r->a, u) || q == NULL || (mir_key(q) != MOP_SDiv && mir_key(q) != MOP_SDivChk) ||
        !rg_const(fa, q->args[1], &qc) || qc != c) continue;
    const MirValue x = q->args[0];
    if ((goal.is_len ? fa->lenof[x] == goal.v : x == goal.v) && rg_lo_at_least(fa, x, 0, env) &&
        -(RgWide)(r->strict ? 1 : 0) * c <= d) return true;
  }
  return false;
}

static bool rg_prove_def(RgProof *p, MirValue v, RgGoal goal, RgWide d, const RgEnv *env) {
  const RgFa *fa = p->fa;
  const MirInst *def = rg_def_inst(fa, v);
  if (def == NULL) return false;
  const MirValue x = def->nargs > 0 ? def->args[0] : MIR_NONE, y = def->nargs > 1 ? def->args[1] : MIR_NONE;
  RgItv hx, hy;
  int64_t c = 0;
  switch (mir_key(def)) {
  case MOP_Conv: return rg_tracked(fa->f->values.ptr[def->res]) && rg_tracked(fa->f->values.ptr[x]) && rg_prove_le(p, x, goal, d, env);
  case MOP_IAdd: case MOP_IAddChk: case MOP_UAddChk:
    return rg_no_wrap(fa, def, env) &&
           ((rg_get(fa, y, env, &hy) && rg_prove_le(p, x, goal, d - hy.hi, env)) ||
            (rg_get(fa, x, env, &hx) && rg_prove_le(p, y, goal, d - hx.hi, env)));
  case MOP_ISub: case MOP_ISubChk: case MOP_USubChk:
    return rg_no_wrap(fa, def, env) && rg_get(fa, y, env, &hy) && rg_prove_le(p, x, goal, d + hy.lo, env);
  case MOP_SDiv: case MOP_SDivChk: case MOP_UDivChk:
    return rg_const(fa, y, &c) && c >= 1 && rg_lo_at_least(fa, x, 0, env) && rg_prove_le(p, x, goal, d, env);
  case MOP_SRem: case MOP_SRemChk: case MOP_URemChk:
    return rg_lo_at_least(fa, x, 0, env) && rg_lo_at_least(fa, y, 1, env) &&
           (rg_prove_le(p, x, goal, d, env) || rg_prove_le(p, y, goal, d + 1, env));
  case MOP_And:
    return (rg_lo_at_least(fa, x, 0, env) && rg_prove_le(p, x, goal, d, env)) ||
           (rg_lo_at_least(fa, y, 0, env) && rg_prove_le(p, y, goal, d, env));
  case MOP_Select: return rg_prove_le(p, def->args[1], goal, d, env) && rg_prove_le(p, def->args[2], goal, d, env);
  case MOP_IMul: case MOP_IMulChk: return rg_no_wrap(fa, def, env) && rg_prove_scaled(fa, def, goal, d, env);
  default: return false;
  }
}

static bool rg_prove_le(RgProof *p, MirValue v, RgGoal goal, RgWide d, const RgEnv *env) {
  const RgFa *fa = p->fa;
  if (p->fuel == 0) return false;
  p->fuel--;
  for (int step = 0; step < 4 && !goal.is_len; step++) {
    goal.v = rg_unconv(fa, goal.v);
    const MirInst *def = rg_def_inst(fa, goal.v);
    MirValue x = 0;
    RgWide c = 0;
    const bool sub = def != NULL && (mir_key(def) == MOP_ISub || mir_key(def) == MOP_ISubChk || mir_key(def) == MOP_USubChk);
    if (def == NULL || (mir_key(def) != MOP_IAdd && mir_key(def) != MOP_IAddChk && mir_key(def) != MOP_UAddChk && !sub) ||
        !rg_no_wrap(fa, def, env) || !rg_offset_of(fa, def, sub, &x, &c)) break;
    goal.v = x; d += c;
  }
  if (rg_goal_matches(fa, v, goal) && d >= 0) return true;
  RgItv iv, gv;
  if (rg_get(fa, v, env, &iv)) {
    RgWide floor = 0;
    bool has_floor = goal.is_len;
    if (goal.is_len) {
      for (uint32_t k = 0; k < env->nent; k++) {
        if (rg_goal_matches(fa, env->ent[k].v, goal) && env->ent[k].itv.lo > floor) floor = env->ent[k].itv.lo;
      }
    } else if (rg_get(fa, goal.v, env, &gv)) { floor = gv.lo; has_floor = true; }
    if (has_floor && (RgWide)iv.hi <= floor + d) return true;
  }
  for (uint32_t i = 0; i < p->nassumed; i++) {
    if (p->assumed[i].v == v && p->assumed[i].goal.is_len == goal.is_len && p->assumed[i].goal.v == goal.v && p->assumed[i].d <= d) return true;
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
        rg_same_value(fa, x, v) && rg_prove_le(p, r->b, goal, d + (r->strict ? 1 : 0) + c, env)) return true;
  }
  return rg_prove_param(p, v, goal, d, env) || rg_prove_def(p, v, goal, d, env);
}

static bool rg_prove(RgFa *fa, MirValue v, RgGoal goal, RgWide d, const RgEnv *env) {
  RgProof *p = RG_ZNEW(rg_tmp(fa), RgProof, 1);
  p->fa = fa; p->fuel = RGP_FUEL;
  return rg_prove_le(p, v, goal, d, env);
}

bool rg_index_in_bounds(RgFa *fa, MirValue idx, MirValue list, uint32_t bi, uint32_t ii, const RgEnv *env) {
  const MirInst *d = rg_def_inst(fa, idx);
  const bool nonneg = rg_lo_at_least(fa, idx, 0, env) ||
                      (d != NULL && (mir_key(d) == MOP_ISub || mir_key(d) == MOP_ISubChk) && rg_no_wrap(fa, d, env) &&
                       rg_prove(fa, d->args[1], (RgGoal){false, d->args[0]}, 0, env));
  if (!nonneg) return false;
  RgItv i;
  int64_t n = 0;
  if ((rg_get(fa, idx, env, &i) && rg_list_length(fa, list, &n) && i.hi < n) ||
      rg_prove(fa, idx, (RgGoal){true, fa->lengths[list]}, -1, env)) return true;
  const MirValue origin = fa->lengths[list];
  for (uint32_t a = origin != MIR_NONE ? fa->acc_head[idx] : MIR_NONE; a != MIR_NONE; a = fa->accesses[a].next) {
    const RgAccess *acc = &fa->accesses[a];
    if (acc->origin == origin && (acc->block == bi ? acc->index < ii : mir_tree_dominates(&fa->dom, acc->block, bi))) return true;
  }
  return false;
}

/* ---- the row-major index idiom ---- */

static bool rg_index_below(const RgFa *fa, MirValue v, MirValue n, const RgEnv *env) {
  RgItv iv, in;
  bool lt, le;
  if (!rg_get(fa, v, env, &iv) || iv.lo < 0) return false;
  rg_rel_known(fa, v, n, env, &lt, &le);
  return lt || (rg_get(fa, n, env, &in) && iv.hi < in.lo);
}

static bool rg_flat_row(const RgFa *fa, MirValue x, MirValue n, uint32_t bi, uint32_t ii, const RgEnv *env) {
  if (!rg_index_below(fa, x, n, env)) return false;
  for (uint32_t s = fa->sq_head[n]; s != MIR_NONE; s = fa->squares[s].next) {
    const uint32_t sb = fa->squares[s].block;
    if (sb == bi ? fa->squares[s].index < ii : mir_tree_dominates(&fa->dom, sb, bi)) return true;
  }
  return false;
}

static bool rg_flat_product(const RgFa *fa, MirValue q, const MirValue *j, uint32_t bi, uint32_t ii, const RgEnv *env) {
  const MirInst *d = rg_def_inst(fa, q);
  if (d == NULL || (mir_key(d) != MOP_IMul && mir_key(d) != MOP_IMulChk) || !rg_no_wrap(fa, d, env)) return false;
  for (int k = 0; k < 2; k++) {
    if (rg_flat_row(fa, d->args[k], d->args[1 - k], bi, ii, env) && (j == NULL || rg_index_below(fa, *j, d->args[1 - k], env))) return true;
  }
  return false;
}

bool rg_flat_index_fits(const RgFa *fa, const MirInst *inst, uint32_t bi, uint32_t ii, const RgEnv *env) {
  if (mir_key(inst) == MOP_IMulChk) {
    return rg_flat_row(fa, inst->args[0], inst->args[1], bi, ii, env) || rg_flat_row(fa, inst->args[1], inst->args[0], bi, ii, env);
  }
  if (mir_key(inst) == MOP_IAddChk) {
    return rg_flat_product(fa, inst->args[0], &inst->args[1], bi, ii, env) || rg_flat_product(fa, inst->args[1], &inst->args[0], bi, ii, env);
  }
  return false;
}

/* ---- interprocedural entry_ranges seeding ---- */

enum { EN_CHANGES_MAX = 4, EN_ROUNDS_MAX = 256 };

typedef struct EntryUpdate { uint32_t callee, slot; RgItv itv; } EntryUpdate;
typedef struct EntryUpdates { EntryUpdate *v; uint32_t n, cap; } EntryUpdates;
typedef struct EntryPool {
  const MirModule *m;
  const bool *unsafe, *tracked;
  const uint32_t *work;
  EntryUpdates *out;
  MsArena arenas[MS_PARALLEL_MAX_WORKERS];
  bool started[MS_PARALLEL_MAX_WORKERS];
} EntryPool;

static uint32_t en_slots(const MirFunc *f) { return f->nparams + f->ncaptures; }
static MirTy en_slot_ty(const MirFunc *f, uint32_t s) { return s < f->nparams ? f->params[s].ty : f->captures[s - f->nparams]; }
static bool en_slot_tracked(const MirFunc *f, uint32_t s) { return !(f->kind == MFK_CLOSURE && s < f->nparams) && rg_tracked(en_slot_ty(f, s)); }
static RgItv en_slot_top(const MirFunc *f, uint32_t s) { return en_slot_ty(f, s) == MIR_BOOL ? RG_BOOL : RG_TOP; }

static void en_worker(void *context, size_t worker, size_t index) {
  EntryPool *pool = context;
  if (!pool->started[worker]) { pool->arenas[worker] = ms_arena_new(); pool->started[worker] = true; }
  MsArena *arena = &pool->arenas[worker];
  const MirModule *m = pool->m;
  const MirFunc *f = &m->funcs.ptr[pool->work[index]];
  EntryUpdates u = {0};
  RgFa fa;
  rg_fa_init(&fa, m, f);
  const bool solved = rg_fa_solve(&fa);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t k = 0; k < blk->insts.len; k++) {
      const MirInst *in = &blk->insts.ptr[k];
      if (in->imm.tag != MI_FUNC || (!mir_call_fn(in) && in->op != MOP_ClosureNew)) continue;
      const uint32_t g = in->imm.a;
      if (pool->unsafe[g] || !pool->tracked[g]) continue;
      const MirFunc *callee = &m->funcs.ptr[g];
      const uint32_t base = mir_call_fn(in) ? 0 : callee->nparams;
      bool pushed = false;
      for (uint32_t a = 0; a < in->nargs && base + a < en_slots(callee); a++) {
        if (!en_slot_tracked(callee, base + a)) continue;
        RgItv x = RG_TOP;
        if (!solved || !rg_get(&fa, in->args[a], &fa.envs[b], &x)) x = en_slot_top(callee, base + a);
        OPT_PUSH(arena, u.v, u.n, u.cap, EntryUpdate, ((EntryUpdate){g, base + a, x}));
        pushed = true;
      }
      if (!pushed) OPT_PUSH(arena, u.v, u.n, u.cap, EntryUpdate, ((EntryUpdate){g, UINT32_MAX, RG_TOP}));
    }
  }
  rg_fa_free(&fa);
  pool->out[index] = u;
}

bool opt_entry_ranges(MirModule *m) {
  const size_t n = m->funcs.len;
  MsArena arena = ms_arena_new();
  bool *unsafe = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1), *tracked = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1);
  bool *has_call = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1), *dirty = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1);
  bool *reached = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1);
  int64_t **tab = MS_ARENA_NEW_ARRAY(&arena, int64_t *, n + 1);
  uint8_t **moves = MS_ARENA_NEW_ARRAY(&arena, uint8_t *, n + 1);
  for (size_t i = 0; i < n; i++) {
    const MirFunc *f = &m->funcs.ptr[i];
    const uint32_t slots = en_slots(f);
    dirty[i] = true;
    for (uint32_t s = 0; s < slots && !tracked[i]; s++) tracked[i] = en_slot_tracked(f, s);
    tab[i] = MS_ARENA_NEW_ARRAY(&arena, int64_t, 2 * (size_t)slots + 2);
    moves[i] = MS_ARENA_NEW_ARRAY(&arena, uint8_t, (size_t)slots + 1);
    for (uint32_t s = 0; s < slots; s++) { tab[i][2 * s] = 1; tab[i][2 * s + 1] = 0; }
  }
  opt_external_roots(m, unsafe);
  for (uint32_t i = 0; i < n; i++) {
    const MirFunc *f = &m->funcs.ptr[i];
    for (uint32_t k = 0; k < f->ncapture_closers; k++) unsafe[f->capture_closers[k].func] = true;
    if (f->has_slot_result) unsafe[f->slot_result] = true;
    if (f->has_close_exit) { unsafe[f->close_exit[0]] = true; unsafe[f->close_exit[1]] = true; }
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t k = 0; k < f->blocks.ptr[b].insts.len; k++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[k];
        if (in->imm.tag != MI_FUNC) continue;
        const bool cl = m->funcs.ptr[in->imm.a].kind == MFK_CLOSURE;
        if (!(mir_call_fn(in) && !cl) && !(in->op == MOP_ClosureNew && cl)) unsafe[in->imm.a] = true;
      }
    }
  }
  for (size_t i = 0; i < n; i++) {
    const MirFunc *f = &m->funcs.ptr[i];
    for (uint32_t b = 0; b < f->blocks.len && !has_call[i]; b++) {
      for (uint32_t k = 0; k < f->blocks.ptr[b].insts.len; k++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[k];
        if (in->imm.tag == MI_FUNC && (mir_call_fn(in) || in->op == MOP_ClosureNew) && !unsafe[in->imm.a] && tracked[in->imm.a]) {
          has_call[i] = true; break;
        }
      }
    }
  }
  uint32_t *work = MS_ARENA_NEW_ARRAY(&arena, uint32_t, n + 1);
  EntryUpdates *out = MS_ARENA_NEW_ARRAY(&arena, EntryUpdates, n + 1);
  bool progress = true;
  for (int round = 0; round < EN_ROUNDS_MAX && progress; round++) {
    progress = false;
    uint32_t nwork = 0;
    MsArena round_arena = ms_arena_new();
    for (uint32_t fi = 0; fi < n; fi++) {
      if (!dirty[fi] || (tracked[fi] && !unsafe[fi] && !reached[fi])) continue;
      dirty[fi] = false; progress = true;
      if (!has_call[fi]) continue;
      MirFunc *f = &m->funcs.ptr[fi];
      const uint32_t slots = en_slots(f);
      int64_t *seed = MS_ARENA_NEW_ARRAY(&round_arena, int64_t, 2 * (size_t)slots + 2);
      for (uint32_t s = 0; s < slots; s++) {
        const RgItv x = !unsafe[fi] && tab[fi][2 * s] <= tab[fi][2 * s + 1]
                          ? (RgItv){tab[fi][2 * s], tab[fi][2 * s + 1]} : en_slot_top(f, s);
        seed[2 * s] = x.lo; seed[2 * s + 1] = x.hi;
      }
      f->entry = seed; f->nentry = slots; work[nwork++] = fi;
    }
    if (nwork > 0) {
      EntryPool *pool = MS_ARENA_NEW(&round_arena, EntryPool);
      pool->m = m; pool->unsafe = unsafe; pool->tracked = tracked; pool->work = work; pool->out = out;
      if (m->single_thread) { for (uint32_t idx = 0; idx < nwork; idx++) en_worker(pool, 0, idx); }
      else (void)ms_parallel_for(nwork, 4, en_worker, pool);
      for (uint32_t idx = 0; idx < nwork; idx++) {
        m->funcs.ptr[work[idx]].entry = NULL; m->funcs.ptr[work[idx]].nentry = 0;
        const EntryUpdates *u = &out[idx];
        for (uint32_t k = 0; k < u->n; k++) {
          const uint32_t g = u->v[k].callee, slot = u->v[k].slot;
          reached[g] = true;
          if (slot == UINT32_MAX) continue;
          int64_t *t = tab[g];
          const RgItv x = u->v[k].itv;
          if (t[2 * slot] > t[2 * slot + 1]) { t[2 * slot] = x.lo; t[2 * slot + 1] = x.hi; dirty[g] = true; continue; }
          const RgItv old = {t[2 * slot], t[2 * slot + 1]};
          RgItv now = rg_join(old, x);
          if (rg_itv_eq(now, old)) continue;
          if (++moves[g][slot] > EN_CHANGES_MAX) {
            const RgItv top = en_slot_top(&m->funcs.ptr[g], slot);
            if (now.lo < old.lo) now.lo = top.lo;
            if (now.hi > old.hi) now.hi = top.hi;
          }
          t[2 * slot] = now.lo; t[2 * slot + 1] = now.hi; dirty[g] = true;
        }
      }
      for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) if (pool->started[w]) ms_arena_free(&pool->arenas[w]);
    }
    ms_arena_free(&round_arena);
  }
  bool any = false;
  for (uint32_t fi = 0; !progress && fi < n; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    const uint32_t slots = en_slots(f);
    if (unsafe[fi] || !reached[fi] || slots == 0) continue;
    int64_t *out_tab = MS_ARENA_NEW_ARRAY(&m->arena, int64_t, 2 * (size_t)slots);
    bool narrowed = false;
    for (uint32_t s = 0; s < slots; s++) {
      const RgItv top = en_slot_top(f, s);
      RgItv x = {tab[fi][2 * s], tab[fi][2 * s + 1]};
      if (!en_slot_tracked(f, s) || x.lo > x.hi) x = top;
      narrowed = narrowed || !rg_itv_eq(x, top);
      out_tab[2 * s] = x.lo; out_tab[2 * s + 1] = x.hi;
    }
    if (narrowed) { f->entry = out_tab; f->nentry = slots; any = true; }
  }
  ms_arena_free(&arena);
  return any;
}
