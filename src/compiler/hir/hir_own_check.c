/* compiler/hir/hir_own_check.c: HIR ownership, borrow-escape, mutability, and freeze diagnostics. */
#include "compiler/hir/hir_internal.h"
#include "base/alloc.h"
#include "compiler/check/properties.h"
#include <string.h>

#define own_reportf(prog, mod, pos, ...) hir_reportf((prog), (mod), (pos), MS_CHECK_TYPE, __VA_ARGS__)
#define is_look_or_ref hir_is_look_or_ref
#define is_copy_ty hir_is_copy_ty
enum {
  OS_BORROWED = 1u << 0,
  OS_CARRIES = 1u << 1,
  OS_ORIG_TEMP = 1u << 2,
  OS_ORIG_IMM = 1u << 3,
  OS_CONST_LIT = 1u << 4,
  OS_FIELD_ALIAS = 1u << 5,
  OS_FULL_BORROW = 1u << 6,
  OS_CLONED_CAP = 1u << 7,
};
typedef struct OwnState {
  MsArena *arena;
  uint8_t *f;
  uint64_t *orig_params, **orig_locals;
  HirLocal *orig_local, *orig_imm_loc;
  uint32_t *scope_depth, *orig_scope, nw;
} OwnState;
static bool is_look_pass(const MsCheckProgram *p, MsTy ty) { return ms_check_look_record(p, ty) && !hir_ty_needs_drop(p, ty) && !ms_ty_is(&p->types, ty, MS_BUILTIN_List) && !ms_ty_is(&p->types, ty, MS_BUILTIN_Map) && !ms_ty_is(&p->types, ty, MS_BUILTIN_Set) && !ms_ty_is(&p->types, ty, MS_BUILTIN_Array); }
static bool bit_get(const uint64_t *bits, HirLocal l) { return ((bits[l / 64] >> (l % 64)) & 1u) != 0; }
static void bit_clr(uint64_t *bits, HirLocal l) { bits[l / 64] &= ~(UINT64_C(1) << (l % 64)); }
static bool bit_set(uint64_t *bits, HirLocal l) {
  const uint64_t m = UINT64_C(1) << (l % 64);
  if ((bits[l / 64] & m) != 0) return false;
  return (bits[l / 64] |= m), true;
}
static uint64_t *ensure_orig_row(OwnState *st, HirLocal dst) {
  return st->orig_locals[dst] != NULL ? st->orig_locals[dst] : (st->orig_locals[dst] = MS_ARENA_NEW_ARRAY(st->arena, uint64_t, st->nw));
}
static bool os_has(const OwnState *st, HirLocal l, uint8_t bit) { return (st->f[l] & bit) != 0; }
static bool os_set(OwnState *st, HirLocal l, uint8_t bit) {
  if ((st->f[l] & bit) != 0) return false;
  return (st->f[l] |= bit), true;
}
static bool set_imm(OwnState *st, HirLocal dst, HirLocal loc) {
  if (!os_set(st, dst, OS_ORIG_IMM)) return false;
  if (st->orig_imm_loc[dst] == HIR_NO_LOCAL) st->orig_imm_loc[dst] = loc;
  return true;
}
static bool set_orig_loc(OwnState *st, HirLocal dst, HirLocal loc, uint32_t depth) {
  if (loc == HIR_NO_LOCAL) return false;
  bool chg = bit_set(ensure_orig_row(st, dst), loc);
  if (st->orig_local[dst] == HIR_NO_LOCAL || depth > st->orig_scope[dst]) {
    st->orig_local[dst] = loc;
    st->orig_scope[dst] = depth;
    chg = true;
  }
  return chg;
}
static bool merge_origin(MsCheckProgram *prog, OwnState *st, const HirFunc *fn, HirLocal dst, HirLocal src,
                         bool include_src_as_origin, bool *loc_chg_out) {
  bool chg = false, lchg = false;
  if (include_src_as_origin) {
    chg |= os_set(st, dst, OS_CARRIES | OS_FULL_BORROW);
    const uint16_t sf = fn->locals.ptr[src].flags;
    if (src < fn->nparams) {
      if (src < 60 && (st->orig_params[dst] & (UINT64_C(1) << src)) == 0) {
        st->orig_params[dst] |= UINT64_C(1) << src;
        chg = true;
      }
      if ((sf & HIR_LF_VAR) == 0) chg |= set_imm(st, dst, src);
    } else if ((sf & HIR_LF_TEMP) != 0 && !os_has(st, src, OS_CARRIES)) {
      if (!hir_is_copy_ty(prog, fn->locals.ptr[src].ty) && !os_has(st, src, OS_CONST_LIT)) {
        chg |= os_set(st, dst, OS_ORIG_TEMP);
        chg |= set_imm(st, dst, HIR_NO_LOCAL);
      }
    } else if ((sf & (HIR_LF_TEMP | HIR_LF_ALIAS)) == 0 && !os_has(st, src, OS_CONST_LIT)) {
      lchg |= set_orig_loc(st, dst, src, st->scope_depth[src]);
      if ((sf & HIR_LF_VAR) == 0) chg |= set_imm(st, dst, src);
    }
  }
  if (os_has(st, src, OS_CARRIES)) {
    chg |= os_set(st, dst, OS_CARRIES);
    if (os_has(st, src, OS_FULL_BORROW)) chg |= os_set(st, dst, OS_FULL_BORROW);
    if ((st->orig_params[dst] | st->orig_params[src]) != st->orig_params[dst]) {
      st->orig_params[dst] |= st->orig_params[src];
      chg = true;
    }
    if (os_has(st, src, OS_ORIG_TEMP)) chg |= os_set(st, dst, OS_ORIG_TEMP);
    if (os_has(st, src, OS_ORIG_IMM)) chg |= set_imm(st, dst, st->orig_imm_loc[src]);
    const uint64_t *sl = st->orig_locals[src];
    if (sl != NULL) {
      uint64_t *dl = ensure_orig_row(st, dst);
      for (uint32_t w = 0; w < st->nw; w++) {
        if ((dl[w] | sl[w]) != dl[w]) { dl[w] |= sl[w]; lchg = true; }
      }
    }
    lchg |= set_orig_loc(st, dst, st->orig_local[src], st->orig_scope[src]);
  }
  if (loc_chg_out != NULL) *loc_chg_out = lchg;
  return chg || lchg;
}

static bool call_mutates_recv(const MsCall *call) {
  return call != NULL && call->arg_count > 0 && (call->args[0].flags & MS_PARAM_VAR) != 0;
}
static MsName local_display_name(const HirFunc *fn, HirLocal loc) {
  return loc < fn->locals.len ? fn->locals.ptr[loc].name : MS_NAME_EMPTY;
}
static bool place_has_non_temp_name(const HirFunc *fn, HirLocal loc) {
  return loc < fn->locals.len && (fn->locals.ptr[loc].flags & HIR_LF_TEMP) == 0 && fn->locals.ptr[loc].name != MS_NAME_EMPTY;
}

static void check_fn_param_escape(MsCheckProgram *prog, const HirFunc *fn, HirLocal loc, MsPos pos, const char *how,
                                  const char *tail, bool *reported) {
  if (loc >= fn->nparams || fn->locals.ptr[loc].ty == MS_TY_NONE ||
      ms_ty_kind(&prog->types, fn->locals.ptr[loc].ty) != MS_TY_FUNCTION ||
      (fn->locals.ptr[loc].flags & HIR_LF_MOVE) != 0 || reported[loc]) {
    return;
  }
  reported[loc] = true;
  own_reportf(prog, fn->module, pos, "function parameter `%N` is %s; mark it `move %N`%s",
              fn->locals.ptr[loc].name, how, fn->locals.ptr[loc].name, tail);
}

static void report_imm_borrow(MsCheckProgram *prog, const HirFunc *fn, const OwnState *st, HirLocal loc, MsPos pos,
                              bool fallback_anon) {
  const HirLocal imm = st->orig_imm_loc[loc];
  if (imm != HIR_NO_LOCAL && local_display_name(fn, imm) != MS_NAME_EMPTY) {
    const bool sh = imm < fn->locals.len && ms_ty_is(&prog->types, ms_ty_unref(&prog->types, fn->locals.ptr[imm].ty), MS_BUILTIN_Shared);
    own_reportf(prog, fn->module, pos, sh ? "cannot mutate through shared borrow `%N`; call `%N.edit()` first to modify a copy-on-write borrow" : "cannot mutate or bind `var` to immutable borrow `%N`; declare `%N` as `var` or pass `var`",
                local_display_name(fn, imm), local_display_name(fn, imm));
  } else if (fallback_anon) own_reportf(prog, fn->module, pos, "cannot bind `var` to an immutable borrow; declare the owner as `var`");
}

static void check_move_of_borrowed(MsCheckProgram *prog, const HirFunc *fn, const OwnState *st, HirOperand op,
                                   MsPos pos, bool *reported) {
  if (op.place == HIR_NO_PLACE || op.place >= fn->places.len) return;
  const HirPlace pl = fn->places.ptr[op.place];
  if (pl.root >= fn->locals.len || hir_is_copy_ty(prog, pl.ty) || hir_is_look_or_ref(prog, pl.ty) ||
      !os_has(st, pl.root, OS_BORROWED) ||
      (pl.proj_len == 0 && ms_ty_kind(&prog->types, ms_ty_unref(&prog->types, pl.ty)) == MS_TY_VARIABLE) ||
      reported[pl.root]) {
    return;
  }
  reported[pl.root] = true;
  const MsName nm = local_display_name(fn, pl.root);
  if (nm != MS_NAME_EMPTY) {
    own_reportf(prog, fn->module, pos, "cannot move borrowed value `%N` into a new owner; call `.clone()` to copy it, or mark the parameter `move`", nm);
  } else {
    own_reportf(prog, fn->module, pos, "cannot move a borrowed value into a new owner; call `.clone()` to copy it");
  }
}

static bool borrows_from(const OwnState *st, HirLocal h, HirLocal o) {
  return h != o && os_has(st, h, OS_CARRIES) &&
         ((st->orig_locals[h] != NULL && bit_get(st->orig_locals[h], o)) ||
          (o < 60 && ((st->orig_params[h] >> o) & 1u) != 0));
}

static uint64_t *ensure_bits_row(MsArena *a, uint64_t **rows, HirLocal dst, uint32_t nw) {
  return rows[dst] != NULL ? rows[dst] : (rows[dst] = MS_ARENA_NEW_ARRAY(a, uint64_t, nw));
}
static void bits_or_into(MsArena *a, uint64_t **rows, HirLocal dst, const uint64_t *src, uint32_t nw) {
  if (src == NULL) return;
  uint64_t *d = ensure_bits_row(a, rows, dst, nw);
  for (uint32_t w = 0; w < nw; w++) d[w] |= src[w];
}

enum { FZ_FIELD_OK = 1u << 0, FZ_ONLY_VAR_ALIAS = 1u << 1, FZ_MAP_VAL_ONLY = 1u << 2, FZ_MOVE = 1u << 3 };

static void report_freeze(MsCheckProgram *prog, const HirFunc *fn, const OwnState *st, const HirLiveSet *lv,
                          const uint64_t *cur, const HirLocal *carriers, uint32_t ncarriers, HirLocal owner,
                          HirLocal skip_holder, uint8_t mode, MsPos pos, bool *reported) {
  if (ncarriers == 0 || owner >= fn->locals.len || reported[owner]) return;
  const bool field_ok = (mode & FZ_FIELD_OK) != 0, only_var_alias = (mode & FZ_ONLY_VAR_ALIAS) != 0;
  const bool map_val_only = (mode & FZ_MAP_VAL_ONLY) != 0, is_move = (mode & FZ_MOVE) != 0;
  for (uint32_t ci = 0; ci < ncarriers; ci++) {
    const HirLocal h = carriers[ci];
    if (h == owner || h == skip_holder) continue;
    const uint32_t slot = lv->slot[h];
    if (slot == UINT32_MAX || !hir_live_bit(cur, slot) || !borrows_from(st, h, owner)) continue;
    if (map_val_only && !os_has(st, h, OS_FULL_BORROW)) continue;
    if (is_move && os_has(st, h, OS_CLONED_CAP)) continue;
    const bool is_var_alias = (fn->locals.ptr[h].flags & (HIR_LF_VAR | HIR_LF_ALIAS)) == (HIR_LF_VAR | HIR_LF_ALIAS);
    if ((only_var_alias && (!is_var_alias || os_has(st, h, OS_FIELD_ALIAS))) ||
        (field_ok && is_var_alias && os_has(st, h, OS_FIELD_ALIAS))) continue;
    reported[owner] = true;
    const MsName onm = local_display_name(fn, owner);
    if (only_var_alias) own_reportf(prog, fn->module, pos, "cannot borrow `%N` while a mutable `var` alias of it is still live; finish using the `var` alias first", onm);
    else if (is_move && onm != MS_NAME_EMPTY) own_reportf(prog, fn->module, pos, "cannot move `%N` while a borrow of it is still live; finish using the borrow first, or clone before moving", onm);
    else if (is_move) own_reportf(prog, fn->module, pos, "cannot move a value while a borrow of it is still live; finish using the borrow first");
    else if (onm != MS_NAME_EMPTY) own_reportf(prog, fn->module, pos, "cannot mutate `%N` while a borrow of it is still live; finish using the borrow first, or clone before mutating", onm);
    else own_reportf(prog, fn->module, pos, "cannot mutate a value while a borrow of it is still live; finish using the borrow first");
    return;
  }
}

static void check_move_op_freeze(MsCheckProgram *prog, const HirFunc *fn, const OwnState *st, const HirLiveSet *lv,
                                 const uint64_t *cur, const HirLocal *carriers, uint32_t ncarriers, HirOperand op,
                                 HirLocal skip_holder, MsPos pos, bool *reported) {
  if (op.mode != HIR_MOVE || op.place >= fn->places.len) return;
  const HirPlace p = fn->places.ptr[op.place];
  if (p.proj_len == 0 && !is_copy_ty(prog, p.ty)) report_freeze(prog, fn, st, lv, cur, carriers, ncarriers, p.root, skip_holder, FZ_MOVE, pos, reported);
}

static void check_active_borrow_freezes(MsArena *scratch, MsCheckProgram *prog, const HirProgram *hir,
                                        const HirFunc *fn, const OwnState *st, const HirLiveSet *lv,
                                        const HirLocal *carriers, uint32_t ncarriers) {
  const uint32_t nl = (uint32_t)fn->locals.len, nb = (uint32_t)fn->blocks.len, np = (uint32_t)fn->places.len;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
  uint64_t *cur = (ncarriers > 0 && lv->nw > 0) ? MS_ARENA_NEW_ARRAY(scratch, uint64_t, lv->nw) : NULL;
  bool *reported = MS_ARENA_NEW_ARRAY(scratch, bool, (size_t)nl + 1);
  for (uint32_t bi = 0; bi < nb; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    if (cur != NULL) memcpy(cur, lv->live_out + (size_t)bi * lv->nw, lv->nw * sizeof *cur);
    const HirTerm t = bb->term;
    if (t.kind == HT_CALL) {
      const MsCall *call = ms_facts_call(facts, t.ast);
      const HirLocal dst_r = t.dst < np ? fn->places.ptr[t.dst].root : HIR_NO_LOCAL;
      const MsTy dst_ty = t.dst < np ? fn->places.ptr[t.dst].ty : MS_TY_NONE;
      if (cur != NULL && dst_r != HIR_NO_LOCAL && fn->places.ptr[t.dst].proj_len == 0 && lv->slot[dst_r] != UINT32_MAX) bit_clr(cur, lv->slot[dst_r]);
      for (uint32_t k = 0; k < t.nargs; k++) {
        if (t.args[k].place >= np) continue;
        const HirPlace ap = fn->places.ptr[t.args[k].place];
        const HirLocal ar = ap.root;
        const bool mutates = call != NULL && k < call->arg_count && (call->args[k].flags & MS_PARAM_VAR) != 0 && (fn->locals.ptr[ar].flags & HIR_LF_VAR) != 0;
        const bool consumes = call != NULL && k < call->arg_count && ((call->args[k].flags & MS_PARAM_MOVE) != 0 || (call->constructor && !is_look_or_ref(prog, dst_ty)));
        const bool moves = !mutates && consumes && t.args[k].mode == HIR_MOVE && !is_copy_ty(prog, ap.ty);
        const bool map_val_only = mutates && ap.proj_len > 0 && ms_ty_is(&prog->types, ms_ty_unref(&prog->types, fn->locals.ptr[ar].ty), MS_BUILTIN_Map);
        const uint8_t fmode = (uint8_t)((mutates ? 0 : moves ? FZ_MOVE : FZ_ONLY_VAR_ALIAS) | (map_val_only ? FZ_MAP_VAL_ONLY : 0));
        if (cur != NULL) report_freeze(prog, fn, st, lv, cur, carriers, ncarriers, ar, dst_r, fmode, t.pos, reported);
        if (mutates && local_display_name(fn, ar) != MS_NAME_EMPTY && !reported[ar]) {
          for (uint32_t j = 0; j < t.nargs && !reported[ar]; j++) {
            if (j == k || t.args[j].place >= np) continue;
            const HirPlace jp = fn->places.ptr[t.args[j].place];
            const bool jm = call != NULL && j < call->arg_count && (call->args[j].flags & MS_PARAM_VAR) != 0 && (fn->locals.ptr[jp.root].flags & HIR_LF_VAR) != 0;
            const bool ov = ((jm || !is_copy_ty(prog, jp.ty) || ms_ty_is(&prog->types, jp.ty, MS_BUILTIN_Ref)) && hir_place_overlaps(fn, t.args[k].place, t.args[j].place)) ||
                            (ap.proj_len == 0 && borrows_from(st, jp.root, ar)) || (jp.proj_len == 0 && (fn->locals.ptr[ar].flags & HIR_LF_ALIAS) != 0 && borrows_from(st, ar, jp.root));
            if (ov) {
              reported[ar] = true;
              own_reportf(prog, fn->module, t.pos, "argument overlaps with mutated `%N` in the same call; avoid borrowing and mutating `%N` together",
                          local_display_name(fn, ar), local_display_name(fn, ar));
            }
          }
        }
      }
      if (t.value.place < np) {
        const HirLocal cal_r = fn->places.ptr[t.value.place].root;
        for (uint32_t k = 0; k < t.nargs; k++) {
          if (t.args[k].place >= np) continue;
          const HirLocal ar = fn->places.ptr[t.args[k].place].root;
          if (call != NULL && k < call->arg_count && (call->args[k].flags & MS_PARAM_VAR) != 0 && borrows_from(st, cal_r, ar) && !reported[ar]) {
            reported[ar] = true;
            own_reportf(prog, fn->module, t.pos, "cannot pass `%N` as `var` to a callable that also borrows `%N`; finish using one borrow first",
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
    if (cur == NULL) continue;
    hir_add_op_live(fn, t.value, lv->slot, cur);
    for (uint32_t k = 0; k < t.nargs; k++) hir_add_op_live(fn, t.args[k], lv->slot, cur);
    for (size_t si = bb->stmts.len; si-- > 0;) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_STORAGE_DEAD && s.local < nl && s.local >= fn->nparams) {
        const HirLocal ret_r = t.kind == HT_RETURN && t.value.place < np ? fn->places.ptr[t.value.place].root : HIR_NO_LOCAL;
        for (uint32_t ci = 0; ci < ncarriers; ci++) {
          const HirLocal h = carriers[ci]; const uint32_t slot = lv->slot[h];
          const uint16_t hf = fn->locals.ptr[h].flags; const MsTy hty = fn->locals.ptr[h].ty;
          if (h == s.local || h == ret_r || slot == UINT32_MAX || !hir_live_bit(cur, slot) || !borrows_from(st, h, s.local) || reported[h] ||
              ((hf & HIR_LF_TEMP) != 0 && (hf & (HIR_LF_ALIAS | HIR_LF_BY_REF)) == 0 && !is_look_or_ref(prog, hty) &&
               (hty == MS_TY_NONE || ms_ty_kind(&prog->types, ms_ty_unref(&prog->types, hty)) != MS_TY_FUNCTION))) continue;
          reported[h] = true; const MsName hnm = local_display_name(fn, h), snm = local_display_name(fn, s.local);
          if (hnm != MS_NAME_EMPTY) own_reportf(prog, fn->module, s.pos, "borrow `%N` outlives its owner `%N`; declare `%N` in an outer scope or clone before storing", hnm, snm, snm);
          else own_reportf(prog, fn->module, s.pos, "borrow outlives its owner `%N`; declare `%N` in an outer scope or clone before storing", snm, snm);
        }
      } else if (s.kind == HS_ASSIGN && s.dst < np) {
        const HirPlace dp = fn->places.ptr[s.dst];
        const HirLocal dr = dp.root;
        if (s.rvalue.kind == HRV_ADDR_OF && s.rvalue.flag && s.rvalue.a.place < np) {
          report_freeze(prog, fn, st, lv, cur, carriers, ncarriers, fn->places.ptr[s.rvalue.a.place].root, dr, FZ_FIELD_OK, s.pos, reported);
        } else if (dp.proj_len > 0 || (fn->locals.ptr[dr].flags & HIR_LF_VAR) != 0) {
          report_freeze(prog, fn, st, lv, cur, carriers, ncarriers, dr, HIR_NO_LOCAL, dp.proj_len > 0 ? FZ_FIELD_OK : 0, s.pos, reported);
          if (dp.proj_len > 0 && s.rvalue.a.place < np &&
              borrows_from(st, fn->places.ptr[s.rvalue.a.place].root, dr) && !reported[dr]) {
            reported[dr] = true;
            own_reportf(prog, fn->module, s.pos,
                        "cannot mutate `%N` while a borrow of it is still live; finish using the borrow first",
                        local_display_name(fn, dr));
          }
        }
        if (s.rvalue.kind == HRV_MAKE_CLOSURE && hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
          const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
          for (size_t ci = 0; ci < ch->captures.len; ci++) {
            const HirLocal ol = ch->captures.ptr[ci].outer_local;
            if (ch->captures.ptr[ci].moves && ol < nl && !is_copy_ty(prog, fn->locals.ptr[ol].ty))
              report_freeze(prog, fn, st, lv, cur, carriers, ncarriers, ol, dr, FZ_MOVE, s.pos, reported);
          }
        } else if (s.rvalue.kind != HRV_USE || dp.proj_len > 0 || (fn->locals.ptr[dr].flags & HIR_LF_VAR) != 0) {
          check_move_op_freeze(prog, fn, st, lv, cur, carriers, ncarriers, s.rvalue.a, dr, s.pos, reported);
          check_move_op_freeze(prog, fn, st, lv, cur, carriers, ncarriers, s.rvalue.b, dr, s.pos, reported);
          for (uint32_t k = 0; k < s.rvalue.nargs; k++)
            check_move_op_freeze(prog, fn, st, lv, cur, carriers, ncarriers, s.rvalue.args[k], dr, s.pos, reported);
        }
        hir_live_assign_step(fn, s, lv->slot, cur);
      }
    }
  }
}

void hir_check_func_ownership(MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn) {
  if (fn == NULL || fn->module >= prog->user_modules || fn->blocks.len == 0 || fn->locals.len == 0) return;
  const uint32_t nl = (uint32_t)fn->locals.len, np = (uint32_t)fn->places.len, st_nw = (nl + 63u) / 64u;
  const MsFacts *facts = &prog->modules.ptr[fn->module].facts;
  MsArena scratch = ms_arena_new();
  OwnState st = {
      .arena = &scratch,
      .f = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, (size_t)nl + 1),
      .orig_params = MS_ARENA_NEW_ARRAY(&scratch, uint64_t, (size_t)nl + 1),
      .orig_locals = MS_ARENA_NEW_ARRAY(&scratch, uint64_t *, (size_t)nl + 1),
      .orig_local = MS_ARENA_NEW_ARRAY(&scratch, HirLocal, (size_t)nl + 1),
      .orig_imm_loc = MS_ARENA_NEW_ARRAY(&scratch, HirLocal, (size_t)nl + 1),
      .scope_depth = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, (size_t)nl + 1),
      .orig_scope = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, (size_t)nl + 1),
      .nw = st_nw,
  };
  for (uint32_t i = 0; i <= nl; i++) {
    st.orig_local[i] = HIR_NO_LOCAL;
    st.orig_imm_loc[i] = HIR_NO_LOCAL;
    if (i < nl) st.scope_depth[i] = i < fn->nparams ? 0u : fn->locals.ptr[i].pos.offset;
  }

  for (uint32_t i = 0; i < nl; i++) {
    const HirLocalInfo l = fn->locals.ptr[i];
    if (i < fn->nparams && (l.flags & HIR_LF_MOVE) == 0 && !hir_is_copy_ty(prog, l.ty)) {
      st.f[i] |= OS_BORROWED | OS_CARRIES | OS_FULL_BORROW;
      if (i < 60) st.orig_params[i] |= UINT64_C(1) << i;
      if ((l.flags & HIR_LF_VAR) == 0) set_imm(&st, i, i);
    }
  }
  for (size_t ci = 0; ci < fn->captures.len; ci++) {
    const HirLocal il = fn->captures.ptr[ci].inner_local;
    if (il < nl && !hir_is_copy_ty(prog, fn->locals.ptr[il].ty)) {
      st.f[il] |= OS_BORROWED | OS_CARRIES | OS_FULL_BORROW;
      st.orig_local[il] = il;
      if (!fn->captures.ptr[ci].moves && (fn->locals.ptr[il].flags & HIR_LF_VAR) == 0) set_imm(&st, il, il);
    }
  }
  bool has_hold_param = false, has_ref_result = false, ret_wrapped = false;
  const uint64_t hold_mask = hir_declared_hold_mask(prog, fn, &has_hold_param, &has_ref_result, &ret_wrapped);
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
        const bool dcopy = (df & (HIR_LF_ALIAS | HIR_LF_BY_REF)) == 0 &&
                           (is_copy_ty(prog, dty) || ms_ty_is(&prog->types, dty, MS_BUILTIN_Error)) && !is_look_or_ref(prog, dty);
        if (s.rvalue.kind == HRV_CONST_TEXT && (df & HIR_LF_VAR) == 0) {
          changed |= os_set(&st, dr, OS_CONST_LIT);
        } else if (s.rvalue.kind == HRV_ADDR_OF && s.rvalue.a.place < np) {
          const HirPlace ap = fn->places.ptr[s.rvalue.a.place];
          if ((df & (HIR_LF_VAR | HIR_LF_ALIAS)) == (HIR_LF_VAR | HIR_LF_ALIAS) && ap.proj_len > 0) {
            bool fp = true;
            for (uint32_t k = 0; k < ap.proj_len && fp; k++) fp = fn->projs.ptr[ap.proj_at + k].kind == HP_FIELD;
            if (fp) changed |= os_set(&st, dr, OS_FIELD_ALIAS);
          }
          if (!(s.rvalue.a.ast == 0 && !os_has(&st, ap.root, OS_BORROWED))) changed |= os_set(&st, dr, OS_BORROWED);
          changed |= merge_origin(prog, &st, fn, dr, ap.root, !os_has(&st, ap.root, OS_CARRIES) || (!os_has(&st, ap.root, OS_BORROWED) && !is_look_pass(prog, fn->locals.ptr[ap.root].ty)), NULL);
        } else if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < np) {
          const HirPlace sp = fn->places.ptr[s.rvalue.a.place];
          const HirLocal sr = sp.root;
          if (os_has(&st, sr, OS_CONST_LIT) && (df & HIR_LF_VAR) == 0) changed |= os_set(&st, dr, OS_CONST_LIT);
          const bool field_take =
              sp.proj_len > 0 &&
              ((!os_has(&st, sr, OS_BORROWED) && s.rvalue.a.mode == HIR_MOVE &&
                ((df & HIR_LF_TEMP) != 0 || fn->projs.ptr[sp.proj_at].kind != HP_FIELD)) ||
               (!has_ref_result && !fn->is_lambda && (df & HIR_LF_TEMP) != 0 && sr >= fn->nparams &&
                st.orig_params[sr] == 0 && fn->projs.ptr[sp.proj_at].kind == HP_FIELD &&
                !ms_check_holds_resource(prog, dty)) ||
               ((fn->locals.ptr[sr].flags & HIR_LF_VAR) != 0 && (df & (HIR_LF_VAR | HIR_LF_ALIAS)) == 0 && !s.rvalue.flag));
          const bool owned_var = (df & HIR_LF_VAR) != 0 && (df & HIR_LF_ALIAS) == 0 && !is_look_or_ref(prog, dty) && !os_has(&st, sr, OS_BORROWED);
          const bool iface_view = (fn->locals.ptr[sr].flags & HIR_LF_TEMP) == 0 &&
                                  ms_facts_conversion_of(facts, s.rvalue.a.ast, MS_CONV_INTERFACE_VIEW) != NULL;
          const bool field_view = sp.proj_len > 0 && !field_take && ms_check_holds_resource(prog, dty);
          const bool idx_view = sp.proj_len > 0 && fn->projs.ptr[sp.proj_at].kind == HP_INDEX && !owned_var;
          const bool src_borrowed = (os_has(&st, sr, OS_BORROWED) && !field_take) || iface_view || field_view || idx_view;
          const bool alias_write = (df & (HIR_LF_VAR | HIR_LF_ALIAS)) == (HIR_LF_VAR | HIR_LF_ALIAS) && !s.rvalue.flag;
          const bool copy_ref_part = has_ref_result && sp.proj_len > 0 && !field_take && !owned_var && !alias_write;
          if ((src_borrowed || copy_ref_part) && (!dcopy || copy_ref_part) && !owned_var && !alias_write) changed |= os_set(&st, dr, OS_BORROWED);
          if (!owned_var && !field_take && (!dcopy || copy_ref_part) && !alias_write && (src_borrowed || copy_ref_part || os_has(&st, sr, OS_CARRIES))) {
            changed |= merge_origin(prog, &st, fn, dr, sr, (src_borrowed || copy_ref_part) && (!os_has(&st, sr, OS_BORROWED) || !os_has(&st, sr, OS_CARRIES)), NULL);
          }
        } else if ((s.rvalue.kind == HRV_CONVERT || s.rvalue.kind == HRV_PROBE) && s.rvalue.a.place < np) {
          const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
          const bool ref_conv = s.rvalue.kind == HRV_CONVERT &&
                                (ms_facts_conversion_of(facts, s.rvalue.a.ast, MS_CONV_REF) != NULL ||
                                 (ms_facts_conversion_of(facts, s.rvalue.a.ast, MS_CONV_INTERFACE_VIEW) != NULL && s.rvalue.a.mode != HIR_MOVE));
          if ((os_has(&st, sr, OS_BORROWED) || ref_conv) && !dcopy) changed |= os_set(&st, dr, OS_BORROWED);
          if (!dcopy && (os_has(&st, sr, OS_BORROWED) || os_has(&st, sr, OS_CARRIES) || ref_conv)) {
            changed |= merge_origin(prog, &st, fn, dr, sr, ref_conv && (!os_has(&st, sr, OS_BORROWED) || !os_has(&st, sr, OS_CARRIES)), NULL);
          }
        } else if (s.rvalue.kind == HRV_ITER_INIT && s.rvalue.a.place < np) {
          const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
          const MsTy isty = ms_ty_unref(&prog->types, fn->places.ptr[s.rvalue.a.place].ty);
          const bool is_map = isty != MS_TY_NONE && ms_ty_is(&prog->types, isty, MS_BUILTIN_Map);
          const bool is_coll = is_map || (isty != MS_TY_NONE && (ms_ty_is(&prog->types, isty, MS_BUILTIN_List) ||
                                                                 ms_ty_is(&prog->types, isty, MS_BUILTIN_Set) ||
                                                                 ms_ty_is(&prog->types, isty, MS_BUILTIN_Array)));
          if (((s.rvalue.op == 0 || s.rvalue.op == 3) && is_coll && (os_has(&st, sr, OS_BORROWED) || is_map)) ||
              ((s.rvalue.op == 1 || s.rvalue.op == 2) && os_has(&st, sr, OS_BORROWED))) {
            changed |= os_set(&st, dr, OS_BORROWED); changed |= merge_origin(prog, &st, fn, dr, sr, !os_has(&st, sr, OS_BORROWED) || !os_has(&st, sr, OS_CARRIES), NULL);
          }
          if (s.rvalue.op == 1 && s.rvalue.b.place < np && os_has(&st, fn->places.ptr[s.rvalue.b.place].root, OS_BORROWED)) {
            const HirLocal br = fn->places.ptr[s.rvalue.b.place].root;
            changed |= os_set(&st, dr, OS_BORROWED); changed |= merge_origin(prog, &st, fn, dr, br, !os_has(&st, br, OS_BORROWED) || !os_has(&st, br, OS_CARRIES), NULL);
          }
        } else if (s.rvalue.kind == HRV_ITER_NEXT && s.rvalue.a.place < np) {
          const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
          if (os_has(&st, sr, OS_BORROWED) && !dcopy) { changed |= os_set(&st, dr, OS_BORROWED); changed |= merge_origin(prog, &st, fn, dr, sr, false, NULL); }
        } else if (s.rvalue.kind == HRV_MAKE_LIST || s.rvalue.kind == HRV_MAKE_MAP) {
          const HirOperand mops[2] = {s.rvalue.a, s.rvalue.b}, *ops = s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag ? mops : s.rvalue.args;
          for (uint32_t k = 0, nops = ops == mops ? 2u : s.rvalue.nargs; k < nops; k++) {
            if (ops[k].place >= np) continue;
            const HirLocal sr = fn->places.ptr[ops[k].place].root;
            if (os_has(&st, sr, OS_CARRIES) && is_look_or_ref(prog, dty)) changed |= merge_origin(prog, &st, fn, dr, sr, false, NULL);
          }
        } else if (s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
          const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
          const bool escapes = ms_facts_use(facts, child->node) == MS_USE_MOVE;
          for (size_t ci = 0; ci < child->captures.len; ci++) {
            const HirLocal ol = child->captures.ptr[ci].outer_local;
            if (ol < nl && !child->captures.ptr[ci].moves && (!escapes || is_look_or_ref(prog, fn->locals.ptr[ol].ty))) {
              changed |= merge_origin(prog, &st, fn, dr, ol, !os_has(&st, ol, OS_BORROWED) || !os_has(&st, ol, OS_CARRIES), NULL);
            }
          }
        } else if (s.rvalue.kind == HRV_REF) {
          if (s.rvalue.a.place < np) {
            const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
            const bool is_mut = hir_ref_is_mutating(prog, facts, s.rvalue.expr, fn->places.ptr[s.rvalue.a.place].ty);
            if ((fn->locals.ptr[sr].flags & HIR_LF_TEMP) == 0 && (s.rvalue.a.mode != HIR_MOVE || is_mut)) {
              changed |= merge_origin(prog, &st, fn, dr, sr, !os_has(&st, sr, OS_BORROWED) || !os_has(&st, sr, OS_CARRIES), NULL);
            }
          } else {
            changed |= os_set(&st, dr, OS_CONST_LIT);
          }
        }
      }
      const HirTerm t = bb->term;
      if (t.kind == HT_CALL) {
        const MsCall *call = ms_facts_call(facts, t.ast);
        for (uint32_t vi = 0; call != NULL && vi < t.nargs && vi < call->arg_count; vi++) {
          if ((call->args[vi].flags & MS_PARAM_VAR) == 0 || t.args[vi].place >= np) continue;
          const MsTy vty = fn->places.ptr[t.args[vi].place].ty;
          if (!is_look_or_ref(prog, vty) || ms_ty_kind(&prog->types, vty) == MS_TY_CONTRACT) continue;
          const HirLocal rr = fn->places.ptr[t.args[vi].place].root;
          const bool recv_var = (fn->locals.ptr[rr].flags & HIR_LF_VAR) != 0;
          for (uint32_t k = 0; k < t.nargs; k++) {
            if (k == vi || t.args[k].place >= np) continue;
            const MsTy aty = fn->places.ptr[t.args[k].place].ty;
            if (aty != MS_TY_NONE && ms_ty_kind(&prog->types, aty) == MS_TY_FUNCTION) continue;
            const HirLocal ar = fn->places.ptr[t.args[k].place].root;
            if (os_has(&st, ar, OS_CARRIES) || (!is_copy_ty(prog, aty) && !os_has(&st, ar, OS_CONST_LIT))) {
              const uint8_t pf = st.f[rr];
              const HirLocal pil = st.orig_imm_loc[rr];
              const uint64_t pp = st.orig_params[rr];
              bool lchg = false;
              (void)merge_origin(prog, &st, fn, rr, ar, !os_has(&st, ar, OS_CARRIES), &lchg);
              if (recv_var) { st.f[rr] = (uint8_t)((st.f[rr] & ~OS_ORIG_IMM) | (pf & OS_ORIG_IMM)); st.orig_imm_loc[rr] = pil; }
              if (st.f[rr] != pf || st.orig_params[rr] != pp || lchg) changed = true;
            }
          }
        }
        if (t.dst < np && call != NULL && hir_call_is_clone(prog, t.expr)) {
          const HirLocal dr = fn->places.ptr[t.dst].root;
          const MsTy dty = fn->places.ptr[t.dst].ty;
          if (t.nargs > 0 && t.args[0].place < np && dty != MS_TY_NONE &&
              ms_ty_kind(&prog->types, ms_ty_unref(&prog->types, dty)) == MS_TY_FUNCTION) {
            const HirLocal sr = fn->places.ptr[t.args[0].place].root;
            const bool borrowed_fn = sr < fn->nparams && (fn->locals.ptr[sr].flags & HIR_LF_MOVE) == 0;
            if (borrowed_fn) changed |= os_set(&st, dr, OS_BORROWED);
            changed |= merge_origin(prog, &st, fn, dr, sr, borrowed_fn, NULL);
          }
        } else if (t.dst < np && call != NULL) {
          const HirLocal dr = fn->places.ptr[t.dst].root;
          const MsTy dty = fn->places.ptr[t.dst].ty;
          if (call->constructor && is_look_or_ref(prog, dty)) {
            for (uint32_t k = 0; k < t.nargs; k++) {
              if (t.args[k].place >= np) continue;
              const HirLocal sr = fn->places.ptr[t.args[k].place].root;
              if (t.args[k].mode == HIR_BORROW || os_has(&st, sr, OS_CARRIES)) {
                changed |= merge_origin(prog, &st, fn, dr, sr, t.args[k].mode == HIR_BORROW && !os_has(&st, sr, OS_CARRIES), NULL);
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
              for (uint32_t k = 0; k < call->arg_count && k < 63; k++) if ((call->args[k].flags & MS_PARAM_HOLD) != 0) cm |= HIR_RESULT_BORROWED | (UINT64_C(1) << k);
              const bool fb = is_look_or_ref(prog, dty) && (cm & HIR_RESULT_BORROWED) == 0;
              for (uint32_t k = 0; fb && k < t.nargs && k < 63; k++) if (t.args[k].place < np && os_has(&st, fn->places.ptr[t.args[k].place].root, OS_CARRIES)) cm |= HIR_RESULT_BORROWED | (UINT64_C(1) << k);
            }
            const bool ret_place = pk != HIR_PLACE_NONE || ref_res_ty || (cm & HIR_RESULT_BORROWED) != 0;
            bool owned_take = false;
            if (ret_place && t.nargs > 0 && t.args[0].place < np) {
              const HirLocal r0 = fn->places.ptr[t.args[0].place].root;
              const MsTy r0ty = ms_ty_unref(&prog->types, fn->places.ptr[t.args[0].place].ty);
              const bool is_res_opt = ms_ty_is(&prog->types, r0ty, MS_BUILTIN_Result) || ms_ty_is(&prog->types, r0ty, MS_BUILTIN_Nullable);
              const bool is_anon = (fn->locals.ptr[r0].flags & HIR_LF_TEMP) != 0 || fn->locals.ptr[r0].name == MS_NAME_EMPTY;
              const bool fluent = !ms_ty_ref_is_itself(&prog->types, r0ty) && ms_ty_unref(&prog->types, dty) == r0ty &&
                                  !hir_def_is_self_recursive(prog, ms_check_def_of(prog, r0ty));
              owned_take = !os_has(&st, r0, OS_BORROWED) &&
                           ((is_res_opt && t.args[0].mode == HIR_MOVE) || (os_has(&st, r0, OS_CONST_LIT) && is_anon) ||
                            (!has_ref_result && is_anon && (is_res_opt || fluent)));
            }
            const bool shared_get =
                ret_place && !owned_take && !call_mutates_recv(call) && t.nargs > 0 && t.args[0].place < np &&
                ms_ty_is(&prog->types, ms_ty_unref(&prog->types, fn->places.ptr[t.args[0].place].ty), MS_BUILTIN_Shared);
            const bool map_keys_call =
                ret_place && !owned_take && call->callee.kind == MS_REF_METHOD && t.nargs == 1 &&
                t.args[0].place < np && t.expr != NULL && t.expr->kind == MS_E_CALL &&
                t.expr->u.call.callee != NULL && t.expr->u.call.callee->kind == MS_E_MEMBER &&
                ms_span_is_text(ms_names_span(prog->names, t.expr->u.call.callee->u.member.name), "keys") &&
                ms_ty_is(&prog->types, ms_ty_unref(&prog->types, fn->places.ptr[t.args[0].place].ty), MS_BUILTIN_Map);
            if (ret_place && !owned_take && (!is_copy_ty(prog, dty) || shared_get || ref_res_ty)) {
              changed |= os_set(&st, dr, OS_BORROWED);
              bool any_arg = false;
              for (uint32_t k = 0; k < t.nargs && k < 63; k++) {
                if (t.args[k].place >= np || ((cm & HIR_RESULT_BORROWED) != 0 && ((cm >> k) & 1u) == 0)) continue;
                if ((cm & HIR_RESULT_BORROWED) == 0 && ms_ty_is(&prog->types, ms_ty_unref(&prog->types, fn->places.ptr[t.args[k].place].ty), MS_BUILTIN_Ptr)) { any_arg = true; break; }
                const HirLocal sr = fn->places.ptr[t.args[k].place].root;
                const uint8_t pf = st.f[dr]; const uint64_t pp = st.orig_params[dr]; bool lchg = false;
                (void)merge_origin(prog, &st, fn, dr, sr, !os_has(&st, sr, OS_CARRIES) || (!os_has(&st, sr, OS_BORROWED) && !is_look_pass(prog, fn->locals.ptr[sr].ty)), &lchg);
                if (shared_get && k == 0) (void)set_imm(&st, dr, sr);
                if (map_keys_call && k == 0) st.f[dr] = (uint8_t)((st.f[dr] & ~OS_FULL_BORROW) | (pf & OS_FULL_BORROW));
                if (!ref_res_ty && pk == HIR_PLACE_NONE && list_ref_res && !ms_ty_is(&prog->types, ms_ty_args(&prog->types, dty)[0], MS_BUILTIN_Ref)) st.f[dr] = (uint8_t)((st.f[dr] & ~OS_ORIG_IMM) | (pf & OS_ORIG_IMM));
                if (t.value.place < np && !ms_ty_ref_is_itself(&prog->types, dty)) st.f[dr] |= OS_ORIG_TEMP;
                if (st.f[dr] != pf || st.orig_params[dr] != pp || lchg) changed = true;
                any_arg = true;
                if ((cm & HIR_RESULT_BORROWED) == 0) break;
              }
              if (!any_arg) changed |= os_set(&st, dr, OS_CARRIES);
            }
            for (uint32_t k = 0; !is_copy_ty(prog, dty) && k < t.nargs && k < call->arg_count; k++) {
              if ((call->args[k].flags & MS_PARAM_MOVE) == 0 || t.args[k].place >= np) continue;
              const HirPlace ap = fn->places.ptr[t.args[k].place];
              if (ap.ty == MS_TY_NONE || ms_ty_kind(&prog->types, ap.ty) != MS_TY_FUNCTION) continue;
              if (os_has(&st, ap.root, OS_CARRIES)) changed |= merge_origin(prog, &st, fn, dr, ap.root, false, NULL);
              for (size_t sbi = 0; sbi < bb->stmts.len; sbi++) {
                const HirStmt cs = bb->stmts.ptr[sbi];
                if (cs.kind != HS_ASSIGN || cs.rvalue.kind != HRV_MAKE_CLOSURE || cs.dst >= np ||
                    fn->places.ptr[cs.dst].root != ap.root || cs.rvalue.ref_id >= hir->funcs.len) continue;
                const HirFunc *ch = &hir->funcs.ptr[cs.rvalue.ref_id];
                const bool ch_esc = ms_facts_use(facts, ch->node) == MS_USE_MOVE;
                for (size_t ci = 0; ci < ch->captures.len; ci++) {
                  const HirLocal ol = ch->captures.ptr[ci].outer_local;
                  if (ol >= nl || ch->captures.ptr[ci].moves || is_copy_ty(prog, fn->locals.ptr[ol].ty)) continue;
                  const bool was = os_has(&st, dr, OS_CARRIES), ol_carries = os_has(&st, ol, OS_CARRIES);
                  changed |= merge_origin(prog, &st, fn, dr, ol, !ol_carries || (!os_has(&st, ol, OS_BORROWED) && !is_look_pass(prog, fn->locals.ptr[ol].ty)), NULL);
                  if (!was && ch_esc && !ol_carries && !is_look_or_ref(prog, fn->locals.ptr[ol].ty)) changed |= os_set(&st, dr, OS_CLONED_CAP);
                }
              }
            }
          }
        }
      }
    }
  }
  uint64_t *carries_mask = MS_ARENA_NEW_ARRAY(&scratch, uint64_t, st.nw);
  HirLocal *carriers = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, HirLocal, nl + 1);
  uint8_t *track_extra = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, nl + 1);
  uint32_t ncarriers = 0;
  for (uint32_t i = 0; i < nl; i++) {
    if (os_has(&st, i, OS_CARRIES)) {
      if (os_has(&st, i, OS_BORROWED) || is_look_pass(prog, fn->locals.ptr[i].ty)) bit_set(carries_mask, i);
      carriers[ncarriers++] = i;
      track_extra[i] = 1;
    }
  }
  for (uint32_t ci = 0; ci < ncarriers; ci++) {
    const HirLocal i = carriers[ci];
    for (int hop = 0; hop < 8 && st.orig_local[i] != HIR_NO_LOCAL && os_has(&st, st.orig_local[i], OS_CARRIES) && (os_has(&st, st.orig_local[i], OS_BORROWED) || is_look_pass(prog, fn->locals.ptr[st.orig_local[i]].ty)); hop++) {
      const HirLocal next = st.orig_local[st.orig_local[i]];
      if (next == st.orig_local[i]) { st.orig_local[i] = HIR_NO_LOCAL; break; }
      st.orig_local[i] = next;
    }
    uint64_t *olb = st.orig_locals[i];
    if (olb != NULL) {
      for (uint32_t w = 0; w < st.nw; w++) olb[w] &= ~carries_mask[w];
    }
  }

  /* ---- Single-pass diagnostic checks (sharing live_in / live_out with freeze check) ---- */
  HirLiveSet lv = {0};
  hir_compute_liveness(&scratch, fn, track_extra, &lv);
  const bool decl_ret_borrow = has_hold_param || has_ref_result;
  const bool ret_allows_borrow = has_ref_result || is_look_or_ref(prog, fn->ret);
  bool saw_return = false, any_return_borrows = false, fn_returns_fn = fn->is_lambda;
  for (size_t bi = 0; !fn_returns_fn && bi < fn->blocks.len; bi++) {
    const HirTerm rt = fn->blocks.ptr[bi].term;
    if (rt.kind == HT_RETURN && rt.value.place < np) {
      const MsTy rty = ms_ty_unref(&prog->types, fn->places.ptr[rt.value.place].ty);
      if (rty != MS_TY_NONE && ms_ty_kind(&prog->types, rty) == MS_TY_FUNCTION) fn_returns_fn = true;
    }
  }
  bool *reported_move = MS_ARENA_NEW_ARRAY(&scratch, bool, (size_t)nl + 1);
  bool *reported_fn_param = MS_ARENA_NEW_ARRAY(&scratch, bool, (size_t)nl + 1);
  uint64_t **mut_mask = MS_ARENA_NEW_ARRAY(&scratch, uint64_t *, (size_t)nl + 1);
  uint64_t *call_mut_buf = MS_ARENA_NEW_ARRAY(&scratch, uint64_t, st_nw);
  HirLocal *if_var_own = MS_ARENA_NEW_ARRAY(&scratch, HirLocal, (size_t)nl + 1);
  uint8_t *var_param_aliased = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, (size_t)nl + 1);
  for (uint32_t i = 0; i <= nl; i++) if_var_own[i] = HIR_NO_LOCAL;

  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= np) continue;
      const HirPlace dp = fn->places.ptr[s.dst];
      const HirLocal dr = dp.root;
      const uint16_t df = fn->locals.ptr[dr].flags;

      if (dp.proj_len == 0 && dr < fn->nparams && (df & HIR_LF_VAR) != 0 && var_param_aliased[dr]) {
        own_reportf(prog, fn->module, s.pos, "cannot alias `var` parameter `%N` before reassigning it; clone it or mutate `%N` in place",
                    fn->locals.ptr[dr].name, fn->locals.ptr[dr].name);
      }
      if (dp.proj_len > 0 && s.rvalue.a.place < np && if_var_own[fn->places.ptr[s.rvalue.a.place].root] == dr) {
        own_reportf(prog, fn->module, s.pos, "cannot write back into `%N` while `if var` alias borrows it; mutate the alias in place",
                    fn->locals.ptr[dr].name);
      }
      if ((s.rvalue.kind == HRV_ADDR_OF || s.rvalue.kind == HRV_PROBE || s.rvalue.kind == HRV_USE) &&
          s.rvalue.a.place < np && (df & (HIR_LF_VAR | HIR_LF_ALIAS | HIR_LF_BY_REF)) == (HIR_LF_VAR | HIR_LF_ALIAS | HIR_LF_BY_REF)) {
        const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
        if_var_own[dr] = if_var_own[sr] != HIR_NO_LOCAL ? if_var_own[sr] : sr;
      }

      if (s.rvalue.kind == HRV_MAKE_LIST || s.rvalue.kind == HRV_MAKE_MAP) {
        const bool is_look_list = is_look_or_ref(prog, dp.ty);
        const HirOperand mops[2] = {s.rvalue.a, s.rvalue.b}, *ops = s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag ? mops : s.rvalue.args;
        for (uint32_t k = 0, nops = ops == mops ? 2u : s.rvalue.nargs; k < nops; k++) {
          if (!is_look_list) check_move_of_borrowed(prog, fn, &st, ops[k], s.pos, reported_move);
          if (ops[k].place < np) {
            const HirPlace ap = fn->places.ptr[ops[k].place];
            const HirLocal sr = ap.root;
            if (!is_look_list && ops[k].mode != HIR_MOVE && ms_check_holds_resource(prog, ap.ty) && !reported_move[sr]) {
              reported_move[sr] = true;
              own_reportf(prog, fn->module, s.pos, "resource `%N` is moved here but used again later; move it only at its last use", local_display_name(fn, sr));
            }
            check_fn_param_escape(prog, fn, sr, s.pos, "stored here", " in the signature", reported_fn_param);
          }
        }
      } else if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < np) {
        const HirPlace sp = fn->places.ptr[s.rvalue.a.place];
        const HirLocal sr = sp.root;
        bits_or_into(&scratch, mut_mask, dr, mut_mask[sr], st_nw);
        if (sp.proj_len == 0 && sr < fn->nparams && (fn->locals.ptr[sr].flags & HIR_LF_VAR) != 0 &&
            (df & HIR_LF_TEMP) == 0 && !is_copy_ty(prog, dp.ty)) var_param_aliased[sr] = 1;
        if ((df & HIR_LF_VAR) != 0 && (df & HIR_LF_ALIAS) == 0 && sp.proj_len > 0 &&
            fn->projs.ptr[sp.proj_at].kind == HP_FIELD && ms_check_holds_resource(prog, dp.ty)) {
          own_reportf(prog, fn->module, s.pos, "cannot bind `var` to resource field of `%N`; take it with `part := owner.field` and refill",
                      fn->locals.ptr[sr].name);
        }
        const bool var_view_only = dp.proj_len == 0 && (df & HIR_LF_VAR) != 0 &&
                                   ms_ty_ref_is_itself(&prog->types, dp.ty) && hir_var_is_view_only(fn, dr, st.f);
        const bool dst_takes_owner =
            dp.proj_len > 0 ||
            (!var_view_only && (df & HIR_LF_VAR) != 0 && (df & (HIR_LF_ALIAS | HIR_LF_BY_REF)) == 0 &&
             !is_look_or_ref(prog, dp.ty) && (os_has(&st, sr, OS_ORIG_IMM) || ms_ty_ref_is_itself(&prog->types, dp.ty)) &&
             (sp.proj_len > 0 || (fn->locals.ptr[sr].flags & HIR_LF_TEMP) == 0 || os_has(&st, sr, OS_CARRIES)));
        if (dst_takes_owner && !is_copy_ty(prog, dp.ty) && os_has(&st, sr, OS_BORROWED) &&
            !(dp.proj_len == 0 && ms_ty_is(&prog->types, ms_ty_unref(&prog->types, dp.ty), MS_BUILTIN_List) &&
              hir_is_non_escaping_text_dst(prog, fn, dr, dp.ty))) {
          check_move_of_borrowed(prog, fn, &st, s.rvalue.a, s.pos, reported_move);
        }
        if (has_ref_result && !ret_wrapped && sp.proj_len >= 2 &&
            fn->projs.ptr[sp.proj_at + sp.proj_len - 2].kind == HP_CASE && os_has(&st, sr, OS_BORROWED) &&
            local_display_name(fn, sr) != MS_NAME_EMPTY && !s.rvalue.flag && (df & HIR_LF_TEMP) != 0 &&
            !is_copy_ty(prog, dp.ty) && !reported_move[sr]) {
          reported_move[sr] = true;
          own_reportf(prog, fn->module, s.pos, "cannot unwrap borrowed `%N` with `or` into a `&` return; use `if v := ...` or `.clone()`", local_display_name(fn, sr));
        }
        if ((dp.proj_len > 0 || (df & HIR_LF_VAR) != 0) && os_has(&st, sr, OS_CARRIES) && st.orig_local[sr] != HIR_NO_LOCAL &&
            st.orig_scope[sr] > st.scope_depth[dr] && (df & HIR_LF_TEMP) == 0 &&
            (!is_copy_ty(prog, dp.ty) || (df & (HIR_LF_ALIAS | HIR_LF_BY_REF)) != 0)) {
          own_reportf(prog, fn->module, s.pos,
                      "borrowed value cannot be stored in `%N` because `%N` lives in a shorter scope; clone it or move `%N` to an outer scope",
                      local_display_name(fn, dr), local_display_name(fn, st.orig_local[sr]), local_display_name(fn, st.orig_local[sr]));
        }
        const HirLocal ol = st.orig_local[sr];
        const MsTy olty = ol != HIR_NO_LOCAL ? ms_ty_unref(&prog->types, fn->locals.ptr[ol].ty) : MS_TY_NONE;
        const bool ol_same_nonrec = olty != MS_TY_NONE && olty == ms_ty_unref(&prog->types, dp.ty) &&
                                    !hir_def_is_self_recursive(prog, ms_check_def_of(prog, olty));
        const bool closing_temp = ol != HIR_NO_LOCAL && local_display_name(fn, ol) == MS_NAME_EMPTY &&
                                  ms_check_holds_resource(prog, fn->locals.ptr[ol].ty) && !ol_same_nonrec;
        if ((((df & (HIR_LF_ALIAS | HIR_LF_BY_REF)) != 0 || ms_check_holds_resource(prog, dp.ty)) && os_has(&st, sr, OS_CARRIES) &&
             (os_has(&st, sr, OS_ORIG_TEMP) || closing_temp) && place_has_non_temp_name(fn, dr) &&
             (ol == HIR_NO_LOCAL || closing_temp) && st.orig_params[sr] == 0 && !is_look_or_ref(prog, dp.ty))) {
          own_reportf(prog, fn->module, s.pos,
                      "cannot keep a borrow of a temporary value in `%N`; bind the owner to a local variable first or call `.clone()`",
                      local_display_name(fn, dr));
        }
        if ((df & (HIR_LF_VAR | HIR_LF_ALIAS)) == (HIR_LF_VAR | HIR_LF_ALIAS) && os_has(&st, sr, OS_ORIG_IMM)) {
          report_imm_borrow(prog, fn, &st, sr, s.pos, true);
        }
      } else if (s.rvalue.kind == HRV_ADDR_OF && s.rvalue.flag && s.rvalue.a.place < np) {
        const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
        if (os_has(&st, sr, OS_BORROWED) && os_has(&st, sr, OS_ORIG_IMM)) report_imm_borrow(prog, fn, &st, sr, s.pos, false);
      } else if (s.rvalue.kind == HRV_PROBE && s.rvalue.a.place < np) {
        const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
        if (if_var_own[dr] == HIR_NO_LOCAL) if_var_own[dr] = sr;
        const MsTy sty = ms_ty_unref(&prog->types, fn->places.ptr[s.rvalue.a.place].ty);
        if (os_has(&st, sr, OS_BORROWED) && !ret_allows_borrow && ms_ty_is(&prog->types, sty, MS_BUILTIN_Result) && !reported_move[sr]) {
          reported_move[sr] = true;
          own_reportf(prog, fn->module, s.pos, "`?` cannot move the error out of borrowed Result `%N`; clone it first or handle it with `match`", local_display_name(fn, sr));
        }
      } else if (s.rvalue.kind == HRV_MAKE_CLOSURE && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *ch = &hir->funcs.ptr[s.rvalue.ref_id];
        const bool ch_esc = ms_facts_use(facts, ch->node) == MS_USE_MOVE;
        bool child_esc = false;
        for (size_t fi2 = 0; !ch_esc && fi2 < hir->funcs.len; fi2++) {
          child_esc |= hir->funcs.ptr[fi2].parent_func == ch->id && ms_facts_use(facts, hir->funcs.ptr[fi2].node) == MS_USE_MOVE;
        }
        for (size_t ci = 0; ci < ch->captures.len; ci++) {
          const HirLocal ol = ch->captures.ptr[ci].outer_local;
          if (ol >= nl) continue;
          const MsTy oty = fn->locals.ptr[ol].ty;
          const bool moves = ch->captures.ptr[ci].moves;
          bool ol_is_cap = false;
          for (size_t cj = 0; fn->is_lambda && cj < fn->captures.len; cj++) ol_is_cap |= fn->captures.ptr[cj].inner_local == ol;
          if (ch_esc) {
            if (!moves && (is_look_or_ref(prog, oty) || (os_has(&st, ol, OS_CARRIES) && !is_copy_ty(prog, oty) && !ms_check_property(prog, oty, MS_PROPERTY_CLONABLE)))) {
              own_reportf(prog, fn->module, s.pos, "escaping closure cannot capture borrowed value `%N`; clone it before the closure or keep the closure local", local_display_name(fn, ol));
            } else if (!moves && ms_check_holds_resource(prog, oty)) {
              own_reportf(prog, fn->module, s.pos, "escaping closure cannot borrow resource `%N`; move it into the closure or keep the closure local", local_display_name(fn, ol));
            } else if (fn_returns_fn && (!moves || ol_is_cap) && !is_copy_ty(prog, oty) && place_has_non_temp_name(fn, ol) &&
                       ((lv.live_out != NULL && lv.slot[ol] != UINT32_MAX && hir_live_bit(lv.live_out + bi * lv.nw, lv.slot[ol])) ||
                        (fn->is_lambda && ol >= fn->nparams))) {
              own_reportf(prog, fn->module, s.pos, "escaping closure cannot borrow `%N`; clone `%N` first or move it at its last use", fn->locals.ptr[ol].name, fn->locals.ptr[ol].name);
            } else if (!moves) {
              check_fn_param_escape(prog, fn, ol, s.pos, "captured by an escaping closure", "", reported_fn_param);
            }
          }
          if ((ch_esc || child_esc) && (fn->locals.ptr[ol].flags & HIR_LF_VAR) != 0 &&
              fn->locals.ptr[ol].name != MS_NAME_EMPTY && is_copy_ty(prog, oty) &&
              hir_local_assigned_after(fn, bi, si, ol)) {
            own_reportf(prog, fn->module, s.pos, "escaping closure captures `var %N` which is mutated later; bind an immutable snapshot before the closure", fn->locals.ptr[ol].name);
          }
          if (((fn->locals.ptr[ol].flags & HIR_LF_VAR) != 0 || mut_mask[ol] != NULL) &&
              hir_closure_mutates_local(prog, hir, ch, ch->captures.ptr[ci].inner_local, 0)) {
            if (mut_mask[ol] != NULL) bits_or_into(&scratch, mut_mask, dr, mut_mask[ol], st_nw);
            else (void)bit_set(ensure_bits_row(&scratch, mut_mask, dr, st_nw), ol);
          }
        }
      } else if (s.rvalue.kind == HRV_REF) {
        if (s.rvalue.expr != NULL && hir_ref_stores_hold_borrow(prog, facts, s.rvalue.expr)) {
          own_reportf(prog, fn->module, s.pos, "cannot take a function value of a function/method that stores a `hold` borrow; call it directly");
        }
        if (s.rvalue.a.place < np) {
          const HirLocal sr = fn->places.ptr[s.rvalue.a.place].root;
          const MsTy sty = fn->places.ptr[s.rvalue.a.place].ty;
          const bool is_mut = hir_ref_is_mutating(prog, facts, s.rvalue.expr, sty);
          if (is_mut && ((fn->locals.ptr[sr].flags & HIR_LF_VAR) == 0 || (os_has(&st, sr, OS_BORROWED) && os_has(&st, sr, OS_ORIG_IMM)))) report_imm_borrow(prog, fn, &st, sr, s.pos, false);
          if (is_mut) (void)bit_set(ensure_bits_row(&scratch, mut_mask, dr, st_nw), sr);
          if (s.rvalue.ref_id != 0 && ms_facts_use(facts, s.rvalue.ref_id) == MS_USE_MOVE &&
              (is_mut || (s.rvalue.a.mode != HIR_MOVE && !is_copy_ty(prog, sty)) || os_has(&st, sr, OS_BORROWED) ||
               (is_look_or_ref(prog, sty) && ms_ty_kind(&prog->types, sty) != MS_TY_CONTRACT))) {
            own_reportf(prog, fn->module, s.pos, "escaping method value cannot borrow `%N`; move `%N` at its last use or wrap in a closure", local_display_name(fn, sr), local_display_name(fn, sr));
          }
        }
      } else if (s.rvalue.kind == HRV_ITER_INIT && s.rvalue.a.mode == HIR_MOVE && s.rvalue.a.place < np) {
        check_move_of_borrowed(prog, fn, &st, s.rvalue.a, s.pos, reported_move);
      }
      if (dp.proj_len > 0) {
        if (os_has(&st, dr, OS_BORROWED) && os_has(&st, dr, OS_ORIG_IMM)) {
          report_imm_borrow(prog, fn, &st, dr, s.pos, false);
        } else if ((df & (HIR_LF_VAR | HIR_LF_TEMP | HIR_LF_MOVE)) == 0) {
          const MsName nm = local_display_name(fn, dr);
          if (nm != MS_NAME_EMPTY) own_reportf(prog, fn->module, s.pos, "cannot mutate immutable `%N`; declare `%N` as `var` or pass `var`", nm, nm);
          else if (fn->is_method && dr == 0) own_reportf(prog, fn->module, s.pos, "cannot mutate field of immutable `self`; write `fn var` in the method declaration");
        }
      }
    }

    const HirTerm t = bb->term;
    if (t.kind == HT_CALL) {
      if (t.dst < np && t.nargs > 0 && t.args[0].place < np &&
          (fn->locals.ptr[fn->places.ptr[t.dst].root].flags & HIR_LF_BY_REF) != 0) {
        if_var_own[fn->places.ptr[t.dst].root] = fn->places.ptr[t.args[0].place].root;
      }
      const MsCall *call = ms_facts_call(facts, t.ast);
      if (hir_call_is_clone(prog, t.expr) && t.nargs > 0 && t.args[0].place < np) {
        const HirLocal ar = fn->places.ptr[t.args[0].place].root;
        if (t.dst < np && mut_mask[ar] != NULL) bits_or_into(&scratch, mut_mask, fn->places.ptr[t.dst].root, mut_mask[ar], st_nw);
        const MsTy rty = ms_ty_unref(&prog->types, fn->places.ptr[t.args[0].place].ty);
        if (ms_ty_kind(&prog->types, rty) == MS_TY_TYPE && !ms_ty_is(&prog->types, rty, MS_BUILTIN_List) &&
            !ms_ty_is(&prog->types, rty, MS_BUILTIN_Map) && !ms_ty_is(&prog->types, rty, MS_BUILTIN_Set) && ms_check_look_record(prog, rty)) {
          own_reportf(prog, fn->module, t.pos, "a type with a `&` field borrows from another owner and cannot be cloned; clone the specific field you need");
        }
      }
      const bool mut_recv = call_mutates_recv(call);
      const HirLocal recv_root = (mut_recv && t.nargs > 0 && t.args[0].place < np) ? fn->places.ptr[t.args[0].place].root : HIR_NO_LOCAL;
      const MsTy dst_ty = t.dst < np ? fn->places.ptr[t.dst].ty : MS_TY_NONE;
      const bool is_ok_in_borrow = decl_ret_borrow && call != NULL && call->constructor && dst_ty != MS_TY_NONE &&
                                   (ms_ty_is(&prog->types, dst_ty, MS_BUILTIN_Result) || ms_ty_is(&prog->types, dst_ty, MS_BUILTIN_Nullable));
      bool has_call_mut = false;
      memset(call_mut_buf, 0, st_nw * sizeof *call_mut_buf);
      if (t.value.place < np && mut_mask[fn->places.ptr[t.value.place].root] != NULL) {
        const uint64_t *cm = mut_mask[fn->places.ptr[t.value.place].root];
        for (uint32_t w = 0; w < st_nw; w++) { call_mut_buf[w] |= cm[w]; has_call_mut |= cm[w] != 0; }
      }
      for (uint32_t k = 0; k < t.nargs; k++) {
        if (t.args[k].place >= np) continue;
        const HirPlace ap = fn->places.ptr[t.args[k].place];
        const HirLocal ar = ap.root;
        if (call != NULL && call->constructor && ap.proj_len > 0 && ms_check_owned_array(prog, ap.ty)) {
          own_reportf(prog, fn->module, t.pos, "cannot move owned Array field out of `%N`; clone it or move the whole owner", fn->locals.ptr[ar].name);
        }
        if (call != NULL && k < call->arg_count && (call->args[k].flags & MS_PARAM_VAR) != 0 &&
            hir_call_mutates_index_key(facts, fn, &t, ar)) {
          own_reportf(prog, fn->module, t.pos, "cannot mutate index key `%N` while evaluating index store; compute the value first", fn->locals.ptr[ar].name);
        }
        for (uint32_t j = 1; k == 0 && mut_recv && j < t.nargs; j++) {
          if (t.args[j].place < np && if_var_own[fn->places.ptr[t.args[j].place].root] == ar) {
            own_reportf(prog, fn->module, t.pos, "cannot write back into `%N` while `if var` alias borrows it; mutate the alias in place", fn->locals.ptr[ar].name);
            break;
          }
        }
        const uint64_t *mm = mut_mask[ar];
        if (mm != NULL) {
          for (uint32_t w = 0; w < st_nw; w++) { call_mut_buf[w] |= mm[w]; has_call_mut |= mm[w] != 0; }
          for (uint32_t j = 0; j < t.nargs; j++) {
            if (j == k || t.args[j].place >= np) continue;
            const HirLocal jr = fn->places.ptr[t.args[j].place].root;
            HirLocal hit = bit_get(mm, jr) ? jr : HIR_NO_LOCAL;
            for (uint32_t w = 0; hit == HIR_NO_LOCAL && w < st_nw; w++) {
              for (uint64_t bits = mm[w]; bits != 0; bits &= bits - 1) {
                const HirLocal o = w * 64u + (uint32_t)__builtin_ctzll(bits);
                if (o < nl && borrows_from(&st, jr, o)) { hit = o; break; }
              }
            }
            if (hit != HIR_NO_LOCAL) {
              const MsName jn = fn->locals.ptr[hit].name;
              own_reportf(prog, fn->module, t.pos, "callable argument mutates `%N` which is also borrowed in the same call; avoid mutating `%N` during the call", jn, jn);
              break;
            }
          }
        }
        if (hir_call_arg_takes_owner(prog, facts, call, fn, &t, k, dst_ty, is_ok_in_borrow) &&
            !(mut_recv && k > 0 && recv_root != HIR_NO_LOCAL && st.orig_local[ar] == HIR_NO_LOCAL &&
              !os_has(&st, ar, OS_ORIG_TEMP) && st.orig_params[ar] != 0 && hir_is_non_escaping_text_dst(prog, fn, recv_root, ap.ty))) {
          if (!hir_call_var_refills(fn, &t, ar)) check_move_of_borrowed(prog, fn, &st, t.args[k], t.pos, reported_move);
          check_fn_param_escape(prog, fn, ar, t.pos, "moved here", " in the signature", reported_fn_param);
        }
        for (uint32_t vi = 0; call != NULL && vi < t.nargs && vi < call->arg_count; vi++) {
          if (vi == k || (call->args[vi].flags & MS_PARAM_VAR) == 0 || t.args[vi].place >= np) continue;
          const MsTy vty = fn->places.ptr[t.args[vi].place].ty;
          if (!is_look_or_ref(prog, vty) || ms_ty_kind(&prog->types, vty) == MS_TY_CONTRACT) continue;
          const HirLocal vr = fn->places.ptr[t.args[vi].place].root;
          if (!is_copy_ty(prog, ap.ty) && !os_has(&st, ar, OS_CONST_LIT) &&
              (os_has(&st, ar, OS_ORIG_TEMP) || ((fn->locals.ptr[ar].flags & HIR_LF_TEMP) != 0 && !os_has(&st, ar, OS_CARRIES)))) {
            own_reportf(prog, fn->module, t.pos, "cannot store a borrow of a temporary value into `%N`; bind the owner to a local variable first", local_display_name(fn, vr));
          } else {
            const HirLocal orig = os_has(&st, ar, OS_CARRIES) ? st.orig_local[ar]
                : (t.args[k].mode != HIR_MOVE && !is_copy_ty(prog, ap.ty) && !os_has(&st, ar, OS_CONST_LIT) && ar >= fn->nparams ? ar : HIR_NO_LOCAL);
            const uint32_t oscope = os_has(&st, ar, OS_CARRIES) ? st.orig_scope[ar] : st.scope_depth[ar];
            if (orig != HIR_NO_LOCAL && oscope > st.scope_depth[vr] && vr < fn->nparams) {
              own_reportf(prog, fn->module, t.pos, "borrowed value stored into `%N` outlives `%N`; declare `%N` in an outer scope or clone it",
                          local_display_name(fn, vr), local_display_name(fn, orig), local_display_name(fn, orig));
            }
          }
        }
        if (call != NULL && k < call->arg_count && (call->args[k].flags & MS_PARAM_VAR) != 0) {
          const bool var_look = (fn->locals.ptr[ar].flags & HIR_LF_VAR) != 0 && is_look_or_ref(prog, ap.ty) &&
                                !ms_ty_is(&prog->types, ap.ty, MS_BUILTIN_Ref);
          if (!var_look && os_has(&st, ar, OS_BORROWED) && os_has(&st, ar, OS_ORIG_IMM)) {
            report_imm_borrow(prog, fn, &st, ar, t.pos, false);
          } else if (!var_look && !os_has(&st, ar, OS_BORROWED) && (fn->locals.ptr[ar].flags & (HIR_LF_VAR | HIR_LF_TEMP | HIR_LF_MOVE)) == 0 &&
                     local_display_name(fn, ar) != MS_NAME_EMPTY && !is_copy_ty(prog, ap.ty)) {
            own_reportf(prog, fn->module, t.pos, "cannot mutate immutable `%N`; declare `%N` as `var` or pass `var`", local_display_name(fn, ar), local_display_name(fn, ar));
          }
        }
      }
      const HirLocal callee_r = t.value.place < np ? fn->places.ptr[t.value.place].root : HIR_NO_LOCAL, dst_r = t.dst < np ? fn->places.ptr[t.dst].root : HIR_NO_LOCAL;
      for (uint32_t ci = 0; has_call_mut && lv.live_in != NULL && t.target < fn->blocks.len && ci < ncarriers; ci++) {
        const HirLocal h = carriers[ci];
        const uint32_t slot = lv.slot[h];
        if (h == callee_r || h == dst_r || slot == UINT32_MAX || !hir_live_bit(lv.live_in + (size_t)t.target * lv.nw, slot) ||
            (((fn->locals.ptr[h].flags & HIR_LF_TEMP) != 0 || fn->locals.ptr[h].name == MS_NAME_EMPTY) &&
             ms_ty_kind(&prog->types, ms_ty_unref(&prog->types, fn->locals.ptr[h].ty)) == MS_TY_FUNCTION)) continue;
        bool self_arg = false;
        for (uint32_t k = 0; mut_mask[h] != NULL && k < t.nargs; k++) self_arg |= t.args[k].place < np && fn->places.ptr[t.args[k].place].root == h;
        for (uint32_t w = 0; !self_arg && w < st_nw; w++) {
          for (uint64_t bits = call_mut_buf[w]; bits != 0; bits &= bits - 1) {
            const HirLocal o = w * 64u + (uint32_t)__builtin_ctzll(bits);
            if (o < nl && borrows_from(&st, h, o)) {
              const MsName hn = fn->locals.ptr[h].name;
              own_reportf(prog, fn->module, t.pos, hn != MS_NAME_EMPTY ? "cannot invoke mutating callable while `%N` still borrows the mutated value; finish using `%N` first" : "cannot invoke mutating callable while a borrow of `%N` is still live; finish using the borrow first", hn != MS_NAME_EMPTY ? hn : local_display_name(fn, o), hn);
              ci = ncarriers; w = st_nw; break;
            }
          }
        }
      }
    } else if (t.kind == HT_RETURN && t.value.place < np) {
      if (t.value.ast == 0) {
        if (!ret_allows_borrow) {
          HirLocal br = fn->places.ptr[t.value.place].root;
          for (size_t si = 0; !os_has(&st, br, OS_BORROWED) && si < bb->stmts.len; si++) {
            const HirStmt s = bb->stmts.ptr[si];
            if (s.kind == HS_ASSIGN && s.rvalue.a.place < np && os_has(&st, fn->places.ptr[s.rvalue.a.place].root, OS_BORROWED))
              br = fn->places.ptr[s.rvalue.a.place].root;
          }
          const MsTy bty = os_has(&st, br, OS_BORROWED) ? ms_ty_unref(&prog->types, fn->locals.ptr[br].ty) : MS_TY_NONE;
          const uint32_t op0 = os_has(&st, br, OS_BORROWED) && st.orig_params[br] != 0 ? (uint32_t)__builtin_ctzll(st.orig_params[br]) : UINT32_MAX;
          const bool err_bor = br < fn->nparams ||
              (op0 < fn->nparams && hir_ty_can_hold_error(prog, fn->locals.ptr[op0].ty, 0)) ||
              (ms_ty_arg_count(&prog->types, bty) > 0 && ms_ty_is(&prog->types, ms_ty_unref(&prog->types, ms_ty_args(&prog->types, bty)[0]), MS_BUILTIN_Error));
          if (os_has(&st, br, OS_BORROWED) && !reported_move[br] && err_bor && ms_ty_is(&prog->types, bty, MS_BUILTIN_Result)) {
            reported_move[br] = true;
            own_reportf(prog, fn->module, t.pos, "`?` cannot move the error out of a borrowed Result; clone it first or handle it with `match`");
          }
        }
        continue;
      }
      saw_return = true;
      const HirPlace rp = fn->places.ptr[t.value.place];
      const HirLocal rr = rp.root;
      const MsTy rty = rp.ty, uret = ms_ty_unref(&prog->types, fn->ret), urty = ms_ty_unref(&prog->types, rty);
      if (os_has(&st, rr, OS_CARRIES)) any_return_borrows = true;
      const bool ret_ok = ret_allows_borrow || is_look_or_ref(prog, rty);
      bool ret_tyvar = ms_ty_kind(&prog->types, urty) == MS_TY_VARIABLE;
      if (ret_tyvar) {
        const MsTyVariable *tv = ms_ty_variable(&prog->types, urty);
        for (size_t bi2 = 0; tv != NULL && bi2 < tv->bounds.len; bi2++) {
          if (ms_ty_is(&prog->types, tv->bounds.ptr[bi2], MS_BUILTIN_Clonable)) { ret_tyvar = false; break; }
        }
      }
      if (!is_copy_ty(prog, rty) || has_ref_result) {
        const bool ret_text_list = ms_ty_is(&prog->types, urty, MS_BUILTIN_List) && ms_ty_arg_count(&prog->types, urty) == 1 &&
                                   ms_ty_ref_is_itself(&prog->types, ms_ty_args(&prog->types, urty)[0]) &&
                                   st.orig_local[rr] == HIR_NO_LOCAL && !os_has(&st, rr, OS_ORIG_TEMP);
        if (!ret_ok && (os_has(&st, rr, OS_BORROWED) || (os_has(&st, rr, OS_CARRIES) && st.orig_local[rr] != HIR_NO_LOCAL)) && !ret_tyvar && !ret_text_list) {
          if (st.orig_local[rr] != HIR_NO_LOCAL || os_has(&st, rr, OS_ORIG_TEMP)) {
            own_reportf(prog, fn->module, t.pos, "returned borrow outlives its owner; return an owned `.clone()` instead");
          } else {
            own_reportf(prog, fn->module, t.pos, "cannot return a borrowed value; return `.clone()`, or mark the source parameter `hold` and return `&`");
          }
        } else if (ret_ok) {
          if (st.orig_local[rr] != HIR_NO_LOCAL || os_has(&st, rr, OS_ORIG_TEMP)) {
            own_reportf(prog, fn->module, t.pos, "returned borrow outlives its owner; return an owned value or borrow from a `hold` parameter");
          } else if (os_has(&st, rr, OS_CARRIES) && (st.orig_params[rr] & ~hold_mask) != 0 &&
                     (has_ref_result || hir_ty_needs_drop(prog, urty) || is_look_or_ref(prog, urty))) {
            own_reportf(prog, fn->module, t.pos, "returned value borrows from a parameter not marked `hold`; mark the source parameter `hold` or return `.clone()`");
          } else if (has_ref_result && !ret_wrapped && os_has(&st, rr, OS_ORIG_IMM) && hold_mask != 0) {
            bool has_var_hold = false;
            for (uint32_t p = 0; p < fn->nparams && p < 60; p++) has_var_hold |= ((hold_mask >> p) & 1u) != 0 && (fn->locals.ptr[p].flags & HIR_LF_VAR) != 0;
            if (has_var_hold) own_reportf(prog, fn->module, t.pos, "cannot return an immutable borrow through a `var hold` `&` result; remove `var` from `hold` or return a mutable borrow");
          } else if (has_ref_result && !ret_wrapped && !os_has(&st, rr, OS_CARRIES) && !os_has(&st, rr, OS_BORROWED) &&
                     !ms_ty_ref_is_itself(&prog->types, uret) && !ms_ty_ref_is_itself(&prog->types, urty) &&
                     !ms_ty_is(&prog->types, uret, MS_BUILTIN_Result) && !ms_ty_is(&prog->types, uret, MS_BUILTIN_Nullable) &&
                     !ms_check_look_record(prog, rty) && ms_ty_kind(&prog->types, rty) != MS_TY_CONTRACT &&
                     !ms_ty_is(&prog->types, urty, MS_BUILTIN_Result) && !ms_ty_is(&prog->types, urty, MS_BUILTIN_Nullable) &&
                     !ms_ty_is(&prog->types, urty, MS_BUILTIN_Error) && ms_ty_kind(&prog->types, urty) != MS_TY_VARIABLE &&
                     !(rr < fn->nparams && rr < 60 && ((hold_mask >> rr) & 1u) != 0)) {
            own_reportf(prog, fn->module, t.pos, "a `&` result must borrow from a `hold` parameter; remove `&` or return a part of a `hold` argument");
          }
        }
      }
      check_fn_param_escape(prog, fn, rr, t.pos, "returned here", " in the signature", reported_fn_param);
    }
  }
  if (!fn->is_lambda && decl_ret_borrow && saw_return && !any_return_borrows && !is_copy_ty(prog, fn->ret)) {
    const MsPos fpos = fn->locals.len > 0 ? fn->locals.ptr[0].pos : (MsPos){0};
    own_reportf(prog, fn->module, fpos, "function declares a borrowed return (`hold`/`&`) but returns an owned value; remove `hold`/`&`");
  }
  check_active_borrow_freezes(&scratch, prog, hir, fn, &st, &lv, carriers, ncarriers);
  hir_check_res_closure_dups(prog, hir, fn);
  ms_arena_free(&scratch);
}
