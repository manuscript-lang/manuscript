/* compiler/lower/hir_lower_util.c: unwind, closure, and ABI helpers shared by HIR lowering. */
#include "compiler/lower/hir_lower_internal.h"
#include "base/alloc.h"

void hl_emit_unwind_exit(HirLowerCtx *hl) {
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
  lower_ret_undef(hl->b, false);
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
    caps[k] = (LowerCapture){.kind = MS_REF_LOCAL, .ty = ity};
    MirValue cv = hl->slots[ol] != MIR_NONE ? mir_b_load(hl->b, hl->slots[ol], oty) : mir_b_use_var(hl->b, hl->vars[ol]);
    cv = hl_coerce_ref(hl, cv, ity, escapes);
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
  (void)hl_lower_body_into(hl->cx, NULL, &stub, slot, hl->subst, child, hl->receiver_mty, true);
  const MirValue made = mir_b_emit(hl->b, MOP_ClosureNew, cvals, ncaps, mir_imm_func(slot), fn_ty);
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
