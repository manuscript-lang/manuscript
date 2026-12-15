/* compiler/lower/hir_lower_call.c: HIR call, method, constructor, interface, closure, and extern lowering. */
#include "abi/status.h"
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

bool hl_call_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                       MirTy recv_mty, const HirTerm *t) {
  if (t->expr == NULL) return false;
  const MsCall *call = ms_facts_call(facts, t->ast);
  if (call == NULL) {
    if (t->expr->kind == MS_E_CALL && t->expr->u.call.callee != NULL &&
        t->expr->u.call.callee->kind == MS_E_NAME && lower_name_is(cx, t->expr->u.call.callee->u.sym, "Self")) {
      const MirTyData *d = recv_mty != MIR_NONE ? mir_ty_data(cx->module, recv_mty) : NULL;
      return d != NULL && d->kind == MK_TYPE && !cx->module->type_defs.ptr[d->id].c_union &&
             cx->module->type_defs.ptr[d->id].nfields == t->nargs;
    }
    if (hl_cfn_call_supported(cx, facts, subst, t)) return true;
    return hl_array_call_supported(cx, facts, subst, hfn, recv_mty, t);
  }
  if (!hl_conv_supported(cx, facts, subst, t->ast)) return false;
  if (call->constructor && call->callee.kind != MS_REF_CASE) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    if (d != NULL && d->kind == MK_VEC && call->arg_count == 1 && t->nargs == 1 &&
        call->args[0].source == MS_ARG_WRITTEN && hl_conv_supported(cx, facts, subst, call->args[0].node.node)) {
      return true;
    }
    if (hl_array_info(cx, dst_ty, NULL, NULL) && call->arg_count == 1 && t->nargs == 1 &&
        call->args[0].source == MS_ARG_WRITTEN && hl_conv_supported(cx, facts, subst, call->args[0].node.node)) {
      return true;
    }
    if (d == NULL || d->kind != MK_TYPE) return false;
    if (cx->module->type_defs.ptr[d->id].c_union) {
      uint32_t w = 0;
      for (uint32_t i = 0; i < call->arg_count; i++) {
        if (call->args[i].source == MS_ARG_WRITTEN) {
          w++;
          if (!hl_conv_supported(cx, facts, subst, call->args[i].node.node)) return false;
        }
      }
      return w == t->nargs && w <= 1;
    }
    if (cx->module->type_defs.ptr[d->id].bytes || mir_ty_is_list(cx->module, dst_ty, NULL) ||
        mir_ty_is_map_or_set(cx->module, dst_ty)) {
      uint32_t w = 0;
      for (uint32_t i = 0; i < call->arg_count; i++) {
        if (call->args[i].source == MS_ARG_WRITTEN) {
          w++;
          if (!hl_conv_supported(cx, facts, subst, call->args[i].node.node)) return false;
        } else if (call->args[i].source != MS_ARG_DEFAULT && call->args[i].source != MS_ARG_OMITTED) {
          return false;
        }
      }
      const bool ok_w = w == t->nargs || (call->arg_count == 0 && t->nargs == 1);
      return ok_w && hl_collection_ctor_supported(cx, facts, subst, hfn, recv_mty, t, call, dst_ty);
    }
  }
  uint32_t written = 0;
  for (uint32_t i = 0; i < call->arg_count; i++) {
    if (call->args[i].source == MS_ARG_WRITTEN) {
      written++;
      if (!hl_conv_supported(cx, facts, subst, call->args[i].node.node)) return false;
    } else if (call->args[i].source == MS_ARG_DEFAULT || call->args[i].source == MS_ARG_OMITTED) {
      if (call->callee.kind == MS_REF_NATIVE || t->value.place != HIR_NO_PLACE) continue;
      const MirTy mty = hl_default_param_mty(cx, facts, subst, call, t, i);
      if (mty == MIR_NONE || !hl_default_arg_supported(cx, facts, subst, t, call, i, mty)) return false;
    } else {
      return false;
    }
  }
  if (written != t->nargs) return false;
  if (call->callee.kind == MS_REF_CASE) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    return d != NULL && d->kind == MK_ALT;
  }
  if (call->constructor) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    return cx->module->type_defs.ptr[d->id].nfields == call->arg_count;
  }
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    if (sym == 0) return false;
    const MsDecl *decl = cx->program->symbols.ptr[sym].decl;
    if (decl == NULL || decl->kind != MS_D_FN) return false;
    if (decl->u.fn.external) return hl_plain_extern_supported(cx, facts, subst, hfn, recv_mty, t, call, sym);
    if (decl->u.fn.deferred || decl->u.fn.bodiless) {
      if (call->arg_count == t->nargs) {
        const MsSpan nm = ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name);
        if (ms_span_is_text(nm, "panic") && t->nargs == 1 &&
            hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty) == MIR_STR) {
          return true;
        }
        if (hl_is_raw_buf_fn(cx, sym)) return hl_raw_buf_supported(cx, call, sym, t->nargs);
        if (hl_is_c_fn(cx, sym)) return hl_c_fn_supported(cx, subst, hfn, recv_mty, t, call, sym);
      }
      return !decl->u.fn.deferred;
    }
    return true;
  }
  if (call->callee.kind == MS_REF_NATIVE) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    if (sym != 0 && cx->program->symbols.ptr[sym].native == MS_NATIVE_EXTERN) {
      return hl_plain_extern_supported(cx, facts, subst, hfn, recv_mty, t, call, sym);
    }
    return hl_native_supported(cx, facts, subst, hfn, recv_mty, t, call);
  }
  if (call->callee.kind == MS_REF_METHOD && t->nargs >= 1) {
    const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
    if (entry == NULL || entry->source == NULL) return false;
    MirTy rty = hl_post_conv_mty(cx, facts, subst, hfn, t->args[0], recv_mty);
    const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(cx->module, rty) : NULL;
    if (rd != NULL && rd->kind == MK_REF) {
      rty = rd->elem;
      rd = mir_ty_data(cx->module, rty);
    }
    const bool is_seq = (rd != NULL && rd->kind == MK_TYPE && cx->module->type_defs.ptr[rd->id].bytes) ||
                        mir_ty_is_list(cx->module, rty, NULL);
    if (entry->source->func.external) {
      if (!entry->source->mutating && t->nargs == 1 && call->arg_count == 1 &&
          hl_is_len_or_empty_method(cx->program, entry, NULL) && (rty == MIR_STR || is_seq)) {
        return true;
      }
      return false;
    }
    return !entry->source->func.deferred && !entry->source->func.bodiless;
  }
  if (call->callee.kind == MS_REF_OPERATION && t->nargs >= 1) {
    for (uint32_t i = 1; i < call->arg_count; i++) {
      if (call->args[i].source == MS_ARG_WRITTEN) continue;
      if (call->args[i].source != MS_ARG_DEFAULT && call->args[i].source != MS_ARG_OMITTED) return false;
      const MirTy pty = hl_default_param_mty(cx, facts, subst, call, t, i);
      const MsExpr *def_e = call->args[i].source == MS_ARG_DEFAULT ? hl_default_expr(cx, facts, t, call, i) : NULL;
      if (pty == MIR_NONE || !hl_default_val_supported(cx, call->args[i].node.module, def_e, pty)) return false;
    }
    MirTy rty = hl_post_conv_mty(cx, facts, subst, hfn, t->args[0], recv_mty);
    const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(cx->module, rty) : NULL;
    if (rd == NULL) return false;
    const MirTy rbase = rd->kind == MK_REF ? rd->elem : rty;
    const MirTyData *rbd = rbase != MIR_NONE ? mir_ty_data(cx->module, rbase) : NULL;
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const bool is_member = t->expr->kind == MS_E_CALL && t->expr->u.call.callee != NULL &&
                           t->expr->u.call.callee->kind == MS_E_MEMBER;
    MsName op_name = is_member ? t->expr->u.call.callee->u.member.name : MS_NAME_EMPTY;
    MsSpan nm = is_member ? ms_names_span(cx->program->names, op_name) : (MsSpan){0};
    if (is_member && ms_span_is_text(nm, MS_INDEX_SET)) {
      (void)ms_names_find(cx->program->names, ms_span_of_text("set"), &op_name);
      nm = ms_span_of_text("set");
    }
    if (is_member && t->nargs == 1 && ms_span_is_text(nm, "clone") && dst_ty == rbase) return true;
    if (rbd != NULL && rbd->kind == MK_IFACE) {
      const MirIfaceDef *iface = &cx->module->ifaces.ptr[rbd->id];
      const uint32_t idx = hl_operation_index(cx, facts, subst, t, call->callee.index);
      if (idx >= iface->nmethods || iface->methods[idx].nparams + 1 != call->arg_count) return false;
      const MirTy declared = iface->methods[idx].ret;
      if (declared == dst_ty) return true;
      if (lower_result_def(cx->module, declared, NULL) && lower_result_def(cx->module, dst_ty, NULL)) return true;
      return declared == MIR_PTR && dst_ty != MIR_PTR && ms_own_call_place(cx->program, facts, t->expr) != MS_PLACE_NONE;
    }
    if (is_member) {
      if (t->nargs == 1 && ms_span_is_text(nm, "hash") && dst_ty == MIR_INT) return true;
      if (t->nargs == 2 && (ms_span_is_text(nm, "equals") || ms_span_is_text(nm, "compare"))) {
        MirTy aty = hl_post_conv_mty(cx, facts, subst, hfn, t->args[1], recv_mty);
        const MirTyData *ad = aty != MIR_NONE ? mir_ty_data(cx->module, aty) : NULL;
        if (ad != NULL && ad->kind == MK_REF) aty = ad->elem;
        if (aty == rbase && ms_span_is_text(nm, "equals") && dst_ty == MIR_BOOL) return true;
        if (aty == rbase && ms_span_is_text(nm, "compare") && dst_ty == MIR_INT &&
            (hl_ty_is_int_or_bool(cx->module, rbase) || hl_ty_is_float(rbase) || rbase == MIR_STR)) {
          return true;
        }
      }
      const MsTy raw_recv = ms_facts_type(facts, t->args[0].ast);
      MsTy recv_ms = ms_ty_subst(&cx->program->types, raw_recv, subst->vars, subst->args, subst->count);
      if (ms_ty_is(&cx->program->types, recv_ms, MS_BUILTIN_Ref) && ms_ty_arg_count(&cx->program->types, recv_ms) > 0) {
        recv_ms = ms_ty_args(&cx->program->types, recv_ms)[0];
      }
      const MsTy inst_ty = ms_ty_subst(&cx->program->types, call->callee_ty, subst->vars, subst->args, subst->count);
      MsTy stargs[16];
      const uint32_t m = lower_operation_method(cx, recv_ms, op_name, hl_subst_targs(cx, subst, call->type_args, call->type_arg_count, stargs), call->type_arg_count, inst_ty, false);
      if (m != MIR_NONE && cx->module->funcs.ptr[m].nparams == call->arg_count) return true;
      if (hl_native_supported(cx, facts, subst, hfn, recv_mty, t, call)) return true;
    }
    return false;
  }
  if (t->value.place != HIR_NO_PLACE) {
    if (hl_cfn_call_supported(cx, facts, subst, t)) return true;
    MirTy cty = hl_post_conv_mty(cx, facts, subst, hfn, t->value, recv_mty);
    const MirTyData *cd = cty != MIR_NONE ? mir_ty_data(cx->module, cty) : NULL;
    if (cd != NULL && cd->kind == MK_REF) { cty = cd->elem; cd = mir_ty_data(cx->module, cty); }
    if (cd != NULL && cd->kind == MK_FN && cd->nargs == call->arg_count) {
      for (uint32_t i = 0; i < call->arg_count; i++) {
        if (call->args[i].source != MS_ARG_WRITTEN && !mir_ty_data(cx->module, cd->args[i])->is_opt) return false;
      }
      return hl_conv_supported(cx, facts, subst, t->value.ast);
    }
  }
  return false;
}

static HirOperand hl_call_arg_op(const HirTerm *t, const MsCall *call, uint32_t param_idx) {
  const MsNode target = call->args[param_idx].node.node;
  for (uint32_t j = 0; j < t->nargs; j++) {
    if (t->args[j].ast == target) return t->args[j];
  }
  return t->args[param_idx < t->nargs ? param_idx : 0];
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
  const bool is_status_res = bundled && lower_result_def(hl->cx->module, ret_ty, &alt);
  const bool is_status_opt = bundled && !is_status_res && rd != NULL && rd->is_opt && (rd->elem != MIR_PTR || is_gen_rt);
  const MsTyParam *dparams = ms_ty_param_count(&hl->cx->program->types, s->ty) == n ? ms_ty_params(&hl->cx->program->types, s->ty) : NULL;
  const uint32_t cap = 6 * n + 8;
  MirValue svals[32], *vals = cap <= 32 ? svals : ms_alloc(cap * sizeof *vals);
  MirTy stys[32], *tys = cap <= 32 ? stys : ms_alloc(cap * sizeof *tys);
  uint8_t smodes[32], *modes = cap <= 32 ? smodes : ms_alloc(cap * sizeof *modes);
  uint32_t cnt = 0;
  if (is_gen_std) { vals[cnt] = lower_shape(hl->cx, hl->b, targ); modes[cnt] = (uint8_t)MM_BORROW; tys[cnt++] = MIR_PTR; }
  bool described = is_gen_std;
  for (uint32_t i = 0; i < n; i++) {
    const HirOperand op = hl_call_arg_op(t, call, i);
    const bool by_tvar = (is_gen_rt || is_gen_std) && dparams != NULL && ms_ty_variable(&hl->cx->program->types, dparams[i].ty) != NULL;
    if ((call->args[i].flags & MS_PARAM_VAR) != 0) {
      vals[cnt] = hl_var_arg_addr(hl, op.place); modes[cnt] = (uint8_t)MM_BORROW; tys[cnt++] = MIR_PTR;
      if (by_tvar && !described) { vals[cnt] = mir_b_type_desc(hl->b, targ); modes[cnt] = (uint8_t)MM_BORROW; tys[cnt++] = MIR_PTR; described = true; }
    } else if (by_tvar) {
      if (targ == MIR_VOID) vals[cnt] = mir_b_ptr_null(hl->b);
      else {
        const bool moves = (call->args[i].flags & MS_PARAM_MOVE) != 0;
        MirValue v = hl_coerce_ref(hl, hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, moves, NULL), moves), targ, moves);
        vals[cnt] = mir_b_slot_with(hl->b, mir_b_ty(hl->b, v), v, moves && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, v)));
      }
      modes[cnt] = (uint8_t)MM_BORROW; tys[cnt++] = MIR_PTR;
      if (!described) { vals[cnt] = mir_b_type_desc(hl->b, targ); modes[cnt] = (uint8_t)MM_BORROW; tys[cnt++] = MIR_PTR; described = true; }
    } else {
      const bool moves = (call->args[i].flags & MS_PARAM_MOVE) != 0;
      MirValue v = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, moves, NULL), moves);
      MirTy vty = mir_b_ty(hl->b, v);
      const MirTyData *vd = mir_ty_data(hl->cx->module, vty);
      if (vd != NULL && vd->kind == MK_REF) {
        vty = vd->elem; v = mir_b_load(hl->b, v, vty);
        if (moves && mir_needs_drop(hl->cx->module, vty)) v = mir_b_clone(hl->b, v, vty);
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
      vals[cnt] = v; modes[cnt] = (uint8_t)(moves ? MM_MOVE : MM_BORROW); tys[cnt++] = vty;
      if (is_gen_rt && !described && mir_ty_is_list(hl->cx->module, vty, NULL)) {
        vals[cnt] = mir_b_type_desc(hl->b, targ); modes[cnt] = (uint8_t)MM_BORROW; tys[cnt++] = MIR_PTR; described = true;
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
    const bool ends = mir_ty_data(hl->cx->module, ok_ty)->is_opt;
    if (ends) payload_ty = mir_ty_data(hl->cx->module, ok_ty)->elem;
    const bool has_out = payload_ty != MIR_VOID;
    const MirValue out_slot = has_out ? mir_b_slot(hl->b, payload_ty) : MIR_NONE;
    if (has_out || is_gen_std || is_gen_rt) {
      vals[cnt] = has_out ? out_slot : mir_b_ptr_null(hl->b); modes[cnt] = (uint8_t)MM_BORROW; tys[cnt++] = MIR_PTR;
    }
    const MirValue err_slot = mir_b_slot(hl->b, MIR_STR);
    vals[cnt] = err_slot; modes[cnt] = (uint8_t)MM_BORROW; tys[cnt++] = MIR_PTR;
    MirParam *mp = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirParam, cnt);
    for (uint32_t i = 0; i < cnt; i++) mp[i] = (MirParam){tys[i], modes[i]};
    const uint32_t ext = mir_extern_intern(hl->cx->module, &(const MirExtern){.name = mir_name(hl->cx->module, nm),
                                                                               .params = mp, .nparams = cnt,
                                                                               .ret = MIR_UINT8, .role = (uint8_t)MR_NONE});
    const MirValue st = mir_b_call_rt(hl->b, ext, vals, cnt);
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
      lower_pick_else(hl->b, &inner, mir_b_emit1(hl->b, MOP_AltNew, mir_b_opt_some(hl->b, pv, ok_ty), mir_imm_case(alt, 0), ret_ty));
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
    if (is_gen_rt && !described) { vals[cnt] = mir_b_type_desc(hl->b, targ); modes[cnt] = (uint8_t)MM_BORROW; tys[cnt++] = MIR_PTR; }
    const MirValue out_slot = mir_b_slot(hl->b, payload_ty);
    vals[cnt] = out_slot; modes[cnt] = (uint8_t)MM_BORROW; tys[cnt++] = MIR_PTR;
    MirParam *mp = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirParam, cnt);
    for (uint32_t i = 0; i < cnt; i++) mp[i] = (MirParam){tys[i], modes[i]};
    const uint32_t ext = mir_extern_intern(hl->cx->module, &(const MirExtern){.name = mir_name(hl->cx->module, nm),
                                                                               .params = mp, .nparams = cnt,
                                                                               .ret = MIR_UINT8, .role = (uint8_t)MR_NONE});
    const MirValue st = mir_b_call_rt(hl->b, ext, vals, cnt);
    const LowerPick pk = lower_pick_begin(hl->b, mir_b_icmp(hl->b, MCC_NE, st, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT8)),
                                          ret_ty, MM_MOVE);
    const MirValue pv = mir_b_load_or_take(hl->b, out_slot, payload_ty, mir_needs_drop(hl->cx->module, payload_ty));
    hl_emit_unwind_check_dropping(hl, pv);
    lower_pick_else(hl->b, &pk, whole ? pv : mir_b_opt_some(hl->b, pv, ret_ty));
    hl_emit_unwind_check(hl);
    res = lower_pick_end(hl->b, &pk, mir_b_opt_none(hl->b, ret_ty));
  } else {
    const bool views = ms_own_declared_view_result(hl->cx->program, &call->callee);
    const MirRole role = views ? MR_VIEW_RESULT : fn_native_role(nm);
    const bool c_abi = !ms_span_starts_with_text(nm, "msrt_") && !ms_span_starts_with_text(nm, "msstd_");
    const bool is_var = s->decl->u.fn.variadic;
    const uint32_t nfixed = is_var ? (uint32_t)ms_ty_param_count(&hl->cx->program->types, s->ty) : cnt;
    MirParam *mp = cnt == 0 ? NULL : MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirParam, cnt);
    for (uint32_t i = 0; i < cnt; i++) {
      MirTy pty = tys[i];
      if (is_var && i >= nfixed) {
        if (pty == MIR_INT8 || pty == MIR_INT16 || pty == MIR_UINT8 || pty == MIR_UINT16) pty = MIR_INT32;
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
    const bool recv_temp = t->nargs > 0 && t->args[0].place < hl->hfn->places.len &&
                           hl->hfn->places.ptr[t->args[0].place].proj_len == 0 &&
                           (hl->hfn->locals.ptr[hl->hfn->places.ptr[t->args[0].place].root].flags & HIR_LF_TEMP) != 0;
    const bool keep_view = views_val && (hl->b->func.ret_borrowed || (!recv_temp && (t->nargs == 0 || t->args[0].mode != HIR_MOVE)));
    if (views_val && !keep_view && mir_needs_drop(hl->cx->module, ret_ty)) {
      res = mir_b_clone(hl->b, res, ret_ty);
    }
    if (keep_view && t->dst < hl->hfn->places.len && hl->hfn->places.ptr[t->dst].proj_len == 0 &&
        hl->borrowed_local != NULL) {
      hl->borrowed_local[hl->hfn->places.ptr[t->dst].root] = 1;
    }
  }
  if (ret_ty != MIR_VOID && dst_ty != MIR_VOID) {
    hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, true) : res);
  }
  if (vals != svals) ms_free(vals);
  if (tys != stys) ms_free(tys);
  if (modes != smodes) ms_free(modes);
}

bool hl_emit_call(HirLowerCtx *hl, const HirTerm *t, bool *diverged) {
  *diverged = false;
  const MsCall *call = ms_facts_call(hl->facts, t->ast);
  MirTy dst_ty = hl_place_mty(hl->cx, hl->subst, hl->hfn, t->dst, hl->receiver_mty);
  if (t->dst < hl->hfn->places.len && hl->hfn->places.ptr[t->dst].proj_len == 0 &&
      hl->local_tys[hl->hfn->places.ptr[t->dst].root] == MIR_PTR) {
    dst_ty = MIR_PTR;
  }
  if (call == NULL) {
    if (hl_cfn_call_supported(hl->cx, hl->facts, hl->subst, t)) return hl_emit_cfn_call(hl, t, dst_ty);
    if (t->expr->kind == MS_E_CALL && t->expr->u.call.callee != NULL &&
        t->expr->u.call.callee->kind == MS_E_MEMBER) {
      return hl_emit_array_call(hl, t, dst_ty);
    }
    const MirTy self_ty = hl->receiver_mty;
    const MirTyData *d = mir_ty_data(hl->cx->module, self_ty);
    const MirTypeDef *td = &hl->cx->module->type_defs.ptr[d->id];
    MirValue sf[16];
    MirValue *fv = td->nfields <= 16 ? sf : ms_alloc(td->nfields * sizeof *fv);
    for (uint32_t i = 0; i < t->nargs; i++) {
      const MsArg *a = &t->expr->u.call.args.ptr[i];
      uint32_t fi = i;
      if (a->has_name) {
        const MsSpan want = ms_names_span(hl->cx->program->names, a->name);
        for (uint32_t j = 0; j < td->nfields; j++) {
          if (ms_span_equal(ms_names_span(&hl->cx->module->names, td->fields[j].name), want)) { fi = j; break; }
        }
      }
      fv[fi] = hl_coerce_ref(hl, hl_apply_conv(hl, t->args[i].ast, hl_load_operand(hl, t->args[i], true, NULL), true),
                             td->fields[fi].ty, true);
    }
    const MirValue built = mir_b_emit(hl->b, MOP_TypeNew, fv, td->nfields, mir_imm_type(d->id), self_ty);
    hl_store_place(hl, t->dst, built);
    if (fv != sf) ms_free(fv);
    return true;
  }
  const uint32_t total = call->arg_count;
  MirValue stack_args[16];
  MirValue *args = total <= 16 ? stack_args : ms_alloc(total * sizeof *args);
  if (call->callee.kind == MS_REF_CASE) {
    const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
    for (uint32_t i = 0; i < total; i++) {
      const MirTy fty = hl->cx->module->alts.ptr[d->id].cases[call->callee.index].fields[i].ty;
      if (call->args[i].source == MS_ARG_DEFAULT || call->args[i].source == MS_ARG_OMITTED) {
        const MsExpr *def = call->args[i].source == MS_ARG_DEFAULT ? hl_default_expr(hl->cx, hl->facts, t, call, i) : NULL;
        args[i] = hl_emit_default_val(hl, call->args[i].node.module, def, fty);
        continue;
      }
      const HirOperand op = hl_call_arg_op(t, call, i);
      args[i] = hl_coerce_ref(hl, hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, true, NULL), true), fty, true);
    }
    const MirValue made = mir_b_emit(hl->b, MOP_AltNew, args, total, mir_imm_case(d->id, call->callee.index), dst_ty);
    hl_store_place(hl, t->dst, mir_b_ty(hl->b, made) != dst_ty ? hl_apply_conv(hl, t->ast, made, true) : made);
    if (args != stack_args) ms_free(args);
    return true;
  }
  if (call->constructor) {
    const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
    MirValue made = MIR_NONE;
    if (d->kind == MK_VEC) {
      const HirOperand op = hl_call_arg_op(t, call, 0);
      const MirValue lane = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, NULL), false);
      made = mir_b_emit1(hl->b, MOP_VecSplat, lane, mir_imm_none(), dst_ty);
    } else if (hl_array_info(hl->cx, dst_ty, NULL, NULL) && total == 1) {
      made = hl_emit_array_fill_ctor(hl, t, call, dst_ty);
    } else if (hl->cx->module->type_defs.ptr[d->id].c_union) {
      made = hl_emit_c_union_ctor(hl, t, call, dst_ty);
    } else if (hl->cx->module->type_defs.ptr[d->id].bytes || mir_ty_is_list(hl->cx->module, dst_ty, NULL) ||
        mir_ty_is_map_or_set(hl->cx->module, dst_ty)) {
      made = hl_emit_collection_ctor(hl, t, call, dst_ty);
    } else {
      for (uint32_t i = 0; i < total; i++) {
        const MirTy fty = hl->cx->module->type_defs.ptr[d->id].fields[i].ty;
        if (call->args[i].source == MS_ARG_DEFAULT || call->args[i].source == MS_ARG_OMITTED) {
          args[i] = hl_emit_default_arg(hl, t, call, i, fty, args, NULL, NULL);
          continue;
        }
        const HirOperand op = hl_call_arg_op(t, call, i);
        args[i] = hl_coerce_ref(hl, hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, true, NULL), true), fty, true);
      }
      made = mir_b_emit(hl->b, MOP_TypeNew, args, total, mir_imm_type(d->id), dst_ty);
    }
    hl_store_place(hl, t->dst, mir_b_ty(hl->b, made) != dst_ty ? hl_apply_conv(hl, t->ast, made, true) : made);
    if (args != stack_args) ms_free(args);
    return true;
  }
  if (call->callee.kind == MS_REF_NATIVE) {
    const MsSymbolId sym = fn_symbol_at(hl->cx, call->callee.decl);
    if (sym != 0 && hl->cx->program->symbols.ptr[sym].native == MS_NATIVE_EXTERN) {
      hl_emit_plain_extern(hl, t, call, sym, dst_ty);
    } else {
      hl_emit_native_call(hl, t, call, dst_ty);
    }
    if (args != stack_args) ms_free(args);
    return true;
  }
  if (call->callee.kind == MS_REF_OPERATION) {
    MirValue recv = hl_apply_conv(hl, t->args[0].ast, hl_load_operand(hl, t->args[0], false, NULL), false);
    MirTy rty = mir_b_ty(hl->b, recv);
    const MirTyData *rd = mir_ty_data(hl->cx->module, rty);
    if (rd->kind == MK_REF) {
      rty = rd->elem;
      recv = mir_b_load(hl->b, recv, rty);
      rd = mir_ty_data(hl->cx->module, rty);
    } else if (rty == MIR_PTR) {
      MirTy expected = hl_post_conv_mty(hl->cx, hl->facts, hl->subst, hl->hfn, t->args[0], hl->receiver_mty);
      const MirTyData *ed = expected != MIR_NONE ? mir_ty_data(hl->cx->module, expected) : NULL;
      if (ed != NULL && ed->kind == MK_REF) expected = ed->elem;
      if (expected != MIR_NONE && expected != MIR_PTR) {
        rty = expected;
        recv = mir_b_load(hl->b, recv, rty);
        rd = mir_ty_data(hl->cx->module, rty);
      }
    }
    MsName op_name = (t->expr->kind == MS_E_CALL && t->expr->u.call.callee != NULL &&
                      t->expr->u.call.callee->kind == MS_E_MEMBER)
                         ? t->expr->u.call.callee->u.member.name
                         : MS_NAME_EMPTY;
    MsSpan nm = op_name != MS_NAME_EMPTY ? ms_names_span(hl->cx->program->names, op_name) : (MsSpan){0};
    if (ms_span_is_text(nm, MS_INDEX_SET)) {
      (void)ms_names_find(hl->cx->program->names, ms_span_of_text("set"), &op_name);
      nm = ms_span_of_text("set");
    }
    if (total == 1 && ms_span_is_text(nm, "clone") && dst_ty == rty) {
      const MirValue res = mir_needs_drop(hl->cx->module, rty) ? mir_b_clone(hl->b, recv, rty) : recv;
      hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, true) : res);
      if (args != stack_args) ms_free(args);
      return true;
    }
    if (rd->kind == MK_IFACE) {
      const MirIfaceDef *iface = &hl->cx->module->ifaces.ptr[rd->id];
      const uint32_t idx = hl_operation_index(hl->cx, hl->facts, hl->subst, t, call->callee.index);
      const MirTy ret_ty = iface->methods[idx].ret;
      args[0] = recv;
      for (uint32_t i = 1; i < total; i++) {
        if (call->args[i].source == MS_ARG_DEFAULT || call->args[i].source == MS_ARG_OMITTED) {
          const MirTy pty = i - 1 < iface->methods[idx].nparams ? iface->methods[idx].params[i - 1]
                                                                : hl_default_param_mty(hl->cx, hl->facts, hl->subst, call, t, i);
          const MsExpr *def_e = call->args[i].source == MS_ARG_DEFAULT ? hl_default_expr(hl->cx, hl->facts, t, call, i) : NULL;
          args[i] = hl_emit_default_val(hl, call->args[i].node.module, def_e, pty);
          continue;
        }
        const HirOperand op = hl_call_arg_op(t, call, i);
        if ((call->args[i].flags & MS_PARAM_VAR) != 0) {
          args[i] = hl_var_arg_addr(hl, op.place);
        } else {
          const bool owned = (call->args[i].flags & MS_PARAM_MOVE) != 0;
          MirValue av = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, owned, NULL), owned);
          if (i - 1 < iface->methods[idx].nparams) av = hl_coerce_ref(hl, av, iface->methods[idx].params[i - 1], owned);
          args[i] = av;
        }
      }
      const bool dst_is_ref = dst_ty != MIR_NONE && mir_ty_data(hl->cx->module, dst_ty)->kind == MK_REF;
      if ((dst_is_ref || dst_ty == MIR_PTR) && !hl_check_place_ref_view(hl, t, dst_ty)) { if (args != stack_args) ms_free(args); return false; }
      MirValue res = MIR_NONE;
      if (ret_ty == MIR_PTR && dst_ty != MIR_PTR && !dst_is_ref) {
        MirTy given[16], *gtys = total <= 16 ? given : ms_alloc(total * sizeof *gtys);
        for (uint32_t i = 0; i < total; i++) gtys[i] = mir_b_ty(hl->b, args[i]);
        const MsPlaceResult place = ms_own_call_place(hl->cx->program, hl->facts, t->expr);
        const uint32_t reader =
            lower_operation_reader(hl->cx, rty, idx, place == MS_PLACE_NULLABLE, gtys, total, dst_ty);
        if (gtys != given) ms_free(gtys);
        if (reader == MIR_NONE) { if (args != stack_args) ms_free(args); return false; }
        res = mir_b_call(hl->b, reader, args, total);
      } else {
        res = mir_b_emit(hl->b, MOP_Call, args, total, (MirImm){.tag = MI_METHOD, .a = rd->id, .b = idx}, ret_ty);
      }
      hl_emit_unwind_check(hl);
      if (ret_ty != MIR_VOID && dst_ty != MIR_VOID) {
        if (dst_is_ref && mir_b_ty(hl->b, res) == MIR_PTR) {
          hl_store_place(hl, t->dst, mir_b_emit1(hl->b, MOP_Conv, res, mir_imm_none(), dst_ty));
        } else {
          const bool ret_view = (ret_ty == MIR_PTR && dst_ty != MIR_PTR) || iface->methods[idx].ret_borrowed;
          const bool recv_moves = t->nargs > 0 &&
              (t->args[0].mode == HIR_MOVE || ms_facts_use(hl->facts, t->args[0].ast) == MS_USE_MOVE ||
               ms_facts_use(hl->facts, t->ast) == MS_USE_MOVE);
          if (ret_view && recv_moves && t->args[0].place < hl->hfn->places.len &&
              hl->hfn->places.ptr[t->args[0].place].proj_len == 0 && hl->res_live != NULL &&
              hl->res_live[hl->hfn->places.ptr[t->args[0].place].root] != MIR_NONE) {
            mir_b_store(hl->b, hl->res_live[hl->hfn->places.ptr[t->args[0].place].root], mir_b_bconst(hl->b, false));
          }
          const bool recv_temp = t->nargs > 0 && t->args[0].place < hl->hfn->places.len &&
                                 hl->hfn->places.ptr[t->args[0].place].proj_len == 0 &&
                                 (hl->hfn->locals.ptr[hl->hfn->places.ptr[t->args[0].place].root].flags & HIR_LF_TEMP) != 0;
          bool is_view = ret_view && !recv_temp && !recv_moves;
          if (mir_b_ty(hl->b, res) != dst_ty && lower_result_def(hl->cx->module, mir_b_ty(hl->b, res), NULL) &&
              lower_result_def(hl->cx->module, dst_ty, NULL)) {
            res = hl_convert_result_alt(hl, res, dst_ty);
            is_view = false;
          } else if (ret_view && !is_view && !recv_moves && mir_needs_drop(hl->cx->module, dst_ty)) {
            res = mir_b_clone(hl->b, res, dst_ty);
          }
          hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, !is_view) : res);
          if (is_view && t->dst < hl->hfn->places.len && hl->hfn->places.ptr[t->dst].proj_len == 0 && hl->borrowed_local != NULL) {
            hl->borrowed_local[hl->hfn->places.ptr[t->dst].root] = 1;
          }
        }
      }
      if (args != stack_args) ms_free(args);
      return true;
    }
    if (total == 1 && ms_span_is_text(nm, "hash") && dst_ty == MIR_INT) {
      const MsTy checked = lower_source_type(hl->cx, rty);
      const uint32_t hm = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(hl->cx, checked, MS_PROPERTY_HASHABLE);
      MirValue res = MIR_NONE;
      if (hm != MIR_NONE && hl->b->func.name != hl->cx->module->funcs.ptr[hm].name) {
        res = mir_b_call1(hl->b, hm, recv);
      } else {
        const MirValue desc = mir_b_type_desc(hl->b, rty);
        const MirValue slot = mir_b_slot(hl->b, rty);
        mir_b_store(hl->b, slot, recv);
        static const MirParam hp[] = {{MIR_PTR, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
        const MirValue ha[2] = {desc, slot};
        res = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_slot_hash", hp, 2, MIR_INT, false), ha, 2);
      }
      hl_emit_unwind_check(hl);
      hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, true) : res);
      if (args != stack_args) ms_free(args);
      return true;
    }
    if (total == 2 && ms_span_is_text(nm, "compare") && dst_ty == MIR_INT &&
        (hl_ty_is_int_or_bool(hl->cx->module, rty) || hl_ty_is_float(rty) || rty == MIR_STR)) {
      MirValue rv = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], false, NULL), false);
      const MirTyData *rvd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, rv));
      if (rvd != NULL && rvd->kind == MK_REF) rv = mir_b_load(hl->b, rv, rvd->elem);
      MirValue res = MIR_NONE;
      if (rty == MIR_STR) {
        static const MirParam sp[] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
        const MirValue sa[2] = {recv, rv};
        res = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_compare", sp, 2, MIR_INT, true), sa, 2);
      } else if (hl_ty_is_float(rty)) {
        const MirValue lt = mir_b_emit2(hl->b, MOP_FCmp, recv, rv, mir_imm_cc(MCC_LT), MIR_BOOL);
        const MirValue gt = mir_b_emit2(hl->b, MOP_FCmp, recv, rv, mir_imm_cc(MCC_GT), MIR_BOOL);
        const MirValue lnan = mir_b_emit2(hl->b, MOP_FCmp, recv, recv, mir_imm_cc(MCC_NE), MIR_BOOL);
        const MirValue rnan = mir_b_emit2(hl->b, MOP_FCmp, rv, rv, mir_imm_cc(MCC_NE), MIR_BOOL);
        const MirValue a = mir_b_select(hl->b, gt, mir_b_iconst(hl->b, 1),
                                        mir_b_select(hl->b, lt, mir_b_iconst(hl->b, -1), mir_b_iconst(hl->b, 0)));
        const MirValue b = mir_b_binop(hl->b, MOP_ISub,
                                       mir_b_select(hl->b, lnan, mir_b_iconst(hl->b, 1), mir_b_iconst(hl->b, 0)),
                                       mir_b_select(hl->b, rnan, mir_b_iconst(hl->b, 1), mir_b_iconst(hl->b, 0)));
        res = mir_b_binop(hl->b, MOP_IAdd, a, b);
      } else {
        const bool uns = hl_ty_is_unsigned(hl->cx->module, rty);
        const MirValue lt = mir_b_emit2(hl->b, MOP_ICmp, recv, rv, mir_imm_cc(uns ? MCC_ULT : MCC_LT), MIR_BOOL);
        const MirValue gt = mir_b_emit2(hl->b, MOP_ICmp, recv, rv, mir_imm_cc(uns ? MCC_UGT : MCC_GT), MIR_BOOL);
        res = mir_b_select(hl->b, lt, mir_b_iconst(hl->b, -1),
                           mir_b_select(hl->b, gt, mir_b_iconst(hl->b, 1), mir_b_iconst(hl->b, 0)));
      }
      hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, true) : res);
      if (args != stack_args) ms_free(args);
      return true;
    }
    if (total == 2 && ms_span_is_text(nm, "equals") && dst_ty == MIR_BOOL) {
      MirValue lv = recv;
      MirTy lty = rty;
      MirValue rv = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], false, NULL), false);
      const MirTy rvty = mir_b_ty(hl->b, rv);
      const MirTyData *rvd = mir_ty_data(hl->cx->module, rvty);
      if (rvd != NULL && rvd->kind == MK_REF) rv = mir_b_load(hl->b, rv, rvd->elem);
      MirValue res = MIR_NONE;
      if (lty == MIR_STR) {
        static const MirParam sp[] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
        const MirValue sa[2] = {lv, rv};
        res = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_eq", sp, 2, MIR_BOOL, false), sa, 2);
      } else if (hl_ty_is_float(lty)) {
        res = mir_b_emit2(hl->b, MOP_FCmp, lv, rv, mir_imm_cc(MCC_EQ), MIR_BOOL);
      } else if (hl_ty_is_int_or_bool(hl->cx->module, lty) || lty == MIR_PTR) {
        res = mir_b_emit2(hl->b, MOP_ICmp, lv, rv, mir_imm_cc(MCC_EQ), MIR_BOOL);
      } else {
        const MsTy checked = lower_source_type(hl->cx, lty);
        const uint32_t eqm = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(hl->cx, checked, MS_PROPERTY_EQUAL);
        if (eqm != MIR_NONE && hl->b->func.name != hl->cx->module->funcs.ptr[eqm].name) {
          const MirValue ea[2] = {lv, rv};
          res = mir_b_call(hl->b, eqm, ea, 2);
        } else {
          const MirValue desc = mir_b_type_desc(hl->b, lty);
          const MirValue ls = mir_b_slot(hl->b, lty), rs = mir_b_slot(hl->b, lty);
          mir_b_store(hl->b, ls, lv);
          mir_b_store(hl->b, rs, rv);
          static const MirParam ep[] = {{MIR_PTR, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
          const MirValue ea[3] = {desc, ls, rs};
          res = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_slot_eq", ep, 3, MIR_BOOL, false), ea, 3);
        }
      }
      hl_emit_unwind_check(hl);
      hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, true) : res);
      if (args != stack_args) ms_free(args);
      return true;
    }
  }
  if (t->value.place != HIR_NO_PLACE) {
    if (hl_cfn_call_supported(hl->cx, hl->facts, hl->subst, t)) {
      if (args != stack_args) ms_free(args);
      return hl_emit_cfn_call(hl, t, dst_ty);
    }
    MirTy cty = hl_post_conv_mty(hl->cx, hl->facts, hl->subst, hl->hfn, t->value, hl->receiver_mty);
    const MirTyData *cd = cty != MIR_NONE ? mir_ty_data(hl->cx->module, cty) : NULL;
    if (cd != NULL && cd->kind == MK_REF) { cty = cd->elem; cd = mir_ty_data(hl->cx->module, cty); }
    if (cd != NULL && cd->kind == MK_FN) {
      MirValue fn_val = hl_apply_conv(hl, t->value.ast, hl_load_operand(hl, t->value, false, NULL), false);
      const MirTy fvt = mir_b_ty(hl->b, fn_val);
      const MirTyData *fvd = mir_ty_data(hl->cx->module, fvt);
      if (fvd != NULL && fvd->kind == MK_REF) fn_val = mir_b_load(hl->b, fn_val, fvd->elem);
      const MirTyData *fd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, fn_val));
      MirValue fstack[17], *fargs = total + 1 <= 17 ? fstack : ms_alloc((total + 1) * sizeof *fargs);
      MirValue bslots[16];
      MirTy btys[16];
      uint32_t nbox = 0;
      fargs[0] = fn_val;
      for (uint32_t i = 0; i < total; i++) {
        if (call->args[i].source != MS_ARG_WRITTEN) {
          fargs[i + 1] = mir_b_opt_none(hl->b, fd->args[i]);
          continue;
        }
        const HirOperand op = hl_call_arg_op(t, call, i);
        if (mir_param_is_var(fd->owned, i)) {
          MirValue bs = MIR_NONE;
          MirTy bt = MIR_VOID;
          fargs[i + 1] = hl_var_arg_pass(hl, op, &bs, &bt);
          if (bs != MIR_NONE && nbox < 16) { bslots[nbox] = bs; btys[nbox++] = bt; }
        } else {
          const bool owned = mir_owns(fd->owned, i);
          MirValue av = hl_coerce_ref(hl, hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, owned, NULL), owned),
                                      fd->args[i], owned);
          const MirTyData *ad = mir_ty_data(hl->cx->module, fd->args[i]);
          if (ad != NULL && ad->is_opt && mir_b_ty(hl->b, av) != fd->args[i]) {
            av = hl_coerce_ref(hl, av, ad->elem, owned);
            av = owned ? mir_b_opt_some(hl->b, av, fd->args[i]) : mir_b_opt_view(hl->b, av, fd->args[i]);
          }
          fargs[i + 1] = av;
        }
      }
    const MirValue res = mir_b_emit(hl->b, MOP_Call, fargs, total + 1, (MirImm){0}, fd->elem);
    hl_var_arg_cleanup(hl, bslots, btys, nbox);
    hl_emit_unwind_check(hl);
    if (fd->elem != MIR_VOID && dst_ty != MIR_VOID) hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, true) : res);
    if (fargs != fstack) ms_free(fargs);
      if (args != stack_args) ms_free(args);
      return true;
    }
  }
  uint32_t callee = MIR_NONE;
  bool mutating_recv = false;
  const bool dst_is_ref = dst_ty != MIR_NONE && mir_ty_data(hl->cx->module, dst_ty)->kind == MK_REF;
  if ((dst_is_ref || dst_ty == MIR_PTR) && !hl_check_place_ref_view(hl, t, dst_ty)) { if (args != stack_args) ms_free(args); return false; }
  const bool want_place = (dst_ty == MIR_PTR || dst_is_ref) && ms_own_declared_view_result(hl->cx->program, &call->callee);
  if (call->callee.kind == MS_REF_METHOD) {
    const MsMethodEntry *entry = ms_check_method_at(hl->cx->program, call->callee.decl.module, call->callee.decl.node);
    mutating_recv = entry->source->mutating;
    bool is_empty = false;
    if (entry->source->func.external && hl_is_len_or_empty_method(hl->cx->program, entry, &is_empty)) {
      hl_emit_len_or_empty(hl, t, dst_ty, is_empty);
      if (args != stack_args) ms_free(args);
      return true;
    }
    MsTy raw_recv = ms_facts_type(hl->facts, t->args[0].ast);
    for (size_t ci = 0; ci < hl->facts->conversions.len; ci++) {
      const MsConversion *c = &hl->facts->conversions.ptr[ci];
      if (c->node == t->args[0].ast &&
          (c->kind == MS_CONV_NARROW || c->kind == MS_CONV_DEREF || c->kind == MS_CONV_SHARED_BORROW)) {
        raw_recv = c->to;
      }
    }
    const MsTy recv_ms = ms_ty_subst(&hl->cx->program->types, raw_recv, hl->subst->vars, hl->subst->args, hl->subst->count);
    const MsTy inst_ty = ms_ty_subst(&hl->cx->program->types, call->callee_ty, hl->subst->vars, hl->subst->args, hl->subst->count);
    callee = lower_method_function(hl->cx, entry, recv_ms, NULL, 0, inst_ty, want_place);
  } else if (call->callee.kind == MS_REF_OPERATION) {
    MsName op_name = t->expr->u.call.callee->u.member.name;
    if (ms_span_is_text(ms_names_span(hl->cx->program->names, op_name), MS_INDEX_SET)) {
      (void)ms_names_find(hl->cx->program->names, ms_span_of_text("set"), &op_name);
    }
    MsTy raw_recv = ms_facts_type(hl->facts, t->args[0].ast);
    for (size_t ci = 0; ci < hl->facts->conversions.len; ci++) {
      const MsConversion *c = &hl->facts->conversions.ptr[ci];
      if (c->node == t->args[0].ast && (c->kind == MS_CONV_NARROW || c->kind == MS_CONV_DEREF)) raw_recv = c->to;
    }
    MsTy recv_ms = ms_ty_subst(&hl->cx->program->types, raw_recv, hl->subst->vars, hl->subst->args, hl->subst->count);
    if (ms_ty_is(&hl->cx->program->types, recv_ms, MS_BUILTIN_Ref) && ms_ty_arg_count(&hl->cx->program->types, recv_ms) > 0) {
      recv_ms = ms_ty_args(&hl->cx->program->types, recv_ms)[0];
    }
    const MsTy inst_ty = ms_ty_subst(&hl->cx->program->types, call->callee_ty, hl->subst->vars, hl->subst->args, hl->subst->count);
    callee = lower_operation_method(hl->cx, recv_ms, op_name, NULL, 0, inst_ty, want_place);
    if (callee == MIR_NONE) {
      hl_emit_native_call(hl, t, call, dst_ty);
      if (args != stack_args) ms_free(args);
      return true;
    }
    if (hl->cx->module->funcs.ptr[callee].nparams > 0 &&
        hl->cx->module->funcs.ptr[callee].params[0].ty == MIR_PTR) {
      mutating_recv = true;
    }
  } else if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(hl->cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? hl->cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_FN && decl->u.fn.external) {
      hl_emit_plain_extern(hl, t, call, sym, dst_ty);
      if (args != stack_args) ms_free(args);
      return true;
    }
    if (decl != NULL && decl->kind == MS_D_FN && (decl->u.fn.deferred || decl->u.fn.bodiless)) {
      const MsSpan nm = ms_names_span(hl->cx->program->names, hl->cx->program->symbols.ptr[sym].name);
      if (ms_span_is_text(nm, "panic")) {
        const HirOperand op = hl_call_arg_op(t, call, 0);
        const MirValue msg = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, NULL), false);
        const MirTy stys[1] = {MIR_STR};
        (void)mir_b_call_rt(hl->b, mir_extern_get(hl->cx->module, ms_span_of_text("msrt_panic"), stys, 1, MIR_VOID, false,
                                                  MR_POSTS_FAULT),
                            &msg, 1);
        hl_emit_unwind_exit(hl);
        *diverged = true;
        if (args != stack_args) ms_free(args);
        return true;
      }
      if (hl_is_raw_buf_fn(hl->cx, sym)) { hl_emit_raw_buf(hl, t, call, sym, dst_ty); if (args != stack_args) ms_free(args); return true; }
      if (hl_is_c_fn(hl->cx, sym)) { hl_emit_c_fn(hl, t, call, sym, dst_ty); if (args != stack_args) ms_free(args); return true; }
      if (ms_span_is_text(nm, "map_from_entries") && t->nargs == 1 && mir_ty_is_map(hl->cx->module, dst_ty, NULL, NULL)) {
        const HirOperand op = hl_call_arg_op(t, call, 0);
        const MirValue entries = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, NULL), false);
        hl_store_place(hl, t->dst, hl_emit_map_from_entries(hl, entries, dst_ty));
        if (args != stack_args) ms_free(args);
        return true;
      }
    }
    LowerTarget target = lower_symbol_target(hl->cx, sym);
    target.place = want_place;
    callee = lower_instance(hl->cx, &target, call->type_args, call->type_arg_count, hl->subst);
  }
  if (callee == MIR_NONE) {
    if (args != stack_args) ms_free(args);
    return false;
  }
  const MirFunc *cf = &hl->cx->module->funcs.ptr[callee];
  if (cf->nparams != total) {
    if (args != stack_args) ms_free(args);
    return false;
  }
  MirValue dbslots[16], conv_drops[16];
  MirTy dbtys[16];
  uint32_t dnbox = 0, nconv_drops = 0;
  for (uint32_t i = 0; i < total; i++) {
    cf = &hl->cx->module->funcs.ptr[callee];
    if (call->args[i].source == MS_ARG_DEFAULT || call->args[i].source == MS_ARG_OMITTED) {
      MirValue err_res = MIR_NONE; MirTy err_rty = MIR_NONE;
      MirValue dv = hl_emit_default_arg(hl, t, call, i, cf->params[i].ty, args, &err_res, &err_rty);
      cf = &hl->cx->module->funcs.ptr[callee];
      if (err_rty != MIR_NONE) {
        dv = hl_emit_fallible_default_unwrap(hl, t, cf, i, dst_ty, err_res, err_rty, args, dbslots, dbtys, dnbox);
      }
      if (cf->params[i].mode != MM_MOVE && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, dv)) && nconv_drops < 16) {
        conv_drops[nconv_drops++] = dv;
      }
      args[i] = dv;
      continue;
    }
    const HirOperand op = hl_call_arg_op(t, call, i);
    const bool is_var = (call->args[i].flags & MS_PARAM_VAR) != 0 || (i == 0 && mutating_recv);
    if (is_var) {
      MirValue bs = MIR_NONE;
      MirTy bt = MIR_VOID;
      const MirValue va = hl_var_arg_pass(hl, op, &bs, &bt);
      if (va == MIR_NONE) { if (args != stack_args) ms_free(args); return false; }
      if (bs != MIR_NONE && dnbox < 16) { dbslots[dnbox] = bs; dbtys[dnbox++] = bt; }
      args[i] = va;
      continue;
    }
    const bool want_owned = cf->params[i].mode == MM_MOVE;
    MirTy arg_ty = MIR_VOID;
    const MirValue raw = hl_load_operand(hl, op, want_owned, &arg_ty);
    MirValue val = hl_apply_conv(hl, op.ast, raw, want_owned);
    cf = &hl->cx->module->funcs.ptr[callee];
    const MirTy vty = mir_b_ty(hl->b, val);
    const MirTyData *vd = mir_ty_data(hl->cx->module, vty);
    if (!want_owned && val != raw && vd != NULL && nconv_drops < 16 &&
        ((vd->kind == MK_FN && ms_facts_conversion_of(hl->facts, op.ast, MS_CONV_FUNCTION_VALUE) != NULL) ||
         vd->kind == MK_IFACE)) {
      conv_drops[nconv_drops++] = val;
    }
    if (vd != NULL && vd->kind == MK_REF && cf->params[i].ty == vd->elem) {
      val = mir_b_load(hl->b, val, vd->elem);
      if (want_owned && mir_needs_drop(hl->cx->module, vd->elem)) val = mir_b_clone(hl->b, val, vd->elem);
    } else if (cf->params[i].ty == MIR_PTR && vd != NULL && vd->kind == MK_REF) {
      val = mir_b_emit1(hl->b, MOP_Conv, val, mir_imm_none(), MIR_PTR);
    } else if (cf->params[i].ty == MIR_PTR && vty != MIR_PTR) {
      const MirValue va = hl_var_arg_addr(hl, op.place);
      if (va != MIR_NONE) {
        val = va;
      } else {
        const MirValue tmp = mir_b_slot(hl->b, vty);
        mir_b_store(hl->b, tmp, val);
        val = tmp;
      }
    } else if (vty == MIR_PTR && cf->params[i].ty != MIR_PTR) {
      val = mir_b_load(hl->b, val, cf->params[i].ty);
      if (want_owned && mir_needs_drop(hl->cx->module, cf->params[i].ty)) val = mir_b_clone(hl->b, val, cf->params[i].ty);
    }
    args[i] = val;
  }
  cf = &hl->cx->module->funcs.ptr[callee];
  const MirTyData *cd = call->callee.kind == MS_REF_METHOD && total == 1 && dst_ty == mir_b_ty(hl->b, args[0])
                            ? mir_ty_data(hl->cx->module, dst_ty)
                            : NULL;
  if (cd != NULL && cd->kind == MK_TYPE && hl->cx->module->type_defs.ptr[cd->id].clone_fn1 == callee + 1 &&
      hl->b->func.name != cf->name) {
    hl_store_place(hl, t->dst, mir_b_clone(hl->b, args[0], dst_ty));
    if (args != stack_args) ms_free(args);
    return true;
  }
  MirValue res = mir_b_call(hl->b, callee, args, total);
  for (uint32_t i = 0; i < nconv_drops; i++) mir_b_drop(hl->b, conv_drops[i]);
  hl_var_arg_cleanup(hl, dbslots, dbtys, dnbox);
  hl_emit_unwind_check(hl);
  if (dst_ty != MIR_VOID) {
    const bool recv_moves = t->nargs > 0 &&
        (t->args[0].mode == HIR_MOVE || ms_facts_use(hl->facts, t->args[0].ast) == MS_USE_MOVE ||
         ms_facts_use(hl->facts, t->ast) == MS_USE_MOVE);
    const bool recv_temp = t->nargs > 0 && t->args[0].place < hl->hfn->places.len &&
                           hl->hfn->places.ptr[t->args[0].place].proj_len == 0 &&
                           (hl->hfn->locals.ptr[hl->hfn->places.ptr[t->args[0].place].root].flags & HIR_LF_TEMP) != 0;
    const bool ret_is_borrowed =
        cf->ret_borrowed ||
        (!lower_ty_is_view(hl->cx->module, cf->ret) &&
         ms_own_declared_view_result(hl->cx->program, &call->callee) && !mir_ty_is_list(hl->cx->module, cf->ret, NULL));
    const HirLocal droot = t->dst < hl->hfn->places.len && hl->hfn->places.ptr[t->dst].proj_len == 0 ? hl->hfn->places.ptr[t->dst].root : HIR_NO_LOCAL;
    const bool dst_temp = droot != HIR_NO_LOCAL && (hl->hfn->locals.ptr[droot].flags & HIR_LF_TEMP) != 0;
    const bool dst_res = droot != HIR_NO_LOCAL && hl->res_live != NULL && hl->res_live[droot] != MIR_NONE;
    bool is_view = ret_is_borrowed && ((!recv_moves && (!recv_temp || dst_temp)) || (!mir_needs_drop(hl->cx->module, cf->ret) && !dst_res));
    bool promoted_hold = false;
    if (ret_is_borrowed && mir_needs_drop(hl->cx->module, cf->ret) && !lower_ty_is_view(hl->cx->module, cf->ret)) {
      uint32_t hold_k = UINT32_MAX, hold_n = 0;
      for (uint32_t i = 0; i < total && i < call->arg_count; i++) {
        if ((call->args[i].flags & MS_PARAM_HOLD) != 0 && (call->args[i].flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) == 0) { hold_k = i; hold_n++; }
      }
      const MsTy ret_ms = lower_source_type(hl->cx, cf->ret);
      const MsDef *rdef = ret_ms != MS_TY_NONE ? ms_check_def_of(hl->cx->program, ret_ms) : NULL;
      bool self_rec = false;
      for (uint32_t fi = 0; rdef != NULL && fi < rdef->fields.len; fi++)
        if (hir_ty_references_def(hl->cx->program, rdef->fields.ptr[fi].ty, rdef)) self_rec = true;
      if (!self_rec && hold_n == 1 && hold_k < total && mir_b_ty(hl->b, args[hold_k]) == cf->ret) {
        const HirOperand hop = hl_call_arg_op(t, call, hold_k);
        if (hop.place < hl->hfn->places.len && hl->hfn->places.ptr[hop.place].proj_len == 0) {
          const HirLocal hroot = hl->hfn->places.ptr[hop.place].root;
          if (hl->hfn->locals.ptr[hroot].name == 0 && (hl->hfn->locals.ptr[hroot].flags & (HIR_LF_ALIAS | HIR_LF_PARAM)) == 0 &&
              (hl->borrowed_local == NULL || hl->borrowed_local[hroot] == 0)) {
            res = mir_b_move_out(hl->b, res, cf->ret);
            mir_b_forget(hl->b, args[hold_k]);
            if (hl->borrowed_local != NULL) hl->borrowed_local[hroot] = 1;
            if (hl->res_live != NULL && hl->res_live[hroot] != MIR_NONE) mir_b_store(hl->b, hl->res_live[hroot], mir_b_bconst(hl->b, false));
            is_view = false;
            promoted_hold = true;
          }
        }
      }
    }
    if (ret_is_borrowed && recv_moves && t->args[0].place < hl->hfn->places.len &&
        hl->hfn->places.ptr[t->args[0].place].proj_len == 0 && hl->res_live != NULL &&
        hl->res_live[hl->hfn->places.ptr[t->args[0].place].root] != MIR_NONE) {
      mir_b_store(hl->b, hl->res_live[hl->hfn->places.ptr[t->args[0].place].root], mir_b_bconst(hl->b, false));
    }
    uint32_t res_alt = 0;
    const MsMethodEntry *rme =
        ret_is_borrowed && total >= 1 && t->args[0].mode == HIR_MOVE && call->callee.kind == MS_REF_METHOD &&
                lower_result_def(hl->cx->module, mir_b_ty(hl->b, args[0]), &res_alt)
            ? ms_check_method_at(hl->cx->program, call->callee.decl.module, call->callee.decl.node)
            : NULL;
    const MsSpan rmn = rme != NULL && rme->source != NULL ? ms_names_span(hl->cx->program->names, rme->source->func.name)
                                                          : ms_span_of_text("");
    if (ms_span_is_text(rmn, "get") || ms_span_is_text(rmn, "err")) {
      const uint32_t k = ms_span_is_text(rmn, "err") ? 1u : 0u;
      res = mir_b_alt_take(hl->b, args[0], res_alt, k, 0, cf->ret);
      mir_b_alt_release(hl->b, args[0], res_alt, k, 1u);
      is_view = false;
    } else if (!is_view && !promoted_hold && ret_is_borrowed && mir_needs_drop(hl->cx->module, cf->ret)) {
      res = mir_b_clone(hl->b, res, cf->ret);
    }
    if (dst_is_ref && mir_b_ty(hl->b, res) == MIR_PTR) {
      hl_store_place(hl, t->dst, mir_b_emit1(hl->b, MOP_Conv, res, mir_imm_none(), dst_ty));
    } else {
      hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, !is_view) : res);
    }
    if (is_view && droot != HIR_NO_LOCAL && hl->borrowed_local != NULL) {
      hl->borrowed_local[droot] = recv_temp ? 2 : 1;
      if (hl->res_live != NULL && hl->res_live[droot] != MIR_NONE) {
        mir_b_store(hl->b, hl->res_live[droot], mir_b_bconst(hl->b, false));
      }
    }
  }
  if (args != stack_args) ms_free(args);
  return true;
}
