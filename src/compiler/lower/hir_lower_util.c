/* compiler/lower/hir_lower_util.c: unwind, closure, and ABI helpers shared by HIR lowering. */
#include "compiler/lower/hir_lower_internal.h"
#include "base/alloc.h"
#include "base/env.h"
#include <stdio.h>

void hl_emit_guarded_cleanup(HirLowerCtx *hl, uint32_t idx, bool is_close, bool shield) {
  const bool cold = mir_b_func(hl->b)->blocks.ptr[hl->b->cur].cold;
  const MirBlock run = mir_b_new_block(hl->b), skip = mir_b_new_block(hl->b);
  if (cold) {
    mir_b_func(hl->b)->blocks.ptr[run].cold = true;
    mir_b_func(hl->b)->blocks.ptr[skip].cold = true;
  }
  mir_b_cond_enter(hl->b, mir_b_load(hl->b, hl->res_live[idx], MIR_BOOL), run, skip);
  mir_b_store(hl->b, hl->res_live[idx], mir_b_bconst(hl->b, false));
  if (shield) hl_call_void_rt(hl, "msrt_shield_enter");
  if (is_close) (void)mir_b_call1(hl->b, hl->res_closer[idx], hl->slots[idx]);
  else mir_b_drop(hl->b, mir_b_load(hl->b, hl->slots[idx], hl->local_tys[idx]));
  if (shield) hl_call_void_rt(hl, "msrt_shield_exit");
  mir_b_jmp(hl->b, skip);
  mir_b_enter(hl->b, skip);
}

void hl_call_void_rt(HirLowerCtx *hl, const char *name) {
  (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, name, NULL, 0, MIR_VOID, false), NULL, 0);
}

void hl_emit_live_cleanup(HirLowerCtx *hl, bool unwind_pause) {
  if (hl->has_res_unwind && hl->res_closer != NULL && hl->res_live != NULL) {
    if (unwind_pause) hl_call_void_rt(hl, "msrt_unwinding_pause");
    hl_call_void_rt(hl, "msrt_shield_enter");
    for (uint32_t i = (uint32_t)hl->hfn->locals.len; i > 0; i--) {
      const uint32_t idx = i - 1;
      if (hl->res_closer[idx] == MIR_NONE || hl->res_live[idx] == MIR_NONE) continue;
      if (hl->borrowed_local != NULL && hl->borrowed_local[idx] != 0 && hl->borrowed_local[idx] != 4) continue;
      if (!hl_emit_res_field_unwind(hl, idx)) hl_emit_guarded_cleanup(hl, idx, true, false);
    }
    hl_call_void_rt(hl, "msrt_shield_exit");
    if (unwind_pause) hl_call_void_rt(hl, "msrt_unwinding_resume");
  }
  if (hl->has_drop_unwind && hl->res_closer != NULL && hl->res_live != NULL) {
    for (uint32_t i = (uint32_t)hl->hfn->locals.len; i > 0; i--) {
      const uint32_t idx = i - 1;
      if (hl->res_closer[idx] != MIR_NONE || hl->res_live[idx] == MIR_NONE || hl->slots[idx] == MIR_NONE) continue;
      if (hl->borrowed_local != NULL && hl->borrowed_local[idx] != 0 && hl->borrowed_local[idx] != 4) continue;
      if (!hl_emit_res_field_unwind(hl, idx)) hl_emit_guarded_cleanup(hl, idx, false, false);
    }
  }
  if (hl->close_err_slot != MIR_NONE && mir_needs_drop(hl->cx->module, hl->opt_err_ty)) {
    const MirValue ce = mir_b_load(hl->b, hl->close_err_slot, hl->opt_err_ty);
    mir_b_drop(hl->b, ce);
    mir_b_store(hl->b, hl->close_err_slot, mir_b_opt_none(hl->b, hl->opt_err_ty));
  }
  hl_emit_default_drops(hl, hl->def_drop_flags);
}

void hl_emit_cur_ssa_drops(HirLowerCtx *hl) {
  if (hl->cur_unwind_drops == NULL || hl->cur_nunwind_drops == 0) return;
  const uint32_t np = hl->hfn->nparams;
  for (uint32_t k = 0; k < hl->cur_nunwind_drops; k++) {
    const HirLocal idx = hl->cur_unwind_drops[k];
    if (idx >= hl->hfn->locals.len || hl->slots[idx] != MIR_NONE || hl->vars[idx] == MIR_NONE) continue;
    if (hl->local_tys[idx] == MIR_PTR || !mir_needs_drop(hl->cx->module, hl->local_tys[idx])) continue;
    if (hl->borrowed_local != NULL && hl->borrowed_local[idx] != 0 && hl->borrowed_local[idx] != 4) continue;
    if (hl->is_drop && idx == 0) continue;
    if (idx < np && hl->stub != NULL && hl->stub->params[idx + hl->poff].mode != MM_MOVE &&
        (hl->hfn->locals.ptr[idx].flags & HIR_LF_VAR) == 0) continue;
    mir_b_drop(hl->b, mir_b_use_var(hl->b, hl->vars[idx]));
  }
}

void hl_emit_unwind_body(HirLowerCtx *hl) {
  hl_emit_live_cleanup(hl, true);
  lower_ret_undef(hl->b, false);
}

static MirBlock hl_intern_unwind_pad(HirLowerCtx *hl, HirLocal local, MirBlock next) {
  for (uint32_t pi = hl->unwind_pad_head[local]; pi != UINT32_MAX; pi = hl->unwind_pads[pi].next_bucket) {
    if (hl->unwind_pads[pi].next == next) return hl->unwind_pads[pi].bb;
  }
  const MirBlock bb = mir_b_new_block(hl->b);
  mir_b_func(hl->b)->blocks.ptr[bb].cold = true;
  if (hl->unwind_pad_len == hl->unwind_pad_cap) {
    const uint32_t ncap = hl->unwind_pad_cap == 0 ? 16u : hl->unwind_pad_cap * 2u;
    HlUnwindPad *np = MS_ARENA_NEW_ARRAY_UNINIT(hl->scratch, HlUnwindPad, ncap);
    if (hl->unwind_pad_len > 0) __builtin_memcpy(np, hl->unwind_pads, hl->unwind_pad_len * sizeof *np);
    hl->unwind_pads = np;
    hl->unwind_pad_cap = ncap;
  }
  const uint32_t idx = hl->unwind_pad_len++;
  hl->unwind_pads[idx] = (HlUnwindPad){.local = local, .next = next, .bb = bb, .next_bucket = hl->unwind_pad_head[local]};
  hl->unwind_pad_head[local] = idx;
  return bb;
}

void hl_emit_unwind_pads(HirLowerCtx *hl) {
  for (uint32_t i = hl->unwind_pad_len; i > 0; i--) {
    const HlUnwindPad p = hl->unwind_pads[i - 1];
    mir_b_seal_block(hl->b, p.bb);
    mir_b_switch_to(hl->b, p.bb);
    const MirValue v = (hl->single_def_ok[p.local] != 0 && hl->single_def_val[p.local] != MIR_NONE)
                           ? hl->single_def_val[p.local]
                           : mir_b_use_var(hl->b, hl->vars[p.local]);
    if (v != MIR_NONE) mir_b_drop(hl->b, v);
    if (p.next != MIR_NONE) mir_b_jmp(hl->b, p.next);
    else lower_ret_undef(hl->b, false);
  }
}

void hl_emit_unwind_exit(HirLowerCtx *hl) {
  for (uint32_t k = hl->inflight_len; k > 0; k--) {
    const HlInflightDrop d = hl->inflight[k - 1];
    if (d.slot_ty != MIR_NONE) {
      mir_b_drop(hl->b, mir_b_take(hl->b, d.val, d.slot_ty));
    } else if (d.opt_box_only) {
      const MirTyData *vd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, d.val));
      mir_b_alt_release(hl->b, d.val, vd->id, MIR_OPT_SOME, UINT32_MAX);
    } else {
      hl_release_moved_param(hl->cx, hl->b, d.val, mir_b_ty(hl->b, d.val), d.ms);
    }
  }
  MirBlock target = MIR_NONE;
  if (hl->has_res_unwind || hl->has_drop_unwind) {
    if (hl->unwind_bb == MIR_NONE) {
      hl->unwind_bb = mir_b_new_block(hl->b);
      mir_b_func(hl->b)->blocks.ptr[hl->unwind_bb].cold = true;
    }
    target = hl->unwind_bb;
  }
  if (hl->cur_unwind_drops != NULL && hl->cur_nunwind_drops > 0) {
    const uint32_t np = hl->hfn->nparams;
    const uint32_t cap = hl->cur_nunwind_drops;
    HirLocal stack_buf[64];
    HirLocal *drops = cap <= 64 ? stack_buf : ms_alloc(cap * sizeof *drops);
    uint32_t nd = 0;
    for (uint32_t k = 0; k < cap; k++) {
      const HirLocal idx = hl->cur_unwind_drops[k];
      if (idx >= hl->hfn->locals.len || hl->slots[idx] != MIR_NONE || hl->vars[idx] == MIR_NONE) continue;
      if (hl->local_tys[idx] == MIR_PTR || !mir_needs_drop(hl->cx->module, hl->local_tys[idx])) continue;
      if (hl->borrowed_local != NULL && hl->borrowed_local[idx] != 0 && hl->borrowed_local[idx] != 4) continue;
      if (hl->is_drop && idx == 0) continue;
      if (idx < np && hl->stub != NULL && hl->stub->params[idx + hl->poff].mode != MM_MOVE &&
          (hl->hfn->locals.ptr[idx].flags & HIR_LF_VAR) == 0) continue;
      drops[nd++] = idx;
    }
    uint32_t split = nd;
    while (split > 0 && hl->single_def_ok != NULL && hl->single_def_ok[drops[split - 1]] != 0) {
      target = hl_intern_unwind_pad(hl, drops[split - 1], target);
      split--;
    }
    for (uint32_t k = 0; k < split; k++) {
      mir_b_drop(hl->b, mir_b_use_var(hl->b, hl->vars[drops[k]]));
    }
    if (drops != stack_buf) ms_free(drops);
  }
  if (target == MIR_NONE) {
    lower_ret_undef(hl->b, false);
    return;
  }
  mir_b_jmp(hl->b, target);
}

void hl_emit_fault_site(HirLowerCtx *hl, MirValue checked) {
  const MirValue faulted = mir_b_emit1(hl->b, MOP_FaultSite, checked, mir_imm_none(), MIR_BOOL);
  const MirBlock ok_bb = lower_branch_fail(hl->b, faulted, true, true);
  hl_emit_unwind_exit(hl);
  mir_b_switch_to(hl->b, ok_bb);
}

void hl_emit_unwind_check_dropping_list(HirLowerCtx *hl, const MirValue *vals, const bool *drop, uint32_t count) {
  /* A stdlib `drop` hook runs during unwind without pausing `msrt_unwinding`, so checking the flag
   * after a call inside `drop` would abort cleanup mid-way (e.g. leaking Table.index or a spinlock). */
  if (hl->is_drop && !hl->stub->closer) return;
  if (hl->cx->unwinding == MIR_NONE) {
    hl->cx->unwinding = mir_extern_get(hl->cx->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  }
  const MirValue unw = mir_b_call_rt(hl->b, hl->cx->unwinding, NULL, 0);
  const MirBlock ok_bb = lower_branch_fail(hl->b, unw, true, true);
  for (uint32_t i = 0; i < count; i++) {
    if ((drop == NULL || drop[i]) && vals[i] != MIR_NONE && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, vals[i]))) {
      mir_b_drop(hl->b, vals[i]);
    }
  }
  hl_emit_unwind_exit(hl);
  mir_b_switch_to(hl->b, ok_bb);
}

void hl_emit_unwind_check_dropping(HirLowerCtx *hl, MirValue v) {
  hl_emit_unwind_check_dropping_list(hl, &v, NULL, v != MIR_NONE ? 1u : 0u);
}

void hl_emit_unwind_check(HirLowerCtx *hl) { hl_emit_unwind_check_dropping_list(hl, NULL, NULL, 0); }

MirValue hl_emit_shielded_close_result(HirLowerCtx *hl, uint32_t slot_result_fn, MirValue addr) {
  hl_call_void_rt(hl, "msrt_shield_enter");
  const MirValue res = mir_b_call1(hl->b, slot_result_fn, addr);
  if (hl->cx->unwinding == MIR_NONE) {
    hl->cx->unwinding =
        mir_extern_get(hl->cx->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  }
  const MirValue inner_unw = mir_b_call_rt(hl->b, hl->cx->unwinding, NULL, 0);
  const MirBlock inner_ok = lower_branch_fail(hl->b, inner_unw, true, true);
  hl_call_void_rt(hl, "msrt_shield_exit");
  hl_emit_unwind_exit(hl);
  mir_b_switch_to(hl->b, inner_ok);
  hl_call_void_rt(hl, "msrt_shield_exit");
  hl_emit_unwind_check_dropping(hl, res);
  return res;
}

void hl_emit_unwind_check_conv_drops(HirLowerCtx *hl, const HlConvDrop *drops, uint32_t n) {
  if (hl->is_drop && !hl->stub->closer) return;
  if (hl->cx->unwinding == MIR_NONE) {
    hl->cx->unwinding = mir_extern_get(hl->cx->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  }
  const MirValue unw = mir_b_call_rt(hl->b, hl->cx->unwinding, NULL, 0);
  const MirBlock ok_bb = lower_branch_fail(hl->b, unw, true, true);
  hl_emit_conv_drops(hl, drops, n);
  hl_emit_unwind_exit(hl);
  mir_b_switch_to(hl->b, ok_bb);
}

MirValue hl_emit_clone_dropping(HirLowerCtx *hl, MirValue v, MirTy ty, const MirValue *vals, const bool *drop,
                                uint32_t count) {
  const MirValue c = mir_b_clone(hl->b, v, ty);
  if (mir_clone_can_unwind(hl->cx->module, ty)) hl_emit_unwind_check_dropping_list(hl, vals, drop, count);
  return c;
}

MirValue hl_emit_clone_conv_drops(HirLowerCtx *hl, MirValue v, MirTy ty, const HlConvDrop *drops, uint32_t n) {
  const MirValue c = mir_b_clone(hl->b, v, ty);
  if (mir_clone_can_unwind(hl->cx->module, ty)) hl_emit_unwind_check_conv_drops(hl, drops, n);
  return c;
}

MirValue hl_emit_clone(HirLowerCtx *hl, MirValue v, MirTy ty) {
  return hl_emit_clone_dropping(hl, v, ty, NULL, NULL, 0);
}

MirValue hl_emit_closure(HirLowerCtx *hl, uint32_t child_id, MirTy fn_ty) {
  HirProgram *hir = ms_hir_attach(hl->cx->program);
  const HirFunc child_snap = hir->funcs.ptr[child_id];
  const HirFunc *child = &child_snap;
  const uint32_t ncaps = (uint32_t)child->captures.len;
  const bool escapes = ms_facts_use(hl->facts, child->node) == MS_USE_MOVE;
  bool borrows = false;
  bool deny_clone = false;
  LowerCapture scaps[16];
  LowerCapture *caps = ncaps <= 16 ? scaps : ms_alloc((ncaps + 1u) * sizeof *caps);
  MirValue svals[16];
  MirValue *cvals = ncaps <= 16 ? svals : ms_alloc((ncaps + 1u) * sizeof *cvals);
  HirLocal sres_clear[16];
  HirLocal *res_clear = ncaps <= 16 ? sres_clear : ms_alloc((ncaps + 1u) * sizeof *res_clear);
  uint32_t nres_clear = 0;
  MirCaptureCloser *closers =
      ncaps > 0 ? MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirCaptureCloser, ncaps) : NULL;
  uint32_t nclosers = 0;
  const uint32_t imark = hl->inflight_len;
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
    MirValue cv = hl_read_local(hl, ol);
    bool drop_on_unwind = false;
    if (oty == MIR_PTR && ity != MIR_PTR) {
      cv = mir_b_load(hl->b, cv, ity);
      if (escapes && mir_needs_clone(hl->cx->module, ity)) {
        cv = hl_emit_clone(hl, cv, ity);
        drop_on_unwind = true;
      }
    } else {
      const MirTy cvty = mir_b_ty(hl->b, cv);
      const MirTyData *cvd = cvty != MIR_NONE ? mir_ty_data(hl->cx->module, cvty) : NULL;
      if (cvd != NULL && cvd->kind == MK_REF && ity == cvd->elem) {
        cv = mir_b_load(hl->b, cv, cvd->elem);
        if (escapes && mir_needs_clone(hl->cx->module, cvd->elem)) {
          cv = hl_emit_clone(hl, cv, cvd->elem);
          drop_on_unwind = true;
        }
      } else {
        const MirValue raw_cv = cv;
        cv = hl_coerce_ref(hl, cv, ity, escapes);
        if (escapes && cv != raw_cv) drop_on_unwind = true;
      }
    }
    const MsTy raw_cap = hl->hfn->locals.ptr[ol].ty;
    const MsTy cap_ct = raw_cap != MS_TY_NONE ? ms_ty_subst(&hl->cx->program->types, raw_cap, hl->subst->vars, hl->subst->args, hl->subst->count) : MS_TY_NONE;
    const bool is_res = cap_ct != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, cap_ct);
    const bool owns_cap = mir_needs_clone(hl->cx->module, ity) || is_res;
    if (owns_cap && !escapes) {
      borrows = true;
    } else if (cap.moves) {
      if (owns_cap && escapes && cap_ct != MS_TY_NONE &&
          !ms_check_property(hl->cx->program, cap_ct, MS_PROPERTY_CLONABLE)) {
        deny_clone = true;
      }
      if (is_res) {
        res_clear[nres_clear++] = ol;
        const uint32_t cl = lower_resource_closer(hl->cx, cap_ct, ity);
        if (cl != MIR_NONE) closers[nclosers++] = (MirCaptureCloser){k, cl};
      } else if (hl->res_live != NULL && hl->res_live[ol] != MIR_NONE) {
        res_clear[nres_clear++] = ol;
      } else if (escapes && mir_needs_drop(hl->cx->module, ity)) {
        drop_on_unwind = true;
      }
    } else if (escapes && oty == ity && mir_needs_clone(hl->cx->module, ity)) {
      cv = hl_emit_clone(hl, cv, ity);
      drop_on_unwind = true;
    } else if (escapes && (mir_needs_drop(hl->cx->module, ity) || is_res)) {
      drop_on_unwind = true;
    }
    if (drop_on_unwind) hl_inflight_push(hl, cv, cap_ct, false);
    cvals[k] = cv;
  }
  hl->inflight_len = imark;
  for (uint32_t r = 0; r < nres_clear; r++) {
    const HirLocal ol = res_clear[r];
    if (hl->res_live != NULL && hl->res_live[ol] != MIR_NONE) {
      mir_b_store(hl->b, hl->res_live[ol], mir_b_bconst(hl->b, false));
    }
    if (hl->res_field_mask != NULL && hl->res_field_mask[ol] != MIR_NONE) {
      mir_b_store(hl->b, hl->res_field_mask[ol], mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT64));
    }
  }
  if (res_clear != sres_clear) ms_free(res_clear);
  const uint32_t slot = lower_closure_func(hl->cx, fn_ty, caps, ncaps);
  MirFunc stub = hl->cx->module->funcs.ptr[slot];
  stub.scoped = borrows;
  stub.deny_clone = deny_clone;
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
  if (d == NULL || d->kind != MK_ALTERNATIVE || d->is_opt) return false;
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

MirValue hl_convert_result_alt(HirLowerCtx *hl, MirValue rv, MirTy ret_ty, bool ret_owned) {
  MirBuilder *b = hl->b;
  const MirTy rty = mir_b_ty(b, rv);
  if (rty == ret_ty && ret_owned) return rv;
  const MirTyData *sd = mir_ty_data(hl->cx->module, rty);
  const MirTyData *dd = mir_ty_data(hl->cx->module, ret_ty);
  if (sd == NULL || dd == NULL || sd->kind != MK_ALTERNATIVE || sd->is_opt || dd->kind != MK_ALTERNATIVE || dd->is_opt) return MIR_NONE;
  const MirAltDef *sa = &hl->cx->module->alts.ptr[sd->id];
  const MirAltDef *da = &hl->cx->module->alts.ptr[dd->id];
  if (sa->ncases < 2 || da->ncases < 2 || sa->cases[1].nfields != 1 || da->cases[1].nfields != 1 ||
      sa->cases[1].fields[0].ty != da->cases[1].fields[0].ty) {
    return MIR_NONE;
  }
  const MirTy ety = sa->cases[1].fields[0].ty;
  const bool rv_drops = ret_owned && mir_needs_drop(hl->cx->module, rty);
  const bool sa_view_err = sa->ncases == 3 && mir_owns(sa->borrowed, 2);
  const bool same_ok = sa->cases[0].nfields == da->cases[0].nfields &&
                       (sa->cases[0].nfields == 0 || sa->cases[0].fields[0].ty == da->cases[0].fields[0].ty);
  if (!same_ok) {
    MirValue err = (ret_owned && !sa_view_err) ? mir_b_alt_take(b, rv, sd->id, 1, 0, ety)
                                               : mir_b_alt_get(b, rv, sd->id, 1, 0, ety);
    if ((!ret_owned || sa_view_err) && mir_needs_clone(hl->cx->module, ety)) {
      err = hl_emit_clone_dropping(hl, err, ety, &rv, NULL, rv_drops ? 1u : 0u);
    }
    if (rv_drops) {
      if (sa_view_err) mir_b_drop(b, rv);
      else mir_b_alt_release(b, rv, sd->id, 1, 1u);
    }
    return mir_b_emit(b, MOP_AltNew, &err, 1, mir_imm_case(dd->id, 1), ret_ty);
  }
  const LowerPick pk = lower_pick_begin(b, mir_b_icmp(b, MCC_EQ, mir_b_alt_tag(b, rv), mir_b_iconst(b, 0)), ret_ty, MM_MOVE);
  MirValue ok_res = MIR_NONE;
  if (sa->cases[0].nfields == 1) {
    const MirTy oty = sa->cases[0].fields[0].ty;
    const bool sa_ok_bor = mir_owns(sa->borrowed, 0);
    MirValue v = (ret_owned && !sa_ok_bor) ? mir_b_alt_take(b, rv, sd->id, 0, 0, oty)
                                           : mir_b_alt_get(b, rv, sd->id, 0, 0, oty);
    if ((!ret_owned || sa_ok_bor) && !mir_owns(da->borrowed, 0) && mir_needs_clone(hl->cx->module, oty)) {
      v = hl_emit_clone_dropping(hl, v, oty, &rv, NULL, rv_drops ? 1u : 0u);
    }
    if (rv_drops) mir_b_alt_release(b, rv, sd->id, 0, 1u);
    ok_res = mir_b_emit(b, MOP_AltNew, &v, 1, mir_imm_case(dd->id, 0), ret_ty);
  } else {
    if (rv_drops) mir_b_alt_release(b, rv, sd->id, 0, 0u);
    ok_res = mir_b_emit(b, MOP_AltNew, NULL, 0, mir_imm_case(dd->id, 0), ret_ty);
  }
  lower_pick_else(b, &pk, ok_res);
  const uint32_t err_case = !ret_owned && da->ncases == 3 && mir_owns(da->borrowed, 2) ? 2u : 1u;
  MirValue err = (ret_owned && !sa_view_err) ? mir_b_alt_take(b, rv, sd->id, 1, 0, ety)
                                             : mir_b_alt_get(b, rv, sd->id, 1, 0, ety);
  if ((!ret_owned || sa_view_err) && !mir_owns(da->borrowed, err_case) && mir_needs_clone(hl->cx->module, ety)) {
    err = hl_emit_clone_dropping(hl, err, ety, &rv, NULL, rv_drops ? 1u : 0u);
  }
  if (rv_drops) {
    if (sa_view_err) mir_b_drop(b, rv);
    else mir_b_alt_release(b, rv, sd->id, 1, 1u);
  }
  return lower_pick_end(b, &pk, mir_b_emit(b, MOP_AltNew, &err, 1, mir_imm_case(dd->id, err_case), ret_ty));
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
  const MirValue iv = hl_read_local(hl, idx_loc);
  return hl->local_tys[idx_loc] != MIR_INT ? mir_b_emit1(hl->b, MOP_Conv, iv, mir_imm_none(), MIR_INT) : iv;
}

MirValue hl_buf_slot(HirLowerCtx *hl, MirValue seq, MirTy seq_ty, MirValue idx, MirTy *elem_out) {
  const MirTyData *d = mir_ty_data(hl->cx->module, seq_ty);
  MirTy elem = MIR_UINT8;
  const bool is_bytes = d->kind == MK_TYPE && hl->cx->module->type_defs.ptr[d->id].bytes;
  if (!is_bytes) (void)mir_ty_is_list(hl->cx->module, seq_ty, &elem);
  MirValue base_opt = MIR_NONE, len = MIR_NONE;
  lower_buf_parts(hl->cx->module, hl->b, seq, seq_ty, &base_opt, &len, NULL);
  const MirValue base = mir_b_ty(hl->b, base_opt) == MIR_PTR ? base_opt : mir_b_opt_get(hl->b, base_opt, MIR_PTR);
  if (elem_out != NULL) *elem_out = elem;
  return hl_checked_elem_ptr(hl, base, idx, len, (int64_t)lower_type_mem(hl->cx->module, elem).size);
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

void hl_panic_with_repr(HirLowerCtx *hl, const char *prefix, MirValue val, MirTy ty) {
  static const MirParam rp[2] = {{MIR_PTR, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
  static const MirParam cp[2] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
  static const MirParam pp[1] = {{MIR_STR, (uint8_t)MM_BORROW}};
  const MirValue ra[2] = {lower_shape(hl->cx, hl->b, ty), mir_b_slot_with(hl->b, ty, val, false)};
  const MirValue vtxt = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msstd_test_repr", rp, 2, MIR_STR, true), ra, 2);
  const MirValue ca[2] = {mir_b_str_cstr(hl->b, prefix), vtxt};
  const MirValue msg = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_concat", cp, 2, MIR_STR, true), ca, 2);
  mir_b_drop(hl->b, vtxt);
  (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_panic", pp, 1, MIR_VOID, false), &msg, 1);
  mir_b_drop(hl->b, msg);
  hl_emit_unwind_exit(hl);
}

MirValue hl_map_slot(HirLowerCtx *hl, MirValue map, MirTy map_ty, HirLocal key_loc, MirTy *val_out) {
  MirTy kty = MIR_NONE, vty = MIR_NONE;
  (void)mir_ty_is_map(hl->cx->module, map_ty, &kty, &vty);
  const uint32_t probe = hl_map_entry_ptr_fn(hl->cx, map_ty);
  MirValue key = hl_deref_val(hl, hl_read_local(hl, key_loc), NULL);
  const MirTyData *mkd = mir_ty_data(hl->cx->module, kty);
  if (mkd != NULL && mkd->is_opt && mir_b_ty(hl->b, key) == mkd->elem) {
    key = mir_b_opt_some(hl->b, key, kty);
  }
  const MirValue opt_slot = mir_b_call2(hl->b, probe, map, key);
  hl_emit_unwind_check(hl);
  const MirBlock found = mir_b_new_block(hl->b), missing = mir_b_new_block(hl->b);
  mir_b_cond_seal(hl->b, mir_b_opt_is_some(hl->b, opt_slot), found, missing);
  mir_b_switch_to(hl->b, missing);
  hl_panic_with_repr(hl, "map key not found: ", key, kty);
  mir_b_switch_to(hl->b, found);
  const MirTypeDef *mdef = &hl->cx->module->type_defs.ptr[mir_ty_data(hl->cx->module, map_ty)->id];
  const uint32_t slot_id = mir_ty_data(hl->cx->module, mdef->map_slot1 - 1)->id;
  if (val_out != NULL) *val_out = vty;
  return mir_b_ptr_field(hl->b, mir_b_opt_get(hl->b, opt_slot, MIR_PTR), slot_id, 2);
}

static void mark_place_slot(const HirFunc *hfn, HirPlaceId p, uint8_t *needs_slot) {
  if (p < hfn->places.len) needs_slot[hfn->places.ptr[p].root] = 1;
}

static void mark_op_slot(const HirFunc *hfn, const MsFacts *facts, HirOperand op, uint8_t *needs_slot, bool check_ref) {
  if (op.place >= hfn->places.len) return;
  if ((op.mode == HIR_MOVE && hfn->places.ptr[op.place].proj_len > 0) ||
      (check_ref && op.ast != 0 && ms_facts_conversion_of(facts, op.ast, MS_CONV_REF) != NULL)) {
    needs_slot[hfn->places.ptr[op.place].root] = 1;
  }
}

/* Marks locals that must live in a stack slot rather than a pure SSA MirVar
 * (e.g. projected writes/moves, var-arg aliases, address-of, resources, or move params across calls). */
bool hl_compute_needs_slot(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                           const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, bool is_closure,
                           uint8_t *needs_slot) {
  const size_t nblocks = hfn->blocks.len, nlocals = hfn->locals.len;
  bool fn_has_call = false;
  for (size_t bi = 0; bi < nblocks; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.nunwind_drops > 0) fn_has_call = true;
      if (s.kind == HS_ASSIGN) {
        if (s.dst < hfn->places.len &&
            (hfn->places.ptr[s.dst].proj_len > 0 || (s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag))) {
          needs_slot[hfn->places.ptr[s.dst].root] = 1;
        }
        if (s.rvalue.a.place < hfn->places.len &&
            (s.rvalue.kind == HRV_ADDR_OF || (s.rvalue.kind == HRV_ITER_INIT && s.rvalue.op == 0) ||
             (s.rvalue.kind == HRV_REF &&
              (hfn->locals.ptr[hfn->places.ptr[s.rvalue.a.place].root].flags & HIR_LF_VAR) != 0))) {
          needs_slot[hfn->places.ptr[s.rvalue.a.place].root] = 1;
        }
        const HirProgram *hir = s.rvalue.kind == HRV_MAKE_CLOSURE ? cx->program->hir : NULL;
        if (hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
          const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
          for (size_t k = 0; k < child->captures.len; k++) {
            const HirLocal ol = child->captures.ptr[k].outer_local;
            if (ol < nlocals && (hfn->locals.ptr[ol].flags & HIR_LF_VAR) != 0) needs_slot[ol] = 1;
          }
        }
        mark_op_slot(hfn, facts, s.rvalue.a, needs_slot, true);
        mark_op_slot(hfn, facts, s.rvalue.b, needs_slot, false);
        for (uint32_t ai = 0; ai < s.rvalue.nargs; ai++) mark_op_slot(hfn, facts, s.rvalue.args[ai], needs_slot, true);
      } else if (s.kind == HS_DROP && s.local != HIR_NO_LOCAL) {
        mark_place_slot(hfn, s.dst, needs_slot);
      } else if (s.kind == HS_STORAGE_DEAD && s.flag_val && s.local < nlocals) {
        needs_slot[s.local] = 1;
      }
    }
    const HirTerm t = bb->term;
    if (t.nunwind_drops > 0) fn_has_call = true;
    mark_op_slot(hfn, facts, t.value, needs_slot, false);
    for (uint32_t j = 0; j < t.nargs; j++) mark_op_slot(hfn, facts, t.args[j], needs_slot, t.kind == HT_CALL);
    if (inst != NULL && inst->target.place && t.kind == HT_RETURN) {
      mark_place_slot(hfn, t.value.place, needs_slot);
      mark_place_slot(hfn, hl_place_ret_src(facts, hfn, bb, t.value.place, NULL), needs_slot);
    }
    if (t.kind != HT_CALL) continue;
    fn_has_call = true;
    const MsCall *call = ms_facts_call(facts, t.ast);
    if (call == NULL) {
      if (t.nargs == 3) mark_place_slot(hfn, t.args[0].place, needs_slot);
      continue;
    }
    const MirTy dst_mty = t.dst < hfn->places.len ? hl_place_mty(cx, subst, hfn, t.dst, recv_mty) : MIR_VOID;
    const MirTyData *dd = dst_mty != MIR_NONE && dst_mty != MIR_VOID ? mir_ty_data(cx->module, dst_mty) : NULL;
    const bool ret_ref = dd != NULL && (mir_ty_holds_borrow_or_ref(cx->module, dst_mty) || (dd->kind == MK_TYPE && cx->module->type_defs.ptr[dd->id].bytes && hir_declared_view_result(cx->program, &call->callee)));
    for (uint32_t i = 0; i < call->arg_count && i < t.nargs; i++)
      if ((call->args[i].flags & MS_PARAM_VAR) != 0 || (ret_ref && (call->args[i].flags & MS_PARAM_HOLD) != 0)) mark_place_slot(hfn, hl_call_arg_op(&t, call, i).place, needs_slot);
    if (t.value.place != HIR_NO_PLACE) {
      const MirTy cty = hl_place_mty(cx, subst, hfn, t.value.place, recv_mty);
      const MirTyData *cd = cty != MIR_NONE ? mir_ty_data(cx->module, cty) : NULL;
      for (uint32_t i = 0; cd != NULL && cd->kind == MK_FN && i < cd->nargs && i < t.nargs; i++) {
        if (mir_param_is_var(cd->owned, i)) mark_place_slot(hfn, t.args[i].place, needs_slot);
      }
    }
    if (call->callee.kind == MS_REF_FUNCTION && t.nargs >= 1) {
      const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
      if (hl_is_c_fn(cx, sym) &&
          ms_span_is_text(ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name), "pointer_to")) {
        mark_place_slot(hfn, t.args[0].place, needs_slot);
      }
    }
    if (call->callee.kind == MS_REF_METHOD && t.nargs >= 1) {
      const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
      if (entry != NULL && entry->source != NULL && entry->source->mutating) mark_place_slot(hfn, t.args[0].place, needs_slot);
    }
    if (ret_ref) {
      if ((call->callee.kind == MS_REF_TYPE || call->callee.kind == MS_REF_CASE) && dst_mty != MIR_PTR)
        for (uint32_t j = 0; j < t.nargs; j++) mark_place_slot(hfn, t.args[j].place, needs_slot);
      else if ((call->callee.kind == MS_REF_METHOD || call->callee.kind == MS_REF_OPERATION) && t.nargs >= 1 &&
               hir_declared_view_result(cx->program, &call->callee))
        mark_place_slot(hfn, t.args[0].place, needs_slot);
    }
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
  if (is_closure) {
    for (size_t k = 0; k < hfn->captures.len; k++) {
      const HirLocal il = hfn->captures.ptr[k].inner_local;
      if (il < nlocals && (hfn->locals.ptr[il].flags & HIR_LF_VAR) != 0) needs_slot[il] = 1;
    }
  }
  hl_mark_multi_move_slots(cx, facts, subst, hfn, recv_mty, needs_slot, &fn_has_call);
  return fn_has_call;
}

static MirTy hl_lane_ty(const HirLowerCtx *hl, MirTy vec) { return mir_ty_data(hl->cx->module, vec)->elem; }
static MirTyKind hl_lane_kind(const HirLowerCtx *hl, MirTy vec) { return (MirTyKind)mir_ty_data(hl->cx->module, hl_lane_ty(hl, vec))->kind; }
static MirTy hl_mask_type(HirLowerCtx *hl, MirTy vec) { return mir_ty_vec(hl->cx->module, MIR_BOOL, mir_ty_data(hl->cx->module, vec)->id); }
static MirValue hl_splat_const(HirLowerCtx *hl, MirTy vec, int64_t bits) {
  const MirTy elem = hl_lane_ty(hl, vec);
  const MirValue lane = elem == MIR_BOOL ? mir_b_bconst(hl->b, bits != 0) : mir_b_emit0(hl->b, MOP_Const, mir_imm_int(bits), elem);
  return mir_b_emit1(hl->b, MOP_Vec, lane, mir_imm_kind(MV_SPLAT), vec);
}
static MirValue hl_vec_cmp(HirLowerCtx *hl, MirCc cc, MirValue a, MirValue b) {
  return mir_b_emit2(hl->b, MOP_Cmp, a, b, mir_imm_cc(cc), hl_mask_type(hl, mir_b_ty(hl->b, a)));
}
static MirValue hl_vec_shuf(HirLowerCtx *hl, MirVec k, int64_t amt, MirValue a, MirValue b) {
  MirImm imm = mir_imm_kind((uint32_t)k);
  imm.i = amt;
  return mir_b_emit2(hl->b, MOP_Vec, a, b, imm, mir_b_ty(hl->b, a));
}
static MirValue hl_vec_truth(HirLowerCtx *hl, MirValue v, MirVec k) {
  const MirTy ty = mir_b_ty(hl->b, v);
  const MirValue mask = hl_lane_kind(hl, ty) == MK_BOOL ? v : hl_vec_cmp(hl, MCC_NE, v, hl_splat_const(hl, ty, 0));
  return mir_b_emit1(hl->b, MOP_Vec, mask, mir_imm_kind((uint32_t)k), k == MV_MASK ? MIR_INT : MIR_BOOL);
}

bool hl_emit_simd_method(HirLowerCtx *hl, MsSpan op, const MirValue *args, uint32_t argc, MirValue *out) {
  static const struct { const char *name; int kind, cc; } OPS[] = {
      {"add", MB_ADD, -1}, {"subtract", MB_SUB, -1}, {"multiply", MB_MUL, -1}, {"divide", MB_FDIV, -1},
      {"bit_and", MB_AND, -1}, {"bit_or", MB_OR, -1}, {"bit_xor", MB_XOR, -1},
      {"equal_lanes", -1, MCC_EQ}, {"not_equal_lanes", -1, MCC_NE}, {"less_lanes", -1, MCC_LT},
      {"less_equal_lanes", -1, MCC_LE}, {"greater_lanes", -1, MCC_GT}, {"greater_equal_lanes", -1, MCC_GE},
  };
  const MirTy vec = mir_b_ty(hl->b, args[0]), elem = hl_lane_ty(hl, vec);
  const MirTyKind lane = (MirTyKind)mir_ty_data(hl->cx->module, elem)->kind;
  const bool is_flt = hl_ty_is_float(elem), is_uns = hl_ty_is_unsigned(hl->cx->module, elem);
  for (size_t i = 0; argc == 2 && i < MS_COUNT_OF(OPS); i++) {
    if (!ms_span_is_text(op, OPS[i].name)) continue;
    if (OPS[i].kind >= 0) return *out = mir_b_binary(hl->b, (MirBin)OPS[i].kind, args[0], args[1]), true;
    return *out = hl_vec_cmp(hl, is_uns ? mir_cc_unsigned((MirCc)OPS[i].cc) : (MirCc)OPS[i].cc, args[0], args[1]), true;
  }
  if (argc == 2 && (ms_span_is_text(op, "min") || ms_span_is_text(op, "max"))) {
    const bool lo = ms_span_is_text(op, "min");
    const MirBin k = is_flt ? (lo ? MB_FMIN : MB_FMAX) : is_uns ? (lo ? MB_UMIN : MB_UMAX) : (lo ? MB_SMIN : MB_SMAX);
    return *out = mir_b_binary(hl->b, k, args[0], args[1]), true;
  }
  if (argc == 1 && ms_span_is_text(op, "bit_not")) {
    const int64_t ones = lane == MK_BOOL ? 1 : lane == MK_UINT8 ? 0xff : lane == MK_UINT16 ? 0xffff : lane == MK_UINT32 ? INT64_C(0xffffffff) : INT64_C(-1);
    return *out = mir_b_binary(hl->b, MB_XOR, args[0], hl_splat_const(hl, vec, ones)), true;
  }
  if (argc == 1 && ms_span_is_text(op, "negate")) {
    MirValue zero;
    if (is_flt) {
      const double mz = -0.0;
      MirImm imm = {.tag = MI_FLOAT};
      __builtin_memcpy(&imm.i, &mz, sizeof mz);
      zero = mir_b_emit1(hl->b, MOP_Vec, mir_b_emit0(hl->b, MOP_Const, imm, elem), mir_imm_kind(MV_SPLAT), vec);
    } else {
      zero = hl_splat_const(hl, vec, 0);
    }
    return *out = mir_b_binary(hl->b, MB_SUB, zero, args[0]), true;
  }
  if (argc == 3 && ms_span_is_text(op, "select")) {
    return *out = mir_b_select(hl->b, args[1], args[0], args[2]), true;
  }
  if (argc == 2 && ms_span_is_text(op, "lane")) {
    const MirValue at = mir_b_emit2(hl->b, MOP_BoundsChk, args[1], mir_b_iconst(hl->b, (int64_t)mir_ty_data(hl->cx->module, vec)->id), mir_imm_none(), MIR_INT);
    hl_emit_fault_site(hl, at);
    return *out = mir_b_emit2(hl->b, MOP_Vec, args[0], at, mir_imm_kind(MV_LANE), mir_ty_data(hl->cx->module, vec)->elem), true;
  }
  if (argc == 2 && (ms_span_is_text(op, "shift_left") || ms_span_is_text(op, "shift_right"))) {
    const bool left = ms_span_is_text(op, "shift_left");
    const int64_t last = (lane == MK_INT8 || lane == MK_UINT8 ? 8 : lane == MK_INT16 || lane == MK_UINT16 ? 16 : lane == MK_INT32 || lane == MK_UINT32 ? 32 : 64) - 1;
    const MirBlock ok = lower_branch_fail(hl->b, mir_b_icmp(hl->b, MCC_LT, args[1], mir_b_iconst(hl->b, 0)), true, true);
    hl_panic_with_repr(hl, "shift count must not be negative, found ", args[1], MIR_INT);
    mir_b_switch_to(hl->b, ok);
    const MirValue past = mir_b_icmp(hl->b, MCC_GT, args[1], mir_b_iconst(hl->b, last));
    MirValue amt = mir_b_select(hl->b, past, mir_b_iconst(hl->b, last), args[1]);
    if (elem != MIR_INT) amt = mir_b_emit1(hl->b, MOP_Conv, amt, mir_imm_none(), elem);
    const MirBin vop = left ? MB_SHL : is_uns ? MB_LSHR : MB_ASHR;
    const MirValue shifted = mir_b_binary(hl->b, vop, args[0], mir_b_emit1(hl->b, MOP_Vec, amt, mir_imm_kind(MV_SPLAT), vec));
    if (vop == MB_ASHR) return *out = shifted, true;
    const MirValue mask = mir_b_emit1(hl->b, MOP_Vec, past, mir_imm_kind(MV_SPLAT), hl_mask_type(hl, vec));
    return *out = mir_b_select(hl->b, mask, hl_splat_const(hl, vec, 0), shifted), true;
  }
  if (argc == 2 && ms_span_is_text(op, "rotate_lanes")) {
    const int64_t lanes = (int64_t)mir_ty_data(hl->cx->module, vec)->id;
    const MirValue low = mir_b_binop(hl->b, MOP_And, args[1], mir_b_iconst(hl->b, lanes - 1));
    MirValue res = args[0];
    for (int64_t k = 1; k < lanes; k++) {
      const MirValue here = mir_b_emit1(hl->b, MOP_Vec, mir_b_icmp(hl->b, MCC_EQ, low, mir_b_iconst(hl->b, k)), mir_imm_kind(MV_SPLAT), hl_mask_type(hl, vec));
      res = mir_b_select(hl->b, here, hl_vec_shuf(hl, MV_ROT, k, args[0], args[0]), res);
    }
    return *out = res, true;
  }
  if (argc == 1 && ms_span_is_text(op, "reverse_lanes")) return *out = hl_vec_shuf(hl, MV_REVERSE, 0, args[0], args[0]), true;
  static const struct { const char *name; MirVec kind; } SHUFS[] = {
      {"interleave_low", MV_ZIP_LO}, {"interleave_high", MV_ZIP_HI}, {"even_lanes", MV_EVEN}, {"odd_lanes", MV_ODD}};
  for (size_t i = 0; argc == 2 && i < MS_COUNT_OF(SHUFS); i++) {
    if (ms_span_is_text(op, SHUFS[i].name)) return *out = hl_vec_shuf(hl, SHUFS[i].kind, 0, args[0], args[1]), true;
  }
  if (argc == 1 && ms_span_is_text(op, "bitmask")) return *out = hl_vec_truth(hl, args[0], MV_MASK), true;
  if (argc == 1 && (ms_span_is_text(op, "any") || ms_span_is_text(op, "all"))) {
    return *out = hl_vec_truth(hl, args[0], ms_span_is_text(op, "any") ? MV_ANY : MV_ALL), true;
  }
  return false;
}

static MirValue hl_simd_seq_addr(HirLowerCtx *hl, MirValue seq, MirValue index, MirTy vec) {
  MirValue base_opt = MIR_NONE, len = MIR_NONE;
  lower_buf_parts(hl->cx->module, hl->b, seq, mir_b_ty(hl->b, seq), &base_opt, &len, NULL);
  if (mir_b_ty(hl->b, index) == MIR_UINT64) index = mir_b_emit1(hl->b, MOP_Conv, index, mir_imm_none(), MIR_INT);
  const MirValue first = mir_b_emit2(hl->b, MOP_BoundsChk, index, len, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, first);
  const MirValue last = mir_b_emit2(hl->b, MOP_BoundsChk,
                                    mir_b_binop(hl->b, MOP_IAdd, first, mir_b_iconst(hl->b, (int64_t)mir_ty_data(hl->cx->module, vec)->id - 1)),
                                    len, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, last);
  const MirValue base = mir_b_opt_get(hl->b, base_opt, MIR_PTR);
  return hl_strided_ptr(hl->b, base, first, (int64_t)lower_type_mem(hl->cx->module, mir_ty_data(hl->cx->module, vec)->elem).size);
}

MirValue hl_emit_simd_load(HirLowerCtx *hl, MirValue seq, MirValue index, MirTy vec) {
  return mir_b_emit1(hl->b, MOP_Load, hl_simd_seq_addr(hl, seq, index, vec), (MirImm){.b = 1}, vec);
}

void hl_emit_simd_store(HirLowerCtx *hl, MirValue seq, MirValue index, MirValue vec) {
  const MirValue a[2] = {hl_simd_seq_addr(hl, seq, index, mir_b_ty(hl->b, vec)), vec};
  (void)mir_b_emit(hl->b, MOP_Store, a, 2, (MirImm){.b = 1}, MIR_NONE);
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

MirValue hl_emit_array_init(HirLowerCtx *hl, MirTy dst_ty, const HirOperand *ops, uint32_t nops, bool fill) {
  uint32_t len = 0;
  MirTy elem = MIR_NONE;
  const uint32_t imark = hl->inflight_len;
  if (!hl_array_info(hl->cx, dst_ty, &len, &elem)) {
    (void)mir_ty_is_list(hl->cx->module, dst_ty, &elem);
    MirValue sitems[16], *items = nops <= 16 ? sitems : ms_alloc(nops * sizeof *items);
    for (uint32_t i = 0; i < nops; i++) {
      items[i] = hl_eval_op(hl, ops[i], elem, true);
      const MsTy ems = ops[i].place < hl->hfn->places.len ? lower_apply_subst(hl->cx, hl->subst, hl->hfn->places.ptr[ops[i].place].ty) : MS_TY_NONE;
      hl_inflight_push(hl, items[i], ems, false);
    }
    hl->inflight_len = imark;
    const MirValue list = lower_build_list(hl->cx, hl->b, dst_ty, elem, items, nops);
    if (items != sitems) ms_free(items);
    return list;
  }
  const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
  const bool drops = mir_needs_drop(hl->cx->module, elem), clones = mir_needs_clone(hl->cx->module, elem);
  const MsTy fill_ms = fill && nops > 0 && ops[0].place < hl->hfn->places.len ? lower_apply_subst(hl->cx, hl->subst, hl->hfn->places.ptr[ops[0].place].ty) : MS_TY_NONE;
  const MirValue orig = fill ? hl_eval_op(hl, ops[0], elem, true) : MIR_NONE;
  if (fill) hl_inflight_push(hl, orig, fill_ms, false);
  MirValue svals[16], *vals = len <= 16 ? svals : ms_alloc((len + 1u) * sizeof *vals);
  for (uint32_t i = 0; i < len; i++) {
    if (fill) {
      if (clones && i + 1 < len) { vals[i] = hl_emit_clone(hl, orig, elem); hl_inflight_push(hl, vals[i], fill_ms, false); }
      else vals[i] = orig;
    } else {
      vals[i] = hl_eval_op(hl, ops[i], elem, true);
      hl_inflight_push(hl, vals[i], ops[i].place < hl->hfn->places.len ? lower_apply_subst(hl->cx, hl->subst, hl->hfn->places.ptr[ops[i].place].ty) : MS_TY_NONE, false);
    }
  }
  hl->inflight_len = imark;
  if (d->kind != MK_ARRAY) {
    const MirValue res = mir_b_emit(hl->b, MOP_TypeNew, vals, len, mir_imm_type(d->id), dst_ty);
    if (vals != svals) ms_free(vals);
    return res;
  }
  const int64_t stride = (int64_t)lower_type_mem(hl->cx->module, elem).size;
  const int64_t bytes = stride * (int64_t)len;
  const MirTy int_p = MIR_INT;
  const uint32_t alloc = mir_extern_get(hl->cx->module, ms_span_of_text("msrt_alloc"), &int_p, 1, MIR_PTR, true, MR_NONE);
  const MirValue sz = mir_b_iconst(hl->b, bytes > 0 ? bytes : 1);
  const MirValue slot = mir_b_emit(hl->b, MOP_Call, &sz, 1, mir_imm_ext(alloc), dst_ty);
  for (uint32_t i = 0; i < len; i++) {
    mir_b_store_or_put(hl->b, mir_b_emit2(hl->b, MOP_PtrAdd, slot, mir_b_iconst(hl->b, (int64_t)i * stride), mir_imm_none(), MIR_PTR), vals[i], drops);
  }
  if (vals != svals) ms_free(vals);
  return slot;
}

MirValue hl_emit_probe(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty) {
  MirTy cty = MIR_NONE;
  MirValue cont = hl_deref_val(hl, hl_eval_op(hl, rv->a, MIR_NONE, false), &cty);
  const MirTyData *cd = mir_ty_data(hl->cx->module, cty);
  if (cd != NULL && cd->is_opt) {
    cont = mir_b_opt_get(hl->b, cont, cd->elem);
    cty = cd->elem;
  }
  MirValue ptr = mir_b_ptr_null(hl->b);
  MirTy kty = MIR_NONE, vty = MIR_NONE;
  if (mir_ty_is_map(hl->cx->module, cty, &kty, &vty)) {
    const uint32_t probe = hl_map_entry_ptr_fn(hl->cx, cty);
    const MirValue key = hl_deref_val(hl, hl_eval_op(hl, rv->b, MIR_NONE, false), NULL);
    const MirValue opt_slot = mir_b_call2(hl->b, probe, cont, key);
    hl_emit_unwind_check(hl);
    const MirTypeDef *mdef = &hl->cx->module->type_defs.ptr[mir_ty_data(hl->cx->module, cty)->id];
    const uint32_t slot_id = mir_ty_data(hl->cx->module, mdef->map_slot1 - 1)->id;
    const MirValue raw_slot = mir_b_select(hl->b, mir_b_opt_is_some(hl->b, opt_slot),
                                           mir_b_opt_get(hl->b, opt_slot, MIR_PTR), ptr);
    ptr = mir_b_select(hl->b, mir_b_opt_is_some(hl->b, opt_slot), mir_b_ptr_field(hl->b, raw_slot, slot_id, 2), ptr);
  } else if (mir_ty_is_list(hl->cx->module, cty, &vty)) {
    const MirValue idx = hl_as_int(hl, hl_eval_op(hl, rv->b, MIR_NONE, false));
    MirValue base_opt = MIR_NONE, len = MIR_NONE;
    lower_buf_parts(hl->cx->module, hl->b, cont, cty, &base_opt, &len, NULL);
    const MirValue in_b = mir_b_binop(hl->b, MOP_And, mir_b_icmp(hl->b, MCC_GE, idx, mir_b_iconst(hl->b, 0)),
                                      mir_b_icmp(hl->b, MCC_LT, idx, len));
    const MirValue base = mir_b_select(hl->b, mir_b_opt_is_some(hl->b, base_opt),
                                       mir_b_opt_get(hl->b, base_opt, MIR_PTR), ptr);
    ptr = mir_b_select(hl->b, in_b, hl_strided_ptr(hl->b, base, idx, (int64_t)lower_type_mem(hl->cx->module, vty).size), ptr);
  }
  return dst_ty == MIR_PTR ? ptr : mir_b_emit1(hl->b, MOP_Conv, ptr, mir_imm_none(), dst_ty);
}

MirValue hl_var_arg_addr(HirLowerCtx *hl, HirPlaceId pid) {
  if (pid >= hl->hfn->places.len) return MIR_NONE;
  const HirPlace p = hl->hfn->places.ptr[pid];
  if (hl->slots[p.root] == MIR_NONE) {
    if (p.proj_len == 0 && hl->local_tys[p.root] == MIR_PTR) return mir_b_use_var(hl->b, hl->vars[p.root]);
    if (hl->local_tys[p.root] != MIR_PTR) {
      const MirTy rty = hl->local_tys[p.root];
      const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(hl->cx->module, rty) : NULL;
      if (rd != NULL && rd->kind == MK_REF) {
        if (p.proj_len == 0) return mir_b_use_var(hl->b, hl->vars[p.root]);
      } else {
        return MIR_NONE;
      }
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
    if (want_owned && mir_needs_clone(hl->cx->module, vd->elem)) v = hl_emit_clone(hl, v, vd->elem);
  } else if (vty == MIR_PTR && expected_ty != MIR_PTR && expected_ty != MIR_NONE) {
    const MirTyData *ed = mir_ty_data(hl->cx->module, expected_ty);
    if (ed != NULL && ed->kind == MK_REF) {
      v = mir_b_emit1(hl->b, MOP_Conv, v, mir_imm_none(), expected_ty);
    } else if (ed == NULL || !ed->is_opt) {
      v = mir_b_load(hl->b, v, expected_ty);
      if (want_owned && mir_needs_clone(hl->cx->module, expected_ty)) v = hl_emit_clone(hl, v, expected_ty);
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


