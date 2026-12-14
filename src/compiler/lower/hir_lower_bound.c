/* compiler/lower/hir_lower_bound.c: HIR lowering for function values, bound methods, and type-set member fields. */
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

/* Resolve a member field by name on a concrete record type (used in type-set methods like `fn Length.double()`). */
uint32_t hl_member_field_index(const Lower *cx, MirTy base_ty, MsName field_name) {
  const MirTyData *d = base_ty != MIR_NONE ? mir_ty_data(cx->module, base_ty) : NULL;
  if (d != NULL && d->kind == MK_REF) d = mir_ty_data(cx->module, d->elem);
  if (d != NULL && d->is_opt) d = mir_ty_data(cx->module, d->elem);
  if (d == NULL || d->kind != MK_TYPE) return UINT32_MAX;
  const MirTypeDef *td = &cx->module->type_defs.ptr[d->id];
  if (td->c_union) return UINT32_MAX;
  const MsSpan want = ms_names_span(cx->program->names, field_name);
  for (uint32_t i = 0; i < td->nfields; i++) {
    if (ms_span_equal(ms_names_span(&cx->module->names, td->fields[i].name), want)) return i;
  }
  return UINT32_MAX;
}

static bool hl_lifted_param_ok(Lower *cx, MirTy closure_arg_ty, MirTy target_ty, uint32_t def_mod,
                               const MsExpr *def_expr) {
  if (closure_arg_ty == target_ty) return true;
  const MirTyData *ad = closure_arg_ty != MIR_NONE ? mir_ty_data(cx->module, closure_arg_ty) : NULL;
  if (ad == NULL || !ad->is_opt || ad->elem != target_ty) return false;
  return hl_default_val_supported(cx, def_mod, def_expr, target_ty);
}

/* Unlift a defaulted parameter `Opt[T]` in a forwarding/bound-method thunk back to `T`. */
static MirValue hl_unlift_opt_arg(Lower *cx, MirBuilder *b, MirValue arg, MirTy want_ty, MirMode want_mode,
                                  uint32_t def_mod, const MsExpr *def_expr) {
  if (mir_b_ty(b, arg) == want_ty) return arg;
  const LowerPick pk = lower_pick_begin(b, mir_b_opt_is_some(b, arg), want_ty, want_mode);
  const MirValue some_v = want_mode == MM_MOVE ? mir_b_opt_unbox(b, arg, want_ty) : mir_b_opt_get(b, arg, want_ty);
  lower_pick_else(b, &pk, some_v);
  const LowerSubst empty_subst = {0};
  HirLowerCtx mini = {.cx = cx,
                      .facts = def_mod < cx->program->modules.len ? &cx->program->modules.ptr[def_mod].facts : NULL,
                      .subst = &empty_subst,
                      .b = b,
                      .unwind_bb = MIR_NONE};
  MirValue def_v = hl_emit_default_val(&mini, def_mod, def_expr, want_ty);
  if (want_ty == MIR_STR && want_mode == MM_MOVE) def_v = mir_b_clone(b, def_v, MIR_STR);
  return lower_pick_end(b, &pk, def_v);
}

static bool hl_resolve_fn_val_callee(Lower *cx, const MsFacts *facts, const LowerSubst *subst, MsNode ast,
                                     MsSymbolId id, uint32_t *callee_out) {
  const LowerTarget target = lower_symbol_target(cx, id);
  MsTy bound[16] = {0};
  if (target.nvariables != 0) {
    if (target.nvariables > 16) return false;
    const MsTy raw = ms_facts_type(facts, ast);
    const MsTy checked = raw != MS_TY_NONE
                             ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count)
                             : MS_TY_NONE;
    if (checked == MS_TY_NONE ||
        !ms_check_unify(&cx->program->types, target.ty, checked, target.variables, target.nvariables, bound)) {
      return false;
    }
  }
  const uint32_t callee = lower_instance(cx, &target, target.nvariables != 0 ? bound : NULL, target.nvariables, subst);
  if (callee == MIR_NONE) return false;
  if (callee_out != NULL) *callee_out = callee;
  return true;
}

bool hl_fn_val_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirRvalue *rv,
                         const MsRef *ref, MirTy dst_ty) {
  if (dst_ty == MIR_VOID) return true;
  const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
  if (d == NULL || d->kind != MK_FN) return false;
  const MsSymbolId id = fn_symbol_at(cx, ref->decl);
  if (id == 0) return false;
  const MsSymbol *named = &cx->program->symbols.ptr[id];
  if (named->native == MS_NATIVE_EXTERN) {
    return ms_check_is_user_module(cx->program, named->module);
  }
  if (named->native != MS_NATIVE_SOURCE || named->decl == NULL || named->decl->kind != MS_D_FN ||
      named->decl->u.fn.bodiless || named->decl->u.fn.body.len == 0 || named->decl->u.fn.params.len != d->nargs) {
    return false;
  }
  uint32_t callee = MIR_NONE;
  if (!hl_resolve_fn_val_callee(cx, facts, subst, rv->ref_id, id, &callee)) return false;
  const MirFunc *cf = &cx->module->funcs.ptr[callee];
  if (cf->nparams != d->nargs || cf->ret != d->elem) return false;
  for (uint32_t i = 0; i < d->nargs; i++) {
    const MsParam *p = i < named->decl->u.fn.params.len ? named->decl->u.fn.params.ptr[i] : NULL;
    if (!hl_lifted_param_ok(cx, d->args[i], cf->params[i].ty, named->module, p != NULL ? p->def : NULL)) return false;
  }
  return true;
}

MirValue hl_emit_fn_val(HirLowerCtx *hl, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty) {
  if (dst_ty == MIR_VOID) return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
  Lower *cx = hl->cx;
  const MirTyData *d = mir_ty_data(cx->module, dst_ty);
  const MsSymbolId id = fn_symbol_at(cx, ref->decl);
  const MsSymbol *named = &cx->program->symbols.ptr[id];
  const uint32_t slot = lower_closure_func(cx, dst_ty, NULL, 0);
  const MirFunc stub = cx->module->funcs.ptr[slot];
  MirBuilder b;
  mir_b_init(&b, cx->module, stub.name, stub.params, stub.nparams, stub.ret);
  b.func.loc.file = lower_file(cx, named->module);
  b.func.ret_borrowed = stub.ret_borrowed;
  MirValue stack_p[17];
  MirValue *pvals = stub.nparams <= 17 ? stack_p : ms_alloc(stub.nparams * sizeof *pvals);
  mir_b_params(&b, pvals, stub.nparams);

  MirValue res = MIR_NONE;
  if (named->native == MS_NATIVE_EXTERN) {
    const uint32_t argc = stub.nparams - 1;
    MirParam *mp = argc == 0 ? NULL : MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, argc);
    for (uint32_t i = 0; i < argc; i++) mp[i] = (MirParam){stub.params[i + 1].ty, (uint8_t)MM_BORROW};
    const MsName sname = mir_name(cx->module, ms_names_span(cx->program->names, named->name));
    const MsSpan ss = ms_names_span(&cx->module->names, sname);
    const MirExtern ext = {.name = sname,
                           .params = mp,
                           .nparams = argc,
                           .ret = stub.ret,
                           .c_abi = !ms_span_starts_with_text(ss, "msrt_") && !ms_span_starts_with_text(ss, "msstd_")};
    res = mir_b_call_rt(&b, mir_extern_intern(cx->module, &ext), pvals + 1, argc);
  } else {
    uint32_t callee = MIR_NONE;
    (void)hl_resolve_fn_val_callee(cx, hl->facts, hl->subst, rv->ref_id, id, &callee);
    const MirFunc *cf = &cx->module->funcs.ptr[callee];
    b.func.display = cf->display;
    MirValue stack_a[16];
    MirValue *args = d->nargs <= 16 ? stack_a : ms_alloc((d->nargs + 1u) * sizeof *args);
    for (uint32_t i = 0; i < d->nargs; i++) {
      const MsParam *p = i < named->decl->u.fn.params.len ? named->decl->u.fn.params.ptr[i] : NULL;
      args[i] = hl_unlift_opt_arg(cx, &b, pvals[i + 1], cf->params[i].ty, (MirMode)cf->params[i].mode, named->module,
                                  p != NULL ? p->def : NULL);
    }
    res = mir_b_call(&b, callee, args, d->nargs);
    if (res != MIR_NONE && cf->ret_borrowed && !stub.ret_borrowed && mir_needs_drop(cx->module, stub.ret)) {
      res = mir_b_clone(&b, res, stub.ret);
    }
    if (args != stack_a) ms_free(args);
  }
  if (stub.ret == MIR_VOID) mir_b_ret(&b, MIR_NONE);
  else mir_b_ret(&b, res);
  if (pvals != stack_p) ms_free(pvals);
  (void)lower_install_built(cx, slot, &b, true, MFK_CLOSURE, ML_INTERNAL);
  return mir_b_emit0(hl->b, MOP_ClosureNew, mir_imm_func(slot), dst_ty);
}

static bool hl_bound_is_len_or_empty(Lower *cx, const MsExpr *expr, MirTy rty, bool *is_empty_out) {
  if (expr == NULL || expr->kind != MS_E_MEMBER) return false;
  const MsSpan nm = ms_names_span(cx->program->names, expr->u.member.name);
  const bool is_len = ms_span_is_text(nm, "length");
  const bool is_emp = ms_span_is_text(nm, "is_empty");
  if (!is_len && !is_emp) return false;
  const MirTyData *rd = mir_ty_data(cx->module, rty);
  const bool is_seq = rty == MIR_STR || mir_ty_is_list(cx->module, rty, NULL) ||
                      (rd != NULL && rd->kind == MK_TYPE && cx->module->type_defs.ptr[rd->id].bytes);
  if (!is_seq) return false;
  if (is_empty_out != NULL) *is_empty_out = is_emp;
  return true;
}

static uint32_t hl_bound_op_index(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsExpr *expr,
                                  uint32_t fallback) {
  if (expr == NULL || expr->kind != MS_E_MEMBER) return fallback;
  const MsTy raw = ms_facts_type(facts, expr->u.member.left->id);
  const MsTy recv = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count)
                                      : MS_TY_NONE;
  if (recv == MS_TY_NONE) return fallback;
  const MsDef *def = ms_check_def_of(cx->program, recv);
  for (uint32_t at = 0; def != NULL && at < def->operations.len; at++) {
    if (def->operations.ptr[at].name == expr->u.member.name) return at;
  }
  return fallback;
}

static bool hl_bound_resolve_method(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirRvalue *rv,
                                    const MsRef *ref, uint32_t *callee_out, bool *mutating_out) {
  const MsMethodEntry *entry = ms_check_method_at(cx->program, ref->decl.module, ref->decl.node);
  if (entry == NULL || entry->source == NULL || entry->source->func.deferred || entry->source->func.body.len == 0) {
    return false;
  }
  const MsExpr *mem = rv->expr != NULL && rv->expr->kind == MS_E_APPLY ? rv->expr->u.apply.left : rv->expr;
  if (mem == NULL || mem->kind != MS_E_MEMBER) return false;
  const MsTy raw_recv = ms_facts_type(facts, mem->u.member.left->id);
  const MsTy recv_ms = raw_recv != MS_TY_NONE
                           ? ms_ty_subst(&cx->program->types, raw_recv, subst->vars, subst->args, subst->count)
                           : MS_TY_NONE;
  const MsTy raw_fn = ms_facts_type(facts, rv->ref_id);
  const MsTy fn_ms = raw_fn != MS_TY_NONE
                         ? ms_ty_subst(&cx->program->types, raw_fn, subst->vars, subst->args, subst->count)
                         : MS_TY_NONE;
  const uint32_t callee = lower_method_function(cx, entry, recv_ms, NULL, 0, fn_ms, false);
  if (callee == MIR_NONE) return false;
  if (callee_out != NULL) *callee_out = callee;
  if (mutating_out != NULL) *mutating_out = entry->source->mutating;
  return true;
}

static const MsExpr *hl_iface_op_default(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsExpr *mem,
                                         const MsRef *ref, uint32_t mid, uint32_t param_idx, uint32_t *mod_out) {
  MsSymbolId sym = fn_symbol_at(cx, ref->decl);
  if (sym == 0 && mem != NULL && mem->kind == MS_E_MEMBER) {
    const MsTy raw = ms_facts_type(facts, mem->u.member.left->id);
    const MsTy recv = raw != MS_TY_NONE
                          ? ms_ty_unref(&cx->program->types,
                                        ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count))
                          : MS_TY_NONE;
    if (recv != MS_TY_NONE) {
      const MsTyRow *row = ms_ty_row(&cx->program->types, recv);
      const MsDef *def = row->def != 0 ? ms_defs_get(&cx->program->defs, row->def) : NULL;
      if (def != NULL) sym = def->symbol;
    }
  }
  const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
  if (decl == NULL || decl->kind != MS_D_INTERFACE) return NULL;
  const MsMethod *m = mid < decl->u.iface.methods.len ? decl->u.iface.methods.ptr[mid] : NULL;
  if (mem != NULL && mem->kind == MS_E_MEMBER) {
    for (uint32_t at = 0; at < decl->u.iface.methods.len; at++) {
      if (decl->u.iface.methods.ptr[at]->func.name == mem->u.member.name) {
        m = decl->u.iface.methods.ptr[at];
        break;
      }
    }
  }
  if (m == NULL || param_idx >= m->func.params.len) return NULL;
  if (mod_out != NULL) *mod_out = cx->program->symbols.ptr[sym].module;
  return m->func.params.ptr[param_idx]->def;
}

bool hl_bound_method_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                               MirTy recv_mty, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty) {
  if (dst_ty == MIR_VOID) return true;
  const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
  if (d == NULL || d->kind != MK_FN || rv->a.place == HIR_NO_PLACE) return false;
  const MsExpr *mem = rv->expr != NULL && rv->expr->kind == MS_E_APPLY ? rv->expr->u.apply.left : rv->expr;
  if (mem == NULL || mem->kind != MS_E_MEMBER) return false;
  MirTy rty = hl_post_conv_mty(cx, facts, subst, hfn, rv->a, recv_mty);
  const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(cx->module, rty) : NULL;
  if (rd != NULL && rd->kind == MK_REF) { rty = rd->elem; rd = mir_ty_data(cx->module, rty); }
  if (rd == NULL) return false;
  if (d->nargs == 0 && hl_bound_is_len_or_empty(cx, mem, rty, NULL)) {
    return d->elem == MIR_UINT64 || d->elem == MIR_INT || d->elem == MIR_BOOL;
  }
  if (ref->kind == MS_REF_OPERATION) {
    if (rd->kind != MK_IFACE) return false;
    const MirIfaceDef *iface = &cx->module->ifaces.ptr[rd->id];
    const uint32_t mid = hl_bound_op_index(cx, facts, subst, mem, ref->index);
    if (mid >= iface->nmethods || iface->methods[mid].nparams != d->nargs) return false;
    for (uint32_t i = 0; i < d->nargs; i++) {
      uint32_t dmod = ref->decl.module;
      const MsExpr *def = hl_iface_op_default(cx, facts, subst, mem, ref, mid, i, &dmod);
      if (!hl_lifted_param_ok(cx, d->args[i], iface->methods[mid].params[i], dmod, def)) return false;
    }
    return true;
  }
  if (ref->kind == MS_REF_METHOD) {
    uint32_t callee = MIR_NONE;
    bool mutating = false;
    if (!hl_bound_resolve_method(cx, facts, subst, rv, ref, &callee, &mutating)) return false;
    const bool escapes = ms_facts_use(facts, rv->ref_id) == MS_USE_MOVE;
    if (mutating && escapes) return false;
    const MirFunc *cf = &cx->module->funcs.ptr[callee];
    if (cf->nparams != d->nargs + 1 || cf->ret != d->elem) return false;
    const MsMethodEntry *entry = ms_check_method_at(cx->program, ref->decl.module, ref->decl.node);
    for (uint32_t i = 0; i < d->nargs; i++) {
      const MsParam *p = i < entry->source->func.params.len ? entry->source->func.params.ptr[i] : NULL;
      if (!hl_lifted_param_ok(cx, d->args[i], cf->params[i + 1].ty, ref->decl.module, p != NULL ? p->def : NULL)) {
        return false;
      }
    }
    return true;
  }
  return false;
}

/* Acquire the receiver value/address for a bound method closure and record scoping/closer metadata. */
static MirValue hl_acquire_bound_recv(HirLowerCtx *hl, const HirRvalue *rv, bool mutating, MirTy *cap_ty_out,
                                      bool *scoped_out, MirCaptureCloser **closers_out, uint32_t *nclosers_out) {
  const bool is_temp = rv->a.place < hl->hfn->places.len &&
                       (hl->hfn->locals.ptr[hl->hfn->places.ptr[rv->a.place].root].flags & HIR_LF_TEMP) != 0;
  const bool escapes = ms_facts_use(hl->facts, rv->ref_id) == MS_USE_MOVE || is_temp;
  *scoped_out = false;
  *closers_out = NULL;
  *nclosers_out = 0;
  if (mutating) {
    *cap_ty_out = MIR_PTR;
    *scoped_out = true;
    return hl_var_arg_addr(hl, rv->a.place);
  }
  MirValue recv = hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, escapes && rv->a.mode == HIR_MOVE, NULL),
                                escapes && rv->a.mode == HIR_MOVE);
  MirTy rty = mir_b_ty(hl->b, recv);
  const MirTyData *rd = mir_ty_data(hl->cx->module, rty);
  if (rd != NULL && rd->kind == MK_REF) {
    rty = rd->elem;
    recv = mir_b_load(hl->b, recv, rty);
  }
  *cap_ty_out = rty;
  const MsTy raw_ct = rv->a.ast != 0 ? ms_facts_type(hl->facts, rv->a.ast) : MS_TY_NONE;
  const MsTy ct = raw_ct != MS_TY_NONE
                      ? ms_ty_subst(&hl->cx->program->types, raw_ct, hl->subst->vars, hl->subst->args, hl->subst->count)
                      : MS_TY_NONE;
  const bool is_res = ct != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, ct);
  const bool owns = mir_needs_drop(hl->cx->module, rty) || is_res;
  if (owns && !escapes) {
    *scoped_out = true;
  } else if (escapes && rv->a.mode == HIR_MOVE) {
    if (is_res) {
      const uint32_t cl = lower_resource_closer(hl->cx, ct, rty);
      if (cl != MIR_NONE) {
        MirCaptureCloser *arr = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirCaptureCloser, 1);
        arr[0] = (MirCaptureCloser){0, cl};
        *closers_out = arr;
        *nclosers_out = 1;
      }
    }
  } else if (escapes && mir_needs_drop(hl->cx->module, rty)) {
    recv = mir_b_clone(hl->b, recv, rty);
  }
  return recv;
}

MirValue hl_emit_bound_method(HirLowerCtx *hl, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty) {
  if (dst_ty == MIR_VOID) return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
  Lower *cx = hl->cx;
  const MirTyData *d = mir_ty_data(cx->module, dst_ty);
  const MsExpr *mem = rv->expr != NULL && rv->expr->kind == MS_E_APPLY ? rv->expr->u.apply.left : rv->expr;
  uint32_t callee = MIR_NONE;
  bool mutating = false;
  if (ref->kind == MS_REF_METHOD) (void)hl_bound_resolve_method(cx, hl->facts, hl->subst, rv, ref, &callee, &mutating);

  MirTy cap_ty = MIR_VOID;
  bool scoped = false;
  MirCaptureCloser *closers = NULL;
  uint32_t nclosers = 0;
  const MirValue recv = hl_acquire_bound_recv(hl, rv, mutating, &cap_ty, &scoped, &closers, &nclosers);
  const uint32_t slot = lower_closure_func(cx, dst_ty, &(const LowerCapture){.kind = MS_REF_LOCAL, .ty = cap_ty}, 1);
  MirFunc stub = cx->module->funcs.ptr[slot];
  stub.scoped = scoped;
  stub.capture_closers = closers;
  stub.ncapture_closers = nclosers;
  MirBuilder b;
  mir_b_init(&b, cx->module, stub.name, stub.params, stub.nparams, stub.ret);
  b.func.loc.file = lower_file(cx, hl->hfn->module);
  b.func.ret_borrowed = stub.ret_borrowed;
  b.func.captures = stub.captures;
  b.func.ncaptures = stub.ncaptures;
  b.func.capture_closers = closers;
  b.func.ncapture_closers = nclosers;
  b.func.scoped = scoped;
  MirValue stack_p[17];
  MirValue *pvals = stub.nparams <= 17 ? stack_p : ms_alloc(stub.nparams * sizeof *pvals);
  mir_b_params(&b, pvals, stub.nparams);
  MirValue cap0 = mir_b_closure_cap(&b, pvals[0], 0, cap_ty);

  MirValue res = MIR_NONE;
  bool is_empty = false;
  if (d->nargs == 0 && !mutating && hl_bound_is_len_or_empty(cx, mem, cap_ty, &is_empty)) {
    MirValue len = MIR_NONE;
    if (cap_ty == MIR_STR) {
      len = mir_b_emit1(&b, MOP_StrBytes, cap0, mir_imm_none(), MIR_INT);
    } else {
      const uint32_t lid = mir_ty_data(cx->module, cap_ty)->id;
      const MirTy buf_ty = cx->module->type_defs.ptr[lid].fields[0].ty;
      const uint32_t bid = mir_ty_data(cx->module, buf_ty)->id;
      const MirValue buf = mir_b_type_get(&b, cap0, lid, 0, buf_ty);
      len = mir_b_type_get(&b, buf, bid, 1, cx->module->type_defs.ptr[bid].fields[1].ty);
    }
    if (is_empty) {
      res = mir_b_icmp(&b, MCC_EQ, len, mir_b_emit0(&b, MOP_Const, mir_imm_int(0), mir_b_ty(&b, len)));
    } else {
      res = mir_b_ty(&b, len) == stub.ret ? len : mir_b_emit1(&b, MOP_Conv, len, mir_imm_none(), stub.ret);
    }
  } else if (ref->kind == MS_REF_OPERATION) {
    const MirTyData *rd = mir_ty_data(cx->module, cap_ty);
    const uint32_t mid = hl_bound_op_index(cx, hl->facts, hl->subst, mem, ref->index);
    const MirMethodSig *msig = &cx->module->ifaces.ptr[rd->id].methods[mid];
    MirValue stack_a[17];
    MirValue *args = d->nargs + 1 <= 17 ? stack_a : ms_alloc((d->nargs + 1u) * sizeof *args);
    args[0] = cap0;
    for (uint32_t i = 0; i < d->nargs; i++) {
      uint32_t dmod = ref->decl.module;
      const MsExpr *def = hl_iface_op_default(cx, hl->facts, hl->subst, mem, ref, mid, i, &dmod);
      args[i + 1] = hl_unlift_opt_arg(cx, &b, pvals[i + 1], msig->params[i], MM_BORROW, dmod, def);
    }
    if (msig->ret == MIR_PTR && stub.ret != MIR_PTR) {
      MirTy given[17];
      given[0] = cap_ty;
      for (uint32_t i = 0; i < d->nargs; i++) given[i + 1] = msig->params[i];
      const uint32_t reader = lower_operation_reader(cx, cap_ty, mid, mir_ty_data(cx->module, stub.ret)->is_opt,
                                                     given, d->nargs + 1, stub.ret);
      res = mir_b_call(&b, reader, args, d->nargs + 1);
      if (res != MIR_NONE && cx->module->funcs.ptr[reader].ret_borrowed && !stub.ret_borrowed &&
          mir_needs_drop(cx->module, stub.ret)) {
        res = mir_b_clone(&b, res, stub.ret);
      }
    } else {
      res = mir_b_emit(&b, MOP_Call, args, d->nargs + 1, (MirImm){.tag = MI_METHOD, .a = rd->id, .b = mid}, stub.ret);
      if (res != MIR_NONE && msig->ret_borrowed && !stub.ret_borrowed && mir_needs_drop(cx->module, stub.ret)) {
        res = mir_b_clone(&b, res, stub.ret);
      }
    }
    if (args != stack_a) ms_free(args);
  } else {
    const MirFunc *cf = &cx->module->funcs.ptr[callee];
    b.func.display = cf->display;
    const MsMethodEntry *entry = ms_check_method_at(cx->program, ref->decl.module, ref->decl.node);
    MirValue stack_a[17];
    MirValue *args = d->nargs + 1 <= 17 ? stack_a : ms_alloc((d->nargs + 1u) * sizeof *args);
    if (!mutating && cf->params[0].mode == MM_MOVE && mir_needs_drop(cx->module, cap_ty)) {
      cap0 = mir_b_clone(&b, cap0, cap_ty);
    }
    args[0] = cap0;
    for (uint32_t i = 0; i < d->nargs; i++) {
      const MsParam *p = i < entry->source->func.params.len ? entry->source->func.params.ptr[i] : NULL;
      args[i + 1] = hl_unlift_opt_arg(cx, &b, pvals[i + 1], cf->params[i + 1].ty, (MirMode)cf->params[i + 1].mode,
                                      ref->decl.module, p != NULL ? p->def : NULL);
    }
    res = mir_b_call(&b, callee, args, d->nargs + 1);
    if (res != MIR_NONE && cf->ret_borrowed && !stub.ret_borrowed && mir_needs_drop(cx->module, stub.ret)) {
      res = mir_b_clone(&b, res, stub.ret);
    }
    if (args != stack_a) ms_free(args);
  }
  if (stub.ret == MIR_VOID) mir_b_ret(&b, MIR_NONE);
  else mir_b_ret(&b, res);
  if (pvals != stack_p) ms_free(pvals);
  (void)lower_install_built(cx, slot, &b, true, MFK_CLOSURE, ML_INTERNAL);
  return mir_b_emit(hl->b, MOP_ClosureNew, &recv, 1, mir_imm_func(slot), dst_ty);
}

bool hl_default_val_supported(Lower *cx, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty) {
  if (hl_literal_expr_supported(cx, expr_mod, e, dst_ty)) return true;
  if (e == NULL || expr_mod >= cx->program->modules.len || dst_ty == MIR_NONE || dst_ty == MIR_VOID) return false;
  HirProgram *hir = ms_hir_attach(cx->program);
  const uint32_t hid = ms_hir_build_expr_func(hir, cx->program, expr_mod, e);
  if (hid == HIR_NO_FUNC || hid >= hir->funcs.len) return false;
  const LowerSubst empty_subst = {0};
  const HirFunc *hfn = &hir->funcs.ptr[hid];
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirTerm t = hfn->blocks.ptr[bi].term;
    if (t.kind == HT_RETURN && t.value.place < hfn->places.len) {
      const MirTy rty = hl_place_mty(cx, &empty_subst, hfn, t.value.place, MIR_VOID);
      if (rty != dst_ty && !(rty == MIR_NONE && dst_ty == MIR_VOID)) return false;
    }
  }
  const MirFunc fake_stub = {.ret = dst_ty};
  return hir_func_ineligible(cx, NULL, &fake_stub, &empty_subst, hfn, MIR_VOID) == NULL;
}

MirValue hl_emit_default_val(HirLowerCtx *hl, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty) {
  if (hl_literal_expr_supported(hl->cx, expr_mod, e, dst_ty)) {
    return hl_emit_literal_expr(hl, expr_mod, e, dst_ty);
  }
  Lower *cx = hl->cx;
  HirProgram *hir = ms_hir_attach(cx->program);
  const uint32_t hid = ms_hir_build_expr_func(hir, cx->program, expr_mod, e);
  const HirFunc *hfn = &hir->funcs.ptr[hid];
  const MsName nm = lower_fmt_name(cx, "default.%u.%u", expr_mod, e->id);
  const uint32_t slot = (uint32_t)cx->module->funcs.len;
  mir_func_list_push(
      &cx->module->funcs,
      (MirFunc){.name = nm, .display = nm, .loc = {.file = lower_file(cx, expr_mod)}, .ret = dst_ty, .linkage = ML_INTERNAL});
  const MirFunc stub = cx->module->funcs.ptr[slot];
  const LowerSubst empty_subst = {0};
  (void)hl_lower_body_into(cx, NULL, &stub, slot, &empty_subst, hfn, MIR_VOID, false);
  const MirValue res = mir_b_call(hl->b, slot, NULL, 0);
  hl_emit_unwind_check(hl);
  return res;
}

static const MsExpr *hl_find_default_in_params(MsParams params, uint32_t param_idx, MsNode def_node) {
  if (def_node != 0) {
    for (size_t i = 0; i < params.len; i++) {
      if (params.ptr[i]->def != NULL && params.ptr[i]->def->id == def_node) return params.ptr[i]->def;
    }
  }
  return param_idx < params.len ? params.ptr[param_idx]->def : NULL;
}

const MsExpr *hl_default_expr(Lower *cx, const MsFacts *facts, const HirTerm *t, const MsCall *call, uint32_t param_idx) {
  const MsNode def_node = call->args[param_idx].node.node;
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_FN) return hl_find_default_in_params(decl->u.fn.params, param_idx, def_node);
  } else if (call->constructor && call->callee.kind != MS_REF_CASE) {
    MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    if (sym == 0 && facts != NULL && t != NULL) {
      const MsTy ty = ms_facts_type(facts, t->ast);
      const MsDef *def = ty != MS_TY_NONE ? ms_check_def_of(cx->program, ty) : NULL;
      if (def != NULL) sym = def->symbol;
    }
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_TYPE) return hl_find_default_in_params(decl->u.type.fields, param_idx, def_node);
  } else if (call->callee.kind == MS_REF_CASE) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_ENUM && call->callee.index < decl->u.enumeration.cases.len) {
      return hl_find_default_in_params(decl->u.enumeration.cases.ptr[call->callee.index]->fields, param_idx, def_node);
    }
  } else if (call->callee.kind == MS_REF_METHOD && param_idx > 0) {
    const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
    if (entry != NULL && entry->source != NULL) {
      return hl_find_default_in_params(entry->source->func.params, param_idx - 1, def_node);
    }
  } else if (call->callee.kind == MS_REF_OPERATION && param_idx > 0) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_INTERFACE && call->callee.index < decl->u.iface.methods.len) {
      const MsExpr *found = hl_find_default_in_params(decl->u.iface.methods.ptr[call->callee.index]->func.params,
                                                      param_idx - 1, def_node);
      if (found != NULL) return found;
    }
  }
  const uint32_t mod = call->args[param_idx].node.module;
  if (def_node != 0 && mod < cx->program->modules.len) {
    const MsModuleInfo *info = &cx->program->modules.ptr[mod];
    for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
      const MsDecl *decl = cx->program->symbols.ptr[id].decl;
      if (decl == NULL) continue;
      if (decl->kind == MS_D_FN) {
        for (uint32_t i = 0; i < decl->u.fn.params.len; i++) {
          if (decl->u.fn.params.ptr[i]->def != NULL && decl->u.fn.params.ptr[i]->def->id == def_node) {
            return decl->u.fn.params.ptr[i]->def;
          }
        }
      } else if (decl->kind == MS_D_INTERFACE) {
        for (uint32_t m = 0; m < decl->u.iface.methods.len; m++) {
          const MsParams ps = decl->u.iface.methods.ptr[m]->func.params;
          for (uint32_t i = 0; i < ps.len; i++) {
            if (ps.ptr[i]->def != NULL && ps.ptr[i]->def->id == def_node) return ps.ptr[i]->def;
          }
        }
      }
    }
  }
  return NULL;
}

MirTy hl_default_param_mty(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsCall *call,
                           const HirTerm *t, uint32_t i) {
  if (call->constructor && call->callee.kind != MS_REF_CASE) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    if (mir_ty_is_list(cx->module, dst_ty, NULL) || mir_ty_is_map_or_set(cx->module, dst_ty)) {
      return mir_ty_opt(cx->module, MIR_UINT64);
    }
    if (d != NULL && d->kind == MK_TYPE && i < cx->module->type_defs.ptr[d->id].nfields) {
      return cx->module->type_defs.ptr[d->id].fields[i].ty;
    }
    return MIR_NONE;
  }
  if (call->callee.kind == MS_REF_CASE) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    if (d != NULL && d->kind == MK_ALT && !d->is_opt && call->callee.index < cx->module->alts.ptr[d->id].ncases &&
        i < cx->module->alts.ptr[d->id].cases[call->callee.index].nfields) {
      return cx->module->alts.ptr[d->id].cases[call->callee.index].fields[i].ty;
    }
    return MIR_NONE;
  }
  if (call->callee_ty != MS_TY_NONE) {
    const uint32_t pi = (call->callee.kind == MS_REF_METHOD || call->callee.kind == MS_REF_OPERATION) && i > 0 ? i - 1 : i;
    if (pi < ms_ty_param_count(&cx->program->types, call->callee_ty)) {
      const MsTy pty = ms_ty_unref(&cx->program->types, ms_ty_params(&cx->program->types, call->callee_ty)[pi].ty);
      return lower_type(cx, subst, pty);
    }
  }
  return MIR_NONE;
}

bool hl_adapt_fn_supported(Lower *cx, MirTy from_ty, MirTy to_ty) {
  if (from_ty == MIR_NONE || to_ty == MIR_NONE) return false;
  if (from_ty == to_ty) return true;
  const MirTyData *from = mir_ty_data(cx->module, from_ty), *to = mir_ty_data(cx->module, to_ty);
  if (from->kind != MK_FN || to->kind != MK_FN || from->nargs != to->nargs || from->elem != to->elem ||
      from->ret_borrowed != to->ret_borrowed) {
    return false;
  }
  for (uint32_t i = 0; i < from->nargs; i++) {
    if (from->args[i] == to->args[i]) continue;
    const MirTyData *want = mir_ty_data(cx->module, from->args[i]), *have = mir_ty_data(cx->module, to->args[i]);
    if (want->is_opt && want->elem == to->args[i]) continue;
    if (have->is_opt && have->elem == from->args[i]) continue;
    if (to->args[i] == MIR_PTR && from->args[i] != MIR_PTR && !mir_owns(from->owned, i)) continue;
    return false;
  }
  return true;
}

MirValue hl_emit_adapt_fn(HirLowerCtx *hl, MirValue value, MirTy to_ty) {
  Lower *cx = hl->cx;
  const MirTy from_ty = mir_b_ty(hl->b, value);
  if (from_ty == to_ty) return value;
  const MirTyData *from = mir_ty_data(cx->module, from_ty), *to = mir_ty_data(cx->module, to_ty);
  const MirValue held = mir_needs_drop(cx->module, from_ty) ? mir_b_clone(hl->b, value, from_ty) : value;
  const LowerCapture cap = {.kind = MS_REF_LOCAL, .ty = from_ty};
  const uint32_t slot = lower_closure_func(cx, to_ty, &cap, 1);
  const MirFunc stub = cx->module->funcs.ptr[slot];
  MirBuilder b;
  mir_b_init(&b, cx->module, stub.name, stub.params, stub.nparams, stub.ret);
  b.func.loc.file = hl->b->func.loc.file;
  b.func.ret_borrowed = stub.ret_borrowed;
  MirValue stack_p[17], stack_a[17];
  MirValue *pvals = stub.nparams <= 17 ? stack_p : ms_alloc(stub.nparams * sizeof *pvals);
  MirValue *args = stub.nparams <= 17 ? stack_a : ms_alloc(stub.nparams * sizeof *args);
  mir_b_params(&b, pvals, stub.nparams);
  args[0] = mir_b_closure_cap(&b, pvals[0], 0, from_ty);
  MirValue dropped[16];
  uint32_t ndropped = 0;
  for (uint32_t i = 0; i < from->nargs; i++) {
    const bool gives = mir_owns(to->owned, i), takes = mir_owns(from->owned, i);
    args[i + 1] = pvals[i + 1];
    if (from->args[i] != to->args[i]) {
      const MirTyData *want = mir_ty_data(cx->module, from->args[i]), *have = mir_ty_data(cx->module, to->args[i]);
      if (want->is_opt && want->elem == to->args[i]) {
        const bool plain = !mir_needs_drop(cx->module, to->args[i]);
        if (!plain && ((takes && !gives) || (!takes && !gives && mir_ty_opt_boxed(cx->module, to->args[i])))) {
          args[i + 1] = mir_b_opt_some(&b, mir_b_clone(&b, pvals[i + 1], to->args[i]), from->args[i]);
          if (!takes && ndropped < 16) dropped[ndropped++] = args[i + 1];
        } else if (plain || gives) {
          args[i + 1] = mir_b_opt_some(&b, pvals[i + 1], from->args[i]);
          if (!takes && !plain && ndropped < 16) dropped[ndropped++] = args[i + 1];
        } else {
          args[i + 1] = mir_b_opt_view(&b, pvals[i + 1], from->args[i]);
        }
      } else if (to->args[i] == MIR_PTR && from->args[i] != MIR_PTR && !takes) {
        args[i + 1] = mir_b_load(&b, pvals[i + 1], from->args[i]);
      } else if (have->is_opt && have->elem == from->args[i]) {
        args[i + 1] = mir_b_opt_get(&b, pvals[i + 1], from->args[i]);
        if (takes && mir_needs_drop(cx->module, from->args[i])) args[i + 1] = mir_b_clone(&b, args[i + 1], from->args[i]);
        if (gives && mir_needs_drop(cx->module, to->args[i]) && ndropped < 16) dropped[ndropped++] = pvals[i + 1];
      }
    } else if (gives && !takes && mir_needs_drop(cx->module, to->args[i])) {
      if (ndropped < 16) dropped[ndropped++] = pvals[i + 1];
    } else if (!gives && takes && mir_needs_drop(cx->module, from->args[i])) {
      args[i + 1] = mir_b_clone(&b, pvals[i + 1], from->args[i]);
    }
  }
  const MirValue res = mir_b_emit(&b, MOP_Call, args, from->nargs + 1, (MirImm){0}, from->elem);
  for (uint32_t i = 0; i < ndropped; i++) mir_b_drop(&b, dropped[i]);
  if (stub.ret == MIR_VOID) mir_b_ret(&b, MIR_NONE);
  else mir_b_ret(&b, res);
  if (args != stack_a) ms_free(args);
  if (pvals != stack_p) ms_free(pvals);
  (void)lower_install_built(cx, slot, &b, true, MFK_CLOSURE, ML_INTERNAL);
  return mir_b_emit(hl->b, MOP_ClosureNew, &held, 1, mir_imm_func(slot), to_ty);
}
