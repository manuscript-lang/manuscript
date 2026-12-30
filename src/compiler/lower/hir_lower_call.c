/* compiler/lower/hir_lower_call.c: HIR call, method, constructor, interface, closure, and extern lowering. */
#include "abi/status.h"
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

static bool hl_call_recv_moves(const HirLowerCtx *hl, const HirTerm *t) {
  return t->nargs > 0 && (t->args[0].mode == HIR_MOVE || ms_facts_use(hl->facts, t->args[0].ast) == MS_USE_MOVE ||
                          ms_facts_use(hl->facts, t->ast) == MS_USE_MOVE);
}

static void hl_push_ext_arg(MirValue *vals, uint8_t *modes, MirTy *tys, uint32_t *cnt, MirValue v, MirMode mode, MirTy ty) {
  vals[*cnt] = v;
  modes[*cnt] = (uint8_t)mode;
  tys[(*cnt)++] = ty;
}

static uint32_t hl_intern_status_ext(HirLowerCtx *hl, MsSpan nm, const MirTy *tys, const uint8_t *modes, uint32_t cnt) {
  MirParam *mp = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirParam, cnt);
  for (uint32_t i = 0; i < cnt; i++) mp[i] = (MirParam){tys[i], modes[i]};
  return mir_extern_intern(hl->cx->module, &(const MirExtern){.name = mir_name(hl->cx->module, nm),
                                                              .params = mp, .nparams = cnt,
                                                              .ret = MIR_UINT8, .role = (uint8_t)MR_NONE});
}

static void hl_emit_plain_extern(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty) {
  const MsSymbol *s = &hl->cx->program->symbols.ptr[sym];
  const MsSpan nm = ms_names_span(hl->cx->program->names, s->name);
  if (ms_span_is_text(nm, "msstd_embed_bytes")) {
    (void)hl_emit_embed_bytes(hl, t, dst_ty);
    return;
  }
  const uint32_t n = call->arg_count;
  const bool is_gen_rt = s->decl->u.fn.type_params.len == 1 && call->type_arg_count == 1 && ms_span_starts_with_text(nm, "msrt_");
  const bool is_gen_std = s->decl->u.fn.type_params.len == 1 && call->type_arg_count == 1 && ms_span_starts_with_text(nm, "msstd_");
  const MirTy targ = (is_gen_rt || is_gen_std) ? lower_type(hl->cx, hl->subst, call->type_args[0]) : MIR_NONE;
  const MirTy ret_ty = lower_type(hl->cx, hl->subst, ms_facts_type(hl->facts, t->ast));
  const bool bundled = s->module < hl->cx->program->modules.len && !ms_check_is_user_module(hl->cx->program, s->module);
  uint32_t alt = 0;
  const MirTyData *rd = mir_ty_data(hl->cx->module, ret_ty);
  const MsTyTable *types = &hl->cx->program->types;
  const MsTy decl_ret = ms_ty_result(types, s->ty);
  const bool decl_is_res = decl_ret != MS_TY_NONE && ms_ty_is(types, decl_ret, MS_BUILTIN_Result);
  const bool decl_res_opt = decl_is_res && ms_ty_arg_count(types, decl_ret) >= 1 &&
                            ms_ty_unwrap_nullable(types, ms_ty_args(types, decl_ret)[0]) != MS_TY_NONE;
  const bool decl_is_opt = decl_ret != MS_TY_NONE && ms_ty_unwrap_nullable(types, decl_ret) != MS_TY_NONE;
  const bool is_status_res = bundled && decl_is_res && lower_result_def(hl->cx->module, ret_ty, &alt);
  const bool is_status_opt = bundled && !is_status_res && decl_is_opt && rd != NULL && rd->is_opt && (rd->elem != MIR_PTR || is_gen_rt);
  const bool has_dparams = ms_ty_param_count(&hl->cx->program->types, s->ty) == n;
  const uint32_t cap = 6 * n + 8;
  MirValue svals[32], *vals = cap <= 32 ? svals : ms_alloc(cap * sizeof *vals);
  MirTy stys[32], *tys = cap <= 32 ? stys : ms_alloc(cap * sizeof *tys);
  uint8_t smodes[32], *modes = cap <= 32 ? smodes : ms_alloc(cap * sizeof *modes);
  uint32_t cnt = 0;
  if (is_gen_std) hl_push_ext_arg(vals, modes, tys, &cnt, lower_shape(hl->cx, hl->b, targ), MM_BORROW, MIR_PTR);
  bool described = is_gen_std;
  for (uint32_t i = 0; i < n; i++) {
    const HirOperand op = hl_call_arg_op(t, call, i);
    const bool by_tvar =
        (is_gen_rt || is_gen_std) && has_dparams &&
        ms_ty_variable(&hl->cx->program->types, ms_ty_params(&hl->cx->program->types, s->ty)[i].ty) != NULL;
    if ((call->args[i].flags & MS_PARAM_VAR) != 0) {
      hl_push_ext_arg(vals, modes, tys, &cnt, hl_var_arg_addr(hl, op.place), MM_BORROW, MIR_PTR);
      if (by_tvar && !described) { hl_push_ext_arg(vals, modes, tys, &cnt, mir_b_type_desc(hl->b, targ), MM_BORROW, MIR_PTR); described = true; }
    } else if (by_tvar) {
      MirValue pv = mir_b_ptr_null(hl->b);
      if (targ != MIR_VOID) {
        const bool moves = (call->args[i].flags & MS_PARAM_MOVE) != 0;
        const MirValue v = hl_eval_op(hl, op, targ, moves);
        pv = mir_b_slot_with(hl->b, mir_b_ty(hl->b, v), v, moves && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, v)));
      }
      hl_push_ext_arg(vals, modes, tys, &cnt, pv, MM_BORROW, MIR_PTR);
      if (!described) { hl_push_ext_arg(vals, modes, tys, &cnt, mir_b_type_desc(hl->b, targ), MM_BORROW, MIR_PTR); described = true; }
    } else {
      const bool moves = (call->args[i].flags & MS_PARAM_MOVE) != 0;
      MirValue v = hl_eval_op(hl, op, MIR_NONE, moves);
      MirTy vty = mir_b_ty(hl->b, v);
      const MirTyData *vd = mir_ty_data(hl->cx->module, vty);
      if (vd != NULL && vd->kind == MK_REF) {
        vty = vd->elem; v = mir_b_load(hl->b, v, vty);
        if (moves && mir_needs_clone(hl->cx->module, vty)) v = hl_emit_clone(hl, v, vty);
        vd = mir_ty_data(hl->cx->module, vty);
      }
      if (vd != NULL && vd->is_opt &&
          (vd->elem == MIR_STR || vd->elem == MIR_INT || vd->elem == MIR_UINT64 || hl_is_int_wrapper(hl->cx->module, vd->elem) ||
           hl_is_plain_enum_ty(hl->cx->module, vd->elem))) {
        hl_emit_opt_pair(hl, v, vals, modes, tys, &cnt);
        continue;
      }
      if (hl_is_all_opt_record(hl->cx->module, vty)) {
        const MirTypeDef *td = &hl->cx->module->type_defs.ptr[vd->id];
        for (uint32_t fi = 0; fi < td->nfields; fi++) {
          hl_emit_opt_pair(hl, mir_b_type_get(hl->b, v, vd->id, fi, td->fields[fi].ty), vals, modes, tys, &cnt);
        }
        continue;
      }
      if (hl_is_int_wrapper(hl->cx->module, vty)) { v = mir_b_type_get(hl->b, v, vd->id, 0, MIR_INT); vty = MIR_INT; }
      else if (hl_is_plain_enum_ty(hl->cx->module, vty)) { v = mir_b_alt_tag(hl->b, v); vty = MIR_INT; }
      hl_push_ext_arg(vals, modes, tys, &cnt, v, moves ? MM_MOVE : MM_BORROW, vty);
      if (is_gen_rt && !described && mir_ty_is_list(hl->cx->module, vty, NULL)) {
        hl_push_ext_arg(vals, modes, tys, &cnt, mir_b_type_desc(hl->b, targ), MM_BORROW, MIR_PTR);
        described = true;
      }
    }
  }
  MirValue res = MIR_NONE;
  if (!is_gen_rt && !is_gen_std && hl_try_inline_extern(hl, nm, vals, cnt, ret_ty, &res)) {
    /* inlined */
  } else if (is_status_res) {
    const MirCaseDef *okc = &hl->cx->module->alts.ptr[alt].cases[0];
    MirTy payload_ty = okc->nfields > 0 ? okc->fields[0].ty : MIR_VOID;
    const MirTy ok_ty = payload_ty;
    const bool ends = decl_res_opt && mir_ty_data(hl->cx->module, ok_ty)->is_opt;
    const bool whole_res = ends && (is_gen_rt || is_gen_std) && targ == ok_ty;
    if (ends && !whole_res) payload_ty = mir_ty_data(hl->cx->module, ok_ty)->elem;
    const bool has_out = payload_ty != MIR_VOID;
    const MirValue out_slot = has_out ? mir_b_slot(hl->b, payload_ty) : MIR_NONE;
    if (has_out || is_gen_std || is_gen_rt) {
      hl_push_ext_arg(vals, modes, tys, &cnt, has_out ? out_slot : mir_b_ptr_null(hl->b), MM_BORROW, MIR_PTR);
    }
    const MirValue err_slot = mir_b_slot(hl->b, MIR_STR);
    hl_push_ext_arg(vals, modes, tys, &cnt, err_slot, MM_BORROW, MIR_PTR);
    const MirValue st = mir_b_call_rt(hl->b, hl_intern_status_ext(hl, nm, tys, modes, cnt), vals, cnt);
    const MirValue zero = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT8);
    MirValue failed = mir_b_icmp(hl->b, MCC_NE, st, zero);
    if (ends) {
      failed = mir_b_emit2(hl->b, MOP_And, failed,
                           mir_b_icmp(hl->b, MCC_NE, st, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(MS_STATUS_NONE), MIR_UINT8)),
                           mir_imm_none(), MIR_BOOL);
    }
    const MsSymbol *esym = lower_find_std_fn(hl->cx, ms_span_of_text("msstd_status_error"), false);
    const LowerTarget etgt = lower_symbol_target(hl->cx, (MsSymbolId)(esym - hl->cx->program->symbols.ptr));
    const uint32_t error_fn = lower_instance(hl->cx, &etgt, NULL, 0, hl->subst);
    const LowerPick outer = lower_pick_begin(hl->b, failed, ret_ty, MM_MOVE);
    const MirValue eargs[2] = {st, err_slot};
    const MirValue err = mir_b_call(hl->b, error_fn, eargs, 2);
    hl_emit_unwind_check_dropping(hl, err);
    lower_pick_else(hl->b, &outer, mir_b_emit1(hl->b, MOP_AltNew, err, mir_imm_case(alt, 1), ret_ty));
    const bool takes = mir_needs_drop(hl->cx->module, payload_ty);
    MirValue succ = MIR_NONE;
    if (ends) {
      const LowerPick inner = lower_pick_begin(hl->b, mir_b_icmp(hl->b, MCC_EQ, st, zero), ret_ty, MM_MOVE);
      const MirValue pv = has_out ? mir_b_load_or_take(hl->b, out_slot, payload_ty, takes) : mir_b_unit(hl->b);
      hl_emit_unwind_check_dropping(hl, has_out ? pv : MIR_NONE);
      lower_pick_else(hl->b, &inner,
                      mir_b_emit1(hl->b, MOP_AltNew, whole_res ? pv : mir_b_opt_some(hl->b, pv, ok_ty),
                                  mir_imm_case(alt, 0), ret_ty));
      hl_emit_unwind_check(hl);
      succ = lower_pick_end(hl->b, &inner, mir_b_emit1(hl->b, MOP_AltNew, mir_b_opt_none(hl->b, ok_ty), mir_imm_case(alt, 0), ret_ty));
    } else {
      const MirValue pv = has_out ? mir_b_load_or_take(hl->b, out_slot, payload_ty, takes) : mir_b_unit(hl->b);
      hl_emit_unwind_check_dropping(hl, has_out ? pv : MIR_NONE);
      succ = mir_b_emit1(hl->b, MOP_AltNew, pv, mir_imm_case(alt, 0), ret_ty);
    }
    res = lower_pick_end(hl->b, &outer, succ);
  } else if (is_status_opt) {
    const bool whole = is_gen_rt && targ == ret_ty;
    const MirTy payload_ty = whole ? ret_ty : rd->elem;
    if (is_gen_rt && !described) hl_push_ext_arg(vals, modes, tys, &cnt, mir_b_type_desc(hl->b, targ), MM_BORROW, MIR_PTR);
    const MirValue out_slot = mir_b_slot(hl->b, payload_ty);
    hl_push_ext_arg(vals, modes, tys, &cnt, out_slot, MM_BORROW, MIR_PTR);
    const MirValue st = mir_b_call_rt(hl->b, hl_intern_status_ext(hl, nm, tys, modes, cnt), vals, cnt);
    const LowerPick pk = lower_pick_begin(hl->b, mir_b_icmp(hl->b, MCC_NE, st, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT8)),
                                          ret_ty, MM_MOVE);
    const MirValue pv = mir_b_load_or_take(hl->b, out_slot, payload_ty, mir_needs_drop(hl->cx->module, payload_ty));
    hl_emit_unwind_check_dropping(hl, pv);
    lower_pick_else(hl->b, &pk, whole ? pv : mir_b_opt_some(hl->b, pv, ret_ty));
    hl_emit_unwind_check(hl);
    res = lower_pick_end(hl->b, &pk, mir_b_opt_none(hl->b, ret_ty));
  } else {
    const bool views = hir_declared_view_result(hl->cx->program, &call->callee);
    const MirRole role = views ? MR_VIEW_RESULT : fn_native_role(nm);
    const bool c_abi = !ms_span_starts_with_text(nm, "msrt_") && !ms_span_starts_with_text(nm, "msstd_");
    const bool is_var = s->decl->u.fn.variadic;
    const uint32_t nfixed = is_var ? (uint32_t)ms_ty_param_count(&hl->cx->program->types, s->ty) : cnt;
    MirParam *mp = cnt == 0 ? NULL : MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirParam, cnt);
    for (uint32_t i = 0; i < cnt; i++) {
      MirTy pty = tys[i];
      if (is_var && i >= nfixed) {
        if (pty == MIR_BOOL || pty == MIR_INT8 || pty == MIR_INT16 || pty == MIR_UINT8 || pty == MIR_UINT16) pty = MIR_INT32;
        else if (pty == MIR_FLOAT32) pty = MIR_FLOAT;
        if (pty != tys[i]) vals[i] = mir_b_emit1(hl->b, MOP_Conv, vals[i], mir_imm_none(), pty);
      }
      mp[i] = (MirParam){pty, modes[i]};
    }
    MirTy errno_inner = MIR_NONE;
    bool errno_last = false;
    const bool is_errno = hl_c_errno_info(hl->cx, ret_ty, &errno_inner, &errno_last);
    const MirTy call_ret = is_errno ? errno_inner : ret_ty;
    const uint32_t ext = mir_extern_intern(
        hl->cx->module, &(const MirExtern){.name = mir_name(hl->cx->module, nm),
                                           .params = mp,
                                           .nparams = cnt,
                                           .ret = call_ret,
                                           .fresh = !views && mir_needs_drop(hl->cx->module, call_ret),
                                           .views = views,
                                           .variadic = is_var,
                                           .nfixed = nfixed,
                                           .role = (uint8_t)role,
                                           .c_abi = c_abi});
    res = mir_b_call_rt(hl->b, ext, vals, cnt);
    if (is_errno) {
      const MirTy ety = errno_last ? MIR_UINT32 : MIR_INT32;
      const uint32_t eext = mir_extern_get(
          hl->cx->module, ms_span_of_text(errno_last ? "msrt_c_last_error" : "msrt_c_errno"), NULL, 0, ety, false, MR_NONE);
      res = mir_b_emit2(hl->b, MOP_TypeNew, res, mir_b_call_rt(hl->b, eext, NULL, 0),
                        mir_imm_type(mir_ty_data(hl->cx->module, ret_ty)->id), ret_ty);
    }
    hl_emit_unwind_check(hl);
    const bool views_val = views && !mir_ty_is_list(hl->cx->module, ret_ty, NULL);
    const bool recv_temp = t->nargs > 0 && hl_local_is_temp(hl, hl_root_local(hl, t->args[0].place));
    const bool keep_view = views_val && (hl->b->func.ret_borrowed || (!recv_temp && (t->nargs == 0 || t->args[0].mode != HIR_MOVE)));
    if (views_val && !keep_view && mir_needs_clone(hl->cx->module, ret_ty)) res = hl_emit_clone(hl, res, ret_ty);
    const HirLocal droot = hl_root_local(hl, t->dst);
    if (keep_view && droot != HIR_NO_LOCAL && hl->borrowed_local != NULL) hl->borrowed_local[droot] = 1;
  }
  if (ret_ty != MIR_VOID) hl_store_call_result(hl, t, res, dst_ty, true);
  if (vals != svals) ms_free(vals);
  if (tys != stys) ms_free(tys);
  if (modes != smodes) ms_free(modes);
}

static bool hl_emit_call_with_args(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty,
                                   MirValue *args, bool *diverged);

bool hl_emit_call(HirLowerCtx *hl, const HirTerm *t, bool *diverged) {
  *diverged = false;
  const MsCall *call = ms_facts_call(hl->facts, t->ast);
  MirTy dst_ty = hl_place_mty(hl->cx, hl->subst, hl->hfn, t->dst, hl->receiver_mty);
  if (t->dst < hl->hfn->places.len && hl->hfn->places.ptr[t->dst].proj_len == 0) {
    const MirTy lty = hl->local_tys[hl->hfn->places.ptr[t->dst].root];
    if (lty == MIR_PTR || (hl->stub != NULL && lty == hl->stub->ret && dst_ty != lty)) dst_ty = lty;
  }
  if (call == NULL) {
    if (hl_emit_cfn_call(hl, t, dst_ty)) return true;
    if (t->expr->kind == MS_E_CALL && t->expr->u.call.callee != NULL &&
        t->expr->u.call.callee->kind == MS_E_MEMBER) {
      return hl_emit_array_call(hl, t, dst_ty);
    }
    const MirTy self_ty = hl->receiver_mty;
    const MirTyData *d = mir_ty_data(hl->cx->module, self_ty);
    const MirTypeDef td = hl->cx->module->type_defs.ptr[d->id];
    MirValue sf[16];
    MirValue *fv = td.nfields <= 16 ? sf : ms_alloc(td.nfields * sizeof *fv);
    for (uint32_t i = 0; i < t->nargs; i++) {
      const MsArg *a = &t->expr->u.call.args.ptr[i];
      uint32_t fi = i;
      if (a->has_name) {
        const MsSpan want = ms_names_span(hl->cx->program->names, a->name);
        for (uint32_t j = 0; j < td.nfields; j++) {
          if (ms_span_equal(ms_names_span(&hl->cx->module->names, td.fields[j].name), want)) { fi = j; break; }
        }
      }
      MirValue v = hl_eval_op(hl, t->args[i], td.fields[fi].ty, !td.fields[fi].borrowed);
      if (td.fields[fi].borrowed && mir_ty_data(hl->cx->module, td.fields[fi].ty)->kind == MK_IFACE) {
        v = hl_ensure_fresh_iface_box(hl, v, td.fields[fi].ty);
      }
      fv[fi] = v;
    }
    const MirValue built = mir_b_emit(hl->b, MOP_TypeNew, fv, td.nfields, mir_imm_type(d->id), self_ty);
    hl_store_place(hl, t->dst, built);
    if (fv != sf) ms_free(fv);
    return true;
  }
  if (call->callee.kind == MS_REF_NONE && !call->constructor && t->expr->kind == MS_E_CALL &&
      t->expr->u.call.callee != NULL && t->expr->u.call.callee->kind == MS_E_MEMBER &&
      call->callee_ty != MS_TY_NONE) {
    MirTy cty = lower_type(hl->cx, hl->subst, call->callee_ty);
    const MirTyData *cd = cty != MIR_NONE ? mir_ty_data(hl->cx->module, cty) : NULL;
    if (cd != NULL && cd->kind == MK_REF) cty = cd->elem;
    if (hl_array_info(hl->cx, cty, NULL, NULL)) return hl_emit_array_call(hl, t, dst_ty);
  }
  MirValue stack_args[16];
  MirValue *args = call->arg_count <= 16 ? stack_args : ms_alloc(call->arg_count * sizeof *args);
  const bool ok = hl_emit_call_with_args(hl, t, call, dst_ty, args, diverged);
  if (args != stack_args) ms_free(args);
  return ok;
}

static void hl_record_conv_drop(HirLowerCtx *hl, HirOperand op, MirValue raw, MirValue val, bool owned,
                                HlConvDrop *conv_drops, uint32_t *nconv_drops, uint32_t conv_cap) {
  if (owned || val == raw || *nconv_drops >= conv_cap) return;
  const MirTyData *vd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, val));
  if (vd == NULL) return;
  if ((vd->kind == MK_FN && ms_facts_conversion_of(hl->facts, op.ast, MS_CONV_FUNCTION_VALUE) != NULL) ||
      vd->kind == MK_IFACE) {
    const MirInstList *il = &hl->b->func.blocks.ptr[hl->b->cur].insts;
    if (vd->kind == MK_IFACE && il->len > 0 && il->ptr[il->len - 1].res == val && mir_iface_is_view(&il->ptr[il->len - 1])) {
      return;
    }
    conv_drops[(*nconv_drops)++] = (HlConvDrop){val, false};
  } else if (vd->kind == MK_ALTERNATIVE && vd->is_opt &&
             ms_facts_conversion_of(hl->facts, op.ast, MS_CONV_OPTIONAL_WRAP) != NULL) {
    const MirTy rty = mir_b_ty(hl->b, raw);
    const MirTyData *rd = mir_ty_data(hl->cx->module, rty);
    const MirTy rbase = rd != NULL && rd->kind == MK_REF ? rd->elem : rty;
    const MirTyData *ed = mir_ty_data(hl->cx->module, vd->elem);
    const MirInstList *il = &hl->b->func.blocks.ptr[hl->b->cur].insts;
    if (ed != NULL && ed->kind == MK_IFACE && il->len >= 2 && il->ptr[il->len - 1].res == val &&
        mir_alt_is_view(&il->ptr[il->len - 1]) && il->ptr[il->len - 2].res == il->ptr[il->len - 1].args[0] &&
        mir_iface_is_view(&il->ptr[il->len - 2])) {
      if (mir_ty_opt_boxed(hl->cx->module, vd->elem)) conv_drops[(*nconv_drops)++] = (HlConvDrop){val, true};
      return;
    }
    const bool boxed_inner = rbase != vd->elem && ed != NULL && (ed->kind == MK_IFACE || ed->kind == MK_FN);
    conv_drops[(*nconv_drops)++] = (HlConvDrop){val, !boxed_inner};
  }
}

static bool hl_is_clonable_clone_op(const MsCheckProgram *prog, const MsRef *ref) {
  if (ref->kind != MS_REF_OPERATION || ref->decl.module >= prog->modules.len) return false;
  if (ms_check_is_user_module(prog, ref->decl.module)) return false;
  const MsModule *f = prog->modules.ptr[ref->decl.module].tree;
  for (uint32_t i = 0; f != NULL && i < f->ndecls; i++) {
    const MsDecl *d = f->decls[i];
    if (d->kind != MS_D_INTERFACE) continue;
    const MsSpan iname = ms_names_span(prog->names, d->u.iface.name);
    if (!ms_span_is_text(iname, "Clonable") && !ms_span_is_text(iname, "CloneOperations")) continue;
    for (size_t m = 0; m < d->u.iface.methods.len; m++) {
      if (d->u.iface.methods.ptr[m]->id == ref->decl.node) return true;
    }
  }
  return false;
}

static bool hl_emit_call_with_args(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty,
                                   MirValue *args, bool *diverged) {
  const uint32_t total = call->arg_count;
  {
    bool meta_done = false;
    if (hl_try_emit_meta_call(hl, t, call, dst_ty, diverged, &meta_done)) return true;
    if (meta_done) return false;
  }
  if (call->callee.kind == MS_REF_CASE || call->constructor) {
    const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
    MirValue made = MIR_NONE;
    if (call->callee.kind != MS_REF_CASE && d->kind == MK_VEC) {
      made = mir_b_emit1(hl->b, MOP_Vec, hl_eval_op(hl, hl_call_arg_op(t, call, 0), MIR_NONE, false), mir_imm_kind(MV_SPLAT), dst_ty);
    } else if (call->callee.kind != MS_REF_CASE && hl_array_info(hl->cx, dst_ty, NULL, NULL) && total == 1) {
      made = hl_emit_array_init(hl, dst_ty, t->args, 1, true);
    } else if (call->callee.kind != MS_REF_CASE && hl->cx->module->type_defs.ptr[d->id].c_union) {
      made = hl_emit_c_union_ctor(hl, t, call, dst_ty);
    } else if (call->callee.kind != MS_REF_CASE &&
               (hl->cx->module->type_defs.ptr[d->id].bytes || mir_ty_is_list(hl->cx->module, dst_ty, NULL) ||
                mir_ty_is_map_or_set(hl->cx->module, dst_ty))) {
      made = hl_emit_collection_ctor(hl, t, call, dst_ty);
    } else {
      const bool is_case = call->callee.kind == MS_REF_CASE;
      const bool case_borrowed = is_case && mir_owns(hl->cx->module->alts.ptr[d->id].borrowed, call->callee.index);
      const MirField *fields = is_case ? hl->cx->module->alts.ptr[d->id].cases[call->callee.index].fields
                                       : hl->cx->module->type_defs.ptr[d->id].fields;
      uint64_t ctor_owned = 0;
      const uint32_t imark = hl->inflight_len;
      for (uint32_t i = 0; i < total; i++) {
        const bool fbor = fields[i].borrowed || case_borrowed;
        if (call->args[i].source == MS_ARG_DEFAULT || call->args[i].source == MS_ARG_OMITTED) {
          args[i] = hl_emit_default_arg(hl, t, call, i, fields[i].ty, args, NULL, 0, ctor_owned, NULL, NULL);
        } else {
          MirValue v = hl_eval_op(hl, hl_call_arg_op(t, call, i), fields[i].ty, !fbor);
          if (fields[i].borrowed && mir_ty_data(hl->cx->module, fields[i].ty)->kind == MK_IFACE) {
            v = hl_ensure_fresh_iface_box(hl, v, fields[i].ty);
          }
          args[i] = v;
        }
        const bool iface_box = fields[i].borrowed && mir_ty_data(hl->cx->module, fields[i].ty)->kind == MK_IFACE;
        if (!fbor || iface_box) hl_inflight_push_arg(hl, &ctor_owned, i, args[i], t, call, iface_box);
      }
      hl->inflight_len = imark;
      made = mir_b_emit(hl->b, is_case ? MOP_AltNew : MOP_TypeNew, args, total,
                        is_case ? mir_imm_case(d->id, call->callee.index) : mir_imm_type(d->id), dst_ty);
    }
    hl_store_call_result(hl, t, made, dst_ty, true);
    return true;
  }
  if (call->callee.kind == MS_REF_NATIVE) {
    const MsSymbolId sym = fn_symbol_at(hl->cx, call->callee.decl);
    if (sym != 0 && hl->cx->program->symbols.ptr[sym].native == MS_NATIVE_EXTERN) hl_emit_plain_extern(hl, t, call, sym, dst_ty);
    else hl_emit_native_call(hl, t, call, dst_ty);
    return true;
  }
  if (call->callee.kind == MS_REF_OPERATION) {
    MirTy rty = hl_post_conv_mty(hl->cx, hl->facts, hl->subst, hl->hfn, t->args[0], hl->receiver_mty);
    const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(hl->cx->module, rty) : NULL;
    if (rd != NULL && rd->kind == MK_REF) { rty = rd->elem; rd = mir_ty_data(hl->cx->module, rty); }
    MsName op_name = (t->expr->kind == MS_E_CALL && t->expr->u.call.callee != NULL &&
                      t->expr->u.call.callee->kind == MS_E_MEMBER)
                         ? t->expr->u.call.callee->u.member.name
                         : MS_NAME_EMPTY;
    MsSpan nm = op_name != MS_NAME_EMPTY ? ms_names_span(hl->cx->program->names, op_name) : (MsSpan){0};
    if (ms_span_is_text(nm, MS_INDEX_SET)) {
      (void)ms_names_find(hl->cx->program->names, ms_span_of_text("set"), &op_name);
      nm = ms_span_of_text("set");
    }
    bool clone_op_borrows = hir_declared_ref_result(hl->cx->program, &call->callee) ||
                            hir_declared_view_result(hl->cx->program, &call->callee);
    if (!clone_op_borrows && rd != NULL && rd->kind == MK_IFACE) {
      const MirIfaceDef iface = hl->cx->module->ifaces.ptr[rd->id];
      const uint32_t idx = hl_operation_index(hl->cx, hl->facts, hl->subst, t, call->callee.index);
      if (idx < iface.nmethods && (iface.methods[idx].ret_borrowed || iface.methods[idx].ret_view)) clone_op_borrows = true;
    }
    if (total == 1 && ms_span_is_text(nm, "clone") && dst_ty == rty && !clone_op_borrows &&
        hl_is_clonable_clone_op(hl->cx->program, &call->callee)) {
      MirTy lry = MIR_VOID;
      MirValue recv = hl_deref_val(hl, hl_eval_op(hl, t->args[0], MIR_NONE, false), &lry);
      if (lry == MIR_PTR && rty != MIR_NONE && rty != MIR_PTR) recv = mir_b_load(hl->b, recv, rty);
      const MirValue res = mir_needs_clone(hl->cx->module, rty) ? hl_emit_clone(hl, recv, rty) : recv;
      hl_store_call_result(hl, t, res, dst_ty, true);
      return true;
    }
    if (rd != NULL && rd->kind == MK_IFACE) {
      const MirIfaceDef iface = hl->cx->module->ifaces.ptr[rd->id];
      const uint32_t idx = hl_operation_index(hl->cx, hl->facts, hl->subst, t, call->callee.index);
      const MirMethodSig *msig = &iface.methods[idx];
      const bool consumes = msig->consumes;
      MirTy lry = MIR_VOID;
      MirValue recv = hl_deref_val(hl, hl_eval_op(hl, t->args[0], MIR_NONE, consumes), &lry);
      if (lry == MIR_PTR) recv = mir_b_load(hl->b, recv, rty);
      const MirTy ret_ty = msig->ret;
      const uint32_t cap = total + 1u;
      MirValue s_ibslots[16], s_iwb[16];
      HlConvDrop s_icd[16];
      MirTy s_ibtys[16];
      MirValue *ibslots = cap <= 16 ? s_ibslots : ms_alloc(cap * sizeof *ibslots);
      MirValue *iwb = cap <= 16 ? s_iwb : ms_alloc(cap * sizeof *iwb);
      HlConvDrop *conv_drops = cap <= 16 ? s_icd : ms_alloc(cap * sizeof *conv_drops);
      MirTy *ibtys = cap <= 16 ? s_ibtys : ms_alloc(cap * sizeof *ibtys);
      uint32_t inbox = 0, nconv_drops = 0;
      bool any_hold_conv = false, any_hold_temp = false, iface_ok = true;
      args[0] = recv;
      uint64_t iface_owned = 0;
      const uint32_t imark = hl->inflight_len;
      if (consumes) hl_inflight_push_arg(hl, &iface_owned, 0, recv, t, call, false);
      for (uint32_t i = 1; i < total; i++) {
        const bool is_hold = (call->args[i].flags & MS_PARAM_HOLD) != 0;
        if (call->args[i].source == MS_ARG_DEFAULT || call->args[i].source == MS_ARG_OMITTED) {
          if (is_hold) any_hold_conv = true;
          const MirTy pty = i - 1 < msig->nparams ? msig->params[i - 1] : MIR_NONE;
          MirValue err_res = MIR_NONE; MirTy err_rty = MIR_NONE;
          MirValue dv = hl_emit_default_arg(hl, t, call, i, pty, args, conv_drops, nconv_drops, iface_owned, &err_res, &err_rty);
          msig = &hl->cx->module->ifaces.ptr[rd->id].methods[idx];
          if (dv == MIR_NONE) { iface_ok = false; break; }
          if (err_rty != MIR_NONE) dv = hl_emit_fallible_default_unwrap(hl, t, call, pty, iface_owned, i, dst_ty, err_res, err_rty, args, ibslots, ibtys, iwb, inbox, conv_drops, nconv_drops);
          if ((call->args[i].flags & MS_PARAM_MOVE) == 0 && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, dv)) && nconv_drops < cap) {
            conv_drops[nconv_drops++] = (HlConvDrop){dv, false};
            hl_inflight_push(hl, dv, MS_TY_NONE, false);
          } else if ((call->args[i].flags & MS_PARAM_MOVE) != 0) hl_inflight_push_arg(hl, &iface_owned, i, dv, t, call, false);
          args[i] = dv;
          continue;
        }
        const HirOperand op = hl_call_arg_op(t, call, i);
        if ((call->args[i].flags & MS_PARAM_VAR) != 0) {
          MirValue bs = MIR_NONE, wb = MIR_NONE;
          MirTy bt = MIR_VOID;
          args[i] = hl_var_arg_pass(hl, op, &bs, &bt, &wb);
          if (bs != MIR_NONE && wb == MIR_NONE) hl_inflight_push_slot(hl, bs, bt);
          if (bs != MIR_NONE && inbox < cap) { ibslots[inbox] = bs; ibtys[inbox] = bt; iwb[inbox++] = wb; }
        } else {
          const bool owned = (call->args[i].flags & MS_PARAM_MOVE) != 0;
          const MirTy want = i - 1 < msig->nparams ? msig->params[i - 1] : MIR_NONE;
          const MirValue raw = hl_load_operand(hl, op, owned, NULL);
          const MirValue val = hl_apply_conv_op(hl, op, raw, owned);
          const uint32_t before_cd = nconv_drops;
          hl_record_conv_drop(hl, op, raw, val, owned, conv_drops, &nconv_drops, cap);
          hl_inflight_push_conv(hl, conv_drops, before_cd, nconv_drops);
          if (is_hold && nconv_drops > before_cd) any_hold_conv = true;
          if (is_hold && hl_local_is_temp(hl, hl_root_local(hl, op.place))) any_hold_temp = true;
          args[i] = want != MIR_NONE ? hl_coerce_ref(hl, val, want, owned) : val;
          if (owned) hl_inflight_push_arg(hl, &iface_owned, i, args[i], t, call, false);
        }
      }
      hl->inflight_len = imark;
      const bool dst_is_ref = dst_ty != MIR_NONE && mir_ty_data(hl->cx->module, dst_ty)->kind == MK_REF;
      MirValue res = MIR_NONE;
      if (!iface_ok) {
        /* default arg lowering failed */
      } else if ((dst_is_ref || dst_ty == MIR_PTR) && !hl_check_place_ref_view(hl, t, dst_ty)) {
        iface_ok = false;
      } else if (ret_ty == MIR_PTR && dst_ty != MIR_PTR && !dst_is_ref) {
        MirTy given[16], *gtys = total <= 16 ? given : ms_alloc(total * sizeof *gtys);
        for (uint32_t i = 0; i < total; i++) gtys[i] = mir_b_ty(hl->b, args[i]);
        const HirPlaceResult place = hir_call_place(hl->cx->program, hl->facts, t->expr);
        const uint32_t reader =
            lower_operation_reader(hl->cx, rty, idx, place == HIR_PLACE_NULLABLE, gtys, total, dst_ty);
        if (gtys != given) ms_free(gtys);
        if (reader == MIR_NONE) iface_ok = false;
        else res = mir_b_call(hl->b, reader, args, total);
      } else {
        res = mir_b_emit(hl->b, MOP_Call, args, total, (MirImm){.tag = MI_METHOD, .a = rd->id, .b = idx}, ret_ty);
      }
      if (iface_ok) {
        const bool ret_view = (ret_ty == MIR_PTR && dst_ty != MIR_PTR) || msig->ret_borrowed;
        const bool ret_iface_view = !ret_view && msig->ret_view && lower_is_iface_or_opt(hl->cx->module, ret_ty);
        const bool defer_conv =
            nconv_drops > 0 && ret_ty != MIR_VOID && dst_ty != MIR_VOID && !dst_is_ref && (ret_view || ret_iface_view);
        if (defer_conv) {
          hl_var_arg_cleanup(hl, ibslots, ibtys, iwb, inbox);
          hl_emit_unwind_check_conv_drops(hl, conv_drops, nconv_drops);
        } else {
          hl_emit_conv_drops(hl, conv_drops, nconv_drops);
          hl_var_arg_cleanup(hl, ibslots, ibtys, iwb, inbox);
          hl_emit_unwind_check(hl);
        }
        if (ret_ty != MIR_VOID && dst_ty != MIR_VOID) {
          if (dst_is_ref && mir_b_ty(hl->b, res) == MIR_PTR) {
            hl_store_place(hl, t->dst, mir_b_emit1(hl->b, MOP_Conv, res, mir_imm_none(), dst_ty));
          } else {
            const bool recv_moves = hl_call_recv_moves(hl, t);
            const HirLocal rroot = t->nargs > 0 ? hl_root_local(hl, t->args[0].place) : HIR_NO_LOCAL;
            if (ret_view && recv_moves) hl_clear_res_live(hl, rroot);
            const bool recv_temp = hl_local_is_temp(hl, rroot);
            bool is_view = ret_view && !recv_temp && !recv_moves && !any_hold_temp && !any_hold_conv;
            const MirTy res_ty = mir_b_ty(hl->b, res);
            const bool clone_iface_view = ret_iface_view && (recv_temp || recv_moves || any_hold_temp || any_hold_conv);
            if (clone_iface_view && mir_needs_clone(hl->cx->module, res_ty)) {
              res = hl_clone_drop_view(hl, res, res_ty, defer_conv ? conv_drops : NULL, defer_conv ? nconv_drops : 0);
            } else if (ret_view && !is_view && (!recv_moves || any_hold_temp || any_hold_conv) &&
                       mir_needs_clone(hl->cx->module, res_ty)) {
              res = defer_conv ? hl_emit_clone_conv_drops(hl, res, res_ty, conv_drops, nconv_drops)
                               : hl_emit_clone(hl, res, res_ty);
            }
            hl_store_call_result(hl, t, res, dst_ty, !is_view);
            if (defer_conv) hl_emit_conv_drops(hl, conv_drops, nconv_drops);
            const HirLocal droot = hl_root_local(hl, t->dst);
            if (is_view && droot != HIR_NO_LOCAL && hl->borrowed_local != NULL) {
              hl->borrowed_local[droot] = 1;
              hl_clear_res_live(hl, droot);
            } else if (ret_iface_view && !clone_iface_view && droot != HIR_NO_LOCAL && hl->borrowed_local != NULL &&
                       hl->borrowed_local[droot] == 0) {
              hl->borrowed_local[droot] = 4;
            }
          }
        }
      }
      if (ibslots != s_ibslots) ms_free(ibslots);
      if (iwb != s_iwb) ms_free(iwb);
      if (conv_drops != s_icd) ms_free(conv_drops);
      if (ibtys != s_ibtys) ms_free(ibtys);
      return iface_ok;
    }
    if (total == 1 && ms_span_is_text(nm, "hash") && dst_ty == MIR_INT) {
      MirTy lry = MIR_VOID;
      MirValue recv = hl_deref_val(hl, hl_eval_op(hl, t->args[0], MIR_NONE, false), &lry);
      if (lry == MIR_PTR && rty != MIR_NONE && rty != MIR_PTR) recv = mir_b_load(hl->b, recv, rty);
      const MsTy checked = lower_source_type(hl->cx, rty);
      const uint32_t hm = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(hl->cx, checked, MS_PROPERTY_HASHABLE);
      MirValue res = MIR_NONE;
      if (hm != MIR_NONE && hl->b->func.name != hl->cx->module->funcs.ptr[hm].name) {
        res = mir_b_call1(hl->b, hm, recv);
      } else {
        res = lower_slot_hash(hl->cx, hl->b, recv, rty);
      }
      hl_emit_unwind_check(hl);
      hl_store_call_result(hl, t, res, dst_ty, true);
      return true;
    }
    if (total == 2 && ms_span_is_text(nm, "compare") && dst_ty == MIR_INT &&
        (hl_ty_is_int_or_bool(hl->cx->module, rty) || hl_ty_is_float(rty) || rty == MIR_STR)) {
      MirTy lry = MIR_VOID;
      MirValue recv = hl_deref_val(hl, hl_eval_op(hl, t->args[0], MIR_NONE, false), &lry);
      if (lry == MIR_PTR && rty != MIR_NONE && rty != MIR_PTR) recv = mir_b_load(hl->b, recv, rty);
      const MirValue rv = hl_deref_val(hl, hl_eval_op(hl, t->args[1], MIR_NONE, false), NULL);
      hl_store_call_result(hl, t, hl_emit_compare_val(hl, recv, rv, rty), dst_ty, true);
      return true;
    }
    if (total == 2 && ms_span_is_text(nm, "equals") && dst_ty == MIR_BOOL) {
      MirTy lry = MIR_VOID;
      MirValue recv = hl_deref_val(hl, hl_eval_op(hl, t->args[0], MIR_NONE, false), &lry);
      if (lry == MIR_PTR && rty != MIR_NONE && rty != MIR_PTR) recv = mir_b_load(hl->b, recv, rty);
      const MirValue rv = hl_deref_val(hl, hl_eval_op(hl, t->args[1], MIR_NONE, false), NULL);
      const MirValue res = hl_emit_eq_val(hl, recv, rv, rty);
      hl_emit_unwind_check(hl);
      hl_store_call_result(hl, t, res, dst_ty, true);
      return true;
    }
  }
  if (t->value.place != HIR_NO_PLACE) {
    if (hl_emit_cfn_call(hl, t, dst_ty)) {
      return true;
    }
    MirTy cty = hl_post_conv_mty(hl->cx, hl->facts, hl->subst, hl->hfn, t->value, hl->receiver_mty);
    const MirTyData *cd = cty != MIR_NONE ? mir_ty_data(hl->cx->module, cty) : NULL;
    if (cd != NULL && cd->kind == MK_REF) { cty = cd->elem; cd = mir_ty_data(hl->cx->module, cty); }
    if (cd != NULL && cd->kind == MK_FN) {
      const MirValue fn_val = hl_deref_val(hl, hl_eval_op(hl, t->value, MIR_NONE, false), NULL);
      const MirTyData *fd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, fn_val));
      const uint32_t conv_cap = total * 2u + 1u, box_cap = total + 1u;
      MirValue fstack[17], *fargs = total + 1 <= 17 ? fstack : ms_alloc((total + 1) * sizeof *fargs);
      MirValue s_bslots[16], s_bwb[16];
      HlConvDrop s_cd[16];
      MirTy s_btys[16];
      MirValue *bslots = box_cap <= 16 ? s_bslots : ms_alloc(box_cap * sizeof *bslots);
      MirValue *bwb = box_cap <= 16 ? s_bwb : ms_alloc(box_cap * sizeof *bwb);
      HlConvDrop *conv_drops = conv_cap <= 16 ? s_cd : ms_alloc(conv_cap * sizeof *conv_drops);
      MirTy *btys = box_cap <= 16 ? s_btys : ms_alloc(box_cap * sizeof *btys);
      uint32_t nbox = 0, nconv_drops = 0;
      bool any_hold_conv = false, any_hold_temp = false;
      fargs[0] = fn_val;
      const uint32_t imark = hl->inflight_len;
      for (uint32_t i = 0; i < total; i++) {
        const bool is_hold = (call->args[i].flags & MS_PARAM_HOLD) != 0;
        if (call->args[i].source != MS_ARG_WRITTEN) {
          if (is_hold) any_hold_conv = true;
          fargs[i + 1] = mir_b_opt_none(hl->b, fd->args[i]);
          continue;
        }
        const HirOperand op = hl_call_arg_op(t, call, i);
        if (mir_param_is_var(fd->owned, i)) {
          MirValue bs = MIR_NONE, wb = MIR_NONE;
          MirTy bt = MIR_VOID;
          fargs[i + 1] = hl_var_arg_pass(hl, op, &bs, &bt, &wb);
          if (bs != MIR_NONE && wb == MIR_NONE) hl_inflight_push_slot(hl, bs, bt);
          if (bs != MIR_NONE && nbox < box_cap) { bslots[nbox] = bs; btys[nbox] = bt; bwb[nbox++] = wb; }
        } else {
          const bool owned = mir_owns(fd->owned, i);
          const MirValue raw = hl_load_operand(hl, op, owned, NULL);
          MirValue av = hl_apply_conv_op(hl, op, raw, owned);
          const uint32_t before_cd = nconv_drops;
          hl_record_conv_drop(hl, op, raw, av, owned, conv_drops, &nconv_drops, conv_cap);
          av = fd->args[i] != MIR_NONE ? hl_coerce_ref(hl, av, fd->args[i], owned) : av;
          const MirTyData *ad = mir_ty_data(hl->cx->module, fd->args[i]);
          if (ad != NULL && ad->is_opt && mir_b_ty(hl->b, av) != fd->args[i]) {
            av = hl_coerce_ref(hl, av, ad->elem, owned);
            av = owned ? mir_b_opt_some(hl->b, av, fd->args[i]) : mir_b_opt_view(hl->b, av, fd->args[i]);
            if (!owned && nconv_drops < conv_cap) conv_drops[nconv_drops++] = (HlConvDrop){av, true};
          }
          hl_inflight_push_conv(hl, conv_drops, before_cd, nconv_drops);
          if (is_hold && nconv_drops > before_cd) any_hold_conv = true;
          if (is_hold && hl_local_is_temp(hl, hl_root_local(hl, op.place))) any_hold_temp = true;
          fargs[i + 1] = av;
          if (owned) hl_inflight_push(hl, av, hl_call_arg_ms(hl->cx, hl->facts, hl->subst, t, call, i), false);
        }
      }
      hl->inflight_len = imark;
      const bool defer_conv = nconv_drops > 0 && fd->elem != MIR_VOID && fd->ret_borrowed;
      MirValue res = mir_b_emit(hl->b, MOP_Call, fargs, total + 1, (MirImm){0}, fd->elem);
      if (defer_conv) {
        hl_var_arg_cleanup(hl, bslots, btys, bwb, nbox);
        hl_emit_unwind_check_conv_drops(hl, conv_drops, nconv_drops);
      } else {
        hl_emit_conv_drops(hl, conv_drops, nconv_drops);
        hl_var_arg_cleanup(hl, bslots, btys, bwb, nbox);
        hl_emit_unwind_check(hl);
      }
      if (fd->elem != MIR_VOID) {
        const HirLocal droot = hl_root_local(hl, t->dst);
        const bool dst_temp = hl_local_is_temp(hl, droot);
        const bool dst_res = droot != HIR_NO_LOCAL && hl->res_live != NULL && hl->res_live[droot] != MIR_NONE;
        const bool ret_is_borrowed = fd->ret_borrowed;
        const bool is_view = ret_is_borrowed && !any_hold_conv &&
                             ((!any_hold_temp || dst_temp) || (!mir_needs_clone(hl->cx->module, fd->elem) && !dst_res));
        if (!is_view && ret_is_borrowed && mir_needs_clone(hl->cx->module, fd->elem)) {
          res = defer_conv ? hl_emit_clone_conv_drops(hl, res, fd->elem, conv_drops, nconv_drops)
                           : hl_emit_clone(hl, res, fd->elem);
        }
        hl_store_call_result(hl, t, res, dst_ty, !is_view);
        if (defer_conv) hl_emit_conv_drops(hl, conv_drops, nconv_drops);
        if (is_view && droot != HIR_NO_LOCAL && hl->borrowed_local != NULL) {
          hl->borrowed_local[droot] = 1;
          hl_clear_res_live(hl, droot);
        }
      }
      if (fargs != fstack) ms_free(fargs);
      if (bslots != s_bslots) ms_free(bslots);
      if (bwb != s_bwb) ms_free(bwb);
      if (conv_drops != s_cd) ms_free(conv_drops);
      if (btys != s_btys) ms_free(btys);
      return true;
    }
  }
  uint32_t callee = MIR_NONE;
  bool mutating_recv = false;
  const bool dst_is_ref = dst_ty != MIR_NONE && mir_ty_data(hl->cx->module, dst_ty)->kind == MK_REF;
  if ((dst_is_ref || dst_ty == MIR_PTR) && !hl_check_place_ref_view(hl, t, dst_ty)) { return false; }
  const bool want_place = (dst_ty == MIR_PTR || dst_is_ref) && hir_declared_view_result(hl->cx->program, &call->callee);
  if (call->callee.kind == MS_REF_METHOD || call->callee.kind == MS_REF_OPERATION) {
    const bool is_method = call->callee.kind == MS_REF_METHOD;
    const MsMethodEntry *entry = is_method ? ms_check_method_at(hl->cx->program, call->callee.decl.module, call->callee.decl.node) : NULL;
    if (is_method) {
      mutating_recv = entry->source->mutating;
      bool is_empty = false;
      if (entry->source->func.external && hl_is_len_or_empty_method(hl->cx->program, entry, &is_empty)) {
        hl_emit_len_or_empty(hl, t, dst_ty, is_empty);
        return true;
      }
    }
    MsTy raw_recv = ms_facts_type(hl->facts, t->args[0].ast);
    for (size_t ci = 0; ci < hl->facts->conversions.len; ci++) {
      const MsConversion *c = &hl->facts->conversions.ptr[ci];
      if (c->node == t->args[0].ast && (c->kind == MS_CONV_NARROW || c->kind == MS_CONV_DEREF)) {
        raw_recv = c->to;
      }
    }
    MsTy recv_ms = ms_ty_subst(&hl->cx->program->types, raw_recv, hl->subst->vars, hl->subst->args, hl->subst->count);
    const MsTy inst_ty = ms_ty_subst(&hl->cx->program->types, call->callee_ty, hl->subst->vars, hl->subst->args, hl->subst->count);
    if (is_method) {
      const uint32_t ntargs = call->type_arg_count;
      MsTy stargs[16], *targs = ntargs <= 16 ? stargs : ms_alloc(ntargs * sizeof *targs);
      for (uint32_t ti = 0; ti < ntargs; ti++) {
        targs[ti] = ms_ty_subst(&hl->cx->program->types, call->type_args[ti], hl->subst->vars, hl->subst->args, hl->subst->count);
      }
      callee = lower_method_function(hl->cx, entry, recv_ms, NULL, 0, inst_ty, targs, ntargs, want_place);
      if (targs != stargs) ms_free(targs);
    } else {
      MsName op_name = t->expr->u.call.callee->u.member.name;
      if (ms_span_is_text(ms_names_span(hl->cx->program->names, op_name), MS_INDEX_SET)) {
        (void)ms_names_find(hl->cx->program->names, ms_span_of_text("set"), &op_name);
      }
      if (ms_ty_is(&hl->cx->program->types, recv_ms, MS_BUILTIN_Ref) && ms_ty_arg_count(&hl->cx->program->types, recv_ms) > 0) {
        recv_ms = ms_ty_args(&hl->cx->program->types, recv_ms)[0];
      }
      callee = lower_operation_method(hl->cx, recv_ms, op_name, NULL, 0, inst_ty, want_place);
      if (callee == MIR_NONE) {
        hl_emit_native_call(hl, t, call, dst_ty);
        return true;
      }
      if (hl->cx->module->funcs.ptr[callee].nparams > 0 && hl->cx->module->funcs.ptr[callee].params[0].ty == MIR_PTR) {
        mutating_recv = true;
      }
    }
  } else if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(hl->cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? hl->cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_FN && decl->u.fn.external) {
      hl_emit_plain_extern(hl, t, call, sym, dst_ty);
      return true;
    }
    if (hl->cx->verify_mode && sym != 0 && decl != NULL && decl->kind == MS_D_FN) {
      const MsModuleInfo *cmod = &hl->cx->program->modules.ptr[hl->cx->program->symbols.ptr[sym].module];
      const MsSpan cfile = ms_names_span(hl->cx->program->names, cmod->id != MS_NAME_EMPTY ? cmod->id : cmod->file);
      if (ms_span_is_text(cfile, "@std/test/verify.ms")) {
        const MsSpan nm = ms_names_span(hl->cx->program->names, hl->cx->program->symbols.ptr[sym].name);
        if (ms_span_is_text(nm, "given")) {
          MsStrBuild gname = ms_strbuild_new();
          ms_strbuild_printf(&gname, "msrt_verify_given_%u", (unsigned)dst_ty);
          const uint32_t ext = mir_extern_get(hl->cx->module, ms_strbuild_span(&gname), NULL, 0, dst_ty, true, MR_NONE);
          ms_strbuild_free(&gname);
          hl_store_place(hl, t->dst, mir_b_call_rt(hl->b, ext, NULL, 0));
          return true;
        }
        if (ms_span_is_text(nm, "require") || ms_span_is_text(nm, "prove")) {
          const MirValue cond = hl_eval_op(hl, hl_call_arg_op(t, call, 0), MIR_BOOL, false);
          const MirTy btys[1] = {MIR_BOOL};
          const char *ename = ms_span_is_text(nm, "require") ? "msrt_verify_require" : "msrt_verify_prove";
          const uint32_t ext = mir_extern_get(hl->cx->module, ms_span_of_text(ename), btys, 1, MIR_VOID, false, MR_NONE);
          (void)mir_b_call_rt(hl->b, ext, &cond, 1);
          return true;
        }
      }
    }
    if (decl != NULL && decl->kind == MS_D_FN && (decl->u.fn.deferred || decl->u.fn.bodiless)) {
      const MsSpan nm = ms_names_span(hl->cx->program->names, hl->cx->program->symbols.ptr[sym].name);
      if (ms_span_is_text(nm, "panic")) {
        const MirValue msg = hl_eval_op(hl, hl_call_arg_op(t, call, 0), MIR_NONE, false);
        const MirTy stys[1] = {MIR_STR};
        (void)mir_b_call_rt(hl->b, mir_extern_get(hl->cx->module, ms_span_of_text("msrt_panic"), stys, 1, MIR_VOID, false,
                                                  MR_POSTS_FAULT),
                            &msg, 1);
        hl_emit_unwind_exit(hl);
        *diverged = true;
        return true;
      }
      if (hl_is_raw_buf_fn(hl->cx, sym)) {
        hl_emit_raw_buf(hl, t, call, sym, dst_ty);
        return true;
      }
      if (hl_is_c_fn(hl->cx, sym)) {
        hl_emit_c_fn(hl, t, call, sym, dst_ty);
        return true;
      }
      if (ms_span_is_text(nm, "map_from_entries") && t->nargs == 1 &&
          mir_ty_is_map(hl->cx->module, dst_ty, NULL, NULL)) {
        const MirValue entries = hl_eval_op(hl, hl_call_arg_op(t, call, 0), MIR_NONE, false);
        hl_store_place(hl, t->dst, hl_emit_map_from_entries(hl, entries, dst_ty, true));
        return true;
      }
    }
    LowerTarget target = lower_symbol_target(hl->cx, sym);
    target.place = want_place;
    callee = lower_instance(hl->cx, &target, call->type_args, call->type_arg_count, hl->subst);
  }
  if (callee == MIR_NONE) {
    return false;
  }
  const MirFunc *cf = &hl->cx->module->funcs.ptr[callee];
  if (cf->nparams != total) {
    return false;
  }
  const uint32_t dcap = total + 1u;
  MirValue s_dbslots[16], s_dwb[16];
  HlConvDrop s_dcd[16];
  MirTy s_dbtys[16];
  MirValue *dbslots = dcap <= 16 ? s_dbslots : ms_alloc(dcap * sizeof *dbslots);
  MirValue *dwb = dcap <= 16 ? s_dwb : ms_alloc(dcap * sizeof *dwb);
  HlConvDrop *conv_drops = dcap <= 16 ? s_dcd : ms_alloc(dcap * sizeof *conv_drops);
  MirTy *dbtys = dcap <= 16 ? s_dbtys : ms_alloc(dcap * sizeof *dbtys);
  uint32_t dnbox = 0, nconv_drops = 0;
  uint64_t direct_owned = 0;
  bool any_hold_conv = false;
  bool direct_ok = true;
  const uint32_t imark = hl->inflight_len;
  for (uint32_t i = 0; i < total; i++) {
    cf = &hl->cx->module->funcs.ptr[callee];
    const bool is_hold = (call->args[i].flags & MS_PARAM_HOLD) != 0;
    if (call->args[i].source == MS_ARG_DEFAULT || call->args[i].source == MS_ARG_OMITTED) {
      if (is_hold) any_hold_conv = true;
      MirValue err_res = MIR_NONE; MirTy err_rty = MIR_NONE;
      MirValue dv = hl_emit_default_arg(hl, t, call, i, cf->params[i].ty, args, conv_drops, nconv_drops, direct_owned, &err_res, &err_rty);
      if (dv == MIR_NONE) { direct_ok = false; break; }
      cf = &hl->cx->module->funcs.ptr[callee];
      if (err_rty != MIR_NONE) dv = hl_emit_fallible_default_unwrap(hl, t, call, cf->params[i].ty, direct_owned, i, dst_ty, err_res, err_rty, args, dbslots, dbtys, dwb, dnbox, conv_drops, nconv_drops);
      if (cf->params[i].mode != MM_MOVE && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, dv)) && nconv_drops < dcap) {
        conv_drops[nconv_drops++] = (HlConvDrop){dv, false};
        hl_inflight_push(hl, dv, MS_TY_NONE, false);
      } else if (cf->params[i].mode == MM_MOVE) hl_inflight_push_arg(hl, &direct_owned, i, dv, t, call, false);
      args[i] = dv;
      continue;
    }
    const HirOperand op = hl_call_arg_op(t, call, i);
    const bool is_var =
        cf->params[i].ty == MIR_PTR && ((call->args[i].flags & MS_PARAM_VAR) != 0 || (i == 0 && mutating_recv));
    if (is_var) {
      MirValue bs = MIR_NONE, wb = MIR_NONE;
      MirTy bt = MIR_VOID;
      const MirValue va = hl_var_arg_pass(hl, op, &bs, &bt, &wb);
      if (va == MIR_NONE) { direct_ok = false; break; }
      if (bs != MIR_NONE && wb == MIR_NONE) hl_inflight_push_slot(hl, bs, bt);
      if (bs != MIR_NONE && dnbox < dcap) { dbslots[dnbox] = bs; dbtys[dnbox] = bt; dwb[dnbox++] = wb; }
      args[i] = va;
      continue;
    }
    const bool want_owned = cf->params[i].mode == MM_MOVE;
    MirTy arg_ty = MIR_VOID;
    const MirValue raw = hl_load_operand(hl, op, want_owned, &arg_ty);
    MirValue val = hl_apply_conv_op(hl, op, raw, want_owned);
    cf = &hl->cx->module->funcs.ptr[callee];
    const MirTy vty = mir_b_ty(hl->b, val);
    const MirTyData *vd = mir_ty_data(hl->cx->module, vty);
    const uint32_t before_cd = nconv_drops;
    hl_record_conv_drop(hl, op, raw, val, want_owned, conv_drops, &nconv_drops, dcap);
    hl_inflight_push_conv(hl, conv_drops, before_cd, nconv_drops);
    if (is_hold && nconv_drops > before_cd) any_hold_conv = true;
    if (cf->params[i].ty == MIR_PTR && vd != NULL && vd->kind == MK_REF) {
      val = mir_b_emit1(hl->b, MOP_Conv, val, mir_imm_none(), MIR_PTR);
    } else if (cf->params[i].ty == MIR_PTR && vty != MIR_PTR) {
      const MirValue va = val == raw ? hl_var_arg_addr(hl, op.place) : MIR_NONE;
      val = va != MIR_NONE ? va : mir_b_slot_with(hl->b, vty, val, false);
    } else {
      val = hl_coerce_ref(hl, val, cf->params[i].ty, want_owned);
    }
    args[i] = val;
    if (want_owned) hl_inflight_push_arg(hl, &direct_owned, i, val, t, call, false);
  }
  hl->inflight_len = imark;
  if (!direct_ok) {
    if (dbslots != s_dbslots) ms_free(dbslots);
    if (dwb != s_dwb) ms_free(dwb);
    if (conv_drops != s_dcd) ms_free(conv_drops);
    if (dbtys != s_dbtys) ms_free(dbtys);
    return false;
  }
  cf = &hl->cx->module->funcs.ptr[callee];
  const MirTyData *cd = call->callee.kind == MS_REF_METHOD && total == 1 && dst_ty == mir_b_ty(hl->b, args[0])
                            ? mir_ty_data(hl->cx->module, dst_ty)
                            : NULL;
  const MirTypeDef *ctd = cd != NULL && cd->kind == MK_TYPE ? &hl->cx->module->type_defs.ptr[cd->id] : NULL;
  if (ctd != NULL && ctd->clone_fn1 == callee + 1 &&
      (ctd->bytes || ctd->seq_elem1 != 0 || ctd->map_key1 != 0 || ctd->drop_fn1 != 0) &&
      hl->b->func.name != cf->name) {
    const MirValue cv = mir_b_clone(hl->b, args[0], dst_ty);
    hl_emit_conv_drops(hl, conv_drops, nconv_drops);
    hl_var_arg_cleanup(hl, dbslots, dbtys, dwb, dnbox);
    hl_emit_unwind_check(hl);
    hl_store_place(hl, t->dst, cv);
    if (dbslots != s_dbslots) ms_free(dbslots);
    if (dwb != s_dwb) ms_free(dwb);
    if (conv_drops != s_dcd) ms_free(conv_drops);
    if (dbtys != s_dbtys) ms_free(dbtys);
    return true;
  }
  uint32_t ret_ralt = 0;
  const bool ret_view_res =
      lower_result_def(hl->cx->module, cf->ret, &ret_ralt) && mir_owns(hl->cx->module->alts.ptr[ret_ralt].borrowed, 0);
  const bool ret_iface_view = !cf->ret_borrowed && cf->ret_view && lower_is_iface_or_opt(hl->cx->module, cf->ret);
  const bool defer_conv = nconv_drops > 0 && dst_ty != MIR_VOID && (cf->ret_borrowed || ret_iface_view || ret_view_res);
  MirValue res = mir_b_call(hl->b, callee, args, total);
  if (defer_conv) {
    hl_var_arg_cleanup(hl, dbslots, dbtys, dwb, dnbox);
    hl_emit_unwind_check_conv_drops(hl, conv_drops, nconv_drops);
  } else {
    hl_emit_conv_drops(hl, conv_drops, nconv_drops);
    hl_var_arg_cleanup(hl, dbslots, dbtys, dwb, dnbox);
    hl_emit_unwind_check(hl);
  }
  if (dst_ty != MIR_VOID) {
    const bool recv_moves = hl_call_recv_moves(hl, t);
    const HirLocal rroot = t->nargs > 0 ? hl_root_local(hl, t->args[0].place) : HIR_NO_LOCAL;
    const bool recv_temp = hl_local_is_temp(hl, rroot);
    const bool ret_is_borrowed = cf->ret_borrowed;
    const HirLocal droot = hl_root_local(hl, t->dst);
    const bool dst_temp = hl_local_is_temp(hl, droot);
    const bool dst_res = droot != HIR_NO_LOCAL && hl->res_live != NULL && hl->res_live[droot] != MIR_NONE;
    bool any_hold_temp = false;
    uint32_t hold_k = UINT32_MAX, hold_n = 0;
    for (uint32_t i = 0; i < total && i < call->arg_count; i++) {
      if ((call->args[i].flags & MS_PARAM_HOLD) != 0) {
        if ((call->args[i].flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) == 0) { hold_k = i; hold_n++; }
        if (call->args[i].source == MS_ARG_WRITTEN &&
            hl_local_is_temp(hl, hl_root_local(hl, hl_call_arg_op(t, call, i).place))) {
          any_hold_temp = true;
        }
      }
    }
    bool is_view = ret_is_borrowed && !any_hold_conv &&
                   ((!recv_moves && ((!recv_temp && !any_hold_temp) || dst_temp)) ||
                    (!mir_needs_clone(hl->cx->module, cf->ret) && !dst_res));
    bool promoted_hold = false;
    if (ret_is_borrowed && !any_hold_conv && mir_needs_clone(hl->cx->module, cf->ret) &&
        !lower_ty_is_view(hl->cx->module, cf->ret) && hold_n == 1 && hold_k < total &&
        mir_b_ty(hl->b, args[hold_k]) == cf->ret && call->callee.kind == MS_REF_FUNCTION &&
        call->callee.decl.module < hl->cx->program->modules.len) {
      const MsFunc *cfn = hir_find_func(hl->cx->program, &call->callee);
      const MsFacts *cfacts = &hl->cx->program->modules.ptr[call->callee.decl.module].facts;
      bool returns_only_hold = false;
      if (cfn != NULL && ms_func_has_body(cfn) && cfn->body.len == 1 && cfn->body.ptr[0]->kind == MS_S_RETURN &&
          cfn->body.ptr[0]->u.expr != NULL && cfn->body.ptr[0]->u.expr->kind == MS_E_NAME) {
        const MsRef *rr = ms_facts_ref(cfacts, cfn->body.ptr[0]->u.expr->id);
        returns_only_hold = rr != NULL && rr->kind == MS_REF_PARAM && rr->index == hold_k;
      }
      const MsTy ret_ms = lower_source_type(hl->cx, cf->ret);
      const bool self_rec = ret_ms != MS_TY_NONE &&
                            hir_def_is_self_recursive(hl->cx->program, ms_check_def_of(hl->cx->program, ret_ms));
      const bool has_subview =
          cf->ret == MIR_STR || (ret_ms != MS_TY_NONE && ms_ty_is(&hl->cx->program->types, ret_ms, MS_BUILTIN_Bytes));
      if (returns_only_hold && !self_rec && !has_subview) {
        const HirPlaceId hpid = hl_call_arg_op(t, call, hold_k).place;
        const HirLocal hroot =
            hpid < hl->hfn->places.len && hl->hfn->places.ptr[hpid].proj_len == 0 ? hl_root_local(hl, hpid) : HIR_NO_LOCAL;
        if (hroot != HIR_NO_LOCAL && hl->hfn->locals.ptr[hroot].name == 0 &&
            (hl->hfn->locals.ptr[hroot].flags & (HIR_LF_ALIAS | HIR_LF_PARAM)) == 0 &&
            (hl->borrowed_local == NULL || hl->borrowed_local[hroot] == 0)) {
          res = mir_b_move_out(hl->b, res, cf->ret);
          if (mir_needs_drop(hl->cx->module, cf->ret)) mir_b_forget(hl->b, args[hold_k]);
          if (hl->borrowed_local != NULL) hl->borrowed_local[hroot] = 1;
          hl_clear_res_live(hl, hroot);
          is_view = false;
          promoted_hold = true;
        }
      }
    }
    if (ret_is_borrowed && recv_moves) hl_clear_res_live(hl, rroot);
    const bool clone_iface_view = ret_iface_view && (recv_temp || recv_moves || any_hold_temp || any_hold_conv);
    uint32_t res_alt = 0;
    const MsMethodEntry *rme =
        ret_is_borrowed && total >= 1 && t->nargs >= 1 && call->callee.kind == MS_REF_METHOD &&
                t->args[0].mode == HIR_MOVE && lower_result_def(hl->cx->module, mir_b_ty(hl->b, args[0]), &res_alt)
            ? ms_check_method_at(hl->cx->program, call->callee.decl.module, call->callee.decl.node)
            : NULL;
    const MsSpan rmn = rme != NULL && rme->source != NULL ? ms_names_span(hl->cx->program->names, rme->source->func.name)
                                                          : ms_span_of_text("");
    if (ms_span_is_text(rmn, "get") || ms_span_is_text(rmn, "err")) {
      const uint32_t k = ms_span_is_text(rmn, "err") ? 1u : 0u;
      const MirAltDef *rad = &hl->cx->module->alts.ptr[res_alt];
      if (mir_owns(rad->borrowed, k)) {
        if (mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, args[0]))) mir_b_drop(hl->b, args[0]);
        is_view = true;
      } else if (k == 1u && rad->ncases == 3 && mir_owns(rad->borrowed, 2)) {
        if (mir_needs_clone(hl->cx->module, cf->ret)) res = hl_emit_clone_dropping(hl, res, cf->ret, &args[0], NULL, 1u);
        if (mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, args[0]))) mir_b_drop(hl->b, args[0]);
        is_view = false;
      } else {
        res = mir_b_alt_take(hl->b, args[0], res_alt, k, 0, cf->ret);
        mir_b_alt_release(hl->b, args[0], res_alt, k, 1u);
        is_view = false;
      }
    } else if (clone_iface_view && mir_needs_clone(hl->cx->module, cf->ret)) {
      res = hl_clone_drop_view(hl, res, cf->ret, defer_conv ? conv_drops : NULL, defer_conv ? nconv_drops : 0);
    } else if (!is_view && !promoted_hold && ret_is_borrowed && mir_needs_clone(hl->cx->module, cf->ret)) {
      res = defer_conv ? hl_emit_clone_conv_drops(hl, res, cf->ret, conv_drops, nconv_drops)
                       : hl_emit_clone(hl, res, cf->ret);
    }
    if (dst_is_ref && mir_b_ty(hl->b, res) == MIR_PTR) {
      hl_store_place(hl, t->dst, mir_b_emit1(hl->b, MOP_Conv, res, mir_imm_none(), dst_ty));
    } else {
      hl_store_call_result(hl, t, res, dst_ty, !is_view);
    }
    if (defer_conv) hl_emit_conv_drops(hl, conv_drops, nconv_drops);
    if (is_view && droot != HIR_NO_LOCAL && hl->borrowed_local != NULL) {
      hl->borrowed_local[droot] = recv_temp ? 2 : 1;
      hl_clear_res_live(hl, droot);
    } else if (ret_iface_view && !clone_iface_view && droot != HIR_NO_LOCAL && hl->borrowed_local != NULL &&
               hl->borrowed_local[droot] == 0) {
      hl->borrowed_local[droot] = 4;
    }
  }
  if (dbslots != s_dbslots) ms_free(dbslots);
  if (dwb != s_dwb) ms_free(dwb);
  if (conv_drops != s_dcd) ms_free(conv_drops);
  if (dbtys != s_dbtys) ms_free(dbtys);
  return true;
}
