/* compiler/lower/lower_vtable.c: interface vtables/thunks, expression conversions, and static constant collections. */
#include <stdlib.h>
#include "base/alloc.h"
#include "base/float_parse.h"
#include "compiler/lower/hir_lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_c_abi.h"
#include "compiler/check/methods.h"
#include "base/sha256.h"

/* ---- interface vtables and thunks ---- */

enum { LOWER_THUNK_PARAMS = 33 };
typedef struct {
  Lower *cx;
  const MirParam *params;
  const MirParam *target_params;
  MsTy method_ms;
  MsTy recv_ms;
  uint32_t count;
  MirValue recv_block;
  MirTy recv_ty;
} IfaceMismatch;

static void require_same_iface(MirBuilder *b, const MirValue *args, uint32_t at, uint32_t own, MirTy ret, const IfaceMismatch *owned) {
  const MirBlock yes = lower_branch_fail(b, mir_b_emit1(b, MOP_IfaceNew, args[at], (MirImm){.tag = MI_VTABLE, .a = own, .b = 2}, MIR_BOOL), false, false);
  const MsTyTable *tt = &owned->cx->program->types;
  const MsTyParam *mp = owned->method_ms != MS_TY_NONE && ms_ty_kind(tt, owned->method_ms) == MS_TY_FUNCTION
                            ? ms_ty_params(tt, owned->method_ms) : NULL;
  const size_t nmp = mp != NULL ? ms_ty_param_count(tt, owned->method_ms) : 0;
  for (uint32_t j = 1; j < owned->count; j++) {
    if (owned->target_params[j].mode != MM_MOVE) continue;
    const bool same_ty = owned->params[j].ty == owned->target_params[j].ty;
    const MsTy pms = same_ty && mp != NULL && (size_t)(j - 1) < nmp ? mp[j - 1].ty : MS_TY_NONE;
    hl_release_moved_param(owned->cx, b, args[j], owned->params[j].ty, pms);
  }
  if (owned->recv_block != MIR_NONE) {
    hl_release_moved_param(owned->cx, b, mir_b_load_or_take(b, owned->recv_block, owned->recv_ty, true),
                           owned->recv_ty, owned->recv_ms);
    mir_b_free(b, owned->recv_block);
  }
  if (ret == MIR_BOOL) mir_b_ret(b, mir_b_bconst(b, false)); else mir_b_unreachable(b);
  mir_b_switch_to(b, yes);
}

static void unwrap_iface_self(MirBuilder *b, MirValue *args, uint32_t at, MirTy target_ty, bool moved) {
  const MirValue data = mir_b_emit1(b, MOP_Leaf, args[at], mir_imm_kind(MWD_DATA), MIR_PTR);
  args[at] = target_ty == MIR_PTR ? data : mir_b_load_or_take(b, data, target_ty, moved);
}

static void release_moved_iface(MirBuilder *b, MirValue iface) {
  const MirBlock boxed = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue tag = mir_b_binop(b, MOP_And, mir_b_emit1(b, MOP_Leaf, iface, mir_imm_kind(MWD_TABLE), MIR_INT), mir_b_iconst(b, MIR_IFACE_TAG_MASK));
  mir_b_cond(b, mir_b_icmp(b, MCC_NE, tag, mir_b_iconst(b, MIR_IFACE_TAG_VIEW)), boxed, done);
  mir_b_switch_to(b, boxed);
  mir_b_free(b, mir_b_emit1(b, MOP_Leaf, iface, mir_imm_kind(MWD_DATA), MIR_PTR));
  mir_b_jmp(b, done); mir_b_switch_to(b, done); mir_b_forget(b, iface);
}

static void thunk_cleanup_moved(MirBuilder *b, const MirValue *wrapped, const bool *moved, uint32_t nparams,
                                bool takes_recv, MirValue block) {
  for (uint32_t i = 1; i < nparams; i++) if (moved[i]) release_moved_iface(b, wrapped[i]);
  if (takes_recv) mir_b_free(b, block);
}

static MirValue thunk_clone_checked(Lower *cx, MirBuilder *b, MirValue v, MirTy ty, MirValue res, uint32_t alt_id,
                                    uint32_t case_idx, const MirValue *wrapped, const bool *moved, uint32_t nparams,
                                    bool takes_recv, MirValue block) {
  const MirValue cloned = mir_b_clone(b, v, ty);
  if (mir_clone_can_unwind(cx->module, ty)) {
    if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
    const MirBlock ok = lower_branch_fail(b, mir_b_call_rt(b, cx->unwinding, NULL, 0), true, true);
    if (res != MIR_NONE) mir_b_alt_release(b, res, alt_id, case_idx, 1u);
    thunk_cleanup_moved(b, wrapped, moved, nparams, takes_recv, block);
    lower_ret_undef(b, b->func.ret_borrowed);
    mir_b_switch_to(b, ok);
  }
  return cloned;
}

static MirValue thunk_result_to_owned(Lower *cx, MirBuilder *b, MirValue res, MirTy target_ret, MirTy sig_ret,
                                      const MirValue *wrapped, const bool *moved, uint32_t nparams, bool takes_recv,
                                      MirValue block) {
  const MirTyData *sd = mir_ty_data(cx->module, target_ret), *dd = mir_ty_data(cx->module, sig_ret);
  if (sd == NULL || dd == NULL || sd->kind != MK_ALTERNATIVE || dd->kind != MK_ALTERNATIVE || sd->is_opt || dd->is_opt) return res;
  const MirAltDef *sa = &cx->module->alts.ptr[sd->id], *da = &cx->module->alts.ptr[dd->id];
  if (sa->ncases < 2 || da->ncases < 2 || sa->cases[1].nfields != 1 || da->cases[1].nfields != 1) return res;
  const MirValue tag = mir_b_alt_tag(b, res);
  const LowerPick pk = lower_pick_begin(b, mir_b_icmp(b, MCC_EQ, tag, mir_b_iconst(b, 0)), sig_ret, MM_MOVE);
  MirValue ok_res = MIR_NONE;
  if (sa->cases[0].nfields == 1 && da->cases[0].nfields == 1) {
    const MirTy ok_ty = sa->cases[0].fields[0].ty;
    const bool sa_ok_bor = mir_owns(sa->borrowed, 0);
    MirValue v = sa_ok_bor ? mir_b_alt_get(b, res, sd->id, 0, 0, ok_ty) : mir_b_alt_take(b, res, sd->id, 0, 0, ok_ty);
    if (sa_ok_bor && !mir_owns(da->borrowed, 0) && mir_needs_clone(cx->module, ok_ty)) {
      v = thunk_clone_checked(cx, b, v, ok_ty, res, sd->id, 0, wrapped, moved, nparams, takes_recv, block);
    }
    mir_b_alt_release(b, res, sd->id, 0, 1u);
    ok_res = mir_b_emit(b, MOP_AltNew, &v, 1, mir_imm_case(dd->id, 0), sig_ret);
  } else {
    mir_b_alt_release(b, res, sd->id, 0, 0u);
    ok_res = mir_b_emit(b, MOP_AltNew, NULL, 0, mir_imm_case(dd->id, 0), sig_ret);
  }
  lower_pick_else(b, &pk, ok_res);
  const MirTy ety = sa->cases[1].fields[0].ty;
  MirValue err_res = MIR_NONE;
  if (sa->ncases == 3 && mir_owns(sa->borrowed, 2)) {
    const LowerPick epk = lower_pick_begin(b, mir_b_icmp(b, MCC_EQ, tag, mir_b_iconst(b, 2)), sig_ret, MM_MOVE);
    MirValue err2 = mir_b_alt_get(b, res, sd->id, 2, 0, ety);
    if (mir_needs_clone(cx->module, ety)) {
      err2 = thunk_clone_checked(cx, b, err2, ety, res, sd->id, 2, wrapped, moved, nparams, takes_recv, block);
    }
    mir_b_alt_release(b, res, sd->id, 2, 1u);
    lower_pick_else(b, &epk, mir_b_emit(b, MOP_AltNew, &err2, 1, mir_imm_case(dd->id, 1), sig_ret));
    const MirValue err1 = mir_b_alt_take(b, res, sd->id, 1, 0, ety);
    mir_b_alt_release(b, res, sd->id, 1, 1u);
    err_res = lower_pick_end(b, &epk, mir_b_emit(b, MOP_AltNew, &err1, 1, mir_imm_case(dd->id, 1), sig_ret));
  } else {
    const bool sa_err_bor = mir_owns(sa->borrowed, 1);
    MirValue err = sa_err_bor ? mir_b_alt_get(b, res, sd->id, 1, 0, ety) : mir_b_alt_take(b, res, sd->id, 1, 0, ety);
    if (sa_err_bor && !mir_owns(da->borrowed, 1) && mir_needs_clone(cx->module, ety)) {
      err = thunk_clone_checked(cx, b, err, ety, res, sd->id, 1, wrapped, moved, nparams, takes_recv, block);
    }
    mir_b_alt_release(b, res, sd->id, 1, 1u);
    err_res = mir_b_emit(b, MOP_AltNew, &err, 1, mir_imm_case(dd->id, 1), sig_ret);
  }
  return lower_pick_end(b, &pk, err_res);
}

static uint32_t method_thunk(Lower *cx, uint32_t method, MirTy data_ty, MsTy recv_ms, MsTy method_ms, MsName name,
                             bool changes_recv, const MirMethodSig *sig, uint32_t own) {
  const MirFunc target = cx->module->funcs.ptr[method];
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)target.nparams + 1);
  __builtin_memcpy(params, target.params, target.nparams * sizeof *params);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) {
    if (sig->params[i - 1] != params[i].ty &&
        (mir_ty_data(cx->module, sig->params[i - 1])->kind == MK_IFACE || target.params[i].ty == MIR_PTR)) {
      params[i].ty = sig->params[i - 1];
    }
  }
  MirBuilder b; mir_b_init(&b, cx->module, name, params, target.nparams, sig->ret);
  b.func.kind = MFK_METHOD;
  b.func.ret_borrowed = sig->ret_borrowed && target.ret_borrowed;
  b.func.ret_view = sig->ret_view;
  b.func.linkage = ML_INTERNAL;
  MirValue stack_args[LOWER_THUNK_PARAMS] = {MIR_NONE}, stack_wrapped[LOWER_THUNK_PARAMS];
  bool stack_moved[LOWER_THUNK_PARAMS] = {0};
  const uint32_t ncap = target.nparams;
  MirValue *args = ncap <= LOWER_THUNK_PARAMS ? stack_args : ms_alloc(ncap * sizeof *args);
  MirValue *wrapped = ncap <= LOWER_THUNK_PARAMS ? stack_wrapped : ms_alloc(ncap * sizeof *wrapped);
  bool *moved = ncap <= LOWER_THUNK_PARAMS ? stack_moved : ms_alloc(ncap * sizeof *moved);
  for (uint32_t i = 0; i < ncap; i++) { args[i] = MIR_NONE; wrapped[i] = MIR_NONE; moved[i] = false; }
  mir_b_params(&b, args, target.nparams);
  const MirValue block = args[0];
  const bool by_addr = changes_recv || target.params[0].ty == MIR_PTR;
  const bool takes_recv = !by_addr && target.params[0].mode == MM_MOVE;
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) {
    if (params[i].ty != target.params[i].ty && mir_ty_data(cx->module, params[i].ty)->kind == MK_IFACE) {
      wrapped[i] = args[i];
      moved[i] = target.params[i].mode == MM_MOVE;
    }
  }
  const IfaceMismatch owned = {cx, params, target.params, method_ms, recv_ms, target.nparams,
                               takes_recv ? block : MIR_NONE, data_ty};
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) if (wrapped[i] != MIR_NONE) require_same_iface(&b, args, i, own, sig->ret, &owned);
  if (!by_addr) args[0] = mir_b_load_or_take(&b, args[0], data_ty, takes_recv);
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) if (wrapped[i] != MIR_NONE) unwrap_iface_self(&b, args, i, target.params[i].ty, moved[i]);
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) {
    if (wrapped[i] == MIR_NONE && target.params[i].ty == MIR_PTR && params[i].ty != MIR_PTR) args[i] = mir_b_ptr_of(&b, args[i]);
  }
  MirValue res = mir_b_call(&b, method, args, target.nparams);
  const MirTyData *ret_sd = mir_ty_data(cx->module, sig->ret);
  const bool self_iface_ret = ret_sd->kind == MK_IFACE && ret_sd->id == cx->module->vtables.ptr[own].iface;
  const bool clone_view_to_own = !sig->ret_view && target.ret_view && lower_is_iface_or_opt(cx->module, sig->ret);
  const bool need_adapt =
      res != MIR_NONE &&
      ((target.ret != sig->ret &&
        (target.ret == MIR_PTR || (self_iface_ret && target.ret == data_ty) ||
         (lower_result_def(cx->module, target.ret, NULL) && lower_result_def(cx->module, sig->ret, NULL)))) ||
       (target.ret == sig->ret && (target.ret_borrowed || clone_view_to_own) && !b.func.ret_borrowed &&
        mir_needs_clone(cx->module, sig->ret)));
  const uint32_t nchk = target.nparams <= sig->nparams + 1 ? target.nparams : sig->nparams + 1;
  if (need_adapt) {
    if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
    const MirBlock ok = lower_branch_fail(&b, mir_b_call_rt(&b, cx->unwinding, NULL, 0), true, true);
    thunk_cleanup_moved(&b, wrapped, moved, nchk, takes_recv, block);
    lower_ret_undef(&b, b.func.ret_borrowed);
    mir_b_switch_to(&b, ok);
  }
  if (res != MIR_NONE && target.ret != sig->ret) {
    if (target.ret == MIR_PTR && sig->ret != MIR_PTR) {
      if (self_iface_ret) {
        if (sig->ret_view) {
          res = mir_b_emit1(&b, MOP_IfaceNew, res, (MirImm){.tag = MI_VTABLE, .a = own, .b = 3u}, sig->ret);
        } else {
          res = mir_b_load(&b, res, data_ty);
          if (mir_needs_clone(cx->module, data_ty))
            res = thunk_clone_checked(cx, &b, res, data_ty, MIR_NONE, 0, 0, wrapped, moved, nchk, takes_recv, block);
          res = mir_b_emit1(&b, MOP_IfaceNew, res, (MirImm){.tag = MI_VTABLE, .a = own, .b = 0u}, sig->ret);
        }
      } else if (ret_sd->is_opt) {
        const MirTy elem = ret_sd->elem;
        const LowerPick pick = lower_pick_begin(&b, mir_b_ptr_is_null(&b, res), sig->ret,
                                                b.func.ret_borrowed ? MM_BORROW : MM_MOVE);
        lower_pick_else(&b, &pick, mir_b_opt_none(&b, sig->ret));
        MirValue val = mir_ty_data(cx->module, elem)->kind == MK_VOID ? mir_b_unit(&b) : mir_b_load(&b, res, elem);
        if (!b.func.ret_borrowed && mir_needs_clone(cx->module, elem)) {
          val = sig->ret_view && mir_ty_data(cx->module, elem)->kind == MK_IFACE
                    ? mir_b_emit1(&b, MOP_IfaceNew, val, mir_imm_none(), elem)
                    : thunk_clone_checked(cx, &b, val, elem, MIR_NONE, 0, 0, wrapped, moved, nchk, takes_recv, block);
        }
        res = lower_pick_end(&b, &pick,
                             b.func.ret_borrowed ? mir_b_opt_view(&b, val, sig->ret)
                                                 : mir_b_opt_some(&b, val, sig->ret));
      } else {
        res = ret_sd->kind == MK_VOID ? mir_b_unit(&b) : mir_b_load(&b, res, sig->ret);
        if (!b.func.ret_borrowed && mir_needs_clone(cx->module, sig->ret)) {
          res = sig->ret_view && ret_sd->kind == MK_IFACE
                    ? mir_b_emit1(&b, MOP_IfaceNew, res, mir_imm_none(), sig->ret)
                    : mir_b_clone(&b, res, sig->ret);
        }
      }
    } else if (self_iface_ret && target.ret == data_ty) {
      if (target.ret_borrowed && !sig->ret_view && mir_needs_clone(cx->module, data_ty))
        res = thunk_clone_checked(cx, &b, res, data_ty, MIR_NONE, 0, 0, wrapped, moved, nchk, takes_recv, block);
      res = mir_b_emit1(&b, MOP_IfaceNew, res,
                        (MirImm){.tag = MI_VTABLE, .a = own, .b = (sig->ret_view && target.ret_borrowed) ? 1u : 0u},
                        sig->ret);
    } else if (lower_result_def(cx->module, target.ret, NULL) && lower_result_def(cx->module, sig->ret, NULL)) {
      res = thunk_result_to_owned(cx, &b, res, target.ret, sig->ret, wrapped, moved, nchk, takes_recv, block);
    }
  } else if (res != MIR_NONE && (target.ret_borrowed || clone_view_to_own) && !b.func.ret_borrowed &&
             mir_needs_clone(cx->module, sig->ret)) {
    const MirValue cloned = mir_b_clone(&b, res, sig->ret);
    if (clone_view_to_own) mir_b_drop(&b, res);
    res = cloned;
  }
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) if (moved[i]) release_moved_iface(&b, wrapped[i]);
  if (takes_recv) mir_b_free(&b, block);
  if (args != stack_args) ms_free(args);
  if (wrapped != stack_wrapped) ms_free(wrapped);
  if (moved != stack_moved) ms_free(moved);
  mir_b_ret(&b, res);
  return lower_b_finish(&b);
}

static uint32_t native_thunk(Lower *cx, MsTy recv, MsName op_name, const MirMethodSig *sig, MirTy data_ty, MsName name, MirTy iface_ty, uint32_t own) {
  const uint32_t nparams = sig->nparams + 1;
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)nparams + 1);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  for (uint32_t i = 0; i < sig->nparams; i++) params[i + 1] = (MirParam){sig->params[i], (uint8_t)(mir_owns(sig->owned, i) ? MM_MOVE : MM_BORROW)};
  MirBuilder b;
  mir_b_init(&b, cx->module, name, params, nparams, sig->ret);
  b.func.kind = MFK_METHOD;
  b.func.ret_borrowed = sig->ret_borrowed;
  b.func.linkage = ML_INTERNAL;
  MirValue stack_args[LOWER_THUNK_PARAMS] = {MIR_NONE};
  bool stack_moved[LOWER_THUNK_PARAMS] = {0};
  MirValue *args = nparams <= LOWER_THUNK_PARAMS ? stack_args : ms_alloc(nparams * sizeof *args);
  bool *moved = nparams <= LOWER_THUNK_PARAMS ? stack_moved : ms_alloc(nparams * sizeof *moved);
  for (uint32_t i = 0; i < nparams; i++) { args[i] = MIR_NONE; moved[i] = false; }
  mir_b_params(&b, args, nparams);
  const MirValue recv_ptr = args[0];
  args[0] = mir_b_load(&b, args[0], data_ty);
  for (uint32_t i = 1; i < nparams; i++) moved[i] = params[i].ty == iface_ty && mir_owns(sig->owned, i - 1);
  const IfaceMismatch owned = {cx, params, params, MS_TY_NONE, recv, nparams, MIR_NONE, data_ty};
  for (uint32_t i = 1; i < nparams; i++) if (params[i].ty == iface_ty) require_same_iface(&b, args, i, own, sig->ret, &owned);
  for (uint32_t i = 1; i < nparams; i++) if (params[i].ty == iface_ty) unwrap_iface_self(&b, args, i, data_ty, moved[i]);
  const MsSpan op = ms_names_span(cx->program->names, op_name);
  const MirValue res = lower_hir_vtable_native(cx, &b, recv, op_name, sig, data_ty, args, sig->ret_borrowed ? recv_ptr : MIR_NONE);
  if (args != stack_args) ms_free(args);
  if (moved != stack_moved) ms_free(moved);
  if (res == MIR_NONE || cx->failed) {
    lower_b_discard(&b);
    return (void)lower_fail(cx, "the interface operation `%.*s` has no native form for its receiver type", (int)op.len, (const char *)op.ptr), MIR_NONE;
  }
  mir_b_ret(&b, res);
  return lower_b_finish(&b);
}

static uint32_t build_vtable(Lower *cx, const LowerSubst *subst, MsTy recv, MsTy iface, MsName name) {
  recv = lower_apply_subst(cx, subst, recv);
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, iface)->def);
  uint32_t *methods = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint32_t, def->operations.len + 2);
  MsName text_name = MS_NAME_EMPTY;
  if (!ms_names_find(cx->program->names, ms_span_of_text("to_string"), &text_name)) return (void)lower_fail(cx, "the text of an interface value needs `to_string`"), MIR_NONE;
  const MirTy iface_ty = lower_type(cx, subst, iface), recv_ty = lower_type(cx, subst, recv);
  const uint32_t iface_id = mir_ty_data(cx->module, iface_ty)->id;
  const MirVtable vt = {name, iface_id, methods, (uint32_t)def->operations.len + 1, recv_ty, 0, lower_vtable_type_id(cx, iface, recv), false};
  const uint32_t own = mir_add_vtable(cx->module, &vt);
  for (size_t i = 0; i <= def->operations.len; i++) {
    const MsName op = i < def->operations.len ? def->operations.ptr[i].name : text_name;
    const MsMethodEntry *entry = lower_resolve_operation(cx, recv, op);
    const MirMethodSig *sig = &cx->module->ifaces.ptr[iface_id].methods[i];
    if (entry == NULL || !ms_func_has_body(&entry->source->func)) {
      const MsSpan base = ms_names_span(&cx->module->names, name);
      methods[i] = native_thunk(cx, recv, op, sig, recv_ty, lower_fmt_name(cx, "%.*s.native.%zu", (int)base.len, (const char *)base.ptr, i), iface_ty, own);
    } else if ((methods[i] = lower_method_function(cx, entry, recv, NULL, 0, MS_TY_NONE, NULL, 0, sig->ret == MIR_PTR)) != MIR_NONE) {
      const MsSpan mn = ms_names_span(&cx->module->names, cx->module->funcs.ptr[methods[i]].name);
      methods[i] = method_thunk(cx, methods[i], recv_ty, recv, entry->ty, lower_fmt_name(cx, "%.*s.vt", (int)mn.len, (const char *)mn.ptr), entry->source->mutating, sig, own);
    }
    if (methods[i] == MIR_NONE) return MIR_NONE;
  }
  const uint32_t closer = lower_vtable_close_drop(cx, recv, recv_ty);
  if (closer != MIR_NONE) cx->module->vtables.ptr[own].close_drop = closer + 1;
  if (closer != MIR_NONE || !ms_check_property(cx->program, recv, MS_PROPERTY_CLONABLE))
    cx->module->vtables.ptr[own].deny_clone = true;
  return own;
}

uint32_t lower_vtable(Lower *cx, const LowerSubst *subst, MsTy recv, MsTy iface) {
  MsStrBuild key = ms_strbuild_new();
  ms_strbuild_append_text(&key, "vtable "); lower_type_text(cx, subst, recv, &key);
  ms_strbuild_append_text(&key, " as "); lower_type_text(cx, subst, iface, &key);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&key)), id = ms_names_intern(&cx->vtable_keys, ms_strbuild_span(&key));
  ms_strbuild_free(&key);
  if (id < cx->vtables.len) return cx->vtables.ptr[id];
  mir_idlist_push(&cx->vtables, MIR_NONE);
  const uint32_t built = build_vtable(cx, subst, recv, iface, name);
  cx->vtables.ptr[id] = built;
  return built;
}

MirValue lower_place_read(Lower *cx, MirBuilder *b, MirValue addr, MirTy ret, bool nullable, bool ret_borrowed) {
  if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
  const MirBlock ok = lower_branch_fail(b, mir_b_call_rt(b, cx->unwinding, NULL, 0), true, true);
  lower_ret_undef(b, ret_borrowed);
  mir_b_switch_to(b, ok);
  MirValue part = nullable ? lower_opt_view_at(b, addr, ret)
                           : mir_ty_data(cx->module, ret)->kind == MK_VOID ? mir_b_unit(b) : mir_b_load(b, addr, ret);
  if (!ret_borrowed && mir_needs_clone(cx->module, ret)) {
    const MirTyData *rd = mir_ty_data(cx->module, ret);
    part = rd->kind == MK_IFACE    ? mir_b_emit1(b, MOP_IfaceNew, part, mir_imm_none(), ret)
           : mir_tydata_is_alt(rd) ? mir_b_emit1(b, MOP_Conv, part, mir_imm_kind(MCA_ALT_BORROW), ret)
                                   : mir_b_clone(b, part, ret);
  }
  return part;
}

uint32_t lower_operation_reader(Lower *cx, MirTy iface_ty, uint32_t index, bool nullable, const MirTy *params, uint32_t nparams, MirTy ret) {
  const MirTyData *d = mir_ty_data(cx->module, iface_ty);
  const MirMethodSig *sig = &cx->module->ifaces.ptr[d->id].methods[index];
  const MsSpan iface = ms_names_span(&cx->module->names, cx->module->ifaces.ptr[d->id].name), op = ms_names_span(&cx->module->names, sig->name);
  MsStrBuild key = ms_strbuild_new();
  ms_strbuild_printf(&key, "%.*s.%.*s.read.%u.%u.%u", (int)iface.len, (const char *)iface.ptr, (int)op.len,
                     (const char *)op.ptr, (unsigned)iface_ty, (unsigned)ret, (unsigned)nullable);
  for (uint32_t i = 0; i < nparams; i++) ms_strbuild_printf(&key, ".%u", (unsigned)params[i]);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&key)), id = ms_names_intern(&cx->vtable_keys, ms_strbuild_span(&key));
  ms_strbuild_free(&key);
  if (id < cx->vtables.len) return cx->vtables.ptr[id];
  mir_idlist_push(&cx->vtables, MIR_NONE);
  if (nparams > LOWER_MAX_ARGS) return (void)lower_fail(cx, "an interface operation takes too many arguments"), MIR_NONE;
  MirParam *mp = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t i = 0; i < nparams; i++) mp[i] = (MirParam){params[i], (uint8_t)(i > 0 && mir_owns(sig->owned, i - 1) ? MM_MOVE : MM_BORROW)};
  const bool ret_borrowed = mir_needs_clone(cx->module, ret);
  MirBuilder b;
  mir_b_init(&b, cx->module, name, mp, nparams, ret);
  b.func.ret_borrowed = ret_borrowed;
  b.func.linkage = ML_INTERNAL;
  b.func.loc.file = MIR_NONE;
  MirValue args[LOWER_MAX_ARGS];
  mir_b_params(&b, args, nparams);
  for (uint32_t i = 1; i < nparams; i++) if (i - 1 < sig->nparams && sig->params[i - 1] == MIR_PTR && params[i] != MIR_PTR) args[i] = mir_b_ptr_of(&b, args[i]);
  const MirValue addr = mir_b_emit(&b, MOP_Call, args, nparams, (MirImm){.tag = MI_METHOD, .a = d->id, .b = index}, MIR_PTR);
  mir_b_ret(&b, lower_place_read(cx, &b, addr, ret, nullable, ret_borrowed));
  const uint32_t built = lower_b_finish(&b);
  cx->vtables.ptr[id] = built;
  return built;
}

/* ---- static constant collections ---- */

typedef struct { MirInt64List words; } ConstRecipe;
typedef struct { Lower *cx; const MsFacts *facts; bool check_ty; } ConstEval;
static bool encode_const(ConstEval *ev, const MsExpr *expr, MirTy ty, ConstRecipe *out);
static void cpush(ConstRecipe *out, int64_t w) { mir_int64list_push(&out->words, w); }
static MirTy cnode_ty(const ConstEval *ev, const MsExpr *e) {
  const LowerSubst empty = {0};
  return lower_type(ev->cx, &empty, ms_facts_type(ev->facts, e->id));
}

static const MsExpr *constant_init(ConstEval *ev, const MsExpr *expr, const MsFacts **facts) {
  const MsRef *ref = (expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER) ? ms_facts_ref(ev->facts, expr->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_CONSTANT) return NULL;
  const MsSymbolId id = fn_symbol_at(ev->cx, ref->decl);
  const MsDecl *d = id == 0 ? NULL : ev->cx->program->symbols.ptr[id].decl;
  if (d == NULL || d->kind != MS_D_CONST || d->u.konst.value == NULL) return NULL;
  *facts = ev->facts; ev->facts = &ev->cx->program->modules.ptr[ref->decl.module].facts;
  return d->u.konst.value;
}
bool lower_parse_float_lit(MsSpan text, bool is_f32, bool neg, double *out) {
  MsStrBuild clean = ms_strbuild_new();
  for (size_t i = 0; i < text.len; i++) if (text.ptr[i] != '_') ms_strbuild_append_byte(&clean, text.ptr[i]);
  double v = 0;
  bool ok = true;
  if (is_f32) {
    ms_strbuild_append_byte(&clean, '\0');
    v = (double)strtof((const char *)clean.bytes.ptr, NULL);
  } else {
    ok = ms_parse_float(ms_strbuild_span(&clean), &v) == MS_PARSE_FLOAT_OK;
  }
  ms_strbuild_free(&clean);
  if (neg) v = -v;
  if (is_f32) v = (double)(float)v;
  *out = v;
  return ok;
}
static bool literal_bits(const ConstEval *ev, const MsExpr *expr, MirTy ty, bool neg, uint64_t *bits) {
  const MsSpan text = ms_names_span(ev->cx->program->names, expr->u.sym);
  if (ty == MIR_FLOAT || ty == MIR_FLOAT32) {
    double v = 0;
    const bool ok = lower_parse_float_lit(text, ty == MIR_FLOAT32, neg, &v);
    __builtin_memcpy(bits, &v, sizeof *bits);
    return ok;
  }
  const bool ok = fn_number_bits(text, bits);
  if (neg) *bits = 0 - *bits;
  return ok;
}
static bool eval_number(ConstEval *ev, const MsExpr *expr, MirTy ty, uint64_t *bits);
static bool is_int_const_ty(MirTy ty) {
  return ty == MIR_INT || ty == MIR_INT8 || ty == MIR_INT16 || ty == MIR_INT32 ||
         ty == MIR_UINT8 || ty == MIR_UINT16 || ty == MIR_UINT32 || ty == MIR_UINT64;
}
static bool is_unsigned_const_ty(MirTy ty) {
  return ty == MIR_UINT8 || ty == MIR_UINT16 || ty == MIR_UINT32 || ty == MIR_UINT64;
}
static unsigned int_const_bits(MirTy ty) {
  if (ty == MIR_INT8 || ty == MIR_UINT8) return 8;
  if (ty == MIR_INT16 || ty == MIR_UINT16) return 16;
  if (ty == MIR_INT32 || ty == MIR_UINT32) return 32;
  return 64;
}
static bool signed_fits(int64_t v, unsigned bits) {
  if (bits >= 64) return true;
  const int64_t min = -(int64_t)(1ULL << (bits - 1));
  const int64_t max = (int64_t)((1ULL << (bits - 1)) - 1);
  return v >= min && v <= max;
}
static bool unsigned_fits(uint64_t v, unsigned bits) {
  return bits >= 64 || v <= ((1ULL << bits) - 1);
}
static bool int_binary(int op, int64_t x, int64_t y, unsigned bits, int64_t *out) {
  switch (op) {
  case MS_B_ADD: return !__builtin_add_overflow(x, y, out) && signed_fits(*out, bits);
  case MS_B_SUB: return !__builtin_sub_overflow(x, y, out) && signed_fits(*out, bits);
  case MS_B_MUL: return !__builtin_mul_overflow(x, y, out) && signed_fits(*out, bits);
  case MS_B_DIV: if (y == 0 || (x == INT64_MIN && y == -1)) return false; *out = x / y; return signed_fits(*out, bits);
  case MS_B_REM: if (y == 0) return false; *out = y == -1 ? 0 : x % y; return signed_fits(*out, bits);
  case MS_B_BITAND: *out = x & y; return true;
  case MS_B_BITOR: *out = x | y; return true;
  case MS_B_BITXOR: *out = x ^ y; return true;
  case MS_B_SHL: {
    if (y < 0 || (uint64_t)y >= bits) return false;
    const uint64_t shifted = (uint64_t)x << (unsigned)y;
    const uint64_t sign = bits < 64 && (shifted & (1ULL << (bits - 1))) != 0 ? ~((1ULL << bits) - 1) : 0;
    *out = (int64_t)(bits < 64 ? ((shifted & ((1ULL << bits) - 1)) | sign) : shifted);
    return true;
  }
  case MS_B_SHR: if (y < 0 || (uint64_t)y >= bits) return false; *out = x >> (unsigned)y; return true;
  case MS_B_USHR: {
    if (y < 0 || (uint64_t)y >= bits) return false;
    const uint64_t mask = bits < 64 ? ((1ULL << bits) - 1) : UINT64_MAX;
    const uint64_t shifted = ((uint64_t)x & mask) >> (unsigned)y;
    const uint64_t sign = bits < 64 && (shifted & (1ULL << (bits - 1))) != 0 ? ~mask : 0;
    *out = (int64_t)(shifted | sign);
    return true;
  }
  default: return false;
  }
}
static bool uint_binary(int op, uint64_t x, uint64_t y, unsigned bits, uint64_t *out) {
  const uint64_t mask = bits < 64 ? ((1ULL << bits) - 1) : UINT64_MAX;
  switch (op) {
  case MS_B_ADD: return !__builtin_add_overflow(x, y, out) && unsigned_fits(*out, bits);
  case MS_B_SUB: return !__builtin_sub_overflow(x, y, out) && unsigned_fits(*out, bits);
  case MS_B_MUL: return !__builtin_mul_overflow(x, y, out) && unsigned_fits(*out, bits);
  case MS_B_DIV: if (y == 0) return false; *out = x / y; return true;
  case MS_B_REM: if (y == 0) return false; *out = x % y; return true;
  case MS_B_BITAND: *out = (x & y) & mask; return true;
  case MS_B_BITOR: *out = (x | y) & mask; return true;
  case MS_B_BITXOR: *out = (x ^ y) & mask; return true;
  case MS_B_SHL: if (y >= bits) return false; *out = (x << (unsigned)y) & mask; return true;
  case MS_B_SHR: case MS_B_USHR: if (y >= bits) return false; *out = (x & mask) >> (unsigned)y; return true;
  default: return false;
  }
}
static bool eval_operator(ConstEval *ev, const MsExpr *e, MirTy ty, uint64_t *bits) {
  const bool un = e->kind == MS_E_UNARY;
  const bool is_int = is_int_const_ty(ty);
  if (un && e->op != MS_U_NEG && e->op != MS_U_PLUS && !(e->op == MS_U_BITNOT && is_int)) return false;
  uint64_t l = 0, r = 0;
  if (!eval_number(ev, e->u.bin.left, ty, &l)) return false;
  if (un) {
    if (e->op == MS_U_PLUS) { *bits = l; return true; }
    if (e->op == MS_U_BITNOT) {
      const unsigned w = int_const_bits(ty);
      *bits = is_unsigned_const_ty(ty) && w < 64 ? (~l & ((1ULL << w) - 1)) : ~l;
      return true;
    }
    if (is_int) {
      if (is_unsigned_const_ty(ty)) return false;
      int64_t neg = 0;
      if (__builtin_sub_overflow((int64_t)0, (int64_t)l, &neg) || !signed_fits(neg, int_const_bits(ty))) return false;
      *bits = (uint64_t)neg;
      return true;
    }
    double d = 0; __builtin_memcpy(&d, &l, sizeof d); d = -d; __builtin_memcpy(bits, &d, sizeof d);
    return true;
  }
  if (!eval_number(ev, e->u.bin.right, ty, &r)) return false;
  if (is_int) {
    const unsigned w = int_const_bits(ty);
    return is_unsigned_const_ty(ty) ? uint_binary(e->op, l, r, w, bits)
                                    : int_binary(e->op, (int64_t)l, (int64_t)r, w, (int64_t *)bits);
  }
  if (e->op != MS_B_ADD && e->op != MS_B_SUB && e->op != MS_B_MUL && e->op != MS_B_DIV) return false;
  double a = 0, b = 0; __builtin_memcpy(&a, &l, sizeof a); __builtin_memcpy(&b, &r, sizeof b);
  const double res = e->op == MS_B_ADD ? a + b : e->op == MS_B_SUB ? a - b : e->op == MS_B_MUL ? a * b : a / b;
  __builtin_memcpy(bits, &res, sizeof res);
  return true;
}
static bool eval_number(ConstEval *ev, const MsExpr *e, MirTy ty, uint64_t *bits) {
  if (e == NULL) return false;
  const MsFacts *saved = ev->facts; const MsExpr *init = constant_init(ev, e, &saved);
  if (init != NULL) { const bool ok = eval_number(ev, init, ty, bits); ev->facts = saved; return ok; }
  if (ev->check_ty && cnode_ty(ev, e) != ty) return false;
  if (e->kind == MS_E_NUMBER) {
    if (!literal_bits(ev, e, ty, false, bits)) return false;
    if (is_int_const_ty(ty)) {
      const unsigned w = int_const_bits(ty);
      if (is_unsigned_const_ty(ty) ? !unsigned_fits(*bits, w) : (*bits > (uint64_t)INT64_MAX || !signed_fits((int64_t)*bits, w))) return false;
    }
    return true;
  }
  if (e->kind == MS_E_UNARY && e->op == MS_U_NEG && e->u.bin.left->kind == MS_E_NUMBER) {
    if ((ev->check_ty && cnode_ty(ev, e->u.bin.left) != ty) || is_unsigned_const_ty(ty)) return false;
    if (!literal_bits(ev, e->u.bin.left, ty, true, bits)) return false;
    return !is_int_const_ty(ty) || signed_fits((int64_t)*bits, int_const_bits(ty));
  }
  return (e->kind == MS_E_UNARY || e->kind == MS_E_BINARY) && (is_int_const_ty(ty) || ty == MIR_FLOAT || ty == MIR_FLOAT32) && eval_operator(ev, e, ty, bits);
}
bool lower_const_number(Lower *cx, uint32_t expr_mod, const MsExpr *expr, MirTy ty, uint64_t *bits) {
  if (expr == NULL || expr_mod >= cx->program->modules.len) return false;
  ConstEval ev = {.cx = cx, .facts = &cx->program->modules.ptr[expr_mod].facts, .check_ty = false};
  return eval_number(&ev, expr, ty, bits);
}
static bool eval_text(ConstEval *ev, const MsExpr *e, MsStrBuild *text) {
  const MsFacts *saved = ev->facts; const MsExpr *init = constant_init(ev, e, &saved);
  if (init != NULL) { const bool ok = eval_text(ev, init, text); ev->facts = saved; return ok; }
  if (e->kind == MS_E_BINARY) return e->op == MS_B_ADD && cnode_ty(ev, e) == MIR_STR && eval_text(ev, e->u.bin.left, text) && eval_text(ev, e->u.bin.right, text);
  if (e->kind != MS_E_TEXT || cnode_ty(ev, e) != MIR_STR) return false;
  for (uint32_t i = 0; i < e->u.text.len; i++) {
    const MsTextPart *pt = &e->u.text.ptr[i];
    if (pt->expr == NULL) { ms_strbuild_append(text, pt->lit); continue; }
    const MirTy hole = cnode_ty(ev, pt->expr); uint64_t bits = 0;
    if (hole == MIR_STR) { if (!eval_text(ev, pt->expr, text)) return false; }
    else if (hole == MIR_INT && eval_number(ev, pt->expr, MIR_INT, &bits)) ms_strbuild_append_i64(text, (int64_t)bits);
    else if (hole == MIR_BOOL && pt->expr->kind == MS_E_BOOL) ms_strbuild_append_text(text, pt->expr->u.flag ? "true" : "false");
    else return false;
  }
  return true;
}
static bool encode_const(ConstEval *ev, const MsExpr *e, MirTy ty, ConstRecipe *out) {
  const MirTyData *d = mir_ty_data(ev->cx->module, ty);
  const MsFacts *saved = ev->facts; const MsExpr *init = constant_init(ev, e, &saved);
  if (init != NULL) { const bool ok = encode_const(ev, init, ty, out); ev->facts = saved; return ok; }
  if (d->is_opt) {
    const MirTy in = d->elem;
    if (!(in == MIR_STR || mir_is_scalar(ev->cx->module, in) || mir_ty_is_list(ev->cx->module, in, NULL) || mir_ty_is_map_or_set(ev->cx->module, in))) return false;
    if (e->kind == MS_E_NAME && lower_name_is(ev->cx, e->u.sym, "null")) { cpush(out, 0); return true; }
    cpush(out, 1); return encode_const(ev, e, in, out);
  }
  if (d->kind == MK_ALTERNATIVE) {
    const MsRef *ref = (e->kind == MS_E_NAME || e->kind == MS_E_MEMBER) ? ms_facts_ref(ev->facts, e->id) : NULL;
    const MsTy chk = ms_facts_type(ev->facts, e->id); const MirAltDef *def = &ev->cx->module->alts.ptr[d->id];
    const LowerSubst empty = {0};
    if (ref == NULL || ref->kind != MS_REF_CASE || (chk != MS_TY_NONE && lower_type(ev->cx, &empty, chk) != ty) || ref->index >= def->ncases || def->cases[ref->index].nfields != 0) return false;
    cpush(out, ref->index); return true;
  }
  if (cnode_ty(ev, e) != ty) return false;
  MirTy seq_elem = MIR_NONE;
  if (mir_ty_is_list(ev->cx->module, ty, &seq_elem)) {
    if (e->kind != MS_E_LIST) return false;
    cpush(out, e->u.list.len);
    for (uint32_t i = 0; i < e->u.list.len; i++) if (!encode_const(ev, e->u.list.ptr[i], seq_elem, out)) return false;
    return true;
  }
  MirTy map_k = MIR_NONE, map_v = MIR_NONE;
  if (mir_ty_is_map(ev->cx->module, ty, &map_k, &map_v)) {
    if (e->kind != MS_E_MAP || (map_k != MIR_INT && map_k != MIR_STR)) return false;
    const uint32_t n = e->u.map.len;
    ConstRecipe *ks = MS_ARENA_NEW_ARRAY(&ev->cx->module->arena, ConstRecipe, (size_t)n + 1), *vs = MS_ARENA_NEW_ARRAY(&ev->cx->module->arena, ConstRecipe, (size_t)n + 1);
    uint32_t dist = 0; bool ok = true;
    for (uint32_t i = 0; ok && i < n; i++) {
      ConstRecipe k = {0}, v = {0};
      ok = e->u.map.ptr[i].value != NULL && encode_const(ev, e->u.map.ptr[i].key, map_k, &k) && encode_const(ev, e->u.map.ptr[i].value, map_v, &v);
      uint32_t at = 0; while (ok && at < dist && ks[at].words.ptr[0] != k.words.ptr[0]) at++;
      if (!ok) { mir_int64list_free(&k.words); mir_int64list_free(&v.words); continue; }
      if (at == dist) { ks[dist] = k; vs[dist++] = v; } else { mir_int64list_free(&k.words); mir_int64list_free(&vs[at].words); vs[at] = v; }
    }
    if (ok) cpush(out, dist);
    for (uint32_t i = 0; i < dist; i++) {
      for (size_t w = 0; ok && w < ks[i].words.len; w++) cpush(out, ks[i].words.ptr[w]);
      for (size_t w = 0; ok && w < vs[i].words.len; w++) cpush(out, vs[i].words.ptr[w]);
      mir_int64list_free(&ks[i].words); mir_int64list_free(&vs[i].words);
    }
    return ok;
  }
  if (ty == MIR_STR) {
    MsStrBuild text = ms_strbuild_new(); const bool ok = eval_text(ev, e, &text);
    if (ok) cpush(out, (int64_t)mir_add_string(ev->cx->module, ms_strbuild_span(&text)));
    ms_strbuild_free(&text); return ok;
  }
  if (!mir_is_scalar(ev->cx->module, ty)) return false;
  uint64_t bits = 0;
  if (e->kind == MS_E_BOOL) { cpush(out, e->u.flag ? 1 : 0); return ty == MIR_BOOL; }
  if (ty == MIR_BOOL || !eval_number(ev, e, ty, &bits)) return false;
  cpush(out, (int64_t)bits); return true;
}

bool lower_constant_is_view(Lower *cx, const MsFacts *facts, const MsExpr *expr) {
  if (expr == NULL || (expr->kind != MS_E_LIST && expr->kind != MS_E_MAP)) return false;
  ConstEval ev = {.cx = cx, .facts = facts, .check_ty = true};
  const MirTy ty = cnode_ty(&ev, expr);
  if (!mir_ty_is_list(cx->module, ty, NULL) && !mir_ty_is_map_or_set(cx->module, ty)) return false;
  ConstRecipe r = {0};
  const bool ok = encode_const(&ev, expr, ty, &r) && r.words.len != 0 && r.words.ptr[0] != 0;
  mir_int64list_free(&r.words);
  return ok;
}

MirValue lower_constant_view(Lower *cx, MirBuilder *b, const MsFacts *facts, const MsExpr *expr) {
  if (expr->kind != MS_E_LIST && expr->kind != MS_E_MAP) return MIR_NONE;
  ConstEval ev = {.cx = cx, .facts = facts, .check_ty = true};
  const MirTy ty = cnode_ty(&ev, expr);
  if (!mir_ty_is_list(cx->module, ty, NULL) && !mir_ty_is_map_or_set(cx->module, ty)) return MIR_NONE;
  ConstRecipe r = {0};
  const bool ok = encode_const(&ev, expr, ty, &r) && r.words.len != 0 && r.words.ptr[0] != 0;
  uint32_t id = 0;
  if (ok) {
    MirModule *m = cx->module; const uint32_t words = (uint32_t)r.words.len;
    for (id = 0; id < m->list_consts.len; id++) {
      const MirListConst *k = &m->list_consts.ptr[id];
      if (k->ty == ty && k->words == words && __builtin_memcmp(k->recipe, r.words.ptr, words * sizeof(int64_t)) == 0) break;
    }
    if (id == m->list_consts.len) {
      int64_t *recipe = MS_ARENA_NEW_ARRAY_UNINIT(&m->arena, int64_t, words);
      __builtin_memcpy(recipe, r.words.ptr, words * sizeof(int64_t));
      mir_list_const_list_push(&m->list_consts, (MirListConst){.recipe = recipe, .words = words, .ty = ty});
    }
  }
  mir_int64list_free(&r.words);
  return ok ? mir_b_emit0(b, MOP_Const, (MirImm){.tag = MI_INT, .a = 2, .i = (int64_t)id}, ty) : MIR_NONE;
}

/* ---- vtable type IDs and test/bench entry lowering (formerly lower_file.c) ---- */

static uint64_t hex16_to_u64(const uint8_t hex[16]) {
  uint64_t acc = 0;
  for (unsigned i = 0; i < 16; i++) acc = (acc << 4) | (uint64_t)(hex[i] >= '0' && hex[i] <= '9' ? hex[i] - '0' : hex[i] - 'a' + 10);
  return acc;
}

static void hash_module_id(const MsCheckProgram *program, uint32_t module, MsSha256 *ctx) {
  if (module < program->modules.len) ms_sha256_span(ctx, ms_names_span(program->names, program->modules.ptr[module].id));
  else ms_sha256_u32(ctx, module);
}

static void hash_qual_type(const MsCheckProgram *program, MsTy ty, MsSha256 *ctx) {
  if (ty == MS_TY_NONE) { ms_sha256_u8(ctx, 0); return; }
  const MsTyTable *types = &program->types;
  const MsTyRow *row = ms_ty_row(types, ty);
  ms_sha256_u8(ctx, 1);
  ms_sha256_u8(ctx, row->kind);
  ms_sha256_u8(ctx, row->builtin);
  ms_sha256_u8(ctx, row->result_ref ? 1 : 0);
  const bool has_def = row->def != 0 && (row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE ||
                                        row->kind == MS_TY_CONTRACT || row->kind == MS_TY_NATIVE);
  if (has_def) {
    const MsDef *def = ms_defs_get(&program->defs, row->def);
    ms_sha256_u8(ctx, 2);
    if (def->symbol != 0 && def->symbol < program->symbols.len) {
      const MsSymbol *sym = &program->symbols.ptr[def->symbol];
      hash_module_id(program, sym->module, ctx);
      ms_sha256_span(ctx, ms_names_span(program->names, sym->name));
    } else {
      ms_sha256_span(ctx, ms_names_span(program->names, row->name));
    }
  } else {
    ms_sha256_u8(ctx, 1);
    ms_sha256_span(ctx, ms_names_span(program->names, row->name));
  }
  ms_sha256_u32(ctx, row->arg_count);
  const MsTy *args = ms_ty_args(types, ty);
  for (uint32_t i = 0; i < row->arg_count; i++) hash_qual_type(program, args[i], ctx);
  ms_sha256_u32(ctx, row->param_count);
  const MsTyParam *params = ms_ty_params(types, ty);
  for (uint32_t i = 0; i < row->param_count; i++) {
    ms_sha256_u8(ctx, params[i].flags);
    hash_qual_type(program, params[i].ty, ctx);
  }
  hash_qual_type(program, row->result, ctx);
}

uint64_t lower_vtable_type_id(const Lower *cx, MsTy iface, MsTy receiver) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, ms_span_of_text("ms-vt-id-v1"));
  hash_qual_type(cx->program, iface, &ctx);
  hash_qual_type(cx->program, receiver, &ctx);
  uint8_t hex[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&ctx, hex);
  const uint64_t id = hex16_to_u64(hex);
  return id != 0 ? id : 1;
}

static MsSymbolId find_scope_symbol(const MsCheckProgram *program, uint32_t module, const char *name) {
  MsName id = MS_NAME_EMPTY;
  if (!ms_names_find(program->names, ms_span_of_text(name), &id)) return 0;
  const MsSymbolId *found = ms_scope_get(&program->modules.ptr[module].scope, id);
  return found != NULL ? *found : 0;
}

/* ---- test & bench entries (`ms_lower_tests`, `ms_lower_benches`) ---- */

typedef struct TestRun {
  Lower *cx;
  uint32_t plain, run_files, driver;
  MirTy test_fn, runner_fn;
  uint32_t next_index;
  bool bench;
  MsSymbolId fixture_driver;
} TestRun;

static MsSymbolId module_symbol(const MsCheckProgram *program, const char *module, const char *name) {
  for (uint32_t i = program->user_modules; i < program->modules.len; i++) {
    if (ms_span_ends_with_text(ms_names_span(program->names, program->modules.ptr[i].file), module)) {
      return find_scope_symbol(program, i, name);
    }
  }
  return 0;
}

static uint32_t lower_sym_inst(Lower *cx, MsSymbolId sym, const MsTy *args, uint32_t nargs) {
  const LowerTarget target = lower_symbol_target(cx, sym);
  return lower_instance(cx, &target, args, nargs, NULL);
}

static void test_closure_begin(Lower *cx, MirBuilder *b, uint32_t mod, MirTy fn_ty, uint32_t *slot_out,
                               MirValue *params, uint32_t nparams) {
  *slot_out = lower_closure_func(cx, fn_ty, NULL, 0);
  const MirFunc reserved = cx->module->funcs.ptr[*slot_out];
  mir_b_init(b, cx->module, reserved.name, reserved.params, reserved.nparams, reserved.ret);
  b->func.kind = MFK_CLOSURE;
  b->func.ret_borrowed = reserved.ret_borrowed;
  b->func.loc.file = mod != MIR_NONE ? lower_file(cx, mod) : MIR_NONE;
  mir_b_params(b, params, nparams);
}

static uint32_t test_fn_finish(Lower *cx, MirBuilder *b, uint32_t slot, MirFuncKind kind, MirLinkage linkage,
                               MirValue ret, const char *err) {
  mir_b_ret(b, ret);
  if (!lower_install_built(cx, slot, b, true, kind, linkage)) {
    if (err != NULL && !cx->failed) (void)lower_fail(cx, "%s", err);
    return MIR_NONE;
  }
  return slot;
}

static uint32_t forwarding_closure(Lower *cx, MirTy fn_ty, uint32_t callee) {
  uint32_t slot = MIR_NONE;
  const uint32_t nparams = mir_ty_data(cx->module, fn_ty)->nargs + 1;
  MirValue *values = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)nparams + 1);
  MirBuilder b;
  test_closure_begin(cx, &b, MIR_NONE, fn_ty, &slot, values, nparams);
  const MirFunc reserved = cx->module->funcs.ptr[slot], target = cx->module->funcs.ptr[callee];
  const MirValue res = mir_b_call(&b, callee, values + 1, nparams - 1);
  if (res != MIR_NONE && target.ret_borrowed && !reserved.ret_borrowed && mir_needs_clone(cx->module, reserved.ret)) {
    lower_b_discard(&b);
    return lower_fail_val(cx, "a function value returns what its function borrows: the result type must say so, or the function must return an owner");
  }
  return test_fn_finish(cx, &b, slot, MFK_CLOSURE, ML_INTERNAL, res, "a forwarding closure could not be built");
}

static MirValue closures_list(Lower *cx, MirBuilder *b, const uint32_t *funcs, uint32_t count, MirTy elem_ty, MirTy list_ty) {
  MirTy seq_elem = MIR_NONE;
  (void)mir_ty_is_list(cx->module, list_ty, &seq_elem);
  if (count == 0) return lower_build_list(cx, b, list_ty, seq_elem, NULL, 0);
  MirValue *items = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, count);
  for (uint32_t i = 0; i < count; i++) items[i] = mir_b_emit0(b, MOP_ClosureNew, mir_imm_func(funcs[i]), elem_ty);
  return lower_build_list(cx, b, list_ty, seq_elem, items, count);
}

static MirValue indices_list(Lower *cx, MirBuilder *b, uint32_t count, uint32_t first_index, MirTy indices_ty) {
  if (count == 0) return lower_build_list(cx, b, indices_ty, MIR_INT, NULL, 0);
  MirValue *idx = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) idx[i] = mir_b_iconst(b, (int64_t)first_index + i);
  return lower_build_list(cx, b, indices_ty, MIR_INT, idx, count);
}

static MirValue ok_void_result(MirBuilder *b, MirTy ret) {
  uint32_t alt_id = 0;
  if (lower_result_def(b->module, ret, &alt_id)) return mir_b_emit0(b, MOP_AltNew, mir_imm_case(alt_id, 0), ret);
  return ret == MIR_VOID ? MIR_NONE : mir_b_unit(b);
}

static uint32_t lower_test(TestRun *run, uint32_t module_index, const MsDecl *decl, MirTy test_fn) {
  Lower *cx = run->cx;
  const uint32_t slot = lower_hir_try_test(cx, module_index, decl, test_fn);
  if (slot == MIR_NONE && !cx->failed) (void)lower_fail(cx, "a test function could not be built");
  return slot;
}

static uint32_t bench_closure(TestRun *run, uint32_t mod, uint32_t body, MirTy test_fn, MsTy fixture, int64_t per) {
  Lower *cx = run->cx;
  const uint32_t driver = fixture != MS_TY_NONE ? lower_sym_inst(cx, run->fixture_driver, &fixture, 1) : run->driver;
  if (driver == MIR_NONE) return MIR_NONE;
  uint32_t slot = MIR_NONE;
  MirValue values[2];
  MirBuilder b;
  test_closure_begin(cx, &b, mod, test_fn, &slot, values, fixture != MS_TY_NONE ? 2 : 1);
  const MirValue closure = mir_b_emit0(&b, MOP_ClosureNew, mir_imm_func(body), test_fn);
  const MirValue args[3] = {closure, mir_b_iconst(&b, per), fixture != MS_TY_NONE ? values[1] : MIR_NONE};
  const MirValue result = mir_b_call(&b, driver, args, fixture != MS_TY_NONE ? 3 : 2);
  if (cx->module->funcs.ptr[driver].params[0].mode != MM_MOVE && mir_needs_drop(cx->module, test_fn)) mir_b_drop(&b, closure);
  return test_fn_finish(cx, &b, slot, MFK_CLOSURE, ML_INTERNAL, result, "a test function could not be built");
}

static uint32_t *lower_test_list(TestRun *run, uint32_t mod, const MsDecl **decls, uint32_t count, MirTy test_fn, MsTy fixture) {
  uint32_t *tests = MS_ARENA_NEW_ARRAY(&run->cx->module->arena, uint32_t, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) {
    tests[i] = lower_test(run, mod, decls[i], test_fn);
    if (tests[i] != MIR_NONE && run->bench) tests[i] = bench_closure(run, mod, tests[i], test_fn, fixture, decls[i]->u.test.per);
    if (tests[i] == MIR_NONE) return NULL;
  }
  return tests;
}

static uint32_t finish_runner_call(Lower *cx, MirBuilder *b, uint32_t slot, uint32_t driver, const MirValue *args) {
  const MirValue res = mir_b_call(b, driver, args, 5);
  const MirFunc drv = cx->module->funcs.ptr[driver];
  for (uint32_t i = 0; i < 3; i++) {
    const MirTy ty = mir_b_ty(b, args[i]);
    if (drv.params[i].mode != MM_MOVE && mir_needs_drop(cx->module, ty)) mir_b_drop(b, args[i]);
  }
  if (res != MIR_NONE && mir_needs_drop(cx->module, mir_b_ty(b, res))) mir_b_drop(b, res);
  return test_fn_finish(cx, b, slot, MFK_CLOSURE, ML_INTERNAL, MIR_NONE, "a test function could not be built");
}

static uint32_t lower_runner_call(TestRun *run, uint32_t mod, uint32_t driver, uint32_t file, const uint32_t *tests,
                                  uint32_t count, uint32_t first_index, MirTy test_fn, MirTy closures_ty, MirTy indices_ty) {
  Lower *cx = run->cx;
  uint32_t slot = MIR_NONE;
  MirValue params[3], args[5];
  MirBuilder b;
  test_closure_begin(cx, &b, mod, run->runner_fn, &slot, params, 3);
  args[0] = mir_b_iconst(&b, file);
  args[1] = closures_list(cx, &b, tests, count, test_fn, closures_ty);
  args[2] = indices_list(cx, &b, count, first_index, indices_ty);
  args[3] = params[1];
  args[4] = params[2];
  return finish_runner_call(cx, &b, slot, driver, args);
}

static uint32_t lower_fixture_runner(TestRun *run, uint32_t mod, uint32_t file, MsSymbolId factory,
                                     const MsDecl **decls, uint32_t count, uint32_t first_index) {
  static const MsHook HOOKS[4] = {MS_HOOK_BEFORE_ALL, MS_HOOK_BEFORE_EACH, MS_HOOK_AFTER_EACH, MS_HOOK_AFTER_ALL};
  Lower *cx = run->cx;
  const MsTy fixture = ms_ty_result(&cx->program->types, cx->program->symbols.ptr[factory].ty);
  const uint32_t f_run = lower_sym_inst(cx, module_symbol(cx->program, "internal/test/runner.ms", "run_fixture_file"), &fixture, 1);
  if (f_run == MIR_NONE) return MIR_NONE;
  const MirParam *rp = cx->module->funcs.ptr[f_run].params;
  const MirTyData *record = mir_ty_data(cx->module, rp[0].ty);
  /* Fixture[F] fields: make, before_all, before_each, after_each, after_all, tests. Lowering the tests and hooks adds
   * types, which moves `type_defs`, so the field types are copied out first. */
  MirTy field_ty[6];
  for (uint32_t i = 0; i < 6; i++) field_ty[i] = cx->module->type_defs.ptr[record->id].fields[i].ty;
  const MirTy fixture_rec_ty = rp[0].ty, indices_ty = rp[2].ty;
  const uint32_t fixture_rec_id = record->id;
  MirTy test_fn = MIR_NONE;
  (void)mir_ty_is_list(cx->module, field_ty[5], &test_fn);
  const uint32_t *tests = lower_test_list(run, mod, decls, count, test_fn, fixture);
  const uint32_t make_fn = tests != NULL ? lower_sym_inst(cx, factory, NULL, 0) : MIR_NONE;
  const uint32_t make = make_fn != MIR_NONE ? forwarding_closure(cx, field_ty[0], make_fn) : MIR_NONE;
  if (make == MIR_NONE) return MIR_NONE;
  uint32_t hooks[5];
  hooks[0] = make;
  for (uint32_t i = 0; i < 4; i++) {
    const uint32_t m = lower_named_method(cx, fixture, HOOKS[i]);
    uint32_t h = MIR_NONE;
    if (m != MIR_NONE) {
      h = forwarding_closure(cx, field_ty[1 + i], m);
    } else {
      MirValue p[2];
      MirBuilder hb;
      test_closure_begin(cx, &hb, mod, field_ty[1 + i], &h, p, 2);
      h = test_fn_finish(cx, &hb, h, MFK_CLOSURE, ML_INTERNAL, ok_void_result(&hb, hb.func.ret), "a test function could not be built");
    }
    if (h == MIR_NONE) return MIR_NONE;
    hooks[1 + i] = h;
  }
  uint32_t slot = MIR_NONE;
  MirValue params[3], args[5], fields[6];
  MirBuilder b;
  test_closure_begin(cx, &b, mod, run->runner_fn, &slot, params, 3);
  for (uint32_t i = 0; i < 5; i++) fields[i] = mir_b_emit0(&b, MOP_ClosureNew, mir_imm_func(hooks[i]), field_ty[i]);
  fields[5] = closures_list(cx, &b, tests, count, test_fn, field_ty[5]);
  args[0] = mir_b_emit(&b, MOP_TypeNew, fields, 6, mir_imm_type(fixture_rec_id), fixture_rec_ty);
  args[1] = mir_b_iconst(&b, file);
  args[2] = indices_list(cx, &b, count, first_index, indices_ty);
  args[3] = params[1];
  args[4] = params[2];
  return finish_runner_call(cx, &b, slot, f_run, args);
}

static bool lower_file_tests(TestRun *run, uint32_t mod, uint32_t *runners, uint32_t *nrunners) {
  const MsModule *tree = run->cx->program->modules.ptr[mod].tree;
  const MsDecl **decls = MS_ARENA_NEW_ARRAY(&run->cx->module->arena, const MsDecl *, (size_t)tree->ndecls + 1);
  uint32_t count = 0;
  for (uint32_t i = 0; i < tree->ndecls; i++) if (tree->decls[i]->kind == MS_D_TEST && !tree->decls[i]->u.test.verify && tree->decls[i]->u.test.bench == run->bench) decls[count++] = tree->decls[i];
  if (count == 0) return true;
  const uint32_t first = run->next_index;
  run->next_index += count;
  const MsSymbolId f_sym = find_scope_symbol(run->cx->program, mod, "make_fixture");
  const bool has_f = f_sym != 0 && run->cx->program->symbols.ptr[f_sym].kind == MS_SYMBOL_FN && run->cx->program->symbols.ptr[f_sym].ty != MS_TY_NONE;
  uint32_t runner = MIR_NONE;
  if (has_f) {
    runner = lower_fixture_runner(run, mod, *nrunners, f_sym, decls, count, first);
  } else {
    const uint32_t *tests = lower_test_list(run, mod, decls, count, run->test_fn, MS_TY_NONE);
    const MirParam *plain = run->cx->module->funcs.ptr[run->plain].params;
    if (tests != NULL) runner = lower_runner_call(run, mod, run->plain, *nrunners, tests, count, first, run->test_fn, plain[1].ty, plain[2].ty);
  }
  runners[(*nrunners)++] = runner;
  return runner != MIR_NONE;
}

static bool lower_blocks(MsCheckProgram *program, MirModule *module, MsStrBuild *error, bool bench) {
  Lower cx;
  lower_init(&cx, program, module, error);
  TestRun run = {.cx = &cx, .bench = bench};
  const MsSymbolId p_sym = module_symbol(program, "internal/test/runner.ms", "run_plain_file");
  const MsSymbolId f_sym = module_symbol(program, "internal/test/runner.ms", "run_test_files");
  run.plain = p_sym != 0 ? lower_sym_inst(&cx, p_sym, NULL, 0)
                         : ((void)lower_fail(&cx, "the test runner `run_plain_file` is not loaded"), MIR_NONE);
  run.run_files = run.plain == MIR_NONE ? MIR_NONE
                  : f_sym != 0          ? lower_sym_inst(&cx, f_sym, NULL, 0)
                                        : ((void)lower_fail(&cx, "the test runner `run_test_files` is not loaded"), MIR_NONE);
  bool ok = run.run_files != MIR_NONE;
  if (ok && bench) {
    const MsSymbolId drv = module_symbol(program, "test/bench.ms", "run_bench_block");
    run.driver = drv != 0 ? lower_sym_inst(&cx, drv, NULL, 0) : MIR_NONE;
    run.fixture_driver = module_symbol(program, "test/bench.ms", "run_bench_fixture");
    ok = (drv != 0 || lower_fail(&cx, "the bench driver @std/test/bench.ms is not loaded")) && run.driver != MIR_NONE && run.fixture_driver != 0;
  }
  if (ok) {
    const MirFunc files_fn = module->funcs.ptr[run.run_files];
    (void)mir_ty_is_list(module, files_fn.params[0].ty, &run.runner_fn);
    (void)mir_ty_is_list(module, module->funcs.ptr[run.plain].params[1].ty, &run.test_fn);
    uint32_t *runners = MS_ARENA_NEW_ARRAY(&module->arena, uint32_t, (size_t)program->user_modules + 1);
    uint32_t nrunners = 0;
    for (uint32_t i = 0; ok && i < program->user_modules; i++) ok = lower_file_tests(&run, i, runners, &nrunners);
    if (ok) {
      MirParam none = {0};
      MirFunc entry;
      mir_func_init(module, &entry, mir_name(module, ms_span_of_text("main.tests")), &none, 0, files_fn.ret);
      const uint32_t slot = mir_add_func(module, &entry);
      const MirFunc reserved = module->funcs.ptr[slot];
      MirBuilder b;
      mir_b_init(&b, module, reserved.name, reserved.params, reserved.nparams, reserved.ret);
      const MirValue list = closures_list(&cx, &b, runners, nrunners, run.runner_fn, files_fn.params[0].ty);
      const MirValue result = mir_b_call1(&b, run.run_files, list);
      if (files_fn.params[0].mode != MM_MOVE && mir_needs_drop(module, files_fn.params[0].ty)) mir_b_drop(&b, list);
      module->entry = test_fn_finish(&cx, &b, slot, MFK_NORMAL, ML_EXPORT, result, "the test entry could not be built");
      ok = module->entry != MIR_NONE && lower_pending(&cx);
    }
  }
  lower_release(&cx);
  return ok && !cx.failed;
}

bool ms_lower_tests(MsCheckProgram *program, MirModule *module, MsStrBuild *error) { return lower_blocks(program, module, error, false); }
bool ms_lower_benches(MsCheckProgram *program, MirModule *module, MsStrBuild *error) { return lower_blocks(program, module, error, true); }
