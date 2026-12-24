/* compiler/opt/opt_loop.c: loop versioning for affine bounds and checked-arithmetic elimination. */
#include <limits.h>
#include "compiler/opt/opt_internal.h"

enum { LOOP_MAX_BLOCKS = 48 };
typedef enum LoopValKind { LV_NONE, LV_INV, LV_AFF } LoopValKind;
typedef enum HoistKind { HOIST_NONE, HOIST_ADD, HOIST_SUB, HOIST_MUL, HOIST_BOUNDS } HoistKind;

typedef struct LoopVal {
  LoopValKind kind;
  MirValue lo;   /* LV_INV: preheader value; LV_AFF: value at iv == lo */
  MirValue last; /* LV_AFF: value at iv == hi - 1 */
} LoopVal;

typedef struct LoopBuild {
  MirModule *m;
  MirFunc *f;
  MsArena *a;
  OptInstVec insts;
  MirLoc loc;
} LoopBuild;

static MirValue lb_emit(LoopBuild *lb, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty) {
  const MirValue res = mir_new_value(lb->f, ty);
  const MirInst in = opt_inst_make(lb->m, op, args, nargs, imm, res, lb->loc);
  opt_inst_vec_push(lb->a, &lb->insts, &in);
  return res;
}

static MirValue lb_const(LoopBuild *lb, int64_t val, MirTy ty) {
  return lb_emit(lb, MOP_Const, NULL, 0, mir_imm_int(val), ty);
}

static MirValue lb_conv(LoopBuild *lb, MirValue v, MirTy ty) {
  if (mir_value_ty(lb->f, v) == ty) return v;
  return lb_emit(lb, MOP_Conv, &v, 1, mir_imm_none(), ty);
}

static MirValue lb_bin(LoopBuild *lb, MirOp op, MirValue x, MirValue y, MirTy ty) {
  const MirValue a[2] = {lb_conv(lb, x, ty), lb_conv(lb, y, ty)};
  return lb_emit(lb, op, a, 2, mir_imm_none(), ty);
}

static MirValue lb_cmp(LoopBuild *lb, MirCc cc, MirValue x, MirValue y, MirTy ty) {
  const MirValue a[2] = {lb_conv(lb, x, ty), lb_conv(lb, y, ty)};
  return lb_emit(lb, MOP_Cmp, a, 2, mir_imm_cc(cc), MIR_BOOL);
}

static MirValue lb_and(LoopBuild *lb, MirValue x, MirValue y) {
  const MirValue a[2] = {x, y};
  return lb_emit(lb, MOP_And, a, 2, mir_imm_none(), MIR_BOOL);
}

static bool is_i64_ty(MirTy ty) { return ty == MIR_INT || ty == MIR_UINT64; }

static bool is_const_int(const MirInst *const *def_inst, MirValue v, int64_t *out) {
  const MirInst *in = def_inst[v];
  if (in == NULL || in->op != MOP_Const || in->imm.tag != MI_INT) return false;
  *out = in->imm.i;
  return true;
}

static bool is_iv_step_one(const MirFunc *f, const MirInst *const *def_inst, MirValue iv, MirValue next) {
  const MirInst *in = def_inst[next];
  if (in == NULL || in->nargs != 2) return false;
  const MirOp key = mir_key(in);
  if (key != MOP_IAdd && key != MOP_UAddChk && key != MOP_IAddChk) return false;
  if (!is_i64_ty(mir_value_ty(f, next))) return false;
  int64_t c = 0;
  return (in->args[0] == iv && is_const_int(def_inst, in->args[1], &c) && c == 1) ||
         (in->args[1] == iv && is_const_int(def_inst, in->args[0], &c) && c == 1);
}

static const MirTarget *edge_target(const MirBlockData *from, MirBlock to) {
  const uint32_t nt = mir_term_ntargets(&from->term);
  const MirTarget *found = NULL;
  for (uint32_t i = 0; i < nt; i++) {
    const MirTarget *t = mir_term_target_const(&from->term, i);
    if (t->block == to) {
      if (found != NULL) return NULL;
      found = t;
    }
  }
  return found;
}

static bool collect_loop_blocks(MsArena *a, const MirFunc *f, const MirPreds *preds, const MirDomTree *dom,
                                MirBlock hdr, MirBlock latch, bool *in_loop, uint32_t *count_out) {
  const uint32_t nb = (uint32_t)f->blocks.len;
  MirBlock *stack = MS_ARENA_NEW_ARRAY_UNINIT(a, MirBlock, (size_t)nb);
  uint32_t sp = 0, count = 0;
  in_loop[hdr] = true;
  count++;
  if (!in_loop[latch]) { in_loop[latch] = true; count++; stack[sp++] = latch; }
  while (sp > 0) {
    const MirBlock cur = stack[--sp];
    if (!mir_tree_dominates(dom, hdr, cur)) return false;
    const uint32_t np = mir_preds_count(preds, cur);
    for (uint32_t i = 0; i < np; i++) {
      const MirBlock p = mir_pred(preds, cur, i);
      if (in_loop[p]) continue;
      if (count >= LOOP_MAX_BLOCKS) return false;
      in_loop[p] = true;
      count++;
      stack[sp++] = p;
    }
  }
  /* Reject nested loops and multiple backedges to hdr. */
  for (uint32_t bi = 0; bi < nb; bi++) {
    if (!in_loop[bi]) continue;
    const MirBlockData *b = &f->blocks.ptr[bi];
    const uint32_t nt = mir_term_ntargets(&b->term);
    for (uint32_t i = 0; i < nt; i++) {
      const MirBlock dst = mir_term_target_const(&b->term, i)->block;
      if (dst == hdr && bi != latch) return false;
      if (dst != hdr && in_loop[dst] && mir_tree_dominates(dom, dst, bi)) return false;
    }
  }
  *count_out = count;
  return true;
}

static bool loop_vals_stay_local(const MirFunc *f, const bool *in_loop, const MirBlock *def_blk) {
  const uint32_t nb = (uint32_t)f->blocks.len;
  for (uint32_t bi = 0; bi < nb; bi++) {
    if (in_loop[bi]) continue;
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *in = &b->insts.ptr[ii];
      for (uint32_t k = 0; k < in->nargs; k++) {
        const MirValue v = in->args[k];
        if (v != MIR_NONE && def_blk[v] != MIR_NONE && in_loop[def_blk[v]]) return false;
      }
    }
    const MirTerm *t = &b->term;
    if (opt_term_has_val(t) && def_blk[t->value] != MIR_NONE && in_loop[def_blk[t->value]]) return false;
    const uint32_t nt = mir_term_ntargets(t);
    for (uint32_t i = 0; i < nt; i++) {
      const MirTarget *tg = mir_term_target_const(t, i);
      for (uint32_t k = 0; k < tg->nargs; k++) {
        const MirValue v = tg->args[k];
        if (v != MIR_NONE && def_blk[v] != MIR_NONE && in_loop[def_blk[v]]) return false;
      }
    }
  }
  return true;
}

static void find_invariant_slots(const MirFunc *f, const bool *in_loop, const MirInst *const *def_inst,
                                 const MirBlock *def_blk, const MirDomTree *dom, MirBlock hdr, bool *inv_slot) {
  const uint32_t nv = (uint32_t)f->values.len;
  for (uint32_t v = 0; v < nv; v++) {
    if (def_inst[v] != NULL && def_inst[v]->op == MOP_Slot && def_blk[v] != MIR_NONE && def_blk[v] != hdr &&
        mir_tree_dominates(dom, def_blk[v], hdr)) {
      inv_slot[v] = true;
    }
  }
  bool loop_writes = false;
  for (uint32_t bi = 0; bi < f->blocks.len && !loop_writes; bi++) {
    if (!in_loop[bi]) continue;
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirOp op = b->insts.ptr[ii].op;
      if (op == MOP_Store || op == MOP_Call) { loop_writes = true; break; }
    }
  }
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    const bool inside = in_loop[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *in = &b->insts.ptr[ii];
      for (uint32_t k = 0; k < in->nargs; k++) {
        const MirValue v = in->args[k];
        if (v >= nv || !inv_slot[v]) continue;
        if (inside) {
          if (in->op != MOP_Load || k != 0 || mir_load_is_take(in)) inv_slot[v] = false;
        } else {
          const bool ok_out = (in->op == MOP_Load || in->op == MOP_Store || in->op == MOP_Drop || in->op == MOP_Release) &&
                              k == 0;
          const bool ok_call = !loop_writes && in->op == MOP_Call;
          if (!ok_out && !ok_call) inv_slot[v] = false;
        }
      }
    }
    if (opt_term_has_val(&b->term) && b->term.value < nv) inv_slot[b->term.value] = false;
    const uint32_t nt = mir_term_ntargets(&b->term);
    for (uint32_t i = 0; i < nt; i++) {
      const MirTarget *tg = mir_term_target_const(&b->term, i);
      for (uint32_t k = 0; k < tg->nargs; k++) {
        if (tg->args[k] < nv) inv_slot[tg->args[k]] = false;
      }
    }
  }
}

static MirTarget clone_loop_target(MirModule *m, const MirTarget *src, const MirBlock *bmap, const MirValue *vmap,
                                   uint32_t nv) {
  MirTarget t = *src;
  if (bmap[t.block] != MIR_NONE) t.block = bmap[t.block];
  t.args = mir_args_copy(m, src->args, src->nargs);
  for (uint32_t k = 0; k < t.nargs; k++) {
    if (t.args[k] < nv && vmap[t.args[k]] != MIR_NONE) t.args[k] = vmap[t.args[k]];
  }
  return t;
}

static bool is_outside_val(const MirFunc *f, const MirDomTree *dom, const MirBlock *def_blk, MirBlock hdr, MirValue v) {
  if (v < f->nparams) return true;
  return def_blk[v] != MIR_NONE && def_blk[v] != hdr && mir_tree_dominates(dom, def_blk[v], hdr);
}

static bool try_version_loop(MirModule *m, MirFunc *f, MsArena *a, const MirPreds *preds, const MirDomTree *dom,
                             const MirBlock *order, uint32_t rpo_n, const MirInst *const *def_inst,
                             const MirBlock *def_blk, MirBlock hdr, MirBlock *fast_hdr_out) {
  if (mir_preds_count(preds, hdr) != 2) return false;
  const MirBlock p0 = mir_pred(preds, hdr, 0), p1 = mir_pred(preds, hdr, 1);
  const bool d0 = mir_tree_dominates(dom, hdr, p0), d1 = mir_tree_dominates(dom, hdr, p1);
  if (d0 == d1) return false;
  const MirBlock pre = d0 ? p1 : p0, latch = d0 ? p0 : p1;

  const uint32_t nb = (uint32_t)f->blocks.len;
  const uint32_t nv = (uint32_t)f->values.len;
  const MirBlockData *hb = &f->blocks.ptr[hdr];
  const MirLoc hdr_term_loc = hb->term_loc;
  if (hb->term.kind != MT_CONDBR || hb->term.value >= nv) return false;
  const MirInst *cmp = def_inst[hb->term.value];
  if (cmp == NULL || cmp->op != MOP_Cmp || def_blk[hb->term.value] != hdr) return false;
  const MirCc cc = (MirCc)cmp->imm.a;
  if (cc != MCC_ULT && cc != MCC_LT) return false;
  const bool is_signed = cc == MCC_LT;
  const MirValue iv = cmp->args[0], hi = cmp->args[1];
  if (iv >= nv || hi >= nv) return false;
  const MirTy iv_ty = mir_value_ty(f, iv);
  if (is_signed ? (iv_ty != MIR_INT) : (iv_ty != MIR_UINT64)) return false;
  if (!is_outside_val(f, dom, def_blk, hdr, hi)) return false;

  uint32_t iv_pi = UINT32_MAX;
  for (uint32_t i = 0; i < hb->params.len; i++) {
    if (hb->params.ptr[i].value == iv) { iv_pi = i; break; }
  }
  if (iv_pi == UINT32_MAX) return false;

  const MirTarget *pre_tg = edge_target(&f->blocks.ptr[pre], hdr);
  const MirTarget *lat_tg = edge_target(&f->blocks.ptr[latch], hdr);
  if (pre_tg == NULL || lat_tg == NULL || iv_pi >= pre_tg->nargs || iv_pi >= lat_tg->nargs) return false;
  const MirValue lo = pre_tg->args[iv_pi], iv_next = lat_tg->args[iv_pi];
  if (lo >= nv || iv_next >= nv) return false;
  if (!is_iv_step_one(f, def_inst, iv, iv_next)) return false;

  bool *in_loop = MS_ARENA_NEW_ARRAY(a, bool, nb);
  uint32_t lcount = 0;
  if (!collect_loop_blocks(a, f, preds, dom, hdr, latch, in_loop, &lcount)) return false;
  if (!in_loop[hb->term.a.block] || in_loop[hb->term.b.block]) return false;
  if (!loop_vals_stay_local(f, in_loop, def_blk)) return false;

  bool *inv_slot = MS_ARENA_NEW_ARRAY(a, bool, nv);
  find_invariant_slots(f, in_loop, def_inst, def_blk, dom, hdr, inv_slot);

  LoopVal *lval = MS_ARENA_NEW_ARRAY(a, LoopVal, nv);
  HoistKind *hoist = MS_ARENA_NEW_ARRAY(a, HoistKind, nv);
  for (uint32_t v = 0; v < nv; v++) {
    if (is_outside_val(f, dom, def_blk, hdr, v)) lval[v] = (LoopVal){LV_INV, v, MIR_NONE};
  }

  const size_t saved_nvals = f->values.len;
  LoopBuild lb = {.m = m, .f = f, .a = a, .loc = hdr_term_loc};
  const MirValue one = lb_const(&lb, 1, iv_ty);
  const MirValue last = lb_bin(&lb, MOP_ISub, hi, one, iv_ty);
  MirValue guard = lb_cmp(&lb, cc, lo, hi, iv_ty);
  if (is_signed) guard = lb_and(&lb, guard, lb_cmp(&lb, MCC_GE, lo, lb_const(&lb, 0, MIR_INT), MIR_INT));
  lval[iv] = (LoopVal){LV_AFF, lo, last};

  uint32_t hoisted = 0, hoisted_bounds = 0;
  for (uint32_t ri = 0; ri < rpo_n; ri++) {
    const MirBlock bi = order[ri];
    if (!in_loop[bi]) continue;
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *in = &b->insts.ptr[ii];
      if (in->res == MIR_NONE || in->res >= nv) continue;
      const MirValue r = in->res;
      const MirOp key = mir_key(in);
      const MirTy rty = mir_value_ty(f, r);
      if (in->op == MOP_Const) {
        const MirValue gv = lb_emit(&lb, MOP_Const, NULL, 0, in->imm, rty);
        lval[r] = (LoopVal){LV_INV, gv, MIR_NONE};
        continue;
      }
      if (in->op == MOP_Load && !mir_load_is_take(in) && in->nargs >= 1 && in->args[0] < nv && inv_slot[in->args[0]]) {
        const MirValue gv = lb_emit(&lb, MOP_Load, in->args, in->nargs, in->imm, rty);
        lval[r] = (LoopVal){LV_INV, gv, MIR_NONE};
        continue;
      }
      if ((in->op == MOP_TypeGet || (in->op == MOP_AltGet && mir_alt_is_tag(in))) && in->nargs >= 1 &&
          in->args[0] < nv && lval[in->args[0]].kind == LV_INV) {
        const MirValue arg = lval[in->args[0]].lo;
        const MirValue gv = lb_emit(&lb, in->op, &arg, 1, in->imm, rty);
        lval[r] = (LoopVal){LV_INV, gv, MIR_NONE};
        continue;
      }
      if (in->op == MOP_Conv && in->nargs >= 1 && in->args[0] < nv && is_i64_ty(rty) &&
          is_i64_ty(mir_value_ty(f, in->args[0]))) {
        const MirTy sty = mir_value_ty(f, in->args[0]);
        const LoopVal s = lval[in->args[0]];
        if (s.kind == LV_INV) lval[r] = (LoopVal){LV_INV, lb_conv(&lb, s.lo, rty), MIR_NONE};
        else if (s.kind == LV_AFF && bi != hdr) {
          if (sty == MIR_UINT64 && rty == MIR_INT)
            guard = lb_and(&lb, guard, lb_cmp(&lb, MCC_ULE, s.last, lb_const(&lb, INT64_MAX, MIR_UINT64), MIR_UINT64));
          else if (sty == MIR_INT && rty == MIR_UINT64)
            guard = lb_and(&lb, guard, lb_cmp(&lb, MCC_GE, s.lo, lb_const(&lb, 0, MIR_INT), MIR_INT));
          lval[r] = (LoopVal){LV_AFF, lb_conv(&lb, s.lo, rty), lb_conv(&lb, s.last, rty)};
        }
        continue;
      }
      if (in->nargs < 2 || in->args[0] >= nv || in->args[1] >= nv) continue;
      if (key == MOP_UMulChk && rty == MIR_UINT64) {
        const LoopVal a0 = lval[in->args[0]], a1 = lval[in->args[1]];
        if (a0.kind == LV_INV && a1.kind == LV_INV) {
          const MirValue both = lb_bin(&lb, MOP_Or, a0.lo, a1.lo, MIR_UINT64);
          const MirValue lim = lb_const(&lb, (int64_t)(UINT64_C(1) << 32), MIR_UINT64);
          guard = lb_and(&lb, guard, lb_cmp(&lb, MCC_ULT, both, lim, MIR_UINT64));
          const MirValue prod = lb_bin(&lb, MOP_IMul, a0.lo, a1.lo, MIR_UINT64);
          lval[r] = (LoopVal){LV_INV, prod, MIR_NONE};
          hoist[r] = HOIST_MUL;
          hoisted++;
        }
        continue;
      }
      /* The induction bound iv <= hi - 1 only holds after hdr's branch `iv < hi` succeeds. */
      if (bi == hdr) continue;
      if (key == MOP_UAddChk && rty == MIR_UINT64) {
        LoopVal a0 = lval[in->args[0]], a1 = lval[in->args[1]];
        if (a0.kind == LV_INV && a1.kind == LV_AFF) { LoopVal tmp = a0; a0 = a1; a1 = tmp; }
        if (a0.kind == LV_AFF && a1.kind == LV_INV) {
          const MirValue r_lo = lb_bin(&lb, MOP_IAdd, a0.lo, a1.lo, MIR_UINT64);
          const MirValue r_last = lb_bin(&lb, MOP_IAdd, a0.last, a1.lo, MIR_UINT64);
          guard = lb_and(&lb, guard, lb_cmp(&lb, MCC_UGE, r_last, a0.last, MIR_UINT64));
          lval[r] = (LoopVal){LV_AFF, r_lo, r_last};
          hoist[r] = HOIST_ADD;
          hoisted++;
        }
        continue;
      }
      if (key == MOP_USubChk && rty == MIR_UINT64) {
        const LoopVal a0 = lval[in->args[0]], a1 = lval[in->args[1]];
        if (a0.kind == LV_AFF && a1.kind == LV_INV) {
          guard = lb_and(&lb, guard, lb_cmp(&lb, MCC_UGE, a0.lo, a1.lo, MIR_UINT64));
          const MirValue r_lo = lb_bin(&lb, MOP_ISub, a0.lo, a1.lo, MIR_UINT64);
          const MirValue r_last = lb_bin(&lb, MOP_ISub, a0.last, a1.lo, MIR_UINT64);
          lval[r] = (LoopVal){LV_AFF, r_lo, r_last};
          hoist[r] = HOIST_SUB;
          hoisted++;
        }
        continue;
      }
      if (key == MOP_IAddChk && rty == MIR_INT && is_signed) {
        LoopVal a0 = lval[in->args[0]], a1 = lval[in->args[1]];
        MirValue cv = in->args[1];
        if (a0.kind == LV_INV && a1.kind == LV_AFF) { LoopVal tmp = a0; a0 = a1; a1 = tmp; cv = in->args[0]; }
        int64_t c = 0;
        if (a0.kind == LV_AFF && a1.kind == LV_INV && is_const_int(def_inst, cv, &c) && c >= 0) {
          guard = lb_and(&lb, guard, lb_cmp(&lb, MCC_LE, a0.last, lb_const(&lb, INT64_MAX - c, MIR_INT), MIR_INT));
          const MirValue r_lo = lb_bin(&lb, MOP_IAdd, a0.lo, a1.lo, MIR_INT);
          const MirValue r_last = lb_bin(&lb, MOP_IAdd, a0.last, a1.lo, MIR_INT);
          lval[r] = (LoopVal){LV_AFF, r_lo, r_last};
          hoist[r] = HOIST_ADD;
          hoisted++;
        }
        continue;
      }
      if (key == MOP_ISubChk && rty == MIR_INT && is_signed) {
        const LoopVal a0 = lval[in->args[0]], a1 = lval[in->args[1]];
        int64_t c = 0;
        if (a0.kind == LV_AFF && a1.kind == LV_INV && is_const_int(def_inst, in->args[1], &c) && c >= 0) {
          guard = lb_and(&lb, guard, lb_cmp(&lb, MCC_GE, a0.lo, lb_const(&lb, c, MIR_INT), MIR_INT));
          const MirValue r_lo = lb_bin(&lb, MOP_ISub, a0.lo, a1.lo, MIR_INT);
          const MirValue r_last = lb_bin(&lb, MOP_ISub, a0.last, a1.lo, MIR_INT);
          lval[r] = (LoopVal){LV_AFF, r_lo, r_last};
          hoist[r] = HOIST_SUB;
          hoisted++;
        }
        continue;
      }
      if (key == MOP_BoundsChk) {
        const LoopVal idx = lval[in->args[0]], len = lval[in->args[1]];
        if (idx.kind == LV_AFF && len.kind == LV_INV) {
          guard = lb_and(&lb, guard, lb_cmp(&lb, MCC_ULT, idx.last, len.lo, MIR_UINT64));
          lval[r] = idx;
          hoist[r] = HOIST_BOUNDS;
          hoisted++;
          hoisted_bounds++;
        }
      }
    }
  }
  if (hoisted < 2 && hoisted_bounds == 0) {
    f->values.len = saved_nvals;
    return false;
  }

  /* Allocate guard block and cloned fast-loop blocks + values. */
  MirBlock *bmap = opt_new_u32_none(a, nb);
  MirValue *vmap = opt_new_u32_none(a, nv);
  const MirBlock gblk = (MirBlock)f->blocks.len;
  mir_block_list_push(&f->blocks, mir_block_empty());
  for (uint32_t bi = 0; bi < nb; bi++) {
    if (!in_loop[bi]) continue;
    bmap[bi] = (MirBlock)f->blocks.len;
    mir_block_list_push(&f->blocks, mir_block_empty());
    const MirBlockData *ob = &f->blocks.ptr[bi];
    for (uint32_t pi = 0; pi < ob->params.len; pi++) {
      const MirValue ov = ob->params.ptr[pi].value;
      vmap[ov] = mir_new_value(f, mir_value_ty(f, ov));
    }
    for (uint32_t ii = 0; ii < ob->insts.len; ii++) {
      const MirValue ov = ob->insts.ptr[ii].res;
      if (ov != MIR_NONE && hoist[ov] != HOIST_BOUNDS) vmap[ov] = mir_new_value(f, mir_value_ty(f, ov));
    }
  }
  /* Resolve HOIST_BOUNDS results to their mapped index value. */
  for (uint32_t ri = 0; ri < rpo_n; ri++) {
    const MirBlock bi = order[ri];
    if (!in_loop[bi]) continue;
    const MirBlockData *ob = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < ob->insts.len; ii++) {
      const MirInst *in = &ob->insts.ptr[ii];
      if (in->res != MIR_NONE && hoist[in->res] == HOIST_BOUNDS) {
        const MirValue src = in->args[0];
        vmap[in->res] = (src < nv && vmap[src] != MIR_NONE) ? vmap[src] : src;
      }
    }
  }

  /* Populate cloned fast-loop blocks. */
  for (uint32_t bi = 0; bi < nb; bi++) {
    if (!in_loop[bi]) continue;
    const MirBlockData *ob = &f->blocks.ptr[bi];
    MirBlockData *fb = &f->blocks.ptr[bmap[bi]];
    fb->cold = ob->cold;
    fb->term_loc = ob->term_loc;
    for (uint32_t pi = 0; pi < ob->params.len; pi++) {
      mir_block_param_list_push(&fb->params, (MirBlockParam){vmap[ob->params.ptr[pi].value], ob->params.ptr[pi].mode});
    }
    for (uint32_t ii = 0; ii < ob->insts.len; ii++) {
      const MirInst *in = &ob->insts.ptr[ii];
      if (in->res != MIR_NONE && hoist[in->res] == HOIST_BOUNDS) continue;
      if (in->op == MOP_FaultSite && in->nargs == 1 && in->args[0] < nv && hoist[in->args[0]] != HOIST_NONE) {
        mir_inst_list_push(&fb->insts,
                           opt_inst_make(m, MOP_Const, NULL, 0, (MirImm){.tag = MI_BOOL, .a = 0}, vmap[in->res], in->loc));
        continue;
      }
      MirInst ci = *in;
      ci.args = mir_args_copy(m, in->args, in->nargs);
      for (uint32_t k = 0; k < ci.nargs; k++) {
        if (ci.args[k] < nv && vmap[ci.args[k]] != MIR_NONE) ci.args[k] = vmap[ci.args[k]];
      }
      ci.res = in->res == MIR_NONE ? MIR_NONE : vmap[in->res];
      if (in->res != MIR_NONE && hoist[in->res] == HOIST_ADD) {
        ci.op = MOP_Bin;
        ci.imm = (MirImm){.tag = MI_KIND, .a = (uint32_t)(MOP_IAdd - MOP_IAdd)};
      } else if (in->res != MIR_NONE && hoist[in->res] == HOIST_SUB) {
        ci.op = MOP_Bin;
        ci.imm = (MirImm){.tag = MI_KIND, .a = (uint32_t)(MOP_ISub - MOP_IAdd)};
      } else if (in->res != MIR_NONE && hoist[in->res] == HOIST_MUL) {
        ci.op = MOP_Bin;
        ci.imm = (MirImm){.tag = MI_KIND, .a = (uint32_t)(MOP_IMul - MOP_IAdd)};
      }
      mir_inst_list_push(&fb->insts, ci);
    }
    MirTerm t = ob->term;
    if (opt_term_has_val(&t) && t.value < nv && vmap[t.value] != MIR_NONE) t.value = vmap[t.value];
    if (t.kind == MT_BR) {
      t.a = clone_loop_target(m, &ob->term.a, bmap, vmap, nv);
    } else if (t.kind == MT_CONDBR) {
      t.a = clone_loop_target(m, &ob->term.a, bmap, vmap, nv);
      t.b = clone_loop_target(m, &ob->term.b, bmap, vmap, nv);
    } else if (t.kind == MT_SWITCH) {
      t.b = clone_loop_target(m, &ob->term.b, bmap, vmap, nv);
      t.cases = MS_ARENA_NEW_ARRAY(&m->arena, MirCase, (size_t)t.ncases + 1);
      for (uint32_t c = 0; c < t.ncases; c++) {
        t.cases[c] = (MirCase){ob->term.cases[c].value, clone_loop_target(m, &ob->term.cases[c].target, bmap, vmap, nv)};
      }
    }
    fb->term = t;
  }

  /* Wire guard block G and redirect preheader edge pre -> hdr to pre -> G. */
  MirTarget entry_orig = {0};
  MirBlockData *pb = &f->blocks.ptr[pre];
  const uint32_t pnt = mir_term_ntargets(&pb->term);
  for (uint32_t i = 0; i < pnt; i++) {
    MirTarget *tg = mir_term_target(&pb->term, i);
    if (tg->block == hdr) {
      entry_orig = *tg;
      *tg = (MirTarget){.block = gblk, .args = NULL, .nargs = 0};
      break;
    }
  }
  MirTarget entry_fast = opt_target_clone(m, &entry_orig);
  entry_fast.block = bmap[hdr];
  MirBlockData *gb = &f->blocks.ptr[gblk];
  opt_block_set_insts(gb, lb.insts.v, lb.insts.n);
  gb->term_loc = hdr_term_loc;
  gb->term = (MirTerm){.kind = MT_CONDBR, .value = guard, .a = entry_fast, .b = entry_orig};
  *fast_hdr_out = bmap[hdr];
  return true;
}

bool opt_loop_checks_func(MirModule *m, MirFunc *f) {
  if (f->blocks.len < 3) return false;
  bool any_chk = false;
  for (uint32_t bi = 0; bi < f->blocks.len && !any_chk; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirOp k = mir_key(&b->insts.ptr[ii]);
      if (k == MOP_BoundsChk || k == MOP_UAddChk || k == MOP_USubChk || k == MOP_IAddChk || k == MOP_ISubChk) {
        any_chk = true;
        break;
      }
    }
  }
  if (!any_chk) return false;

  MirBlock done[16];
  uint32_t ndone = 0;
  bool changed = false;
  for (uint32_t round = 0; round < 8; round++) {
    MsArena a = ms_arena_new();
    MirBlock *order = NULL;
    const uint32_t rpo_n = mir_rpo(&a, f, &order);
    const MirPreds preds = mir_preds(&a, f);
    const MirBlock *idom = mir_dominators(&a, f, order, rpo_n, &preds);
    const MirDomTree dom = mir_dom_tree(&a, f, order, rpo_n, idom);
    const MirInst **def_inst = NULL;
    MirBlock *def_blk = NULL;
    opt_defs(&a, f, &def_inst, &def_blk);
    bool did = false;
    for (uint32_t ri = 0; ri < rpo_n; ri++) {
      const MirBlock hdr = order[ri];
      bool skip = false;
      for (uint32_t k = 0; k < ndone; k++) {
        if (done[k] == hdr) { skip = true; break; }
      }
      if (skip) continue;
      MirBlock fast_hdr = MIR_NONE;
      if (try_version_loop(m, f, &a, &preds, &dom, order, rpo_n, def_inst, def_blk, hdr, &fast_hdr)) {
        if (ndone + 2 <= 16) { done[ndone++] = hdr; done[ndone++] = fast_hdr; }
        did = true;
        break;
      }
    }
    ms_arena_free(&a);
    if (!did) break;
    changed = true;
  }
  return changed;
}
