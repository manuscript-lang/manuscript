/* compiler/hir/hir_own.c: single CFG backward liveness, forward move-state, and direct drop elaboration on HIR. */
#include "compiler/hir/hir.h"
#include "base/alloc.h"

/* ---- place overlap geometry ---- */

bool hir_place_overlaps(const HirFunc *fn, HirPlaceId aid, HirPlaceId bid) {
  if (aid == HIR_NO_PLACE || bid == HIR_NO_PLACE) return false;
  const HirPlace a = fn->places.ptr[aid], b = fn->places.ptr[bid];
  if (a.root != b.root) return false;
  const uint32_t n = a.proj_len < b.proj_len ? a.proj_len : b.proj_len;
  for (uint32_t i = 0; i < n; i++) {
    const HirProj pa = fn->projs.ptr[a.proj_at + i], pb = fn->projs.ptr[b.proj_at + i];
    if (pa.kind == HP_INDEX || pb.kind == HP_INDEX) continue;
    if (pa.kind != pb.kind || pa.idx != pb.idx) return false;
  }
  return true;
}

static bool ty_needs_drop(const MsCheckProgram *prog, MsTy ty) {
  if (prog == NULL || ty == MS_TY_NONE) return false;
  const MsTyTable *t = &prog->types;
  const MsTyKind k = ms_ty_kind(t, ty);
  if (k == MS_TY_PRIMITIVE) {
    const MsBuiltin b = ms_ty_builtin(t, ty);
    return b == MS_BUILTIN_String || b == MS_BUILTIN_Bytes;
  }
  if (k == MS_TY_INVALID || k == MS_TY_NATIVE) return false;
  if (ms_ty_is(t, ty, MS_BUILTIN_Ref) || ms_ty_is(t, ty, MS_BUILTIN_Ptr) || ms_ty_is(t, ty, MS_BUILTIN_ConstPtr)) return false;
  return true;
}

/* ---- CFG successors & reverse post-order ---- */

static uint32_t term_succ_count(const HirTerm *t) {
  switch ((HirTermKind)t->kind) {
  case HT_GOTO: return t->target != HIR_NO_BLOCK ? 1u : 0u;
  case HT_BRANCH: return (t->target != HIR_NO_BLOCK ? 1u : 0u) + (t->alt != HIR_NO_BLOCK && t->alt != t->target ? 1u : 0u);
  case HT_SWITCH: return t->narms + (t->target != HIR_NO_BLOCK ? 1u : 0u);
  case HT_CALL: return (t->target != HIR_NO_BLOCK ? 1u : 0u) + (t->alt != HIR_NO_BLOCK ? 1u : 0u);
  case HT_UNSET:
  case HT_RETURN:
  case HT_FAULT:
  case HT_UNREACHABLE: return 0u;
  }
  return 0u;
}

static HirBlock term_succ_at(const HirTerm *t, uint32_t i) {
  switch ((HirTermKind)t->kind) {
  case HT_GOTO: return t->target;
  case HT_BRANCH: return i == 0 && t->target != HIR_NO_BLOCK ? t->target : t->alt;
  case HT_SWITCH: return i < t->narms ? t->arms[i].target : t->target;
  case HT_CALL: return i == 0 && t->target != HIR_NO_BLOCK ? t->target : t->alt;
  case HT_UNSET:
  case HT_RETURN:
  case HT_FAULT:
  case HT_UNREACHABLE: return HIR_NO_BLOCK;
  }
  return HIR_NO_BLOCK;
}

static uint32_t compute_rpo(const HirFunc *fn, HirBlock *rpo) {
  const uint32_t nb = (uint32_t)fn->blocks.len;
  uint8_t *seen = ms_alloc_zeroed(nb);
  HirBlock *stack_bb = ms_alloc(nb * sizeof *stack_bb);
  uint32_t *stack_it = ms_alloc_zeroed(nb * sizeof *stack_it);
  uint32_t sp = 0, out_len = 0;
  seen[0] = 1;
  stack_bb[sp++] = 0;
  while (sp > 0) {
    const HirBlock bb = stack_bb[sp - 1];
    const HirTerm *term = &fn->blocks.ptr[bb].term;
    const uint32_t ns = term_succ_count(term);
    if (stack_it[sp - 1] < ns) {
      const HirBlock next = term_succ_at(term, stack_it[sp - 1]++);
      if (next < nb && !seen[next]) {
        seen[next] = 1;
        stack_bb[sp] = next;
        stack_it[sp] = 0;
        sp++;
      }
    } else {
      rpo[out_len++] = bb;
      sp--;
    }
  }
  for (uint32_t i = 0; i < out_len / 2; i++) {
    const HirBlock tmp = rpo[i];
    rpo[i] = rpo[out_len - 1 - i];
    rpo[out_len - 1 - i] = tmp;
  }
  ms_free(stack_it);
  ms_free(stack_bb);
  ms_free(seen);
  return out_len;
}

/* ---- bitset helpers for liveness ---- */

static inline void bs_set(uint64_t *bs, uint32_t i) { bs[i >> 6] |= UINT64_C(1) << (i & 63); }
static inline void bs_clr(uint64_t *bs, uint32_t i) { bs[i >> 6] &= ~(UINT64_C(1) << (i & 63)); }
static inline bool bs_get(const uint64_t *bs, uint32_t i) { return ((bs[i >> 6] >> (i & 63)) & 1u) != 0; }

static void use_op(const HirFunc *fn, HirOperand op, uint64_t *live) {
  if (op.place == HIR_NO_PLACE) return;
  const HirPlace p = fn->places.ptr[op.place];
  bs_set(live, p.root);
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = fn->projs.ptr[p.proj_at + k];
    if (pr.kind == HP_INDEX) bs_set(live, pr.idx);
  }
}

static void mark_op_if_dead(const MsCheckProgram *prog, const HirFunc *fn, HirOperand *op, const uint64_t *live, HirOwnStats *stats) {
  if (op->place == HIR_NO_PLACE) return;
  const HirPlace p = fn->places.ptr[op->place];
  if (!ty_needs_drop(prog, p.ty)) {
    op->mode = HIR_COPY;
    return;
  }
  if (p.proj_len == 0 && !bs_get(live, p.root)) {
    op->mode = HIR_MOVE;
    if (stats != NULL) stats->moves_marked++;
  }
}

static void rvalue_step_backward(const MsCheckProgram *prog, const HirFunc *fn, HirRvalue *rv, uint64_t *live,
                                 bool stamp, HirOwnStats *stats) {
  if (stamp) {
    if (rv->kind == HRV_USE) mark_op_if_dead(prog, fn, &rv->a, live, stats);
    for (uint32_t i = 0; i < rv->nargs; i++) mark_op_if_dead(prog, fn, &rv->args[i], live, stats);
  }
  use_op(fn, rv->a, live);
  use_op(fn, rv->b, live);
  for (uint32_t i = 0; i < rv->nargs; i++) use_op(fn, rv->args[i], live);
}

static void block_liveness_backward(const MsCheckProgram *prog, HirFunc *fn, HirBlock bi, uint64_t *live,
                                    bool stamp, HirOwnStats *stats) {
  HirBlockData *bb = &fn->blocks.ptr[bi];
  HirTerm *t = &bb->term;
  if (stamp && t->kind == HT_RETURN) mark_op_if_dead(prog, fn, &t->value, live, stats);
  if (t->kind == HT_BRANCH || t->kind == HT_SWITCH || t->kind == HT_RETURN || t->kind == HT_CALL) use_op(fn, t->value, live);
  if (t->kind == HT_CALL) {
    if (t->dst != HIR_NO_PLACE && fn->places.ptr[t->dst].proj_len == 0) bs_clr(live, fn->places.ptr[t->dst].root);
    for (uint32_t i = 0; i < t->nargs; i++) {
      if (stamp) mark_op_if_dead(prog, fn, &t->args[i], live, stats);
      use_op(fn, t->args[i], live);
    }
  }
  for (size_t si = bb->stmts.len; si > 0; si--) {
    HirStmt *st = &bb->stmts.ptr[si - 1];
    if (st->kind == HS_ASSIGN) {
      if (st->dst != HIR_NO_PLACE && fn->places.ptr[st->dst].proj_len == 0) bs_clr(live, fn->places.ptr[st->dst].root);
      rvalue_step_backward(prog, fn, &st->rvalue, live, stamp, stats);
    } else if (st->kind == HS_STORAGE_LIVE || st->kind == HS_STORAGE_DEAD) {
      bs_clr(live, st->local);
    } else if (st->kind == HS_DROP || st->kind == HS_CLOSE) {
      if (st->dst != HIR_NO_PLACE) bs_set(live, fn->places.ptr[st->dst].root);
    }
  }
}

/* ---- forward 2-bit move-state lattice & direct drop elaboration ---- */

enum { HSTATE_UNINIT = 0, HSTATE_LIVE = 1, HSTATE_MOVED = 2, HSTATE_MAYBE = 3 };

static uint8_t state_join(uint8_t a, uint8_t b) {
  if (a == b) return a;
  return HSTATE_MAYBE;
}

static HirPlaceId own_place_for_local(HirFunc *fn, HirLocal loc) {
  for (size_t i = 0; i < fn->places.len; i++) {
    if (fn->places.ptr[i].root == loc && fn->places.ptr[i].proj_len == 0) return (HirPlaceId)i;
  }
  const HirPlaceId id = (HirPlaceId)fn->places.len;
  hir_place_list_push(&fn->places, (HirPlace){.root = loc, .proj_at = 0, .proj_len = 0, .ty = fn->locals.ptr[loc].ty});
  return id;
}

static HirLocal ensure_drop_flag(HirFunc *fn, HirLocal *flags, HirLocal loc, HirOwnStats *stats) {
  if (flags[loc] == HIR_NO_LOCAL) {
    const HirLocal fid = (HirLocal)fn->locals.len;
    hir_local_list_push(&fn->locals, (HirLocalInfo){
        .name = 0, .ty = MS_TY_NONE, .pos = fn->locals.ptr[loc].pos, .ast = fn->locals.ptr[loc].ast,
        .check_local = UINT32_MAX, .flags = HIR_LF_FLAG});
    flags[loc] = fid;
    if (stats != NULL) stats->flags_allocated++;
  }
  return flags[loc];
}

static void consume_op(const MsCheckProgram *prog, const HirFunc *fn, HirOperand op, uint8_t *st, uint32_t nloc,
                       HirStmtList *out, HirLocal *flags, bool emit, HirFunc *mut_fn, HirOwnStats *stats) {
  if (op.place == HIR_NO_PLACE || op.mode != HIR_MOVE) return;
  const HirPlace p = fn->places.ptr[op.place];
  if (p.root >= nloc || p.proj_len != 0 || !ty_needs_drop(prog, p.ty)) return;
  if (emit && (st[p.root] == HSTATE_MOVED || st[p.root] == HSTATE_MAYBE)) {
    if (stats != NULL) stats->move_errors++;
  }
  st[p.root] = HSTATE_MOVED;
  if (emit && flags[p.root] != HIR_NO_LOCAL) {
    hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = false, .ast = op.ast, .local = flags[p.root]});
  }
  (void)mut_fn;
}

static void transfer_block(const MsCheckProgram *prog, HirFunc *fn, HirBlock bi, uint8_t *st, uint32_t nloc,
                           HirLocal *flags, bool emit, HirOwnStats *stats) {
  HirBlockData *bb = &fn->blocks.ptr[bi];
  HirStmtList out = {0};
  for (size_t si = 0; si < bb->stmts.len; si++) {
    const HirStmt s = bb->stmts.ptr[si];
    if (s.kind == HS_STORAGE_LIVE && s.local < nloc) {
      st[s.local] = HSTATE_UNINIT;
      if (emit) hir_stmt_list_push(&out, s);
      continue;
    }
    if (s.kind == HS_ASSIGN) {
      consume_op(prog, fn, s.rvalue.a, st, nloc, &out, flags, emit, fn, stats);
      consume_op(prog, fn, s.rvalue.b, st, nloc, &out, flags, emit, fn, stats);
      for (uint32_t i = 0; i < s.rvalue.nargs; i++) {
        consume_op(prog, fn, s.rvalue.args[i], st, nloc, &out, flags, emit, fn, stats);
      }
      const HirPlace dst = fn->places.ptr[s.dst];
      if (dst.root < nloc && dst.proj_len == 0) {
        if (emit && ty_needs_drop(prog, dst.ty)) {
          if (st[dst.root] == HSTATE_LIVE) {
            hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos, .dst = s.dst, .local = HIR_NO_LOCAL});
            if (stats != NULL) stats->drops_inserted++;
          } else if (st[dst.root] == HSTATE_MAYBE) {
            const HirLocal fid = ensure_drop_flag(fn, flags, dst.root, stats);
            hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos, .dst = s.dst, .local = fid});
            if (stats != NULL) stats->drops_inserted++;
          }
        }
        st[dst.root] = HSTATE_LIVE;
        if (emit) {
          hir_stmt_list_push(&out, s);
          if (flags[dst.root] != HIR_NO_LOCAL) {
            hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = true, .ast = s.ast, .pos = s.pos, .local = flags[dst.root]});
          }
        }
        continue;
      }
      if (emit) hir_stmt_list_push(&out, s);
      continue;
    }
    if (s.kind == HS_STORAGE_DEAD && s.local < nloc) {
      if (emit && ty_needs_drop(prog, fn->locals.ptr[s.local].ty)) {
        if (st[s.local] == HSTATE_LIVE) {
          hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos,
                                             .dst = own_place_for_local(fn, s.local), .local = HIR_NO_LOCAL});
          if (stats != NULL) stats->drops_inserted++;
        } else if (st[s.local] == HSTATE_MAYBE) {
          const HirLocal fid = ensure_drop_flag(fn, flags, s.local, stats);
          hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos,
                                             .dst = own_place_for_local(fn, s.local), .local = fid});
          if (stats != NULL) stats->drops_inserted++;
        }
      }
      st[s.local] = HSTATE_UNINIT;
      if (emit) hir_stmt_list_push(&out, s);
      continue;
    }
    if (emit) hir_stmt_list_push(&out, s);
  }
  const HirTerm *t = &bb->term;
  if (t->kind == HT_RETURN) {
    consume_op(prog, fn, t->value, st, nloc, &out, flags, emit, fn, stats);
  } else if (t->kind == HT_CALL) {
    for (uint32_t i = 0; i < t->nargs; i++) consume_op(prog, fn, t->args[i], st, nloc, &out, flags, emit, fn, stats);
    if (t->dst != HIR_NO_PLACE && fn->places.ptr[t->dst].proj_len == 0 && fn->places.ptr[t->dst].root < nloc) {
      st[fn->places.ptr[t->dst].root] = HSTATE_LIVE;
    }
  }
  if (emit) {
    hir_stmt_list_free(&bb->stmts);
    bb->stmts = out;
  }
}

bool ms_hir_own_func(const MsCheckProgram *prog, HirFunc *fn, HirOwnStats *stats) {
  if (fn == NULL || fn->blocks.len == 0) return true;
  const uint32_t nb = (uint32_t)fn->blocks.len;
  const uint32_t nloc = (uint32_t)fn->locals.len;
  const uint32_t nwords = (nloc + 63u) / 64u + 1u;

  HirBlock *rpo = ms_alloc(nb * sizeof *rpo);
  const uint32_t nrpo = compute_rpo(fn, rpo);

  /* Pass 1: Backward liveness fixpoint. */
  uint64_t *live_in = ms_alloc_zeroed((size_t)nb * nwords * sizeof *live_in);
  uint64_t *live_out = ms_alloc_zeroed((size_t)nb * nwords * sizeof *live_out);
  uint64_t *scratch = ms_alloc_zeroed((size_t)nwords * sizeof *scratch);
  bool changed = true;
  while (changed) {
    changed = false;
    for (uint32_t ri = nrpo; ri > 0; ri--) {
      const HirBlock bi = rpo[ri - 1];
      uint64_t *lo = live_out + (size_t)bi * nwords;
      uint64_t *li = live_in + (size_t)bi * nwords;
      for (uint32_t w = 0; w < nwords; w++) lo[w] = 0;
      const HirTerm *term = &fn->blocks.ptr[bi].term;
      const uint32_t ns = term_succ_count(term);
      for (uint32_t s = 0; s < ns; s++) {
        const HirBlock sb = term_succ_at(term, s);
        const uint64_t *s_in = live_in + (size_t)sb * nwords;
        for (uint32_t w = 0; w < nwords; w++) lo[w] |= s_in[w];
      }
      for (uint32_t w = 0; w < nwords; w++) scratch[w] = lo[w];
      block_liveness_backward(prog, fn, bi, scratch, false, NULL);
      for (uint32_t w = 0; w < nwords; w++) {
        if (scratch[w] != li[w]) { li[w] = scratch[w]; changed = true; }
      }
    }
  }
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirBlock bi = rpo[ri];
    for (uint32_t w = 0; w < nwords; w++) scratch[w] = live_out[(size_t)bi * nwords + w];
    block_liveness_backward(prog, fn, bi, scratch, true, stats);
  }
  ms_free(scratch);
  ms_free(live_out);
  ms_free(live_in);

  /* Pass 2: Forward 2-bit move-state fixpoint. */
  uint8_t *in_st = ms_alloc_zeroed((size_t)nb * (nloc + 1));
  uint8_t *has_in = ms_alloc_zeroed(nb);
  uint8_t *cur_st = ms_alloc_zeroed(nloc + 1);
  HirLocal *flags = ms_alloc((nloc + 1) * sizeof *flags);
  for (uint32_t i = 0; i <= nloc; i++) flags[i] = HIR_NO_LOCAL;

  has_in[0] = 1;
  for (uint32_t p = 0; p < fn->nparams && p < nloc; p++) in_st[p] = HSTATE_LIVE;

  changed = true;
  while (changed) {
    changed = false;
    for (uint32_t ri = 0; ri < nrpo; ri++) {
      const HirBlock bi = rpo[ri];
      if (!has_in[bi]) continue;
      for (uint32_t l = 0; l < nloc; l++) cur_st[l] = in_st[(size_t)bi * nloc + l];
      transfer_block(prog, fn, bi, cur_st, nloc, flags, false, NULL);
      const HirTerm *term = &fn->blocks.ptr[bi].term;
      const uint32_t ns = term_succ_count(term);
      for (uint32_t s = 0; s < ns; s++) {
        const HirBlock sb = term_succ_at(term, s);
        uint8_t *dst_in = in_st + (size_t)sb * nloc;
        if (!has_in[sb]) {
          has_in[sb] = 1;
          for (uint32_t l = 0; l < nloc; l++) dst_in[l] = cur_st[l];
          changed = true;
        } else {
          for (uint32_t l = 0; l < nloc; l++) {
            const uint8_t joined = state_join(dst_in[l], cur_st[l]);
            if (joined != dst_in[l]) { dst_in[l] = joined; changed = true; }
          }
        }
      }
    }
  }

  /* Pass 3: Pre-allocate drop flags for any MAYBE local, then emit exact-site drops & flag updates. */
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirBlock bi = rpo[ri];
    if (!has_in[bi]) continue;
    for (uint32_t l = 0; l < nloc; l++) {
      if (in_st[(size_t)bi * nloc + l] == HSTATE_MAYBE && ty_needs_drop(prog, fn->locals.ptr[l].ty)) {
        (void)ensure_drop_flag(fn, flags, l, stats);
      }
    }
  }
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirBlock bi = rpo[ri];
    if (!has_in[bi]) continue;
    for (uint32_t l = 0; l < nloc; l++) cur_st[l] = in_st[(size_t)bi * nloc + l];
    transfer_block(prog, fn, bi, cur_st, nloc, flags, true, stats);
  }
  /* Initialize any allocated drop flags to false at entry block start. */
  HirStmtList init_flags = {0};
  for (uint32_t l = 0; l < nloc; l++) {
    if (flags[l] != HIR_NO_LOCAL) {
      const bool param_live = l < fn->nparams;
      hir_stmt_list_push(&init_flags, (HirStmt){.kind = HS_SET_FLAG, .flag_val = param_live, .local = flags[l]});
    }
  }
  if (init_flags.len > 0) {
    HirBlockData *entry = &fn->blocks.ptr[0];
    for (size_t i = 0; i < entry->stmts.len; i++) hir_stmt_list_push(&init_flags, entry->stmts.ptr[i]);
    hir_stmt_list_free(&entry->stmts);
    entry->stmts = init_flags;
  }

  if (stats != NULL) stats->funcs++;
  ms_free(flags);
  ms_free(cur_st);
  ms_free(has_in);
  ms_free(in_st);
  ms_free(rpo);
  return true;
}

bool ms_hir_own_program(const MsCheckProgram *prog, HirProgram *hir, HirOwnStats *stats) {
  if (hir == NULL) return true;
  for (size_t i = 0; i < hir->funcs.len; i++) {
    if (!ms_hir_own_func(prog, &hir->funcs.ptr[i], stats)) return false;
  }
  return true;
}
