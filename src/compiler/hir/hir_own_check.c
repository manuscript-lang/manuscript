/* compiler/hir/hir_own_check.c: HIR ownership, borrow-escape, mutability, and freeze diagnostics. */
#include "compiler/hir/hir_internal.h"
#include "base/alloc.h"
#include "compiler/check/properties.h"
#include <string.h>

static void own_reportf(MsCheckProgram *prog, uint32_t mod, MsPos pos, const char *fmt, ...) {
  MsStrBuild text = ms_strbuild_new();
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(prog, &text, NULL, fmt, &ap);
  va_end(ap);
  ms_check_report(prog, mod, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}
#define is_look_or_ref hir_is_look_or_ref
#define is_copy_ty hir_is_copy_ty
typedef struct OwnState {
  uint8_t *borrowed, *carries, *orig_temp, *orig_imm, *is_const_lit;
  uint64_t *orig_params;
  HirLocal *orig_local, *orig_imm_loc;
  uint32_t *scope_depth, *orig_scope;
} OwnState;
static void own_state_free(OwnState *st) {
  ms_free(st->borrowed); ms_free(st->carries); ms_free(st->orig_temp); ms_free(st->orig_imm); ms_free(st->is_const_lit);
  ms_free(st->orig_params); ms_free(st->orig_local); ms_free(st->orig_imm_loc); ms_free(st->scope_depth); ms_free(st->orig_scope);
}
static bool merge_origin(MsCheckProgram *prog, OwnState *st, const HirFunc *fn, HirLocal dst, HirLocal src,
                         bool include_src_as_origin) {
  bool chg = false;
  if (include_src_as_origin) {
    if (!st->carries[dst]) { st->carries[dst] = 1; chg = true; }
    const uint16_t sf = fn->locals.ptr[src].flags;
    if (src < fn->nparams) {
      if (src < 60 && (st->orig_params[dst] & (UINT64_C(1) << src)) == 0) {
        st->orig_params[dst] |= UINT64_C(1) << src;
        chg = true;
      }
      if ((sf & HIR_LF_VAR) == 0 && !st->orig_imm[dst]) {
        st->orig_imm[dst] = 1;
        if (st->orig_imm_loc[dst] == HIR_NO_LOCAL) st->orig_imm_loc[dst] = src;
        chg = true;
      }
    } else if ((sf & HIR_LF_TEMP) != 0 && !st->carries[src]) {
      if (!is_copy_ty(prog, fn->locals.ptr[src].ty) && !st->is_const_lit[src]) {
        if (!st->orig_temp[dst]) { st->orig_temp[dst] = 1; chg = true; }
        if (!st->orig_imm[dst]) { st->orig_imm[dst] = 1; chg = true; }
      }
    } else if ((sf & (HIR_LF_TEMP | HIR_LF_ALIAS)) == 0 && !st->is_const_lit[src]) {
      if (st->orig_local[dst] == HIR_NO_LOCAL || st->scope_depth[src] > st->orig_scope[dst]) {
        st->orig_local[dst] = src;
        st->orig_scope[dst] = st->scope_depth[src];
        chg = true;
      }
      if ((sf & HIR_LF_VAR) == 0 && !st->orig_imm[dst]) {
        st->orig_imm[dst] = 1;
        if (st->orig_imm_loc[dst] == HIR_NO_LOCAL) st->orig_imm_loc[dst] = src;
        chg = true;
      }
    }
  }
  if (st->carries[src]) {
    if (!st->carries[dst]) { st->carries[dst] = 1; chg = true; }
    if ((st->orig_params[dst] | st->orig_params[src]) != st->orig_params[dst]) {
      st->orig_params[dst] |= st->orig_params[src];
      chg = true;
    }
    if (st->orig_temp[src] && !st->orig_temp[dst]) { st->orig_temp[dst] = 1; chg = true; }
    if (st->orig_imm[src] && !st->orig_imm[dst]) {
      st->orig_imm[dst] = 1;
      if (st->orig_imm_loc[dst] == HIR_NO_LOCAL) st->orig_imm_loc[dst] = st->orig_imm_loc[src];
      chg = true;
    }
    if (st->orig_local[src] != HIR_NO_LOCAL &&
        (st->orig_local[dst] == HIR_NO_LOCAL || st->orig_scope[src] > st->orig_scope[dst])) {
      st->orig_local[dst] = st->orig_local[src];
      st->orig_scope[dst] = st->orig_scope[src];
      chg = true;
    }
  }
  return chg;
}

static bool call_is_clone(const MsCheckProgram *prog, const MsExpr *expr) {
  return expr != NULL && expr->kind == MS_E_CALL && expr->u.call.callee != NULL &&
         expr->u.call.callee->kind == MS_E_MEMBER &&
         ms_span_is_text(ms_names_span(prog->names, expr->u.call.callee->u.member.name), "clone");
}
static bool call_mutates_recv(const MsCall *call) {
  return call != NULL && call->arg_count > 0 && (call->args[0].flags & MS_PARAM_VAR) != 0;
}
static void compute_scope_ranks(const HirFunc *fn, uint32_t *ranks) {
  for (uint32_t i = 0; i < fn->locals.len; i++) ranks[i] = i < fn->nparams ? 0u : fn->locals.ptr[i].pos.offset;
}
static MsName local_display_name(const HirFunc *fn, HirLocal loc) {
  return loc < fn->locals.len ? fn->locals.ptr[loc].name : MS_NAME_EMPTY;
}
static bool place_has_non_temp_name(const HirFunc *fn, HirLocal loc) {
  return loc < fn->locals.len && (fn->locals.ptr[loc].flags & HIR_LF_TEMP) == 0 && fn->locals.ptr[loc].name != MS_NAME_EMPTY;
}

static void check_move_of_borrowed(MsCheckProgram *prog, const HirFunc *fn, const OwnState *st, HirOperand op,
                                   MsPos pos, bool *reported) {
  if (op.place == HIR_NO_PLACE || op.place >= fn->places.len) return;
  const HirPlace pl = fn->places.ptr[op.place];
  if (pl.root >= fn->locals.len || is_copy_ty(prog, pl.ty) || is_look_or_ref(prog, pl.ty) || !st->borrowed[pl.root] ||
      (pl.proj_len == 0 && ms_ty_kind(&prog->types, ms_ty_unref(&prog->types, pl.ty)) == MS_TY_VARIABLE) ||
      reported[pl.root]) {
    return;
  }
  reported[pl.root] = true;
  const MsName nm = local_display_name(fn, pl.root);
  const HirLocal im = st->orig_imm_loc[pl.root];
  if (nm != MS_NAME_EMPTY) {
    own_reportf(prog, fn->module, pos, "cannot move borrowed value `%N` into a new owner; call `.clone()` to copy it, or mark the parameter `move`", nm);
  } else if (im != HIR_NO_LOCAL && local_display_name(fn, im) != MS_NAME_EMPTY) {
    own_reportf(prog, fn->module, pos, "cannot move value borrowed from `%N` into a new owner; call `.clone()` to copy it", local_display_name(fn, im));
  } else {
    own_reportf(prog, fn->module, pos, "cannot move a borrowed value into a new owner; call `.clone()` to copy it");
  }
}

static bool param_is_fn_type(const MsCheckProgram *prog, const HirFunc *fn, HirLocal loc) {
  return loc < fn->nparams && fn->locals.ptr[loc].ty != MS_TY_NONE && ms_ty_kind(&prog->types, fn->locals.ptr[loc].ty) == MS_TY_FUNCTION;
}
static bool borrows_from(const OwnState *st, HirLocal h, HirLocal o) {
  return h != o && st->carries[h] && (st->orig_local[h] == o || (o < 60 && ((st->orig_params[h] >> o) & 1u) != 0));
}
static void add_op_live(const HirFunc *fn, HirOperand op, uint64_t *bits) {
  if (op.place != HIR_NO_PLACE && op.place < fn->places.len) {
    const HirLocal r = fn->places.ptr[op.place].root;
    bits[r / 64] |= UINT64_C(1) << (r % 64);
  }
}
static bool bit_get(const uint64_t *bits, HirLocal l) { return ((bits[l / 64] >> (l % 64)) & 1u) != 0; }
static void bit_clr(uint64_t *bits, HirLocal l) { bits[l / 64] &= ~(UINT64_C(1) << (l % 64)); }

static void report_freeze(MsCheckProgram *prog, const HirFunc *fn, const OwnState *st, const uint64_t *live,
                          HirLocal owner, HirLocal skip_holder, MsPos pos, bool *reported) {
  if (owner >= fn->locals.len || reported[owner]) return;
  const uint32_t nl = (uint32_t)fn->locals.len;
  for (HirLocal h = 0; h < nl; h++) {
    if (h == owner || h == skip_holder || !bit_get(live, h) || !borrows_from(st, h, owner)) continue;
    /* Plain `var` field aliases are checked at field-precise granularity by hir_own.c. */
    if ((fn->locals.ptr[h].flags & (HIR_LF_VAR | HIR_LF_ALIAS)) == (HIR_LF_VAR | HIR_LF_ALIAS)) continue;
    reported[owner] = true;
    const MsName onm = local_display_name(fn, owner);
    const MsName hnm = local_display_name(fn, h);
    if (onm != MS_NAME_EMPTY && hnm != MS_NAME_EMPTY) {
      own_reportf(prog, fn->module, pos,
                  "cannot mutate `%N` while `%N` still borrows it; finish using `%N` first, or clone before mutating",
                  onm, hnm, hnm);
    } else if (onm != MS_NAME_EMPTY) {
      own_reportf(prog, fn->module, pos,
                  "cannot mutate `%N` while a borrow of it is still live; finish using the borrow first", onm);
    } else {
      own_reportf(prog, fn->module, pos,
                  "cannot mutate a value while a borrow of it is still live; finish using the borrow first");
    }
    return;
  }
}

static void check_active_borrow_freezes(MsCheckProgram *prog, const HirFunc *fn, const OwnState *st) {
  const uint32_t nl = (uint32_t)fn->locals.len;
  const uint32_t nb = (uint32_t)fn->blocks.len;
  const uint32_t np = (uint32_t)fn->places.len;
  const uint32_t nw = (nl + 63u) / 64u;
  if (nl == 0 || nb == 0 || nw == 0) return;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;

  uint64_t *live_in = ms_alloc_zeroed((size_t)nb * nw * sizeof *live_in);
  uint64_t *live_out = ms_alloc_zeroed((size_t)nb * nw * sizeof *live_out);
  uint64_t *cur = ms_alloc_zeroed(nw * sizeof *cur);

  /* Backward local liveness fixpoint. */
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t bi = nb; bi-- > 0;) {
      const HirBlockData *bb = &fn->blocks.ptr[bi];
      uint64_t *lo = live_out + (size_t)bi * nw;
      memset(lo, 0, nw * sizeof *lo);
      const HirTerm t = bb->term;
      const uint32_t nsucc = hir_term_succ_count(&t);
      for (uint32_t si = 0; si < nsucc; si++) {
        const HirBlock sb = hir_term_succ_at(&t, si);
        if (sb < nb) {
          const uint64_t *a = live_in + (size_t)sb * nw;
          for (uint32_t w = 0; w < nw; w++) lo[w] |= a[w];
        }
      }
      memcpy(cur, lo, nw * sizeof *cur);
      if (t.kind == HT_CALL && t.dst < np && fn->places.ptr[t.dst].proj_len == 0) bit_clr(cur, fn->places.ptr[t.dst].root);
      add_op_live(fn, t.value, cur);
      for (uint32_t k = 0; k < t.nargs; k++) add_op_live(fn, t.args[k], cur);
      for (size_t si = bb->stmts.len; si-- > 0;) {
        const HirStmt s = bb->stmts.ptr[si];
        if (s.kind == HS_ASSIGN) {
          if (s.dst < np && fn->places.ptr[s.dst].proj_len == 0) {
            const HirLocal dr = fn->places.ptr[s.dst].root;
            if ((fn->locals.ptr[dr].flags & (HIR_LF_VAR | HIR_LF_ALIAS)) == (HIR_LF_VAR | HIR_LF_ALIAS)) {
              cur[dr / 64] |= UINT64_C(1) << (dr % 64);
            } else {
              bit_clr(cur, dr);
            }
          }
          add_op_live(fn, s.rvalue.a, cur);
          add_op_live(fn, s.rvalue.b, cur);
          for (uint32_t k = 0; k < s.rvalue.nargs; k++) add_op_live(fn, s.rvalue.args[k], cur);
        }
      }
      uint64_t *li = live_in + (size_t)bi * nw;
      for (uint32_t w = 0; w < nw; w++) {
        if (li[w] != cur[w]) { li[w] = cur[w]; changed = true; }
      }
    }
  }

  /* Check mutations, field moves while root live, overlapping callable args, and dangling borrows. */
  bool *reported = ms_alloc_zeroed(nl + 1);
  for (uint32_t bi = 0; bi < nb; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    memcpy(cur, live_out + (size_t)bi * nw, nw * sizeof *cur);
    const HirTerm t = bb->term;
    if (t.kind == HT_CALL) {
      const MsCall *call = ms_facts_call(facts, t.ast);
      const HirLocal dst_r = t.dst < np ? fn->places.ptr[t.dst].root : HIR_NO_LOCAL;
      if (dst_r != HIR_NO_LOCAL && fn->places.ptr[t.dst].proj_len == 0) bit_clr(cur, dst_r);
      for (uint32_t k = 0; k < t.nargs; k++) {
        if (t.args[k].place >= np) continue;
        const HirPlace ap = fn->places.ptr[t.args[k].place];
        const HirLocal ar = ap.root;
        bool mutates = call != NULL && k < call->arg_count && (call->args[k].flags & MS_PARAM_VAR) != 0 &&
                       (fn->locals.ptr[ar].flags & HIR_LF_VAR) != 0 &&
                       !(ap.proj_len > 0 && ms_ty_is(&prog->types, ms_ty_unref(&prog->types, fn->locals.ptr[ar].ty), MS_BUILTIN_Map));
        if (mutates) report_freeze(prog, fn, st, cur, ar, dst_r, t.pos, reported);
        if (mutates && ap.proj_len == 0 && local_display_name(fn, ar) != MS_NAME_EMPTY) {
          for (uint32_t j = 0; j < t.nargs; j++) {
            if (j != k && t.args[j].place < np && borrows_from(st, fn->places.ptr[t.args[j].place].root, ar) && !reported[ar]) {
              reported[ar] = true;
              own_reportf(prog, fn->module, t.pos,
                          "argument overlaps with mutated `%N` in the same call; avoid borrowing and mutating `%N` together",
                          local_display_name(fn, ar), local_display_name(fn, ar));
            }
          }
        }
      }
      /* Indirect call (closure/bound-method): check callee overlap with var arg or stored-borrow param. */
      if (t.value.place < np) {
        const HirLocal cal_r = fn->places.ptr[t.value.place].root;
        for (uint32_t k = 0; k < t.nargs; k++) {
          if (t.args[k].place >= np) continue;
          const HirLocal ar = fn->places.ptr[t.args[k].place].root;
          if (call != NULL && k < call->arg_count && (call->args[k].flags & MS_PARAM_VAR) != 0 &&
              borrows_from(st, cal_r, ar) && !reported[ar]) {
            reported[ar] = true;
            own_reportf(prog, fn->module, t.pos,
                        "cannot pass `%N` as `var` to a callable that also borrows `%N`; finish using one borrow first",
                        local_display_name(fn, ar), local_display_name(fn, ar));
          }
          if (call != NULL && call->callee_ty != MS_TY_NONE && ms_ty_kind(&prog->types, call->callee_ty) == MS_TY_FUNCTION &&
              k < ms_ty_param_count(&prog->types, call->callee_ty) &&
              ms_ty_is(&prog->types, ms_ty_params(&prog->types, call->callee_ty)[k].ty, MS_BUILTIN_Ref) &&
              !reported[ar]) {
            reported[ar] = true;
            own_reportf(prog, fn->module, t.pos,
                        "cannot store a borrow of `%N` through a function value; call the function or method by name",
                        local_display_name(fn, ar));
          }
        }
      }
    }
    add_op_live(fn, t.value, cur);
    for (uint32_t k = 0; k < t.nargs; k++) add_op_live(fn, t.args[k], cur);
    for (size_t si = bb->stmts.len; si-- > 0;) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_STORAGE_DEAD && s.local < nl && s.local >= fn->nparams) {
        /* If any named live local borrows from `s.local` after `s.local` ends, the borrow outlives its owner. */
        for (HirLocal h = 0; h < nl; h++) {
          if (h == s.local || !bit_get(cur, h) || !borrows_from(st, h, s.local)) continue;
          if ((fn->locals.ptr[h].flags & HIR_LF_TEMP) != 0 || fn->locals.ptr[h].name == MS_NAME_EMPTY) continue;
          if (!reported[h]) {
            reported[h] = true;
            own_reportf(prog, fn->module, s.pos,
                        "borrow `%N` outlives its owner `%N`; declare `%N` in an outer scope or clone before storing",
                        local_display_name(fn, h), local_display_name(fn, s.local), local_display_name(fn, s.local));
          }
        }
      } else if (s.kind == HS_ASSIGN && s.dst < np) {
        const HirPlace dp = fn->places.ptr[s.dst];
        const HirLocal dr = dp.root;
        if (s.rvalue.kind == HRV_ADDR_OF && s.rvalue.flag && s.rvalue.a.place < np) {
          report_freeze(prog, fn, st, cur, fn->places.ptr[s.rvalue.a.place].root, dr, s.pos, reported);
        } else if (dp.proj_len > 0 || (fn->locals.ptr[dr].flags & HIR_LF_VAR) != 0) {
          report_freeze(prog, fn, st, cur, dr, HIR_NO_LOCAL, s.pos, reported);
          if (dp.proj_len > 0 && s.rvalue.a.place < np &&
              borrows_from(st, fn->places.ptr[s.rvalue.a.place].root, dr) && !reported[dr]) {
            reported[dr] = true;
            own_reportf(prog, fn->module, s.pos,
                        "cannot mutate `%N` while a borrow of it is still live; finish using the borrow first",
                        local_display_name(fn, dr));
          }
        }
        if (dp.proj_len == 0) {
          if ((fn->locals.ptr[dr].flags & (HIR_LF_VAR | HIR_LF_ALIAS)) == (HIR_LF_VAR | HIR_LF_ALIAS)) {
            cur[dr / 64] |= UINT64_C(1) << (dr % 64);
          } else {
            bit_clr(cur, dr);
          }
        }
        add_op_live(fn, s.rvalue.a, cur);
        add_op_live(fn, s.rvalue.b, cur);
        for (uint32_t k = 0; k < s.rvalue.nargs; k++) add_op_live(fn, s.rvalue.args[k], cur);
      }
    }
  }

  ms_free(reported);
  ms_free(cur);
  ms_free(live_out);
  ms_free(live_in);
}

void hir_check_func_ownership(MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn) {
  if (fn == NULL || fn->module >= prog->user_modules || fn->blocks.len == 0 || fn->locals.len == 0) return;
  const uint32_t nl = (uint32_t)fn->locals.len;
  const uint32_t np = (uint32_t)fn->places.len;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;

  OwnState st = {
      .borrowed = ms_alloc_zeroed(nl + 1), .carries = ms_alloc_zeroed(nl + 1),
      .orig_temp = ms_alloc_zeroed(nl + 1), .orig_imm = ms_alloc_zeroed(nl + 1),
      .is_const_lit = ms_alloc_zeroed(nl + 1), .orig_params = ms_alloc_zeroed((nl + 1) * sizeof *st.orig_params),
      .orig_local = ms_alloc((nl + 1) * sizeof *st.orig_local), .orig_imm_loc = ms_alloc((nl + 1) * sizeof *st.orig_imm_loc),
      .scope_depth = ms_alloc_zeroed((nl + 1) * sizeof *st.scope_depth),
      .orig_scope = ms_alloc_zeroed((nl + 1) * sizeof *st.orig_scope),
  };
  for (uint32_t i = 0; i <= nl; i++) { st.orig_local[i] = HIR_NO_LOCAL; st.orig_imm_loc[i] = HIR_NO_LOCAL; }
  compute_scope_ranks(fn, st.scope_depth);

  /* Seed initial borrowed state on params, aliases, and closure captures (a closure may run more than once). */
  for (uint32_t i = 0; i < nl; i++) {
    const HirLocalInfo l = fn->locals.ptr[i];
    if (i < fn->nparams && (l.flags & HIR_LF_MOVE) == 0 && !is_copy_ty(prog, l.ty)) {
      st.borrowed[i] = 1;
      st.carries[i] = 1;
      if (i < 60) st.orig_params[i] |= UINT64_C(1) << i;
      if ((l.flags & HIR_LF_VAR) == 0) { st.orig_imm[i] = 1; st.orig_imm_loc[i] = i; }
    }
  }
  for (size_t ci = 0; ci < fn->captures.len; ci++) {
    const HirLocal il = fn->captures.ptr[ci].inner_local;
    if (il < nl && !is_copy_ty(prog, fn->locals.ptr[il].ty)) {
      st.borrowed[il] = 1;
      st.carries[il] = 1;
      st.orig_local[il] = il;
      if (!fn->captures.ptr[ci].moves && (fn->locals.ptr[il].flags & HIR_LF_VAR) == 0) {
        st.orig_imm[il] = 1;
        st.orig_imm_loc[il] = il;
      }
    }
  }

  bool has_hold_param = false, has_ref_result = false, ret_wrapped = false;
  const uint64_t hold_mask = hir_declared_hold_mask(prog, fn, &has_hold_param, &has_ref_result, &ret_wrapped);
  /* Fixpoint propagation of borrowedness & borrow origins. */
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      const HirBlockData *bb = &fn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt s = bb->stmts.ptr[si];
        if (s.kind != HS_ASSIGN || s.dst >= np) continue;
        const HirLocal dr = fn->places.ptr[s.dst].root;
        const uint16_t df = fn->locals.ptr[dr].flags;
        const MsTy dty = fn->places.ptr[s.dst].ty;
        const bool dcopy = (is_copy_ty(prog, dty) || ms_ty_is(&prog->types, dty, MS_BUILTIN_Error)) &&
                           !is_look_or_ref(prog, dty);
        if (s.rvalue.kind == HRV_CONST_TEXT && (df & HIR_LF_VAR) == 0) {
          if (!st.is_const_lit[dr]) { st.is_const_lit[dr] = 1; changed = true; }
        } else if (s.rvalue.kind == HRV_ADDR_OF && s.rvalue.a.place < np) {
          const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
          const bool owned_for_elem = s.rvalue.a.ast == 0 && !st.borrowed[sr];
          if (!owned_for_elem && !st.borrowed[dr]) { st.borrowed[dr] = 1; changed = true; }
          if (merge_origin(prog, &st, fn, dr, sr, !st.carries[sr])) changed = true;
        } else if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < np) {
          const HirPlace sp = fn->places.ptr[s.rvalue.a.place];
          const HirLocal sr = sp.root;
          if (st.is_const_lit[sr] && (df & HIR_LF_VAR) == 0 && !st.is_const_lit[dr]) { st.is_const_lit[dr] = 1; changed = true; }
          /* Field/payload move from owned temp, or take-and-refill from a `var` owner (including `var &Self`). */
          const bool field_take =
              sp.proj_len > 0 &&
              ((!st.borrowed[sr] && s.rvalue.a.mode == HIR_MOVE &&
                ((df & HIR_LF_TEMP) != 0 || fn->projs.ptr[sp.proj_at].kind != HP_FIELD)) ||
               (!has_ref_result && !fn->is_lambda && (df & HIR_LF_TEMP) != 0 && sr >= fn->nparams &&
                st.orig_params[sr] == 0 && fn->projs.ptr[sp.proj_at].kind == HP_FIELD &&
                !ms_check_holds_resource(prog, dty)) ||
               ((fn->locals.ptr[sr].flags & HIR_LF_VAR) != 0 && (df & (HIR_LF_VAR | HIR_LF_ALIAS)) == 0 && !s.rvalue.flag));
          const bool owned_var = (df & HIR_LF_VAR) != 0 && (df & HIR_LF_ALIAS) == 0 && !is_look_or_ref(prog, dty) &&
                                 !st.borrowed[sr];
          const bool iface_view = (fn->locals.ptr[sr].flags & HIR_LF_TEMP) == 0 &&
                                  ms_facts_conversion_of(facts, s.rvalue.a.ast, MS_CONV_INTERFACE_VIEW) != NULL;
          const bool field_view = sp.proj_len > 0 && !field_take && ms_check_holds_resource(prog, dty);
          const bool idx_view = sp.proj_len > 0 && fn->projs.ptr[sp.proj_at].kind == HP_INDEX && !owned_var;
          const bool src_borrowed = (st.borrowed[sr] && !field_take) || iface_view || field_view || idx_view;
          if (src_borrowed && !dcopy && !owned_var && !st.borrowed[dr]) { st.borrowed[dr] = 1; changed = true; }
          if (!owned_var && !field_take && !dcopy && (src_borrowed || st.carries[sr])) {
            if (merge_origin(prog, &st, fn, dr, sr, src_borrowed && !st.carries[sr])) changed = true;
          }
        } else if ((s.rvalue.kind == HRV_CONVERT || s.rvalue.kind == HRV_PROBE) && s.rvalue.a.place < np) {
          const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
          const bool ref_conv = s.rvalue.kind == HRV_CONVERT &&
                                (ms_facts_conversion_of(facts, s.rvalue.a.ast, MS_CONV_REF) != NULL ||
                                 ms_facts_conversion_of(facts, s.rvalue.a.ast, MS_CONV_SHARED_BORROW) != NULL ||
                                 (ms_facts_conversion_of(facts, s.rvalue.a.ast, MS_CONV_INTERFACE_VIEW) != NULL &&
                                  s.rvalue.a.mode != HIR_MOVE));
          if ((st.borrowed[sr] || ref_conv) && !dcopy && !st.borrowed[dr]) {
            st.borrowed[dr] = 1;
            changed = true;
          }
          if (!dcopy && (st.borrowed[sr] || st.carries[sr] || ref_conv)) {
            if (merge_origin(prog, &st, fn, dr, sr, ref_conv && !st.carries[sr])) changed = true;
          }
        } else if (s.rvalue.kind == HRV_ITER_INIT && s.rvalue.a.place < np) {
          const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
          const MsTy isty = ms_ty_unref(&prog->types, fn->places.ptr[s.rvalue.a.place].ty);
          const bool is_map = isty != MS_TY_NONE && ms_ty_is(&prog->types, isty, MS_BUILTIN_Map);
          const bool is_coll = is_map || (isty != MS_TY_NONE && (ms_ty_is(&prog->types, isty, MS_BUILTIN_List) ||
                                                                 ms_ty_is(&prog->types, isty, MS_BUILTIN_Set) ||
                                                                 ms_ty_is(&prog->types, isty, MS_BUILTIN_Array)));
          if (is_coll && (st.borrowed[sr] || (s.rvalue.a.mode != HIR_MOVE && is_map))) {
            if (!st.borrowed[dr]) { st.borrowed[dr] = 1; changed = true; }
            if (merge_origin(prog, &st, fn, dr, sr, !st.carries[sr])) changed = true;
          }
        } else if (s.rvalue.kind == HRV_ITER_NEXT && s.rvalue.a.place < np) {
          const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
          if (st.borrowed[sr] && !dcopy) {
            if (!st.borrowed[dr]) { st.borrowed[dr] = 1; changed = true; }
            if (merge_origin(prog, &st, fn, dr, sr, false)) changed = true;
          }
        } else if (s.rvalue.kind == HRV_MAKE_LIST || s.rvalue.kind == HRV_MAKE_MAP) {
          for (uint32_t k = 0; k < s.rvalue.nargs; k++) {
            if (s.rvalue.args[k].place >= np) continue;
            const HirLocal sr = fn->places.ptr[s.rvalue.args[k].place].root;
            if (st.carries[sr] && is_look_or_ref(prog, dty)) {
              if (merge_origin(prog, &st, fn, dr, sr, false)) changed = true;
            }
          }
        } else if (s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
          const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
          const bool escapes = ms_facts_use(facts, child->node) == MS_USE_MOVE;
          for (size_t ci = 0; ci < child->captures.len; ci++) {
            const HirLocal ol = child->captures.ptr[ci].outer_local;
            if (ol >= nl || child->captures.ptr[ci].moves) continue;
            if (!escapes || is_look_or_ref(prog, fn->locals.ptr[ol].ty)) {
              if (merge_origin(prog, &st, fn, dr, ol, !st.carries[ol])) changed = true;
            }
          }
        } else if (s.rvalue.kind == HRV_REF) {
          if (s.rvalue.a.place < np) {
            const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
            if ((fn->locals.ptr[sr].flags & HIR_LF_TEMP) == 0 && s.rvalue.a.mode != HIR_MOVE) {
              if (merge_origin(prog, &st, fn, dr, sr, !st.carries[sr])) changed = true;
            }
          } else if (!st.is_const_lit[dr]) {
            st.is_const_lit[dr] = 1; changed = true;
          }
        }
      }
      const HirTerm t = bb->term;
      if (t.kind == HT_CALL) {
        const MsCall *call = ms_facts_call(facts, t.ast);
        /* Propagate borrow origins into mutating look-containers (not interfaces). */
        if (call != NULL && call_mutates_recv(call) && t.nargs > 1 && t.args[0].place < np &&
            is_look_or_ref(prog, fn->places.ptr[t.args[0].place].ty) &&
            ms_ty_kind(&prog->types, fn->places.ptr[t.args[0].place].ty) != MS_TY_CONTRACT) {
          const HirLocal rr = fn->places.ptr[t.args[0].place].root;
          const bool recv_var = (fn->locals.ptr[rr].flags & HIR_LF_VAR) != 0;
          for (uint32_t k = 1; k < t.nargs; k++) {
            if (t.args[k].place >= np) continue;
            const MsTy aty = fn->places.ptr[t.args[k].place].ty;
            if (aty != MS_TY_NONE && ms_ty_kind(&prog->types, aty) == MS_TY_FUNCTION) continue;
            const HirLocal ar = fn->places.ptr[t.args[k].place].root;
            if (st.carries[ar] || (!is_copy_ty(prog, aty) && !st.is_const_lit[ar])) {
              const uint8_t pi = st.orig_imm[rr];
              const HirLocal pil = st.orig_imm_loc[rr];
              const uint8_t pc = st.carries[rr];
              const uint64_t pp = st.orig_params[rr];
              const HirLocal pl = st.orig_local[rr];
              (void)merge_origin(prog, &st, fn, rr, ar, !st.carries[ar]);
              if (recv_var) { st.orig_imm[rr] = pi; st.orig_imm_loc[rr] = pil; }
              if (st.carries[rr] != pc || st.orig_params[rr] != pp || st.orig_local[rr] != pl) changed = true;
            }
          }
        }
        if (t.dst < np && call != NULL && !call_is_clone(prog, t.expr)) {
          const HirLocal dr = fn->places.ptr[t.dst].root;
          const MsTy dty = fn->places.ptr[t.dst].ty;
          if (call->constructor && is_look_or_ref(prog, dty)) {
            for (uint32_t k = 0; k < t.nargs; k++) {
              if (t.args[k].place >= np) continue;
              const HirLocal sr = fn->places.ptr[t.args[k].place].root;
              if (t.args[k].mode == HIR_BORROW || st.carries[sr]) {
                if (merge_origin(prog, &st, fn, dr, sr, t.args[k].mode == HIR_BORROW && !st.carries[sr])) changed = true;
              }
            }
          } else {
            uint64_t cm = 0;
            if (call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_METHOD) {
              cm = hir_result_borrow_mask(prog, call->callee.decl.module, call->callee.decl.node);
            }
            const HirPlaceResult pk = t.expr != NULL ? hir_call_place(prog, facts, t.expr) : HIR_PLACE_NONE;
            const bool ref_res_ty = call->callee_ty != MS_TY_NONE &&
                                    ms_ty_kind(&prog->types, call->callee_ty) == MS_TY_FUNCTION &&
                                    ms_ty_result_ref(&prog->types, call->callee_ty);
            const bool list_ref_res = ms_ty_is(&prog->types, dty, MS_BUILTIN_List) &&
                                      ms_ty_arg_count(&prog->types, dty) == 1 &&
                                      ms_ty_ref_is_itself(&prog->types, ms_ty_args(&prog->types, dty)[0]);
            if (is_look_or_ref(prog, dty) || list_ref_res || pk != HIR_PLACE_NONE || ref_res_ty) {
              for (uint32_t k = 0; k < call->arg_count && k < 63; k++) {
                if ((call->args[k].flags & MS_PARAM_HOLD) != 0) cm |= HIR_RESULT_BORROWED | (UINT64_C(1) << k);
              }
            }
            const bool ret_place = pk != HIR_PLACE_NONE || ref_res_ty || (cm & HIR_RESULT_BORROWED) != 0;
            bool owned_take = false;
            if (ret_place && t.nargs > 0 && t.args[0].place < np) {
              const HirLocal r0 = fn->places.ptr[t.args[0].place].root;
              const MsTy r0ty = ms_ty_unref(&prog->types, fn->places.ptr[t.args[0].place].ty);
              const bool is_res_opt = ms_ty_is(&prog->types, r0ty, MS_BUILTIN_Result) || ms_ty_is(&prog->types, r0ty, MS_BUILTIN_Nullable);
              const bool is_wrap = is_res_opt || ms_ty_is(&prog->types, r0ty, MS_BUILTIN_List);
              const bool is_anon = (fn->locals.ptr[r0].flags & HIR_LF_TEMP) != 0 || fn->locals.ptr[r0].name == MS_NAME_EMPTY;
              const bool fluent = !ms_ty_ref_is_itself(&prog->types, r0ty) && ms_ty_unref(&prog->types, dty) == r0ty;
              owned_take = !st.borrowed[r0] &&
                           ((is_res_opt && t.args[0].mode == HIR_MOVE) || (st.is_const_lit[r0] && is_anon) ||
                            (!has_ref_result && is_anon && (is_wrap || pk == HIR_PLACE_NULLABLE || fluent)));
            }
            if (ret_place && !owned_take && !is_copy_ty(prog, dty)) {
              if (!st.borrowed[dr]) { st.borrowed[dr] = 1; changed = true; }
              bool any_arg = false;
              for (uint32_t k = 0; k < t.nargs && k < 63; k++) {
                if (t.args[k].place >= np || ((cm & HIR_RESULT_BORROWED) != 0 && ((cm >> k) & 1u) == 0)) continue;
                const HirLocal sr = fn->places.ptr[t.args[k].place].root;
                const uint8_t pt = st.orig_temp[dr], pc = st.carries[dr], pi = st.orig_imm[dr];
                const uint64_t pp = st.orig_params[dr];
                const HirLocal pl = st.orig_local[dr];
                (void)merge_origin(prog, &st, fn, dr, sr, !st.carries[sr]);
                if (pk == HIR_PLACE_NULLABLE && !has_ref_result) st.orig_temp[dr] = pt;
                if (list_ref_res && !ms_ty_is(&prog->types, ms_ty_args(&prog->types, dty)[0], MS_BUILTIN_Ref)) st.orig_imm[dr] = pi;
                if (t.value.place < np && !ms_ty_ref_is_itself(&prog->types, dty)) st.orig_temp[dr] = 1;
                if (st.orig_temp[dr] != pt || st.carries[dr] != pc || st.orig_imm[dr] != pi || st.orig_params[dr] != pp ||
                    st.orig_local[dr] != pl) changed = true;
                any_arg = true;
                if ((cm & HIR_RESULT_BORROWED) == 0) break; /* default: receiver / arg 0 */
              }
              if (!any_arg && !st.carries[dr]) { st.carries[dr] = 1; changed = true; }
            }
            for (uint32_t k = 0; !is_copy_ty(prog, dty) && k < t.nargs && k < call->arg_count; k++) {
              if ((call->args[k].flags & MS_PARAM_MOVE) == 0 || t.args[k].place >= np) continue;
              const HirPlace ap = fn->places.ptr[t.args[k].place];
              if (ap.ty == MS_TY_NONE || ms_ty_kind(&prog->types, ap.ty) != MS_TY_FUNCTION) continue;
              if (st.carries[ap.root] && merge_origin(prog, &st, fn, dr, ap.root, false)) changed = true;
              for (size_t sbi = 0; sbi < bb->stmts.len; sbi++) {
                const HirStmt cs = bb->stmts.ptr[sbi];
                if (cs.kind != HS_ASSIGN || cs.rvalue.kind != HRV_MAKE_CLOSURE || cs.dst >= np ||
                    fn->places.ptr[cs.dst].root != ap.root || cs.rvalue.ref_id >= hir->funcs.len) continue;
                const HirFunc *ch = &hir->funcs.ptr[cs.rvalue.ref_id];
                for (size_t ci = 0; ci < ch->captures.len; ci++) {
                  const HirLocal ol = ch->captures.ptr[ci].outer_local;
                  if (ol < nl && !ch->captures.ptr[ci].moves && !is_copy_ty(prog, fn->locals.ptr[ol].ty) &&
                      merge_origin(prog, &st, fn, dr, ol, !st.carries[ol])) changed = true;
                }
              }
            }
          }
        }
      }
    }
  }
  /* Resolve any intermediate borrow-carrier recorded as orig_local on iteration 1. */
  for (uint32_t i = 0; i < nl; i++) {
    for (int hop = 0; hop < 8 && st.orig_local[i] != HIR_NO_LOCAL && st.carries[st.orig_local[i]]; hop++) {
      const HirLocal next = st.orig_local[st.orig_local[i]];
      if (next == st.orig_local[i]) { st.orig_local[i] = HIR_NO_LOCAL; break; }
      st.orig_local[i] = next;
    }
  }

  /* ---- Diagnostic checks ---- */
  const bool decl_ret_borrow = has_hold_param || has_ref_result;
  const bool ret_allows_borrow = has_ref_result || is_look_or_ref(prog, fn->ret);
  bool saw_return = false;
  bool any_return_borrows = false;
  bool *reported_move = ms_alloc_zeroed(nl + 1);
  bool *reported_fn_param = ms_alloc_zeroed(nl + 1);

  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= np) continue;
      const HirPlace dp = fn->places.ptr[s.dst];
      const HirLocal dr = dp.root;
      const uint16_t df = fn->locals.ptr[dr].flags;

      /* Rule B: Moving borrowed value into list/map literal, field, or var local. */
      if (s.rvalue.kind == HRV_MAKE_LIST || s.rvalue.kind == HRV_MAKE_MAP) {
        const bool is_look_list = is_look_or_ref(prog, dp.ty);
        for (uint32_t k = 0; k < s.rvalue.nargs; k++) {
          if (!is_look_list) check_move_of_borrowed(prog, fn, &st, s.rvalue.args[k], s.pos, reported_move);
          if (s.rvalue.args[k].place < np) {
            const HirPlace ap = fn->places.ptr[s.rvalue.args[k].place];
            const HirLocal sr = ap.root;
            if (!is_look_list && s.rvalue.args[k].mode != HIR_MOVE && ms_check_holds_resource(prog, ap.ty) &&
                !reported_move[sr]) {
              reported_move[sr] = true;
              own_reportf(prog, fn->module, s.pos,
                          "resource `%N` is moved here but used again later; move it only at its last use",
                          local_display_name(fn, sr));
            }
            if (param_is_fn_type(prog, fn, sr) && (fn->locals.ptr[sr].flags & HIR_LF_MOVE) == 0 && !reported_fn_param[sr]) {
              reported_fn_param[sr] = true;
              own_reportf(prog, fn->module, s.pos,
                          "function parameter `%N` is stored here; mark it `move %N` in the signature",
                          fn->locals.ptr[sr].name, fn->locals.ptr[sr].name);
            }
          }
        }
      } else if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < np) {
        const HirPlace sp = fn->places.ptr[s.rvalue.a.place];
        const HirLocal sr = sp.root;
        /* Moving into field or non-alias var local from a borrowed param/field/view. */
        const bool var_view_only = dp.proj_len == 0 && (df & HIR_LF_VAR) != 0 &&
                                   ms_ty_ref_is_itself(&prog->types, dp.ty) &&
                                   hir_var_is_view_only(fn, dr, st.borrowed);
        const bool dst_takes_owner =
            dp.proj_len > 0 ||
            (!var_view_only && (df & HIR_LF_VAR) != 0 && (df & (HIR_LF_ALIAS | HIR_LF_BY_REF)) == 0 &&
             !is_look_or_ref(prog, dp.ty) && (st.orig_imm[sr] || ms_ty_ref_is_itself(&prog->types, dp.ty)) &&
             (sp.proj_len > 0 || (fn->locals.ptr[sr].flags & HIR_LF_TEMP) == 0 || st.carries[sr]));
        if (dst_takes_owner && !is_copy_ty(prog, dp.ty) && st.borrowed[sr] &&
            !(dp.proj_len == 0 && ms_ty_is(&prog->types, ms_ty_unref(&prog->types, dp.ty), MS_BUILTIN_List) &&
              hir_is_non_escaping_text_dst(prog, fn, dr, dp.ty))) {
          check_move_of_borrowed(prog, fn, &st, s.rvalue.a, s.pos, reported_move);
        }
        if (has_ref_result && !ret_wrapped && sp.proj_len >= 2 &&
            fn->projs.ptr[sp.proj_at + sp.proj_len - 2].kind == HP_CASE && st.borrowed[sr] &&
            local_display_name(fn, sr) != MS_NAME_EMPTY && !s.rvalue.flag && (df & HIR_LF_TEMP) != 0 &&
            !is_copy_ty(prog, dp.ty) && !reported_move[sr]) {
          reported_move[sr] = true;
          own_reportf(prog, fn->module, s.pos,
                      "cannot unwrap borrowed `%N` with `or` into a `&` return; use `if v := ...` or `.clone()`",
                      local_display_name(fn, sr));
        }
        /* Rule C2: Storing a borrow into an outer-scope variable (var or field). */
        if ((dp.proj_len > 0 || (df & HIR_LF_VAR) != 0) && st.carries[sr] && st.orig_local[sr] != HIR_NO_LOCAL &&
            st.orig_scope[sr] > st.scope_depth[dr] && (df & HIR_LF_TEMP) == 0) {
          own_reportf(prog, fn->module, s.pos,
                      "borrowed value cannot be stored in `%N` because `%N` lives in a shorter scope; clone it or move `%N` to an outer scope",
                      local_display_name(fn, dr), local_display_name(fn, st.orig_local[sr]),
                      local_display_name(fn, st.orig_local[sr]));
        }
        /* Rule C3: Binding a borrow of a temporary to a named alias or resource view. */
        const HirLocal ol = st.orig_local[sr];
        const bool closing_temp = ol != HIR_NO_LOCAL && local_display_name(fn, ol) == MS_NAME_EMPTY &&
                                  ms_check_holds_resource(prog, fn->locals.ptr[ol].ty) &&
                                  ms_ty_unref(&prog->types, fn->locals.ptr[ol].ty) != ms_ty_unref(&prog->types, dp.ty);
        if ((((df & (HIR_LF_ALIAS | HIR_LF_BY_REF)) != 0 || ms_check_holds_resource(prog, dp.ty)) && st.carries[sr] &&
             (st.orig_temp[sr] || closing_temp) && place_has_non_temp_name(fn, dr) &&
             (ol == HIR_NO_LOCAL || closing_temp) && st.orig_params[sr] == 0 && !is_look_or_ref(prog, dp.ty))) {
          own_reportf(prog, fn->module, s.pos,
                      "cannot keep a borrow of a temporary value in `%N`; bind the owner to a local variable first or call `.clone()`",
                      local_display_name(fn, dr));
        }
        /* Rule E: `var` alias of an immutable borrowed place. */
        if ((df & (HIR_LF_VAR | HIR_LF_ALIAS)) == (HIR_LF_VAR | HIR_LF_ALIAS) && st.orig_imm[sr] &&
            !is_copy_ty(prog, dp.ty)) {
          const HirLocal imm = st.orig_imm_loc[sr];
          if (imm != HIR_NO_LOCAL && local_display_name(fn, imm) != MS_NAME_EMPTY) {
            own_reportf(prog, fn->module, s.pos,
                        "cannot bind `var` to a borrow of immutable `%N`; declare `%N` as `var` or pass `var`",
                        local_display_name(fn, imm), local_display_name(fn, imm));
          } else {
            own_reportf(prog, fn->module, s.pos,
                        "cannot bind `var` to an immutable borrow; declare the owner as `var`");
          }
        }
      } else if (s.rvalue.kind == HRV_ADDR_OF && s.rvalue.flag && s.rvalue.a.place < np) {
        /* Mutable address of an immutable borrowed value. */
        const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
        if (st.borrowed[sr] && st.orig_imm[sr]) {
          const HirLocal imm = st.orig_imm_loc[sr];
          if (imm != HIR_NO_LOCAL && local_display_name(fn, imm) != MS_NAME_EMPTY) {
            own_reportf(prog, fn->module, s.pos,
                        "cannot mutate through a borrow of immutable `%N`; declare `%N` as `var` or pass `var`",
                        local_display_name(fn, imm), local_display_name(fn, imm));
          }
        }
      } else if (s.rvalue.kind == HRV_PROBE && s.rvalue.a.place < np) {
        /* `?` on a borrowed Result cannot move its Error out unless the function returns a borrow. */
        const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
        const MsTy sty = ms_ty_unref(&prog->types, fn->places.ptr[s.rvalue.a.place].ty);
        if (st.borrowed[sr] && !ret_allows_borrow && ms_ty_is(&prog->types, sty, MS_BUILTIN_Result) &&
            !reported_move[sr]) {
          reported_move[sr] = true;
          own_reportf(prog, fn->module, s.pos,
                      "`?` cannot move the error out of borrowed Result `%N`; clone it first or handle it with `match`",
                      local_display_name(fn, sr));
        }
      } else if (s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
        const bool escapes = ms_facts_use(facts, child->node) == MS_USE_MOVE;
        if (escapes) {
          for (size_t ci = 0; ci < child->captures.len; ci++) {
            const HirLocal ol = child->captures.ptr[ci].outer_local;
            if (ol >= nl || child->captures.ptr[ci].moves) continue;
            const MsTy oty = fn->locals.ptr[ol].ty;
            if (is_look_or_ref(prog, oty) || (st.carries[ol] && !is_copy_ty(prog, oty) && !ms_check_property(prog, oty, MS_PROPERTY_CLONABLE))) {
              own_reportf(prog, fn->module, s.pos,
                          "escaping closure cannot capture borrowed value `%N`; clone it before the closure or keep the closure local",
                          local_display_name(fn, ol));
            } else if (ms_check_holds_resource(prog, oty)) {
              own_reportf(prog, fn->module, s.pos,
                          "escaping closure cannot borrow resource `%N`; move it into the closure or keep the closure local",
                          local_display_name(fn, ol));
            } else if (param_is_fn_type(prog, fn, ol) && (fn->locals.ptr[ol].flags & HIR_LF_MOVE) == 0 &&
                       !reported_fn_param[ol]) {
              reported_fn_param[ol] = true;
              own_reportf(prog, fn->module, s.pos,
                          "function parameter `%N` is captured by an escaping closure; mark it `move %N`",
                          fn->locals.ptr[ol].name, fn->locals.ptr[ol].name);
            }
          }
        }
      } else if (s.rvalue.kind == HRV_REF && s.rvalue.ref_id != 0 &&
                 ms_facts_use(facts, s.rvalue.ref_id) == MS_USE_MOVE && s.rvalue.a.place < np) {
        const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
        const MsTy sty = fn->places.ptr[s.rvalue.a.place].ty;
        if ((s.rvalue.a.mode != HIR_MOVE && !is_copy_ty(prog, sty)) || st.borrowed[sr] ||
            (is_look_or_ref(prog, sty) && ms_ty_kind(&prog->types, sty) != MS_TY_CONTRACT)) {
          own_reportf(prog, fn->module, s.pos,
                      "escaping method value cannot borrow `%N`; move `%N` at its last use or wrap in a closure",
                      local_display_name(fn, sr), local_display_name(fn, sr));
        }
      }
      /* Direct field mutation on an immutable value (borrowed or owned non-var). */
      if (dp.proj_len > 0) {
        if (st.borrowed[dr] && st.orig_imm[dr]) {
          const HirLocal imm = st.orig_imm_loc[dr];
          if (imm != HIR_NO_LOCAL && local_display_name(fn, imm) != MS_NAME_EMPTY) {
            own_reportf(prog, fn->module, s.pos,
                        "cannot mutate through a borrow of immutable `%N`; declare `%N` as `var` or pass `var`",
                        local_display_name(fn, imm), local_display_name(fn, imm));
          }
        } else if ((df & (HIR_LF_VAR | HIR_LF_TEMP | HIR_LF_MOVE)) == 0) {
          const MsName nm = local_display_name(fn, dr);
          if (nm != MS_NAME_EMPTY) {
            own_reportf(prog, fn->module, s.pos,
                        "cannot mutate field of immutable `%N`; declare `%N` as `var` or pass `var`", nm, nm);
          } else if (fn->is_method && dr == 0) {
            own_reportf(prog, fn->module, s.pos,
                        "cannot mutate field of immutable `self`; write `fn var` in the method declaration");
          }
        }
      }
    }

    /* Terminator checks: HT_CALL and HT_RETURN. */
    const HirTerm t = bb->term;
    if (t.kind == HT_CALL) {
      const MsCall *call = ms_facts_call(facts, t.ast);
      /* Cloning a user-defined look-record (`&` field) is rejected (List[&T].clone() is allowed). */
      if (call_is_clone(prog, t.expr) && t.nargs > 0 && t.args[0].place < np) {
        const MsTy rty = ms_ty_unref(&prog->types, fn->places.ptr[t.args[0].place].ty);
        if (ms_ty_kind(&prog->types, rty) == MS_TY_TYPE && !ms_ty_is(&prog->types, rty, MS_BUILTIN_List) &&
            !ms_ty_is(&prog->types, rty, MS_BUILTIN_Map) && !ms_ty_is(&prog->types, rty, MS_BUILTIN_Set) &&
            ms_check_look_record(prog, rty)) {
          own_reportf(prog, fn->module, t.pos,
                      "a type with a `&` field borrows from another owner and cannot be cloned; clone the specific field you need");
        }
      }
      const bool mut_recv = call_mutates_recv(call);
      const HirLocal recv_root = (mut_recv && t.nargs > 0 && t.args[0].place < np)
                                     ? fn->places.ptr[t.args[0].place].root
                                     : HIR_NO_LOCAL;
      const MsTy dst_ty = t.dst < np ? fn->places.ptr[t.dst].ty : MS_TY_NONE;
      const bool is_ok_in_borrow = decl_ret_borrow && call != NULL && call->constructor &&
                                   dst_ty != MS_TY_NONE &&
                                   (ms_ty_is(&prog->types, dst_ty, MS_BUILTIN_Result) ||
                                    ms_ty_is(&prog->types, dst_ty, MS_BUILTIN_Nullable));
      const MsTy cty = call != NULL ? call->callee_ty : MS_TY_NONE;
      const bool cfn = cty != MS_TY_NONE && ms_ty_kind(&prog->types, cty) == MS_TY_FUNCTION;
      for (uint32_t k = 0; k < t.nargs; k++) {
        if (t.args[k].place >= np) continue;
        const HirPlace ap = fn->places.ptr[t.args[k].place];
        const HirLocal ar = ap.root;
        /* Rule B: Passing borrowed value to explicit `move` param or non-ref constructor field. */
        bool callee_takes = false;
        if (call != NULL && !is_ok_in_borrow) {
          for (uint32_t ci = 0; ci < call->arg_count; ci++) {
            if (call->args[ci].source == MS_ARG_WRITTEN && call->args[ci].node.node == t.args[k].ast) {
              const bool is_ref_arg = ms_facts_conversion_of(facts, t.args[k].ast, MS_CONV_REF) != NULL ||
                                      ms_facts_conversion_of(facts, t.args[k].ast, MS_CONV_SHARED_BORROW) != NULL ||
                                      (cfn && ci < ms_ty_param_count(&prog->types, cty) &&
                                       is_look_or_ref(prog, ms_ty_params(&prog->types, cty)[ci].ty));
              const MsTy uap = ms_ty_unref(&prog->types, ap.ty);
              const bool clonable_var = ap.proj_len == 0 && ms_ty_kind(&prog->types, uap) == MS_TY_VARIABLE &&
                                        ms_check_property(prog, uap, MS_PROPERTY_CLONABLE);
              const bool copy_res_recv = k == 0 && ms_ty_is(&prog->types, uap, MS_BUILTIN_Result) &&
                                         dst_ty != MS_TY_NONE && is_copy_ty(prog, dst_ty);
              if (!is_ref_arg && !clonable_var && !copy_res_recv) {
                if ((call->args[ci].flags & MS_PARAM_MOVE) != 0) callee_takes = true;
                else if (call->constructor && !is_look_or_ref(prog, dst_ty)) callee_takes = true;
              }
              break;
            }
          }
        }
        if (callee_takes && !(mut_recv && k > 0 && recv_root != HIR_NO_LOCAL &&
                              st.orig_local[ar] == HIR_NO_LOCAL && !st.orig_temp[ar] && st.orig_params[ar] != 0 &&
                              hir_is_non_escaping_text_dst(prog, fn, recv_root, ap.ty))) {
          /* Allow var-param self-refill (`exchange = wrap(exchange, ...)`): target block stores t.dst back into ar. */
          bool var_refill = (fn->locals.ptr[ar].flags & HIR_LF_VAR) != 0 && t.dst < np && t.target < fn->blocks.len;
          if (var_refill) {
            var_refill = false;
            HirBlock cur_b = t.target;
            HirLocal cur_r = fn->places.ptr[t.dst].root;
            for (int hop = 0; hop < 2 && cur_b < fn->blocks.len && !var_refill; hop++) {
              const HirBlockData *tb = &fn->blocks.ptr[cur_b];
              for (size_t tsi = 0; tsi < tb->stmts.len; tsi++) {
                const HirStmt ts = tb->stmts.ptr[tsi];
                if (ts.kind == HS_ASSIGN && ts.dst < np && ts.rvalue.a.place < np &&
                    fn->places.ptr[ts.rvalue.a.place].root == cur_r) {
                  if (fn->places.ptr[ts.dst].root == ar) { var_refill = true; break; }
                  cur_r = fn->places.ptr[ts.dst].root;
                }
              }
              cur_b = tb->term.kind == HT_GOTO ? tb->term.target : HIR_NO_BLOCK;
            }
          }
          if (!var_refill) check_move_of_borrowed(prog, fn, &st, t.args[k], t.pos, reported_move);
          if (param_is_fn_type(prog, fn, ar) && (fn->locals.ptr[ar].flags & HIR_LF_MOVE) == 0 && !reported_fn_param[ar]) {
            reported_fn_param[ar] = true;
            own_reportf(prog, fn->module, t.pos,
                        "function parameter `%N` is moved here; mark it `move %N` in the signature",
                        fn->locals.ptr[ar].name, fn->locals.ptr[ar].name);
          }
        }
        /* Rule C2: Storing a borrow of a temp or shorter-lived local into a look-container. */
        if (k > 0 && recv_root != HIR_NO_LOCAL && is_look_or_ref(prog, fn->places.ptr[t.args[0].place].ty) &&
            ms_ty_kind(&prog->types, fn->places.ptr[t.args[0].place].ty) != MS_TY_CONTRACT) {
          if (!is_copy_ty(prog, ap.ty) && !st.is_const_lit[ar] &&
              (st.orig_temp[ar] || ((fn->locals.ptr[ar].flags & HIR_LF_TEMP) != 0 && !st.carries[ar]))) {
            own_reportf(prog, fn->module, t.pos,
                        "cannot store a borrow of a temporary value into `%N`; bind the owner to a local variable first",
                        local_display_name(fn, recv_root));
          } else if (st.carries[ar] && st.orig_local[ar] != HIR_NO_LOCAL &&
                     st.orig_scope[ar] > st.scope_depth[recv_root] &&
                     (recv_root < fn->nparams || hir_local_has_inner_drop(fn, st.orig_local[ar]))) {
            own_reportf(prog, fn->module, t.pos,
                        "borrowed value stored into `%N` outlives `%N`; declare `%N` in an outer scope or clone it",
                        local_display_name(fn, recv_root), local_display_name(fn, st.orig_local[ar]),
                        local_display_name(fn, st.orig_local[ar]));
          }
        }
        /* Rule E: Passing an immutable value (owned or borrowed) to a `var` parameter. */
        if (call != NULL && k < call->arg_count && (call->args[k].flags & MS_PARAM_VAR) != 0) {
          const bool var_look = (fn->locals.ptr[ar].flags & HIR_LF_VAR) != 0 && is_look_or_ref(prog, ap.ty);
          if (!var_look && st.borrowed[ar] && st.orig_imm[ar]) {
            const HirLocal imm = st.orig_imm_loc[ar];
            if (imm != HIR_NO_LOCAL && local_display_name(fn, imm) != MS_NAME_EMPTY) {
              own_reportf(prog, fn->module, t.pos,
                          "cannot pass borrow of immutable `%N` to a `var` parameter; declare `%N` as `var` or pass `var`",
                          local_display_name(fn, imm), local_display_name(fn, imm));
            }
          } else if (!var_look && !st.borrowed[ar] && (fn->locals.ptr[ar].flags & (HIR_LF_VAR | HIR_LF_TEMP | HIR_LF_MOVE)) == 0 &&
                     local_display_name(fn, ar) != MS_NAME_EMPTY && !is_copy_ty(prog, ap.ty)) {
            own_reportf(prog, fn->module, t.pos,
                        "cannot mutate immutable `%N` via a `var` parameter; declare `%N` as `var`",
                        local_display_name(fn, ar), local_display_name(fn, ar));
          }
        }
      }
    } else if (t.kind == HT_RETURN && t.value.place < np) {
      /* `?` error-propagation returns emit t.value.ast == 0: check if the probed Result was borrowed. */
      if (t.value.ast == 0) {
        if (!ret_allows_borrow) {
          HirLocal br = fn->places.ptr[t.value.place].root;
          for (size_t si = 0; !st.borrowed[br] && si < bb->stmts.len; si++) {
            const HirStmt s = bb->stmts.ptr[si];
            if (s.kind == HS_ASSIGN && s.rvalue.a.place < np && st.borrowed[fn->places.ptr[s.rvalue.a.place].root])
              br = fn->places.ptr[s.rvalue.a.place].root;
          }
          const MsTy bty = st.borrowed[br] ? ms_ty_unref(&prog->types, fn->locals.ptr[br].ty) : MS_TY_NONE;
          const uint32_t op0 = st.borrowed[br] && st.orig_params[br] != 0 ? (uint32_t)__builtin_ctzll(st.orig_params[br]) : UINT32_MAX;
          const bool err_bor = br < fn->nparams ||
              (op0 < fn->nparams && ms_ty_is(&prog->types, ms_ty_unref(&prog->types, fn->locals.ptr[op0].ty), MS_BUILTIN_Result)) ||
              (ms_ty_arg_count(&prog->types, bty) > 0 && ms_ty_is(&prog->types, ms_ty_unref(&prog->types, ms_ty_args(&prog->types, bty)[0]), MS_BUILTIN_Error));
          if (st.borrowed[br] && !reported_move[br] && err_bor && ms_ty_is(&prog->types, bty, MS_BUILTIN_Result)) {
            reported_move[br] = true;
            own_reportf(prog, fn->module, t.pos, "`?` cannot move the error out of a borrowed Result; clone it first or handle it with `match`");
          }
        }
        continue;
      }
      saw_return = true;
      const HirPlace rp = fn->places.ptr[t.value.place];
      const HirLocal rr = rp.root;
      const MsTy rty = rp.ty;
      const MsTy uret = ms_ty_unref(&prog->types, fn->ret);
      if (st.carries[rr]) any_return_borrows = true;
      const bool ret_ok = ret_allows_borrow || is_look_or_ref(prog, rty);
      const MsTy urty = ms_ty_unref(&prog->types, rty);
      bool ret_tyvar = ms_ty_kind(&prog->types, urty) == MS_TY_VARIABLE;
      if (ret_tyvar) {
        const MsTyVariable *tv = ms_ty_variable(&prog->types, urty);
        for (size_t bi2 = 0; tv != NULL && bi2 < tv->bounds.len; bi2++) {
          if (ms_ty_is(&prog->types, tv->bounds.ptr[bi2], MS_BUILTIN_Clonable)) { ret_tyvar = false; break; }
        }
      }
      if (!is_copy_ty(prog, rty) || (has_ref_result && !ret_wrapped)) {
        const bool ret_text_list = ms_ty_is(&prog->types, urty, MS_BUILTIN_List) &&
                                   ms_ty_arg_count(&prog->types, urty) == 1 &&
                                   ms_ty_ref_is_itself(&prog->types, ms_ty_args(&prog->types, urty)[0]) &&
                                   st.orig_local[rr] == HIR_NO_LOCAL && !st.orig_temp[rr];
        if (!ret_ok && (st.borrowed[rr] || (st.carries[rr] && st.orig_local[rr] != HIR_NO_LOCAL)) && !ret_tyvar &&
            !ret_text_list) {
          /* Rule B / C1: Returning a borrowed value without `&` on the result type. */
          if (has_hold_param && !has_ref_result) {
            own_reportf(prog, fn->module, t.pos,
                        "function returns a borrow of a `hold` parameter but the return type is owned; write `&` on the return type or `.clone()`");
          } else if (st.orig_local[rr] != HIR_NO_LOCAL) {
            own_reportf(prog, fn->module, t.pos,
                        "returned borrow outlives local `%N`; return an owned `.clone()` instead",
                        local_display_name(fn, st.orig_local[rr]));
          } else if (st.orig_temp[rr]) {
            own_reportf(prog, fn->module, t.pos,
                        "returned borrow outlives temporary value; return an owned `.clone()` instead");
          } else {
            const MsName nm = local_display_name(fn, rr);
            if (nm != MS_NAME_EMPTY) {
              own_reportf(prog, fn->module, t.pos,
                          "cannot return borrowed value `%N`; call `.clone()` to return an owned copy, or mark the source parameter `hold`",
                          nm);
            } else {
              own_reportf(prog, fn->module, t.pos,
                          "cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`");
            }
          }
        } else if (ret_ok) {
          /* Rule C1: Returning a declared `&` borrow or look-record: cannot borrow local/temp or non-hold param. */
          if (st.orig_local[rr] != HIR_NO_LOCAL) {
            own_reportf(prog, fn->module, t.pos,
                        "returned borrow outlives local `%N`; return an owned value or borrow from a `hold` parameter",
                        local_display_name(fn, st.orig_local[rr]));
          } else if (st.orig_temp[rr]) {
            own_reportf(prog, fn->module, t.pos,
                        "returned borrow outlives temporary value; bind the owner to a `hold` parameter or return an owned value");
          } else if (st.carries[rr] && (st.orig_params[rr] & ~hold_mask) != 0 &&
                     ((hir_ty_needs_drop(prog, urty) &&
                       (ms_ty_kind(&prog->types, urty) != MS_TY_VARIABLE ||
                        ms_ty_variable(&prog->types, urty)->bounds.len == 0)) ||
                      is_look_or_ref(prog, urty))) {
            uint64_t bad = st.orig_params[rr] & ~hold_mask;
            for (uint32_t p = 0; p < fn->nparams && p < 60; p++) {
              if (((bad >> p) & 1u) != 0) {
                own_reportf(prog, fn->module, t.pos,
                            "returned value borrows from `%N`, which is not marked `hold`; mark `%N` as `hold` or return `.clone()`",
                            fn->locals.ptr[p].name, fn->locals.ptr[p].name);
                break;
              }
            }
          } else if (has_ref_result && !ret_wrapped && !st.carries[rr] && !st.borrowed[rr] &&
                     !ms_ty_ref_is_itself(&prog->types, uret) && !ms_ty_ref_is_itself(&prog->types, rty) &&
                     !ms_ty_is(&prog->types, uret, MS_BUILTIN_Result) && !ms_ty_is(&prog->types, uret, MS_BUILTIN_Nullable) &&
                     !ms_check_look_record(prog, rty) && ms_ty_kind(&prog->types, rty) != MS_TY_CONTRACT &&
                     !ms_ty_is(&prog->types, urty, MS_BUILTIN_Result) && !ms_ty_is(&prog->types, urty, MS_BUILTIN_Nullable) &&
                     !ms_ty_is(&prog->types, urty, MS_BUILTIN_Error) && ms_ty_kind(&prog->types, urty) != MS_TY_VARIABLE &&
                     !(rr < fn->nparams && rr < 60 && ((hold_mask >> rr) & 1u) != 0)) {
            own_reportf(prog, fn->module, t.pos,
                        "a `&` result must borrow from a `hold` parameter, not a new or local value; remove `&` or return a part of a `hold` argument");
          }
        }
      }
      if (param_is_fn_type(prog, fn, rr) && (fn->locals.ptr[rr].flags & HIR_LF_MOVE) == 0 && !reported_fn_param[rr]) {
        reported_fn_param[rr] = true;
        own_reportf(prog, fn->module, t.pos, "function parameter `%N` is returned here; mark it `move %N` in the signature",
                    fn->locals.ptr[rr].name, fn->locals.ptr[rr].name);
      }
    }
  }

  if (!fn->is_lambda && decl_ret_borrow && saw_return && !any_return_borrows && !is_copy_ty(prog, fn->ret)) {
    const MsPos fpos = fn->locals.len > 0 ? fn->locals.ptr[0].pos : (MsPos){0};
    own_reportf(prog, fn->module, fpos,
                "function declares a borrowed return (`hold`/`&`) but returns an owned value; remove `hold`/`&`");
  }
  check_active_borrow_freezes(prog, fn, &st);
  ms_free(reported_move); ms_free(reported_fn_param); own_state_free(&st);
}
