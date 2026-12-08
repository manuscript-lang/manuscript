/* The optimisation pipeline, shared IR helpers, and parallel per-function loop. */
#include <stdatomic.h>
#include <stdio.h>

#include "base/env.h"
#include "base/fatal.h"
#include "base/parallel.h"
#include "compiler/mir/mir_verify.h"
#include "compiler/opt/opt_internal.h"

#define OPT_FUNCTION_ROUNDS 3

/* ---- shared IR analysis and editing helpers ---- */

void opt_sweep_dead(MirFunc *f, bool *const *dead, MsArena *arena) {
  (void)arena;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    const bool *flags = dead[bi];
    uint32_t kept = 0;
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      if (!flags[ii]) {
        if (kept != ii) {
          b->insts.ptr[kept] = b->insts.ptr[ii];
        }
        kept++;
      }
    }
    b->insts.len = kept;
  }
}

bool **opt_dead_flags(MsArena *arena, const MirFunc *f) {
  size_t total = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    total += f->blocks.ptr[bi].insts.len;
  }
  bool *buf = MS_ARENA_NEW_ARRAY(arena, bool, total + 1);
  bool **dead = MS_ARENA_NEW_ARRAY_UNINIT(arena, bool *, (size_t)f->blocks.len + 1);
  size_t off = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    dead[bi] = buf + off;
    off += f->blocks.ptr[bi].insts.len;
  }
  return dead;
}

OptSubst opt_subst_new(MsArena *arena, uint32_t nvalues) {
  return (OptSubst){opt_new_u32_none(arena, nvalues), nvalues, 0};
}

void opt_subst_set(OptSubst *s, MirValue from, MirValue to) {
  if (s->to[from] == MIR_NONE) {
    s->count++;
  }
  s->to[from] = to;
}

void opt_subst_term(MirTerm *term, const OptSubst *s) {
  if ((term->kind == MT_RET || term->kind == MT_CONDBR || term->kind == MT_SWITCH) && term->value != MIR_NONE) {
    term->value = opt_subst_resolve(s, term->value);
  }
  const uint32_t nt = mir_term_ntargets(term);
  for (uint32_t i = 0; i < nt; i++) {
    MirTarget *t = mir_term_target(term, i);
    for (uint32_t k = 0; k < t->nargs; k++) {
      t->args[k] = opt_subst_resolve(s, t->args[k]);
    }
  }
}

void opt_subst_apply(MirFunc *f, OptSubst *s) {
  if (s->count == 0) {
    return;
  }
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      for (uint32_t k = 0; k < b->insts.ptr[ii].nargs; k++) {
        b->insts.ptr[ii].args[k] = opt_subst_resolve(s, b->insts.ptr[ii].args[k]);
      }
    }
    opt_subst_term(&b->term, s);
  }
  for (uint32_t k = 0; k < f->names.len; k++) {
    f->names.ptr[k].value = opt_subst_resolve(s, f->names.ptr[k].value);
  }
}

void *opt_grow(MsArena *a, void *arr, uint32_t n, uint32_t *cap, size_t elem) {
  const uint32_t ncap = *cap != 0 ? *cap * 2 : 8;
  void *p = ms_arena_alloc_array_uninit(a, elem, 16, ncap);
  if (n != 0) {
    __builtin_memcpy(p, arr, (size_t)n * elem);
  }
  *cap = ncap;
  return p;
}

void opt_block_set_insts(MirBlockData *b, const MirInst *src, uint32_t n) {
  MirInstList list = {0};
  mir_inst_list_reserve(&list, n);
  for (uint32_t i = 0; i < n; i++) {
    mir_inst_list_push(&list, src[i]);
  }
  mir_block_set_insts(b, &list);
}

void opt_block_set_params(MirBlockData *b, const MirBlockParam *src, uint32_t n) {
  MirBlockParamList list = {0};
  mir_block_param_list_reserve(&list, n);
  for (uint32_t i = 0; i < n; i++) {
    mir_block_param_list_push(&list, src[i]);
  }
  mir_block_param_list_free(&b->params);
  b->params = list;
}

void opt_block_append(MirBlockData *b, const MirInst *src, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) {
    mir_inst_list_push(&b->insts, src[i]);
  }
}

bool opt_imm_eq(const MirImm *a, const MirImm *b) {
  return a->tag == b->tag && a->a == b->a && a->b == b->b && a->c == b->c && a->i == b->i;
}

bool opt_op_commutative(uint8_t op, const MirImm *imm) {
  switch ((MirOp)op) {
  case MOP_IAdd: case MOP_IMul: case MOP_IAddChk: case MOP_IMulChk:
  case MOP_And: case MOP_Or: case MOP_Xor:
    return true;
  case MOP_ICmp:
    return imm->tag == MI_CC && (imm->a == MCC_EQ || imm->a == MCC_NE);
  default:
    return false;
  }
}

MirTarget opt_target_clone(MirModule *m, const MirTarget *t) {
  MirTarget c = *t;
  c.args = mir_args_copy(m, t->args, t->nargs);
  return c;
}

bool opt_target_eq(const MirTarget *a, const MirTarget *b) {
  return a->block == b->block && a->nargs == b->nargs &&
         (a->nargs == 0 || __builtin_memcmp(a->args, b->args, sizeof(MirValue) * a->nargs) == 0);
}

void opt_term_set_br(MirTerm *t, MirTarget target) {
  *t = (MirTerm){0};
  t->kind = MT_BR;
  t->value = MIR_NONE;
  t->a = target;
}

MirInst opt_inst_make(MirModule *m, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirValue res,
                      MirLoc loc) {
  return mir_inst(op, imm, res, loc, mir_args_copy(m, args, nargs), nargs);
}

static void clone_term(MirModule *m, MirTerm *t) {
  t->a.args = mir_args_copy(m, t->a.args, t->a.nargs);
  t->b.args = mir_args_copy(m, t->b.args, t->b.nargs);
  if (t->ncases == 0) {
    t->cases = NULL;
    return;
  }
  MirCase *cases = MS_ARENA_NEW_ARRAY(&m->arena, MirCase, t->ncases);
  for (uint32_t i = 0; i < t->ncases; i++) {
    cases[i] = t->cases[i];
    cases[i].target.args = mir_args_copy(m, cases[i].target.args, cases[i].target.nargs);
  }
  t->cases = cases;
}

void opt_func_deep_clone(MirModule *m, const MirFunc *f, MirFunc *out) {
  mir_func_clone(f, out);
  for (uint32_t bi = 0; bi < out->blocks.len; bi++) {
    MirBlockData *b = &out->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      b->insts.ptr[ii].args = mir_args_copy(m, b->insts.ptr[ii].args, b->insts.ptr[ii].nargs);
    }
    clone_term(m, &b->term);
  }
}

typedef struct TermFind {
  MirValue v;
  bool found;
} TermFind;

static void term_find_cb(void *ctx, MirValue value) {
  TermFind *find = ctx;
  if (value == find->v) {
    find->found = true;
  }
}

bool opt_term_uses(const MirTerm *term, MirValue v) {
  TermFind find = {.v = v};
  mir_term_each_value(term, term_find_cb, &find);
  return find.found;
}

bool opt_func_has_op(const MirFunc *f, MirOp op) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      if (f->blocks.ptr[b].insts.ptr[i].op == op) {
        return true;
      }
    }
  }
  return false;
}

void opt_defs(MsArena *arena, const MirFunc *f, const MirInst ***insts_out, MirBlock **blocks_out) {
  const size_t nv = f->values.len + 1;
  const MirInst **insts = insts_out != NULL ? MS_ARENA_NEW_ARRAY(arena, const MirInst *, nv) : NULL;
  MirBlock *blocks = blocks_out != NULL ? opt_new_u32_none(arena, nv) : NULL;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    if (blocks != NULL) {
      for (uint32_t k = 0; k < blk->params.len; k++) {
        blocks[blk->params.ptr[k].value] = b;
      }
    }
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (in->res == MIR_NONE) {
        continue;
      }
      if (insts != NULL) {
        insts[in->res] = in;
      }
      if (blocks != NULL) {
        blocks[in->res] = b;
      }
    }
  }
  if (insts_out != NULL) {
    *insts_out = insts;
  }
  if (blocks_out != NULL) {
    *blocks_out = blocks;
  }
}

void opt_block_replace_val(MirBlockData *b, MirValue from, MirValue to) {
  for (uint32_t i = 0; i < b->insts.len; i++) {
    MirInst *in = &b->insts.ptr[i];
    for (uint32_t a = 0; a < in->nargs; a++) {
      if (in->args[a] == from) {
        in->args[a] = to;
      }
    }
  }
  MirTerm *t = &b->term;
  if ((t->kind == MT_RET || t->kind == MT_CONDBR || t->kind == MT_SWITCH) && t->value == from) {
    t->value = to;
  }
  const uint32_t nt = mir_term_ntargets(t);
  for (uint32_t k = 0; k < nt; k++) {
    MirTarget *tg = mir_term_target(t, k);
    for (uint32_t a = 0; a < tg->nargs; a++) {
      if (tg->args[a] == from) {
        tg->args[a] = to;
      }
    }
  }
}

int64_t opt_cmp_u32(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  uint32_t x = 0, y = 0;
  __builtin_memcpy(&x, a, sizeof x);
  __builtin_memcpy(&y, b, sizeof y);
  return (x > y) - (x < y);
}

int64_t opt_cmp_u64(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  uint64_t x = 0, y = 0;
  __builtin_memcpy(&x, a, sizeof x);
  __builtin_memcpy(&y, b, sizeof y);
  return (x > y) - (x < y);
}

MirValue *opt_splice_vals(MirModule *m, const MirValue *old, uint32_t nold, uint32_t at, const MirValue *ins,
                          uint32_t nins) {
  MirValue *out = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)nold + nins);
  if (at > 0) {
    __builtin_memcpy(out, old, sizeof *out * at);
  }
  if (nins > 0) {
    __builtin_memcpy(out + at, ins, sizeof *out * nins);
  }
  if (at + 1 < nold) {
    __builtin_memcpy(out + at + nins, old + at + 1, sizeof *out * (nold - at - 1));
  }
  return out;
}

bool *opt_loop_body(MsArena *a, const MirFunc *f, const MirPreds *preds, MirBlock header, const MirBlock *seeds,
                    uint32_t nseeds) {
  const uint32_t nb = (uint32_t)f->blocks.len;
  bool *body = MS_ARENA_NEW_ARRAY(a, bool, nb + 1);
  MirBlock *work = MS_ARENA_NEW_ARRAY_UNINIT(a, MirBlock, nb + 1);
  uint32_t n = 0;
  body[header] = true;
  for (uint32_t i = 0; i < nseeds; i++) {
    if (!body[seeds[i]]) {
      body[seeds[i]] = true;
      work[n++] = seeds[i];
    }
  }
  while (n > 0) {
    const MirBlock b = work[--n];
    for (uint32_t i = 0; i < mir_preds_count(preds, b); i++) {
      const MirBlock p = mir_pred(preds, b, i);
      if (!body[p]) {
        body[p] = true;
        work[n++] = p;
      }
    }
  }
  return body;
}

static void mark_reach(const MirFunc *f, const MirPreds *preds, MirBlock start, MirBlock stop, MirBlock *work,
                       bool *seen) {
  uint32_t n = 1;
  work[0] = start;
  if (start != stop) {
    seen[start] = true;
  }
  while (n > 0) {
    const MirBlock b = work[--n];
    const uint32_t cnt = preds != NULL ? mir_preds_count(preds, b) : mir_term_ntargets(&f->blocks.ptr[b].term);
    for (uint32_t i = 0; i < cnt; i++) {
      const MirBlock nxt = preds != NULL ? mir_pred(preds, b, i)
                                         : mir_term_target_const(&f->blocks.ptr[b].term, i)->block;
      if (nxt != stop && !seen[nxt]) {
        seen[nxt] = true;
        work[n++] = nxt;
      }
    }
  }
}

bool *opt_blocks_between(MsArena *arena, const MirFunc *f, const MirPreds *preds, MirBlock from, MirBlock to) {
  const uint32_t nb = (uint32_t)f->blocks.len;
  bool *forward = MS_ARENA_NEW_ARRAY(arena, bool, nb + 1);
  bool *backward = MS_ARENA_NEW_ARRAY(arena, bool, nb + 1);
  MirBlock *work = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, nb + 1);
  mark_reach(f, NULL, from, from, work, forward);
  mark_reach(f, preds, to, from, work, backward);
  for (MirBlock b = 0; b < nb; b++) {
    forward[b] = forward[b] && backward[b];
  }
  return forward;
}

uint32_t *opt_csr_prefix(MsArena *arena, uint32_t *start, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) {
    start[i + 1] += start[i];
  }
  uint32_t *fill = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)n + 1);
  if (n > 0) {
    __builtin_memcpy(fill, start, sizeof(uint32_t) * n);
  }
  fill[n] = n > 0 ? start[n] : 0;
  return fill;
}

OptIncoming opt_incoming_args(MsArena *arena, const MirFunc *f) {
  OptIncoming in = {0};
  in.base = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->blocks.len + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    in.base[b + 1] = in.base[b] + (uint32_t)f->blocks.ptr[b].params.len;
  }
  const uint32_t rows = in.base[f->blocks.len];
  in.off = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)rows + 2);
  uint32_t *fill = NULL;
  for (uint32_t pass = 0; pass < 2; pass++) {
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirTerm *term = &f->blocks.ptr[b].term;
      for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
        const MirTarget *t = mir_term_target_const(term, k);
        for (uint32_t j = 0; j < t->nargs; j++) {
          const uint32_t row = in.base[t->block] + j;
          if (pass == 0) {
            in.off[row + 1]++;
          } else {
            in.args[fill[row]++] = t->args[j];
          }
        }
      }
    }
    if (pass == 0) {
      fill = opt_csr_prefix(arena, in.off, rows);
      in.args = MS_ARENA_NEW_ARRAY(arena, MirValue, (size_t)in.off[rows] + 1);
    }
  }
  return in;
}

bool opt_param_single_val(const OptIncoming *in, uint32_t row, MirValue p, const uint32_t *map, uint32_t *out) {
  if (in->off[row] == in->off[row + 1]) {
    return false;
  }
  *out = MIR_NONE;
  for (uint32_t a = in->off[row]; a < in->off[row + 1]; a++) {
    const MirValue v = in->args[a];
    if (v == p) {
      continue;
    }
    const uint32_t mv = map != NULL ? map[v] : v;
    if (mv == MIR_NONE || (*out != MIR_NONE && *out != mv)) {
      return false;
    }
    *out = mv;
  }
  return *out != MIR_NONE;
}

bool opt_propagate_param_vals(const MirFunc *f, const OptIncoming *in, uint32_t *map) {
  bool grew = false;
  for (uint32_t b = 1; b < f->blocks.len; b++) {
    for (uint32_t j = 0; j < f->blocks.ptr[b].params.len; j++) {
      const MirValue p = f->blocks.ptr[b].params.ptr[j].value;
      uint32_t v = MIR_NONE;
      if (map[p] == MIR_NONE && opt_param_single_val(in, in->base[b] + j, p, map, &v)) {
        map[p] = v;
        grew = true;
      }
    }
  }
  return grew;
}

void opt_drop_block_params(MirModule *m, MirFunc *f, const uint32_t *base, const bool *drop) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t k = 0; k < mir_term_ntargets(&blk->term); k++) {
      MirTarget *t = mir_term_target(&blk->term, k);
      const uint32_t np = (uint32_t)f->blocks.ptr[t->block].params.len;
      uint32_t kept = 0;
      for (uint32_t j = 0; j < t->nargs; j++) {
        kept += j >= np || !drop[base[t->block] + j];
      }
      if (kept == t->nargs) {
        continue;
      }
      MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)kept + 1);
      uint32_t w = 0;
      for (uint32_t j = 0; j < t->nargs; j++) {
        if (j >= np || !drop[base[t->block] + j]) {
          args[w++] = t->args[j];
        }
      }
      t->args = args;
      t->nargs = kept;
    }
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b];
    uint32_t pkept = 0;
    for (uint32_t j = 0; j < blk->params.len; j++) {
      if (!drop[base[b] + j]) {
        blk->params.ptr[pkept++] = blk->params.ptr[j];
      }
    }
    blk->params.len = pkept;
  }
}

OptDom opt_dom_build(MsArena *arena, const MirFunc *f) {
  OptDom d = {.preds = mir_preds(arena, f)};
  d.reachable = mir_rpo(arena, f, &d.order);
  d.idom = mir_dominators(arena, f, d.order, d.reachable, &d.preds);
  return d;
}

uint32_t opt_cache_get(const OptCache *c, const uint64_t *k, uint32_t nk) {
  for (uint32_t i = 0; i < c->n; i++) {
    bool eq = true;
    for (uint32_t j = 0; j < nk && eq; j++) {
      eq = c->v[i].k[j] == k[j];
    }
    if (eq) {
      return c->v[i].val;
    }
  }
  return MIR_NONE;
}

void opt_cache_put(MsArena *a, OptCache *c, const uint64_t *k, uint32_t nk, uint32_t val) {
  OptCacheEntry e = {.val = val};
  for (uint32_t j = 0; j < nk; j++) {
    e.k[j] = k[j];
  }
  OPT_PUSH(a, c->v, c->n, c->cap, OptCacheEntry, e);
}

static void mark_term_flag_cb(void *ctx, MirValue v) { ((bool *)ctx)[v] = true; }

void opt_mark_term_values(const MirTerm *t, bool *flags) { mir_term_each_value(t, mark_term_flag_cb, flags); }

bool *opt_non_load_uses(MsArena *arena, const MirFunc *f) {
  bool *non_load = MS_ARENA_NEW_ARRAY(arena, bool, f->values.len + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (in->op == MOP_Load) {
        continue;
      }
      for (uint32_t a = 0; a < in->nargs; a++) {
        non_load[in->args[a]] = true;
      }
    }
    opt_mark_term_values(&blk->term, non_load);
  }
  return non_load;
}

static uint32_t field_tab_slot(const OptFieldTab *t, uint32_t type, uint32_t field) {
  uint32_t h = (type * 0x9e3779b1u) ^ (field * 0x85ebca6bu);
  h ^= h >> 15;
  uint32_t s = h & t->mask;
  while (t->used[s] && (t->type[s] != type || t->field[s] != field)) {
    s = (s + 1) & t->mask;
  }
  return s;
}

OptFieldTab opt_field_tab_new(MsArena *arena, uint32_t bound) {
  uint32_t cap = 16;
  while (cap < bound * 2) {
    cap *= 2;
  }
  OptFieldTab t = {.mask = cap - 1};
  t.used = MS_ARENA_NEW_ARRAY(arena, bool, cap);
  t.type = MS_ARENA_NEW_ARRAY(arena, uint32_t, cap);
  t.field = MS_ARENA_NEW_ARRAY(arena, uint32_t, cap);
  t.val = MS_ARENA_NEW_ARRAY(arena, uint32_t, cap);
  return t;
}

void opt_field_tab_note(OptFieldTab *t, uint32_t type, uint32_t field, uint32_t val, bool overwrite) {
  const uint32_t s = field_tab_slot(t, type, field);
  if (!t->used[s]) {
    t->used[s] = true;
    t->type[s] = type;
    t->field[s] = field;
    t->val[s] = val;
  } else if (overwrite || t->val[s] != val) {
    t->val[s] = MIR_NONE;
  }
}

uint32_t opt_field_tab_get(const OptFieldTab *t, uint32_t type, uint32_t field) {
  const uint32_t s = field_tab_slot(t, type, field);
  return t->used[s] ? t->val[s] : MIR_NONE;
}

uint32_t opt_field_tab_first(OptFieldTab *t, uint32_t type, uint32_t field, uint32_t val) {
  const uint32_t s = field_tab_slot(t, type, field);
  if (t->used[s]) {
    return t->val[s];
  }
  t->used[s] = true;
  t->type[s] = type;
  t->field[s] = field;
  t->val[s] = val;
  return val;
}

uint32_t opt_fields_bound(const MirModule *m) {
  uint32_t n = 0;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    const MirFunc *f = &m->funcs.ptr[fi];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if (in->op == MOP_TypeSet || in->op == MOP_PtrField || in->op == MOP_TypeNew) {
          n += in->nargs + 1;
        }
      }
    }
  }
  return n;
}

/* ---- parallel per-function worker loop and switches ---- */

typedef struct FuncLoop {
  MirModule *module;
  bool (*pass)(MirModule *view, MirFunc *f);
  atomic_bool changed;
  MirModule views[MS_PARALLEL_MAX_WORKERS];
  bool started[MS_PARALLEL_MAX_WORKERS];
} FuncLoop;

static void func_loop_step(void *context, size_t worker, size_t fi) {
  FuncLoop *loop = context;
  MirFunc *f = &loop->module->funcs.ptr[fi];
  if (f->blocks.len == 0) {
    return;
  }
  MirModule *view = &loop->views[worker];
  if (!loop->started[worker]) {
    *view = *loop->module;
    view->arena = ms_arena_new();
    loop->started[worker] = true;
  }
  if (loop->pass(view, f)) {
    atomic_store(&loop->changed, true);
  }
}

bool opt_for_each_func(MirModule *m, bool (*pass)(MirModule *view, MirFunc *f)) {
  if (m->single_thread) {
    bool changed = false;
    for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
      if (m->funcs.ptr[fi].blocks.len != 0) {
        changed |= pass(m, &m->funcs.ptr[fi]);
      }
    }
    return changed;
  }
  MsArena scratch = ms_arena_new();
  FuncLoop *loop = MS_ARENA_NEW(&scratch, FuncLoop);
  loop->module = m;
  loop->pass = pass;
  atomic_init(&loop->changed, false);
  (void)ms_parallel_for(m->funcs.len, 16, func_loop_step, loop);
  for (size_t worker = 0; worker < MS_PARALLEL_MAX_WORKERS; worker++) {
    if (!loop->started[worker]) {
      continue;
    }
    MirModule *view = &loop->views[worker];
    ms_arena_absorb(&m->arena, &view->arena);
    MirModule expected = *m;
    expected.arena = view->arena;
    if (!ms_span_equal(ms_span_of((const uint8_t *)&expected, sizeof expected),
                       ms_span_of((const uint8_t *)view, sizeof *view))) {
      ms_fatal(MS_FATAL_INVARIANT, "a per-function pass changed the module");
    }
  }
  const bool changed = atomic_load(&loop->changed);
  ms_arena_free(&scratch);
  return changed;
}

static MsString off_list;

static void pass_off_load(void) {
  if (!ms_env_get("MS_OPT_OFF", &off_list)) {
    off_list = ms_string_empty();
  }
}

bool opt_pass_off(const char *name) {
  const MsSpan list = ms_string_span(&off_list);
  for (size_t at = 0; at < list.len;) {
    size_t end = at;
    while (end < list.len && list.ptr[end] != ',') {
      end++;
    }
    const MsSpan part = ms_span_of(list.ptr + at, end - at);
    if (ms_span_is_text(part, name) || ms_span_is_text(part, "all")) {
      return true;
    }
    at = end + 1;
  }
  return false;
}

/* ---- pipeline driver ---- */

typedef enum FuncPass { FP_SIMPLIFY, FP_COPYELIM, FP_RANGE, FP_COUNT } FuncPass;

#define FP_BIT(p) (1u << (p))
#define FP_ALL (FP_BIT(FP_COUNT) - 1u)

static const uint32_t func_pass_enabled_by[FP_COUNT] = {
    [FP_SIMPLIFY] = FP_ALL & ~FP_BIT(FP_SIMPLIFY),
    [FP_COPYELIM] = FP_BIT(FP_SIMPLIFY),
    [FP_RANGE] = 0,
};

static bool run_func_pass(MirModule *m, MirFunc *f, FuncPass pass) {
  static const char *const names[FP_COUNT] = {"simplify", "copyelim", "range"};
  if (opt_pass_off(names[pass])) {
    return false;
  }
  switch (pass) {
  case FP_SIMPLIFY: return opt_simplify_func(m, f);
  case FP_COPYELIM: return opt_copyelim_func(m, f);
  case FP_RANGE: return opt_range_func(m, f);
  case FP_COUNT: break;
  }
  return false;
}

static bool function_round(MirModule *m, MirFunc *f, uint32_t *dirty, bool first) {
  bool changed = false;
  for (uint32_t p = 0; p < FP_COUNT; p++) {
    if (!first && (dirty[p] & func_pass_enabled_by[p]) == 0) {
      continue;
    }
    dirty[p] = 0;
    if (run_func_pass(m, f, (FuncPass)p)) {
      changed = true;
      for (uint32_t q = 0; q < FP_COUNT; q++) {
        dirty[q] |= q == p ? 0 : FP_BIT(p);
      }
    }
  }
  return changed;
}

static bool function_step(MirModule *view, MirFunc *f) {
  bool changed = false;
  uint32_t dirty[FP_COUNT] = {0};
  for (int round = 0; round < OPT_FUNCTION_ROUNDS; round++) {
    if (!function_round(view, f, dirty, round == 0)) {
      break;
    }
    changed = true;
  }
  return changed;
}

static void function_passes(MirModule *m) { (void)opt_for_each_func(m, function_step); }

typedef struct OptStep {
  const char *name;
  bool (*run)(MirModule *m);
  bool (*fn)(MirModule *view, MirFunc *f);
} OptStep;
#define STEP(fn) {#fn, fn, NULL}
#define STEP_FN(name, fn) {name, NULL, fn}

static bool strfuse_step(MirModule *m) {
  bool changed = !opt_pass_off("strfuse") && opt_strfuse(m);
  if (!opt_pass_off("appendfast") && opt_appendfast(m)) {
    changed |= opt_inline_always(m);
  }
  return changed;
}

static bool fastpaths_step(MirModule *m) {
  bool changed = !opt_pass_off("viewfast") && opt_viewfast(m);
  changed |= !opt_pass_off("pushreserve") && opt_pushreserve(m);
  changed |= !opt_pass_off("bytesfast") && opt_bytesfast(m);
  changed |= !opt_pass_off("strfast") && opt_strfast(m);
  return changed && opt_inline_always(m);
}

static bool opt_fuse_step(MirModule *m) {
  (void)opt_unwind_sites(m);
  (void)opt_unwind_thread(m);
  (void)opt_for_each_func(m, opt_simplify_func);
  return opt_fuse(m);
}

static bool probe_step(MirModule *m) { return opt_probe(m) && opt_inline_always(m); }

static const OptStep early_steps[] = {
    STEP(opt_unwind_sites),
    STEP_FN("opt_simplify", opt_simplify_func),
    STEP_FN("opt_copyelim", opt_copyelim_func),
    STEP(opt_inline),
    STEP(probe_step),
    STEP(opt_splitview),
    STEP(opt_unwind_sites),
    STEP(opt_unwind_thread),
    STEP(strfuse_step),
};

static const OptStep late_steps[] = {
    STEP(opt_fieldload),
    STEP(strfuse_step),
    STEP(opt_fuse_step),
    STEP_FN("opt_lastuse", opt_lastuse_func),
    STEP_FN("opt_copyelim", opt_copyelim_func),
    STEP(opt_exit_drops),
    STEP(opt_unwind_pairs),
    STEP(opt_bytetake),
    STEP(opt_copyelim_takes),
    STEP_FN("opt_simplify", opt_simplify_func),
    STEP(fastpaths_step),
    STEP(opt_unwind_tails),
};

static bool verify_each_step;

static void format_verify_errors(const MirVerifyErrors *errors, MsStrBuild *out) {
  for (size_t index = 0; index < errors->errors.len; index++) {
    mir_verify_error_text(&errors->errors.ptr[index], out);
    ms_strbuild_append_byte(out, '\n');
  }
}

static void verify_after(MirModule *m, const char *step) {
  MirVerifyErrors errors = {0};
  if (mir_verify_module(m, false, &errors)) {
    mir_verify_errors_free(&errors);
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "module does not verify after the `%s` step:\n", step);
  format_verify_errors(&errors, &text);
  const MsSpan report = ms_strbuild_span(&text);
  (void)fwrite(report.ptr, 1, report.len, stderr);
  ms_fatal(MS_FATAL_INVARIANT, "the optimiser broke the module");
}

static void run_steps(MirModule *m, const OptStep *steps, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (opt_pass_off(steps[i].name)) {
      continue;
    }
    if (steps[i].run != NULL) {
      (void)steps[i].run(m);
    } else {
      (void)opt_for_each_func(m, steps[i].fn);
    }
    if (verify_each_step) {
      verify_after(m, steps[i].name);
    }
  }
}

void mir_optimize_prepare_env(void) {
  pass_off_load();
  MsString verify_value;
  verify_each_step = ms_env_get("MS_OPT_VERIFY", &verify_value);
  if (verify_each_step) ms_string_release(&verify_value);
}

void mir_optimize_config(MsStrBuild *out) {
  pass_off_load();
  const MsSpan list = ms_string_span(&off_list);
  for (unsigned shift = 0; shift < 32; shift += 8) {
    ms_strbuild_append_byte(out, (uint8_t)(list.len >> shift));
  }
  ms_strbuild_append(out, list);
}

bool mir_optimize(MirModule *m, bool compact, bool verify, MsStrBuild *error) {
  if (!m->single_thread) {
    mir_optimize_prepare_env();
  }
  m->drops_cached = true;
  m->inline_base = compact ? OPT_INLINE_COMPACT_THRESHOLD : OPT_INLINE_BASE_THRESHOLD;
  run_steps(m, early_steps, sizeof early_steps / sizeof early_steps[0]);
  (void)opt_entry_ranges(m);
  function_passes(m);
  run_steps(m, late_steps, sizeof late_steps / sizeof late_steps[0]);
  if (!verify) {
    return true;
  }
  MirVerifyErrors errors = {0};
  const bool ok = mir_verify_module(m, false, &errors);
  if (!ok) {
    ms_strbuild_append_text(error, "module does not verify after optimising:\n");
    format_verify_errors(&errors, error);
  }
  mir_verify_errors_free(&errors);
  return ok;
}
