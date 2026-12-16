/* compiler/hir/hir_own.c: single CFG backward liveness, field-sensitive move/borrow dataflow, and direct drop elaboration. */
#include "compiler/hir/hir_internal.h"
#include "base/alloc.h"

#define ty_needs_drop hir_ty_needs_drop
#define term_succ_count hir_term_succ_count
#define term_succ_at hir_term_succ_at
#define ensure_drop_flag hir_ensure_drop_flag
#define park_place hir_park_place
#define emit_partial_drops hir_emit_partial_drops
#define find_switch_arm_scrutinee hir_find_switch_arm_scrutinee
#define ParkedClose HirParkedClose
#define ParkedCloseList HirParkedCloseList
#define parked_close_list_free hir_parked_close_list_free
#define compute_rpo hir_compute_rpo

/* Per-local singly-linked index of places sharing the same root local. */
typedef struct HirPlaceIndex {
  uint32_t *first;    /* [nlocals] head place id or HIR_NO_PLACE */
  uint32_t *root;     /* [nlocals] canonical proj_len == 0 place id or HIR_NO_PLACE */
  uint32_t *next;     /* [nplaces] next place id with same root local */
  uint8_t *proj_moved; /* [nlocals] 1 if any projected sub-place was moved */
  uint32_t nlocals;
} HirPlaceIndex;

#define FOR_LOCAL_PLACES(pix, loc, var) \
  for (uint32_t var = (loc) < (pix)->nlocals ? (pix)->first[(loc)] : HIR_NO_PLACE; var != HIR_NO_PLACE; var = (pix)->next[var])

static HirPlaceIndex place_index_build(const HirFunc *fn, uint32_t nplaces) {
  const uint32_t nlocals = (uint32_t)fn->locals.len;
  HirPlaceIndex pix = {
      .first = ms_alloc((nlocals + 1) * sizeof(uint32_t)),
      .root = ms_alloc((nlocals + 1) * sizeof(uint32_t)),
      .next = ms_alloc((nplaces + 1) * sizeof(uint32_t)),
      .proj_moved = ms_alloc_zeroed(nlocals + 1),
      .nlocals = nlocals,
  };
  for (uint32_t l = 0; l < nlocals; l++) pix.first[l] = pix.root[l] = HIR_NO_PLACE;
  for (uint32_t p = nplaces; p > 0; p--) {
    const uint32_t pid = p - 1;
    const HirPlace pl = fn->places.ptr[pid];
    if (pl.root < nlocals) {
      pix.next[pid] = pix.first[pl.root];
      pix.first[pl.root] = pid;
      if (pl.proj_len == 0) pix.root[pl.root] = pid;
    } else {
      pix.next[pid] = HIR_NO_PLACE;
    }
  }
  return pix;
}

static void place_index_free(HirPlaceIndex *pix) {
  ms_free(pix->first); ms_free(pix->root); ms_free(pix->next); ms_free(pix->proj_moved);
}

/* ---- bitset helpers for place-level & local-level liveness ---- */

static inline void bs_set(uint64_t *bs, uint32_t i) { bs[i >> 6] |= UINT64_C(1) << (i & 63); }
static inline void bs_clr(uint64_t *bs, uint32_t i) { bs[i >> 6] &= ~(UINT64_C(1) << (i & 63)); }
static inline bool bs_get(const uint64_t *bs, uint32_t i) { return ((bs[i >> 6] >> (i & 63)) & 1u) != 0; }

static bool any_overlapping_live(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId pid,
                                 const uint64_t *live_places) {
  const HirLocal root = fn->places.ptr[pid].root;
  FOR_LOCAL_PLACES(pix, root, i) {
    if (bs_get(live_places, i) && hir_place_overlaps(fn, pid, i)) return true;
  }
  return false;
}

static void use_op(const HirFunc *fn, const HirPlaceIndex *pix, HirOperand op, uint64_t *live_places,
                   uint32_t nplaces) {
  if (op.place == HIR_NO_PLACE || op.place >= nplaces) return;
  bs_set(live_places, op.place);
  const HirPlace p = fn->places.ptr[op.place];
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = fn->projs.ptr[p.proj_at + k];
    if (pr.kind == HP_INDEX && pr.idx < pix->nlocals && pix->root[pr.idx] != HIR_NO_PLACE) {
      bs_set(live_places, pix->root[pr.idx]);
    }
  }
}

static void kill_place_tree(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId dst, uint64_t *live_places,
                            uint32_t nplaces) {
  if (dst == HIR_NO_PLACE || dst >= nplaces) return;
  bs_clr(live_places, dst);
  const HirLocal root = fn->places.ptr[dst].root;
  FOR_LOCAL_PLACES(pix, root, i) {
    if (hir_place_is_strict_ancestor(fn, dst, i)) bs_clr(live_places, i);
  }
}

static bool place_can_implicit_move(const MsCheckProgram *prog, const HirFunc *fn, const HirPlaceIndex *pix,
                                    HirPlaceId pid) {
  const HirPlace p = fn->places.ptr[pid];
  const uint16_t flags = fn->locals.ptr[p.root].flags;
  if ((flags & HIR_LF_ALIAS) != 0) return false;
  if ((flags & HIR_LF_PARAM) != 0 && (flags & HIR_LF_MOVE) == 0 &&
      !((flags & HIR_LF_VAR) != 0 && p.proj_len > 0 &&
        ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, p.ty))) {
    return false;
  }
  bool has_case = false;
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const uint8_t pk = fn->projs.ptr[p.proj_at + k].kind;
    if (pk == HP_INDEX || pk == HP_CONST_INDEX || pk == HP_DEREF) return false;
    if (pk == HP_CASE) has_case = true;
  }
  if (has_case && p.ty != MS_TY_NONE && !ms_ty_is(&prog->types, fn->locals.ptr[p.root].ty, MS_BUILTIN_Nullable)) {
    if (hir_ty_references_def(prog, p.ty, ms_check_def_of(prog, fn->locals.ptr[p.root].ty))) return false;
    FOR_LOCAL_PLACES(pix, p.root, i) {
      if (hir_place_is_strict_ancestor(fn, i, pid) &&
          hir_ty_references_def(prog, p.ty, ms_check_def_of(prog, fn->places.ptr[i].ty))) return false;
    }
  }
  if (p.proj_len > 0 && !((flags & HIR_LF_PARAM) != 0 && (flags & HIR_LF_VAR) != 0) &&
      !hir_ty_has_own_cleanup(prog, p.ty)) {
    if (hir_ty_has_own_cleanup(prog, fn->locals.ptr[p.root].ty)) return false;
    FOR_LOCAL_PLACES(pix, p.root, i) {
      if (hir_place_is_strict_ancestor(fn, i, pid) && hir_ty_has_own_cleanup(prog, fn->places.ptr[i].ty)) return false;
    }
  }
  return true;
}

static void clear_killed_overlap(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId pid, uint64_t *killed,
                                 uint32_t nplaces) {
  if (killed == NULL || pid == HIR_NO_PLACE || pid >= nplaces) return;
  const HirLocal root = fn->places.ptr[pid].root;
  FOR_LOCAL_PLACES(pix, root, i) {
    if (hir_place_overlaps(fn, pid, i)) bs_clr(killed, i);
  }
}

static void mark_op_if_dead(const MsCheckProgram *prog, const HirFunc *fn, const HirPlaceIndex *pix, HirOperand *op,
                            const uint64_t *live_places, const uint64_t *killed, uint32_t nplaces,
                            HirOwnStats *stats) {
  if (op->place == HIR_NO_PLACE || op->place >= nplaces) return;
  const HirPlace p = fn->places.ptr[op->place];
  if (op->mode == HIR_MOVE) {
    if (stats != NULL) stats->moves_marked++;
    return;
  }
  if (!ty_needs_drop(prog, p.ty)) {
    op->mode = HIR_COPY;
    return;
  }
  if (op->mode == HIR_BORROW) return;
  if (!place_can_implicit_move(prog, fn, pix, op->place)) return;
  if (!any_overlapping_live(fn, pix, op->place, live_places) || (killed != NULL && bs_get(killed, op->place))) {
    op->mode = HIR_MOVE;
    if (stats != NULL) stats->moves_marked++;
  }
}

static void rvalue_step_backward(const MsCheckProgram *prog, HirProgram *hir, const HirFunc *fn,
                                 const HirPlaceIndex *pix, HirRvalue *rv, uint64_t *live_places, uint64_t *killed,
                                 uint32_t nplaces, bool stamp, HirOwnStats *stats) {
  if (rv->kind == HRV_ADDR_OF) {
    /* Taking a borrow does not move the borrowed place. */
    use_op(fn, pix, rv->a, live_places, nplaces);
    clear_killed_overlap(fn, pix, rv->a.place, killed, nplaces);
    return;
  }
  if (rv->kind == HRV_MAKE_CLOSURE && hir != NULL && rv->ref_id < hir->funcs.len) {
    HirFunc *child = &hir->funcs.ptr[rv->ref_id];
    const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
    const bool escapes = ms_facts_use(facts, child->node) == MS_USE_MOVE;
    for (size_t k = 0; k < child->captures.len; k++) {
      HirCapture *cap = &child->captures.ptr[k];
      const HirPlaceId rp = cap->outer_local < pix->nlocals ? pix->root[cap->outer_local] : HIR_NO_PLACE;
      if (rp == HIR_NO_PLACE) continue;
      if (stamp && escapes && place_can_implicit_move(prog, fn, pix, rp) &&
          !any_overlapping_live(fn, pix, rp, live_places)) {
        cap->moves = true;
      }
      bs_set(live_places, rp);
      clear_killed_overlap(fn, pix, rp, killed, nplaces);
    }
    return;
  }
  if (stamp) {
    if (rv->kind == HRV_USE) mark_op_if_dead(prog, fn, pix, &rv->a, live_places, killed, nplaces, stats);
    if (rv->kind == HRV_REF && rv->a.place < nplaces && rv->ref_id != 0 &&
        ms_facts_use(&prog->modules.ptr[fn->module].facts, rv->ref_id) == MS_USE_MOVE) {
      if (rv->a.mode == HIR_BORROW) rv->a.mode = HIR_COPY;
      mark_op_if_dead(prog, fn, pix, &rv->a, live_places, killed, nplaces, stats);
    }
    if (rv->kind != HRV_MAKE_TEXT) {
      for (uint32_t i = 0; i < rv->nargs; i++) mark_op_if_dead(prog, fn, pix, &rv->args[i], live_places, killed, nplaces, stats);
    }
  }
  use_op(fn, pix, rv->a, live_places, nplaces); clear_killed_overlap(fn, pix, rv->a.place, killed, nplaces);
  use_op(fn, pix, rv->b, live_places, nplaces); clear_killed_overlap(fn, pix, rv->b.place, killed, nplaces);
  for (uint32_t i = 0; i < rv->nargs; i++) {
    use_op(fn, pix, rv->args[i], live_places, nplaces); clear_killed_overlap(fn, pix, rv->args[i].place, killed, nplaces);
  }
}

static void mark_read_overlap(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId pid, uint64_t *read,
                              uint32_t nplaces) {
  if (pid == HIR_NO_PLACE || pid >= nplaces) return;
  const HirLocal root = fn->places.ptr[pid].root;
  FOR_LOCAL_PLACES(pix, root, i) {
    if (hir_place_overlaps(fn, pid, i)) bs_set(read, i);
  }
}

static void mark_killed_tree(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId dst, uint64_t *killed) {
  bs_set(killed, dst);
  const HirLocal root = fn->places.ptr[dst].root;
  FOR_LOCAL_PLACES(pix, root, i) {
    if (hir_place_is_strict_ancestor(fn, dst, i)) bs_set(killed, i);
  }
}

static void seed_killed_from_succ(const HirFunc *fn, const HirPlaceIndex *pix, HirBlock start, uint64_t *killed,
                                  uint32_t nplaces) {
  if (start == HIR_NO_BLOCK || start >= fn->blocks.len) return;
  const uint32_t nwords = (nplaces + 63u) / 64u;
  uint64_t sr[16] = {0};
  uint64_t *read = nwords <= 16 ? sr : ms_alloc_zeroed(nwords * sizeof *read);
  HirBlock cur = start;
  for (uint32_t steps = 0; steps < 8 && cur != HIR_NO_BLOCK && cur < fn->blocks.len; steps++) {
    const HirBlockData *bb = &fn->blocks.ptr[cur];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN) {
        mark_read_overlap(fn, pix, s.rvalue.a.place, read, nplaces);
        mark_read_overlap(fn, pix, s.rvalue.b.place, read, nplaces);
        for (uint32_t k = 0; k < s.rvalue.nargs; k++) mark_read_overlap(fn, pix, s.rvalue.args[k].place, read, nplaces);
        if (s.dst != HIR_NO_PLACE && s.dst < nplaces && !bs_get(read, s.dst)) mark_killed_tree(fn, pix, s.dst, killed);
      } else if (s.kind == HS_DROP || s.kind == HS_CLOSE) {
        mark_read_overlap(fn, pix, s.dst, read, nplaces);
      }
    }
    const HirTerm t = bb->term;
    if (t.kind == HT_GOTO) { cur = t.target; continue; }
    if (t.kind == HT_CALL) {
      mark_read_overlap(fn, pix, t.value.place, read, nplaces);
      for (uint32_t k = 0; k < t.nargs; k++) mark_read_overlap(fn, pix, t.args[k].place, read, nplaces);
      if (t.dst != HIR_NO_PLACE && t.dst < nplaces && !bs_get(read, t.dst)) mark_killed_tree(fn, pix, t.dst, killed);
      cur = t.target;
      continue;
    }
    break;
  }
  if (read != sr) ms_free(read);
}

/* When a dying Result owner is moved into .get()/.err(), promote the destination
 * and its direct `var` alias from by-ref alias to owned so the payload is dropped once. */
static void promote_dying_result_alias(HirFunc *fn, const HirTerm *t, uint32_t nplaces) {
  const HirLocal tmp = fn->places.ptr[t->dst].root;
  fn->locals.ptr[tmp].flags &= (uint16_t)~(HIR_LF_ALIAS | HIR_LF_BY_REF);
  if (t->target >= fn->blocks.len) return;
  HirBlockData *tb = &fn->blocks.ptr[t->target];
  for (size_t k = 0; k < tb->stmts.len; k++) {
    HirStmt *ns = &tb->stmts.ptr[k];
    if (ns->kind == HS_ASSIGN && ns->rvalue.kind == HRV_USE && ns->rvalue.a.place == t->dst && ns->dst < nplaces) {
      const HirLocal al = fn->places.ptr[ns->dst].root;
      if ((fn->locals.ptr[al].flags & HIR_LF_BY_REF) != 0) {
        fn->locals.ptr[al].flags &= (uint16_t)~(HIR_LF_ALIAS | HIR_LF_BY_REF);
        ns->rvalue.flag = false; ns->rvalue.a.mode = HIR_MOVE;
      }
      return;
    }
  }
  if (tb->term.kind == HT_BRANCH && tb->term.target < fn->blocks.len) {
    HirBlockData *sb = &fn->blocks.ptr[tb->term.target];
    for (size_t k = 0; k < sb->stmts.len; k++) {
      HirStmt *ns = &sb->stmts.ptr[k];
      if (ns->kind == HS_ASSIGN && ns->rvalue.kind == HRV_USE && ns->rvalue.a.place < nplaces &&
          fn->places.ptr[ns->rvalue.a.place].root == tmp && ns->dst < nplaces) {
        fn->locals.ptr[fn->places.ptr[ns->dst].root].flags &= (uint16_t)~(HIR_LF_ALIAS | HIR_LF_BY_REF);
        ns->rvalue.flag = false; ns->rvalue.a.mode = HIR_MOVE;
        return;
      }
    }
  }
}

static void block_liveness_backward(const MsCheckProgram *prog, HirProgram *hir, HirFunc *fn, const HirPlaceIndex *pix,
                                    HirBlock bi, uint64_t *live_places, uint32_t nplaces, bool stamp,
                                    HirOwnStats *stats) {
  const uint32_t nwords = (nplaces + 63u) / 64u;
  uint64_t sk[16] = {0};
  uint64_t *killed = nwords <= 16 ? sk : ms_alloc_zeroed(nwords * sizeof *killed);
  HirBlockData *bb = &fn->blocks.ptr[bi];
  HirTerm *t = &bb->term;
  if (t->kind == HT_CALL || t->kind == HT_GOTO) seed_killed_from_succ(fn, pix, t->target, killed, nplaces);
  if (stamp && t->kind == HT_RETURN) mark_op_if_dead(prog, fn, pix, &t->value, live_places, killed, nplaces, stats);
  if (t->kind == HT_BRANCH || t->kind == HT_SWITCH || t->kind == HT_RETURN || t->kind == HT_CALL) {
    use_op(fn, pix, t->value, live_places, nplaces);
    clear_killed_overlap(fn, pix, t->value.place, killed, nplaces);
  }
  if (t->kind == HT_CALL) {
    kill_place_tree(fn, pix, t->dst, live_places, nplaces);
    if (t->dst != HIR_NO_PLACE && t->dst < nplaces) mark_killed_tree(fn, pix, t->dst, killed);
    const MsCall *call = ms_facts_call(&prog->modules.ptr[fn->module].facts, t->ast);
    const MsMethodEntry *me = (call != NULL && call->callee.kind == MS_REF_METHOD)
                                  ? ms_check_method_at(prog, call->callee.decl.module, call->callee.decl.node) : NULL;
    const bool is_ref_res = me != NULL && ms_ty_result_ref(&prog->types, me->ty);
    const bool dst_by_ref = t->dst < nplaces && (fn->locals.ptr[fn->places.ptr[t->dst].root].flags & HIR_LF_BY_REF) != 0;
    const bool res_take_ok = is_ref_res && t->nargs >= 1 && t->args[0].place < nplaces &&
                             ms_ty_is(&prog->types, fn->places.ptr[t->args[0].place].ty, MS_BUILTIN_Result);
    for (uint32_t i = 0; i < t->nargs; i++) {
      if (stamp && (!dst_by_ref || (i == 0 && res_take_ok))) {
        if (i == 0 && res_take_ok && t->args[0].mode == HIR_BORROW) t->args[0].mode = HIR_COPY;
        mark_op_if_dead(prog, fn, pix, &t->args[i], live_places, killed, nplaces, stats);
      }
      use_op(fn, pix, t->args[i], live_places, nplaces);
      clear_killed_overlap(fn, pix, t->args[i].place, killed, nplaces);
    }
    if (stamp && res_take_ok && t->args[0].mode == HIR_MOVE) promote_dying_result_alias(fn, t, nplaces);
  }
  for (size_t si = bb->stmts.len; si > 0; si--) {
    HirStmt *st = &bb->stmts.ptr[si - 1];
    if (st->kind == HS_ASSIGN) {
      kill_place_tree(fn, pix, st->dst, live_places, nplaces);
      if (st->dst != HIR_NO_PLACE && st->dst < nplaces) mark_killed_tree(fn, pix, st->dst, killed);
      rvalue_step_backward(prog, hir, fn, pix, &st->rvalue, live_places, killed, nplaces, stamp, stats);
    } else if (st->kind == HS_STORAGE_LIVE || st->kind == HS_STORAGE_DEAD) {
      FOR_LOCAL_PLACES(pix, st->local, i) { bs_clr(live_places, i); bs_clr(killed, i); }
    } else if (st->kind == HS_DROP || st->kind == HS_CLOSE) {
      if (st->dst != HIR_NO_PLACE && st->dst < nplaces) {
        bs_set(live_places, st->dst);
        clear_killed_overlap(fn, pix, st->dst, killed, nplaces);
      }
    }
  }
  if (killed != sk) ms_free(killed);
}

/* ---- forward 2-bit place move-state lattice, NLL borrows, & direct drop elaboration ---- */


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
                 fn->places.ptr[s.dst].proj_len == 0 && ty_needs_drop(prog, fn->places.ptr[s.rvalue.a.place].ty) &&
                 (fn->locals.ptr[fn->places.ptr[s.dst].root].flags & (HIR_LF_TEMP | HIR_LF_VAR)) == 0) {
        active_borrow_list_push(sites, (ActiveBorrow){
            .holder = fn->places.ptr[s.dst].root, .target = s.rvalue.a.place, .bb = bi, .stmt_idx = si,
            .is_var = false, .pos = s.pos, .ast = s.ast});
      }
    }
  }
}

static bool op_uses_local(const HirFunc *fn, HirOperand op, HirLocal loc) {
  return op.place != HIR_NO_PLACE && op.place < fn->places.len && fn->places.ptr[op.place].root == loc;
}

static bool local_live_from(const HirFunc *fn, const HirPlaceIndex *pix, HirBlock bi, uint32_t from_si, HirLocal loc,
                            const uint64_t *live_out_bi, uint32_t nplaces) {
  FOR_LOCAL_PLACES(pix, loc, p) {
    if (bs_get(live_out_bi, p)) return true;
  }
  const HirBlockData *bb = &fn->blocks.ptr[bi];
  for (uint32_t si = from_si; si < (uint32_t)bb->stmts.len; si++) {
    const HirStmt s = bb->stmts.ptr[si];
    if (s.kind == HS_ASSIGN) {
      if (op_uses_local(fn, s.rvalue.a, loc) || op_uses_local(fn, s.rvalue.b, loc)) return true;
      for (uint32_t i = 0; i < s.rvalue.nargs; i++) {
        if (op_uses_local(fn, s.rvalue.args[i], loc)) return true;
      }
      if (s.dst < nplaces && fn->places.ptr[s.dst].root == loc && fn->places.ptr[s.dst].proj_len == 0) return false;
    } else if (s.kind == HS_STORAGE_DEAD && s.local == loc) {
      return false;
    }
  }
  const HirTerm *t = &bb->term;
  if (op_uses_local(fn, t->value, loc)) return true;
  for (uint32_t i = 0; i < t->nargs; i++) {
    if (op_uses_local(fn, t->args[i], loc)) return true;
  }
  return false;
}

static bool local_used_or_written_from(const HirFunc *fn, const HirPlaceIndex *pix, HirBlock bi, uint32_t from_si,
                                       HirLocal loc, const uint64_t *live_out_bi, uint32_t nplaces) {
  if (local_live_from(fn, pix, bi, from_si, loc, live_out_bi, nplaces)) return true;
  HirBlock cur = bi;
  uint32_t start = from_si;
  for (size_t hops = 0; hops < fn->blocks.len && cur < fn->blocks.len; hops++) {
    const HirBlockData *bb = &fn->blocks.ptr[cur];
    for (uint32_t si = start; si < (uint32_t)bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < nplaces && fn->places.ptr[s.dst].root == loc) return true;
      if (s.kind == HS_STORAGE_DEAD && s.local == loc) return false;
    }
    if ((bb->term.kind == HT_CALL || bb->term.kind == HT_GOTO) && bb->term.target != cur &&
        bb->term.target < fn->blocks.len) {
      cur = bb->term.target;
      start = 0;
    } else {
      break;
    }
  }
  return false;
}

static void check_borrow_conflict(const HirFunc *fn, const HirPlaceIndex *pix, const ActiveBorrowList *sites,
                                  const uint64_t *cur_borrows, HirBlock bi, uint32_t si, const uint64_t *live_out_bi,
                                  uint32_t nplaces, HirPlaceId pid, bool is_var_borrow, MsPos pos, MsNode ast,
                                  HirOwnStats *stats, HirDiagList *diags) {
  if (cur_borrows == NULL) return;
  for (uint32_t i = 0; i < (uint32_t)sites->len; i++) {
    if (!bs_get(cur_borrows, i)) continue;
    const ActiveBorrow b = sites->ptr[i];
    if (!hir_place_overlaps(fn, pid, b.target)) continue;
    if (!local_live_from(fn, pix, bi, si, b.holder, live_out_bi, nplaces)) continue;
    if (stats != NULL) stats->borrow_errors++;
    record_diag(diags, is_var_borrow ? HDIAG_BORROW_CONFLICT : HDIAG_MUTATE_WHILE_BORROWED,
                fn->module, pos, ast, pid, b.pos, b.ast);
    return;
  }
}

static void consume_op(const MsCheckProgram *prog, const HirFunc *fn, const HirPlaceIndex *pix, HirOperand op,
                       uint8_t *st, uint32_t nplaces, HirStmtList *out, HirLocal *flags, const ActiveBorrowList *sites,
                       const uint64_t *cur_borrows, HirBlock bi, uint32_t si, const uint64_t *live_out_bi, bool emit,
                       MsPos pos, HirOwnStats *stats, HirDiagList *diags) {
  if (op.place == HIR_NO_PLACE || op.place >= nplaces) return;
  if (op.mode != HIR_MOVE) {
    if (emit && st[op.place] == HSTATE_MOVED) {
      if (stats != NULL) stats->move_errors++;
      record_diag(diags, HDIAG_USE_AFTER_MOVE, fn->module, pos, op.ast, op.place, (MsPos){0}, 0);
    }
    return;
  }
  const HirPlace p = fn->places.ptr[op.place];
  if (!ty_needs_drop(prog, p.ty)) return;
  if (emit) {
    bool partial = false;
    FOR_LOCAL_PLACES(pix, p.root, i) {
      if (hir_place_is_strict_ancestor(fn, op.place, i) && (st[i] == HSTATE_MOVED || st[i] == HSTATE_MAYBE)) {
        partial = true;
        break;
      }
    }
    if (partial) {
      if (stats != NULL) stats->move_errors++;
      record_diag(diags, HDIAG_PARTIAL_MOVE, fn->module, pos, op.ast, op.place, (MsPos){0}, 0);
    } else if (st[op.place] == HSTATE_MOVED || st[op.place] == HSTATE_MAYBE) {
      if (stats != NULL) stats->move_errors++;
      record_diag(diags, HDIAG_USE_AFTER_MOVE, fn->module, pos, op.ast, op.place, (MsPos){0}, 0);
    }
    check_borrow_conflict(fn, pix, sites, cur_borrows, bi, si, live_out_bi, nplaces, op.place, false, pos, op.ast,
                          stats, diags);
  }
  /* A chain of single-field case unwraps (e.g. Result[T?].ok.some) consumes the entire root value. */
  bool whole_case_move = p.proj_len >= 2 && (p.proj_len % 2u) == 0;
  MsTy cur_ty = fn->locals.ptr[p.root].ty;
  for (uint32_t k = 0; whole_case_move && k < p.proj_len; k += 2) {
    const HirProj cp = fn->projs.ptr[p.proj_at + k];
    const HirProj fp = fn->projs.ptr[p.proj_at + k + 1];
    if (cp.kind != HP_CASE || fp.kind != HP_FIELD) {
      whole_case_move = false;
    } else if (ms_ty_is(&prog->types, cur_ty, MS_BUILTIN_Nullable)) {
      cur_ty = ms_ty_unwrap_nullable(&prog->types, cur_ty);
    } else if (ms_ty_is(&prog->types, cur_ty, MS_BUILTIN_Result)) {
      cur_ty = cp.idx == 0 ? ms_ty_unwrap_result(&prog->types, cur_ty) : MS_TY_NONE;
    } else {
      const MsDef *def = ms_check_def_of(prog, cur_ty);
      if (def != NULL && cp.idx < def->cases.len && def->cases.ptr[cp.idx].fields.len == 1) {
        cur_ty = def->cases.ptr[cp.idx].fields.ptr[0].ty;
      } else {
        whole_case_move = false;
      }
    }
  }
  st[op.place] = HSTATE_MOVED;
  FOR_LOCAL_PLACES(pix, p.root, i) {
    if (hir_place_is_strict_ancestor(fn, op.place, i)) {
      st[i] = HSTATE_MOVED;
      if (emit && flags[i] != HIR_NO_LOCAL) {
        hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = false, .ast = op.ast, .pos = pos, .local = flags[i]});
      }
    } else if (hir_place_is_strict_ancestor(fn, i, op.place)) {
      if (whole_case_move && fn->places.ptr[i].proj_len == 0) {
        st[i] = HSTATE_MOVED;
        if (emit && flags[i] != HIR_NO_LOCAL) {
          hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = false, .ast = op.ast, .pos = pos, .local = flags[i]});
        }
      } else if (st[i] == HSTATE_LIVE) {
        st[i] = HSTATE_MAYBE;
        if (p.root < pix->nlocals) pix->proj_moved[p.root] = 1;
      }
    }
  }
  if (emit && flags[op.place] != HIR_NO_LOCAL) {
    hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = false, .ast = op.ast, .pos = pos, .local = flags[op.place]});
  }
}

static void expire_dead_borrows(const ActiveBorrowList *sites, uint64_t *cur_borrows, HirLocal dead_local) {
  if (cur_borrows == NULL) return;
  for (uint32_t i = 0; i < (uint32_t)sites->len; i++) {
    if (sites->ptr[i].holder == dead_local) bs_clr(cur_borrows, i);
  }
}

static void activate_borrow_at(const ActiveBorrowList *sites, uint64_t *cur_borrows, HirBlock bi, uint32_t si) {
  if (cur_borrows == NULL) return;
  for (uint32_t i = 0; i < (uint32_t)sites->len; i++) {
    if (sites->ptr[i].bb == bi && sites->ptr[i].stmt_idx == si) bs_set(cur_borrows, i);
  }
}

static void transfer_block(const MsCheckProgram *prog, HirProgram *hir, HirFunc *fn, const HirPlaceIndex *pix,
                           HirBlock bi, uint8_t *st, uint32_t nplaces, HirLocal *flags, const ActiveBorrowList *sites,
                           uint64_t *cur_borrows, const uint64_t *live_out_bi, ParkedCloseList *parked, bool emit,
                           HirOwnStats *stats, HirDiagList *diags) {
  HirBlockData *bb = &fn->blocks.ptr[bi];
  const HirPlaceId sw_scrut = find_switch_arm_scrutinee(prog, fn, bi, nplaces);
  const HirLocal sw_root = sw_scrut < nplaces ? fn->places.ptr[sw_scrut].root : HIR_NO_LOCAL;
  uint32_t sw_bind_end = 0;
  if (sw_scrut != HIR_NO_PLACE) {
    while (sw_bind_end < (uint32_t)bb->stmts.len) {
      const HirStmt bs = bb->stmts.ptr[sw_bind_end];
      if (bs.kind == HS_STORAGE_LIVE) { sw_bind_end++; continue; }
      if (bs.kind == HS_ASSIGN && bs.rvalue.kind == HRV_USE && bs.rvalue.a.place < nplaces &&
          fn->places.ptr[bs.rvalue.a.place].root == sw_root && fn->places.ptr[bs.rvalue.a.place].proj_len > 0) {
        sw_bind_end++;
        continue;
      }
      break;
    }
  }
  HirStmtList out = {0};
  for (uint32_t si = 0; si <= (uint32_t)bb->stmts.len; si++) {
    if (sw_scrut != HIR_NO_PLACE && si == sw_bind_end && st[sw_scrut] == HSTATE_LIVE &&
        !local_used_or_written_from(fn, pix, bi, sw_bind_end, sw_root, live_out_bi, nplaces)) {
      if (emit) {
        const MsPos dpos = si < bb->stmts.len ? bb->stmts.ptr[si].pos : bb->term.pos;
        const MsNode dast = si < bb->stmts.len ? bb->stmts.ptr[si].ast : bb->term.ast;
        hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = dast, .pos = dpos, .dst = sw_scrut, .local = HIR_NO_LOCAL});
        if (stats != NULL) stats->drops_inserted++;
      }
      FOR_LOCAL_PLACES(pix, sw_root, j) {
        st[j] = HSTATE_MOVED;
        if (emit && flags[j] != HIR_NO_LOCAL) {
          hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = false, .local = flags[j]});
        }
      }
    }
    if (si == (uint32_t)bb->stmts.len) break;
    const HirStmt s = bb->stmts.ptr[si];
    if (s.kind == HS_STORAGE_LIVE) {
      FOR_LOCAL_PLACES(pix, s.local, i) {
        st[i] = HSTATE_UNINIT;
        if (emit && flags[i] != HIR_NO_LOCAL) {
          hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .ast = s.ast, .pos = s.pos, .local = flags[i], .flag_val = false});
        }
      }
      if (emit) hir_stmt_list_push(&out, s);
      continue;
    }
    if (s.kind == HS_ASSIGN) {
      if (s.rvalue.kind == HRV_ADDR_OF) {
        if (emit && s.rvalue.a.place != HIR_NO_PLACE && s.rvalue.flag) {
          check_borrow_conflict(fn, pix, sites, cur_borrows, bi, si, live_out_bi, nplaces,
                                s.rvalue.a.place, true, s.pos, s.ast, stats, diags);
        }
      } else if (s.rvalue.kind == HRV_MAKE_CLOSURE && hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
        for (size_t k = 0; k < child->captures.len; k++) {
          const HirCapture cap = child->captures.ptr[k];
          if (!cap.moves || cap.outer_local >= pix->nlocals) continue;
          const HirPlaceId rp = pix->root[cap.outer_local];
          if (rp != HIR_NO_PLACE) {
            consume_op(prog, fn, pix, (HirOperand){.place = rp, .mode = HIR_MOVE, .ast = s.ast}, st, nplaces, &out,
                       flags, sites, cur_borrows, bi, si, live_out_bi, emit, s.pos, stats, diags);
          }
        }
      } else {
        consume_op(prog, fn, pix, s.rvalue.a, st, nplaces, &out, flags, sites, cur_borrows, bi, si, live_out_bi, emit, s.pos, stats, diags);
        consume_op(prog, fn, pix, s.rvalue.b, st, nplaces, &out, flags, sites, cur_borrows, bi, si, live_out_bi, emit, s.pos, stats, diags);
        for (uint32_t i = 0; i < s.rvalue.nargs; i++) {
          consume_op(prog, fn, pix, s.rvalue.args[i], st, nplaces, &out, flags, sites, cur_borrows, bi, si, live_out_bi, emit, s.pos, stats, diags);
        }
      }
      if (s.dst < nplaces && !(s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag)) {
        const HirLocal droot = fn->places.ptr[s.dst].root;
        HirPlaceId replaced_old = HIR_NO_PLACE;
        if (emit) {
          check_borrow_conflict(fn, pix, sites, cur_borrows, bi, si, live_out_bi, nplaces,
                                s.dst, false, s.pos, s.ast, stats, diags);
          if (ty_needs_drop(prog, fn->places.ptr[s.dst].ty)) {
            const bool can_park = parked != NULL &&
                                  (fn->locals.ptr[droot].flags & (HIR_LF_TEMP | HIR_LF_PARAM)) == 0 &&
                                  ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, fn->places.ptr[s.dst].ty);
            if (st[s.dst] == HSTATE_LIVE) {
              if (can_park) {
                const HirPlace dp = fn->places.ptr[s.dst];
                if (dp.proj_len > 0) {
                  park_place(fn, s.dst, parked, &out, s.pos, s.ast);
                } else {
                  const HirLocal old_loc = (HirLocal)fn->locals.len;
                  hir_local_list_push(&fn->locals, (HirLocalInfo){.ty = dp.ty, .pos = s.pos, .ast = s.ast, .check_local = UINT32_MAX, .flags = HIR_LF_TEMP});
                  replaced_old = hir_place_intern(fn, old_loc, NULL, 0, dp.ty);
                  hir_stmt_list_push(&out, (HirStmt){.kind = HS_ASSIGN, .ast = s.ast, .pos = s.pos, .dst = replaced_old,
                                                     .rvalue = (HirRvalue){.kind = HRV_USE, .ty = dp.ty, .a = (HirOperand){.place = s.dst, .mode = HIR_MOVE, .ast = s.ast}}});
                }
              } else {
                hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos, .dst = s.dst, .local = HIR_NO_LOCAL});
              }
              if (stats != NULL) stats->drops_inserted++;
            } else if (st[s.dst] == HSTATE_MAYBE) {
              bool had_partial = false;
              FOR_LOCAL_PLACES(pix, droot, i) {
                if (hir_place_is_strict_ancestor(fn, s.dst, i) && (st[i] == HSTATE_MOVED || st[i] == HSTATE_MAYBE)) {
                  had_partial = true;
                  break;
                }
              }
              if (had_partial) {
                emit_partial_drops(prog, fn, s.dst, st, flags, nplaces, can_park ? parked : NULL, &out, s.pos, s.ast, stats);
              } else {
                const HirLocal fid = ensure_drop_flag(fn, flags, s.dst, stats);
                hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos, .dst = s.dst, .local = fid});
                if (stats != NULL) stats->drops_inserted++;
              }
            }
          }
        }
        if (s.rvalue.kind == HRV_USE && s.rvalue.a.mode == HIR_COPY && s.rvalue.a.place < nplaces &&
            fn->places.ptr[s.rvalue.a.place].proj_len > 0 && fn->places.ptr[s.dst].proj_len == 0 &&
            ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, fn->places.ptr[s.dst].ty)) {
          fn->locals.ptr[droot].flags |= HIR_LF_ALIAS;
        }
        const uint8_t prev_dst = st[s.dst];
        st[s.dst] = HSTATE_LIVE;
        FOR_LOCAL_PLACES(pix, droot, i) {
          if (hir_place_is_strict_ancestor(fn, s.dst, i)) st[i] = HSTATE_LIVE;
        }
        if (prev_dst == HSTATE_MOVED && fn->places.ptr[s.dst].proj_len > 0) {
          FOR_LOCAL_PLACES(pix, droot, anc) {
            if (st[anc] != HSTATE_MAYBE || !hir_place_is_strict_ancestor(fn, anc, s.dst)) continue;
            bool all_live = true;
            FOR_LOCAL_PLACES(pix, droot, d) {
              if (hir_place_is_strict_ancestor(fn, anc, d) && st[d] != HSTATE_LIVE) { all_live = false; break; }
            }
            if (all_live) {
              st[anc] = HSTATE_LIVE;
              if (emit && flags[anc] != HIR_NO_LOCAL) {
                hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = true, .ast = s.ast, .pos = s.pos, .local = flags[anc]});
              }
            }
          }
        }
        activate_borrow_at(sites, cur_borrows, bi, si);
        if (emit) {
          hir_stmt_list_push(&out, s);
          if (flags[s.dst] != HIR_NO_LOCAL) {
            hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = true, .ast = s.ast, .pos = s.pos, .local = flags[s.dst]});
          }
          FOR_LOCAL_PLACES(pix, droot, i) {
            if (hir_place_is_strict_ancestor(fn, s.dst, i) && flags[i] != HIR_NO_LOCAL) {
              hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = true, .ast = s.ast, .pos = s.pos, .local = flags[i]});
            }
          }
          if (replaced_old != HIR_NO_PLACE) {
            hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos, .dst = replaced_old, .local = HIR_NO_LOCAL});
          }
        }
        if (s.rvalue.kind == HRV_USE && s.rvalue.a.mode == HIR_MOVE && s.rvalue.a.place < nplaces) {
          const HirPlace mp = fn->places.ptr[s.rvalue.a.place];
          if (mp.proj_len > 0 && (fn->locals.ptr[mp.root].flags & HIR_LF_TEMP) == 0 &&
              !local_used_or_written_from(fn, pix, bi, si + 1, mp.root, live_out_bi, nplaces)) {
            const HirPlaceId rp = mp.root < pix->nlocals ? pix->root[mp.root] : HIR_NO_PLACE;
            if (rp != HIR_NO_PLACE && st[rp] == HSTATE_MAYBE) {
              if (emit) emit_partial_drops(prog, fn, rp, st, flags, nplaces, NULL, &out, s.pos, s.ast, stats);
              FOR_LOCAL_PLACES(pix, mp.root, j) {
                st[j] = HSTATE_MOVED;
                if (emit && flags[j] != HIR_NO_LOCAL) {
                  hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = false, .ast = s.ast, .pos = s.pos, .local = flags[j]});
                }
              }
            }
          }
        }
        continue;
      }
      activate_borrow_at(sites, cur_borrows, bi, si);
      if (emit) hir_stmt_list_push(&out, s);
      continue;
    }
    if (s.kind == HS_STORAGE_DEAD) {
      expire_dead_borrows(sites, cur_borrows, s.local);
      bool partial_dead = false;
      if (emit) {
        for (size_t pk = parked != NULL ? parked->len : 0; pk > 0; pk--) {
          const ParkedClose pc = parked->ptr[pk - 1];
          if (pc.owner != s.local) continue;
          hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos, .dst = pc.place, .local = pc.flag});
          hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .ast = s.ast, .pos = s.pos, .local = pc.flag, .flag_val = false});
        }
        const HirPlaceId root_pid = s.local < pix->nlocals ? pix->root[s.local] : HIR_NO_PLACE;
        if (root_pid != HIR_NO_PLACE && (fn->locals.ptr[s.local].flags & HIR_LF_ALIAS) == 0 &&
            (ty_needs_drop(prog, fn->locals.ptr[s.local].ty) ||
             (fn->locals.ptr[s.local].ty == MS_TY_NONE && (fn->locals.ptr[s.local].flags & HIR_LF_VAR) != 0))) {
          if (st[root_pid] == HSTATE_LIVE) {
            hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos, .dst = root_pid, .local = HIR_NO_LOCAL});
            if (stats != NULL) stats->drops_inserted++;
          } else if (st[root_pid] == HSTATE_MAYBE) {
            bool had_partial = false;
            if (s.local < pix->nlocals && pix->proj_moved[s.local] != 0) {
              FOR_LOCAL_PLACES(pix, s.local, i) {
                if (hir_place_is_strict_ancestor(fn, root_pid, i) && (st[i] == HSTATE_MOVED || st[i] == HSTATE_MAYBE)) {
                  had_partial = true;
                  break;
                }
              }
            }
            if (had_partial) {
              partial_dead = true;
              emit_partial_drops(prog, fn, root_pid, st, flags, nplaces, NULL, &out, s.pos, s.ast, stats);
            } else {
              const HirLocal fid = ensure_drop_flag(fn, flags, root_pid, stats);
              hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos, .dst = root_pid, .local = fid});
              hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .ast = s.ast, .pos = s.pos, .local = fid, .flag_val = false});
              if (stats != NULL) stats->drops_inserted++;
            }
          } else if (st[root_pid] == HSTATE_MOVED) {
            FOR_LOCAL_PLACES(pix, s.local, i) {
              if (hir_place_is_strict_ancestor(fn, root_pid, i) && st[i] == HSTATE_MOVED) {
                partial_dead = true;
                break;
              }
            }
          }
        }
      }
      FOR_LOCAL_PLACES(pix, s.local, i) st[i] = HSTATE_UNINIT;
      if (emit) {
        HirStmt dead_s = s;
        dead_s.flag_val = partial_dead;
        hir_stmt_list_push(&out, dead_s);
      }
      continue;
    }
    if (emit) hir_stmt_list_push(&out, s);
  }
  const HirTerm *t = &bb->term;
  const uint32_t end_si = (uint32_t)bb->stmts.len;
  if (t->kind == HT_RETURN) {
    consume_op(prog, fn, pix, t->value, st, nplaces, &out, flags, sites, cur_borrows, bi, end_si, live_out_bi, emit, t->pos, stats, diags);
  } else if (t->kind == HT_CALL) {
    for (uint32_t i = 0; i < t->nargs; i++) {
      consume_op(prog, fn, pix, t->args[i], st, nplaces, &out, flags, sites, cur_borrows, bi, end_si, live_out_bi, emit, t->pos, stats, diags);
    }
    if (emit && hir != NULL) {
      uint32_t nd = 0;
      for (uint32_t i = nplaces; i > 0; i--) {
        const HirPlace p = fn->places.ptr[i - 1];
        if (p.proj_len != 0 || st[i - 1] != HSTATE_LIVE) continue;
        if ((fn->locals.ptr[p.root].flags & (HIR_LF_ALIAS | HIR_LF_FLAG | HIR_LF_INT)) != 0) continue;
        if (!ty_needs_drop(prog, p.ty) || ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, p.ty)) continue;
        nd++;
      }
      if (nd > 0) {
        HirLocal *ud = MS_ARENA_NEW_ARRAY(&hir->arena, HirLocal, nd);
        uint32_t at = 0;
        for (uint32_t i = nplaces; i > 0; i--) {
          const HirPlace p = fn->places.ptr[i - 1];
          if (p.proj_len != 0 || st[i - 1] != HSTATE_LIVE) continue;
          if ((fn->locals.ptr[p.root].flags & (HIR_LF_ALIAS | HIR_LF_FLAG | HIR_LF_INT)) != 0) continue;
          if (!ty_needs_drop(prog, p.ty) || ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, p.ty)) continue;
          ud[at++] = p.root;
        }
        bb->term.unwind_drops = ud;
        bb->term.nunwind_drops = nd;
      }
    }
    if (t->dst != HIR_NO_PLACE && t->dst < nplaces) {
      st[t->dst] = HSTATE_LIVE;
      if (emit && flags[t->dst] != HIR_NO_LOCAL) {
        hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .pos = t->pos, .local = flags[t->dst], .flag_val = true});
      }
      FOR_LOCAL_PLACES(pix, fn->places.ptr[t->dst].root, i) {
        if (hir_place_is_strict_ancestor(fn, t->dst, i)) st[i] = HSTATE_LIVE;
      }
    }
  }
  if (emit) {
    hir_stmt_list_free(&bb->stmts);
    bb->stmts = out;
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
  const uint32_t nwords = (nplaces + 63u) / 64u + 1u;
  HirPlaceIndex pix = place_index_build(fn, nplaces);

  HirBlock *rpo = ms_alloc(nb * sizeof *rpo);
  const uint32_t nrpo = compute_rpo(fn, rpo);

  /* Pass 1: Place-level backward liveness fixpoint. */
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
      block_liveness_backward(prog, hir, fn, &pix, bi, scratch, nplaces, false, NULL);
      for (uint32_t w = 0; w < nwords; w++) {
        if (scratch[w] != li[w]) { li[w] = scratch[w]; changed = true; }
      }
    }
  }
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirBlock bi = rpo[ri];
    for (uint32_t w = 0; w < nwords; w++) scratch[w] = live_out[(size_t)bi * nwords + w];
    block_liveness_backward(prog, hir, fn, &pix, bi, scratch, nplaces, true, stats);
  }
  ms_free(scratch);

  /* Pass 2: Forward 2-bit place move-state + active borrow-set CFG fixpoint. */
  ActiveBorrowList borrow_sites = {0};
  collect_borrow_sites(prog, fn, &pix, &borrow_sites);
  const uint32_t bwords = borrow_sites.len > 0 ? (uint32_t)((borrow_sites.len + 63) / 64) : 0u;
  uint64_t *in_borrows = bwords > 0 ? ms_alloc_zeroed((size_t)nb * bwords * sizeof *in_borrows) : NULL;
  uint64_t *cur_borrows = bwords > 0 ? ms_alloc_zeroed((size_t)bwords * sizeof *cur_borrows) : NULL;
  uint8_t *in_st = ms_alloc_zeroed((size_t)nb * (nplaces + 1));
  uint8_t *has_in = ms_alloc_zeroed(nb);
  uint8_t *cur_st = ms_alloc_zeroed(nplaces + 1);
  HirLocal *flags = ms_alloc((nplaces + 1) * sizeof *flags);
  for (uint32_t i = 0; i <= nplaces; i++) flags[i] = HIR_NO_LOCAL;

  has_in[0] = 1;
  for (uint32_t i = 0; i < nplaces; i++) {
    if (fn->places.ptr[i].root < fn->nparams) in_st[i] = HSTATE_LIVE;
  }

  changed = true;
  while (changed) {
    changed = false;
    for (uint32_t ri = 0; ri < nrpo; ri++) {
      const HirBlock bi = rpo[ri];
      if (!has_in[bi]) continue;
      for (uint32_t p = 0; p < nplaces; p++) cur_st[p] = in_st[(size_t)bi * nplaces + p];
      for (uint32_t w = 0; w < bwords; w++) cur_borrows[w] = in_borrows[(size_t)bi * bwords + w];
      transfer_block(prog, hir, fn, &pix, bi, cur_st, nplaces, flags, &borrow_sites, cur_borrows,
                     live_out + (size_t)bi * nwords, NULL, false, NULL, NULL);
      const HirTerm *term = &fn->blocks.ptr[bi].term;
      const uint32_t ns = term_succ_count(term);
      for (uint32_t s = 0; s < ns; s++) {
        const HirBlock sb = term_succ_at(term, s);
        uint8_t *dst_in = in_st + (size_t)sb * nplaces;
        if (!has_in[sb]) {
          has_in[sb] = 1;
          for (uint32_t p = 0; p < nplaces; p++) dst_in[p] = cur_st[p];
          for (uint32_t w = 0; w < bwords; w++) in_borrows[(size_t)sb * bwords + w] = cur_borrows[w];
          changed = true;
        } else {
          for (uint32_t p = 0; p < nplaces; p++) {
            const uint8_t joined = state_join(dst_in[p], cur_st[p]);
            if (joined != dst_in[p]) { dst_in[p] = joined; changed = true; }
          }
          for (uint32_t w = 0; w < bwords; w++) {
            const uint64_t joined = in_borrows[(size_t)sb * bwords + w] | cur_borrows[w];
            if (joined != in_borrows[(size_t)sb * bwords + w]) {
              in_borrows[(size_t)sb * bwords + w] = joined;
              changed = true;
            }
          }
        }
      }
    }
  }

  /* Pass 3: Pre-allocate drop flags for conditionally moved root places, then emit drops/diagnostics. */
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirBlock bi = rpo[ri];
    if (!has_in[bi]) continue;
    for (uint32_t p = 0; p < nplaces; p++) {
      if (in_st[(size_t)bi * nplaces + p] == HSTATE_MAYBE && ty_needs_drop(prog, fn->places.ptr[p].ty)) {
        (void)ensure_drop_flag(fn, flags, p, stats);
      }
    }
  }
  ParkedCloseList parked = {0};
  const uint32_t err_before = (stats != NULL ? stats->move_errors + stats->borrow_errors : 0u);
  const size_t diag_before = diags != NULL ? diags->len : 0u;
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirBlock bi = rpo[ri];
    if (!has_in[bi]) continue;
    for (uint32_t p = 0; p < nplaces; p++) cur_st[p] = in_st[(size_t)bi * nplaces + p];
    for (uint32_t w = 0; w < bwords; w++) cur_borrows[w] = in_borrows[(size_t)bi * bwords + w];
    transfer_block(prog, hir, fn, &pix, bi, cur_st, nplaces, flags, &borrow_sites, cur_borrows,
                   live_out + (size_t)bi * nwords, &parked, true, stats, diags);
  }
  const uint32_t err_after = (stats != NULL ? stats->move_errors + stats->borrow_errors : 0u);
  const size_t diag_after = diags != NULL ? diags->len : 0u;
  HirStmtList init_flags = {0};
  for (uint32_t p = 0; p < nplaces; p++) {
    if (flags[p] != HIR_NO_LOCAL) {
      const bool param_live = fn->places.ptr[p].root < fn->nparams;
      hir_stmt_list_push(&init_flags, (HirStmt){.kind = HS_SET_FLAG, .flag_val = param_live, .local = flags[p]});
    }
  }
  for (size_t pk = 0; pk < parked.len; pk++) {
    hir_stmt_list_push(&init_flags, (HirStmt){.kind = HS_SET_FLAG, .flag_val = false, .local = parked.ptr[pk].flag});
  }
  parked_close_list_free(&parked);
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
  ms_free(cur_borrows);
  ms_free(in_borrows);
  active_borrow_list_free(&borrow_sites);
  ms_free(live_out);
  ms_free(live_in);
  ms_free(rpo);
  place_index_free(&pix);
  return err_after == err_before && diag_after == diag_before;
}

bool ms_hir_own_program(const MsCheckProgram *prog, HirProgram *hir, HirOwnStats *stats, HirDiagList *diags) {
  if (hir == NULL) return true;
  bool ok = true;
  for (size_t i = 0; i < hir->funcs.len; i++) {
    if (!hir_own_func_in(prog, hir, &hir->funcs.ptr[i], stats, diags)) ok = false;
  }
  return ok;
}
