/* compiler/hir/hir_own.c: single CFG backward liveness, field-sensitive move/borrow dataflow, and direct drop elaboration. */
#include "compiler/hir/hir.h"
#include "base/alloc.h"

/* ---- drop & type queries ---- */

static bool def_has_cleanup_method(const MsCheckProgram *prog, const MsDef *def) {
  for (size_t i = 0; i < prog->methods.len; i++) {
    const MsMethodEntry *e = &prog->methods.ptr[i];
    if (ms_check_def_of(prog, e->receiver) != def) continue;
    const MsSpan name = ms_names_span(prog->names, e->name);
    if (ms_span_equal(name, ms_span_of_text("drop")) || ms_span_equal(name, ms_span_of_text("close"))) return true;
  }
  return false;
}

static bool ty_needs_drop_depth(const MsCheckProgram *prog, MsTy ty, uint32_t depth) {
  if (prog == NULL || ty == MS_TY_NONE) return false;
  const MsTyTable *t = &prog->types;
  const MsTyKind k = ms_ty_kind(t, ty);
  if (k == MS_TY_PRIMITIVE) {
    const MsBuiltin b = ms_ty_builtin(t, ty);
    return b == MS_BUILTIN_String || b == MS_BUILTIN_Bytes;
  }
  if (k == MS_TY_INVALID) return false;
  if (ms_ty_is(t, ty, MS_BUILTIN_Ref) || ms_ty_is(t, ty, MS_BUILTIN_Ptr) || ms_ty_is(t, ty, MS_BUILTIN_ConstPtr) || ms_ty_is(t, ty, MS_BUILTIN_Simd)) return false;
  if (depth > 8) return true;
  if (ms_ty_is(t, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(t, ty) > 0) return ty_needs_drop_depth(prog, ms_ty_args(t, ty)[0], depth + 1);
  if (k == MS_TY_ALTERNATIVE) {
    const MsDef *def = ms_check_def_of(prog, ty);
    if (def != NULL) {
      if (def_has_cleanup_method(prog, def)) return true;
      for (size_t i = 0; i < def->cases.len; i++) {
        for (size_t f = 0; f < def->cases.ptr[i].fields.len; f++) {
          if (ty_needs_drop_depth(prog, def->cases.ptr[i].fields.ptr[f].ty, depth + 1)) return true;
        }
      }
      return false;
    }
  }
  if (k == MS_TY_TYPE && ms_ty_builtin(t, ty) == MS_BUILTIN_NONE) {
    const MsDef *def = ms_check_def_of(prog, ty);
    if (def != NULL) {
      if (def_has_cleanup_method(prog, def)) return true;
      for (size_t i = 0; i < def->fields.len; i++) {
        if (ty_needs_drop_depth(prog, def->fields.ptr[i].ty, depth + 1)) return true;
      }
      return false;
    }
  }
  return true;
}

static bool ty_needs_drop(const MsCheckProgram *prog, MsTy ty) { return ty_needs_drop_depth(prog, ty, 0); }

/* ---- cap-free CFG successors & reverse post-order ---- */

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

/* ---- bitset helpers for place-level & local-level liveness ---- */

static inline void bs_set(uint64_t *bs, uint32_t i) { bs[i >> 6] |= UINT64_C(1) << (i & 63); }
static inline void bs_clr(uint64_t *bs, uint32_t i) { bs[i >> 6] &= ~(UINT64_C(1) << (i & 63)); }
static inline bool bs_get(const uint64_t *bs, uint32_t i) { return ((bs[i >> 6] >> (i & 63)) & 1u) != 0; }

static bool any_overlapping_live(const HirFunc *fn, HirPlaceId pid, const uint64_t *live_places, uint32_t nplaces) {
  for (uint32_t i = 0; i < nplaces; i++) {
    if (bs_get(live_places, i) && hir_place_overlaps(fn, pid, i)) return true;
  }
  return false;
}

static void use_op(const HirFunc *fn, HirOperand op, uint64_t *live_places, uint32_t nplaces) {
  if (op.place == HIR_NO_PLACE || op.place >= nplaces) return;
  bs_set(live_places, op.place);
  const HirPlace p = fn->places.ptr[op.place];
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = fn->projs.ptr[p.proj_at + k];
    if (pr.kind == HP_INDEX) {
      for (uint32_t i = 0; i < nplaces; i++) {
        if (fn->places.ptr[i].root == pr.idx && fn->places.ptr[i].proj_len == 0) { bs_set(live_places, i); break; }
      }
    }
  }
}

static void kill_place_tree(const HirFunc *fn, HirPlaceId dst, uint64_t *live_places, uint32_t nplaces) {
  if (dst == HIR_NO_PLACE || dst >= nplaces) return;
  bs_clr(live_places, dst);
  for (uint32_t i = 0; i < nplaces; i++) {
    if (hir_place_is_strict_ancestor(fn, dst, i)) bs_clr(live_places, i);
  }
}

static bool place_can_implicit_move(const HirFunc *fn, HirPlace p) {
  const uint16_t flags = fn->locals.ptr[p.root].flags;
  if ((flags & HIR_LF_ALIAS) != 0) return false;
  if ((flags & HIR_LF_PARAM) != 0 && (flags & HIR_LF_MOVE) == 0 && !((flags & HIR_LF_VAR) != 0 && p.proj_len > 0)) {
    return false;
  }
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const uint8_t pk = fn->projs.ptr[p.proj_at + k].kind;
    if (pk == HP_INDEX || pk == HP_CONST_INDEX || pk == HP_DEREF) return false;
  }
  return true;
}

static void mark_op_if_dead(const MsCheckProgram *prog, const HirFunc *fn, HirOperand *op, const uint64_t *live_places,
                            uint32_t nplaces, HirOwnStats *stats) {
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
  if (!place_can_implicit_move(fn, p)) return;
  if (!any_overlapping_live(fn, op->place, live_places, nplaces)) {
    op->mode = HIR_MOVE;
    if (stats != NULL) stats->moves_marked++;
  }
}

static void rvalue_step_backward(const MsCheckProgram *prog, HirProgram *hir, const HirFunc *fn, HirRvalue *rv,
                                 uint64_t *live_places, uint32_t nplaces, bool stamp, HirOwnStats *stats) {
  if (rv->kind == HRV_ADDR_OF) {
    /* Taking a borrow does not move the borrowed place. */
    use_op(fn, rv->a, live_places, nplaces);
    return;
  }
  if (rv->kind == HRV_MAKE_CLOSURE && hir != NULL && rv->ref_id < hir->funcs.len) {
    HirFunc *child = &hir->funcs.ptr[rv->ref_id];
    const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
    const bool escapes = ms_facts_use(facts, child->node) == MS_USE_MOVE;
    for (size_t k = 0; k < child->captures.len; k++) {
      HirCapture *cap = &child->captures.ptr[k];
      HirPlaceId rp = HIR_NO_PLACE;
      for (uint32_t i = 0; i < nplaces; i++) {
        if (fn->places.ptr[i].root == cap->outer_local && fn->places.ptr[i].proj_len == 0) { rp = i; break; }
      }
      if (rp == HIR_NO_PLACE) continue;
      if (stamp && escapes && place_can_implicit_move(fn, fn->places.ptr[rp]) &&
          !any_overlapping_live(fn, rp, live_places, nplaces)) {
        cap->moves = true;
      }
      bs_set(live_places, rp);
    }
    return;
  }
  if (stamp) {
    if (rv->kind == HRV_USE) mark_op_if_dead(prog, fn, &rv->a, live_places, nplaces, stats);
    if (rv->kind != HRV_MAKE_TEXT) {
      for (uint32_t i = 0; i < rv->nargs; i++) mark_op_if_dead(prog, fn, &rv->args[i], live_places, nplaces, stats);
    }
  }
  use_op(fn, rv->a, live_places, nplaces);
  use_op(fn, rv->b, live_places, nplaces);
  for (uint32_t i = 0; i < rv->nargs; i++) use_op(fn, rv->args[i], live_places, nplaces);
}

static void block_liveness_backward(const MsCheckProgram *prog, HirProgram *hir, HirFunc *fn, HirBlock bi,
                                    uint64_t *live_places, uint32_t nplaces, bool stamp, HirOwnStats *stats) {
  HirBlockData *bb = &fn->blocks.ptr[bi];
  HirTerm *t = &bb->term;
  if (stamp && t->kind == HT_RETURN) mark_op_if_dead(prog, fn, &t->value, live_places, nplaces, stats);
  if (t->kind == HT_BRANCH || t->kind == HT_SWITCH || t->kind == HT_RETURN || t->kind == HT_CALL) {
    use_op(fn, t->value, live_places, nplaces);
  }
  if (t->kind == HT_CALL) {
    kill_place_tree(fn, t->dst, live_places, nplaces);
    const MsCall *call = ms_facts_call(&prog->modules.ptr[fn->module].facts, t->ast);
    const MsMethodEntry *me = (call != NULL && call->callee.kind == MS_REF_METHOD)
                                  ? ms_check_method_at(prog, call->callee.decl.module, call->callee.decl.node)
                                  : NULL;
    const bool is_ref_res = me != NULL && ms_ty_result_ref(&prog->types, me->ty);
    for (uint32_t i = 0; i < t->nargs; i++) {
      if (stamp) {
        if (i == 0 && is_ref_res && t->args[0].mode == HIR_BORROW && t->args[0].place < nplaces &&
            ms_ty_is(&prog->types, fn->places.ptr[t->args[0].place].ty, MS_BUILTIN_Result)) {
          t->args[0].mode = HIR_COPY;
        }
        mark_op_if_dead(prog, fn, &t->args[i], live_places, nplaces, stats);
      }
      use_op(fn, t->args[i], live_places, nplaces);
    }
  }
  for (size_t si = bb->stmts.len; si > 0; si--) {
    HirStmt *st = &bb->stmts.ptr[si - 1];
    if (st->kind == HS_ASSIGN) {
      kill_place_tree(fn, st->dst, live_places, nplaces);
      rvalue_step_backward(prog, hir, fn, &st->rvalue, live_places, nplaces, stamp, stats);
    } else if (st->kind == HS_STORAGE_LIVE || st->kind == HS_STORAGE_DEAD) {
      for (uint32_t i = 0; i < nplaces; i++) {
        if (fn->places.ptr[i].root == st->local) bs_clr(live_places, i);
      }
    } else if (st->kind == HS_DROP || st->kind == HS_CLOSE) {
      if (st->dst != HIR_NO_PLACE && st->dst < nplaces) bs_set(live_places, st->dst);
    }
  }
}

/* ---- forward 2-bit place move-state lattice, NLL borrows, & direct drop elaboration ---- */

enum { HSTATE_UNINIT = 0, HSTATE_LIVE = 1, HSTATE_MOVED = 2, HSTATE_MAYBE = 3 };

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

static HirLocal ensure_drop_flag(HirFunc *fn, HirLocal *flags, HirPlaceId pid, HirOwnStats *stats) {
  if (flags[pid] == HIR_NO_LOCAL) {
    const HirLocal root = fn->places.ptr[pid].root;
    const HirLocal fid = (HirLocal)fn->locals.len;
    hir_local_list_push(&fn->locals, (HirLocalInfo){
        .name = 0, .ty = MS_TY_NONE, .pos = fn->locals.ptr[root].pos, .ast = fn->locals.ptr[root].ast,
        .check_local = UINT32_MAX, .flags = HIR_LF_FLAG});
    flags[pid] = fid;
    if (stats != NULL) stats->flags_allocated++;
  }
  return flags[pid];
}

static void collect_borrow_sites(const MsCheckProgram *prog, const HirFunc *fn, ActiveBorrowList *sites) {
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
                 place_can_implicit_move(fn, fn->places.ptr[s.rvalue.a.place]) &&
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

static bool local_live_from(const HirFunc *fn, HirBlock bi, uint32_t from_si, HirLocal loc,
                            const uint64_t *live_out_bi, uint32_t nplaces) {
  for (uint32_t p = 0; p < nplaces; p++) {
    if (fn->places.ptr[p].root == loc && bs_get(live_out_bi, p)) return true;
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

typedef struct ParkedClose {
  HirLocal owner;
  HirPlaceId place;
  HirLocal flag;
} ParkedClose;
MS_LIST_DEFINE(ParkedCloseList, parked_close_list, ParkedClose)

static bool local_used_or_written_from(const HirFunc *fn, HirBlock bi, uint32_t from_si, HirLocal loc,
                                       const uint64_t *live_out_bi, uint32_t nplaces) {
  if (local_live_from(fn, bi, from_si, loc, live_out_bi, nplaces)) return true;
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

static void park_place(HirFunc *fn, HirPlaceId pid, ParkedCloseList *parked, HirStmtList *out, MsPos pos, MsNode ast) {
  const HirPlace p = fn->places.ptr[pid];
  const HirLocal old_loc = (HirLocal)fn->locals.len;
  hir_local_list_push(&fn->locals, (HirLocalInfo){.ty = p.ty, .pos = pos, .ast = ast, .check_local = UINT32_MAX, .flags = HIR_LF_TEMP});
  const HirPlaceId old_pid = hir_place_intern(fn, old_loc, NULL, 0, p.ty);
  const HirLocal fid = (HirLocal)fn->locals.len;
  hir_local_list_push(&fn->locals, (HirLocalInfo){.ty = MS_TY_NONE, .pos = pos, .ast = ast, .check_local = UINT32_MAX, .flags = HIR_LF_TEMP | HIR_LF_FLAG});
  hir_stmt_list_push(out, (HirStmt){.kind = HS_DROP, .ast = ast, .pos = pos, .dst = old_pid, .local = fid});
  hir_stmt_list_push(out, (HirStmt){.kind = HS_ASSIGN, .ast = ast, .pos = pos, .dst = old_pid,
                                    .rvalue = (HirRvalue){.kind = HRV_USE, .ty = p.ty, .a = (HirOperand){.place = pid, .mode = HIR_MOVE, .ast = ast}}});
  hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .ast = ast, .pos = pos, .local = fid, .flag_val = true});
  parked_close_list_push(parked, (ParkedClose){.owner = p.root, .place = old_pid, .flag = fid});
}

static void check_borrow_conflict(const HirFunc *fn, const ActiveBorrowList *sites, const uint64_t *cur_borrows,
                                  HirBlock bi, uint32_t si, const uint64_t *live_out_bi, uint32_t nplaces,
                                  HirPlaceId pid, bool is_var_borrow, MsPos pos, MsNode ast,
                                  HirOwnStats *stats, HirDiagList *diags) {
  if (cur_borrows == NULL) return;
  for (uint32_t i = 0; i < (uint32_t)sites->len; i++) {
    if (!bs_get(cur_borrows, i)) continue;
    const ActiveBorrow b = sites->ptr[i];
    if (!hir_place_overlaps(fn, pid, b.target)) continue;
    if (!local_live_from(fn, bi, si, b.holder, live_out_bi, nplaces)) continue;
    if (stats != NULL) stats->borrow_errors++;
    record_diag(diags, is_var_borrow ? HDIAG_BORROW_CONFLICT : HDIAG_MUTATE_WHILE_BORROWED,
                fn->module, pos, ast, pid, b.pos, b.ast);
    return;
  }
}

static void consume_op(const MsCheckProgram *prog, const HirFunc *fn, HirOperand op, uint8_t *st, uint32_t nplaces,
                       HirStmtList *out, HirLocal *flags, const ActiveBorrowList *sites, const uint64_t *cur_borrows,
                       HirBlock bi, uint32_t si, const uint64_t *live_out_bi,
                       bool emit, MsPos pos, HirOwnStats *stats, HirDiagList *diags) {
  if (op.place == HIR_NO_PLACE || op.place >= nplaces || op.mode != HIR_MOVE) return;
  const HirPlace p = fn->places.ptr[op.place];
  if (!ty_needs_drop(prog, p.ty)) return;
  if (p.proj_len > 0 && fn->locals.ptr[p.root].ty != MS_TY_NONE &&
      ms_check_closeable((MsCheckProgram *)(uintptr_t)prog, fn->locals.ptr[p.root].ty)) {
    return;
  }
  if (emit) {
    bool partial = false;
    for (uint32_t i = 0; i < nplaces; i++) {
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
    check_borrow_conflict(fn, sites, cur_borrows, bi, si, live_out_bi, nplaces, op.place, false, pos, op.ast, stats, diags);
  }
  bool whole_case_move = false;
  if (p.proj_len == 2 && fn->projs.ptr[p.proj_at].kind == HP_CASE &&
      fn->projs.ptr[p.proj_at + 1].kind == HP_FIELD) {
    const MsTy rty = fn->locals.ptr[p.root].ty;
    if (ms_ty_is(&prog->types, rty, MS_BUILTIN_Nullable) || ms_ty_is(&prog->types, rty, MS_BUILTIN_Result)) {
      whole_case_move = true;
    } else {
      const MsDef *def = ms_check_def_of(prog, rty);
      const uint32_t ci = fn->projs.ptr[p.proj_at].idx;
      if (def != NULL && ci < def->cases.len && def->cases.ptr[ci].fields.len == 1) whole_case_move = true;
    }
  }
  st[op.place] = HSTATE_MOVED;
  for (uint32_t i = 0; i < nplaces; i++) {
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

static void emit_partial_drops(const MsCheckProgram *prog, HirFunc *fn, HirPlaceId pid, const uint8_t *st,
                               HirLocal *flags, uint32_t nplaces, ParkedCloseList *parked, HirStmtList *out,
                               MsPos pos, MsNode ast, HirOwnStats *stats) {
  MsTy ty = fn->places.ptr[pid].ty;
  const MsTy inner = ms_ty_unwrap_nullable(&prog->types, ty);
  if (inner != MS_TY_NONE) ty = inner;
  const MsDef *def = ms_check_def_of(prog, ty);
  if (def == NULL || ms_ty_kind(&prog->types, ty) != MS_TY_TYPE || def->fields.len == 0) return;
  const MsTy *targs = ms_ty_args(&prog->types, ty);
  const size_t ntargs = ms_ty_arg_count(&prog->types, ty);
  for (uint32_t fi = (uint32_t)def->fields.len; fi > 0; fi--) {
    const uint32_t idx = fi - 1;
    MsTy fty = def->fields.ptr[idx].ty;
    if (ntargs > 0 && def->variables.len == ntargs) {
      fty = ms_ty_subst((MsTyTable *)(uintptr_t)&prog->types, fty, def->variables.ptr, targs, ntargs);
    }
    if (!ty_needs_drop(prog, fty)) continue;
    const HirPlace parent = fn->places.ptr[pid];
    HirPlaceId child = HIR_NO_PLACE;
    for (uint32_t j = 0; j < nplaces; j++) {
      const HirPlace c = fn->places.ptr[j];
      if (c.root == parent.root && c.proj_len == parent.proj_len + 1 && hir_place_is_strict_ancestor(fn, pid, j) &&
          fn->projs.ptr[c.proj_at + parent.proj_len].kind == HP_FIELD &&
          fn->projs.ptr[c.proj_at + parent.proj_len].idx == idx) {
        child = j;
        break;
      }
    }
    if (child != HIR_NO_PLACE) {
      if (st[child] == HSTATE_MOVED || st[child] == HSTATE_UNINIT) continue;
      bool child_partial = false;
      for (uint32_t k = 0; k < nplaces; k++) {
        if (hir_place_is_strict_ancestor(fn, child, k) && (st[k] == HSTATE_MOVED || st[k] == HSTATE_MAYBE)) {
          child_partial = true;
          break;
        }
      }
      if (child_partial) {
        emit_partial_drops(prog, fn, child, st, flags, nplaces, parked, out, pos, ast, stats);
        continue;
      }
      if (st[child] == HSTATE_MAYBE && flags != NULL) {
        const HirLocal fid = ensure_drop_flag(fn, flags, child, stats);
        hir_stmt_list_push(out, (HirStmt){.kind = HS_DROP, .ast = ast, .pos = pos, .dst = child, .local = fid});
        hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .ast = ast, .pos = pos, .local = fid, .flag_val = false});
      } else if (parked != NULL && ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, fty)) {
        park_place(fn, child, parked, out, pos, ast);
      } else {
        hir_stmt_list_push(out, (HirStmt){.kind = HS_DROP, .ast = ast, .pos = pos, .dst = child, .local = HIR_NO_LOCAL});
      }
      if (stats != NULL) stats->drops_inserted++;
    } else {
      const uint32_t at = (uint32_t)fn->projs.len;
      for (uint32_t k = 0; k < parent.proj_len; k++) hir_proj_list_push(&fn->projs, fn->projs.ptr[parent.proj_at + k]);
      hir_proj_list_push(&fn->projs, (HirProj){.kind = HP_FIELD, .idx = idx});
      const HirPlaceId synth = (HirPlaceId)fn->places.len;
      hir_place_list_push(&fn->places, (HirPlace){.root = parent.root, .proj_at = at, .proj_len = parent.proj_len + 1, .ty = fty});
      if (parked != NULL && ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, fty)) {
        park_place(fn, synth, parked, out, pos, ast);
      } else {
        hir_stmt_list_push(out, (HirStmt){.kind = HS_DROP, .ast = ast, .pos = pos, .dst = synth, .local = HIR_NO_LOCAL});
      }
      if (stats != NULL) stats->drops_inserted++;
    }
  }
}

static void transfer_block(const MsCheckProgram *prog, const HirProgram *hir, HirFunc *fn, HirBlock bi, uint8_t *st,
                           uint32_t nplaces, HirLocal *flags, const ActiveBorrowList *sites, uint64_t *cur_borrows,
                           const uint64_t *live_out_bi, ParkedCloseList *parked, bool emit, HirOwnStats *stats,
                           HirDiagList *diags) {
  HirBlockData *bb = &fn->blocks.ptr[bi];
  HirStmtList out = {0};
  for (uint32_t si = 0; si < (uint32_t)bb->stmts.len; si++) {
    const HirStmt s = bb->stmts.ptr[si];
    if (s.kind == HS_STORAGE_LIVE) {
      for (uint32_t i = 0; i < nplaces; i++) {
        if (fn->places.ptr[i].root == s.local) {
          st[i] = HSTATE_UNINIT;
          if (emit && flags[i] != HIR_NO_LOCAL) {
            hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .ast = s.ast, .pos = s.pos, .local = flags[i], .flag_val = false});
          }
        }
      }
      if (emit) hir_stmt_list_push(&out, s);
      continue;
    }
    if (s.kind == HS_ASSIGN) {
      if (s.rvalue.kind == HRV_ADDR_OF) {
        if (emit && s.rvalue.a.place != HIR_NO_PLACE && s.rvalue.flag) {
          check_borrow_conflict(fn, sites, cur_borrows, bi, si, live_out_bi, nplaces,
                                s.rvalue.a.place, true, s.pos, s.ast, stats, diags);
        }
      } else if (s.rvalue.kind == HRV_MAKE_CLOSURE && hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
        for (size_t k = 0; k < child->captures.len; k++) {
          const HirCapture cap = child->captures.ptr[k];
          if (!cap.moves) continue;
          for (uint32_t i = 0; i < nplaces; i++) {
            if (fn->places.ptr[i].root == cap.outer_local && fn->places.ptr[i].proj_len == 0) {
              consume_op(prog, fn, (HirOperand){.place = i, .mode = HIR_MOVE, .ast = s.ast}, st, nplaces, &out, flags,
                         sites, cur_borrows, bi, si, live_out_bi, emit, s.pos, stats, diags);
              break;
            }
          }
        }
      } else {
        consume_op(prog, fn, s.rvalue.a, st, nplaces, &out, flags, sites, cur_borrows, bi, si, live_out_bi, emit, s.pos, stats, diags);
        consume_op(prog, fn, s.rvalue.b, st, nplaces, &out, flags, sites, cur_borrows, bi, si, live_out_bi, emit, s.pos, stats, diags);
        for (uint32_t i = 0; i < s.rvalue.nargs; i++) {
          consume_op(prog, fn, s.rvalue.args[i], st, nplaces, &out, flags, sites, cur_borrows, bi, si, live_out_bi, emit, s.pos, stats, diags);
        }
      }
      if (s.dst < nplaces) {
        if (emit) {
          check_borrow_conflict(fn, sites, cur_borrows, bi, si, live_out_bi, nplaces,
                                s.dst, false, s.pos, s.ast, stats, diags);
          if (ty_needs_drop(prog, fn->places.ptr[s.dst].ty)) {
            const bool can_park = parked != NULL &&
                                  (fn->locals.ptr[fn->places.ptr[s.dst].root].flags & (HIR_LF_TEMP | HIR_LF_PARAM)) == 0 &&
                                  ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, fn->places.ptr[s.dst].ty);
            if (st[s.dst] == HSTATE_LIVE) {
              if (can_park) park_place(fn, s.dst, parked, &out, s.pos, s.ast);
              else hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos, .dst = s.dst, .local = HIR_NO_LOCAL});
              if (stats != NULL) stats->drops_inserted++;
            } else if (st[s.dst] == HSTATE_MAYBE) {
              bool had_partial = false;
              for (uint32_t i = 0; i < nplaces; i++) {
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
        st[s.dst] = HSTATE_LIVE;
        for (uint32_t i = 0; i < nplaces; i++) {
          if (hir_place_is_strict_ancestor(fn, s.dst, i)) st[i] = HSTATE_LIVE;
        }
        activate_borrow_at(sites, cur_borrows, bi, si);
        if (emit) {
          hir_stmt_list_push(&out, s);
          if (flags[s.dst] != HIR_NO_LOCAL) {
            hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = true, .ast = s.ast, .pos = s.pos, .local = flags[s.dst]});
          }
          for (uint32_t i = 0; i < nplaces; i++) {
            if (hir_place_is_strict_ancestor(fn, s.dst, i) && flags[i] != HIR_NO_LOCAL) {
              hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = true, .ast = s.ast, .pos = s.pos, .local = flags[i]});
            }
          }
          if (s.rvalue.kind == HRV_USE && s.rvalue.a.mode == HIR_MOVE && s.rvalue.a.place < nplaces) {
            const HirPlace mp = fn->places.ptr[s.rvalue.a.place];
            if (mp.proj_len > 0 && (fn->locals.ptr[mp.root].flags & HIR_LF_TEMP) == 0 &&
                !local_used_or_written_from(fn, bi, si + 1, mp.root, live_out_bi, nplaces)) {
              for (uint32_t i = 0; i < nplaces; i++) {
                if (fn->places.ptr[i].root == mp.root && fn->places.ptr[i].proj_len == 0 && st[i] == HSTATE_MAYBE) {
                  emit_partial_drops(prog, fn, i, st, flags, nplaces, NULL, &out, s.pos, s.ast, stats);
                  for (uint32_t j = 0; j < nplaces; j++) {
                    if (fn->places.ptr[j].root == mp.root) {
                      st[j] = HSTATE_MOVED;
                      if (flags[j] != HIR_NO_LOCAL) {
                        hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .flag_val = false, .ast = s.ast, .pos = s.pos, .local = flags[j]});
                      }
                    }
                  }
                  break;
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
        HirPlaceId root_pid = HIR_NO_PLACE;
        for (uint32_t i = 0; i < nplaces; i++) {
          if (fn->places.ptr[i].root == s.local && fn->places.ptr[i].proj_len == 0) { root_pid = i; break; }
        }
        if (root_pid != HIR_NO_PLACE && (fn->locals.ptr[s.local].flags & HIR_LF_ALIAS) == 0 &&
            ty_needs_drop(prog, fn->locals.ptr[s.local].ty)) {
          if (st[root_pid] == HSTATE_LIVE) {
            hir_stmt_list_push(&out, (HirStmt){.kind = HS_DROP, .ast = s.ast, .pos = s.pos, .dst = root_pid, .local = HIR_NO_LOCAL});
            if (stats != NULL) stats->drops_inserted++;
          } else if (st[root_pid] == HSTATE_MAYBE) {
            bool had_partial = false;
            for (uint32_t i = 0; i < nplaces; i++) {
              if (hir_place_is_strict_ancestor(fn, root_pid, i) && (st[i] == HSTATE_MOVED || st[i] == HSTATE_MAYBE)) {
                had_partial = true;
                break;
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
            for (uint32_t i = 0; i < nplaces; i++) {
              if (hir_place_is_strict_ancestor(fn, root_pid, i) && st[i] == HSTATE_MOVED) {
                partial_dead = true;
                break;
              }
            }
          }
        }
      }
      for (uint32_t i = 0; i < nplaces; i++) {
        if (fn->places.ptr[i].root == s.local) st[i] = HSTATE_UNINIT;
      }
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
    consume_op(prog, fn, t->value, st, nplaces, &out, flags, sites, cur_borrows, bi, end_si, live_out_bi, emit, t->pos, stats, diags);
  } else if (t->kind == HT_CALL) {
    for (uint32_t i = 0; i < t->nargs; i++) {
      consume_op(prog, fn, t->args[i], st, nplaces, &out, flags, sites, cur_borrows, bi, end_si, live_out_bi, emit, t->pos, stats, diags);
    }
    if (t->dst != HIR_NO_PLACE && t->dst < nplaces) {
      st[t->dst] = HSTATE_LIVE;
      if (emit && flags[t->dst] != HIR_NO_LOCAL) {
        hir_stmt_list_push(&out, (HirStmt){.kind = HS_SET_FLAG, .pos = t->pos, .local = flags[t->dst], .flag_val = true});
      }
      for (uint32_t i = 0; i < nplaces; i++) {
        if (hir_place_is_strict_ancestor(fn, t->dst, i)) st[i] = HSTATE_LIVE;
      }
    }
  }
  if (emit) {
    hir_stmt_list_free(&bb->stmts);
    bb->stmts = out;
  }
}

static bool hir_own_func_in(const MsCheckProgram *prog, HirProgram *hir, HirFunc *fn, HirOwnStats *stats,
                            HirDiagList *diags) {
  if (fn == NULL || fn->blocks.len == 0) return true;
  /* Ensure every local has a canonical root place before running place-level dataflow. */
  const uint32_t nloc0 = (uint32_t)fn->locals.len;
  for (uint32_t l = 0; l < nloc0; l++) (void)hir_place_intern(fn, l, NULL, 0, fn->locals.ptr[l].ty);

  const uint32_t nb = (uint32_t)fn->blocks.len;
  const uint32_t nplaces = (uint32_t)fn->places.len;
  const uint32_t nwords = (nplaces + 63u) / 64u + 1u;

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
      block_liveness_backward(prog, hir, fn, bi, scratch, nplaces, false, NULL);
      for (uint32_t w = 0; w < nwords; w++) {
        if (scratch[w] != li[w]) { li[w] = scratch[w]; changed = true; }
      }
    }
  }
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirBlock bi = rpo[ri];
    for (uint32_t w = 0; w < nwords; w++) scratch[w] = live_out[(size_t)bi * nwords + w];
    block_liveness_backward(prog, hir, fn, bi, scratch, nplaces, true, stats);
  }
  ms_free(scratch);

  /* Pass 2: Forward 2-bit place move-state + active borrow-set CFG fixpoint. */
  ActiveBorrowList borrow_sites = {0};
  collect_borrow_sites(prog, fn, &borrow_sites);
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
      transfer_block(prog, hir, fn, bi, cur_st, nplaces, flags, &borrow_sites, cur_borrows,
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
        bool has_child_partial = false;
        for (uint32_t c = 0; c < nplaces; c++) {
          if (hir_place_is_strict_ancestor(fn, p, c) &&
              (in_st[(size_t)bi * nplaces + c] == HSTATE_MOVED || in_st[(size_t)bi * nplaces + c] == HSTATE_MAYBE)) {
            has_child_partial = true;
            break;
          }
        }
        if (!has_child_partial) (void)ensure_drop_flag(fn, flags, p, stats);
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
    transfer_block(prog, hir, fn, bi, cur_st, nplaces, flags, &borrow_sites, cur_borrows,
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
  return err_after == err_before && diag_after == diag_before;
}

bool ms_hir_own_func(const MsCheckProgram *prog, HirFunc *fn, HirOwnStats *stats, HirDiagList *diags) {
  return hir_own_func_in(prog, NULL, fn, stats, diags);
}

bool ms_hir_own_program(const MsCheckProgram *prog, HirProgram *hir, HirOwnStats *stats, HirDiagList *diags) {
  if (hir == NULL) return true;
  bool ok = true;
  for (size_t i = 0; i < hir->funcs.len; i++) {
    if (!hir_own_func_in(prog, hir, &hir->funcs.ptr[i], stats, diags)) ok = false;
  }
  return ok;
}

void ms_hir_program_free(HirProgram *hir) {
  if (hir == NULL) return;
  for (size_t i = 0; i < hir->funcs.len; i++) {
    HirFunc *fn = &hir->funcs.ptr[i];
    for (size_t b = 0; b < fn->blocks.len; b++) hir_stmt_list_free(&fn->blocks.ptr[b].stmts);
    hir_block_list_free(&fn->blocks);
    hir_place_list_free(&fn->places);
    hir_proj_list_free(&fn->projs);
    hir_capture_list_free(&fn->captures);
    hir_local_list_free(&fn->locals);
  }
  hir_func_list_free(&hir->funcs);
  ms_arena_free(&hir->arena);
  ms_free(hir);
}

static void hir_free_cb(void *p) { ms_hir_program_free(p); }

HirProgram *ms_hir_attach(MsCheckProgram *program) {
  if (program == NULL) return NULL;
  if (program->hir != NULL) return program->hir;
  HirProgram *hir = ms_hir_build_program(program);
  (void)ms_hir_own_program(program, hir, NULL, NULL);
  program->hir = hir;
  program->hir_free = hir_free_cb;
  return hir;
}

const HirFunc *ms_hir_find_func(const HirProgram *hir, uint32_t module, MsNode node) {
  if (hir == NULL) return NULL;
  for (size_t i = 0; i < hir->funcs.len; i++) {
    if (hir->funcs.ptr[i].module == module && hir->funcs.ptr[i].node == node) return &hir->funcs.ptr[i];
  }
  return NULL;
}
