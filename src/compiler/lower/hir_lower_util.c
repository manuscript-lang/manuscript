/* compiler/lower/hir_lower_util.c: unwind, closure, and ABI helpers shared by HIR lowering. */
#include "compiler/lower/hir_lower_internal.h"
#include "base/alloc.h"
#include "base/env.h"
#include <stdio.h>

void hl_emit_unwind_body(HirLowerCtx *hl) {
  if (hl->has_res_unwind && hl->res_closer != NULL && hl->res_live != NULL) {
    const uint32_t pause_fn = lower_rt_extern(hl->cx, "msrt_unwinding_pause", NULL, 0, MIR_VOID, false);
    const uint32_t resume_fn = lower_rt_extern(hl->cx, "msrt_unwinding_resume", NULL, 0, MIR_VOID, false);
    const uint32_t enter_fn = lower_rt_extern(hl->cx, "msrt_shield_enter", NULL, 0, MIR_VOID, false);
    const uint32_t exit_fn = lower_rt_extern(hl->cx, "msrt_shield_exit", NULL, 0, MIR_VOID, false);
    (void)mir_b_call_rt(hl->b, pause_fn, NULL, 0);
    (void)mir_b_call_rt(hl->b, enter_fn, NULL, 0);
    for (uint32_t i = (uint32_t)hl->hfn->locals.len; i > 0; i--) {
      const uint32_t idx = i - 1;
      if (hl->res_closer[idx] == MIR_NONE || hl->res_live[idx] == MIR_NONE) continue;
      if (hl->borrowed_local != NULL && hl->borrowed_local[idx] != 0) continue;
      if (hl_emit_res_field_unwind(hl, idx)) continue;
      const MirValue f = mir_b_load(hl->b, hl->res_live[idx], MIR_BOOL);
      const MirBlock run = mir_b_new_block(hl->b), skip = mir_b_new_block(hl->b);
      mir_b_cond(hl->b, f, run, skip);
      mir_b_seal_block(hl->b, run);
      mir_b_switch_to(hl->b, run);
      mir_b_store(hl->b, hl->res_live[idx], mir_b_bconst(hl->b, false));
      (void)mir_b_call1(hl->b, hl->res_closer[idx], hl->slots[idx]);
      mir_b_jmp(hl->b, skip);
      mir_b_seal_block(hl->b, skip);
      mir_b_switch_to(hl->b, skip);
    }
    (void)mir_b_call_rt(hl->b, exit_fn, NULL, 0);
    (void)mir_b_call_rt(hl->b, resume_fn, NULL, 0);
  }
  if (hl->has_drop_unwind && hl->res_closer != NULL && hl->res_live != NULL) {
    for (uint32_t i = (uint32_t)hl->hfn->locals.len; i > 0; i--) {
      const uint32_t idx = i - 1;
      if (hl->res_closer[idx] != MIR_NONE || hl->res_live[idx] == MIR_NONE || hl->slots[idx] == MIR_NONE) continue;
      if (hl->borrowed_local != NULL && hl->borrowed_local[idx] != 0) continue;
      const MirValue f = mir_b_load(hl->b, hl->res_live[idx], MIR_BOOL);
      const MirBlock run = mir_b_new_block(hl->b), skip = mir_b_new_block(hl->b);
      mir_b_cond(hl->b, f, run, skip);
      mir_b_seal_block(hl->b, run);
      mir_b_switch_to(hl->b, run);
      mir_b_store(hl->b, hl->res_live[idx], mir_b_bconst(hl->b, false));
      mir_b_drop(hl->b, mir_b_load(hl->b, hl->slots[idx], hl->local_tys[idx]));
      mir_b_jmp(hl->b, skip);
      mir_b_seal_block(hl->b, skip);
      mir_b_switch_to(hl->b, skip);
    }
  }
  lower_ret_undef(hl->b, false);
}

void hl_emit_unwind_exit(HirLowerCtx *hl) {
  if (hl->cur_call != NULL && hl->cur_call->nunwind_drops > 0) {
    const uint32_t np = hl->hfn->nparams;
    for (uint32_t k = 0; k < hl->cur_call->nunwind_drops; k++) {
      const HirLocal idx = hl->cur_call->unwind_drops[k];
      if (idx >= hl->hfn->locals.len || hl->slots[idx] != MIR_NONE || hl->vars[idx] == MIR_NONE) continue;
      if (hl->local_tys[idx] == MIR_PTR || !mir_needs_drop(hl->cx->module, hl->local_tys[idx])) continue;
      if (hl->borrowed_local != NULL && hl->borrowed_local[idx] != 0) continue;
      if (hl->is_drop && idx == 0) continue;
      if (idx < np && hl->stub != NULL && hl->stub->params[idx + hl->poff].mode != MM_MOVE &&
          (hl->hfn->locals.ptr[idx].flags & HIR_LF_VAR) == 0) continue;
      mir_b_drop(hl->b, mir_b_use_var(hl->b, hl->vars[idx]));
    }
  }
  if (!hl->has_res_unwind && !hl->has_drop_unwind) {
    lower_ret_undef(hl->b, false);
    return;
  }
  if (hl->unwind_bb == MIR_NONE) hl->unwind_bb = mir_b_new_block(hl->b);
  mir_b_jmp(hl->b, hl->unwind_bb);
}

void hl_emit_fault_site(HirLowerCtx *hl, MirValue checked) {
  const MirValue faulted = mir_b_emit1(hl->b, MOP_FaultSite, checked, mir_imm_none(), MIR_BOOL);
  const MirBlock ok_bb = lower_branch_fail(hl->b, faulted, true, true);
  hl_emit_unwind_exit(hl);
  mir_b_switch_to(hl->b, ok_bb);
}

void hl_emit_unwind_check_dropping(HirLowerCtx *hl, MirValue v) {
  if (hl->cx->unwinding == MIR_NONE) {
    hl->cx->unwinding = mir_extern_get(hl->cx->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  }
  const MirValue unw = mir_b_call_rt(hl->b, hl->cx->unwinding, NULL, 0);
  const MirBlock ok_bb = lower_branch_fail(hl->b, unw, true, true);
  if (v != MIR_NONE && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, v))) mir_b_drop(hl->b, v);
  hl_emit_unwind_exit(hl);
  mir_b_switch_to(hl->b, ok_bb);
}

void hl_emit_unwind_check(HirLowerCtx *hl) { hl_emit_unwind_check_dropping(hl, MIR_NONE); }

MirValue hl_emit_closure(HirLowerCtx *hl, uint32_t child_id, MirTy fn_ty) {
  HirProgram *hir = ms_hir_attach(hl->cx->program);
  const HirFunc *child = &hir->funcs.ptr[child_id];
  const uint32_t ncaps = (uint32_t)child->captures.len;
  const bool escapes = ms_facts_use(hl->facts, child->node) == MS_USE_MOVE;
  bool borrows = false;
  LowerCapture scaps[16];
  LowerCapture *caps = ncaps <= 16 ? scaps : ms_alloc((ncaps + 1u) * sizeof *caps);
  MirValue svals[16];
  MirValue *cvals = ncaps <= 16 ? svals : ms_alloc((ncaps + 1u) * sizeof *cvals);
  MirCaptureCloser *closers =
      ncaps > 0 ? MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirCaptureCloser, ncaps) : NULL;
  uint32_t nclosers = 0;
  for (uint32_t k = 0; k < ncaps; k++) {
    const HirCapture cap = child->captures.ptr[k];
    const HirLocal ol = cap.outer_local;
    const HirLocal il = cap.inner_local;
    const MirTy oty = hl->local_tys[ol];
    const MirTy ity = hl_local_mty(hl->cx, hl->subst, &child->locals.ptr[il], hl->receiver_mty);
    const bool is_var_cap = (hl->hfn->locals.ptr[ol].flags & HIR_LF_VAR) != 0 && !escapes;
    if (is_var_cap) {
      caps[k] = (LowerCapture){.kind = MS_REF_LOCAL, .ty = MIR_PTR};
      cvals[k] = hl->slots[ol] != MIR_NONE ? hl->slots[ol] : mir_b_use_var(hl->b, hl->vars[ol]);
      borrows = true;
      continue;
    }
    caps[k] = (LowerCapture){.kind = MS_REF_LOCAL, .ty = ity};
    MirValue cv = hl->slots[ol] != MIR_NONE ? mir_b_load(hl->b, hl->slots[ol], oty) : mir_b_use_var(hl->b, hl->vars[ol]);
    if (oty == MIR_PTR && ity != MIR_PTR) {
      cv = mir_b_load(hl->b, cv, ity);
      if (escapes && mir_needs_drop(hl->cx->module, ity)) cv = mir_b_clone(hl->b, cv, ity);
    } else {
      cv = hl_coerce_ref(hl, cv, ity, escapes);
    }
    const MsTy raw_cap = hl->hfn->locals.ptr[ol].ty;
    const MsTy cap_ct = raw_cap != MS_TY_NONE ? ms_ty_subst(&hl->cx->program->types, raw_cap, hl->subst->vars, hl->subst->args, hl->subst->count) : MS_TY_NONE;
    const bool is_res = cap_ct != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, cap_ct);
    const bool owns_cap = mir_needs_drop(hl->cx->module, ity) || is_res;
    if (owns_cap && !escapes) {
      borrows = true;
    } else if (cap.moves) {
      if (hl->res_live != NULL && hl->res_live[ol] != MIR_NONE) {
        mir_b_store(hl->b, hl->res_live[ol], mir_b_bconst(hl->b, false));
      }
      if (is_res) {
        const uint32_t cl = lower_resource_closer(hl->cx, cap_ct, ity);
        if (cl != MIR_NONE) closers[nclosers++] = (MirCaptureCloser){k, cl};
      }
    } else if (oty == ity && mir_needs_drop(hl->cx->module, ity)) {
      cv = mir_b_clone(hl->b, cv, ity);
    }
    cvals[k] = cv;
  }
  const uint32_t slot = lower_closure_func(hl->cx, fn_ty, caps, ncaps);
  MirFunc stub = hl->cx->module->funcs.ptr[slot];
  stub.scoped = borrows;
  stub.capture_closers = nclosers > 0 ? closers : NULL;
  stub.ncapture_closers = nclosers;
  for (uint32_t k = 0; escapes && hl->b->func.keeps_scoped && k < ncaps; k++) {
    stub.keeps_scoped |= mir_ty_data(hl->cx->module, caps[k].ty)->kind == MK_FN;
  }
  const MsName enc = hl->b->func.display != MS_NAME_EMPTY ? hl->b->func.display : hl->b->func.name;
  const MsSpan pfx = ms_names_span(&hl->cx->module->names, enc);
  stub.display = lower_fmt_name(hl->cx, "%.*s.closure", (int)pfx.len, (const char *)pfx.ptr);
  const bool body_ok = hl_lower_body_into(hl->cx, NULL, &stub, slot, hl->subst, child, hl->receiver_mty, true);
  const MirValue made = body_ok ? mir_b_emit(hl->b, MOP_ClosureNew, cvals, ncaps, mir_imm_func(slot), fn_ty) : MIR_NONE;
  if (cvals != svals) ms_free(cvals);
  if (caps != scaps) ms_free(caps);
  return made;
}

bool hl_is_int_wrapper(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  return d != NULL && d->kind == MK_TYPE && m->type_defs.ptr[d->id].nfields == 1 &&
         m->type_defs.ptr[d->id].fields[0].ty == MIR_INT;
}

bool hl_is_plain_enum_ty(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  if (d == NULL || d->kind != MK_ALT || d->is_opt) return false;
  const MirAltDef *ad = &m->alts.ptr[d->id];
  for (uint32_t i = 0; i < ad->ncases; i++) {
    if (ad->cases[i].nfields != 0) return false;
  }
  return true;
}

bool hl_is_all_opt_record(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  if (d == NULL || d->kind != MK_TYPE || m->type_defs.ptr[d->id].c_union) return false;
  const MirTypeDef *td = &m->type_defs.ptr[d->id];
  if (td->nfields == 0) return false;
  for (uint32_t f = 0; f < td->nfields; f++) {
    const MirTyData *fd = mir_ty_data(m, td->fields[f].ty);
    if (fd == NULL || !fd->is_opt || fd->elem == MIR_PTR) return false;
  }
  return true;
}

void hl_emit_opt_pair(HirLowerCtx *hl, MirValue v, MirValue *vals, uint8_t *modes, MirTy *tys, uint32_t *cnt) {
  const MirTyData *vd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, v));
  const MirValue pres = mir_b_opt_is_some(hl->b, v);
  vals[*cnt] = pres; modes[*cnt] = (uint8_t)MM_BORROW; tys[(*cnt)++] = MIR_BOOL;
  if (vd->elem == MIR_STR) {
    vals[*cnt] = mir_b_slot_with(hl->b, MIR_STR, mir_b_opt_get(hl->b, v, MIR_STR), false);
    modes[*cnt] = (uint8_t)MM_BORROW; tys[(*cnt)++] = MIR_PTR;
    return;
  }
  MirValue pay = mir_b_opt_get(hl->b, v, vd->elem);
  MirTy pty = vd->elem;
  if (hl_is_int_wrapper(hl->cx->module, pty)) { pay = mir_b_type_get(hl->b, pay, mir_ty_data(hl->cx->module, pty)->id, 0, MIR_INT); pty = MIR_INT; }
  else if (hl_is_plain_enum_ty(hl->cx->module, pty)) { pay = mir_b_alt_tag(hl->b, pay); pty = MIR_INT; }
  vals[*cnt] = mir_b_select(hl->b, pres, pay, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), pty));
  modes[*cnt] = (uint8_t)MM_BORROW; tys[(*cnt)++] = pty;
}

const MsTy *hl_subst_targs(Lower *cx, const LowerSubst *subst, const MsTy *targs, uint32_t n, MsTy *buf) {
  if (n == 0 || subst == NULL || subst->count == 0) return targs;
  const uint32_t m = n < 16 ? n : 16;
  for (uint32_t i = 0; i < m; i++) buf[i] = ms_ty_subst(&cx->program->types, targs[i], subst->vars, subst->args, subst->count);
  return buf;
}

bool hl_check_place_ref_view(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty) {
  MirTy check_ty = dst_ty;
  if (check_ty == MIR_PTR) check_ty = hl_place_mty(hl->cx, hl->subst, hl->hfn, t->dst, hl->receiver_mty);
  const MirTyData *dd = check_ty != MIR_NONE ? mir_ty_data(hl->cx->module, check_ty) : NULL;
  if (dd == NULL || dd->kind != MK_REF || !lower_ty_is_view(hl->cx->module, dd->elem)) return true;
  const MsSpan file = hl->cx->module->files.ptr[hl->b->func.loc.file != MIR_NONE ? hl->b->func.loc.file : 0];
  (void)lower_user_fail(hl->cx, "%.*s:%u:%u: cannot change this `var` in place: with the types used here the call gives text, bytes or an interface value, "
                                "which is a view and not a part of its owner; change the owner itself, or build a value of your own to change",
                        (int)file.len, (const char *)file.ptr, t->pos.line, t->pos.column);
  hl->cx->failed = true;
  return false;
}

static void mark_op_proj_move(const HirFunc *hfn, HirOperand op, uint8_t *needs_slot) {
  if (op.mode == HIR_MOVE && op.place < hfn->places.len && hfn->places.ptr[op.place].proj_len > 0) {
    needs_slot[hfn->places.ptr[op.place].root] = 1;
  }
}

void hl_mark_proj_move_slots(const HirFunc *hfn, uint8_t *needs_slot) {
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN) continue;
      mark_op_proj_move(hfn, s.rvalue.a, needs_slot);
      mark_op_proj_move(hfn, s.rvalue.b, needs_slot);
      for (uint32_t i = 0; i < s.rvalue.nargs; i++) mark_op_proj_move(hfn, s.rvalue.args[i], needs_slot);
    }
    mark_op_proj_move(hfn, bb->term.value, needs_slot);
    for (uint32_t i = 0; i < bb->term.nargs; i++) mark_op_proj_move(hfn, bb->term.args[i], needs_slot);
  }
}

MirValue hl_convert_result_alt(HirLowerCtx *hl, MirValue rv, MirTy ret_ty) {
  MirBuilder *b = hl->b;
  const MirTy rty = mir_b_ty(b, rv);
  const MirTyData *sd = mir_ty_data(hl->cx->module, rty);
  const MirTyData *dd = mir_ty_data(hl->cx->module, ret_ty);
  if (sd == NULL || dd == NULL || sd->kind != MK_ALT || sd->is_opt || dd->kind != MK_ALT || dd->is_opt) return MIR_NONE;
  const MirAltDef *sa = &hl->cx->module->alts.ptr[sd->id];
  const MirAltDef *da = &hl->cx->module->alts.ptr[dd->id];
  if (sa->ncases < 2 || da->ncases < 2 || sa->cases[1].nfields != 1 || da->cases[1].nfields != 1 ||
      sa->cases[1].fields[0].ty != da->cases[1].fields[0].ty) {
    return MIR_NONE;
  }
  const MirTy ety = sa->cases[1].fields[0].ty;
  const bool same_ok = sa->cases[0].nfields == da->cases[0].nfields &&
                       (sa->cases[0].nfields == 0 || sa->cases[0].fields[0].ty == da->cases[0].fields[0].ty);
  if (!same_ok) {
    MirValue err = mir_b_alt_get(b, rv, sd->id, 1, 0, ety);
    if (mir_needs_drop(hl->cx->module, ety)) err = mir_b_clone(b, err, ety);
    if (mir_needs_drop(hl->cx->module, rty)) mir_b_drop(b, rv);
    return mir_b_emit(b, MOP_AltNew, &err, 1, mir_imm_case(dd->id, 1), ret_ty);
  }
  const MirBlock ok_bb = mir_b_new_block(b), err_bb = mir_b_new_block(b), join = mir_b_new_block(b);
  const MirValue out = mir_b_add_block_param(b, join, ret_ty, MM_MOVE);
  mir_b_cond(b, mir_b_icmp(b, MCC_EQ, mir_b_alt_tag(b, rv), mir_b_iconst(b, 0)), ok_bb, err_bb);
  mir_b_seal_block(b, ok_bb);
  mir_b_seal_block(b, err_bb);
  mir_b_switch_to(b, ok_bb);
  MirValue ok_res = MIR_NONE;
  if (sa->cases[0].nfields == 1) {
    const MirValue v = mir_b_alt_get(b, rv, sd->id, 0, 0, sa->cases[0].fields[0].ty);
    mir_b_forget(b, rv);
    ok_res = mir_b_emit(b, MOP_AltNew, &v, 1, mir_imm_case(dd->id, 0), ret_ty);
  } else {
    mir_b_forget(b, rv);
    ok_res = mir_b_emit(b, MOP_AltNew, NULL, 0, mir_imm_case(dd->id, 0), ret_ty);
  }
  mir_b_br(b, join, &ok_res, 1);
  mir_b_switch_to(b, err_bb);
  const MirValue err = mir_b_alt_get(b, rv, sd->id, 1, 0, ety);
  mir_b_forget(b, rv);
  const MirValue err_res = mir_b_emit(b, MOP_AltNew, &err, 1, mir_imm_case(dd->id, 1), ret_ty);
  mir_b_br(b, join, &err_res, 1);
  mir_b_seal_block(b, join);
  mir_b_switch_to(b, join);
  return out;
}

bool hl_ty_is_float(MirTy ty) { return ty == MIR_FLOAT || ty == MIR_FLOAT32; }

bool hl_ty_is_unsigned(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  return d != NULL && (d->kind == MK_UINT8 || d->kind == MK_UINT16 || d->kind == MK_UINT32 || d->kind == MK_UINT64);
}

bool hl_ty_is_int_or_bool(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  if (d == NULL) return false;
  switch ((MirTyKind)d->kind) {
  case MK_BOOL: case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64:
    return true;
  default:
    return false;
  }
}

MirTy hl_local_mty(Lower *cx, const LowerSubst *subst, const HirLocalInfo *li, MirTy recv_mty) {
  if ((li->flags & HIR_LF_SELF) != 0) return recv_mty;
  if ((li->flags & HIR_LF_FLAG) != 0) return MIR_BOOL;
  if ((li->flags & HIR_LF_INT) != 0) return MIR_INT;
  if (li->ty == MS_TY_NONE) return MIR_VOID;
  const MsTy ct = ms_ty_subst(&cx->program->types, li->ty, subst->vars, subst->args, subst->count);
  if (ms_ty_has_variable(&cx->program->types, ct)) return MIR_NONE;
  const MirTy mty = lower_type(cx, subst, li->ty);
  if (mty == MIR_NONE) return MIR_NONE;
  return (li->flags & HIR_LF_BY_REF) != 0 ? mir_ty_ref(cx->module, mty) : mty;
}

MirTy hl_place_mty(Lower *cx, const LowerSubst *subst, const HirFunc *hfn, HirPlaceId pid, MirTy recv_mty) {
  if (pid == HIR_NO_PLACE || pid >= hfn->places.len) return MIR_VOID;
  const HirPlace p = hfn->places.ptr[pid];
  if (p.proj_len == 0 && (hfn->locals.ptr[p.root].flags & (HIR_LF_BY_REF | HIR_LF_SELF)) != 0) {
    return hl_local_mty(cx, subst, &hfn->locals.ptr[p.root], recv_mty);
  }
  if (p.ty != MS_TY_NONE) {
    const MsTy ct = ms_ty_subst(&cx->program->types, p.ty, subst->vars, subst->args, subst->count);
    if (ms_ty_has_variable(&cx->program->types, ct)) return MIR_NONE;
    return lower_type(cx, subst, p.ty);
  }
  return hl_local_mty(cx, subst, &hfn->locals.ptr[p.root], recv_mty);
}

static bool hl_param_is_var(const LowerInstance *inst, const HirFunc *hfn, uint32_t i) {
  if (inst != NULL && i == 0 && inst->target.receiver != MS_TY_NONE) return (inst->target.receiver_flags & MS_PARAM_VAR) != 0;
  return i < hfn->locals.len && (hfn->locals.ptr[i].flags & HIR_LF_VAR) != 0;
}

bool hl_param_by_addr(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const LowerSubst *subst,
                      const HirFunc *hfn, MirTy recv_mty, uint32_t i) {
  if (hl_param_is_var(inst, hfn, i)) return true;
  const uint32_t pi = inst == NULL ? i + 1u : i;
  if (inst != NULL && inst->target.place && pi < stub->nparams && stub->params[pi].ty == MIR_PTR) return true;
  return pi < stub->nparams && i < hfn->locals.len && stub->params[pi].ty == MIR_PTR &&
         hl_local_mty(cx, subst, &hfn->locals.ptr[i], recv_mty) != MIR_PTR;
}

MirValue hl_load_index(HirLowerCtx *hl, HirLocal idx_loc) {
  const MirTy ity = hl->local_tys[idx_loc];
  MirValue iv = hl->slots[idx_loc] != MIR_NONE ? mir_b_load(hl->b, hl->slots[idx_loc], ity)
                                               : mir_b_use_var(hl->b, hl->vars[idx_loc]);
  if (ity != MIR_INT) iv = mir_b_emit1(hl->b, MOP_Conv, iv, mir_imm_none(), MIR_INT);
  return iv;
}

MirValue hl_buf_slot(HirLowerCtx *hl, MirValue seq, MirTy seq_ty, MirValue idx, MirTy *elem_out) {
  const MirTyData *d = mir_ty_data(hl->cx->module, seq_ty);
  MirTy elem = MIR_UINT8;
  const bool is_bytes = d->kind == MK_TYPE && hl->cx->module->type_defs.ptr[d->id].bytes;
  if (!is_bytes) (void)mir_ty_is_list(hl->cx->module, seq_ty, &elem);
  const MirTypeDef *ldef = &hl->cx->module->type_defs.ptr[d->id];
  const MirValue buf = mir_b_type_get(hl->b, seq, d->id, 0, ldef->fields[0].ty);
  const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
  const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bd->id];
  const MirValue base_opt = mir_b_type_get(hl->b, buf, bd->id, 0, bdef->fields[0].ty);
  const MirValue len_u = mir_b_type_get(hl->b, buf, bd->id, 1, bdef->fields[1].ty);
  const MirValue len = mir_b_ty(hl->b, len_u) == MIR_INT ? len_u : mir_b_emit1(hl->b, MOP_Conv, len_u, mir_imm_none(), MIR_INT);
  const MirValue checked = mir_b_emit2(hl->b, MOP_BoundsChk, idx, len, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, checked);
  const MirValue base = mir_b_ty(hl->b, base_opt) == MIR_PTR ? base_opt : mir_b_opt_get(hl->b, base_opt, MIR_PTR);
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const int64_t stride = (int64_t)mir_type_mem(&l, elem).size;
  mir_layouts_free(&l);
  if (elem_out != NULL) *elem_out = elem;
  return mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, checked, mir_b_iconst(hl->b, stride)),
                     mir_imm_none(), MIR_PTR);
}

static uint32_t hl_map_entry_ptr_fn(Lower *cx, MirTy map_ty) {
  const MsTy src = lower_source_type(cx, map_ty);
  if (src == MS_TY_NONE || ms_ty_arg_count(&cx->program->types, src) != 2) return MIR_NONE;
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, src)->def);
  const uint32_t mod = cx->program->symbols.ptr[def->symbol].module;
  MsName name = MS_NAME_EMPTY;
  if (!ms_names_find(cx->program->names, ms_span_of_text("map_entry_ptr"), &name)) return MIR_NONE;
  for (MsSymbolId i = 1; i < cx->program->symbols.len; i++) {
    const MsSymbol *sym = &cx->program->symbols.ptr[i];
    if (sym->module == mod && sym->kind == MS_SYMBOL_FN && sym->name == name && sym->decl != NULL) {
      const LowerTarget target = lower_symbol_target(cx, i);
      return lower_instance(cx, &target, ms_ty_args(&cx->program->types, src), 2, NULL);
    }
  }
  return MIR_NONE;
}

static void hl_panic_with_repr(HirLowerCtx *hl, const char *prefix, MirValue val, MirTy ty) {
  const MirValue shape = lower_shape(hl->cx, hl->b, ty);
  const MirValue vslot = mir_b_slot_with(hl->b, ty, val, false);
  static const MirParam rp[2] = {{MIR_PTR, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
  const MirValue ra[2] = {shape, vslot};
  const MirValue vtxt = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msstd_test_repr", rp, 2, MIR_STR, true), ra, 2);
  static const MirParam cp[2] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
  const MirValue ca[2] = {mir_b_str_cstr(hl->b, prefix), vtxt};
  const MirValue msg = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_concat", cp, 2, MIR_STR, true), ca, 2);
  mir_b_drop(hl->b, vtxt);
  static const MirParam pp[1] = {{MIR_STR, (uint8_t)MM_BORROW}};
  (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_panic", pp, 1, MIR_VOID, false), &msg, 1);
  mir_b_drop(hl->b, msg);
  hl_emit_unwind_exit(hl);
}

MirValue hl_map_slot(HirLowerCtx *hl, MirValue map, MirTy map_ty, HirLocal key_loc, MirTy *val_out) {
  MirTy kty = MIR_NONE, vty = MIR_NONE;
  (void)mir_ty_is_map(hl->cx->module, map_ty, &kty, &vty);
  const uint32_t probe = hl_map_entry_ptr_fn(hl->cx, map_ty);
  const MirTy raw_kty = hl->local_tys[key_loc];
  MirValue key = hl->slots[key_loc] != MIR_NONE ? mir_b_load(hl->b, hl->slots[key_loc], raw_kty)
                                                : mir_b_use_var(hl->b, hl->vars[key_loc]);
  const MirTyData *kd = mir_ty_data(hl->cx->module, raw_kty);
  if (kd != NULL && kd->kind == MK_REF) key = mir_b_load(hl->b, key, kd->elem);
  const MirTyData *mkd = mir_ty_data(hl->cx->module, kty);
  if (mkd != NULL && mkd->is_opt && mir_b_ty(hl->b, key) == mkd->elem) {
    key = mir_b_opt_some(hl->b, key, kty);
  }
  const MirValue opt_slot = mir_b_call2(hl->b, probe, map, key);
  hl_emit_unwind_check(hl);
  const MirBlock found = mir_b_new_block(hl->b), missing = mir_b_new_block(hl->b);
  mir_b_cond(hl->b, mir_b_opt_is_some(hl->b, opt_slot), found, missing);
  mir_b_seal_block(hl->b, found);
  mir_b_seal_block(hl->b, missing);
  mir_b_switch_to(hl->b, missing);
  hl_panic_with_repr(hl, "map key not found: ", key, kty);
  mir_b_switch_to(hl->b, found);
  const MirTypeDef *mdef = &hl->cx->module->type_defs.ptr[mir_ty_data(hl->cx->module, map_ty)->id];
  const uint32_t slot_id = mir_ty_data(hl->cx->module, mdef->map_slot1 - 1)->id;
  if (val_out != NULL) *val_out = vty;
  return mir_b_ptr_field(hl->b, mir_b_opt_get(hl->b, opt_slot, MIR_PTR), slot_id, 2);
}

/* Marks locals that must live in a stack slot rather than a pure SSA MirVar
 * (e.g. projected writes/moves, var-arg aliases, address-of, resources, or move params across calls). */
bool hl_compute_needs_slot(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                           const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, bool is_closure,
                           uint8_t *needs_slot) {
  const size_t nblocks = hfn->blocks.len;
  const size_t nlocals = hfn->locals.len;
  hl_mark_proj_move_slots(hfn, needs_slot);
  for (size_t bi = 0; bi < nblocks; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < hfn->places.len &&
          (hfn->places.ptr[s.dst].proj_len > 0 || (s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag))) {
        needs_slot[hfn->places.ptr[s.dst].root] = 1;
      }
      if (s.kind == HS_ASSIGN && s.rvalue.a.place < hfn->places.len &&
          (s.rvalue.kind == HRV_ADDR_OF || s.rvalue.kind == HRV_ITER_INIT ||
           (s.rvalue.kind == HRV_REF &&
            (hfn->locals.ptr[hfn->places.ptr[s.rvalue.a.place].root].flags & HIR_LF_VAR) != 0))) {
        needs_slot[hfn->places.ptr[s.rvalue.a.place].root] = 1;
      }
      if (s.kind == HS_ASSIGN && s.rvalue.kind == HRV_MAKE_CLOSURE) {
        const HirProgram *hir = cx->program->hir;
        if (hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
          const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
          for (size_t k = 0; k < child->captures.len; k++) {
            const HirLocal ol = child->captures.ptr[k].outer_local;
            if (ol < nlocals && (hfn->locals.ptr[ol].flags & HIR_LF_VAR) != 0) needs_slot[ol] = 1;
          }
        }
      }
      if (s.kind == HS_ASSIGN) {
        if (s.rvalue.a.place < hfn->places.len && s.rvalue.a.ast != 0 &&
            ms_facts_conversion_of(facts, s.rvalue.a.ast, MS_CONV_REF) != NULL) {
          needs_slot[hfn->places.ptr[s.rvalue.a.place].root] = 1;
        }
        for (uint32_t ai = 0; ai < s.rvalue.nargs; ai++) {
          const HirOperand aop = s.rvalue.args[ai];
          if (aop.place < hfn->places.len && aop.ast != 0 &&
              ms_facts_conversion_of(facts, aop.ast, MS_CONV_REF) != NULL) {
            needs_slot[hfn->places.ptr[aop.place].root] = 1;
          }
        }
      }
      if (s.kind == HS_DROP && s.local != HIR_NO_LOCAL && s.dst < hfn->places.len) {
        needs_slot[hfn->places.ptr[s.dst].root] = 1;
      }
      if (s.kind == HS_STORAGE_DEAD && s.flag_val && s.local < nlocals) {
        needs_slot[s.local] = 1;
      }
    }
    const HirTerm t = bb->term;
    if (inst != NULL && inst->target.place && t.kind == HT_RETURN && t.value.place < hfn->places.len) {
      needs_slot[hfn->places.ptr[t.value.place].root] = 1;
      const HirPlaceId sp = hl_place_ret_src(hfn, bb, t.value.place, NULL);
      if (sp < hfn->places.len) needs_slot[hfn->places.ptr[sp].root] = 1;
    }
    if (t.kind != HT_CALL) continue;
    const MsCall *call = ms_facts_call(facts, t.ast);
    if (call == NULL) {
      if (t.nargs == 3 && t.args[0].place < hfn->places.len) needs_slot[hfn->places.ptr[t.args[0].place].root] = 1;
      continue;
    }
    for (uint32_t i = 0; i < call->arg_count && i < t.nargs; i++) {
      if ((call->args[i].flags & MS_PARAM_VAR) != 0) {
        const MsNode target = call->args[i].node.node;
        HirOperand op = t.args[i];
        for (uint32_t j = 0; j < t.nargs; j++) {
          if (t.args[j].ast == target) { op = t.args[j]; break; }
        }
        if (op.place < hfn->places.len) needs_slot[hfn->places.ptr[op.place].root] = 1;
      }
    }
    if (t.value.place != HIR_NO_PLACE) {
      const MirTy cty = hl_place_mty(cx, subst, hfn, t.value.place, recv_mty);
      const MirTyData *cd = cty != MIR_NONE ? mir_ty_data(cx->module, cty) : NULL;
      if (cd != NULL && cd->kind == MK_FN) {
        for (uint32_t i = 0; i < cd->nargs && i < t.nargs; i++) {
          if (mir_param_is_var(cd->owned, i) && t.args[i].place < hfn->places.len) {
            needs_slot[hfn->places.ptr[t.args[i].place].root] = 1;
          }
        }
      }
    }
    if (call->callee.kind == MS_REF_FUNCTION && t.nargs >= 1 && t.args[0].place < hfn->places.len) {
      const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
      if (hl_is_c_fn(cx, sym) &&
          ms_span_is_text(ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name), "pointer_to")) {
        needs_slot[hfn->places.ptr[t.args[0].place].root] = 1;
      }
    }
    if (call->callee.kind == MS_REF_METHOD && t.nargs >= 1 && t.args[0].place < hfn->places.len) {
      const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
      if (entry != NULL && entry->source != NULL && entry->source->mutating) {
        needs_slot[hfn->places.ptr[t.args[0].place].root] = 1;
      }
    }
    for (uint32_t j = 0; j < t.nargs; j++) {
      if (t.args[j].ast != 0 && t.args[j].place < hfn->places.len &&
          ms_facts_conversion_of(facts, t.args[j].ast, MS_CONV_REF) != NULL) {
        needs_slot[hfn->places.ptr[t.args[j].place].root] = 1;
      }
    }
    const MirTy dst_mty = t.dst < hfn->places.len ? hl_place_mty(cx, subst, hfn, t.dst, recv_mty) : MIR_VOID;
    const bool is_place_call =
        (dst_mty == MIR_PTR || (dst_mty != MIR_NONE && mir_ty_data(cx->module, dst_mty)->kind == MK_REF)) &&
        ms_own_declared_view_result(cx->program, &call->callee);
    if (is_place_call) {
      for (uint32_t j = 0; j < t.nargs; j++) {
        if (t.args[j].place < hfn->places.len) needs_slot[hfn->places.ptr[t.args[j].place].root] = 1;
      }
    }
  }
  bool fn_has_call = false;
  for (size_t bi = 0; bi < nblocks && !fn_has_call; bi++) {
    if (hfn->blocks.ptr[bi].term.kind == HT_CALL) fn_has_call = true;
  }
  for (size_t i = 0; i < nlocals; i++) {
    const MsTy raw = hfn->locals.ptr[i].ty;
    const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count) : MS_TY_NONE;
    if (ct != MS_TY_NONE && ms_check_holds_resource(cx->program, ct)) needs_slot[i] = 1;
    if (fn_has_call && i < hfn->nparams && stub->params[i + (is_closure ? 1u : 0u)].mode == MM_MOVE) {
      const MirTy pty = hl_local_mty(cx, subst, &hfn->locals.ptr[i], recv_mty);
      if (pty != MIR_NONE && mir_needs_drop(cx->module, pty)) needs_slot[i] = 1;
    }
  }
  return fn_has_call;
}

static MirTyKind hl_lane_kind(const HirLowerCtx *hl, MirTy vec) {
  return (MirTyKind)mir_ty_data(hl->cx->module, mir_ty_data(hl->cx->module, vec)->elem)->kind;
}
static bool hl_lane_is_float(MirTyKind k) { return k == MK_FLOAT || k == MK_FLOAT32; }
static bool hl_lane_is_unsigned(MirTyKind k) { return k == MK_UINT8 || k == MK_UINT16 || k == MK_UINT32 || k == MK_UINT64; }
static MirTy hl_mask_type(HirLowerCtx *hl, MirTy vec) {
  return mir_ty_vec(hl->cx->module, MIR_BOOL, mir_ty_data(hl->cx->module, vec)->id);
}
static MirValue hl_splat_const(HirLowerCtx *hl, MirTy vec, int64_t bits) {
  const MirTy elem = mir_ty_data(hl->cx->module, vec)->elem;
  const MirValue lane = elem == MIR_BOOL ? mir_b_bconst(hl->b, bits != 0) : mir_b_emit0(hl->b, MOP_Const, mir_imm_int(bits), elem);
  return mir_b_emit1(hl->b, MOP_VecSplat, lane, mir_imm_none(), vec);
}
static MirValue hl_vec_bin(HirLowerCtx *hl, MirVBin k, MirValue a, MirValue b) {
  return mir_b_emit2(hl->b, MOP_VecBin, a, b, mir_imm_kind((uint32_t)k), mir_b_ty(hl->b, a));
}
static MirValue hl_vec_cmp(HirLowerCtx *hl, MirCc cc, MirValue a, MirValue b) {
  return mir_b_emit2(hl->b, MOP_VecCmp, a, b, mir_imm_cc(cc), hl_mask_type(hl, mir_b_ty(hl->b, a)));
}
static MirValue hl_vec_shuf(HirLowerCtx *hl, MirVShuf k, int64_t amt, MirValue a, MirValue b) {
  MirImm imm = mir_imm_kind((uint32_t)k);
  imm.i = amt;
  return mir_b_emit2(hl->b, MOP_VecShuffle, a, b, imm, mir_b_ty(hl->b, a));
}
static MirValue hl_vec_truth(HirLowerCtx *hl, MirValue v, MirVRed k) {
  const MirTy ty = mir_b_ty(hl->b, v);
  const MirValue mask = hl_lane_kind(hl, ty) == MK_BOOL ? v : hl_vec_cmp(hl, MCC_NE, v, hl_splat_const(hl, ty, 0));
  return mir_b_emit1(hl->b, MOP_VecReduce, mask, mir_imm_kind((uint32_t)k), k == MVR_MASK ? MIR_INT : MIR_BOOL);
}

bool hl_simd_method_supported(MsSpan op, uint32_t argc) {
  static const char *const BIN[] = {"add", "subtract", "multiply", "divide", "bit_and", "bit_or", "bit_xor",
                                    "equal_lanes", "not_equal_lanes", "less_lanes", "less_equal_lanes",
                                    "greater_lanes", "greater_equal_lanes", "min", "max", "lane", "rotate_lanes",
                                    "shift_left", "shift_right", "interleave_low", "interleave_high", "even_lanes",
                                    "odd_lanes"};
  static const char *const UN[] = {"bit_not", "negate", "reverse_lanes", "bitmask", "any", "all"};
  if (argc == 2) {
    for (size_t i = 0; i < MS_COUNT_OF(BIN); i++) {
      if (ms_span_is_text(op, BIN[i])) return true;
    }
  } else if (argc == 1) {
    for (size_t i = 0; i < MS_COUNT_OF(UN); i++) {
      if (ms_span_is_text(op, UN[i])) return true;
    }
  } else if (argc == 3 && ms_span_is_text(op, "select")) {
    return true;
  }
  return false;
}

bool hl_emit_simd_method(HirLowerCtx *hl, MsSpan op, const MirValue *args, uint32_t argc, MirValue *out) {
  static const struct { const char *name; int kind, cc; } OPS[] = {
      {"add", MVB_ADD, -1}, {"subtract", MVB_SUB, -1}, {"multiply", MVB_MUL, -1}, {"divide", MVB_DIV, -1},
      {"bit_and", MVB_AND, -1}, {"bit_or", MVB_OR, -1}, {"bit_xor", MVB_XOR, -1},
      {"equal_lanes", -1, MCC_EQ}, {"not_equal_lanes", -1, MCC_NE}, {"less_lanes", -1, MCC_LT},
      {"less_equal_lanes", -1, MCC_LE}, {"greater_lanes", -1, MCC_GT}, {"greater_equal_lanes", -1, MCC_GE},
  };
  const MirTy vec = mir_b_ty(hl->b, args[0]);
  const MirTyKind lane = hl_lane_kind(hl, vec);
  for (size_t i = 0; argc == 2 && i < MS_COUNT_OF(OPS); i++) {
    if (!ms_span_is_text(op, OPS[i].name)) continue;
    if (OPS[i].kind >= 0) return *out = hl_vec_bin(hl, (MirVBin)OPS[i].kind, args[0], args[1]), true;
    const MirCc cc = hl_lane_is_unsigned(lane) ? mir_cc_unsigned((MirCc)OPS[i].cc) : (MirCc)OPS[i].cc;
    return *out = hl_vec_cmp(hl, cc, args[0], args[1]), true;
  }
  if (argc == 2 && (ms_span_is_text(op, "min") || ms_span_is_text(op, "max"))) {
    const bool lo = ms_span_is_text(op, "min");
    const MirVBin k = hl_lane_is_float(lane) ? (lo ? MVB_FMIN : MVB_FMAX)
                                             : hl_lane_is_unsigned(lane) ? (lo ? MVB_UMIN : MVB_UMAX)
                                                                         : (lo ? MVB_SMIN : MVB_SMAX);
    return *out = hl_vec_bin(hl, k, args[0], args[1]), true;
  }
  if (argc == 1 && ms_span_is_text(op, "bit_not")) {
    const int64_t ones = lane == MK_BOOL ? 1 : lane == MK_UINT8 ? 0xff : lane == MK_UINT16 ? 0xffff : lane == MK_UINT32 ? INT64_C(0xffffffff) : INT64_C(-1);
    return *out = hl_vec_bin(hl, MVB_XOR, args[0], hl_splat_const(hl, vec, ones)), true;
  }
  if (argc == 1 && ms_span_is_text(op, "negate")) {
    MirValue zero;
    if (hl_lane_is_float(lane)) {
      const double mz = -0.0;
      MirImm imm = {.tag = MI_FLOAT};
      __builtin_memcpy(&imm.i, &mz, sizeof mz);
      zero = mir_b_emit1(hl->b, MOP_VecSplat, mir_b_emit0(hl->b, MOP_Const, imm, mir_ty_data(hl->cx->module, vec)->elem), mir_imm_none(), vec);
    } else {
      zero = hl_splat_const(hl, vec, 0);
    }
    return *out = hl_vec_bin(hl, MVB_SUB, zero, args[0]), true;
  }
  if (argc == 3 && ms_span_is_text(op, "select")) {
    return *out = mir_b_emit3(hl->b, MOP_VecSelect, args[1], args[0], args[2], mir_imm_none(), vec), true;
  }
  if (argc == 2 && ms_span_is_text(op, "lane")) {
    const MirValue at = mir_b_emit2(hl->b, MOP_BoundsChk, args[1], mir_b_iconst(hl->b, (int64_t)mir_ty_data(hl->cx->module, vec)->id), mir_imm_none(), MIR_INT);
    hl_emit_fault_site(hl, at);
    return *out = mir_b_emit2(hl->b, MOP_VecLane, args[0], at, mir_imm_none(), mir_ty_data(hl->cx->module, vec)->elem), true;
  }
  if (argc == 2 && (ms_span_is_text(op, "shift_left") || ms_span_is_text(op, "shift_right"))) {
    const bool left = ms_span_is_text(op, "shift_left");
    const MirTy elem = mir_ty_data(hl->cx->module, vec)->elem;
    const int64_t last = (lane == MK_INT8 || lane == MK_UINT8 ? 8 : lane == MK_INT16 || lane == MK_UINT16 ? 16 : lane == MK_INT32 || lane == MK_UINT32 ? 32 : 64) - 1;
    const MirBlock ok = lower_branch_fail(hl->b, mir_b_icmp(hl->b, MCC_LT, args[1], mir_b_iconst(hl->b, 0)), true, true);
    hl_panic_with_repr(hl, "shift count must not be negative, found ", args[1], MIR_INT);
    mir_b_switch_to(hl->b, ok);
    const MirValue past = mir_b_icmp(hl->b, MCC_GT, args[1], mir_b_iconst(hl->b, last));
    MirValue amt = mir_b_select(hl->b, past, mir_b_iconst(hl->b, last), args[1]);
    if (elem != MIR_INT) amt = mir_b_emit1(hl->b, MOP_Conv, amt, mir_imm_none(), elem);
    const MirVBin vop = left ? MVB_SHL : hl_lane_is_unsigned(lane) ? MVB_LSHR : MVB_ASHR;
    const MirValue shifted = hl_vec_bin(hl, vop, args[0], mir_b_emit1(hl->b, MOP_VecSplat, amt, mir_imm_none(), vec));
    if (vop == MVB_ASHR) return *out = shifted, true;
    const MirValue mask = mir_b_emit1(hl->b, MOP_VecSplat, past, mir_imm_none(), mir_ty_vec(hl->cx->module, MIR_BOOL, mir_ty_data(hl->cx->module, vec)->id));
    return *out = mir_b_emit3(hl->b, MOP_VecSelect, mask, hl_splat_const(hl, vec, 0), shifted, mir_imm_none(), vec), true;
  }
  if (argc == 2 && ms_span_is_text(op, "rotate_lanes")) {
    const int64_t lanes = (int64_t)mir_ty_data(hl->cx->module, vec)->id;
    const MirValue low = mir_b_binop(hl->b, MOP_And, args[1], mir_b_iconst(hl->b, lanes - 1));
    MirValue res = args[0];
    for (int64_t k = 1; k < lanes; k++) {
      const MirValue here = mir_b_emit1(hl->b, MOP_VecSplat, mir_b_icmp(hl->b, MCC_EQ, low, mir_b_iconst(hl->b, k)), mir_imm_none(), hl_mask_type(hl, vec));
      res = mir_b_emit3(hl->b, MOP_VecSelect, here, hl_vec_shuf(hl, MVS_ROT, k, args[0], args[0]), res, mir_imm_none(), vec);
    }
    return *out = res, true;
  }
  if (argc == 1 && ms_span_is_text(op, "reverse_lanes")) return *out = hl_vec_shuf(hl, MVS_REVERSE, 0, args[0], args[0]), true;
  static const struct { const char *name; MirVShuf kind; } SHUFS[] = {
      {"interleave_low", MVS_ZIP_LO}, {"interleave_high", MVS_ZIP_HI}, {"even_lanes", MVS_EVEN}, {"odd_lanes", MVS_ODD}};
  for (size_t i = 0; argc == 2 && i < MS_COUNT_OF(SHUFS); i++) {
    if (ms_span_is_text(op, SHUFS[i].name)) return *out = hl_vec_shuf(hl, SHUFS[i].kind, 0, args[0], args[1]), true;
  }
  if (argc == 1 && ms_span_is_text(op, "bitmask")) return *out = hl_vec_truth(hl, args[0], MVR_MASK), true;
  if (argc == 1 && (ms_span_is_text(op, "any") || ms_span_is_text(op, "all"))) {
    return *out = hl_vec_truth(hl, args[0], ms_span_is_text(op, "any") ? MVR_ANY : MVR_ALL), true;
  }
  return false;
}

static MirValue hl_simd_seq_addr(HirLowerCtx *hl, MirValue seq, MirValue index, MirTy vec) {
  const MirTy seq_ty = mir_b_ty(hl->b, seq);
  const MirTyData *d = mir_ty_data(hl->cx->module, seq_ty);
  const MirTypeDef *def = &hl->cx->module->type_defs.ptr[d->id];
  const MirValue buf = mir_b_type_get(hl->b, seq, d->id, 0, def->fields[0].ty);
  const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
  const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bd->id];
  const MirValue len_u = mir_b_type_get(hl->b, buf, bd->id, 1, bdef->fields[1].ty);
  const MirValue len = mir_b_ty(hl->b, len_u) == MIR_INT ? len_u : mir_b_emit1(hl->b, MOP_Conv, len_u, mir_imm_none(), MIR_INT);
  if (mir_b_ty(hl->b, index) == MIR_UINT64) index = mir_b_emit1(hl->b, MOP_Conv, index, mir_imm_none(), MIR_INT);
  const MirValue first = mir_b_emit2(hl->b, MOP_BoundsChk, index, len, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, first);
  const MirValue last = mir_b_emit2(hl->b, MOP_BoundsChk,
                                    mir_b_binop(hl->b, MOP_IAdd, first, mir_b_iconst(hl->b, (int64_t)mir_ty_data(hl->cx->module, vec)->id - 1)),
                                    len, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, last);
  const MirValue base = mir_b_opt_get(hl->b, mir_b_type_get(hl->b, buf, bd->id, 0, bdef->fields[0].ty), MIR_PTR);
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const int64_t stride = (int64_t)mir_type_mem(&l, mir_ty_data(hl->cx->module, vec)->elem).size;
  mir_layouts_free(&l);
  return mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, first, mir_b_iconst(hl->b, stride)), mir_imm_none(), MIR_PTR);
}

MirValue hl_emit_simd_load(HirLowerCtx *hl, MirValue seq, MirValue index, MirTy vec) {
  return mir_b_emit1(hl->b, MOP_VecLoad, hl_simd_seq_addr(hl, seq, index, vec), mir_imm_none(), vec);
}

void hl_emit_simd_store(HirLowerCtx *hl, MirValue seq, MirValue index, MirValue vec) {
  const MirValue a[2] = {hl_simd_seq_addr(hl, seq, index, mir_b_ty(hl->b, vec)), vec};
  (void)mir_b_emit(hl->b, MOP_VecStore, a, 2, mir_imm_none(), MIR_NONE);
}

bool hl_array_info(Lower *cx, MirTy ty, uint32_t *len_out, MirTy *elem_out) {
  if (ty == MIR_NONE) return false;
  const MirTyData *d = mir_ty_data(cx->module, ty);
  if (d == NULL) return false;
  if (d->kind == MK_ARRAY) {
    if (len_out != NULL) *len_out = d->id;
    if (elem_out != NULL) *elem_out = d->elem;
    return true;
  }
  if (d->kind == MK_TYPE && cx->module->type_defs.ptr[d->id].c_struct) {
    const MsTy src = lower_source_type(cx, ty);
    uint32_t len = 0;
    MsTy ems = MS_TY_NONE;
    if (src != MS_TY_NONE && ms_ty_array(&cx->program->types, src, &len, &ems)) {
      if (len_out != NULL) *len_out = len;
      if (elem_out != NULL) *elem_out = lower_type(cx, NULL, ems);
      return true;
    }
  }
  return false;
}

MirValue hl_emit_make_array(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty) {
  uint32_t len = 0;
  MirTy elem = MIR_NONE;
  if (!hl_array_info(hl->cx, dst_ty, &len, &elem)) {
    (void)mir_ty_is_list(hl->cx->module, dst_ty, &elem);
    const uint32_t lid = mir_ty_data(hl->cx->module, dst_ty)->id;
    const MirTy buf_ty = hl->cx->module->type_defs.ptr[lid].fields[0].ty;
    const uint32_t bid = mir_ty_data(hl->cx->module, buf_ty)->id;
    const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bid];
    MirValue opt_ptr = mir_b_opt_none(hl->b, bdef->fields[0].ty);
    if (rv->nargs > 0) {
      MirLayouts l;
      mir_layouts_init(&l, hl->cx->module);
      const int64_t stride = (int64_t)mir_type_mem(&l, elem).size;
      mir_layouts_free(&l);
      const MirParam ap = {MIR_INT, (uint8_t)MM_BORROW};
      const uint32_t alloc_fn = lower_rt_extern(hl->cx, "msrt_alloc", &ap, 1, MIR_PTR, false);
      const MirValue mem =
          mir_b_call_rt1(hl->b, alloc_fn, mir_b_iconst(hl->b, stride > 0 ? stride * (int64_t)rv->nargs : 1));
      const bool drops = mir_needs_drop(hl->cx->module, elem);
      for (uint32_t i = 0; i < rv->nargs; i++) {
        const MirValue item =
            hl_coerce_ref(hl, hl_apply_conv(hl, rv->args[i].ast, hl_load_operand(hl, rv->args[i], true, NULL), true), elem, true);
        const MirValue slot =
            i == 0 ? mem : mir_b_emit2(hl->b, MOP_PtrAdd, mem, mir_b_iconst(hl->b, stride * (int64_t)i), mir_imm_none(), MIR_PTR);
        mir_b_store_or_put(hl->b, slot, item, drops);
      }
      opt_ptr = mir_b_opt_some(hl->b, mem, bdef->fields[0].ty);
    }
    const MirValue n = mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)rv->nargs), MIR_UINT64);
    const MirValue bf[3] = {opt_ptr, n, n};
    const MirValue buf = mir_b_emit(hl->b, MOP_TypeNew, bf, 3, mir_imm_type(bid), buf_ty);
    return mir_b_emit(hl->b, MOP_TypeNew, &buf, 1, mir_imm_type(lid), dst_ty);
  }
  const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
  if (d->kind != MK_ARRAY) {
    MirValue svals[16], *vals = len <= 16 ? svals : ms_alloc(len * sizeof *vals);
    for (uint32_t i = 0; i < rv->nargs; i++) {
      vals[i] = hl_coerce_ref(hl, hl_apply_conv(hl, rv->args[i].ast, hl_load_operand(hl, rv->args[i], false, NULL), false), elem, false);
    }
    const MirValue res = mir_b_emit(hl->b, MOP_TypeNew, vals, len, mir_imm_type(d->id), dst_ty);
    if (vals != svals) ms_free(vals);
    return res;
  }
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const int64_t stride = (int64_t)mir_type_mem(&l, elem).size;
  mir_layouts_free(&l);
  const MirValue slot = mir_b_emit0(hl->b, MOP_Slot, mir_imm_int(stride * (int64_t)len), dst_ty);
  const bool drops = mir_needs_drop(hl->cx->module, elem);
  for (uint32_t i = 0; i < rv->nargs; i++) {
    const MirValue ev = hl_coerce_ref(hl, hl_apply_conv(hl, rv->args[i].ast, hl_load_operand(hl, rv->args[i], true, NULL), true), elem, true);
    const MirValue p = mir_b_emit2(hl->b, MOP_PtrAdd, slot, mir_b_iconst(hl->b, (int64_t)i * stride), mir_imm_none(), MIR_PTR);
    mir_b_store_or_put(hl->b, p, ev, drops);
  }
  return slot;
}

MirValue hl_emit_probe(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty) {
  MirTy cty = MIR_NONE;
  MirValue cont = hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, false, &cty), false);
  const MirTyData *cd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, cont));
  if (cd != NULL && cd->kind == MK_REF) {
    cont = mir_b_load(hl->b, cont, cd->elem);
    cty = cd->elem;
    cd = mir_ty_data(hl->cx->module, cty);
  } else {
    cty = mir_b_ty(hl->b, cont);
  }
  if (cd != NULL && cd->is_opt) {
    cont = mir_b_opt_get(hl->b, cont, cd->elem);
    cty = cd->elem;
    cd = mir_ty_data(hl->cx->module, cty);
  }
  MirValue ptr = mir_b_ptr_null(hl->b);
  MirTy kty = MIR_NONE, vty = MIR_NONE;
  if (mir_ty_is_map(hl->cx->module, cty, &kty, &vty)) {
    const uint32_t probe = hl_map_entry_ptr_fn(hl->cx, cty);
    MirValue key = hl_apply_conv(hl, rv->b.ast, hl_load_operand(hl, rv->b, false, NULL), false);
    const MirTyData *kd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, key));
    if (kd != NULL && kd->kind == MK_REF) key = mir_b_load(hl->b, key, kd->elem);
    const MirValue opt_slot = mir_b_call2(hl->b, probe, cont, key);
    hl_emit_unwind_check(hl);
    const MirTypeDef *mdef = &hl->cx->module->type_defs.ptr[mir_ty_data(hl->cx->module, cty)->id];
    const uint32_t slot_id = mir_ty_data(hl->cx->module, mdef->map_slot1 - 1)->id;
    const MirValue raw_slot = mir_b_select(hl->b, mir_b_opt_is_some(hl->b, opt_slot),
                                           mir_b_opt_get(hl->b, opt_slot, MIR_PTR), ptr);
    ptr = mir_b_select(hl->b, mir_b_opt_is_some(hl->b, opt_slot), mir_b_ptr_field(hl->b, raw_slot, slot_id, 2), ptr);
  } else if (mir_ty_is_list(hl->cx->module, cty, &vty)) {
    MirValue idx = hl_apply_conv(hl, rv->b.ast, hl_load_operand(hl, rv->b, false, NULL), false);
    if (mir_b_ty(hl->b, idx) != MIR_INT) idx = mir_b_emit1(hl->b, MOP_Conv, idx, mir_imm_none(), MIR_INT);
    const MirTypeDef *ldef = &hl->cx->module->type_defs.ptr[cd->id];
    const MirValue buf = mir_b_type_get(hl->b, cont, cd->id, 0, ldef->fields[0].ty);
    const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
    const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bd->id];
    const MirValue base_opt = mir_b_type_get(hl->b, buf, bd->id, 0, bdef->fields[0].ty);
    const MirValue len_u = mir_b_type_get(hl->b, buf, bd->id, 1, bdef->fields[1].ty);
    const MirValue len = mir_b_ty(hl->b, len_u) == MIR_INT ? len_u : mir_b_emit1(hl->b, MOP_Conv, len_u, mir_imm_none(), MIR_INT);
    const MirValue ge0 = mir_b_icmp(hl->b, MCC_GE, idx, mir_b_iconst(hl->b, 0));
    const MirValue lt = mir_b_icmp(hl->b, MCC_LT, idx, len);
    const MirValue in_b = mir_b_binop(hl->b, MOP_And, ge0, lt);
    const MirValue base = mir_b_select(hl->b, mir_b_opt_is_some(hl->b, base_opt),
                                       mir_b_opt_get(hl->b, base_opt, MIR_PTR), ptr);
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const int64_t stride = (int64_t)mir_type_mem(&l, vty).size;
    mir_layouts_free(&l);
    const MirValue ep = mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, idx, mir_b_iconst(hl->b, stride)),
                                    mir_imm_none(), MIR_PTR);
    ptr = mir_b_select(hl->b, in_b, ep, ptr);
  }
  return dst_ty == MIR_PTR ? ptr : mir_b_emit1(hl->b, MOP_Conv, ptr, mir_imm_none(), dst_ty);
}

uint32_t hl_term_succ_count(const HirTerm *t) {
  switch ((HirTermKind)t->kind) {
  case HT_GOTO: return t->target != HIR_NO_BLOCK ? 1u : 0u;
  case HT_BRANCH: return (t->target != HIR_NO_BLOCK ? 1u : 0u) + (t->alt != HIR_NO_BLOCK ? 1u : 0u);
  case HT_CALL: return (t->target != HIR_NO_BLOCK ? 1u : 0u) + (t->alt != HIR_NO_BLOCK ? 1u : 0u);
  case HT_SWITCH: return t->narms + (t->target != HIR_NO_BLOCK ? 1u : 0u);
  default: return 0u;
  }
}

HirBlock hl_term_succ_at(const HirTerm *t, uint32_t i) {
  switch ((HirTermKind)t->kind) {
  case HT_GOTO: return t->target;
  case HT_BRANCH: return i == 0 && t->target != HIR_NO_BLOCK ? t->target : t->alt;
  case HT_CALL: return i == 0 && t->target != HIR_NO_BLOCK ? t->target : t->alt;
  case HT_SWITCH: return i < t->narms ? t->arms[i].target : t->target;
  default: return HIR_NO_BLOCK;
  }
}

uint32_t hl_compute_rpo(const HirFunc *fn, HirBlock *rpo) {
  const uint32_t nb = (uint32_t)fn->blocks.len;
  uint8_t *vis = ms_alloc_zeroed(nb);
  HirBlock *stk = ms_alloc(nb * sizeof *stk);
  uint32_t *idx = ms_alloc_zeroed(nb * sizeof *idx);
  uint32_t sp = 0, out = 0;
  vis[0] = 1;
  stk[sp++] = 0;
  while (sp > 0) {
    const HirBlock b = stk[sp - 1];
    const HirTerm *t = &fn->blocks.ptr[b].term;
    const uint32_t ns = hl_term_succ_count(t);
    if (idx[b] < ns) {
      const HirBlock sb = hl_term_succ_at(t, idx[b]++);
      if (sb < nb && !vis[sb]) { vis[sb] = 1; stk[sp++] = sb; }
    } else {
      sp--;
      rpo[out++] = b;
    }
  }
  for (uint32_t i = 0; i < out / 2; i++) {
    const HirBlock tmp = rpo[i];
    rpo[i] = rpo[out - 1 - i];
    rpo[out - 1 - i] = tmp;
  }
  ms_free(vis);
  ms_free(stk);
  ms_free(idx);
  return out;
}

MirValue hl_var_arg_addr(HirLowerCtx *hl, HirPlaceId pid) {
  if (pid >= hl->hfn->places.len) return MIR_NONE;
  const HirPlace p = hl->hfn->places.ptr[pid];
  if (hl->slots[p.root] == MIR_NONE) {
    if (p.proj_len == 0 && hl->local_tys[p.root] == MIR_PTR) return mir_b_use_var(hl->b, hl->vars[p.root]);
    if (hl->local_tys[p.root] != MIR_PTR) {
      const MirTy rty = hl->local_tys[p.root];
      const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(hl->cx->module, rty) : NULL;
      if (p.proj_len == 0 && rd != NULL && rd->kind == MK_REF) return mir_b_use_var(hl->b, hl->vars[p.root]);
      return MIR_NONE;
    }
  }
  MirTy cur = MIR_VOID;
  const MirValue addr = hl_place_addr(hl, pid, &cur);
  const MirTyData *cd = cur != MIR_NONE ? mir_ty_data(hl->cx->module, cur) : NULL;
  if (cd != NULL && cd->kind == MK_REF) return mir_b_load(hl->b, addr, cur);
  return addr;
}

MirValue hl_coerce_ref(HirLowerCtx *hl, MirValue v, MirTy expected_ty, bool want_owned) {
  const MirTy vty = mir_b_ty(hl->b, v);
  const MirTyData *vd = vty != MIR_NONE ? mir_ty_data(hl->cx->module, vty) : NULL;
  if (vd != NULL && vd->kind == MK_REF && expected_ty == vd->elem) {
    v = mir_b_load(hl->b, v, vd->elem);
    if (want_owned && mir_needs_drop(hl->cx->module, vd->elem)) v = mir_b_clone(hl->b, v, vd->elem);
  } else if (vty == MIR_PTR && expected_ty != MIR_PTR && expected_ty != MIR_NONE) {
    const MirTyData *ed = mir_ty_data(hl->cx->module, expected_ty);
    if (ed != NULL && ed->kind == MK_REF) {
      v = mir_b_emit1(hl->b, MOP_Conv, v, mir_imm_none(), expected_ty);
    } else if (ed == NULL || !ed->is_opt) {
      v = mir_b_load(hl->b, v, expected_ty);
      if (want_owned && mir_needs_drop(hl->cx->module, expected_ty)) v = mir_b_clone(hl->b, v, expected_ty);
    }
  }
  return v;
}

MirTy hl_c_union_field_ty(Lower *cx, MirTy uty, uint32_t idx) {
  const MsTy src = lower_source_type(cx, uty);
  const MsDef *def = src != MS_TY_NONE ? ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, src)->def) : NULL;
  if (def == NULL || idx >= def->fields.len) return MIR_NONE;
  return lower_type(cx, NULL, def->fields.ptr[idx].ty);
}

void hl_trace_fallback(Lower *cx, const MirFunc *stub, const char *why) {
  if (!cx->hir_lower_stats) return;
  MsString tr = ms_string_empty();
  if (ms_env_get("MS_HIR_LOWER_TRACE", &tr) && ms_string_span(&tr).len != 0) {
    const MsSpan fnm = ms_names_span(&cx->module->names, stub->name);
    fprintf(stderr, "hir_fallback: %s %.*s\n", why, (int)fnm.len, fnm.ptr);
  }
  ms_string_release(&tr);
}


