/* The control-flow half of `simplify`: trivial block-parameter elimination, block merging,
 * jump threading, and dominator-scoped value numbering. */
#include "compiler/opt/opt_internal.h"

/* ---- block parameters ---- */

/* The edges entering each block as targets: block b's are `edge[start[b]..start[b + 1]]`. */
static const MirTarget **sf_incoming(MsArena *arena, const MirFunc *f, uint32_t **start) {
  uint32_t *st = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->blocks.len + 1);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirTerm *t = &f->blocks.ptr[bi].term;
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      st[mir_term_target_const(t, s)->block + 1]++;
    }
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    st[b + 1] += st[b];
  }
  uint32_t *fill = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)f->blocks.len + 1);
  __builtin_memcpy(fill, st, sizeof(uint32_t) * f->blocks.len);
  const MirTarget **edge = MS_ARENA_NEW_ARRAY_UNINIT(arena, const MirTarget *, (size_t)st[f->blocks.len] + 1);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirTerm *t = &f->blocks.ptr[bi].term;
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      const MirTarget *tg = mir_term_target_const(t, s);
      edge[fill[tg->block]++] = tg;
    }
  }
  *start = st;
  return edge;
}

static MirValue sf_single_incoming(const MirTarget *const *edge, const uint32_t *start,
                                   uint32_t bi, uint32_t pi, MirValue self) {
  MirValue single = MIR_NONE;
  for (uint32_t k = start[bi]; k < start[bi + 1]; k++) {
    const MirValue a = edge[k]->args[pi];
    if (a == self) {
      continue;
    }
    if (single == MIR_NONE) {
      single = a;
    } else if (single != a) {
      return MIR_NONE;
    }
  }
  return single;
}

typedef struct SfParams {
  MirModule *m;
  MirFunc *f;
  const MirTarget **edge;
  uint32_t *start;
  MirBlock *defb;
  uint32_t *uses;
  uint8_t **drop;
  OptSubst subst;
  bool any;
} SfParams;

static void sf_classify_params(SfParams *s, uint32_t bi) {
  const MirBlockData *b = &s->f->blocks.ptr[bi];
  for (uint32_t pi = 0; pi < b->params.len; pi++) {
    const MirBlockParam *p = &b->params.ptr[pi];
    const bool droppable = mir_needs_drop(s->m, s->f->values.ptr[p->value]);
    if (s->uses[p->value] == 0 && (p->mode != MM_MOVE || !droppable)) {
      s->drop[bi][pi] = 1;
      s->any = true;
      continue;
    }
    if (s->start[bi + 1] == s->start[bi]) {
      continue;
    }
    const MirValue v = sf_single_incoming(s->edge, s->start, bi, pi, p->value);
    if (v != MIR_NONE && s->defb[v] != bi) {
      opt_subst_set(&s->subst, p->value, v);
      s->drop[bi][pi] = 1;
      s->any = true;
    }
  }
}

static void sf_remove_args(MirTarget *t, const uint8_t *drop, uint32_t nparams) {
  uint32_t kept = 0;
  for (uint32_t k = 0; k < t->nargs; k++) {
    if (k >= nparams || !drop[k]) {
      t->args[kept++] = t->args[k];
    }
  }
  t->nargs = kept;
}

/* Removes block parameters that always receive one value (or themselves), and parameters nobody
 * reads. Droppable parameters are only removed when borrowed. */
bool opt_simplify_phis_func(MirModule *m, MirFunc *f) {
  mir_func_compact_blocks(f);
  size_t non_entry_params = 0;
  for (uint32_t bi = 1; bi < f->blocks.len; bi++) {
    non_entry_params += f->blocks.ptr[bi].params.len;
  }
  if (non_entry_params == 0) {
    return false;
  }
  MsArena arena = ms_arena_new();
  SfParams s = {
    .m = m,
    .f = f,
    .defb = opt_def_blocks(&arena, f),
    .uses = mir_use_counts(&arena, f),
    .subst = opt_subst_new(&arena, (uint32_t)f->values.len),
  };
  s.edge = sf_incoming(&arena, f, &s.start);
  const size_t total_params = f->blocks.ptr[0].params.len + non_entry_params;
  uint8_t *drop_buf = MS_ARENA_NEW_ARRAY(&arena, uint8_t, total_params + 1);
  s.drop = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint8_t *, (size_t)f->blocks.len + 1);
  size_t off = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    s.drop[bi] = drop_buf + off;
    off += f->blocks.ptr[bi].params.len;
  }
  for (uint32_t bi = 1; bi < f->blocks.len; bi++) {
    if (f->blocks.ptr[bi].params.len > 0) {
      sf_classify_params(&s, bi);
    }
  }
  if (s.any) {
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      MirTerm *t = &f->blocks.ptr[bi].term;
      for (uint32_t k = 0; k < mir_term_ntargets(t); k++) {
        MirTarget *tg = mir_term_target(t, k);
        sf_remove_args(tg, s.drop[tg->block], (uint32_t)f->blocks.ptr[tg->block].params.len);
      }
    }
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      MirBlockData *b = &f->blocks.ptr[bi];
      uint32_t kept = 0;
      for (uint32_t pi = 0; pi < b->params.len; pi++) {
        if (!s.drop[bi][pi]) {
          b->params.ptr[kept++] = b->params.ptr[pi];
        }
      }
      b->params.len = kept;
    }
    opt_subst_apply(f, &s.subst);
  }
  ms_arena_free(&arena);
  return s.any;
}

/* ---- block merging and jump threading ---- */

static bool sb_has_value(const MirValue *v, uint32_t n, MirValue x) {
  for (uint32_t k = 0; k < n; k++) {
    if (v[k] == x) {
      return true;
    }
  }
  return false;
}

static bool sb_merge_blocks(MirFunc *f) {
  MsArena arena = ms_arena_new();
  uint32_t *edges = MS_ARENA_NEW_ARRAY(&arena, uint32_t, f->blocks.len);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirTerm *t = &f->blocks.ptr[bi].term;
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      edges[mir_term_target_const(t, s)->block]++;
    }
  }
  bool can_merge = false;
  for (uint32_t p = 0; p < f->blocks.len; p++) {
    if (f->blocks.ptr[p].term.kind == MT_BR) {
      const uint32_t b = f->blocks.ptr[p].term.a.block;
      if (b != 0 && b != p && edges[b] == 1) {
        can_merge = true;
        break;
      }
    }
  }
  if (!can_merge) {
    ms_arena_free(&arena);
    return false;
  }
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  bool merged = false;
  for (uint32_t p = 0; p < f->blocks.len; p++) {
    while (f->blocks.ptr[p].term.kind == MT_BR) {
      const MirTarget t = f->blocks.ptr[p].term.a;
      const uint32_t b = t.block;
      if (b == 0 || b == p || edges[b] != 1) {
        break;
      }
      merged = true;
      MirBlockData bd = f->blocks.ptr[b];
      f->blocks.ptr[b] = mir_block_empty();
      opt_block_append(&f->blocks.ptr[p], bd.insts.ptr, (uint32_t)bd.insts.len);
      mir_inst_list_free(&bd.insts);
      f->blocks.ptr[p].term = bd.term;
      f->blocks.ptr[p].term_loc = bd.term_loc;
      for (uint32_t k = 0; k < bd.params.len && k < t.nargs; k++) {
        opt_subst_set(&subst, bd.params.ptr[k].value, t.args[k]);
      }
      mir_block_param_list_free(&bd.params);
    }
  }
  if (merged) {
    opt_subst_apply(f, &subst);
    mir_func_compact_blocks(f);
  }
  ms_arena_free(&arena);
  return merged;
}

static bool sb_thread_block(MirModule *m, MirFunc *f, OptIdList *preds, MsArena *arena, uint32_t b,
                            const uint32_t *uses, uint32_t *forward) {
  if (f->blocks.ptr[b].insts.len != 0 || f->blocks.ptr[b].term.kind != MT_BR) {
    return false;
  }
  MirTarget t = f->blocks.ptr[b].term.a;
  if (t.block == b) {
    return false;
  }
  const MirBlockData *blk = &f->blocks.ptr[b];
  if (blk->params.len == 0 && t.nargs == 0) {
    uint32_t final = t.block;
    while (forward[final] != MIR_NONE) {
      final = forward[final];
    }
    if (final == b) {
      return false;
    }
    forward[b] = final;
    t.block = final;
  }
  for (uint32_t k = 0; k < blk->params.len; k++) {
    uint32_t in_args = 0;
    for (uint32_t a = 0; a < t.nargs; a++) {
      in_args += t.args[a] == blk->params.ptr[k].value;
    }
    if (uses[blk->params.ptr[k].value] != in_args) {
      return false;
    }
  }
  bool did = false;
  const OptIdList taken = preds[b];
  preds[b] = (OptIdList){0};
  for (uint32_t k = 0; k < taken.n; k++) {
    const uint32_t pb = taken.v[k];
    if (pb == b) {
      opt_id_push(arena, &preds[b], pb);
      continue;
    }
    MirTerm *term = &f->blocks.ptr[pb].term;
    for (uint32_t s = 0; s < mir_term_ntargets(term); s++) {
      MirTarget *e = mir_term_target(term, s);
      if (e->block != b) {
        continue;
      }
      MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, t.nargs + 1);
      for (uint32_t a = 0; a < t.nargs; a++) {
        uint32_t pos = 0;
        while (pos < blk->params.len && blk->params.ptr[pos].value != t.args[a]) {
          pos++;
        }
        args[a] = pos < blk->params.len ? e->args[pos] : t.args[a];
      }
      e->block = t.block;
      e->args = args;
      e->nargs = t.nargs;
      did = true;
    }
    opt_id_push(arena, &preds[t.block], pb);
  }
  return did;
}

static OptIdList *sb_pred_blocks(MsArena *arena, const MirFunc *f) {
  OptIdList *preds = MS_ARENA_NEW_ARRAY(arena, OptIdList, (size_t)f->blocks.len + 1);
  for (uint32_t pb = 0; pb < f->blocks.len; pb++) {
    const MirTerm *t = &f->blocks.ptr[pb].term;
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      OptIdList *l = &preds[mir_term_target_const(t, s)->block];
      if (l->n == 0 || l->v[l->n - 1] != pb) {
        opt_id_push(arena, l, pb);
      }
    }
  }
  return preds;
}

static bool sb_thread_edges(MirModule *m, MirFunc *f) {
  bool any_empty_br = false;
  for (uint32_t b = 1; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    if (blk->insts.len == 0 && blk->term.kind == MT_BR && blk->term.a.block != b) {
      any_empty_br = true;
      break;
    }
  }
  if (!any_empty_br) {
    return false;
  }
  MsArena arena = ms_arena_new();
  uint32_t *uses = mir_use_counts(&arena, f);
  OptIdList *preds = sb_pred_blocks(&arena, f);
  uint32_t *forward = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint32_t, (size_t)f->blocks.len + 1);
  __builtin_memset(forward, 0xFF, f->blocks.len * sizeof *forward);
  bool changed = false;
  for (uint32_t b = (uint32_t)f->blocks.len; b-- > 1;) {
    changed |= sb_thread_block(m, f, preds, &arena, b, uses, forward);
  }
  ms_arena_free(&arena);
  return changed;
}

/* Jump threading through a single-Bool-param empty block that branches directly on its param. */
static bool sb_thread_flag_branches(MirModule *m, MirFunc *f) {
  bool any_join = false;
  for (uint32_t j = 1; j < f->blocks.len; j++) {
    const MirBlockData *blk = &f->blocks.ptr[j];
    if (blk->insts.len == 0 && blk->params.len == 1 && blk->term.kind == MT_CONDBR &&
        blk->term.value == blk->params.ptr[0].value && blk->params.ptr[0].mode == MM_BORROW) {
      any_join = true;
      break;
    }
  }
  if (!any_join) {
    return false;
  }
  MsArena arena = ms_arena_new();
  uint8_t *flag = MS_ARENA_NEW_ARRAY(&arena, uint8_t, f->values.len); /* 0 unknown, 1 false, 2 true */
  bool any = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (i->op == MOP_BConst && i->imm.tag == MI_BOOL && i->res != MIR_NONE) {
        flag[i->res] = i->imm.a != 0 ? 2 : 1;
        any = true;
      }
    }
  }
  if (!any) {
    ms_arena_free(&arena);
    return false;
  }
  uint32_t *uses = mir_use_counts(&arena, f);
  OptIdList *preds = sb_pred_blocks(&arena, f);
  bool changed = false;
  for (uint32_t j = 1; j < f->blocks.len; j++) {
    const MirBlockData *blk = &f->blocks.ptr[j];
    if (blk->params.len != 1 || blk->term.kind != MT_CONDBR) {
      continue;
    }
    const MirBlockParam param = blk->params.ptr[0];
    const MirTarget then = blk->term.a, els = blk->term.b;
    if (blk->insts.len != 0 || blk->term.value != param.value || param.mode != MM_BORROW ||
        uses[param.value] != 1) {
      continue;
    }
    if (then.block == j || els.block == j || sb_has_value(then.args, then.nargs, param.value) ||
        sb_has_value(els.args, els.nargs, param.value)) {
      continue;
    }
    const uint32_t entering = preds[j].n;
    for (uint32_t k = 0; k < entering; k++) {
      const uint32_t pb = preds[j].v[k];
      MirTerm *term = &f->blocks.ptr[pb].term;
      for (uint32_t s = 0; pb != j && s < mir_term_ntargets(term); s++) {
        MirTarget *e = mir_term_target(term, s);
        if (e->block != j || e->nargs == 0 || flag[e->args[0]] == 0) {
          continue;
        }
        const MirTarget *to = flag[e->args[0]] == 2 ? &then : &els;
        *e = opt_target_clone(m, to);
        opt_id_push(&arena, &preds[to->block], pb);
        changed = true;
      }
    }
  }
  ms_arena_free(&arena);
  return changed;
}

bool opt_simplify_branches(MirModule *m, MirFunc *f) {
  if (f->blocks.len <= 1) {
    return false;
  }
  bool changed = false;
  const uint32_t before = (uint32_t)f->blocks.len;
  mir_func_compact_blocks(f);
  changed |= f->blocks.len != before;
  while (sb_merge_blocks(f)) {
    changed = true;
  }
  bool threaded = sb_thread_edges(m, f);
  threaded |= sb_thread_flag_branches(m, f);
  if (threaded) {
    mir_func_compact_blocks(f);
    changed = true;
  }
  return changed;
}

/* ---- value numbering ---- */

typedef struct SbEntry {
  uint64_t hash;
  uint8_t op;
  MirImm imm;
  MirTy ty;
  uint32_t arg_start, nargs;
  MirValue value;
  uint32_t next;
} SbEntry;

typedef struct SbTable {
  uint32_t *heads;
  uint32_t mask;
  SbEntry *entries;
  uint32_t nentries;
  MirValue *operands;
  uint32_t noperands;
} SbTable;

static uint64_t sb_mix(uint64_t h, uint64_t x) {
  h ^= x + UINT64_C(0x9E3779B97F4A7C15) + (h << 6) + (h >> 2);
  return h * UINT64_C(0xFF51AFD7ED558CCD);
}

static uint64_t sb_hash(uint8_t op, const MirImm *imm, MirTy ty, const MirValue *args, uint32_t nargs) {
  uint64_t h = sb_mix(op, ty);
  h = sb_mix(h, imm->tag);
  h = sb_mix(h, ((uint64_t)imm->a << 32) | imm->b);
  h = sb_mix(h, ((uint64_t)imm->c << 32) | (uint64_t)imm->tag);
  h = sb_mix(h, (uint64_t)imm->i);
  for (uint32_t k = 0; k < nargs; k++) {
    h = sb_mix(h, args[k]);
  }
  return h ^ (h >> 29);
}

static SbTable sb_table_new(MsArena *arena, uint32_t expected, uint32_t operands) {
  uint32_t size = 16;
  while (size < expected * 2) {
    size *= 2;
  }
  return (SbTable){
    .heads = MS_ARENA_NEW_ARRAY(arena, uint32_t, size),
    .mask = size - 1,
    .entries = MS_ARENA_NEW_ARRAY_UNINIT(arena, SbEntry, (size_t)expected + 1),
    .operands = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirValue, (size_t)operands + 1),
  };
}

static bool sb_table_get(const SbTable *t, uint64_t hash, uint8_t op, const MirImm *imm, MirTy ty,
                         const MirValue *args, uint32_t nargs, MirValue *out) {
  for (uint32_t at = t->heads[hash & t->mask]; at != 0;) {
    const SbEntry *e = &t->entries[at - 1];
    if (e->hash == hash && e->op == op && e->ty == ty && opt_imm_eq(&e->imm, imm) && e->nargs == nargs &&
        (nargs == 0 || __builtin_memcmp(&t->operands[e->arg_start], args, sizeof(MirValue) * nargs) == 0)) {
      *out = e->value;
      return true;
    }
    at = e->next;
  }
  return false;
}

static void sb_table_insert(SbTable *t, uint64_t hash, uint8_t op, const MirImm *imm, MirTy ty,
                            const MirValue *args, uint32_t nargs, MirValue value) {
  const uint32_t bucket = (uint32_t)(hash & t->mask);
  SbEntry *e = &t->entries[t->nentries++];
  *e = (SbEntry){hash, op, *imm, ty, t->noperands, nargs, value, t->heads[bucket]};
  if (nargs > 0) {
    __builtin_memcpy(&t->operands[t->noperands], args, sizeof(MirValue) * nargs);
  }
  t->noperands += nargs;
  t->heads[bucket] = t->nentries;
}

static void sb_table_reset(SbTable *t, uint32_t mark) {
  while (t->nentries > mark) {
    const SbEntry *e = &t->entries[--t->nentries];
    t->heads[e->hash & t->mask] = e->next;
    t->noperands = e->arg_start;
  }
}

typedef struct SbCse {
  MirModule *m;
  MirFunc *f;
  SbTable table;
  OptSubst subst;
  bool **dead;
  MirValue *scratch;
  bool any;
} SbCse;

static bool sb_numbered(const MirModule *m, const MirInst *inst, MirTy ty) {
  const bool checked = inst->op == MOP_IAddChk || inst->op == MOP_ISubChk ||
                       inst->op == MOP_IMulChk || inst->op == MOP_INegChk ||
                       inst->op == MOP_SDivChk || inst->op == MOP_SRemChk;
  const bool view = inst->op == MOP_TypeGet;
  const MirOpInfo *info = &mir_op_info[inst->op];
  const bool numberable = info->effects == 0 && info->has_result && inst->op != MOP_Slot &&
                          inst->op != MOP_Clone;
  return (numberable || inst->op == MOP_AltTag || checked || view) && (!mir_needs_drop(m, ty) || view);
}

static void sb_number_block(SbCse *c, uint32_t b) {
  const MirBlockData *blk = &c->f->blocks.ptr[b];
  for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
    const MirInst *inst = &blk->insts.ptr[ii];
    if (inst->res == MIR_NONE) {
      continue;
    }
    const MirTy ty = c->f->values.ptr[inst->res];
    if (!sb_numbered(c->m, inst, ty)) {
      continue;
    }
    const MirValue *args = inst->args;
    const bool sort_comm = inst->nargs == 2 && opt_op_commutative(inst->op, &inst->imm);
    if (c->subst.count > 0 || sort_comm) {
      for (uint32_t k = 0; k < inst->nargs; k++) {
        c->scratch[k] = c->subst.count > 0 ? opt_subst_resolve(&c->subst, inst->args[k]) : inst->args[k];
      }
      if (sort_comm && c->scratch[0] > c->scratch[1]) {
        const MirValue tmp = c->scratch[0];
        c->scratch[0] = c->scratch[1];
        c->scratch[1] = tmp;
      }
      args = c->scratch;
    }
    const uint64_t hash = sb_hash(inst->op, &inst->imm, ty, args, inst->nargs);
    MirValue prev = 0;
    if (sb_table_get(&c->table, hash, inst->op, &inst->imm, ty, args, inst->nargs, &prev)) {
      opt_subst_set(&c->subst, inst->res, prev);
      c->dead[b][ii] = true;
      c->any = true;
    } else {
      sb_table_insert(&c->table, hash, inst->op, &inst->imm, ty, args, inst->nargs, inst->res);
    }
  }
}

bool opt_simplify_cse(MirModule *m, MirFunc *f) {
  uint32_t insts = 0, operands = 0, widest = 1;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    insts += (uint32_t)f->blocks.ptr[b].insts.len;
    for (uint32_t ii = 0; ii < f->blocks.ptr[b].insts.len; ii++) {
      const uint32_t nargs = f->blocks.ptr[b].insts.ptr[ii].nargs;
      operands += nargs;
      widest = nargs > widest ? nargs : widest;
    }
  }
  if (insts <= 1) {
    return false;
  }
  MsArena arena = ms_arena_new();
  SbCse c = {
    .m = m,
    .f = f,
    .table = sb_table_new(&arena, insts, operands),
    .subst = opt_subst_new(&arena, (uint32_t)f->values.len),
    .dead = opt_dead_flags(&arena, f),
    .scratch = MS_ARENA_NEW_ARRAY_UNINIT(&arena, MirValue, widest),
  };
  if (f->blocks.len == 1) {
    sb_number_block(&c, 0);
  } else {
    MirBlock *order = NULL;
    const uint32_t count = mir_rpo(&arena, f, &order);
    const MirPreds preds = mir_preds(&arena, f);
    const MirBlock *idom = mir_dominators(&arena, f, order, count, &preds);
    uint32_t *cstart = MS_ARENA_NEW_ARRAY(&arena, uint32_t, (size_t)f->blocks.len + 2);
    for (uint32_t k = 0; k < count; k++) {
      const uint32_t i = order[k];
      if (i != 0 && idom[i] != MIR_NONE) {
        cstart[idom[i] + 1]++;
      }
    }
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      cstart[b + 1] += cstart[b];
    }
    uint32_t *fill = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint32_t, (size_t)f->blocks.len + 1);
    __builtin_memcpy(fill, cstart, sizeof(uint32_t) * f->blocks.len);
    uint32_t *child = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint32_t, (size_t)cstart[f->blocks.len] + 1);
    for (uint32_t k = 0; k < count; k++) {
      const uint32_t i = order[k];
      if (i != 0 && idom[i] != MIR_NONE) {
        child[fill[idom[i]]++] = i;
      }
    }
    const uint64_t exit_bit = UINT64_C(1) << 63;
    uint64_t *stack = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint64_t, 2 * (size_t)f->blocks.len + 2);
    uint32_t nstack = 0;
    stack[nstack++] = 0;
    while (nstack > 0) {
      const uint64_t s = stack[--nstack];
      if ((s & exit_bit) != 0) {
        sb_table_reset(&c.table, (uint32_t)s);
        continue;
      }
      const uint32_t b = (uint32_t)s;
      stack[nstack++] = exit_bit | c.table.nentries;
      sb_number_block(&c, b);
      for (uint32_t k = cstart[b + 1]; k-- > cstart[b];) {
        stack[nstack++] = child[k];
      }
    }
  }
  if (c.any) {
    opt_sweep_dead(f, (bool *const *)c.dead, &arena);
    opt_subst_apply(f, &c.subst);
  }
  ms_arena_free(&arena);
  return c.any;
}
