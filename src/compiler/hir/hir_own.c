/* compiler/hir/hir_own.c: single CFG backward liveness, field-sensitive move/borrow dataflow, and direct drop elaboration. */
#include "compiler/hir/hir_internal.h"
#include "base/alloc.h"

#define FOR_LOCAL_PLACES(pix, loc, var) \
  for (uint32_t var = (loc) < (pix)->nlocals ? (pix)->first[(loc)] : HIR_NO_PLACE; var != HIR_NO_PLACE; var = (pix)->next[var])

/* ---- bitset & stamp helpers for compact place-level liveness ---- */

static inline void bs_set(uint64_t *bs, uint32_t i) { bs[i >> 6] |= UINT64_C(1) << (i & 63); }
static inline void bs_clr(uint64_t *bs, uint32_t i) { bs[i >> 6] &= ~(UINT64_C(1) << (i & 63)); }
static inline bool bs_get(const uint64_t *bs, uint32_t i) { return ((bs[i >> 6] >> (i & 63)) & 1u) != 0; }

typedef struct LiveWork {
  uint32_t *live_st, *kill_st, *read_st, *touch_st;
  uint32_t *touched_up, ntouched_up;
  const uint32_t *pslot;
  uint32_t cur_st, cur_rd;
} LiveWork;

static inline bool lw_live(const LiveWork *lw, uint32_t p) { return lw->live_st[p] == lw->cur_st; }
static inline bool lw_killed(const LiveWork *lw, uint32_t p) { return lw->kill_st[p] == lw->cur_st; }
static inline void lw_set_live(LiveWork *lw, uint32_t p) {
  lw->live_st[p] = lw->cur_st;
  if ((lw->pslot == NULL || lw->pslot[p] != UINT32_MAX) && lw->touch_st[p] != lw->cur_st) {
    lw->touch_st[p] = lw->cur_st;
    lw->touched_up[lw->ntouched_up++] = p;
  }
}
static inline void lw_clr_live(LiveWork *lw, uint32_t p) { lw->live_st[p] = 0; }
static inline void lw_set_kill(LiveWork *lw, uint32_t p) { lw->kill_st[p] = lw->cur_st; }
static inline void lw_clr_kill(LiveWork *lw, uint32_t p) { lw->kill_st[p] = 0; }

static bool any_overlapping_live(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId pid, const LiveWork *lw) {
  const HirLocal root = fn->places.ptr[pid].root;
  FOR_LOCAL_PLACES(pix, root, i) {
    if (lw_live(lw, i) && hir_place_overlaps(fn, pid, i)) return true;
  }
  return false;
}

static void use_op(const HirFunc *fn, const HirPlaceIndex *pix, HirOperand op, LiveWork *lw, uint32_t nplaces) {
  if (op.place == HIR_NO_PLACE || op.place >= nplaces) return;
  lw_set_live(lw, op.place);
  const HirPlace p = fn->places.ptr[op.place];
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = fn->projs.ptr[p.proj_at + k];
    if (pr.kind == HP_INDEX && pr.idx < pix->nlocals && pix->root[pr.idx] != HIR_NO_PLACE) {
      lw_set_live(lw, pix->root[pr.idx]);
    }
  }
}

static void emit_flag(HirStmtList *out, HirLocal fid, bool val, MsPos pos, MsNode ast) {
  if (fid != HIR_NO_LOCAL) hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .ast = ast, .pos = pos, .local = fid, .flag_val = val});
}
static void emit_drop(HirStmtList *out, HirPlaceId dst, HirLocal fid, MsPos pos, MsNode ast) {
  hir_stmt_list_push(out, (HirStmt){.kind = HS_DROP, .ast = ast, .pos = pos, .dst = dst, .local = fid});
}

static void set_place_tree_live(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId dst, LiveWork *lw,
                                uint32_t nplaces, bool kill_too) {
  if (dst == HIR_NO_PLACE || dst >= nplaces) return;
  lw_clr_live(lw, dst);
  if (kill_too) lw_set_kill(lw, dst);
  FOR_LOCAL_PLACES(pix, fn->places.ptr[dst].root, i) {
    if (hir_place_is_strict_ancestor(fn, dst, i)) {
      lw_clr_live(lw, i);
      if (kill_too) lw_set_kill(lw, i);
    }
  }
}

static void set_overlap_stamp(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId pid, uint32_t *stamps,
                              uint32_t stamp, uint32_t nplaces) {
  if (pid == HIR_NO_PLACE || pid >= nplaces) return;
  FOR_LOCAL_PLACES(pix, fn->places.ptr[pid].root, i) {
    if (hir_place_overlaps(fn, pid, i)) stamps[i] = stamp;
  }
}

static void stamp_place_indices(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId pid, uint32_t *stamps,
                                uint32_t stamp, uint32_t nplaces) {
  if (pid == HIR_NO_PLACE || pid >= nplaces) return;
  const HirPlace p = fn->places.ptr[pid];
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = fn->projs.ptr[p.proj_at + k];
    if (pr.kind == HP_INDEX && pr.idx < pix->nlocals)
      set_overlap_stamp(fn, pix, pix->root[pr.idx], stamps, stamp, nplaces);
  }
}

static void stamp_place_and_indices(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId pid, uint32_t *stamps,
                                    uint32_t stamp, uint32_t nplaces) {
  set_overlap_stamp(fn, pix, pid, stamps, stamp, nplaces);
  stamp_place_indices(fn, pix, pid, stamps, stamp, nplaces);
}

static void use_place_indices(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId pid, LiveWork *lw,
                              uint32_t nplaces) {
  if (pid == HIR_NO_PLACE || pid >= nplaces) return;
  const HirPlace p = fn->places.ptr[pid];
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = fn->projs.ptr[p.proj_at + k];
    if (pr.kind == HP_INDEX && pr.idx < pix->nlocals && pix->root[pr.idx] != HIR_NO_PLACE) {
      lw_set_live(lw, pix->root[pr.idx]);
      set_overlap_stamp(fn, pix, pix->root[pr.idx], lw->kill_st, 0, nplaces);
    }
  }
}

static bool has_partial_child(const HirFunc *fn, const HirPlaceIndex *pix, HirLocal root, HirPlaceId pid,
                              const uint8_t *st) {
  FOR_LOCAL_PLACES(pix, root, i) {
    if (hir_place_is_strict_ancestor(fn, pid, i) && (st[i] == HSTATE_MOVED || st[i] == HSTATE_MAYBE)) return true;
  }
  return false;
}

static bool place_can_implicit_move(const MsCheckProgram *prog, const HirFunc *fn, const HirPlaceIndex *pix,
                                    HirPlaceId pid) {
  return hir_place_can_implicit_move(prog, fn, pix->first, pix->next, pix->nlocals, pid);
}

static void mark_op_if_dead(const MsCheckProgram *prog, const HirFunc *fn, const HirPlaceIndex *pix, HirOperand *op,
                            const LiveWork *lw, uint32_t nplaces, HirOwnStats *stats) {
  if (op->place == HIR_NO_PLACE || op->place >= nplaces) return;
  if (op->mode == HIR_MOVE) {
    if (stats != NULL) stats->moves_marked++;
    return;
  }
  if (!pix->needs_clone[op->place]) {
    op->mode = HIR_COPY;
    return;
  }
  if (op->mode == HIR_BORROW) return;
  if (!place_can_implicit_move(prog, fn, pix, op->place)) return;
  if (!any_overlapping_live(fn, pix, op->place, lw) || lw_killed(lw, op->place)) {
    op->mode = HIR_MOVE;
    if (stats != NULL) stats->moves_marked++;
  }
}

static void use_and_clear(const HirFunc *fn, const HirPlaceIndex *pix, HirOperand op, LiveWork *lw, uint32_t nplaces) {
  use_op(fn, pix, op, lw, nplaces);
  stamp_place_and_indices(fn, pix, op.place, lw->kill_st, 0, nplaces);
}

static void rvalue_step_backward(const MsCheckProgram *prog, HirProgram *hir, const HirFunc *fn,
                                 const HirPlaceIndex *pix, HirRvalue *rv, LiveWork *lw, uint32_t nplaces, bool stamp,
                                 HirOwnStats *stats) {
  if (rv->kind == HRV_ADDR_OF) {
    use_and_clear(fn, pix, rv->a, lw, nplaces);
    return;
  }
  if (rv->kind == HRV_MAKE_CLOSURE && hir != NULL && rv->ref_id < hir->funcs.len) {
    HirFunc *child = &hir->funcs.ptr[rv->ref_id];
    const bool escapes = ms_facts_use(&prog->modules.ptr[fn->module].facts, child->node) == MS_USE_MOVE;
    for (size_t k = 0; k < child->captures.len; k++) {
      HirCapture *cap = &child->captures.ptr[k];
      const HirPlaceId rp = cap->outer_local < pix->nlocals ? pix->root[cap->outer_local] : HIR_NO_PLACE;
      if (rp == HIR_NO_PLACE) continue;
      if (stamp && escapes && place_can_implicit_move(prog, fn, pix, rp) && !any_overlapping_live(fn, pix, rp, lw)) {
        cap->moves = true;
      }
      lw_set_live(lw, rp);
      set_overlap_stamp(fn, pix, rp, lw->kill_st, 0, nplaces);
    }
    return;
  }
  if (stamp) {
    if (rv->kind == HRV_USE) mark_op_if_dead(prog, fn, pix, &rv->a, lw, nplaces, stats);
    if (rv->kind == HRV_REF && rv->a.place < nplaces && rv->ref_id != 0 &&
        ms_facts_use(&prog->modules.ptr[fn->module].facts, rv->ref_id) == MS_USE_MOVE) {
      const MsRef *rr = ms_facts_ref(&prog->modules.ptr[fn->module].facts, rv->ref_id);
      if (rr != NULL && rr->kind != MS_REF_NONE) {
        if (rv->a.mode == HIR_BORROW) rv->a.mode = HIR_COPY;
        mark_op_if_dead(prog, fn, pix, &rv->a, lw, nplaces, stats);
      }
    }
    if (rv->kind != HRV_MAKE_TEXT) {
      for (uint32_t i = 0; i < rv->nargs; i++) mark_op_if_dead(prog, fn, pix, &rv->args[i], lw, nplaces, stats);
    }
  }
  use_and_clear(fn, pix, rv->a, lw, nplaces);
  use_and_clear(fn, pix, rv->b, lw, nplaces);
  for (uint32_t i = 0; i < rv->nargs; i++) use_and_clear(fn, pix, rv->args[i], lw, nplaces);
}

static void seed_killed_from_succ(const HirProgram *hir, const HirFunc *fn, const HirPlaceIndex *pix, HirBlock start,
                                  LiveWork *lw, uint32_t nplaces) {
  if (start == HIR_NO_BLOCK || start >= fn->blocks.len) return;
  const uint32_t rd = ++lw->cur_rd;
  HirBlock cur = start;
  for (uint32_t steps = 0; steps < 8 && cur != HIR_NO_BLOCK && cur < fn->blocks.len; steps++) {
    const HirBlockData *bb = &fn->blocks.ptr[cur];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN) {
        if (s.rvalue.kind == HRV_MAKE_CLOSURE && hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
          const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
          for (size_t k = 0; k < child->captures.len; k++) {
            const HirLocal ol = child->captures.ptr[k].outer_local;
            if (ol < pix->nlocals) set_overlap_stamp(fn, pix, pix->root[ol], lw->read_st, rd, nplaces);
          }
        } else {
          stamp_place_and_indices(fn, pix, s.rvalue.a.place, lw->read_st, rd, nplaces);
          stamp_place_and_indices(fn, pix, s.rvalue.b.place, lw->read_st, rd, nplaces);
          for (uint32_t k = 0; k < s.rvalue.nargs; k++)
            stamp_place_and_indices(fn, pix, s.rvalue.args[k].place, lw->read_st, rd, nplaces);
        }
        stamp_place_indices(fn, pix, s.dst, lw->read_st, rd, nplaces);
        if (s.dst != HIR_NO_PLACE && s.dst < nplaces && lw->read_st[s.dst] != rd) {
          lw_set_kill(lw, s.dst);
          FOR_LOCAL_PLACES(pix, fn->places.ptr[s.dst].root, i) {
            if (hir_place_is_strict_ancestor(fn, s.dst, i)) lw_set_kill(lw, i);
          }
        }
      } else if (s.kind == HS_DROP) {
        stamp_place_and_indices(fn, pix, s.dst, lw->read_st, rd, nplaces);
      }
    }
    const HirTerm t = bb->term;
    if (t.kind == HT_GOTO) { cur = t.target; continue; }
    if (t.kind == HT_CALL) {
      stamp_place_and_indices(fn, pix, t.value.place, lw->read_st, rd, nplaces);
      for (uint32_t k = 0; k < t.nargs; k++) stamp_place_and_indices(fn, pix, t.args[k].place, lw->read_st, rd, nplaces);
      stamp_place_indices(fn, pix, t.dst, lw->read_st, rd, nplaces);
      if (t.dst != HIR_NO_PLACE && t.dst < nplaces && lw->read_st[t.dst] != rd) {
        lw_set_kill(lw, t.dst);
        FOR_LOCAL_PLACES(pix, fn->places.ptr[t.dst].root, i) {
          if (hir_place_is_strict_ancestor(fn, t.dst, i)) lw_set_kill(lw, i);
        }
      }
      cur = t.target;
      continue;
    }
    break;
  }
}

static void block_liveness_backward(const MsCheckProgram *prog, HirProgram *hir, HirFunc *fn, const HirPlaceIndex *pix,
                                    HirBlock bi, LiveWork *lw, uint32_t nplaces, bool stamp, HirOwnStats *stats) {
  HirBlockData *bb = &fn->blocks.ptr[bi];
  HirTerm *t = &bb->term;
  if (t->kind == HT_CALL || t->kind == HT_GOTO) seed_killed_from_succ(hir, fn, pix, t->target, lw, nplaces);
  if (stamp && t->kind == HT_RETURN) mark_op_if_dead(prog, fn, pix, &t->value, lw, nplaces, stats);
  if (t->kind == HT_BRANCH || t->kind == HT_SWITCH || t->kind == HT_RETURN || t->kind == HT_CALL) {
    use_and_clear(fn, pix, t->value, lw, nplaces);
  }
  if (t->kind == HT_CALL) {
    set_place_tree_live(fn, pix, t->dst, lw, nplaces, true);
    use_place_indices(fn, pix, t->dst, lw, nplaces);
    const MsCall *call = ms_facts_call(&prog->modules.ptr[fn->module].facts, t->ast);
    const MsMethodEntry *me = (call != NULL && call->callee.kind == MS_REF_METHOD)
                                  ? ms_check_method_at(prog, call->callee.decl.module, call->callee.decl.node) : NULL;
    const bool is_ref_res = me != NULL && ms_ty_result_ref(&prog->types, me->ty);
    const bool dst_by_ref = t->dst < nplaces && (fn->locals.ptr[fn->places.ptr[t->dst].root].flags & HIR_LF_BY_REF) != 0;
    const bool res_take_ok = is_ref_res && t->nargs >= 1 && t->args[0].place < nplaces &&
                             ms_ty_is(&prog->types, fn->places.ptr[t->args[0].place].ty, MS_BUILTIN_Result) &&
                             (!stamp || !hir_result_has_live_borrow(prog, hir, fn, pix, t, lw->live_st, lw->cur_st, nplaces));
    for (uint32_t i = 0; i < t->nargs; i++) {
      if (stamp && (!dst_by_ref || (i == 0 && res_take_ok))) {
        if (i == 0 && res_take_ok && t->args[0].mode == HIR_BORROW) t->args[0].mode = HIR_COPY;
        mark_op_if_dead(prog, fn, pix, &t->args[i], lw, nplaces, stats);
      }
      use_and_clear(fn, pix, t->args[i], lw, nplaces);
    }
    if (stamp && res_take_ok && t->args[0].mode == HIR_MOVE) hir_promote_dying_result_alias(fn, t, nplaces);
  }
  for (size_t si = bb->stmts.len; si > 0; si--) {
    HirStmt *st = &bb->stmts.ptr[si - 1];
    if (st->kind == HS_ASSIGN) {
      set_place_tree_live(fn, pix, st->dst, lw, nplaces, true);
      use_place_indices(fn, pix, st->dst, lw, nplaces);
      rvalue_step_backward(prog, hir, fn, pix, &st->rvalue, lw, nplaces, stamp, stats);
    } else if (st->kind == HS_STORAGE_LIVE || st->kind == HS_STORAGE_DEAD) {
      FOR_LOCAL_PLACES(pix, st->local, i) { lw_clr_live(lw, i); lw_clr_kill(lw, i); }
    } else if (st->kind == HS_DROP) {
      if (st->dst != HIR_NO_PLACE && st->dst < nplaces) {
        lw_set_live(lw, st->dst);
        use_place_indices(fn, pix, st->dst, lw, nplaces);
        set_overlap_stamp(fn, pix, st->dst, lw->kill_st, 0, nplaces);
      }
    }
  }
}

/* ---- forward sparse 2-bit place move-state lattice, NLL borrows, & direct drop elaboration ---- */

typedef struct MoveState {
  uint8_t *st;
  const uint8_t *track;
  uint32_t *active, *active_pos1, n_active;
} MoveState;

typedef struct SparseSt {
  uint32_t *places, len, cap;
  uint8_t *vals;
} SparseSt;

static inline void ms_set(MoveState *ms, HirPlaceId p, uint8_t val) {
  if (!ms->track[p]) return;
  ms->st[p] = val;
  if (val != HSTATE_UNINIT) {
    if (ms->active_pos1[p] == 0) {
      ms->active[ms->n_active] = p;
      ms->active_pos1[p] = ++ms->n_active;
    }
  } else if (ms->active_pos1[p] != 0) {
    const uint32_t idx = ms->active_pos1[p] - 1, last = ms->active[--ms->n_active];
    ms->active[idx] = last;
    ms->active_pos1[last] = idx + 1;
    ms->active_pos1[p] = 0;
  }
}

static inline void ms_clear(MoveState *ms) {
  for (uint32_t i = 0; i < ms->n_active; i++) {
    ms->st[ms->active[i]] = HSTATE_UNINIT;
    ms->active_pos1[ms->active[i]] = 0;
  }
  ms->n_active = 0;
}

static inline void ms_load(MoveState *ms, const SparseSt *src) {
  ms_clear(ms);
  for (uint32_t i = 0; i < src->len; i++) ms_set(ms, src->places[i], src->vals[i]);
}

static void sparse_push(MsArena *arena, SparseSt *dst, uint32_t p, uint8_t val) {
  if (dst->len == dst->cap) {
    const uint32_t ncap = dst->cap == 0 ? 8u : dst->cap * 2u;
    uint32_t *np = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, ncap);
    uint8_t *nv = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint8_t, ncap);
    if (dst->len > 0) {
      __builtin_memcpy(np, dst->places, dst->len * sizeof *np);
      __builtin_memcpy(nv, dst->vals, dst->len * sizeof *nv);
    }
    dst->places = np;
    dst->vals = nv;
    dst->cap = ncap;
  }
  dst->places[dst->len] = p;
  dst->vals[dst->len] = val;
  dst->len++;
}

typedef struct ActiveBorrow {
  HirLocal holder;
  HirPlaceId target;
  HirBlock bb;
  uint32_t stmt_idx;
  bool is_var;
  MsPos pos;
  MsNode ast;
} ActiveBorrow;
MS_LIST_DEFINE(ActiveBorrowList, active_borrow_list, ActiveBorrow)

static uint8_t state_join(uint8_t a, uint8_t b) { return a == b ? a : HSTATE_MAYBE; }

static void record_diag(HirDiagList *diags, uint8_t kind, uint32_t module, MsPos pos, MsNode ast,
                        HirPlaceId place, MsPos cpos, MsNode cast) {
  if (diags == NULL) return;
  hir_diag_list_push(diags, (HirDiag){
      .kind = kind, .module = module, .pos = pos, .conflict_pos = cpos, .ast = ast, .conflict_ast = cast, .place = place});
}

static void collect_borrow_sites(const MsCheckProgram *prog, const HirFunc *fn, const HirPlaceIndex *pix,
                                 ActiveBorrowList *sites) {
  const uint32_t nplaces = (uint32_t)fn->places.len;
  for (HirBlock bi = 0; bi < (HirBlock)fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (uint32_t si = 0; si < (uint32_t)bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= nplaces) continue;
      if (s.rvalue.kind == HRV_ADDR_OF && s.rvalue.a.place < nplaces) {
        HirLocal holder = fn->places.ptr[s.dst].root;
        if (si + 1 < bb->stmts.len) {
          const HirStmt next = bb->stmts.ptr[si + 1];
          if (next.kind == HS_ASSIGN && next.rvalue.kind == HRV_USE && next.rvalue.a.place == s.dst &&
              next.dst < nplaces && fn->places.ptr[next.dst].proj_len == 0) {
            holder = fn->places.ptr[next.dst].root;
          }
        }
        active_borrow_list_push(sites, (ActiveBorrow){
            .holder = holder, .target = s.rvalue.a.place, .bb = bi, .stmt_idx = si,
            .is_var = s.rvalue.flag, .pos = s.pos, .ast = s.ast});
      } else if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < nplaces && s.rvalue.a.mode != HIR_MOVE &&
                 place_can_implicit_move(prog, fn, pix, s.rvalue.a.place) &&
                 fn->places.ptr[s.dst].proj_len == 0 && pix->needs_drop[s.rvalue.a.place] &&
                 (fn->locals.ptr[fn->places.ptr[s.dst].root].flags & (HIR_LF_TEMP | HIR_LF_VAR)) == 0) {
        active_borrow_list_push(sites, (ActiveBorrow){
            .holder = fn->places.ptr[s.dst].root, .target = s.rvalue.a.place, .bb = bi, .stmt_idx = si,
            .is_var = false, .pos = s.pos, .ast = s.ast});
      }
    }
  }
}

static bool op_uses_local(const HirFunc *fn, HirOperand op, HirLocal loc) {
  return hir_place_uses_local(fn, op.place, loc);
}

static bool local_live_from(const HirProgram *hir, const HirFunc *fn, const HirPlaceIndex *pix, HirBlock bi,
                            uint32_t from_si, HirLocal loc, const uint64_t *live_out_bi, const uint32_t *pslot,
                            uint32_t nplaces) {
  if (live_out_bi != NULL) {
    FOR_LOCAL_PLACES(pix, loc, p) {
      const uint32_t k = pslot[p];
      if (k != UINT32_MAX && bs_get(live_out_bi, k)) return true;
    }
  }
  const HirBlockData *bb = &fn->blocks.ptr[bi];
  for (uint32_t si = from_si; si < (uint32_t)bb->stmts.len; si++) {
    const HirStmt s = bb->stmts.ptr[si];
    if (s.kind == HS_ASSIGN) {
      if (s.rvalue.kind == HRV_MAKE_CLOSURE && hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
        for (size_t k = 0; k < child->captures.len; k++) {
          if (child->captures.ptr[k].outer_local == loc) return true;
        }
      } else {
        if (op_uses_local(fn, s.rvalue.a, loc) || op_uses_local(fn, s.rvalue.b, loc)) return true;
        for (uint32_t i = 0; i < s.rvalue.nargs; i++) {
          if (op_uses_local(fn, s.rvalue.args[i], loc)) return true;
        }
      }
      if (hir_place_index_uses_local(fn, s.dst, loc)) return true;
      if (s.dst < nplaces && fn->places.ptr[s.dst].root == loc && fn->places.ptr[s.dst].proj_len == 0) return false;
    } else if (s.kind == HS_STORAGE_DEAD && s.local == loc) {
      return false;
    }
  }
  const HirTerm *t = &bb->term;
  if ((t->kind == HT_BRANCH || t->kind == HT_SWITCH || t->kind == HT_RETURN || t->kind == HT_CALL) &&
      op_uses_local(fn, t->value, loc)) return true;
  if (t->kind == HT_CALL && hir_place_index_uses_local(fn, t->dst, loc)) return true;
  for (uint32_t i = 0; i < t->nargs; i++) {
    if (op_uses_local(fn, t->args[i], loc)) return true;
  }
  return false;
}
static void check_borrow_conflict(const HirProgram *hir, const HirFunc *fn, const HirPlaceIndex *pix,
                                  const ActiveBorrowList *sites, const uint64_t *cur_borrows, HirBlock bi, uint32_t si,
                                  const uint64_t *live_out_bi, const uint32_t *pslot, uint32_t nplaces, HirPlaceId pid,
                                  bool is_var_borrow, MsPos pos, MsNode ast, HirOwnStats *stats, HirDiagList *diags) {
  if (cur_borrows == NULL) return;
  for (uint32_t i = 0; i < (uint32_t)sites->len; i++) {
    if (!bs_get(cur_borrows, i)) continue;
    const ActiveBorrow b = sites->ptr[i];
    if (!hir_place_overlaps(fn, pid, b.target)) continue;
    if (!local_live_from(hir, fn, pix, bi, si, b.holder, live_out_bi, pslot, nplaces)) continue;
    if (stats != NULL) stats->borrow_errors++;
    record_diag(diags, is_var_borrow ? HDIAG_BORROW_CONFLICT : HDIAG_MUTATE_WHILE_BORROWED,
                fn->module, pos, ast, pid, b.pos, b.ast);
    return;
  }
}

static void check_place_live(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId pid, const MoveState *ms,
                             uint32_t nplaces, MsPos pos, MsNode ast, HirOwnStats *stats, HirDiagList *diags) {
  if (pid == HIR_NO_PLACE || pid >= nplaces) return;
  const HirPlace p = fn->places.ptr[pid];
  if (pix->needs_drop[pid] && has_partial_child(fn, pix, p.root, pid, ms->st)) {
    if (stats != NULL) stats->move_errors++;
    record_diag(diags, HDIAG_PARTIAL_MOVE, fn->module, pos, ast, pid, (MsPos){0}, 0);
  } else if (ms->st[pid] == HSTATE_MOVED || (pix->needs_drop[pid] && ms->st[pid] == HSTATE_MAYBE)) {
    if (stats != NULL) stats->move_errors++;
    record_diag(diags, HDIAG_USE_AFTER_MOVE, fn->module, pos, ast, pid, (MsPos){0}, 0);
  }
}

static void check_place_indices(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId pid, const MoveState *ms,
                                uint32_t nplaces, MsPos pos, MsNode ast, HirOwnStats *stats, HirDiagList *diags) {
  if (pid == HIR_NO_PLACE || pid >= nplaces) return;
  const HirPlace p = fn->places.ptr[pid];
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = fn->projs.ptr[p.proj_at + k];
    if (pr.kind == HP_INDEX && pr.idx < pix->nlocals)
      check_place_live(fn, pix, pix->root[pr.idx], ms, nplaces, pos, ast, stats, diags);
  }
}

static void consume_op(const MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn, const HirPlaceIndex *pix,
                       HirOperand op, MoveState *ms, uint32_t nplaces, HirStmtList *out, HirLocal *flags,
                       const ActiveBorrowList *sites, const uint64_t *cur_borrows, HirBlock bi, uint32_t si,
                       const uint64_t *live_out_bi, const uint32_t *pslot, bool emit, MsPos pos, HirOwnStats *stats,
                       HirDiagList *diags) {
  if (op.place == HIR_NO_PLACE || op.place >= nplaces) return;
  const HirPlace p = fn->places.ptr[op.place];
  if (emit) {
    check_place_live(fn, pix, op.place, ms, nplaces, pos, op.ast, stats, diags);
    check_place_indices(fn, pix, op.place, ms, nplaces, pos, op.ast, stats, diags);
  }
  if (op.mode != HIR_MOVE || !pix->needs_drop[op.place]) return;
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const uint8_t pk = fn->projs.ptr[p.proj_at + k].kind;
    if (pk == HP_INDEX || pk == HP_SET_FIELD) return;
  }
  if (emit) {
    check_borrow_conflict(hir, fn, pix, sites, cur_borrows, bi, si, live_out_bi, pslot, nplaces, op.place, false, pos,
                          op.ast, stats, diags);
  }
  const bool whole_case_move = hir_is_whole_case_move(prog, fn, p);
  ms_set(ms, op.place, HSTATE_MOVED);
  FOR_LOCAL_PLACES(pix, p.root, i) {
    if (hir_place_is_strict_ancestor(fn, op.place, i)) {
      ms_set(ms, i, HSTATE_MOVED);
      if (emit) emit_flag(out, flags[i], false, pos, op.ast);
    } else if (hir_place_is_strict_ancestor(fn, i, op.place)) {
      if (whole_case_move && fn->places.ptr[i].proj_len == 0) {
        ms_set(ms, i, HSTATE_MOVED);
        if (emit) emit_flag(out, flags[i], false, pos, op.ast);
      } else if (ms->st[i] == HSTATE_LIVE) {
        ms_set(ms, i, HSTATE_MAYBE);
        if (p.root < pix->nlocals) pix->proj_moved[p.root] = 1;
      }
    }
  }
  if (emit) emit_flag(out, flags[op.place], false, pos, op.ast);
}

static void expire_dead_borrows(const ActiveBorrowList *sites, uint64_t *cur_borrows, HirLocal dead_local) {
  if (cur_borrows == NULL) return;
  for (uint32_t i = 0; i < (uint32_t)sites->len; i++) if (sites->ptr[i].holder == dead_local) bs_clr(cur_borrows, i);
}

static void activate_borrow_at(const ActiveBorrowList *sites, uint64_t *cur_borrows, HirBlock bi, uint32_t si) {
  if (cur_borrows == NULL) return;
  for (uint32_t i = 0; i < (uint32_t)sites->len; i++) if (sites->ptr[i].bb == bi && sites->ptr[i].stmt_idx == si) bs_set(cur_borrows, i);
}

static void transfer_block(const MsCheckProgram *prog, HirProgram *hir, HirFunc *fn, const HirPlaceIndex *pix,
                           HirBlock bi, MoveState *ms, uint32_t nplaces, HirLocal *flags,
                           const ActiveBorrowList *sites, uint64_t *cur_borrows, const uint64_t *live_out_bi,
                           const uint32_t *pslot, HirPlaceId sw_scrut, HirParkedCloseList *parked, bool emit,
                           HirOwnStats *stats, HirDiagList *diags) {
  HirBlockData *bb = &fn->blocks.ptr[bi];
  const HirLocal sw_root = sw_scrut < nplaces ? fn->places.ptr[sw_scrut].root : HIR_NO_LOCAL;
  uint32_t sw_bind_end = 0;
  if (sw_scrut != HIR_NO_PLACE) {
    while (sw_bind_end < (uint32_t)bb->stmts.len) {
      const HirStmt bs = bb->stmts.ptr[sw_bind_end];
      if (bs.kind == HS_STORAGE_LIVE ||
          (bs.kind == HS_ASSIGN && bs.rvalue.kind == HRV_USE && bs.rvalue.a.place < nplaces &&
           fn->places.ptr[bs.rvalue.a.place].root == sw_root && fn->places.ptr[bs.rvalue.a.place].proj_len > 0)) {
        sw_bind_end++;
        continue;
      }
      break;
    }
  }
  HirStmtList out = {0};
  for (uint32_t si = 0; si <= (uint32_t)bb->stmts.len; si++) {
    if (sw_scrut != HIR_NO_PLACE && si == sw_bind_end && ms->st[sw_scrut] == HSTATE_LIVE &&
        !hir_place_used_from(hir, fn, pix, bi, sw_bind_end, sw_scrut, live_out_bi, pslot, nplaces, true)) {
      if (emit) {
        const MsPos dpos = si < bb->stmts.len ? bb->stmts.ptr[si].pos : bb->term.pos;
        const MsNode dast = si < bb->stmts.len ? bb->stmts.ptr[si].ast : bb->term.ast;
        emit_drop(&out, sw_scrut, HIR_NO_LOCAL, dpos, dast);
        if (stats != NULL) stats->drops_inserted++;
      }
      FOR_LOCAL_PLACES(pix, sw_root, j) { ms_set(ms, j, HSTATE_MOVED); if (emit) emit_flag(&out, flags[j], false, (MsPos){0}, 0); }
    }
    if (si == (uint32_t)bb->stmts.len) break;
    HirStmt s = bb->stmts.ptr[si];
    if (s.kind == HS_STORAGE_LIVE) {
      FOR_LOCAL_PLACES(pix, s.local, i) { ms_set(ms, i, HSTATE_UNINIT); if (emit) emit_flag(&out, flags[i], false, s.pos, s.ast); }
      if (emit) hir_stmt_list_push(&out, s);
      continue;
    }
    if (s.kind == HS_ASSIGN) {
      if (s.rvalue.kind == HRV_ADDR_OF) {
        consume_op(prog, hir, fn, pix, (HirOperand){.place = s.rvalue.a.place, .mode = HIR_BORROW, .ast = s.rvalue.a.ast},
                   ms, nplaces, &out, flags, sites, cur_borrows, bi, si, live_out_bi, pslot, emit, s.pos, stats, diags);
        if (emit && s.rvalue.a.place != HIR_NO_PLACE && s.rvalue.flag) {
          check_borrow_conflict(hir, fn, pix, sites, cur_borrows, bi, si, live_out_bi, pslot, nplaces,
                                s.rvalue.a.place, true, s.pos, s.ast, stats, diags);
        }
      } else if (s.rvalue.kind == HRV_MAKE_CLOSURE && hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
        for (size_t k = 0; k < child->captures.len; k++) {
          const HirCapture cap = child->captures.ptr[k];
          if (cap.outer_local >= pix->nlocals) continue;
          const HirPlaceId rp = pix->root[cap.outer_local];
          if (rp != HIR_NO_PLACE) {
            consume_op(prog, hir, fn, pix, (HirOperand){.place = rp, .mode = cap.moves ? HIR_MOVE : HIR_BORROW, .ast = s.ast},
                       ms, nplaces, &out, flags, sites, cur_borrows, bi, si, live_out_bi, pslot, emit, s.pos, stats, diags);
          }
        }
      } else {
        consume_op(prog, hir, fn, pix, s.rvalue.a, ms, nplaces, &out, flags, sites, cur_borrows, bi, si, live_out_bi, pslot, emit, s.pos, stats, diags);
        consume_op(prog, hir, fn, pix, s.rvalue.b, ms, nplaces, &out, flags, sites, cur_borrows, bi, si, live_out_bi, pslot, emit, s.pos, stats, diags);
        for (uint32_t i = 0; i < s.rvalue.nargs; i++) {
          consume_op(prog, hir, fn, pix, s.rvalue.args[i], ms, nplaces, &out, flags, sites, cur_borrows, bi, si, live_out_bi, pslot, emit, s.pos, stats, diags);
        }
      }
      if (s.dst < nplaces && !(s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag)) {
        const HirLocal droot = fn->places.ptr[s.dst].root;
        HirPlaceId replaced_old = HIR_NO_PLACE;
        if (emit) {
          check_place_indices(fn, pix, s.dst, ms, nplaces, s.pos, s.ast, stats, diags);
          check_borrow_conflict(hir, fn, pix, sites, cur_borrows, bi, si, live_out_bi, pslot, nplaces,
                                s.dst, false, s.pos, s.ast, stats, diags);
          if (pix->needs_drop[s.dst]) {
            const bool can_park = parked != NULL &&
                                  (fn->locals.ptr[droot].flags & (HIR_LF_TEMP | HIR_LF_PARAM)) == 0 &&
                                  (ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, fn->places.ptr[s.dst].ty) ||
                                   ms_ty_has_variable(&prog->types, fn->places.ptr[s.dst].ty));
            if (ms->st[s.dst] == HSTATE_LIVE) {
              const size_t d0 = out.len;
              if (can_park) {
                const HirPlace dp = fn->places.ptr[s.dst];
                if (dp.proj_len > 0) hir_park_place(fn, s.dst, parked, &out, s.pos, s.ast);
                else {
                  const HirLocal old_loc = (HirLocal)fn->locals.len;
                  hir_local_list_push(&fn->locals, (HirLocalInfo){.ty = dp.ty, .pos = s.pos, .ast = s.ast, .check_local = UINT32_MAX, .flags = HIR_LF_TEMP});
                  replaced_old = hir_place_intern(fn, old_loc, NULL, 0, dp.ty);
                  hir_stmt_list_push(&out, (HirStmt){.kind = HS_ASSIGN, .ast = s.ast, .pos = s.pos, .dst = replaced_old,
                                                     .rvalue = (HirRvalue){.kind = HRV_USE, .ty = dp.ty, .a = (HirOperand){.place = s.dst, .mode = HIR_MOVE, .ast = s.ast}}});
                }
              } else {
                emit_drop(&out, s.dst, HIR_NO_LOCAL, s.pos, s.ast);
                hir_attach_drop_unwinds(prog, hir, fn, pix->unwind_cand, ms->st, ms->active, ms->n_active, fn->places.ptr[s.dst].proj_len == 0 ? s.dst : HIR_NO_PLACE, &out, d0);
              }
              if (stats != NULL) stats->drops_inserted++;
            } else if (ms->st[s.dst] == HSTATE_MAYBE) {
              const size_t d0 = out.len;
              if (has_partial_child(fn, pix, droot, s.dst, ms->st)) hir_emit_partial_drops(prog, fn, s.dst, ms->st, flags, nplaces, can_park ? parked : NULL, &out, s.pos, s.ast, stats);
              else { emit_drop(&out, s.dst, hir_ensure_drop_flag(fn, flags, s.dst, stats), s.pos, s.ast); if (stats != NULL) stats->drops_inserted++; }
              hir_attach_drop_unwinds(prog, hir, fn, pix->unwind_cand, ms->st, ms->active, ms->n_active, fn->places.ptr[s.dst].proj_len == 0 ? s.dst : HIR_NO_PLACE, &out, d0);
            }
          }
        }
        if (s.rvalue.kind == HRV_USE && s.rvalue.a.mode == HIR_COPY && s.rvalue.a.place < nplaces &&
            fn->places.ptr[s.rvalue.a.place].proj_len > 0 && fn->places.ptr[s.dst].proj_len == 0 &&
            ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, fn->places.ptr[s.dst].ty)) fn->locals.ptr[droot].flags |= HIR_LF_ALIAS;
        if (emit && hir != NULL && hir_stmt_may_unwind(fn, &s)) {
          hir_collect_unwind_drops(hir, fn, pix->unwind_cand, ms->st, ms->active, ms->n_active,
                                   fn->places.ptr[s.dst].proj_len == 0 ? s.dst : HIR_NO_PLACE, &s.unwind_drops, &s.nunwind_drops);
          if (replaced_old != HIR_NO_PLACE) hir_unwind_drops_append(hir, fn->places.ptr[replaced_old].root, &s.unwind_drops, &s.nunwind_drops);
        }
        const uint8_t prev_dst = ms->st[s.dst];
        ms_set(ms, s.dst, HSTATE_LIVE);
        FOR_LOCAL_PLACES(pix, droot, i) { if (hir_place_is_strict_ancestor(fn, s.dst, i)) ms_set(ms, i, HSTATE_LIVE); }
        if (prev_dst == HSTATE_MOVED && fn->places.ptr[s.dst].proj_len > 0) {
          FOR_LOCAL_PLACES(pix, droot, anc) {
            if (ms->st[anc] != HSTATE_MAYBE || !hir_place_is_strict_ancestor(fn, anc, s.dst)) continue;
            bool all_live = true;
            FOR_LOCAL_PLACES(pix, droot, d) { if (hir_place_is_strict_ancestor(fn, anc, d) && ms->st[d] != HSTATE_LIVE) { all_live = false; break; } }
            if (all_live) { ms_set(ms, anc, HSTATE_LIVE); if (emit) emit_flag(&out, flags[anc], true, s.pos, s.ast); }
          }
        }
        activate_borrow_at(sites, cur_borrows, bi, si);
        if (emit) {
          hir_stmt_list_push(&out, s);
          emit_flag(&out, flags[s.dst], true, s.pos, s.ast);
          FOR_LOCAL_PLACES(pix, droot, i) { if (hir_place_is_strict_ancestor(fn, s.dst, i)) emit_flag(&out, flags[i], true, s.pos, s.ast); }
          if (replaced_old != HIR_NO_PLACE) {
            const size_t d0 = out.len; emit_drop(&out, replaced_old, HIR_NO_LOCAL, s.pos, s.ast);
            hir_attach_drop_unwinds(prog, hir, fn, pix->unwind_cand, ms->st, ms->active, ms->n_active, replaced_old, &out, d0);
          }
        }
        const HirOperand ops[2] = {s.rvalue.a, s.rvalue.b};
        for (uint32_t oi = 0; oi < 2u + s.rvalue.nargs; oi++) {
          const HirOperand op = oi < 2u ? ops[oi] : s.rvalue.args[oi - 2u];
          if (op.mode != HIR_MOVE || op.place >= nplaces) continue;
          const HirPlace mp = fn->places.ptr[op.place];
          if (mp.proj_len == 0 || mp.root >= pix->nlocals) continue;
          pix->proj_moved[mp.root] |= 2;
          const uint16_t lf = fn->locals.ptr[mp.root].flags;
          bool has_case = false;
          for (uint32_t k = 0; k < mp.proj_len && !has_case; k++) has_case = fn->projs.ptr[mp.proj_at + k].kind == HP_CASE;
          if (!has_case && (lf & (HIR_LF_TEMP | HIR_LF_PARAM)) != 0) continue;
          if (has_case && (lf & (HIR_LF_PARAM | HIR_LF_VAR)) == (HIR_LF_PARAM | HIR_LF_VAR)) continue;
          const bool inc_w = !((lf & HIR_LF_VAR) != 0 && has_case);
          const HirPlaceId rp = pix->root[mp.root];
          const HirPlaceId ep = has_case ? hir_find_case_parent(fn, pix, op.place) : HIR_NO_PLACE;
          const bool drop_root = rp != HIR_NO_PLACE && ms->st[rp] == HSTATE_MAYBE &&
                                 !hir_place_used_from(hir, fn, pix, bi, si + 1, rp, live_out_bi, pslot, nplaces, inc_w);
          const HirPlaceId dp = drop_root ? rp
                                : (ep != HIR_NO_PLACE && ep != rp && ms->st[ep] == HSTATE_MAYBE &&
                                   !hir_place_used_from(hir, fn, pix, bi, si + 1, ep, live_out_bi, pslot, nplaces, inc_w))
                                      ? ep : HIR_NO_PLACE;
          if (dp != HIR_NO_PLACE) {
            if (emit) {
              const size_t d0 = out.len; hir_emit_partial_drops(prog, fn, dp, ms->st, flags, nplaces, NULL, &out, s.pos, s.ast, stats);
              hir_attach_drop_unwinds(prog, hir, fn, pix->unwind_cand, ms->st, ms->active, ms->n_active, dp, &out, d0);
            }
            FOR_LOCAL_PLACES(pix, mp.root, j) {
              if (!drop_root && j != dp && !hir_place_is_strict_ancestor(fn, dp, j)) continue;
              ms_set(ms, j, HSTATE_MOVED); if (emit) emit_flag(&out, flags[j], false, s.pos, s.ast);
            }
          }
        }
        continue;
      }
      activate_borrow_at(sites, cur_borrows, bi, si);
      if (emit && hir != NULL && hir_stmt_may_unwind(fn, &s))
        hir_collect_unwind_drops(hir, fn, pix->unwind_cand, ms->st, ms->active, ms->n_active, HIR_NO_PLACE, &s.unwind_drops, &s.nunwind_drops);
      if (emit) hir_stmt_list_push(&out, s);
      continue;
    }
    if (s.kind == HS_STORAGE_DEAD) {
      expire_dead_borrows(sites, cur_borrows, s.local);
      bool partial_dead = false;
      if (emit) {
        for (size_t pk = parked != NULL ? parked->len : 0; pk > 0; pk--) {
          const HirParkedClose pc = parked->ptr[pk - 1];
          if (pc.owner != s.local) continue;
          const size_t d0 = out.len; emit_drop(&out, pc.place, pc.flag, s.pos, s.ast);
          hir_attach_drop_unwinds(prog, hir, fn, pix->unwind_cand, ms->st, ms->active, ms->n_active, pc.place, &out, d0);
          emit_flag(&out, pc.flag, false, s.pos, s.ast);
        }
        const HirPlaceId root_pid = s.local < pix->nlocals ? pix->root[s.local] : HIR_NO_PLACE;
        if (root_pid != HIR_NO_PLACE && (fn->locals.ptr[s.local].flags & HIR_LF_ALIAS) == 0 &&
            (pix->needs_drop[root_pid] ||
             (fn->locals.ptr[s.local].ty == MS_TY_NONE && (fn->locals.ptr[s.local].flags & HIR_LF_VAR) != 0))) {
          const size_t d0 = out.len;
          if (ms->st[root_pid] == HSTATE_LIVE) { emit_drop(&out, root_pid, HIR_NO_LOCAL, s.pos, s.ast); if (stats != NULL) stats->drops_inserted++; }
          else if (ms->st[root_pid] == HSTATE_MAYBE) {
            if (s.local < pix->nlocals && pix->proj_moved[s.local] != 0 && has_partial_child(fn, pix, s.local, root_pid, ms->st)) {
              partial_dead = true; hir_emit_partial_drops(prog, fn, root_pid, ms->st, flags, nplaces, NULL, &out, s.pos, s.ast, stats);
            } else { emit_drop(&out, root_pid, hir_ensure_drop_flag(fn, flags, root_pid, stats), s.pos, s.ast); if (stats != NULL) stats->drops_inserted++; }
          } else if (ms->st[root_pid] == HSTATE_MOVED) {
            FOR_LOCAL_PLACES(pix, s.local, i) { if (hir_place_is_strict_ancestor(fn, root_pid, i) && ms->st[i] == HSTATE_MOVED) { partial_dead = true; break; } }
          }
          hir_attach_drop_unwinds(prog, hir, fn, pix->unwind_cand, ms->st, ms->active, ms->n_active, root_pid, &out, d0);
        }
      }
      FOR_LOCAL_PLACES(pix, s.local, i) { ms_set(ms, i, HSTATE_UNINIT); if (emit) emit_flag(&out, flags[i], false, s.pos, s.ast); }
      if (emit) { HirStmt dead_s = s; dead_s.flag_val = partial_dead; hir_stmt_list_push(&out, dead_s); }
      continue;
    }
    if (emit) hir_stmt_list_push(&out, s);
  }
  const HirTerm *t = &bb->term;
  const uint32_t end_si = (uint32_t)bb->stmts.len;
  if (t->kind == HT_GOTO) {
    for (uint32_t ak = 0; ak < ms->n_active; ak++) {
      const HirPlaceId rp = ms->active[ak];
      const HirPlace pl = fn->places.ptr[rp];
      if (ms->st[rp] != HSTATE_MAYBE || pl.root >= pix->nlocals || pix->proj_moved[pl.root] == 0) continue;
      const uint16_t lf = fn->locals.ptr[pl.root].flags;
      if ((lf & (HIR_LF_PARAM | HIR_LF_VAR)) == (HIR_LF_PARAM | HIR_LF_VAR)) continue;
      bool has_case = false;
      FOR_LOCAL_PLACES(pix, pl.root, j) {
        if (!hir_place_is_strict_ancestor(fn, rp, j) || ms->st[j] != HSTATE_MOVED) continue;
        const HirPlace cp = fn->places.ptr[j];
        if (pl.proj_len == 0) {
          for (uint32_t k = 0; k < cp.proj_len && !has_case; k++) has_case = fn->projs.ptr[cp.proj_at + k].kind == HP_CASE;
        } else if (cp.proj_len > pl.proj_len && fn->projs.ptr[cp.proj_at + pl.proj_len].kind == HP_CASE) {
          has_case = true;
        }
      }
      if (has_case && !hir_place_used_from(hir, fn, pix, bi, end_si, rp, live_out_bi, pslot, nplaces, (lf & HIR_LF_VAR) == 0)) {
        if (emit) hir_emit_partial_drops(prog, fn, rp, ms->st, flags, nplaces, NULL, &out, t->pos, t->ast, stats);
        FOR_LOCAL_PLACES(pix, pl.root, j) {
          if (pl.proj_len > 0 && j != rp && !hir_place_is_strict_ancestor(fn, rp, j)) continue;
          ms_set(ms, j, HSTATE_MOVED); if (emit) emit_flag(&out, flags[j], false, t->pos, t->ast);
        }
      }
    }
  } else if (t->kind == HT_RETURN) {
    consume_op(prog, hir, fn, pix, t->value, ms, nplaces, &out, flags, sites, cur_borrows, bi, end_si, live_out_bi, pslot, emit, t->pos, stats, diags);
    hir_check_var_param_refill(prog, fn, pix->root, pix->proj_moved, pix->nlocals, nplaces, ms->st, t->pos, diags);
  } else if (t->kind == HT_CALL) {
    consume_op(prog, hir, fn, pix, t->value, ms, nplaces, &out, flags, sites, cur_borrows, bi, end_si, live_out_bi, pslot, emit, t->pos, stats, diags);
    for (uint32_t i = 0; i < t->nargs; i++)
      consume_op(prog, hir, fn, pix, t->args[i], ms, nplaces, &out, flags, sites, cur_borrows, bi, end_si, live_out_bi, pslot, emit, t->pos, stats, diags);
    if (emit && hir != NULL)
      hir_collect_unwind_drops(hir, fn, pix->unwind_cand, ms->st, ms->active, ms->n_active, HIR_NO_PLACE, &bb->term.unwind_drops, &bb->term.nunwind_drops);
    if (t->dst != HIR_NO_PLACE && t->dst < nplaces) {
      if (emit) check_place_indices(fn, pix, t->dst, ms, nplaces, t->pos, t->ast, stats, diags);
      ms_set(ms, t->dst, HSTATE_LIVE);
      if (emit) emit_flag(&out, flags[t->dst], true, t->pos, 0);
      FOR_LOCAL_PLACES(pix, fn->places.ptr[t->dst].root, i) { if (hir_place_is_strict_ancestor(fn, t->dst, i)) { ms_set(ms, i, HSTATE_LIVE); if (emit) emit_flag(&out, flags[i], true, t->pos, 0); } }
    }
  }
  if (emit && hir != NULL && (t->kind == HT_RETURN || t->kind == HT_SWITCH || t->kind == HT_BRANCH) &&
      t->value.place < nplaces && (fn->places.ptr[t->value.place].proj_len > 0 || t->kind == HT_RETURN))
    hir_collect_unwind_drops(hir, fn, pix->unwind_cand, ms->st, ms->active, ms->n_active, HIR_NO_PLACE, &bb->term.unwind_drops, &bb->term.nunwind_drops);
  if (emit) { hir_stmt_list_free(&bb->stmts); bb->stmts = out; }
}

static void seed_lw_from_bits(LiveWork *lw, const uint64_t *bits, const uint32_t *slot_to_place, uint32_t uwords) {
  lw->cur_st++;
  lw->ntouched_up = 0;
  for (uint32_t w = 0; w < uwords; w++) {
    uint64_t m = bits[w];
    while (m != 0) {
      const uint32_t bit = (uint32_t)__builtin_ctzll(m);
      m &= m - 1;
      lw_set_live(lw, slot_to_place[w * 64u + bit]);
    }
  }
}

bool hir_own_func_in(const MsCheckProgram *prog, HirProgram *hir, HirFunc *fn, HirOwnStats *stats,
                     HirDiagList *diags) {
  if (fn == NULL || fn->blocks.len == 0) return true;
  /* Ensure every local has a canonical root place before running place-level dataflow. */
  const uint32_t nloc0 = (uint32_t)fn->locals.len;
  for (uint32_t l = 0; l < nloc0; l++) (void)hir_place_intern(fn, l, NULL, 0, fn->locals.ptr[l].ty);

  const uint32_t nb = (uint32_t)fn->blocks.len;
  const uint32_t nplaces = (uint32_t)fn->places.len;
  MsArena arena = ms_arena_new();
  HirPlaceIndex pix = hir_place_index_build(&arena, prog, fn, nplaces);

  HirBlock *rpo = MS_ARENA_NEW_ARRAY_UNINIT(&arena, HirBlock, nb + 1);
  const uint32_t nrpo = hir_compute_rpo(fn, rpo);

  /* Pass 1: Compact place-level backward liveness (only upward-exposed places cross blocks). */
  LiveWork lw = {
      .live_st = MS_ARENA_NEW_ARRAY(&arena, uint32_t, nplaces + 1), .kill_st = MS_ARENA_NEW_ARRAY(&arena, uint32_t, nplaces + 1),
      .read_st = MS_ARENA_NEW_ARRAY(&arena, uint32_t, nplaces + 1), .touch_st = MS_ARENA_NEW_ARRAY(&arena, uint32_t, nplaces + 1),
      .touched_up = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint32_t, nplaces + 1),
  };
  const bool single_acyclic = nrpo == 1 && hir_term_succ_count(&fn->blocks.ptr[0].term) == 0;
  uint32_t *pslot = NULL, uwords = 0;
  uint64_t *live_out = NULL;
  if (single_acyclic) {
    lw.cur_st++; lw.ntouched_up = 0;
    block_liveness_backward(prog, hir, fn, &pix, 0, &lw, nplaces, true, stats);
  } else {
    uint8_t *upward = MS_ARENA_NEW_ARRAY(&arena, uint8_t, nplaces + 1);
    for (uint32_t ri = 0; ri < nrpo; ri++) {
      lw.cur_st++; lw.ntouched_up = 0;
      block_liveness_backward(prog, hir, fn, &pix, rpo[ri], &lw, nplaces, false, NULL);
      for (uint32_t ti = 0; ti < lw.ntouched_up; ti++) if (lw_live(&lw, lw.touched_up[ti])) upward[lw.touched_up[ti]] = 1;
    }
    pslot = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint32_t, nplaces + 1);
    uint32_t *slot_to_place = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint32_t, nplaces + 1), n_up = 0;
    for (uint32_t p = 0; p < nplaces; p++) { if (upward[p]) { pslot[p] = n_up; slot_to_place[n_up++] = p; } else pslot[p] = UINT32_MAX; }
    pslot[nplaces] = UINT32_MAX; lw.pslot = pslot; uwords = (n_up + 63u) / 64u;
    uint64_t *live_in = uwords > 0 ? MS_ARENA_NEW_ARRAY(&arena, uint64_t, (size_t)nb * uwords) : NULL;
    live_out = uwords > 0 ? MS_ARENA_NEW_ARRAY(&arena, uint64_t, (size_t)nb * uwords) : NULL;
    uint64_t *tmp_in = uwords > 0 ? MS_ARENA_NEW_ARRAY(&arena, uint64_t, uwords) : NULL;
    uint8_t *done = uwords > 0 ? MS_ARENA_NEW_ARRAY(&arena, uint8_t, nb) : NULL;
    for (bool changed = uwords > 0; changed;) {
      changed = false;
      for (uint32_t ri = nrpo; ri > 0; ri--) {
        const HirBlock bi = rpo[ri - 1];
        uint64_t *lo = live_out + (size_t)bi * uwords, *li = live_in + (size_t)bi * uwords;
        __builtin_memset(tmp_in, 0, (size_t)uwords * sizeof *tmp_in);
        const HirTerm *term = &fn->blocks.ptr[bi].term;
        for (uint32_t s = 0, ns = hir_term_succ_count(term); s < ns; s++) {
          const uint64_t *s_in = live_in + (size_t)hir_term_succ_at(term, s) * uwords;
          for (uint32_t w = 0; w < uwords; w++) tmp_in[w] |= s_in[w];
        }
        if (done[bi] && __builtin_memcmp(lo, tmp_in, (size_t)uwords * sizeof *lo) == 0) continue;
        __builtin_memcpy(lo, tmp_in, (size_t)uwords * sizeof *lo); done[bi] = 1;
        seed_lw_from_bits(&lw, lo, slot_to_place, uwords);
        block_liveness_backward(prog, hir, fn, &pix, bi, &lw, nplaces, false, NULL);
        __builtin_memset(tmp_in, 0, (size_t)uwords * sizeof *tmp_in);
        for (uint32_t ti = 0; ti < lw.ntouched_up; ti++) if (lw_live(&lw, lw.touched_up[ti])) bs_set(tmp_in, pslot[lw.touched_up[ti]]);
        for (uint32_t w = 0; w < uwords; w++) if (tmp_in[w] != li[w]) { li[w] = tmp_in[w]; changed = true; }
      }
    }
    for (uint32_t ri = 0; ri < nrpo; ri++) {
      const HirBlock bi = rpo[ri];
      if (uwords > 0) seed_lw_from_bits(&lw, live_out + (size_t)bi * uwords, slot_to_place, uwords);
      else { lw.cur_st++; lw.ntouched_up = 0; }
      block_liveness_backward(prog, hir, fn, &pix, bi, &lw, nplaces, true, stats);
    }
  }

  /* Pass 2: Forward sparse 2-bit place move-state + active borrow-set CFG fixpoint. */
  HirPlaceId *sw_scrut = hir_build_switch_arm_scrutinees(&arena, prog, fn, nplaces);
  ActiveBorrowList borrow_sites = {0};
  collect_borrow_sites(prog, fn, &pix, &borrow_sites);
  const uint32_t bwords = borrow_sites.len > 0 ? (uint32_t)((borrow_sites.len + 63) / 64) : 0u;
  uint64_t *in_borrows = bwords > 0 ? MS_ARENA_NEW_ARRAY(&arena, uint64_t, (size_t)nb * bwords) : NULL;
  uint64_t *cur_borrows = bwords > 0 ? MS_ARENA_NEW_ARRAY(&arena, uint64_t, bwords) : NULL;
  SparseSt *in_st = MS_ARENA_NEW_ARRAY(&arena, SparseSt, nb + 1);
  uint8_t *has_in = MS_ARENA_NEW_ARRAY(&arena, uint8_t, nb), *dirty = MS_ARENA_NEW_ARRAY(&arena, uint8_t, nb);
  MoveState cur_ms = {
      .st = MS_ARENA_NEW_ARRAY(&arena, uint8_t, nplaces + 1), .track = pix.track_move,
      .active = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint32_t, nplaces + 1),
      .active_pos1 = MS_ARENA_NEW_ARRAY(&arena, uint32_t, nplaces + 1),
  };
  uint32_t *join_seen = MS_ARENA_NEW_ARRAY(&arena, uint32_t, nplaces + 1), join_tick = 0;
  HirLocal *flags = MS_ARENA_NEW_ARRAY_UNINIT(&arena, HirLocal, nplaces + 1);
  for (uint32_t i = 0; i <= nplaces; i++) flags[i] = HIR_NO_LOCAL;

  has_in[0] = 1; dirty[0] = 1;
  for (uint32_t i = 0; i < nplaces; i++) {
    const HirLocal root = fn->places.ptr[i].root;
    if ((root < fn->nparams || hir_local_is_captured(fn, root)) && pix.track_move[i]) sparse_push(&arena, &in_st[0], i, HSTATE_LIVE);
  }

  for (bool changed = !single_acyclic; changed;) {
    changed = false;
    for (uint32_t ri = 0; ri < nrpo; ri++) {
      const HirBlock bi = rpo[ri];
      if (!dirty[bi]) continue;
      dirty[bi] = 0;
      ms_load(&cur_ms, &in_st[bi]);
      if (bwords > 0) __builtin_memcpy(cur_borrows, in_borrows + (size_t)bi * bwords, (size_t)bwords * sizeof *cur_borrows);
      const uint64_t *lo_bi = uwords > 0 ? live_out + (size_t)bi * uwords : NULL;
      transfer_block(prog, hir, fn, &pix, bi, &cur_ms, nplaces, flags, &borrow_sites, cur_borrows, lo_bi, pslot,
                     sw_scrut[bi], NULL, false, NULL, NULL);
      const HirTerm *term = &fn->blocks.ptr[bi].term;
      for (uint32_t s = 0, ns = hir_term_succ_count(term); s < ns; s++) {
        const HirBlock sb = hir_term_succ_at(term, s);
        SparseSt *dst = &in_st[sb];
        bool sb_changed = false;
        if (!has_in[sb]) {
          has_in[sb] = 1; sb_changed = true;
          for (uint32_t k = 0; k < cur_ms.n_active; k++) sparse_push(&arena, dst, cur_ms.active[k], cur_ms.st[cur_ms.active[k]]);
          if (bwords > 0) __builtin_memcpy(in_borrows + (size_t)sb * bwords, cur_borrows, (size_t)bwords * sizeof *cur_borrows);
        } else {
          join_tick++;
          for (uint32_t k = 0; k < dst->len; k++) {
            const uint32_t p = dst->places[k]; join_seen[p] = join_tick;
            const uint8_t joined = state_join(dst->vals[k], cur_ms.st[p]);
            if (joined != dst->vals[k]) { dst->vals[k] = joined; sb_changed = true; }
          }
          for (uint32_t k = 0; k < cur_ms.n_active; k++) {
            const uint32_t p = cur_ms.active[k];
            if (join_seen[p] == join_tick) continue;
            const uint8_t joined = state_join(HSTATE_UNINIT, cur_ms.st[p]);
            if (joined != HSTATE_UNINIT) { sparse_push(&arena, dst, p, joined); sb_changed = true; }
          }
          for (uint32_t w = 0; w < bwords; w++) {
            const uint64_t joined = in_borrows[(size_t)sb * bwords + w] | cur_borrows[w];
            if (joined != in_borrows[(size_t)sb * bwords + w]) { in_borrows[(size_t)sb * bwords + w] = joined; sb_changed = true; }
          }
        }
        if (sb_changed) { dirty[sb] = 1; changed = true; }
      }
    }
  }

  /* Pass 3: Pre-allocate drop flags for conditionally moved root places, then emit drops/diagnostics. */
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirBlock bi = rpo[ri];
    if (!has_in[bi]) continue;
    const SparseSt *ist = &in_st[bi];
    for (uint32_t k = 0; k < ist->len; k++) {
      const uint32_t p = ist->places[k];
      if (ist->vals[k] == HSTATE_MAYBE && (pix.needs_drop[p] || (fn->places.ptr[p].proj_len == 0 && pix.track_move[p]))) {
        (void)hir_ensure_drop_flag(fn, flags, p, stats);
      }
    }
  }
  HirParkedCloseList parked = {0};
  const uint32_t err_before = (stats != NULL ? stats->move_errors + stats->borrow_errors : 0u);
  const size_t diag_before = diags != NULL ? diags->len : 0u;
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirBlock bi = rpo[ri];
    if (!has_in[bi]) continue;
    ms_load(&cur_ms, &in_st[bi]);
    if (bwords > 0) __builtin_memcpy(cur_borrows, in_borrows + (size_t)bi * bwords, (size_t)bwords * sizeof *cur_borrows);
    const uint64_t *lo_bi = uwords > 0 ? live_out + (size_t)bi * uwords : NULL;
    transfer_block(prog, hir, fn, &pix, bi, &cur_ms, nplaces, flags, &borrow_sites, cur_borrows, lo_bi, pslot,
                   sw_scrut[bi], &parked, true, stats, diags);
  }
  hir_emit_parked_drops(fn, &parked);
  const uint32_t err_after = (stats != NULL ? stats->move_errors + stats->borrow_errors : 0u);
  const size_t diag_after = diags != NULL ? diags->len : 0u;
  hir_own_prepend_flag_inits(fn, flags, nplaces, &parked);
  hir_parked_close_list_free(&parked);
  if (stats != NULL) stats->funcs++;
  active_borrow_list_free(&borrow_sites);
  ms_arena_free(&arena);
  return err_after == err_before && diag_after == diag_before;
}
