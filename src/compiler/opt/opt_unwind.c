/* opt_unwind.c: drops dead unwinding checks (`opt_unwind_sites`), removes pause/resume pairs & shares bare exits
 * (`opt_unwind_pairs`), deduplicates closing tails (`opt_unwind_tails`), and threads known-byte edges
 * (`opt_unwind_thread`). */
#include <stdlib.h>

#include "base/safe.h"
#include "compiler/opt/opt_internal.h"

enum { UT_CHAIN = 8 };

static bool is_unwinding_call(const MirModule *m, const MirInst *inst) {
  return inst->op == MOP_CallRt && inst->imm.tag == MI_EXT && m->externs.ptr[inst->imm.a].role == MR_UNWINDING;
}

static bool calls_named(const MirModule *m, const MirInst *inst, MsName want) {
  return want != MS_NAME_EMPTY && inst->op == MOP_CallRt && inst->imm.tag == MI_EXT &&
         m->externs.ptr[inst->imm.a].name == want;
}

static bool find_pause_resume(const MirModule *m, MsName *pause, MsName *resume) {
  return ms_names_find(&m->names, ms_span_of_text("msrt_unwinding_pause"), pause) &&
         ms_names_find(&m->names, ms_span_of_text("msrt_unwinding_resume"), resume);
}

/* ---- opt_unwind_sites ---- */

typedef struct SiteState {
  bool normal, fault;
} SiteState;

static SiteState walk_block(const MirModule *m, const bool *parks, MirFunc *f, size_t bi, bool entry, bool rewrite,
                            bool *changed) {
  MirInstList *insts = &f->blocks.ptr[bi].insts;
  bool pending = entry;
  bool faulted = false;
  MirValue site = MIR_NONE;
  for (size_t k = 0; k < insts->len; k++) {
    MirInst *inst = &insts->ptr[k];
    if (is_unwinding_call(m, inst)) {
      if (rewrite && !pending && !faulted) {
        inst->op = MOP_BConst;
        inst->imm = (MirImm){.tag = MI_BOOL, .a = 0};
        *changed = true;
      }
      pending = false;
      faulted = false;
      site = MIR_NONE;
    } else if (inst->op == MOP_FaultSite) {
      faulted = true;
      site = inst->res;
    } else if (inst->op != MOP_FaultSite && mir_inst_parks(m, parks, inst)) {
      pending = true;
    }
  }
  const MirTerm *term = &f->blocks.ptr[bi].term;
  const bool on_fault_site = term->kind == MT_CONDBR && site != MIR_NONE && term->value == site;
  return (SiteState){.normal = pending || (faulted && !on_fault_site), .fault = pending || faulted};
}

bool opt_unwind_sites(MirModule *m) {
  MsArena arena = ms_arena_new();
  const bool *parks = mir_parking_funcs(&arena, m);
  bool changed = false;
  for (size_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    const size_t n = f->blocks.len;
    bool *entry = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1);
    bool *queued = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1);
    uint32_t *work = MS_ARENA_NEW_ARRAY(&arena, uint32_t, 2 * n + 1);
    size_t head = 0, tail = 0;
    for (size_t at = 0; at < n; at++) {
      queued[at] = true;
      work[tail++] = (uint32_t)at;
    }
    while (head < tail) {
      const size_t bi = work[head++];
      queued[bi] = false;
      const SiteState out = walk_block(m, parks, f, bi, entry[bi], false, &changed);
      const MirTerm *term = &f->blocks.ptr[bi].term;
      for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
        const MirBlock to = mir_term_target_const(term, k)->block;
        const bool pending = term->kind == MT_CONDBR && k == 1 ? out.normal : out.fault;
        if (pending && !entry[to]) {
          entry[to] = true;
          if (!queued[to]) {
            queued[to] = true;
            work[tail++] = to;
          }
        }
      }
    }
    for (size_t bi = 0; bi < n; bi++) {
      (void)walk_block(m, parks, f, bi, entry[bi], true, &changed);
    }
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- opt_unwind_pairs and opt_unwind_tails ---- */

static bool bare_exit(const MirFunc *f, const MirBlockData *b) {
  if (!b->cold || b->params.len != 0 || b->term.kind != MT_RET || b->insts.len > 1) {
    return false;
  }
  if (b->insts.len == 0) {
    return b->term.value == MIR_NONE;
  }
  return b->insts.ptr[0].op == MOP_Undef && b->insts.ptr[0].res == b->term.value && f->ret != MIR_VOID;
}

static bool share_exits(MirFunc *f) {
  MirBlock canonical = MIR_NONE;
  MsArena arena = ms_arena_new();
  bool *shared = MS_ARENA_NEW_ARRAY(&arena, bool, f->blocks.len);
  for (size_t bi = 0; bi < f->blocks.len; bi++) {
    if (!bare_exit(f, &f->blocks.ptr[bi])) {
      continue;
    }
    if (canonical == MIR_NONE) {
      canonical = (MirBlock)bi;
    } else {
      shared[bi] = true;
    }
  }
  bool changed = false;
  for (size_t pi = 0; canonical != MIR_NONE && pi < f->blocks.len; pi++) {
    MirTerm *term = &f->blocks.ptr[pi].term;
    for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
      MirTarget *edge = mir_term_target(term, k);
      if (shared[edge->block] && edge->nargs == 0 && pi != edge->block) {
        edge->block = canonical;
        changed = true;
      }
    }
  }
  ms_arena_free(&arena);
  return changed;
}

static bool is_closing(const MirModule *m, const MirInst *inst, MsName pause, MsName resume) {
  return inst->op == MOP_Drop || inst->op == MOP_DropIf || calls_named(m, inst, pause) || calls_named(m, inst, resume);
}

static bool is_bookkeeping(const MirInst *inst) { return inst->op == MOP_Forget || inst->op == MOP_Undef; }

static bool tail_exit(MsArena *arena, const MirModule *m, const MirBlockData *b, MsName pause, MsName resume,
                      uint32_t **out_closing, uint32_t *nclosing) {
  const bool leaves =
      (b->term.kind == MT_BR && b->term.a.nargs == 0) || (b->term.kind == MT_RET && b->term.value == MIR_NONE);
  if (b->params.len != 0 || !leaves || b->insts.len == 0) {
    return false;
  }
  uint32_t count = 0;
  bool paused = false;
  for (uint32_t k = 0; k < b->insts.len; k++) {
    const MirInst *inst = &b->insts.ptr[k];
    if (is_bookkeeping(inst)) {
      continue;
    }
    if (!is_closing(m, inst, pause, resume)) {
      return false;
    }
    paused = paused || calls_named(m, inst, pause);
    for (uint32_t a = 0; a < inst->nargs; a++) {
      for (uint32_t d = 0; d < k; d++) {
        if (b->insts.ptr[d].res == inst->args[a] && inst->args[a] != MIR_NONE) {
          return false;
        }
      }
    }
    count++;
  }
  if (!paused) {
    return false;
  }
  uint32_t *closing = MS_ARENA_NEW_ARRAY(arena, uint32_t, count);
  uint32_t at = 0;
  for (uint32_t k = 0; k < b->insts.len; k++) {
    if (!is_bookkeeping(&b->insts.ptr[k])) {
      closing[at++] = k;
    }
  }
  *out_closing = closing;
  *nclosing = count;
  return true;
}

static uint64_t tail_hash(const MirBlockData *b, const uint32_t *closing, uint32_t nclosing) {
  uint64_t h = (uint64_t)b->term.kind * 0x9e3779b97f4a7c15ull + (b->term.kind == MT_BR ? b->term.a.block : 0);
  for (uint32_t c = 0; c < nclosing; c++) {
    const MirInst *inst = &b->insts.ptr[closing[c]];
    h = (h ^ inst->op) * 0x100000001b3ull;
    h = (h ^ inst->imm.a) * 0x100000001b3ull;
    for (uint32_t a = 0; a < inst->nargs; a++) {
      h = (h ^ inst->args[a]) * 0x100000001b3ull;
    }
  }
  return h;
}

static bool tail_same(const MirBlockData *x, const uint32_t *xc, uint32_t nx, const MirBlockData *y,
                      const uint32_t *yc, uint32_t ny) {
  if (nx != ny || x->term.kind != y->term.kind || (x->term.kind == MT_BR && x->term.a.block != y->term.a.block)) {
    return false;
  }
  for (uint32_t c = 0; c < nx; c++) {
    const MirInst *p = &x->insts.ptr[xc[c]], *q = &y->insts.ptr[yc[c]];
    if (p->op != q->op || p->nargs != q->nargs || !opt_imm_eq(&p->imm, &q->imm)) {
      return false;
    }
    for (uint32_t a = 0; a < p->nargs; a++) {
      if (p->args[a] != q->args[a]) {
        return false;
      }
    }
  }
  return true;
}

typedef struct TailKey {
  uint64_t hash;
  uint32_t block;
} TailKey;

static int tail_key_cmp(const void *x, const void *y) {
  const TailKey *p = x, *q = y;
  return p->hash != q->hash ? (p->hash < q->hash ? -1 : 1) : (p->block < q->block ? -1 : p->block > q->block);
}

static void strip_to_shared(MirBlockData *b, MirBlock shared) {
  size_t out = 0;
  for (uint32_t k = 0; k < b->insts.len; k++) {
    if (is_bookkeeping(&b->insts.ptr[k])) {
      b->insts.ptr[out++] = b->insts.ptr[k];
    }
  }
  b->insts.len = out;
  opt_term_set_br(&b->term, (MirTarget){shared, NULL, 0});
}

static bool share_tails(const MirModule *m, MirFunc *f, MsName pause, MsName resume) {
  MsArena arena = ms_arena_new();
  const size_t count = f->blocks.len;
  TailKey *keys = MS_ARENA_NEW_ARRAY(&arena, TailKey, count + 1);
  uint32_t **closing = MS_ARENA_NEW_ARRAY(&arena, uint32_t *, count + 1);
  uint32_t *nclosing = MS_ARENA_NEW_ARRAY(&arena, uint32_t, count + 1);
  size_t nkeys = 0;
  for (size_t bi = 0; bi < count; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    if (tail_exit(&arena, m, b, pause, resume, &closing[bi], &nclosing[bi])) {
      keys[nkeys++] = (TailKey){tail_hash(b, closing[bi], nclosing[bi]), (uint32_t)bi};
    }
  }
  qsort(keys, nkeys, sizeof keys[0], tail_key_cmp);
  bool changed = false;
  for (size_t at = 0; at < nkeys;) {
    size_t end = at + 1;
    while (end < nkeys && keys[end].hash == keys[at].hash) {
      end++;
    }
    const uint32_t first = keys[at].block;
    MirBlock shared = MIR_NONE;
    for (size_t k = at + 1; k < end; k++) {
      const uint32_t other = keys[k].block;
      if (!tail_same(&f->blocks.ptr[first], closing[first], nclosing[first], &f->blocks.ptr[other], closing[other],
                     nclosing[other])) {
        continue;
      }
      if (shared == MIR_NONE) {
        shared = mir_new_block(f);
        MirBlockData *s = &f->blocks.ptr[shared];
        const MirBlockData *head = &f->blocks.ptr[first];
        s->cold = true;
        s->term = head->term;
        s->term_loc = head->term_loc;
        for (uint32_t c = 0; c < nclosing[first]; c++) {
          mir_block_insert(s, (uint32_t)s->insts.len, &head->insts.ptr[closing[first][c]]);
        }
      }
      strip_to_shared(&f->blocks.ptr[other], shared);
      changed = true;
    }
    if (shared != MIR_NONE) {
      strip_to_shared(&f->blocks.ptr[first], shared);
    }
    at = end;
  }
  ms_arena_free(&arena);
  return changed;
}

bool opt_unwind_pairs(MirModule *m) {
  MsName pause = MS_NAME_EMPTY, resume = MS_NAME_EMPTY;
  if (!find_pause_resume(m, &pause, &resume)) {
    return false;
  }
  bool changed = false;
  for (size_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirInstList *insts = &f->blocks.ptr[bi].insts;
      size_t out = 0;
      for (size_t k = 0; k < insts->len; k++) {
        if (k + 1 < insts->len && calls_named(m, &insts->ptr[k], pause) && calls_named(m, &insts->ptr[k + 1], resume)) {
          k++;
          changed = true;
          continue;
        }
        insts->ptr[out++] = insts->ptr[k];
      }
      insts->len = out;
    }
    changed = share_exits(f) || changed;
  }
  return changed;
}

bool opt_unwind_tails(MirModule *m) {
  MsName pause = MS_NAME_EMPTY, resume = MS_NAME_EMPTY;
  if (!find_pause_resume(m, &pause, &resume)) {
    return false;
  }
  bool changed = false;
  for (size_t fi = 0; fi < m->funcs.len; fi++) {
    changed = share_tails(m, &m->funcs.ptr[fi], pause, resume) || changed;
  }
  return changed;
}

/* ---- opt_unwind_thread ---- */

typedef enum UtState { UT_UNKNOWN, UT_CLEAR, UT_SET } UtState;

typedef struct Ut {
  MirModule *m;
  MirFunc *f;
  MsName resume;
} Ut;

static bool may_post(const MirInst *in) {
  const uint8_t fx = mir_op_info[in->op].effects;
  return (fx & (MIR_E_OWNERSHIP | MIR_E_IO)) != 0 || ((fx & MIR_E_FAULTS) != 0 && (fx & MIR_E_OOM) == 0);
}

static UtState branch_state(const Ut *t, const MirBlockData *p, uint32_t slot) {
  if (p->term.kind != MT_CONDBR || p->insts.len == 0) {
    return UT_UNKNOWN;
  }
  const MirInst *def = &p->insts.ptr[p->insts.len - 1];
  if (def->res == p->term.value && (def->op == MOP_FaultSite || is_unwinding_call(t->m, def))) {
    return slot == 0 ? UT_SET : UT_CLEAR;
  }
  return UT_UNKNOWN;
}

static UtState state_in(const Ut *t, const MirPreds *preds, MirBlock p, uint32_t depth);

static UtState state_out(const Ut *t, const MirPreds *preds, MirBlock p, uint32_t depth) {
  const MirBlockData *b = &t->f->blocks.ptr[p];
  for (size_t i = b->insts.len; i > 0; i--) {
    const MirInst *in = &b->insts.ptr[i - 1];
    if (calls_named(t->m, in, t->resume)) {
      return UT_SET;
    }
    if (mir_op_is_call((MirOp)in->op) || may_post(in)) {
      return UT_UNKNOWN;
    }
  }
  return state_in(t, preds, p, depth);
}

static UtState state_in(const Ut *t, const MirPreds *preds, MirBlock p, uint32_t depth) {
  if (depth == 0 || mir_preds_count(preds, p) != 1) {
    return UT_UNKNOWN;
  }
  const MirBlock q = mir_pred(preds, p, 0);
  const MirTerm *qt = &t->f->blocks.ptr[q].term;
  if (qt->kind == MT_CONDBR) {
    if (qt->a.block == p && qt->b.block == p) {
      return UT_UNKNOWN;
    }
    const UtState decided = branch_state(t, &t->f->blocks.ptr[q], qt->a.block == p ? 0 : 1);
    if (decided != UT_UNKNOWN) {
      return decided;
    }
  } else if (qt->kind != MT_BR) {
    return UT_UNKNOWN;
  }
  return state_out(t, preds, q, depth - 1);
}

static UtState edge_state(const Ut *t, const MirPreds *preds, MirBlock p, uint32_t slot) {
  const UtState decided = branch_state(t, &t->f->blocks.ptr[p], slot);
  return decided != UT_UNKNOWN ? decided : state_out(t, preds, p, UT_CHAIN);
}

typedef struct UtUses {
  uint32_t nv;
  uint32_t *off;
  MirBlock *blocks;
} UtUses;

typedef struct UtCountCx {
  const bool *tracked;
  uint32_t nv;
  MirBlock cur;
  MirBlock *last;
  uint32_t *counts;
  MirBlock *blocks;
  bool fill;
} UtCountCx;

static void note_val(UtCountCx *cx, MirValue v) {
  if (v > cx->nv || !cx->tracked[v] || cx->last[v] == cx->cur) {
    return;
  }
  cx->last[v] = cx->cur;
  if (cx->fill) {
    cx->blocks[cx->counts[v]++] = cx->cur;
  } else {
    cx->counts[v + 1]++;
  }
}

static void note_term_val(void *context, MirValue v) { note_val((UtCountCx *)context, v); }

static bool candidate(const Ut *t, MirBlock c) {
  const MirBlockData *cb = &t->f->blocks.ptr[c];
  if (cb->insts.len != 1 || !is_unwinding_call(t->m, &cb->insts.ptr[0]) || cb->term.kind != MT_CONDBR ||
      cb->term.value != cb->insts.ptr[0].res) {
    return false;
  }
  const MirBlock yes = cb->term.a.block, no = cb->term.b.block;
  return yes != no && yes != c && no != c;
}

static UtUses build_param_uses(MsArena *arena, const Ut *t, const MirBlock *order, uint32_t reachable) {
  const MirFunc *f = t->f;
  const uint32_t nv = (uint32_t)f->values.len;
  UtUses u = {.nv = nv};
  bool *tracked = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)nv + 1);
  bool any = false;
  for (uint32_t i = 0; i < reachable; i++) {
    const MirBlock c = order[i];
    if (!candidate(t, c)) {
      continue;
    }
    const MirBlockData *cb = &f->blocks.ptr[c];
    for (uint32_t p = 0; p < cb->params.len; p++) {
      tracked[cb->params.ptr[p].value] = true;
      any = true;
    }
  }
  if (!any) {
    return u;
  }
  u.off = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nv + 2);
  MirBlock *last = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, (size_t)nv + 1);
  for (uint32_t pass = 0; pass < 2; pass++) {
    __builtin_memset(last, 0xFF, sizeof(MirBlock) * ((size_t)nv + 1));
    uint32_t *cursor = pass == 0 ? u.off : MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)nv + 2);
    if (pass == 1) {
      __builtin_memcpy(cursor, u.off, sizeof(uint32_t) * ((size_t)nv + 2));
    }
    UtCountCx cx = {.tracked = tracked, .nv = nv, .last = last, .counts = cursor, .blocks = u.blocks, .fill = pass == 1};
    for (uint32_t i = 0; i < reachable; i++) {
      const MirBlock b = order[i];
      cx.cur = b;
      const MirBlockData *blk = &f->blocks.ptr[b];
      for (size_t k = 0; k < blk->insts.len; k++) {
        const MirInst *in = &blk->insts.ptr[k];
        for (uint32_t a = 0; a < in->nargs; a++) {
          note_val(&cx, in->args[a]);
        }
      }
      mir_term_each_value(&blk->term, note_term_val, &cx);
    }
    if (pass == 0) {
      for (uint32_t v = 0; v <= nv; v++) {
        u.off[v + 1] += u.off[v];
      }
      u.blocks = MS_ARENA_NEW_ARRAY(arena, MirBlock, (size_t)u.off[nv + 1] + 1);
    }
  }
  return u;
}

static bool in_region(const MirPreds *preds, const MirDomTree *dom, MirBlock target, MirBlock b) {
  return mir_preds_count(preds, target) == 1 && mir_tree_dominates(dom, target, b);
}

static bool params_local(const Ut *t, const MirPreds *preds, const MirDomTree *dom, const UtUses *uses, MirBlock c) {
  const MirBlockData *cb = &t->f->blocks.ptr[c];
  if (cb->params.len == 0 || uses->off == NULL) {
    return true;
  }
  const MirBlock yes = cb->term.a.block, no = cb->term.b.block;
  for (uint32_t i = 0; i < cb->params.len; i++) {
    const MirValue q = cb->params.ptr[i].value;
    for (uint32_t k = uses->off[q]; k < uses->off[q + 1]; k++) {
      const MirBlock b = uses->blocks[k];
      if (b != c && dom->idom[b] != MIR_NONE && !in_region(preds, dom, yes, b) && !in_region(preds, dom, no, b)) {
        return false;
      }
    }
  }
  return true;
}

typedef struct UtSide {
  MirBlock target;
  uint32_t n;
  uint32_t *index;
} UtSide;

static UtSide side_of(Ut *t, const MirPreds *preds, const MirDomTree *dom, const UtUses *uses, MirBlock c,
                      MirBlock target) {
  MirFunc *f = t->f;
  const MirBlockData *cb = &f->blocks.ptr[c];
  UtSide side = {.target = target};
  if (cb->params.len == 0 || uses->off == NULL || mir_preds_count(preds, target) != 1) {
    return side;
  }
  side.index = MS_ARENA_NEW_ARRAY(&t->m->arena, uint32_t, (size_t)cb->params.len + 1);
  for (uint32_t i = 0; i < cb->params.len; i++) {
    const MirValue q = cb->params.ptr[i].value;
    bool used = false;
    for (uint32_t k = uses->off[q]; k < uses->off[q + 1] && !used; k++) {
      const MirBlock b = uses->blocks[k];
      used = b != c && dom->idom[b] != MIR_NONE && in_region(preds, dom, target, b);
    }
    if (!used) {
      continue;
    }
    const MirValue v = mir_new_value(f, mir_value_ty(f, q));
    mir_block_param_list_push(&f->blocks.ptr[target].params, (MirBlockParam){.value = v, .mode = cb->params.ptr[i].mode});
    side.index[side.n++] = i;
    for (uint32_t k = uses->off[q]; k < uses->off[q + 1]; k++) {
      const MirBlock b = uses->blocks[k];
      if (b != c && dom->idom[b] != MIR_NONE && in_region(preds, dom, target, b)) {
        opt_block_replace_val(&f->blocks.ptr[b], q, v);
      }
    }
  }
  return side;
}

static MirTarget target_args(Ut *t, const MirBlockData *cb, const MirTarget *base, const UtSide *side,
                             const MirValue *from) {
  MirValue *args = MS_ARENA_NEW_ARRAY(&t->m->arena, MirValue, (size_t)base->nargs + side->n + 1);
  for (uint32_t a = 0; a < base->nargs; a++) {
    args[a] = base->args[a];
    for (uint32_t i = 0; from != NULL && i < cb->params.len; i++) {
      if (base->args[a] == cb->params.ptr[i].value) {
        args[a] = from[i];
      }
    }
  }
  for (uint32_t k = 0; k < side->n; k++) {
    args[base->nargs + k] = from != NULL ? from[side->index[k]] : cb->params.ptr[side->index[k]].value;
  }
  return (MirTarget){.block = side->target, .args = args, .nargs = base->nargs + side->n};
}

static bool thread_into(Ut *t, const MirPreds *preds, const MirDomTree *dom, const UtUses *uses, MirBlock c) {
  MirFunc *f = t->f;
  bool any = false;
  for (uint32_t pi = 0; pi < mir_preds_count(preds, c) && !any; pi++) {
    const MirBlock p = mir_pred(preds, c, pi);
    const MirTerm *pt = &f->blocks.ptr[p].term;
    for (uint32_t s = 0; p != c && s < mir_term_ntargets(pt); s++) {
      any = any || (mir_term_target_const(pt, s)->block == c && edge_state(t, preds, p, s) != UT_UNKNOWN);
    }
  }
  if (!any || !params_local(t, preds, dom, uses, c)) {
    return false;
  }
  const MirBlockData cb = f->blocks.ptr[c];
  const MirTarget base_yes = cb.term.a, base_no = cb.term.b;
  const UtSide yes = side_of(t, preds, dom, uses, c, base_yes.block);
  const UtSide no = side_of(t, preds, dom, uses, c, base_no.block);
  for (uint32_t pi = 0; pi < mir_preds_count(preds, c); pi++) {
    const MirBlock p = mir_pred(preds, c, pi);
    if (p == c) {
      continue;
    }
    for (uint32_t s = 0; s < mir_term_ntargets(&f->blocks.ptr[p].term); s++) {
      MirTarget *e = mir_term_target(&f->blocks.ptr[p].term, s);
      if (e->block != c) {
        continue;
      }
      const UtState st = edge_state(t, preds, p, s);
      if (st == UT_UNKNOWN) {
        continue;
      }
      const bool to_yes = st == UT_SET;
      *e = target_args(t, &cb, to_yes ? &base_yes : &base_no, to_yes ? &yes : &no, e->args);
    }
  }
  f->blocks.ptr[c].term.a = target_args(t, &cb, &base_yes, &yes, NULL);
  f->blocks.ptr[c].term.b = target_args(t, &cb, &base_no, &no, NULL);
  return true;
}

static bool thread_func(Ut *t) {
  bool changed = false;
  const uint32_t max_rounds = (uint32_t)t->f->blocks.len + 16u;
  for (uint32_t round = 0; round < max_rounds; round++) {
    MsArena arena = ms_arena_new();
    MirBlock *order = NULL;
    const uint32_t reachable = mir_rpo(&arena, t->f, &order);
    const MirPreds preds = mir_preds(&arena, t->f);
    const MirBlock *idom = mir_dominators(&arena, t->f, order, reachable, &preds);
    const MirDomTree dom = mir_dom_tree(&arena, t->f, order, reachable, idom);
    const UtUses uses = build_param_uses(&arena, t, order, reachable);
    bool *touched = MS_ARENA_NEW_ARRAY(&arena, bool, t->f->blocks.len + 1);
    bool did = false;
    for (uint32_t i = 0; i < reachable; i++) {
      const MirBlock c = order[i];
      if (touched[c] || !candidate(t, c)) {
        continue;
      }
      const MirBlock yes = t->f->blocks.ptr[c].term.a.block, no = t->f->blocks.ptr[c].term.b.block;
      bool conflict = touched[yes] || touched[no];
      for (uint32_t pi = 0; pi < mir_preds_count(&preds, c) && !conflict; pi++) {
        conflict = touched[mir_pred(&preds, c, pi)];
      }
      if (conflict || !thread_into(t, &preds, &dom, &uses, c)) {
        continue;
      }
      did = true;
      touched[c] = touched[yes] = touched[no] = true;
      for (uint32_t pi = 0; pi < mir_preds_count(&preds, c); pi++) {
        touched[mir_pred(&preds, c, pi)] = true;
      }
    }
    ms_arena_free(&arena);
    if (!did) {
      break;
    }
    changed = true;
  }
  return changed;
}

static bool thread_one(MirModule *view, MirFunc *f, void *context) {
  Ut t = {.m = view, .f = f, .resume = *(const MsName *)context};
  return thread_func(&t);
}

bool opt_unwind_thread(MirModule *m) {
  MsName resume = MS_NAME_EMPTY;
  return ms_names_find(&m->names, ms_span_of_text("msrt_unwinding_resume"), &resume) &&
         opt_for_each_func(m, thread_one, &resume);
}
