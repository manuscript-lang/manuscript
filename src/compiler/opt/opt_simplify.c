/* The `simplify` pass: constant folding, algebraic identities, strength reduction, trivial
 * block-parameter elimination, branch folding, block merging, jump threading, dominator-scoped
 * value numbering, pattern rewrites (known alts, shields, put-takes, repeated map probes, dead
 * owned constructors) and dead code elimination. Folding rules live in opt_simplify_fold.c.
 *
 * Checked operations are only weakened when the pass proves they cannot fault; owned droppable
 * values are never merged or deleted unless dead, so ownership stays linear. */
#include "compiler/opt/opt_internal.h"

enum { SD_MAX_ARGS = 64 };

static const MirExtern *sm_extern_of(const MirModule *m, const MirInst *i) {
  return i->op == MOP_CallRt && i->imm.tag == MI_EXT ? &m->externs.ptr[i->imm.a] : NULL;
}

static bool sm_has_value(const MirValue *v, uint32_t n, MirValue x) {
  for (uint32_t k = 0; k < n; k++) {
    if (v[k] == x) {
      return true;
    }
  }
  return false;
}

/* ---- block parameters ---- */

static bool sm_phis(MirModule *m, MirFunc *f) {
  mir_func_compact_blocks(f);
  size_t non_entry_params = 0;
  for (uint32_t bi = 1; bi < f->blocks.len; bi++) {
    non_entry_params += f->blocks.ptr[bi].params.len;
  }
  if (non_entry_params == 0) {
    return false;
  }
  MsArena arena = ms_arena_new();
  const OptIncoming in = opt_incoming_args(&arena, f);
  MirBlock *defb = opt_def_blocks(&arena, f);
  uint32_t *uses = mir_use_counts(&arena, f);
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  bool *drop = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)in.base[f->blocks.len] + 1), any = false;
  for (uint32_t bi = 1; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t pi = 0; pi < b->params.len; pi++) {
      const MirBlockParam *p = &b->params.ptr[pi];
      const uint32_t slot = in.base[bi] + pi;
      if (uses[p->value] == 0 && (p->mode != MM_MOVE || !mir_needs_drop(m, f->values.ptr[p->value]))) {
        drop[slot] = any = true;
        continue;
      }
      MirValue v = MIR_NONE;
      if (opt_param_single_val(&in, slot, p->value, NULL, &v) && defb[v] != bi) {
        opt_subst_set(&subst, p->value, v);
        drop[slot] = any = true;
      }
    }
  }
  if (any) {
    opt_drop_block_params(m, f, in.base, drop);
    opt_subst_apply(f, &subst);
  }
  ms_arena_free(&arena);
  return any;
}

/* ---- block merging and jump threading ---- */

static bool sb_merge_blocks(MirFunc *f) {
  MsArena arena = ms_arena_new();
  uint32_t *edges = MS_ARENA_NEW_ARRAY(&arena, uint32_t, f->blocks.len);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirTerm *t = &f->blocks.ptr[bi].term;
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      edges[mir_term_target_const(t, s)->block]++;
    }
  }
  OptSubst subst = {0};
  bool merged = false;
  for (uint32_t p = 0; p < f->blocks.len; p++) {
    while (f->blocks.ptr[p].term.kind == MT_BR) {
      const MirTarget t = f->blocks.ptr[p].term.a;
      const uint32_t b = t.block;
      if (b == 0 || b == p || edges[b] != 1) {
        break;
      }
      if (!merged) {
        subst = opt_subst_new(&arena, (uint32_t)f->values.len);
        merged = true;
      }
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

static bool sb_thread_block(MirModule *m, MirFunc *f, OptIdList *preds, MsArena *arena, uint32_t b,
                            const uint32_t *uses, uint32_t *forward) {
  const MirBlockData *blk = &f->blocks.ptr[b];
  if (blk->insts.len != 0 || blk->term.kind != MT_BR) {
    return false;
  }
  MirTarget t = blk->term.a;
  if (t.block == b) {
    return false;
  }
  if (blk->params.len == 0 && t.nargs == 0) {
    uint32_t final = t.block;
    while (forward[final] != MIR_NONE) {
      final = forward[final];
    }
    if (final == b) {
      return false;
    }
    forward[b] = t.block = final;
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
      *e = (MirTarget){t.block, args, t.nargs};
      did = true;
    }
    opt_id_push(arena, &preds[t.block], pb);
  }
  return did;
}

static bool sb_thread_edges(MirModule *m, MirFunc *f) {
  bool any = false;
  for (uint32_t b = 1; b < f->blocks.len && !any; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    any = blk->insts.len == 0 && blk->term.kind == MT_BR && blk->term.a.block != b;
  }
  if (!any) {
    return false;
  }
  MsArena arena = ms_arena_new();
  uint32_t *uses = mir_use_counts(&arena, f);
  OptIdList *preds = sb_pred_blocks(&arena, f);
  uint32_t *forward = opt_new_u32_none(&arena, (size_t)f->blocks.len + 1);
  bool changed = false;
  for (uint32_t b = (uint32_t)f->blocks.len; b-- > 1;) {
    changed |= sb_thread_block(m, f, preds, &arena, b, uses, forward);
  }
  ms_arena_free(&arena);
  return changed;
}

static bool sb_thread_flag_branches(MirModule *m, MirFunc *f) {
  bool any_join = false;
  for (uint32_t j = 1; j < f->blocks.len && !any_join; j++) {
    const MirBlockData *blk = &f->blocks.ptr[j];
    any_join = blk->insts.len == 0 && blk->params.len == 1 && blk->term.kind == MT_CONDBR &&
               blk->term.value == blk->params.ptr[0].value && blk->params.ptr[0].mode == MM_BORROW;
  }
  if (!any_join) {
    return false;
  }
  MsArena arena = ms_arena_new();
  uint8_t *flag = MS_ARENA_NEW_ARRAY(&arena, uint8_t, f->values.len);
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
        uses[param.value] != 1 || then.block == j || els.block == j ||
        sm_has_value(then.args, then.nargs, param.value) || sm_has_value(els.args, els.nargs, param.value)) {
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

static bool sm_branches(MirModule *m, MirFunc *f) {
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
  uint32_t arg_start, nargs, next;
  MirValue value;
} SbEntry;

typedef struct SbTable {
  uint32_t *heads, mask, nentries, noperands;
  SbEntry *entries;
  MirValue *operands;
} SbTable;

typedef struct SbCse {
  MirModule *m;
  MirFunc *f;
  SbTable table;
  OptSubst subst;
  bool **dead, any;
  MirValue *scratch;
} SbCse;

static uint64_t sb_mix(uint64_t h, uint64_t x) {
  h ^= x + UINT64_C(0x9E3779B97F4A7C15) + (h << 6) + (h >> 2);
  return h * UINT64_C(0xFF51AFD7ED558CCD);
}

static uint64_t sb_hash(uint8_t op, const MirImm *imm, MirTy ty, const MirValue *args, uint32_t nargs) {
  uint64_t h = sb_mix(sb_mix(op, ty), imm->tag);
  h = sb_mix(h, ((uint64_t)imm->a << 32) | imm->b);
  h = sb_mix(h, ((uint64_t)imm->c << 32) | (uint64_t)imm->tag);
  h = sb_mix(h, (uint64_t)imm->i);
  for (uint32_t k = 0; k < nargs; k++) {
    h = sb_mix(h, args[k]);
  }
  return h ^ (h >> 29);
}

static void sb_number_block(SbCse *c, uint32_t b) {
  const MirBlockData *blk = &c->f->blocks.ptr[b];
  for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
    const MirInst *inst = &blk->insts.ptr[ii];
    if (inst->res == MIR_NONE) {
      continue;
    }
    const MirTy ty = c->f->values.ptr[inst->res];
    const MirOp op = (MirOp)inst->op;
    const bool checked = op == MOP_IAddChk || op == MOP_ISubChk || op == MOP_IMulChk || op == MOP_INegChk ||
                         op == MOP_SDivChk || op == MOP_SRemChk;
    const bool view = op == MOP_TypeGet;
    const MirOpInfo *info = &mir_op_info[op];
    const bool ok = (info->effects == 0 && info->has_result && op != MOP_Slot && op != MOP_Clone) ||
                    op == MOP_AltTag || checked || view;
    if (!ok || (mir_needs_drop(c->m, ty) && !view)) {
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
    MirValue prev = MIR_NONE;
    for (uint32_t at = c->table.heads[hash & c->table.mask]; at != 0;) {
      const SbEntry *e = &c->table.entries[at - 1];
      if (e->hash == hash && e->op == inst->op && e->ty == ty && opt_imm_eq(&e->imm, &inst->imm) &&
          e->nargs == inst->nargs &&
          (e->nargs == 0 || __builtin_memcmp(&c->table.operands[e->arg_start], args, sizeof(MirValue) * e->nargs) == 0)) {
        prev = e->value;
        break;
      }
      at = e->next;
    }
    if (prev != MIR_NONE) {
      opt_subst_set(&c->subst, inst->res, prev);
      c->dead[b][ii] = c->any = true;
    } else {
      const uint32_t bucket = (uint32_t)(hash & c->table.mask);
      SbEntry *e = &c->table.entries[c->table.nentries++];
      *e = (SbEntry){hash, inst->op, inst->imm, ty, c->table.noperands, inst->nargs, c->table.heads[bucket], inst->res};
      if (inst->nargs > 0) {
        __builtin_memcpy(&c->table.operands[c->table.noperands], args, sizeof(MirValue) * inst->nargs);
      }
      c->table.noperands += inst->nargs;
      c->table.heads[bucket] = c->table.nentries;
    }
  }
}

static bool sm_cse(MirModule *m, MirFunc *f) {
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
  uint32_t size = 16;
  while (size < insts * 2) {
    size *= 2;
  }
  SbCse c = {
    .m = m,
    .f = f,
    .table = {.heads = MS_ARENA_NEW_ARRAY(&arena, uint32_t, size),
              .mask = size - 1,
              .entries = MS_ARENA_NEW_ARRAY_UNINIT(&arena, SbEntry, (size_t)insts + 1),
              .operands = MS_ARENA_NEW_ARRAY_UNINIT(&arena, MirValue, (size_t)operands + 1)},
    .subst = opt_subst_new(&arena, (uint32_t)f->values.len),
    .dead = opt_dead_flags(&arena, f),
    .scratch = MS_ARENA_NEW_ARRAY_UNINIT(&arena, MirValue, widest),
  };
  if (f->blocks.len == 1) {
    sb_number_block(&c, 0);
  } else {
    const OptDom dom = opt_dom_build(&arena, f);
    uint32_t *cstart = MS_ARENA_NEW_ARRAY(&arena, uint32_t, (size_t)f->blocks.len + 2), *fill = NULL, *child = NULL;
    for (uint32_t pass = 0; pass < 2; pass++) {
      for (uint32_t k = 0; k < dom.reachable; k++) {
        const uint32_t i = dom.order[k];
        if (i == 0 || dom.idom[i] == MIR_NONE) { continue; }
        if (pass == 0) { cstart[dom.idom[i] + 1]++; } else { child[fill[dom.idom[i]]++] = i; }
      }
      if (pass == 0) {
        fill = opt_csr_prefix(&arena, cstart, (uint32_t)f->blocks.len);
        child = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint32_t, (size_t)cstart[f->blocks.len] + 1);
      }
    }
    const uint64_t exit_bit = UINT64_C(1) << 63;
    uint64_t *stack = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint64_t, 2 * (size_t)f->blocks.len + 2);
    uint32_t nstack = 0;
    stack[nstack++] = 0;
    while (nstack > 0) {
      const uint64_t s = stack[--nstack];
      if ((s & exit_bit) != 0) {
        while (c.table.nentries > (uint32_t)s) {
          const SbEntry *e = &c.table.entries[--c.table.nentries];
          c.table.heads[e->hash & c.table.mask] = e->next;
          c.table.noperands = e->arg_start;
        }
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

/* ---- pattern passes ---- */

static bool sm_known_alts(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  const MirInst **alts = MS_ARENA_NEW_ARRAY(&arena, const MirInst *, f->values.len);
  bool *plain_alt = MS_ARENA_NEW_ARRAY(&arena, bool, f->values.len);
  bool any = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if ((i->op != MOP_AltNew && i->op != MOP_AltView) || i->imm.tag != MI_CASE || i->res == MIR_NONE) {
        continue;
      }
      /* The tag of a constructor is known whatever it holds. A view holds its payload by borrow, so reading it back
       * is the operand; an owner may do so only when the payload needs no drop. */
      bool plain = true;
      for (uint32_t k = 0; k < i->nargs && plain && i->op == MOP_AltNew; k++) {
        plain = !mir_needs_drop(m, f->values.ptr[i->args[k]]);
      }
      alts[i->res] = i;
      plain_alt[i->res] = plain;
      any = true;
    }
  }
  bool changed = false;
  if (any) {
    OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      MirBlockData *blk = &f->blocks.ptr[bi];
      uint32_t kept = 0;
      for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
        MirInst i = blk->insts.ptr[ii];
        const MirInst *src = i.nargs > 0 ? alts[i.args[0]] : NULL;
        if (src != NULL && i.op == MOP_AltTag) {
          i.op = MOP_IConst;
          i.imm = mir_imm_int((int64_t)src->imm.b);
          i.nargs = 0;
          changed = true;
        } else if (src != NULL && plain_alt[i.args[0]] && i.op == MOP_AltGet && i.imm.tag == MI_ALTFIELD &&
                   i.imm.b == src->imm.b && i.res != MIR_NONE && i.imm.c < src->nargs) {
          opt_subst_set(&subst, i.res, src->args[i.imm.c]);
          changed = true;
          continue;
        }
        blk->insts.ptr[kept++] = i;
      }
      blk->insts.len = kept;
    }
    if (subst.count > 0) {
      opt_subst_apply(f, &subst);
    }
  }
  ms_arena_free(&arena);
  return changed;
}

static bool sm_shields(const MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    uint32_t *list = MS_ARENA_NEW_ARRAY(&arena, uint32_t, b->insts.len + 1), at = 0, count = 0;
    bool is_open = false;
    for (uint32_t i = 0; i < b->insts.len; i++) {
      const MirInst *in = &b->insts.ptr[i];
      const MirExtern *d = sm_extern_of(m, in);
      const uint8_t role = d != NULL ? d->role : (uint8_t)MR_NONE;
      const bool quiet = in->op == MOP_CallRt ? (d == NULL || d->leaf || d->noreturn)
                                              : (in->op != MOP_CallInd && in->op != MOP_CallMethod && in->op != MOP_Call);
      if (role == MR_SHIELD_ENTER) {
        is_open = true;
        at = i;
      } else if (role == MR_SHIELD_EXIT && is_open) {
        list[count++] = at;
        list[count++] = i;
        is_open = false;
        changed = true;
      } else if (is_open && !quiet) {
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
    opt_mark_term_values(&b->term, non_private);
  }
  return non_private;
}

static bool sm_put_takes(MirFunc *f) {
  MsArena arena = ms_arena_new();
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  bool **dead = opt_dead_flags(&arena, f), any = false;
  const bool *non_private = NULL;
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
            dead[bi][pi] = dead[bi][ti] = any = true;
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

static bool sm_map_probes(const MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  const MirPreds preds = mir_preds(&arena, f);
  OptCache **ends = MS_ARENA_NEW_ARRAY(&arena, OptCache *, f->blocks.len);
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  bool **removed = opt_dead_flags(&arena, f);
  OptIdList slots_dropped = {0};
  uint32_t *stamp = MS_ARENA_NEW_ARRAY(&arena, uint32_t, f->values.len), gen = 0;
  MirValue *key = MS_ARENA_NEW_ARRAY(&arena, MirValue, f->values.len);
  MirBlock *order = NULL;
  const uint32_t count = mir_rpo(&arena, f, &order);
  for (uint32_t k = 0; k < count; k++) {
    const uint32_t bi = order[k];
    const OptCache *src = mir_preds_count(&preds, bi) == 1 && mir_pred(&preds, bi, 0) != bi
                              ? ends[mir_pred(&preds, bi, 0)]
                              : NULL;
    OptCache *table = MS_ARENA_NEW(&arena, OptCache);
    if (src != NULL && src->n > 0) {
      table->v = MS_ARENA_NEW_ARRAY_UNINIT(&arena, OptCacheEntry, src->n);
      __builtin_memcpy(table->v, src->v, sizeof *table->v * src->n);
      table->n = table->cap = src->n;
    }
    gen++;
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
      const MirExtern *e = sm_extern_of(m, inst);
      if (e != NULL && mir_name_is(m, e->name, "msrt_map_get_ptr") && inst->nargs == 4) {
        MirValue a[4];
        for (uint32_t j = 0; j < 4; j++) {
          a[j] = opt_subst_resolve(&subst, inst->args[j]);
        }
        if (stamp[a[3]] == gen && inst->res != MIR_NONE) {
          const uint64_t pk[5] = {inst->imm.a, a[0], a[1], a[2], key[a[3]]};
          const uint32_t prev = opt_cache_get(table, pk, 5);
          if (prev != MIR_NONE) {
            opt_subst_set(&subst, inst->res, prev);
            removed[bi][ii] = true;
            opt_id_push(&arena, &slots_dropped, a[3]);
          } else {
            opt_cache_put(&arena, table, pk, 5, inst->res);
          }
        }
      } else if (inst->op == MOP_Store || inst->op == MOP_Put || inst->op == MOP_Take) {
        stamp[inst->args[0]] = inst->op == MOP_Store ? gen : 0;
        if (inst->op == MOP_Store) {
          key[inst->args[0]] = opt_subst_resolve(&subst, inst->args[1]);
        }
      } else if ((mir_op_info[inst->op].effects & (MIR_E_IO | MIR_E_OWNERSHIP | MIR_E_ALLOC)) != 0 &&
                 inst->op != MOP_TypeSet) {
        table->n = 0;
        gen++;
      }
    }
    ends[bi] = table;
  }
  const bool removed_any = slots_dropped.n > 0 || subst.count > 0;
  if (removed_any) {
    uint32_t *uses = mir_use_counts(&arena, f);
    bool *dead_slot = MS_ARENA_NEW_ARRAY(&arena, bool, f->values.len);
    for (uint32_t k = 0; k < slots_dropped.n; k++) {
      dead_slot[slots_dropped.v[k]] = uses[slots_dropped.v[k]] == 2;
    }
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
        removed[bi][ii] |= (i->op == MOP_Store && dead_slot[i->args[0]]) ||
                           (i->op == MOP_Slot && i->res != MIR_NONE && dead_slot[i->res]);
      }
    }
    opt_sweep_dead(f, (bool *const *)removed, &arena);
    opt_subst_apply(f, &subst);
  }
  ms_arena_free(&arena);
  return removed_any;
}

static bool sd_constructor(const MirModule *m, const MirFunc *f, const MirInst *i) {
  MirMode mode;
  if (i->res == MIR_NONE || !mir_result_mode(m, f, i, &mode) || mode != MM_MOVE || i->nargs > SD_MAX_ARGS) {
    return false;
  }
  const MirExtern *e = sm_extern_of(m, i);
  return i->op == MOP_AltNew || i->op == MOP_TypeNew || i->op == MOP_Clone || i->op == MOP_ListNew ||
         i->op == MOP_ListLit || (e != NULL && e->pure && e->fresh);
}

static void sd_clear(bool *cand, uint32_t *rem, bool *changed, MirValue v) {
  if (cand[v]) {
    cand[v] = false;
    (*rem)--;
    *changed = true;
  }
}

static bool sm_dead_owned(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  bool *cand = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)f->values.len + 1);
  uint32_t rem = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (sd_constructor(m, f, i) && !cand[i->res]) {
        cand[i->res] = true;
        rem++;
      }
    }
  }
  if (rem == 0) {
    ms_arena_free(&arena);
    return false;
  }
  MirBits owned = {0};
  for (int pass = 0; pass < 2 && rem > 0; pass++) {
    if (pass == 1) {
      owned = mir_owned_values(&arena, m, f, true);
    }
    for (bool chg = true; chg && rem > 0;) {
      chg = false;
      for (uint32_t bi = 0; bi < f->blocks.len && rem > 0; bi++) {
        const MirBlockData *b = &f->blocks.ptr[bi];
        for (uint32_t ii = 0; ii < b->insts.len; ii++) {
          const MirInst *i = &b->insts.ptr[ii];
          if (i->nargs == 0) {
            continue;
          }
          if (i->nargs > SD_MAX_ARGS) {
            for (uint32_t k = 0; k < i->nargs; k++) {
              sd_clear(cand, &rem, &chg, i->args[k]);
            }
          } else if (i->res != MIR_NONE && cand[i->res]) {
            if (pass == 0) {
              continue;
            }
            MirMode modes[SD_MAX_ARGS];
            mir_arg_modes(m, f, i, modes);
            for (uint32_t k = 0; k < i->nargs; k++) {
              const MirValue v = i->args[k];
              if (!((i->op == MOP_Drop || i->op == MOP_AltRelease) && cand[v]) && modes[k] == MM_MOVE &&
                  !cand[v] && mir_bits_test(&owned, v)) {
                sd_clear(cand, &rem, &chg, i->res);
                break;
              }
            }
          } else if (i->op != MOP_Drop && i->op != MOP_AltRelease) {
            for (uint32_t k = 0; k < i->nargs; k++) {
              sd_clear(cand, &rem, &chg, i->args[k]);
            }
          }
        }
        const MirTerm *t = &b->term;
        if ((t->kind == MT_RET || t->kind == MT_CONDBR || t->kind == MT_SWITCH) && t->value != MIR_NONE) {
          sd_clear(cand, &rem, &chg, t->value);
        }
        for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
          const MirTarget *tg = mir_term_target_const(t, s);
          for (uint32_t k = 0; k < tg->nargs; k++) {
            sd_clear(cand, &rem, &chg, tg->args[k]);
          }
        }
      }
    }
  }
  const bool any = rem > 0;
  if (any) {
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      MirBlockData *b = &f->blocks.ptr[bi];
      uint32_t kept = 0;
      for (uint32_t ii = 0; ii < b->insts.len; ii++) {
        const MirInst *i = &b->insts.ptr[ii];
        if (!((i->op == MOP_Drop || i->op == MOP_AltRelease) && cand[i->args[0]]) &&
            !(i->res != MIR_NONE && cand[i->res])) {
          b->insts.ptr[kept++] = *i;
        }
      }
      b->insts.len = kept;
    }
  }
  ms_arena_free(&arena);
  return any;
}

static bool sm_dce(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  uint32_t *uses = mir_use_counts(&arena, f), total = 0, nwork = 0;
  uint64_t *removable = MS_ARENA_NEW_ARRAY(&arena, uint64_t, f->values.len);
  bool **dead = opt_dead_flags(&arena, f);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    total += f->blocks.ptr[bi].insts.len;
  }
  MirValue *work = MS_ARENA_NEW_ARRAY(&arena, MirValue, (size_t)f->values.len + total + 1);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
      if (inst->res == MIR_NONE) {
        continue;
      }
      MirMode mode = MM_BORROW;
      const bool owned = mir_result_mode(m, f, inst, &mode) && mode == MM_MOVE;
      if ((mir_op_info[inst->op].effects & (MIR_E_WRITES | MIR_E_FAULTS | MIR_E_IO | MIR_E_OWNERSHIP)) == 0 &&
          !owned) {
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
    dead[bi][ii] = changed = true;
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

enum { SM_ALTS = 1, SM_SHIELDS = 2, SM_PUT_TAKES = 4, SM_PROBES = 8, SM_DEAD_OWNED = 16 };

static uint32_t sm_present(const MirModule *m, const MirFunc *f) {
  uint32_t mask = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *i = &b->insts.ptr[ii];
      if (i->op == MOP_AltNew) { mask |= SM_ALTS | SM_DEAD_OWNED; }
      else if (i->op == MOP_AltView) { mask |= SM_ALTS; }
      else if (i->op == MOP_Put) { mask |= SM_PUT_TAKES; }
      else if (i->op == MOP_TypeNew || i->op == MOP_Clone || i->op == MOP_ListNew || i->op == MOP_ListLit) { mask |= SM_DEAD_OWNED; }
      else {
        const MirExtern *e = sm_extern_of(m, i);
        if (e != NULL) {
          if (e->role == MR_SHIELD_ENTER) { mask |= SM_SHIELDS; }
          if (e->pure && e->fresh) { mask |= SM_DEAD_OWNED; }
          if (mir_name_is(m, e->name, "msrt_map_get_ptr")) { mask |= SM_PROBES; }
        }
      }
    }
  }
  return mask;
}

bool opt_simplify_func(MirModule *m, MirFunc *f) {
  bool any = false;
  for (uint32_t round = 0; round < 24; round++) {
    for (uint32_t inner = 0; inner < 24; inner++) {
      bool c = opt_simplify_fold(m, f);
      c |= sm_phis(m, f);
      c |= sm_branches(m, f);
      c |= sm_cse(m, f);
      c |= sm_dce(m, f);
      if (!c) { break; }
      any = true;
    }
    uint32_t mask = sm_present(m, f);
    bool pat = false;
    if ((mask & SM_ALTS) && sm_known_alts(m, f)) { pat = true; mask = sm_present(m, f); }
    if ((mask & SM_SHIELDS) && sm_shields(m, f)) { pat = true; mask = sm_present(m, f); }
    if ((mask & SM_PUT_TAKES) && sm_put_takes(f)) { pat = true; mask = sm_present(m, f); }
    if ((mask & SM_PROBES) && sm_map_probes(m, f)) { pat = true; mask = sm_present(m, f); }
    if ((mask & SM_DEAD_OWNED) && sm_dead_owned(m, f)) { pat = true; }
    if (!pat) {
      break;
    }
    any = true;
  }
  return any;
}
