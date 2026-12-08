/* The `inline` pass: bottom-up inlining of direct calls, removal of functions that became
 * unreferenced, and removal of `depth.enter` from functions that cannot take part in
 * recursion. Closure specialisation/inlining are in opt_inline_closure.c; interface
 * devirtualisation/origin tracing are in opt_inline_iface.c. */
#include "compiler/opt/opt_internal.h"

#define IL_SINGLE_CALLER_BONUS 400u
#define IL_CONST_ARG_BONUS 5u
#define IL_SELF_UNROLL_MAX_SIZE 40u

/* ---- graphs ---- */

static uint32_t il_graph_nodes(const OptInlineGraph *g) {
  return g->n + (g->indirect != NULL && g->nit > 0 ? 1u : 0u);
}

uint32_t opt_inline_degree(const OptInlineGraph *g, uint32_t v) {
  if (v == g->n) {
    return g->nit;
  }
  const uint32_t direct = g->off[v + 1] - g->off[v];
  return direct + (g->indirect != NULL && g->indirect[v] && g->nit > 0 ? 1u : 0u);
}

uint32_t opt_inline_edge(const OptInlineGraph *g, uint32_t v, uint32_t k) {
  if (v == g->n) {
    return g->itargets[k];
  }
  const uint32_t direct = g->off[v + 1] - g->off[v];
  return k < direct ? g->to[g->off[v] + k] : g->n;
}

static bool il_call_target(const MirInst *inst, uint32_t *callee) {
  if (inst->op != MOP_Call || inst->imm.tag != MI_FUNC) {
    return false;
  }
  *callee = inst->imm.a;
  return true;
}

OptInlineGraph opt_inline_direct_graph(MsArena *arena, const MirModule *m) {
  OptInlineGraph g = {.n = (uint32_t)m->funcs.len};
  g.off = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)g.n + 1);
  uint32_t total = 0, cap = 0;
  for (uint32_t fi = 0; fi < g.n; fi++) {
    g.off[fi] = total;
    const MirFunc *f = &m->funcs.ptr[fi];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        uint32_t callee = 0;
        if (il_call_target(&f->blocks.ptr[b].insts.ptr[i], &callee)) {
          OPT_PUSH(arena, g.to, total, cap, uint32_t, callee);
        }
      }
    }
  }
  g.off[g.n] = total;
  return g;
}

typedef struct IlSccs {
  uint32_t *nodes, *start;
  uint32_t ncomps;
} IlSccs;

typedef struct IlTarjan {
  const OptInlineGraph *g;
  uint32_t *index, *low, *stack, *wv, *wk;
  bool *on;
  uint32_t next, nstack, nwork, nout;
  IlSccs out;
} IlTarjan;

static void il_tarjan_visit(IlTarjan *t, uint32_t w) {
  t->index[w] = t->low[w] = t->next++;
  t->stack[t->nstack++] = w;
  t->on[w] = true;
  t->wv[t->nwork] = w;
  t->wk[t->nwork++] = 0;
}

static void il_tarjan_from(IlTarjan *t, uint32_t root) {
  il_tarjan_visit(t, root);
  while (t->nwork > 0) {
    const uint32_t v = t->wv[t->nwork - 1], k = t->wk[t->nwork - 1];
    if (k < opt_inline_degree(t->g, v)) {
      t->wk[t->nwork - 1]++;
      const uint32_t w = opt_inline_edge(t->g, v, k);
      if (t->index[w] == MIR_NONE) {
        il_tarjan_visit(t, w);
      } else if (t->on[w] && t->index[w] < t->low[v]) {
        t->low[v] = t->index[w];
      }
      continue;
    }
    t->nwork--;
    if (t->nwork > 0) {
      const uint32_t p = t->wv[t->nwork - 1];
      t->low[p] = t->low[v] < t->low[p] ? t->low[v] : t->low[p];
    }
    if (t->low[v] == t->index[v]) {
      t->out.start[t->out.ncomps++] = t->nout;
      for (uint32_t w = MIR_NONE; w != v;) {
        w = t->stack[--t->nstack];
        t->on[w] = false;
        t->out.nodes[t->nout++] = w;
      }
    }
  }
}

static IlSccs il_sccs(MsArena *arena, const OptInlineGraph *g) {
  const uint32_t n = il_graph_nodes(g);
  IlTarjan t = {
    .g = g,
    .index = opt_new_u32_none(arena, n),
    .low = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n),
    .stack = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n),
    .wv = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n),
    .wk = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n),
    .on = MS_ARENA_NEW_ARRAY_UNINIT(arena, bool, n),
    .out = {.nodes = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n),
            .start = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)n + 1)},
  };
  for (uint32_t root = 0; root < n; root++) {
    if (t.index[root] == MIR_NONE) {
      il_tarjan_from(&t, root);
    }
  }
  t.out.start[t.out.ncomps] = t.nout;
  return t.out;
}

static bool *il_cyclic_from_sccs(MsArena *arena, const OptInlineGraph *g, const IlSccs *s) {
  bool *out = MS_ARENA_NEW_ARRAY(arena, bool, il_graph_nodes(g));
  for (uint32_t c = 0; c < s->ncomps; c++) {
    const uint32_t first = s->nodes[s->start[c]];
    bool loops = s->start[c + 1] - s->start[c] > 1;
    for (uint32_t k = 0; k < opt_inline_degree(g, first) && !loops; k++) {
      loops = opt_inline_edge(g, first, k) == first;
    }
    for (uint32_t j = s->start[c]; loops && j < s->start[c + 1]; j++) {
      out[s->nodes[j]] = true;
    }
  }
  return out;
}

bool *opt_inline_cyclic(MsArena *arena, const OptInlineGraph *g) {
  const IlSccs s = il_sccs(arena, g);
  return il_cyclic_from_sccs(arena, g, &s);
}

static bool *opt_blocks_in_loops(MsArena *arena, const MirFunc *f) {
  OptInlineGraph g = {.n = (uint32_t)f->blocks.len};
  g.off = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)g.n + 1);
  uint32_t total = 0;
  for (uint32_t b = 0; b < g.n; b++) {
    g.off[b] = total;
    total += mir_term_ntargets(&f->blocks.ptr[b].term);
  }
  g.off[g.n] = total;
  g.to = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, total);
  for (uint32_t b = 0; b < g.n; b++) {
    for (uint32_t k = 0; k < g.off[b + 1] - g.off[b]; k++) {
      g.to[g.off[b] + k] = mir_term_target_const(&f->blocks.ptr[b].term, k)->block;
    }
  }
  return opt_inline_cyclic(arena, &g);
}

static bool *il_cycle_breakers(MsArena *arena, const OptInlineGraph *g, uint32_t entry) {
  const uint32_t n = il_graph_nodes(g);
  uint8_t *state = MS_ARENA_NEW_ARRAY(arena, uint8_t, n);
  bool *out = MS_ARENA_NEW_ARRAY(arena, bool, n);
  uint32_t *sv = MS_ARENA_NEW_ARRAY(arena, uint32_t, n);
  uint32_t *sk = MS_ARENA_NEW_ARRAY(arena, uint32_t, n);
  const uint32_t first = entry == MIR_NONE ? 0u : 1u;
  for (uint32_t r = 0; r < g->n + first; r++) {
    const uint32_t root = first == 1 ? (r == 0 ? entry : r - 1) : r;
    if (state[root] != 0) {
      continue;
    }
    state[root] = 1;
    sv[0] = root;
    sk[0] = 0;
    for (uint32_t depth = 1; depth > 0;) {
      const uint32_t v = sv[depth - 1];
      if (sk[depth - 1] >= opt_inline_degree(g, v)) {
        state[v] = 2;
        depth--;
        continue;
      }
      const uint32_t w = opt_inline_edge(g, v, sk[depth - 1]++);
      if (state[w] == 0) {
        state[w] = 1;
        sv[depth] = w;
        sk[depth++] = 0;
      } else if (state[w] == 1) {
        out[w == g->n ? v : w] = true;
      }
    }
  }
  return out;
}

/* ---- inlining one call ---- */

typedef struct IlMap {
  const MirValue *value;
  const MirBlock *block;
  uint32_t scope_base;
} IlMap;

static MirTarget il_map_target(MirModule *m, const IlMap *map, const MirTarget *t) {
  MirTarget out = {.block = map->block[t->block], .nargs = t->nargs};
  out.args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)t->nargs + 1);
  for (uint32_t i = 0; i < t->nargs; i++) {
    out.args[i] = map->value[t->args[i]];
  }
  return out;
}

static MirLoc il_map_loc(const IlMap *map, MirLoc l, MirLoc call) {
  if (l.line == 0 && l.scope == 0) {
    return call;
  }
  l.scope += map->scope_base + 1;
  return l;
}

static MirInst il_map_inst(MirModule *m, const IlMap *map, const MirInst *in, MirLoc call_loc) {
  MirInst out = *in;
  out.args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)in->nargs + 1);
  for (uint32_t i = 0; i < in->nargs; i++) {
    out.args[i] = map->value[in->args[i]];
  }
  out.res = in->res == MIR_NONE ? MIR_NONE : map->value[in->res];
  out.loc = il_map_loc(map, in->loc, call_loc);
  return out;
}

static MirTerm il_map_term(MirModule *m, MirFunc *f, const IlMap *map, const MirBlockData *cb,
                           MirBlock cont, MirLoc call_loc, MirBlockData *dst) {
  MirTerm t = cb->term;
  switch (cb->term.kind) {
  case MT_BR:
    t.a = il_map_target(m, map, &cb->term.a);
    break;
  case MT_CONDBR:
    t.value = map->value[cb->term.value];
    t.a = il_map_target(m, map, &cb->term.a);
    t.b = il_map_target(m, map, &cb->term.b);
    break;
  case MT_SWITCH:
    t.value = map->value[cb->term.value];
    t.b = il_map_target(m, map, &cb->term.b);
    t.cases = MS_ARENA_NEW_ARRAY(&m->arena, MirCase, (size_t)cb->term.ncases + 1);
    for (uint32_t c = 0; c < cb->term.ncases; c++) {
      t.cases[c].value = cb->term.cases[c].value;
      t.cases[c].target = il_map_target(m, map, &cb->term.cases[c].target);
    }
    break;
  case MT_RET: {
    MirValue arg = cb->term.value == MIR_NONE ? MIR_NONE : map->value[cb->term.value];
    if (arg == MIR_NONE) {
      arg = mir_new_value(f, MIR_VOID);
      dst->insts.ptr[dst->insts.len++] =
        opt_inst_make(m, MOP_VoidConst, NULL, 0, (MirImm){0}, arg, il_map_loc(map, cb->term_loc, call_loc));
    }
    opt_term_set_br(&t, (MirTarget){.block = cont, .args = mir_args_copy(m, &arg, 1), .nargs = 1});
    break;
  }
  default:
    break;
  }
  return t;
}

static void il_fill_block(MirModule *m, MirFunc *f, const IlMap *map, const MirBlockData *cb,
                          MirBlock at, MirBlock cont, const MirInst *call) {
  MirBlockData blk = mir_block_empty();
  blk.cold = cb->cold;
  for (uint32_t i = 0; i < cb->params.len; i++) {
    mir_block_param_list_push(&blk.params,
                              (MirBlockParam){map->value[cb->params.ptr[i].value], cb->params.ptr[i].mode});
  }
  mir_inst_list_reserve(&blk.insts, cb->insts.len + 1);
  for (uint32_t i = 0; i < cb->insts.len; i++) {
    const MirInst *in = &cb->insts.ptr[i];
    if (in->op != MOP_DepthEnter) {
      mir_inst_list_push(&blk.insts, il_map_inst(m, map, in, call->loc));
    }
  }
  blk.term = il_map_term(m, f, map, cb, cont, call->loc, &blk);
  blk.term_loc = il_map_loc(map, cb->term_loc, call->loc);
  f->blocks.ptr[at] = blk;
}

static uint32_t il_add_scopes(MirFunc *f, const MirFunc *callee, const MirInst *call) {
  const uint32_t base = (uint32_t)f->scopes.len;
  mir_scope_list_push(&f->scopes,
                      ((MirScope){callee->display != MS_NAME_EMPTY ? callee->display : callee->name,
                                  callee->loc.file, call->loc.scope, call->loc.line}));
  for (uint32_t k = 0; k < callee->scopes.len; k++) {
    MirScope s = callee->scopes.ptr[k];
    s.parent += base + 1;
    mir_scope_list_push(&f->scopes, s);
  }
  return base;
}

static void il_add_names(MirFunc *f, const MirFunc *callee, const MirInst *call, const MirValue *values,
                         uint32_t base) {
  const MirBlockData *entry = &callee->blocks.ptr[0];
  for (uint32_t k = 0; k < callee->names.len; k++) {
    MirNamedValue n = callee->names.ptr[k];
    MirValue value = values[n.value];
    for (uint32_t j = 0; j < entry->params.len; j++) {
      if (entry->params.ptr[j].value == n.value) {
        value = call->args[j];
        break;
      }
    }
    n.value = value;
    n.scope += base + 1;
    mir_named_value_list_push(&f->names, n);
  }
}

uint32_t opt_inline_at(MirModule *m, MirFunc *f, uint32_t bi, uint32_t ii, const MirFunc *callee,
                       bool ret_own) {
  const MirInst call = f->blocks.ptr[bi].insts.ptr[ii];
  MirBlockData *head = &f->blocks.ptr[bi];
  const uint32_t ntail = (uint32_t)(head->insts.len - ii - 1);
  MirBlockData rest = mir_block_empty();
  mir_block_param_list_push(&rest.params, (MirBlockParam){call.res, ret_own ? MM_MOVE : MM_BORROW});
  mir_inst_list_reserve(&rest.insts, ntail + 1);
  for (uint32_t k = 0; k < ntail; k++) {
    mir_inst_list_push(&rest.insts, head->insts.ptr[ii + 1 + k]);
  }
  rest.term = head->term;
  rest.term_loc = head->term_loc;
  head->insts.len = ii;
  const MirBlock cont = mir_new_block(f);
  f->blocks.ptr[cont] = rest;
  MsArena scratch = ms_arena_new();
  const uint32_t scope_base = il_add_scopes(f, callee, &call);
  MirValue *values = MS_ARENA_NEW_ARRAY(&scratch, MirValue, (size_t)callee->values.len + 1);
  for (uint32_t v = 0; v < callee->values.len; v++) {
    values[v] = mir_new_value(f, callee->values.ptr[v]);
  }
  il_add_names(f, callee, &call, values, scope_base);
  MirBlock *blocks = MS_ARENA_NEW_ARRAY(&scratch, MirBlock, (size_t)callee->blocks.len + 1);
  for (uint32_t k = 0; k < callee->blocks.len; k++) {
    blocks[k] = mir_new_block(f);
  }
  const IlMap map = {values, blocks, scope_base};
  for (uint32_t k = 0; k < callee->blocks.len; k++) {
    il_fill_block(m, f, &map, &callee->blocks.ptr[k], blocks[k], cont, &call);
  }
  head = &f->blocks.ptr[bi];
  opt_term_set_br(&head->term, (MirTarget){.block = blocks[0], .args = call.args, .nargs = call.nargs});
  head->term_loc = call.loc;
  ms_arena_free(&scratch);
  return cont;
}

/* ---- choosing call sites ---- */

typedef struct IlSite {
  uint32_t ii, callee;
} IlSite;

typedef struct IlInfo {
  uint32_t size;
  bool valid, has_loop, frame_free, uses_list;
} IlInfo;

typedef struct IlRun {
  MirModule *m;
  MsArena *arena;
  uint32_t fi, budget, grown, nconsts, cconsts, npicks, cpicks;
  const bool *cyc;
  const uint32_t *comp, *sites;
  IlInfo *info;
  bool only_self, has_unroll;
  MirFunc unroll;
  uint8_t *consts;
  bool *in_loop;
  IlSite *picks;
} IlRun;

static void il_note_consts(IlRun *r, uint32_t first_block) {
  const MirFunc *f = &r->m->funcs.ptr[r->fi];
  if (r->consts == NULL || f->values.len > r->cconsts) {
    uint32_t cap = r->cconsts == 0 ? 64 : r->cconsts;
    while (cap < f->values.len) {
      cap *= 2;
    }
    uint8_t *grown = MS_ARENA_NEW_ARRAY(r->arena, uint8_t, cap);
    if (r->consts != NULL) {
      __builtin_memcpy(grown, r->consts, r->nconsts);
    }
    r->consts = grown;
    r->cconsts = cap;
  }
  r->nconsts = (uint32_t)f->values.len;
  for (uint32_t b = first_block; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if ((in->op == MOP_IConst || in->op == MOP_FConst || in->op == MOP_BConst) && in->res != MIR_NONE) {
        r->consts[in->res] = 1;
      }
    }
  }
}

static bool il_has_loop(const MirFunc *f) {
  MsArena arena = ms_arena_new();
  MirBlock *order = NULL;
  const uint32_t count = mir_rpo(&arena, f, &order);
  uint32_t *pos = opt_new_u32_none(&arena, f->blocks.len);
  for (uint32_t i = 0; i < count; i++) {
    pos[order[i]] = i;
  }
  bool loops = false;
  for (uint32_t i = 0; i < count && !loops; i++) {
    const MirTerm *t = &f->blocks.ptr[order[i]].term;
    for (uint32_t k = 0; k < mir_term_ntargets(t) && !loops; k++) {
      loops = pos[mir_term_target_const(t, k)->block] <= i;
    }
  }
  ms_arena_free(&arena);
  return loops;
}

static bool il_has_check(const MirFunc *f) {
  return f->blocks.len > 0 && f->blocks.ptr[0].insts.len > 0 && f->blocks.ptr[0].insts.ptr[0].op == MOP_DepthEnter;
}

static bool il_frame_free(const MirFunc *f) {
  for (size_t b = 0; b < f->blocks.len; b++) {
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      switch ((MirOp)f->blocks.ptr[b].insts.ptr[i].op) {
      case MOP_Slot: case MOP_Call: case MOP_CallInd: case MOP_CallMethod: case MOP_CallRt:
        return false;
      default:
        break;
      }
    }
  }
  return true;
}

static bool il_uses_list(const MirModule *m, const MirFunc *f) {
  if (mir_ty_data(m, f->ret)->kind == MK_LIST) {
    return true;
  }
  for (uint32_t i = 0; i < f->nparams; i++) {
    if (mir_ty_data(m, f->params[i].ty)->kind == MK_LIST) {
      return true;
    }
  }
  return false;
}

static const IlInfo *il_func_info(IlRun *r, uint32_t gi) {
  IlInfo *info = &r->info[gi];
  if (!info->valid) {
    const MirFunc *f = &r->m->funcs.ptr[gi];
    info->size = mir_inst_count(f);
    info->has_loop = il_has_loop(f);
    info->frame_free = il_frame_free(f);
    info->uses_list = il_uses_list(r->m, f);
    info->valid = true;
  }
  return info;
}

static bool il_auto_ok(IlRun *r, uint32_t bi, const MirInst *inst, const IlInfo *info) {
  if (info->has_loop) {
    if (r->in_loop == NULL) {
      r->in_loop = opt_blocks_in_loops(r->arena, &r->m->funcs.ptr[r->fi]);
    }
    const bool list_stage = info->uses_list && (r->sites[inst->imm.a] == 1 || info->size <= 30u);
    if (!r->in_loop[bi] && !list_stage) {
      return false;
    }
  }
  uint32_t limit = r->m->inline_base != 0 ? r->m->inline_base : OPT_INLINE_BASE_THRESHOLD;
  if (r->m->funcs.ptr[r->fi].runs_once && limit > OPT_INLINE_COMPACT_THRESHOLD) {
    limit = OPT_INLINE_COMPACT_THRESHOLD;
  }
  if (r->sites[inst->imm.a] == 1) {
    limit += IL_SINGLE_CALLER_BONUS;
  }
  for (uint32_t i = 0; i < inst->nargs; i++) {
    limit += (inst->args[i] < r->nconsts && r->consts[inst->args[i]]) ? IL_CONST_ARG_BONUS : 0u;
  }
  return info->size <= limit && r->grown + info->size <= r->budget;
}

static bool il_choose(IlRun *r, uint32_t bi, const MirInst *inst) {
  const uint32_t gi = inst->imm.a;
  if (gi == r->fi && r->has_unroll) {
    return true;
  }
  const MirFunc *callee = &r->m->funcs.ptr[gi];
  if (r->only_self || callee->blocks.len == 0 || gi == r->fi || (r->cyc[gi] && il_has_check(callee))) {
    return false;
  }
  const bool inlinable_kind = callee->kind == MFK_NORMAL || callee->kind == MFK_METHOD ||
                              (callee->kind == MFK_CLOSURE && callee->ncaptures == 0);
  if (!inlinable_kind || (r->cyc[gi] && r->comp[gi] != r->comp[r->fi] && callee->inline_hint != MINL_ALWAYS)) {
    return false;
  }
  const IlInfo *info = il_func_info(r, gi);
  const bool ok = callee->inline_hint == MINL_ALWAYS ||
                  (callee->inline_hint == MINL_AUTO && (!r->cyc[r->fi] || info->frame_free) &&
                   il_auto_ok(r, bi, inst, info));
  if (ok) {
    r->grown += info->size;
  }
  return ok;
}

static bool il_inline_block(IlRun *r, uint32_t bi) {
  MirFunc *f = &r->m->funcs.ptr[r->fi];
  r->npicks = 0;
  for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
    const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
    uint32_t gi = 0;
    if (il_call_target(inst, &gi) && il_choose(r, bi, inst)) {
      OPT_PUSH(r->arena, r->picks, r->npicks, r->cpicks, IlSite, ((IlSite){ii, gi}));
    }
  }
  for (uint32_t k = r->npicks; k > 0; k--) {
    const IlSite s = r->picks[k - 1];
    const MirFunc *callee = (s.callee == r->fi && r->has_unroll) ? &r->unroll : &r->m->funcs.ptr[s.callee];
    const bool ret_own = mir_needs_drop(r->m, callee->ret) && !callee->ret_borrowed;
    const MirBlock cont = opt_inline_at(r->m, f, bi, s.ii, callee, ret_own);
    il_note_consts(r, cont + 1);
  }
  return r->npicks > 0;
}

static bool il_unrollable(const MirModule *m, uint32_t fi) {
  const MirFunc *f = &m->funcs.ptr[fi];
  if (f->inline_hint != MINL_AUTO || f->kind != MFK_NORMAL) {
    return false;
  }
  uint32_t calls = 0;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      uint32_t callee = 0;
      calls += (il_call_target(&f->blocks.ptr[b].insts.ptr[i], &callee) && callee == fi) ? 1u : 0u;
    }
  }
  return calls > 0 && calls <= 2 && mir_inst_count(f) <= IL_SELF_UNROLL_MAX_SIZE;
}

static bool il_inline_sites(MirModule *m, MsArena *arena, uint32_t fi, const bool *cyc, const uint32_t *comp,
                            const uint32_t *sites, IlInfo *info, bool only_self) {
  IlRun r = {
    .m = m,
    .arena = arena,
    .fi = fi,
    .budget = mir_inst_count(&m->funcs.ptr[fi]) * OPT_INLINE_GROWTH_FACTOR + OPT_INLINE_GROWTH_SLACK,
    .cyc = cyc,
    .comp = comp,
    .sites = sites,
    .info = info,
    .only_self = only_self,
    .has_unroll = il_unrollable(m, fi),
  };
  if (r.has_unroll) {
    opt_func_deep_clone(m, &m->funcs.ptr[fi], &r.unroll);
  }
  il_note_consts(&r, 0);
  bool changed = false;
  for (uint32_t bi = (uint32_t)m->funcs.ptr[fi].blocks.len; bi > 0; bi--) {
    changed |= il_inline_block(&r, bi - 1);
  }
  if (r.has_unroll) {
    if (changed) {
      m->funcs.ptr[fi].inline_hint = MINL_NEVER;
    }
    mir_func_release(&r.unroll);
  }
  if (changed) {
    info[fi].valid = false;
  }
  return changed;
}

static bool il_inline_calls(MirModule *m) {
  MsArena arena = ms_arena_new();
  const OptInlineGraph g = opt_inline_direct_graph(&arena, m);
  const IlSccs s = il_sccs(&arena, &g);
  const bool *cyc = il_cyclic_from_sccs(&arena, &g, &s);
  uint32_t *comp = MS_ARENA_NEW_ARRAY(&arena, uint32_t, m->funcs.len);
  for (uint32_t c = 0; c < s.ncomps; c++) {
    for (uint32_t j = s.start[c]; j < s.start[c + 1]; j++) {
      comp[s.nodes[j]] = c;
    }
  }
  uint32_t *sites = MS_ARENA_NEW_ARRAY(&arena, uint32_t, m->funcs.len);
  IlInfo *info = MS_ARENA_NEW_ARRAY(&arena, IlInfo, m->funcs.len);
  for (uint32_t i = 0; i < g.off[g.n]; i++) {
    sites[g.to[i]]++;
  }
  bool changed = false;
  for (uint32_t j = 0; j < g.n; j++) {
    const uint32_t fi = s.nodes[j];
    changed |= il_inline_sites(m, &arena, fi, cyc, comp, sites, info, false);
    if (m->funcs.ptr[fi].inline_hint == MINL_AUTO && il_unrollable(m, fi)) {
      changed |= il_inline_sites(m, &arena, fi, cyc, comp, sites, info, true);
    }
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- dead functions ---- */

static void il_root1(uint32_t fn1, bool *out) {
  if (fn1 != 0) {
    out[fn1 - 1] = true;
  }
}

static void il_remap1(uint32_t *slot1, const uint32_t *map) {
  if (*slot1 != 0) {
    *slot1 = map[*slot1 - 1] + 1;
  }
}

void opt_external_roots(const MirModule *m, bool *out) {
  if (m->entry != MIR_NONE) {
    out[m->entry] = true;
  }
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    if (m->funcs.ptr[i].linkage == ML_EXPORT) {
      out[i] = true;
    }
  }
  for (uint32_t v = 0; v < m->vtables.len; v++) {
    for (uint32_t k = 0; k < m->vtables.ptr[v].nmethods; k++) {
      out[m->vtables.ptr[v].methods[k]] = true;
    }
    il_root1(m->vtables.ptr[v].close_drop, out);
  }
  for (uint32_t g = 0; g < m->desc_glue.len; g++) {
    out[m->desc_glue.ptr[g].eq] = out[m->desc_glue.ptr[g].hash] = true;
  }
  for (uint32_t t = 0; t < m->type_defs.len; t++) {
    const MirTypeDef *td = &m->type_defs.ptr[t];
    for (uint32_t f = 0; f < td->nfields; f++) {
      il_root1(td->fields[f].default_fn1, out);
    }
    il_root1(td->text_fn1, out);
    il_root1(td->json_fn1, out);
  }
  for (uint32_t a = 0; a < m->alts.len; a++) {
    il_root1(m->alts.ptr[a].text_fn1, out);
    il_root1(m->alts.ptr[a].tree_fn1, out);
    il_root1(m->alts.ptr[a].json_fn1, out);
  }
  for (uint32_t o = 0; o < m->obj_hooks.len; o++) {
    il_root1(m->obj_hooks.ptr[o].text_fn1, out);
    il_root1(m->obj_hooks.ptr[o].json_fn1, out);
  }
}

static bool il_remove_dead(MirModule *m) {
  MsArena arena = ms_arena_new();
  bool *live = MS_ARENA_NEW_ARRAY(&arena, bool, m->funcs.len);
  bool *roots = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)m->funcs.len + 1);
  opt_external_roots(m, roots);
  uint32_t *stack = NULL, n = 0, cap = 0;
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    if (roots[i]) {
      OPT_PUSH(&arena, stack, n, cap, uint32_t, i);
    }
  }
  if (n == 0) {
    ms_arena_free(&arena);
    return false;
  }
  while (n > 0) {
    const uint32_t i = stack[--n];
    if (live[i]) {
      continue;
    }
    live[i] = true;
    const MirFunc *f = &m->funcs.ptr[i];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t k = 0; k < f->blocks.ptr[b].insts.len; k++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[k];
        if (in->imm.tag == MI_FUNC && !live[in->imm.a]) {
          OPT_PUSH(&arena, stack, n, cap, uint32_t, in->imm.a);
        }
      }
    }
    for (uint32_t k = 0; k < f->ncapture_closers; k++) {
      if (!live[f->capture_closers[k].func]) {
        OPT_PUSH(&arena, stack, n, cap, uint32_t, f->capture_closers[k].func);
      }
    }
  }
  bool all = true;
  for (uint32_t i = 0; i < m->funcs.len && all; i++) {
    all = live[i];
  }
  if (all) {
    ms_arena_free(&arena);
    return false;
  }
  uint32_t *map = opt_new_u32_none(&arena, m->funcs.len), next = 0;
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    if (live[i]) {
      map[i] = next;
      m->funcs.ptr[next++] = m->funcs.ptr[i];
    } else {
      mir_func_release(&m->funcs.ptr[i]);
    }
  }
  m->funcs.len = next;
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    MirFunc *f = &m->funcs.ptr[i];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t k = 0; k < f->blocks.ptr[b].insts.len; k++) {
        MirInst *in = &f->blocks.ptr[b].insts.ptr[k];
        if (in->imm.tag == MI_FUNC) {
          in->imm.a = map[in->imm.a];
        }
      }
    }
    for (uint32_t k = 0; k < f->ncapture_closers; k++) {
      f->capture_closers[k].func = map[f->capture_closers[k].func];
    }
  }
  for (uint32_t v = 0; v < m->vtables.len; v++) {
    for (uint32_t k = 0; k < m->vtables.ptr[v].nmethods; k++) {
      m->vtables.ptr[v].methods[k] = map[m->vtables.ptr[v].methods[k]];
    }
    il_remap1(&m->vtables.ptr[v].close_drop, map);
  }
  for (uint32_t g = 0; g < m->desc_glue.len; g++) {
    m->desc_glue.ptr[g].eq = map[m->desc_glue.ptr[g].eq];
    m->desc_glue.ptr[g].hash = map[m->desc_glue.ptr[g].hash];
  }
  for (uint32_t t = 0; t < m->type_defs.len; t++) {
    MirTypeDef *td = &m->type_defs.ptr[t];
    for (uint32_t f = 0; f < td->nfields; f++) {
      il_remap1(&td->fields[f].default_fn1, map);
    }
    il_remap1(&td->text_fn1, map);
    il_remap1(&td->json_fn1, map);
  }
  for (uint32_t a = 0; a < m->alts.len; a++) {
    il_remap1(&m->alts.ptr[a].tree_fn1, map);
    il_remap1(&m->alts.ptr[a].text_fn1, map);
    il_remap1(&m->alts.ptr[a].json_fn1, map);
  }
  for (uint32_t o = 0; o < m->obj_hooks.len; o++) {
    il_remap1(&m->obj_hooks.ptr[o].text_fn1, map);
    il_remap1(&m->obj_hooks.ptr[o].json_fn1, map);
  }
  m->entry = m->entry == MIR_NONE ? MIR_NONE : map[m->entry];
  mir_funcs_reindex(m);
  ms_arena_free(&arena);
  return true;
}

/* ---- recursion checks ---- */

static bool il_strip_checks(MirFunc *f) {
  bool changed = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b];
    uint32_t kept = 0;
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      if (blk->insts.ptr[i].op != MOP_DepthEnter) {
        blk->insts.ptr[kept++] = blk->insts.ptr[i];
      }
    }
    changed |= kept != blk->insts.len;
    blk->insts.len = kept;
  }
  return changed;
}

static bool il_has_indirect_call(const MirModule *m, const MirFunc *f) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      if (inst->op == MOP_CallInd || inst->op == MOP_CallMethod) {
        return true;
      }
      if (inst->op == MOP_Call && inst->imm.tag == MI_FUNC && inst->imm.a < m->funcs.len &&
          m->funcs.ptr[inst->imm.a].linkage == ML_IMPORT) {
        return true;
      }
      if (inst->op == MOP_CallRt && inst->imm.tag == MI_EXT) {
        const MirExtern *ext = &m->externs.ptr[inst->imm.a];
        if (!ext->leaf && !ext->pure && ext->role != MR_UNWINDING) {
          return true;
        }
      }
    }
  }
  return false;
}

static bool il_strip_depth(MirModule *m, bool early) {
  MsArena arena = ms_arena_new();
  OptInlineGraph g = opt_inline_direct_graph(&arena, m);
  uint32_t *itargets = MS_ARENA_NEW_ARRAY(&arena, uint32_t, m->funcs.len + 2 * m->desc_glue.len);
  bool *indirect = MS_ARENA_NEW_ARRAY(&arena, bool, m->funcs.len);
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    indirect[i] = il_has_indirect_call(m, &m->funcs.ptr[i]);
    if (m->funcs.ptr[i].kind != MFK_NORMAL || m->funcs.ptr[i].linkage == ML_EXPORT) {
      itargets[g.nit++] = i;
    }
  }
  for (size_t k = 0; k < m->desc_glue.len; k++) {
    itargets[g.nit++] = m->desc_glue.ptr[k].eq;
    itargets[g.nit++] = m->desc_glue.ptr[k].hash;
  }
  g.indirect = indirect;
  g.itargets = itargets;
  const bool *checked = il_cycle_breakers(&arena, &g, m->entry);
  const bool *cyc = opt_inline_cyclic(&arena, &g);
  bool changed = false;
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    if (!checked[i] && !(early && !cyc[i])) {
      changed |= il_strip_checks(&m->funcs.ptr[i]);
    }
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- entry points ---- */

static bool il_inline_always_func(MirModule *m, uint32_t fi, const bool *is_always) {
  MirFunc *f = &m->funcs.ptr[fi];
  bool changed = false;
  for (uint32_t bi = (uint32_t)f->blocks.len; bi > 0; bi--) {
    const uint32_t ninsts = (uint32_t)f->blocks.ptr[bi - 1].insts.len;
    for (uint32_t ii = ninsts; ii > 0; ii--) {
      uint32_t gi = 0;
      if (il_call_target(&f->blocks.ptr[bi - 1].insts.ptr[ii - 1], &gi) && gi != fi && is_always[gi]) {
        const MirFunc *callee = &m->funcs.ptr[gi];
        (void)opt_inline_at(m, f, bi - 1, ii - 1, callee, mir_needs_drop(m, callee->ret) && !callee->ret_borrowed);
        changed = true;
      }
    }
  }
  return changed;
}

bool opt_inline_always(MirModule *m) {
  const uint32_t n = (uint32_t)m->funcs.len;
  MsArena arena = ms_arena_new();
  bool *is_always = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1);
  bool any = false;
  for (uint32_t fi = 0; fi < n; fi++) {
    const MirFunc *f = &m->funcs.ptr[fi];
    if (f->inline_hint == MINL_ALWAYS && f->kind == MFK_NORMAL && f->blocks.len > 0 && !il_has_check(f)) {
      is_always[fi] = true;
      any = true;
    }
  }
  bool changed = false;
  if (any) {
    for (uint32_t round = 0; round < 8; round++) {
      bool step = false;
      for (uint32_t fi = 0; fi < n; fi++) {
        if (is_always[fi]) {
          step |= il_inline_always_func(m, fi, is_always);
        }
      }
      changed |= step;
      if (!step) {
        break;
      }
    }
    for (uint32_t fi = 0; fi < n; fi++) {
      if (!is_always[fi]) {
        changed |= il_inline_always_func(m, fi, is_always);
      }
    }
  }
  ms_arena_free(&arena);
  if (changed) {
    (void)il_remove_dead(m);
  }
  return changed;
}

bool opt_inline(MirModule *m) {
  bool changed = opt_inline_specialize_sort_thunks(m);
  if (!opt_pass_off("sortgen")) {
    changed |= opt_sortgen(m);
  }
  changed |= opt_inline_specialize_closure_args(m);
  changed |= il_strip_depth(m, true);
  changed |= il_inline_calls(m);
  changed |= opt_inline_specialize_closure_args(m);
  for (uint32_t round = 0; round < 4; round++) {
    bool step = opt_inline_specialize_iface_args(m);
    step |= opt_inline_ifaces(m);
    if (!step) {
      break;
    }
    changed = true;
    changed |= il_inline_calls(m);
  }
  changed |= opt_inline_fuse_captured(m);
  changed |= opt_inline_closures(m);
  changed |= il_strip_depth(m, false);
  changed |= il_remove_dead(m);
  return changed;
}
