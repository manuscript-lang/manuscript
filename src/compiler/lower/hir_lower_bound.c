/* compiler/lower/hir_lower_bound.c: HIR lowering for function values, bound methods, and default arguments. */
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

static bool hl_lifted_default_ok(Lower *cx, MirTy target_ty, uint32_t def_mod, MsParams prev, MsTy self_ty,
                                 const MsExpr *def_expr);
static MirValue hl_lifted_default_emit(Lower *cx, MirBuilder *b, MirTy target_ty, uint32_t def_mod, MsParams prev,
                                       MsTy self_ty, const MsExpr *def_expr, const MirValue *prev_args);

static bool hl_lifted_param_ok(Lower *cx, MirTy closure_arg_ty, MirTy target_ty, uint32_t def_mod, MsParams prev,
                               MsTy self_ty, const MsExpr *def_expr) {
  if (closure_arg_ty == target_ty) return true;
  const MirTyData *ad = closure_arg_ty != MIR_NONE ? mir_ty_data(cx->module, closure_arg_ty) : NULL;
  if (ad == NULL || !ad->is_opt || ad->elem != target_ty) return false;
  if (hl_default_val_supported(cx, def_mod, def_expr, target_ty)) return true;
  return hl_lifted_default_ok(cx, target_ty, def_mod, prev, self_ty, def_expr);
}

/* Unlift a defaulted parameter `Opt[T]` in a forwarding/bound-method thunk back to `T`. */
static MirValue hl_unlift_opt_arg(Lower *cx, MirBuilder *b, MirValue arg, MirTy want_ty, MirMode want_mode,
                                  uint32_t def_mod, MsParams prev, MsTy self_ty, const MsExpr *def_expr,
                                  const MirValue *prev_args) {
  if (mir_b_ty(b, arg) == want_ty) return arg;
  const LowerPick pk = lower_pick_begin(b, mir_b_opt_is_some(b, arg), want_ty, want_mode);
  const MirValue some_v = want_mode == MM_MOVE ? mir_b_opt_unbox(b, arg, want_ty) : mir_b_opt_get(b, arg, want_ty);
  lower_pick_else(b, &pk, some_v);
  MirValue def_v = MIR_NONE;
  if (hl_default_val_supported(cx, def_mod, def_expr, want_ty)) {
    const LowerSubst empty_subst = {0};
    HirLowerCtx mini = {.cx = cx,
                        .facts = def_mod < cx->program->modules.len ? &cx->program->modules.ptr[def_mod].facts : NULL,
                        .subst = &empty_subst,
                        .b = b,
                        .unwind_bb = MIR_NONE};
    def_v = hl_emit_default_val(&mini, def_mod, def_expr, want_ty);
  } else {
    def_v = hl_lifted_default_emit(cx, b, want_ty, def_mod, prev, self_ty, def_expr, prev_args);
  }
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
  if (named->native == MS_NATIVE_SOURCE && named->decl != NULL && named->decl->kind == MS_D_FN &&
      named->decl->u.fn.bodiless && d->nargs == 1 &&
      ms_span_is_text(ms_names_span(cx->program->names, named->name), "map_from_entries") &&
      mir_ty_is_list(cx->module, d->args[0], NULL) && mir_ty_is_map_or_set(cx->module, d->elem)) {
    return true;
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
    const MsParams prev = {.ptr = named->decl->u.fn.params.ptr, .len = i};
    if (!hl_lifted_param_ok(cx, d->args[i], cf->params[i].ty, named->module, prev, MS_TY_NONE,
                            p != NULL ? p->def : NULL)) {
      return false;
    }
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
  } else if (named->decl != NULL && named->decl->kind == MS_D_FN && named->decl->u.fn.bodiless) {
    HirLowerCtx mini = {.cx = cx, .facts = hl->facts, .subst = hl->subst, .b = &b, .unwind_bb = MIR_NONE};
    res = hl_emit_map_from_entries(&mini, pvals[1], stub.ret);
  } else {
    uint32_t callee = MIR_NONE;
    (void)hl_resolve_fn_val_callee(cx, hl->facts, hl->subst, rv->ref_id, id, &callee);
    const MirFunc *cf = &cx->module->funcs.ptr[callee];
    b.func.display = cf->display;
    MirValue stack_a[16];
    MirValue *args = d->nargs <= 16 ? stack_a : ms_alloc((d->nargs + 1u) * sizeof *args);
    for (uint32_t i = 0; i < d->nargs; i++) {
      const MsParam *p = i < named->decl->u.fn.params.len ? named->decl->u.fn.params.ptr[i] : NULL;
      const MsParams prev = {.ptr = named->decl->u.fn.params.ptr, .len = i};
      args[i] = hl_unlift_opt_arg(cx, &b, pvals[i + 1], cf->params[i].ty, (MirMode)cf->params[i].mode, named->module,
                                  prev, MS_TY_NONE, p != NULL ? p->def : NULL, args);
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
      if (!hl_lifted_param_ok(cx, d->args[i], iface->methods[mid].params[i], dmod, (MsParams){0}, MS_TY_NONE, def)) {
        return false;
      }
    }
    return true;
  }
  if (ref->kind == MS_REF_METHOD) {
    uint32_t callee = MIR_NONE;
    bool mutating = false;
    if (!hl_bound_resolve_method(cx, facts, subst, rv, ref, &callee, &mutating)) return false;
    const MirFunc *cf = &cx->module->funcs.ptr[callee];
    if (cf->nparams != d->nargs + 1 || cf->ret != d->elem) return false;
    const MsMethodEntry *entry = ms_check_method_at(cx->program, ref->decl.module, ref->decl.node);
    for (uint32_t i = 0; i < d->nargs; i++) {
      const MsParam *p = i < entry->source->func.params.len ? entry->source->func.params.ptr[i] : NULL;
      const MsParams prev = {.ptr = entry->source->func.params.ptr, .len = i};
      if (!hl_lifted_param_ok(cx, d->args[i], cf->params[i + 1].ty, ref->decl.module, prev, entry->receiver,
                              p != NULL ? p->def : NULL)) {
        return false;
      }
    }
    return true;
  }
  if (ref->kind == MS_REF_NATIVE) {
    return hl_bound_native_supported(cx, facts, subst, hfn, recv_mty, rv, ref, dst_ty);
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
      args[i + 1] = hl_unlift_opt_arg(cx, &b, pvals[i + 1], msig->params[i], MM_BORROW, dmod, (MsParams){0}, MS_TY_NONE,
                                      def, args);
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
  } else if (ref->kind == MS_REF_NATIVE) {
    res = hl_emit_bound_native(hl, rv, ref, dst_ty, &b, cap0, pvals);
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
      const MsParams prev = {.ptr = entry->source->func.params.ptr, .len = i};
      args[i + 1] = hl_unlift_opt_arg(cx, &b, pvals[i + 1], cf->params[i + 1].ty, (MirMode)cf->params[i + 1].mode,
                                      ref->decl.module, prev, entry->receiver, p != NULL ? p->def : NULL, args);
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

static bool hl_is_zero_default_ty(const MirModule *m, MirTy ty) {
  if (ty == MIR_PTR || mir_is_scalar(m, ty)) return true;
  const MirTyData *d = mir_ty_data(m, ty);
  return d != NULL && (d->is_opt || d->kind == MK_ARRAY || mir_is_c_struct(m, ty));
}

bool hl_default_val_supported(Lower *cx, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty) {
  if (hl_literal_expr_supported(cx, expr_mod, e, dst_ty)) return true;
  if (dst_ty == MIR_NONE) return false;
  if (e == NULL) return hl_is_zero_default_ty(cx->module, dst_ty);
  if (expr_mod >= cx->program->modules.len) return false;
  HirProgram *hir = ms_hir_attach(cx->program);
  const uint32_t hid = ms_hir_build_expr_func(hir, cx->program, expr_mod, e);
  if (hid == HIR_NO_FUNC || hid >= hir->funcs.len) return false;
  const LowerSubst empty_subst = {0};
  const HirFunc *hfn = &hir->funcs.ptr[hid];
  const MsFacts *dfacts = &cx->program->modules.ptr[expr_mod].facts;
  const MirTyData *dd = mir_ty_data(cx->module, dst_ty);
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirTerm t = hfn->blocks.ptr[bi].term;
    if (t.kind == HT_RETURN && t.value.place < hfn->places.len) {
      const MirTy rty = hl_post_conv_mty(cx, dfacts, &empty_subst, hfn, t.value, MIR_VOID);
      const bool opt_lift = dd != NULL && dd->is_opt && rty == dd->elem;
      const bool ref_deref = rty != MIR_NONE && mir_ty_data(cx->module, rty)->kind == MK_REF &&
                             mir_ty_data(cx->module, rty)->elem == dst_ty;
      if (rty != dst_ty && !opt_lift && !ref_deref && !(rty == MIR_NONE && dst_ty == MIR_VOID)) return false;
    }
  }
  const MirFunc fake_stub = {.ret = dst_ty};
  return hir_func_ineligible(cx, NULL, &fake_stub, &empty_subst, hfn, MIR_VOID) == NULL;
}

MirValue hl_emit_default_val(HirLowerCtx *hl, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty) {
  if (hl_literal_expr_supported(hl->cx, expr_mod, e, dst_ty)) {
    return hl_emit_literal_expr(hl, expr_mod, e, dst_ty);
  }
  if (e == NULL) {
    if (mir_ty_data(hl->cx->module, dst_ty)->is_opt) return mir_b_opt_none(hl->b, dst_ty);
    if (dst_ty == MIR_PTR) return mir_b_ptr_null(hl->b);
    if (dst_ty == MIR_FLOAT || dst_ty == MIR_FLOAT32) {
      return mir_b_emit0(hl->b, MOP_Const, (MirImm){.tag = MI_FLOAT, .i = 0}, dst_ty);
    }
    if (mir_is_scalar(hl->cx->module, dst_ty)) {
      return mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), dst_ty);
    }
    const MirValue slot = mir_b_slot(hl->b, dst_ty);
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const uint32_t sz = mir_type_mem(&l, dst_ty).size;
    mir_layouts_free(&l);
    if (sz > 0) {
      static const MirParam zp[3] = {{MIR_PTR, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}};
      const MirValue za[3] = {slot, mir_b_iconst(hl->b, 0), mir_b_iconst(hl->b, (int64_t)sz)};
      (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "memset", zp, 3, MIR_PTR, false), za, 3);
    }
    return mir_b_load(hl->b, slot, dst_ty);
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
  return dst_ty == MIR_VOID ? mir_b_unit(hl->b) : res;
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

/* Resolves the preceding parameters/fields, receiver type, and generic substitution for a default argument expression. */
static void hl_default_resolve_ctx(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t,
                                   const MsCall *call, uint32_t param_idx, MsParams *prev_out, const MsDef **rec_out,
                                   MsTy *self_out, MsTy vars_out[16], MsTy args_out[16], uint32_t *nvars_out) {
  *prev_out = (MsParams){0};
  *rec_out = NULL;
  *self_out = MS_TY_NONE;
  *nvars_out = 0;
  MsTyTable *types = &cx->program->types;
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_FN) {
      const uint32_t n = param_idx < decl->u.fn.params.len ? param_idx : (uint32_t)decl->u.fn.params.len;
      *prev_out = (MsParams){.ptr = decl->u.fn.params.ptr, .len = n};
      const uint32_t nt = (uint32_t)decl->u.fn.type_params.len;
      if (nt > 0 && nt <= 16 && nt == call->type_arg_count) {
        const LowerTarget tgt = lower_symbol_target(cx, sym);
        const MsFacts *df = &cx->program->modules.ptr[cx->program->symbols.ptr[sym].module].facts;
        for (uint32_t k = 0; k < nt; k++) {
          vars_out[k] = k < tgt.nvariables ? tgt.variables[k] : ms_facts_type(df, decl->u.fn.type_params.ptr[k]->id);
          args_out[k] = ms_ty_subst(types, call->type_args[k], subst->vars, subst->args, subst->count);
        }
        *nvars_out = nt;
      }
    }
  } else if (call->constructor && call->callee.kind != MS_REF_CASE) {
    MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsTy raw_dst = facts != NULL && t != NULL ? ms_facts_type(facts, t->ast) : MS_TY_NONE;
    const MsTy dst_ms = raw_dst != MS_TY_NONE ? ms_ty_subst(types, raw_dst, subst->vars, subst->args, subst->count) : MS_TY_NONE;
    const MsDef *def = dst_ms != MS_TY_NONE ? ms_check_def_of(cx->program, dst_ms) : NULL;
    if (sym == 0 && def != NULL) sym = def->symbol;
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_TYPE) {
      const uint32_t n = param_idx < decl->u.type.fields.len ? param_idx : (uint32_t)decl->u.type.fields.len;
      *prev_out = (MsParams){.ptr = decl->u.type.fields.ptr, .len = n};
      *rec_out = def;
      const uint32_t nt = (uint32_t)decl->u.type.type_params.len;
      if (nt > 0 && nt <= 16 && dst_ms != MS_TY_NONE && ms_ty_arg_count(types, dst_ms) == nt) {
        const MsFacts *df = &cx->program->modules.ptr[cx->program->symbols.ptr[sym].module].facts;
        const MsTy *targs = ms_ty_args(types, dst_ms);
        for (uint32_t k = 0; k < nt; k++) {
          vars_out[k] = (def != NULL && k < def->variables.len) ? def->variables.ptr[k]
                                                                : ms_facts_type(df, decl->u.type.type_params.ptr[k]->id);
          args_out[k] = targs[k];
        }
        *nvars_out = nt;
      }
    }
  } else if (call->callee.kind == MS_REF_METHOD && param_idx > 0) {
    const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
    if (entry != NULL && entry->source != NULL) {
      const uint32_t pi = param_idx - 1;
      const uint32_t n = pi < entry->source->func.params.len ? pi : (uint32_t)entry->source->func.params.len;
      *prev_out = (MsParams){.ptr = entry->source->func.params.ptr, .len = n};
      *self_out = entry->receiver;
    }
  }
}

/* Determines whether `hfn` returns `dst_ty` directly or via a fallible Result[dst_ty, err_ty] thunk. */
static bool hl_default_thunk_ret(Lower *cx, const HirFunc *hfn, const MsFacts *dfacts, const LowerSubst *dsubst,
                                 MirTy recv_mty, MirTy dst_ty, MirTy call_ret_ty, MirTy *thunk_ret_out) {
  const MirTyData *dd = mir_ty_data(cx->module, dst_ty);
  MirTy fallible_ret = MIR_NONE;
  uint32_t call_ralt = 0;
  const bool call_is_res = call_ret_ty != MIR_NONE && lower_result_def(cx->module, call_ret_ty, &call_ralt);
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirTerm term = hfn->blocks.ptr[bi].term;
    if (term.kind != HT_RETURN || term.value.place >= hfn->places.len) continue;
    const MirTy rty = hl_post_conv_mty(cx, dfacts, dsubst, hfn, term.value, recv_mty);
    const bool opt_lift = dd != NULL && dd->is_opt && rty == dd->elem;
    const bool ref_deref = rty != MIR_NONE && mir_ty_data(cx->module, rty)->kind == MK_REF &&
                           mir_ty_data(cx->module, rty)->elem == dst_ty;
    if (rty == dst_ty || opt_lift || ref_deref || (rty == MIR_NONE && dst_ty == MIR_VOID)) continue;
    uint32_t ralt = 0;
    if (call_is_res && !lower_result_def(cx->module, dst_ty, NULL) && rty != MIR_NONE &&
        lower_result_def(cx->module, rty, &ralt) &&
        cx->module->alts.ptr[ralt].cases[0].nfields == 1 &&
        cx->module->alts.ptr[ralt].cases[0].fields[0].ty == dst_ty &&
        cx->module->alts.ptr[ralt].cases[1].nfields == cx->module->alts.ptr[call_ralt].cases[1].nfields &&
        (cx->module->alts.ptr[ralt].cases[1].nfields == 0 ||
         cx->module->alts.ptr[ralt].cases[1].fields[0].ty == cx->module->alts.ptr[call_ralt].cases[1].fields[0].ty)) {
      fallible_ret = rty;
      continue;
    }
    return false;
  }
  *thunk_ret_out = fallible_ret != MIR_NONE ? fallible_ret : dst_ty;
  return true;
}

static uint32_t hl_default_fill_params(Lower *cx, const HirFunc *hfn, const LowerSubst *dsubst, MirTy recv_mty,
                                       MirParam *mp, uint32_t cap) {
  const uint32_t n = hfn->nparams <= cap ? hfn->nparams : cap;
  for (uint32_t k = 0; k < n; k++) {
    const HirLocalInfo *li = &hfn->locals.ptr[k];
    const MirTy pty = hl_local_mty(cx, dsubst, li, recv_mty);
    if (pty == MIR_NONE) return UINT32_MAX;
    const bool is_var = (li->flags & HIR_LF_VAR) != 0;
    mp[k] = (MirParam){is_var ? MIR_PTR : pty, (uint8_t)MM_BORROW};
  }
  return n;
}

bool hl_default_arg_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t,
                              const MsCall *call, uint32_t param_idx, MirTy dst_ty) {
  const uint32_t expr_mod = call->args[param_idx].node.module;
  const MsExpr *def = call->args[param_idx].source == MS_ARG_DEFAULT ? hl_default_expr(cx, facts, t, call, param_idx) : NULL;
  if (hl_default_val_supported(cx, expr_mod, def, dst_ty)) return true;
  if (def == NULL || expr_mod >= cx->program->modules.len || dst_ty == MIR_NONE) return false;
  MsParams prev = {0};
  const MsDef *rec_def = NULL;
  MsTy self_ty = MS_TY_NONE, vars[16], targs[16];
  uint32_t nvars = 0;
  hl_default_resolve_ctx(cx, facts, subst, t, call, param_idx, &prev, &rec_def, &self_ty, vars, targs, &nvars);
  if (prev.len + (self_ty != MS_TY_NONE ? 1u : 0u) > 16) return false;
  HirProgram *hir = ms_hir_attach(cx->program);
  const uint32_t hid = ms_hir_build_default_func(hir, cx->program, expr_mod, prev, rec_def, self_ty, def);
  if (hid == HIR_NO_FUNC || hid >= hir->funcs.len) return false;
  const HirFunc *hfn = &hir->funcs.ptr[hid];
  const LowerSubst dsubst = {vars, targs, nvars};
  const MirTy drecv = self_ty != MS_TY_NONE ? lower_type(cx, &dsubst, self_ty) : MIR_VOID;
  if (self_ty != MS_TY_NONE && drecv == MIR_NONE) return false;
  const MirTy call_ret = lower_type(cx, subst, ms_facts_type(facts, t->ast));
  MirTy thunk_ret = MIR_NONE;
  if (!hl_default_thunk_ret(cx, hfn, &cx->program->modules.ptr[expr_mod].facts, &dsubst, drecv, dst_ty, call_ret, &thunk_ret)) {
    return false;
  }
  MirParam mp[16];
  if (hl_default_fill_params(cx, hfn, &dsubst, drecv, mp, 16) == UINT32_MAX) return false;
  const MirFunc fake_stub = {.params = mp, .nparams = hfn->nparams, .ret = thunk_ret};
  return hir_func_ineligible(cx, NULL, &fake_stub, &dsubst, hfn, drecv) == NULL;
}

MirValue hl_emit_default_arg(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, uint32_t param_idx,
                             MirTy dst_ty, const MirValue *prev_args, MirValue *err_out, MirTy *err_ty_out) {
  if (err_out != NULL) *err_out = MIR_NONE;
  if (err_ty_out != NULL) *err_ty_out = MIR_NONE;
  const uint32_t expr_mod = call->args[param_idx].node.module;
  const MsExpr *def = call->args[param_idx].source == MS_ARG_DEFAULT ? hl_default_expr(hl->cx, hl->facts, t, call, param_idx) : NULL;
  if (hl_default_val_supported(hl->cx, expr_mod, def, dst_ty)) {
    return hl_emit_default_val(hl, expr_mod, def, dst_ty);
  }
  Lower *cx = hl->cx;
  MsParams prev = {0};
  const MsDef *rec_def = NULL;
  MsTy self_ty = MS_TY_NONE, vars[16], targs[16];
  uint32_t nvars = 0;
  hl_default_resolve_ctx(cx, hl->facts, hl->subst, t, call, param_idx, &prev, &rec_def, &self_ty, vars, targs, &nvars);
  HirProgram *hir = ms_hir_attach(cx->program);
  const uint32_t hid = ms_hir_build_default_func(hir, cx->program, expr_mod, prev, rec_def, self_ty, def);
  const HirFunc *hfn = &hir->funcs.ptr[hid];
  const LowerSubst dsubst = {vars, targs, nvars};
  const MirTy drecv = self_ty != MS_TY_NONE ? lower_type(cx, &dsubst, self_ty) : MIR_VOID;
  const MirTy call_ret = lower_type(cx, hl->subst, ms_facts_type(hl->facts, t->ast));
  MirTy thunk_ret = dst_ty;
  (void)hl_default_thunk_ret(cx, hfn, &cx->program->modules.ptr[expr_mod].facts, &dsubst, drecv, dst_ty, call_ret, &thunk_ret);
  MirParam *mp = hfn->nparams > 0 ? MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, hfn->nparams) : NULL;
  (void)hl_default_fill_params(cx, hfn, &dsubst, drecv, mp, hfn->nparams);
  const MsName nm = lower_fmt_name(cx, "default.%u.%u.%u", expr_mod, def->id, (unsigned)cx->module->funcs.len);
  const uint32_t slot = (uint32_t)cx->module->funcs.len;
  mir_func_list_push(&cx->module->funcs,
                     (MirFunc){.name = nm, .display = nm, .loc = {.file = lower_file(cx, expr_mod)},
                               .params = mp, .nparams = hfn->nparams, .ret = thunk_ret, .linkage = ML_INTERNAL});
  const MirFunc stub = cx->module->funcs.ptr[slot];
  (void)hl_lower_body_into(cx, NULL, &stub, slot, &dsubst, hfn, drecv, false);
  MirValue cargs[16];
  MirValue mut_slots[16];
  MirTy mut_tys[16];
  for (uint32_t k = 0; k < hfn->nparams; k++) {
    mut_slots[k] = MIR_NONE;
    mut_tys[k] = MIR_VOID;
    MirValue pv = prev_args[k];
    if (mp[k].ty == MIR_PTR && mir_b_ty(hl->b, pv) != MIR_PTR) {
      mut_tys[k] = mir_b_ty(hl->b, pv);
      mut_slots[k] = mir_b_slot_with(hl->b, mut_tys[k], pv, false);
      pv = mut_slots[k];
    } else if (mir_b_ty(hl->b, pv) != mp[k].ty) {
      pv = hl_coerce_ref(hl, pv, mp[k].ty, false);
    }
    cargs[k] = pv;
  }
  const MirValue res = mir_b_call(hl->b, slot, cargs, hfn->nparams);
  if (rec_def != NULL) {
    const MirValue unw = mir_b_call_rt(hl->b, lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false), NULL, 0);
    const MirBlock uw_bb = mir_b_new_block(hl->b), cont_bb = mir_b_new_block(hl->b);
    mir_b_cond(hl->b, unw, uw_bb, cont_bb);
    mir_b_seal_block(hl->b, uw_bb);
    mir_b_seal_block(hl->b, cont_bb);
    mir_b_switch_to(hl->b, uw_bb);
    for (uint32_t k = param_idx; k > 0; k--) {
      const uint32_t fi = k - 1;
      if (fi >= rec_def->fields.len) continue;
      const MsTy fms = ms_ty_subst(&cx->program->types, rec_def->fields.ptr[fi].ty, dsubst.vars, dsubst.args, dsubst.count);
      const MirTy fty = mir_b_ty(hl->b, prev_args[fi]);
      if (fms != MS_TY_NONE && ms_check_holds_resource(cx->program, fms)) {
        const uint32_t closer = lower_resource_closer(cx, fms, fty);
        if (closer != MIR_NONE) {
          const MirValue fslot = mir_b_slot_with(hl->b, fty, prev_args[fi], false);
          (void)mir_b_call_rt(hl->b, lower_rt_extern(cx, "msrt_shield_enter", NULL, 0, MIR_VOID, false), NULL, 0);
          (void)mir_b_call1(hl->b, closer, fslot);
          (void)mir_b_call_rt(hl->b, lower_rt_extern(cx, "msrt_shield_exit", NULL, 0, MIR_VOID, false), NULL, 0);
        }
      }
    }
    hl_emit_unwind_exit(hl);
    mir_b_switch_to(hl->b, cont_bb);
  } else {
    hl_emit_unwind_check(hl);
  }
  /* Write back any record field mutated in place by a field default (e.g. `mark(counter, 3)`). */
  for (uint32_t k = 0; k < hfn->nparams; k++) {
    if (mut_slots[k] != MIR_NONE) {
      ((MirValue *)(uintptr_t)prev_args)[k] = mir_b_load(hl->b, mut_slots[k], mut_tys[k]);
    }
  }
  if (thunk_ret != dst_ty && err_out != NULL && err_ty_out != NULL) {
    *err_out = res;
    *err_ty_out = thunk_ret;
    return res;
  }
  return dst_ty == MIR_VOID ? mir_b_unit(hl->b) : res;
}

static bool hl_lifted_default_ok(Lower *cx, MirTy target_ty, uint32_t def_mod, MsParams prev, MsTy self_ty,
                                 const MsExpr *def_expr) {
  if (def_expr == NULL || def_mod >= cx->program->modules.len || target_ty == MIR_NONE) return false;
  if (prev.len + (self_ty != MS_TY_NONE ? 1u : 0u) > 16) return false;
  HirProgram *hir = ms_hir_attach(cx->program);
  const uint32_t hid = ms_hir_build_default_func(hir, cx->program, def_mod, prev, NULL, self_ty, def_expr);
  if (hid == HIR_NO_FUNC || hid >= hir->funcs.len) return false;
  const HirFunc *hfn = &hir->funcs.ptr[hid];
  const LowerSubst empty = {0};
  const MirTy drecv = self_ty != MS_TY_NONE ? lower_type(cx, &empty, self_ty) : MIR_VOID;
  if (self_ty != MS_TY_NONE && drecv == MIR_NONE) return false;
  MirTy thunk_ret = MIR_NONE;
  if (!hl_default_thunk_ret(cx, hfn, &cx->program->modules.ptr[def_mod].facts, &empty, drecv, target_ty, MIR_NONE,
                            &thunk_ret) ||
      thunk_ret != target_ty) {
    return false;
  }
  MirParam mp[16];
  if (hl_default_fill_params(cx, hfn, &empty, drecv, mp, 16) == UINT32_MAX) return false;
  const MirFunc fake_stub = {.params = mp, .nparams = hfn->nparams, .ret = thunk_ret};
  return hir_func_ineligible(cx, NULL, &fake_stub, &empty, hfn, drecv) == NULL;
}

static MirValue hl_lifted_default_emit(Lower *cx, MirBuilder *b, MirTy target_ty, uint32_t def_mod, MsParams prev,
                                       MsTy self_ty, const MsExpr *def_expr, const MirValue *prev_args) {
  HirProgram *hir = ms_hir_attach(cx->program);
  const uint32_t hid = ms_hir_build_default_func(hir, cx->program, def_mod, prev, NULL, self_ty, def_expr);
  const HirFunc *hfn = &hir->funcs.ptr[hid];
  const LowerSubst empty = {0};
  const MirTy drecv = self_ty != MS_TY_NONE ? lower_type(cx, &empty, self_ty) : MIR_VOID;
  MirParam *mp = hfn->nparams > 0 ? MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, hfn->nparams) : NULL;
  (void)hl_default_fill_params(cx, hfn, &empty, drecv, mp, hfn->nparams);
  const MsName nm = lower_fmt_name(cx, "lifted_def.%u.%u.%u", def_mod, def_expr->id, (unsigned)cx->module->funcs.len);
  const uint32_t slot = (uint32_t)cx->module->funcs.len;
  mir_func_list_push(&cx->module->funcs,
                     (MirFunc){.name = nm, .display = nm, .loc = {.file = lower_file(cx, def_mod)},
                               .params = mp, .nparams = hfn->nparams, .ret = target_ty, .linkage = ML_INTERNAL});
  const MirFunc stub = cx->module->funcs.ptr[slot];
  (void)hl_lower_body_into(cx, NULL, &stub, slot, &empty, hfn, drecv, false);
  MirValue cargs[16];
  for (uint32_t k = 0; k < hfn->nparams; k++) cargs[k] = prev_args[k];
  return mir_b_call(b, slot, cargs, hfn->nparams);
}

MirValue hl_emit_fallible_default_unwrap(HirLowerCtx *hl, const HirTerm *t, const MirFunc *cf, uint32_t param_idx,
                                         MirTy dst_ty, MirValue err_res, MirTy err_rty, const MirValue *args,
                                         const MirValue *dbslots, const MirTy *dbtys, uint32_t dnbox) {
  uint32_t ralt = 0;
  (void)lower_result_def(hl->cx->module, err_rty, &ralt);
  const MirValue is_ok = mir_b_icmp(hl->b, MCC_EQ, mir_b_alt_tag(hl->b, err_res), mir_b_iconst(hl->b, 0));
  const MirBlock ok_bb = mir_b_new_block(hl->b), err_bb = mir_b_new_block(hl->b);
  mir_b_cond(hl->b, is_ok, ok_bb, err_bb);
  mir_b_seal_block(hl->b, ok_bb);
  mir_b_seal_block(hl->b, err_bb);
  mir_b_switch_to(hl->b, err_bb);
  const MirValue conv_err = hl_convert_result_alt(hl, err_res, dst_ty);
  for (uint32_t k = 0; k < dnbox; k++) {
    if (mir_needs_drop(hl->cx->module, dbtys[k])) mir_b_drop(hl->b, mir_b_take(hl->b, dbslots[k], dbtys[k]));
  }
  for (uint32_t k = 0; k < param_idx; k++) {
    if (cf->params[k].mode == MM_MOVE && mir_needs_drop(hl->cx->module, cf->params[k].ty)) mir_b_drop(hl->b, args[k]);
  }
  hl_store_place(hl, t->dst, conv_err);
  mir_b_jmp(hl->b, hl->mblocks[t->target]);
  mir_b_switch_to(hl->b, ok_bb);
  const MirValue ok_val = mir_b_alt_take(hl->b, err_res, ralt, 0, 0, cf->params[param_idx].ty);
  mir_b_alt_release(hl->b, err_res, ralt, 0, 1u);
  return ok_val;
}
