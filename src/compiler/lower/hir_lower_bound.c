/* compiler/lower/hir_lower_bound.c: HIR lowering for function values, bound methods, and default arguments. */
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

static void hl_drop_unlifted_args(Lower *cx, MirBuilder *b, const MirValue *args, const MirValue *drop_flags,
                                  uint32_t count, MsTy fn_ms) {
  for (uint32_t i = 0; i < count; i++) {
    if (drop_flags[i] == MIR_NONE) continue;
    const MirTy ty = mir_b_ty(b, args[i]);
    const MsTy pms = hl_fn_param_ms(cx, fn_ms, i);
    if (hl_type_has_closer(cx, ty, pms)) {
      const MirBlock drop_bb = mir_b_new_block(b), done_bb = mir_b_new_block(b);
      mir_b_br_if(b, drop_flags[i], drop_bb, NULL, 0, done_bb, NULL, 0);
      mir_b_seal_block(b, drop_bb);
      mir_b_switch_to(b, drop_bb);
      hl_release_moved_param(cx, b, args[i], ty, pms);
      mir_b_jmp(b, done_bb);
      mir_b_seal_block(b, done_bb);
      mir_b_switch_to(b, done_bb);
    } else {
      (void)mir_b_emit2(b, MOP_Drop, drop_flags[i], args[i], mir_imm_none(), MIR_NONE);
    }
  }
}

typedef struct HlUnliftCtx {
  const MirFunc *stub;
  const MirFunc *callee;      /* NULL for interface op (use msig) */
  const MirMethodSig *msig;   /* non-NULL for interface op */
  uint32_t arg_off;           /* 0 for fn_val, 1 for bound method (args[0] = cap0) */
  MirValue cap_drop;          /* cloned cap0 to drop on unwind, or MIR_NONE */
  MsTy cap_ms;
  MsTy fn_ms;
  const MirValue *pvals;
  const MirValue *args;
  const MirValue *drop_flags;
  uint32_t cur;
} HlUnliftCtx;

static void hl_emit_unlift_unwind(Lower *cx, MirBuilder *b, const HlUnliftCtx *uc) {
  if (uc == NULL) { lower_ret_undef(b, false); return; }
  if (uc->cap_drop != MIR_NONE) hl_release_moved_param(cx, b, uc->cap_drop, mir_b_ty(b, uc->cap_drop), uc->cap_ms);
  hl_drop_unlifted_args(cx, b, uc->args + uc->arg_off, uc->drop_flags, uc->cur, uc->fn_ms);
  for (uint32_t k = 0; k < uc->cur; k++) {
    const MirParam *cp = uc->callee != NULL ? &uc->callee->params[k + uc->arg_off] : NULL;
    const bool arg_moved = cp != NULL ? (cp->mode == MM_MOVE) : (uc->msig != NULL && mir_owns(uc->msig->owned, k));
    const MsTy pms = hl_fn_param_ms(cx, uc->fn_ms, k);
    if (arg_moved) {
      hl_release_moved_param(cx, b, uc->args[k + uc->arg_off], cp != NULL ? cp->ty : uc->msig->params[k], pms);
    } else if (uc->stub->params[k + 1].mode == MM_MOVE) {
      hl_release_moved_param(cx, b, uc->pvals[k + 1], uc->stub->params[k + 1].ty, pms);
    }
  }
  for (uint32_t k = uc->cur + 1; k + 1 < uc->stub->nparams; k++) {
    if (uc->stub->params[k + 1].mode == MM_MOVE) {
      hl_release_moved_param(cx, b, uc->pvals[k + 1], uc->stub->params[k + 1].ty, hl_fn_param_ms(cx, uc->fn_ms, k));
    }
  }
  lower_ret_undef(b, false);
}

static void hl_emit_bound_clone_unwind(Lower *cx, MirBuilder *b, const MirFunc *stub, const MirValue *pvals, MsTy fn_ms) {
  if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
  const MirBlock ok_bb = lower_branch_fail(b, mir_b_call_rt(b, cx->unwinding, NULL, 0), true, true);
  for (uint32_t k = 1; k < stub->nparams; k++) {
    if (stub->params[k].mode == MM_MOVE) {
      hl_release_moved_param(cx, b, pvals[k], stub->params[k].ty, hl_fn_param_ms(cx, fn_ms, k - 1));
    }
  }
  lower_ret_undef(b, false);
  mir_b_switch_to(b, ok_bb);
}

static void hl_release_unconsumed_params(Lower *cx, MirBuilder *b, const MirFunc *stub, const MirValue *pvals,
                                         uint32_t nargs, const MirFunc *cf, const MirMethodSig *msig, uint32_t arg_off,
                                         MsTy fn_ms) {
  for (uint32_t i = 0; i < nargs; i++) {
    const bool callee_moves = cf != NULL ? cf->params[i + arg_off].mode == MM_MOVE
                                         : (msig != NULL && mir_owns(msig->owned, i));
    if (stub->params[i + 1].mode == MM_MOVE && !callee_moves) {
      hl_release_moved_param(cx, b, pvals[i + 1], stub->params[i + 1].ty, hl_fn_param_ms(cx, fn_ms, i));
    }
  }
}

/* Unlift a defaulted parameter `Opt[T]` in a forwarding/bound-method thunk back to `T`. */
static MirValue hl_unlift_opt_arg(Lower *cx, MirBuilder *b, MirValue arg, MirTy want_ty, MirMode want_mode,
                                  uint32_t def_mod, MsParams prev, MsTy self_ty, const MsExpr *def_expr,
                                  const MirValue *prev_args, MirValue *drop_flag_out, const HlUnliftCtx *uc) {
  if (drop_flag_out != NULL) *drop_flag_out = MIR_NONE;
  const bool stub_moves = uc != NULL && uc->stub != NULL && uc->cur + 1u < uc->stub->nparams &&
                          uc->stub->params[uc->cur + 1u].mode == MM_MOVE;
  const MirTy arg_ty = mir_b_ty(b, arg);
  if (arg_ty == want_ty) {
    if (!stub_moves && want_mode == MM_MOVE && mir_needs_clone(cx->module, want_ty)) {
      const MirValue cl = mir_b_clone(b, arg, want_ty);
      if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
      const MirBlock ok_bb = lower_branch_fail(b, mir_b_call_rt(b, cx->unwinding, NULL, 0), true, true);
      hl_emit_unlift_unwind(cx, b, uc);
      mir_b_switch_to(b, ok_bb);
      return cl;
    }
    return arg;
  }
  if (arg_ty == MIR_PTR && want_ty != MIR_PTR) {
    MirValue loaded = mir_b_load(b, arg, want_ty);
    if (want_mode == MM_MOVE && mir_needs_clone(cx->module, want_ty)) {
      loaded = mir_b_clone(b, loaded, want_ty);
      if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
      const MirBlock ok_bb = lower_branch_fail(b, mir_b_call_rt(b, cx->unwinding, NULL, 0), true, true);
      hl_emit_unlift_unwind(cx, b, uc);
      mir_b_switch_to(b, ok_bb);
    }
    return loaded;
  }
  const MirValue is_some = mir_b_opt_is_some(b, arg);
  const LowerPick pk = lower_pick_begin(b, is_some, want_ty, want_mode);
  MirValue some_v = (want_mode == MM_MOVE && stub_moves) ? mir_b_opt_unbox(b, arg, want_ty)
                                                         : mir_b_opt_get(b, arg, want_ty);
  if (want_mode == MM_MOVE && !stub_moves && mir_needs_clone(cx->module, want_ty)) {
    some_v = mir_b_clone(b, some_v, want_ty);
    if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
    const MirBlock ok_bb = lower_branch_fail(b, mir_b_call_rt(b, cx->unwinding, NULL, 0), true, true);
    hl_emit_unlift_unwind(cx, b, uc);
    mir_b_switch_to(b, ok_bb);
  }
  lower_pick_else(b, &pk, some_v);
  const LowerSubst empty_subst = {0};
  HirLowerCtx mini = {.cx = cx,
                      .facts = def_mod < cx->program->modules.len ? &cx->program->modules.ptr[def_mod].facts : NULL,
                      .subst = &empty_subst,
                      .b = b,
                      .unwind_bb = MIR_NONE};
  MirValue def_v = hl_emit_literal_expr(&mini, def_mod, def_expr, want_ty);
  const bool is_lit = def_v != MIR_NONE;
  MirBlock unw_bb = MIR_NONE;
  if (!is_lit) {
    unw_bb = mir_b_new_block(b);
    mir_b_func(b)->blocks.ptr[unw_bb].cold = true;
    mini.unwind_bb = unw_bb;
    mini.has_drop_unwind = true;
    if (def_expr == NULL || (self_ty == MS_TY_NONE && prev.len == 0)) {
      def_v = hl_emit_default_val(&mini, def_mod, def_expr, want_ty);
    } else {
      const MirTy drecv = self_ty != MS_TY_NONE ? lower_type(cx, &empty_subst, self_ty) : MIR_VOID;
      uint32_t nparams = 0;
      const uint32_t slot = hl_build_default_thunk(cx, def_mod, def_expr, prev, NULL, self_ty, &empty_subst, drecv,
                                                   want_ty, MS_NAME_EMPTY, b, prev_args, NULL, &nparams, NULL);
      def_v = mir_b_call(b, slot, prev_args, nparams);
      if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
      const MirValue unw = mir_b_call_rt(b, cx->unwinding, NULL, 0);
      const MirBlock ok_bb = mir_b_new_block(b);
      mir_b_br_if(b, unw, unw_bb, NULL, 0, ok_bb, NULL, 0);
      mir_b_seal_block(b, ok_bb);
      mir_b_switch_to(b, ok_bb);
    }
  }
  if (is_lit && want_ty == MIR_STR && want_mode == MM_MOVE) def_v = mir_b_clone(b, def_v, MIR_STR);
  const MirValue out = lower_pick_end(b, &pk, def_v);
  if (unw_bb != MIR_NONE) {
    const MirBlock resume_bb = b->cur;
    mir_b_seal_block(b, unw_bb);
    mir_b_switch_to(b, unw_bb);
    hl_emit_unlift_unwind(cx, b, uc);
    mir_b_switch_to(b, resume_bb);
  }
  const MsTy want_ms = uc != NULL ? hl_fn_param_ms(cx, uc->fn_ms, uc->cur) : MS_TY_NONE;
  if (drop_flag_out != NULL && !is_lit && want_mode == MM_BORROW && hl_type_needs_release(cx, want_ty, want_ms)) {
    *drop_flag_out = mir_b_icmp(b, MCC_EQ, mir_b_alt_tag(b, arg), mir_b_iconst(b, MIR_OPT_NONE));
  }
  return out;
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

static MirValue *hl_closure_begin(Lower *cx, MirBuilder *b, MirTy fn_ty, const LowerCapture *caps, uint32_t ncaps,
                                  uint32_t file, uint32_t *slot_out, MirFunc *stub_out, MirValue stack_p[17]) {
  const uint32_t slot = lower_closure_func(cx, fn_ty, caps, ncaps);
  const MirFunc stub = cx->module->funcs.ptr[slot];
  mir_b_init(b, cx->module, stub.name, stub.params, stub.nparams, stub.ret);
  b->func.loc.file = file;
  b->func.ret_borrowed = stub.ret_borrowed;
  b->func.captures = stub.captures;
  b->func.ncaptures = stub.ncaptures;
  MirValue *pvals = stub.nparams <= 17 ? stack_p : ms_alloc(stub.nparams * sizeof *pvals);
  mir_b_params(b, pvals, stub.nparams);
  *slot_out = slot;
  *stub_out = stub;
  return pvals;
}

static MirValue hl_closure_finish(Lower *cx, MirBuilder *parent_b, MirBuilder *b, uint32_t slot, MirTy fn_ty,
                                  MirValue res, MirValue *pvals, MirValue *stack_p, const MirValue *cap_vals,
                                  uint32_t ncaps) {
  mir_b_ret(b, b->func.ret == MIR_VOID ? MIR_NONE : res);
  if (pvals != stack_p) ms_free(pvals);
  (void)lower_install_built(cx, slot, b, true, MFK_CLOSURE, ML_INTERNAL);
  return mir_b_emit(parent_b, MOP_ClosureNew, cap_vals, ncaps, mir_imm_func(slot), fn_ty);
}

MirValue hl_emit_fn_val(HirLowerCtx *hl, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty) {
  if (dst_ty == MIR_VOID) return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
  Lower *cx = hl->cx;
  const MirTyData *d = mir_ty_data(cx->module, dst_ty);
  const MsSymbolId id = fn_symbol_at(cx, ref->decl);
  const MsSymbol *named = &cx->program->symbols.ptr[id];
  MirBuilder b;
  uint32_t slot = MIR_NONE;
  MirFunc stub;
  MirValue stack_p[17];
  MirValue *pvals = hl_closure_begin(cx, &b, dst_ty, NULL, 0, lower_file(cx, named->module), &slot, &stub, stack_p);

  const MsTy raw_fn = ms_facts_type(hl->facts, rv->ref_id);
  const MsTy fn_ms = raw_fn != MS_TY_NONE ? lower_apply_subst(cx, hl->subst, raw_fn) : MS_TY_NONE;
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
    for (uint32_t i = 0; i < argc; i++) {
      if (stub.params[i + 1].mode == MM_MOVE) {
        hl_release_moved_param(cx, &b, pvals[i + 1], stub.params[i + 1].ty, hl_fn_param_ms(cx, fn_ms, i));
      }
    }
  } else if (named->decl != NULL && named->decl->kind == MS_D_FN && named->decl->u.fn.bodiless) {
    const MsSpan fn_nm = ms_names_span(cx->program->names, named->name);
    if (ms_span_is_text(fn_nm, "panic")) {
      const MirTy stys[1] = {MIR_STR};
      (void)mir_b_call_rt(&b, mir_extern_get(cx->module, ms_span_of_text("msrt_panic"), stys, 1, MIR_VOID, false, MR_POSTS_FAULT),
                          &pvals[1], 1);
      res = stub.ret == MIR_VOID ? MIR_NONE : mir_b_emit0(&b, MOP_Const, (MirImm){.tag = MI_NONE, .a = 1u}, stub.ret);
    } else if (ms_span_is_text(fn_nm, "map_from_entries")) {
      HirLowerCtx mini = {.cx = cx, .facts = hl->facts, .subst = hl->subst, .b = &b, .unwind_bb = MIR_NONE};
      res = hl_emit_map_from_entries(&mini, pvals[1], stub.ret, true);
    } else {
      if (pvals != stack_p) ms_free(pvals);
      (void)lower_install_built(cx, slot, &b, false, MFK_CLOSURE, ML_INTERNAL);
      (void)lower_fail(cx, "cannot take function value of intrinsic '%.*s'", (int)fn_nm.len, (const char *)fn_nm.ptr);
      return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), dst_ty);
    }
  } else {
    uint32_t callee = MIR_NONE;
    if (!hl_resolve_fn_val_callee(cx, hl->facts, hl->subst, rv->ref_id, id, &callee) || callee == MIR_NONE) {
      if (pvals != stack_p) ms_free(pvals);
      (void)lower_install_built(cx, slot, &b, false, MFK_CLOSURE, ML_INTERNAL);
      const MsSpan fn_nm = ms_names_span(cx->program->names, named->name);
      (void)lower_fail(cx, "cannot resolve function value '%.*s'", (int)fn_nm.len, (const char *)fn_nm.ptr);
      return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), dst_ty);
    }
    const MirFunc *cf = &cx->module->funcs.ptr[callee];
    b.func.display = cf->display;
    MirValue stack_a[16], stack_df[16];
    MirValue *args = d->nargs <= 16 ? stack_a : ms_alloc((d->nargs + 1u) * sizeof *args);
    MirValue *drop_flags = d->nargs <= 16 ? stack_df : ms_alloc((d->nargs + 1u) * sizeof *drop_flags);
    for (uint32_t i = 0; i < d->nargs; i++) {
      cf = &cx->module->funcs.ptr[callee];
      const MsParam *p = i < named->decl->u.fn.params.len ? named->decl->u.fn.params.ptr[i] : NULL;
      const MsParams prev = {.ptr = named->decl->u.fn.params.ptr, .len = i};
      const HlUnliftCtx uc = {&stub, cf, NULL, 0, MIR_NONE, MS_TY_NONE, fn_ms, pvals, args, drop_flags, i};
      args[i] = hl_unlift_opt_arg(cx, &b, pvals[i + 1], cf->params[i].ty, (MirMode)cf->params[i].mode, named->module,
                                  prev, MS_TY_NONE, p != NULL ? p->def : NULL, args, &drop_flags[i], &uc);
    }
    cf = &cx->module->funcs.ptr[callee];
    res = hl_clone_borrowed_ret(cx, &b, mir_b_call(&b, callee, args, d->nargs), cf->ret_borrowed, cf->ret_view, &stub);
    hl_drop_unlifted_args(cx, &b, args, drop_flags, d->nargs, fn_ms);
    hl_release_unconsumed_params(cx, &b, &stub, pvals, d->nargs, cf, NULL, 0, fn_ms);
    if (args != stack_a) ms_free(args);
    if (drop_flags != stack_df) ms_free(drop_flags);
  }
  return hl_closure_finish(cx, hl->b, &b, slot, dst_ty, res, pvals, stack_p, NULL, 0);
}

static bool hl_bound_is_len_or_empty(Lower *cx, const MsExpr *expr, MirTy rty, bool *is_empty_out) {
  if (expr == NULL || expr->kind != MS_E_MEMBER) return false;
  const MsSpan nm = ms_names_span(cx->program->names, expr->u.member.name);
  const bool is_len = ms_span_is_text(nm, "length"), is_emp = ms_span_is_text(nm, "is_empty");
  if (!is_len && !is_emp) return false;
  const MirTyData *rd = mir_ty_data(cx->module, rty);
  if (rty != MIR_STR && !mir_ty_is_list(cx->module, rty, NULL) &&
      !(rd != NULL && rd->kind == MK_TYPE && cx->module->type_defs.ptr[rd->id].bytes)) {
    return false;
  }
  if (is_empty_out != NULL) *is_empty_out = is_emp;
  return true;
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
  const uint32_t callee = lower_method_function(cx, entry, recv_ms, NULL, 0, fn_ms, NULL, 0, false);
  if (callee == MIR_NONE) return false;
  if (callee_out != NULL) *callee_out = callee;
  if (mutating_out != NULL) *mutating_out = entry->source->mutating;
  return true;
}

static const MsMethod *hl_iface_op_decl(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsExpr *mem,
                                        const MsRef *ref, uint32_t mid, uint32_t *mod_out) {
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
  if (m != NULL && mod_out != NULL) *mod_out = cx->program->symbols.ptr[sym].module;
  return m;
}

static const MsExpr *hl_iface_op_default(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsExpr *mem,
                                         const MsRef *ref, uint32_t mid, uint32_t param_idx, uint32_t *mod_out) {
  const MsMethod *m = hl_iface_op_decl(cx, facts, subst, mem, ref, mid, mod_out);
  if (m == NULL || param_idx >= m->func.params.len) return NULL;
  return m->func.params.ptr[param_idx]->def;
}

/* Acquire the receiver value/address for a bound method closure and record scoping/closer metadata. */
static MirValue hl_acquire_bound_recv(HirLowerCtx *hl, const HirRvalue *rv, bool mutating, MirTy *cap_ty_out,
                                      bool *scoped_out, bool *deny_clone_out, MirCaptureCloser **closers_out,
                                      uint32_t *nclosers_out) {
  const bool is_temp = rv->a.place < hl->hfn->places.len &&
                       (hl->hfn->locals.ptr[hl->hfn->places.ptr[rv->a.place].root].flags & HIR_LF_TEMP) != 0;
  const bool escapes = ms_facts_use(hl->facts, rv->ref_id) == MS_USE_MOVE || is_temp;
  *scoped_out = false;
  *deny_clone_out = false;
  *closers_out = NULL;
  *nclosers_out = 0;
  if (mutating) {
    *cap_ty_out = MIR_PTR;
    *scoped_out = true;
    return hl_var_arg_addr(hl, rv->a.place);
  }
  MirTy rty = MIR_NONE;
  MirValue recv = hl_deref_val(hl, hl_eval_op(hl, rv->a, MIR_NONE, escapes && rv->a.mode == HIR_MOVE), &rty);
  *cap_ty_out = rty;
  const MsTy raw_ct = rv->a.ast != 0 ? ms_facts_type(hl->facts, rv->a.ast) : MS_TY_NONE;
  const MsTy ct = raw_ct != MS_TY_NONE
                      ? ms_ty_subst(&hl->cx->program->types, raw_ct, hl->subst->vars, hl->subst->args, hl->subst->count)
                      : MS_TY_NONE;
  const bool is_res = ct != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, ct);
  const bool owns = mir_needs_clone(hl->cx->module, rty) || is_res;
  if (owns && !escapes) {
    *scoped_out = true;
  } else if (escapes && rv->a.mode == HIR_MOVE) {
    if (owns && ct != MS_TY_NONE && !ms_check_property(hl->cx->program, ct, MS_PROPERTY_CLONABLE)) {
      *deny_clone_out = true;
    }
    if (is_res) {
      const uint32_t cl = lower_resource_closer(hl->cx, ct, rty);
      if (cl != MIR_NONE) {
        MirCaptureCloser *arr = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirCaptureCloser, 1);
        arr[0] = (MirCaptureCloser){0, cl};
        *closers_out = arr;
        *nclosers_out = 1;
      }
    }
  } else if (escapes && mir_needs_clone(hl->cx->module, rty)) {
    recv = hl_emit_clone(hl, recv, rty);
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
  const MsMethodEntry *op_entry = NULL;
  if (ref->kind == MS_REF_METHOD) {
    (void)hl_bound_resolve_method(cx, hl->facts, hl->subst, rv, ref, &callee, &mutating);
  } else if (ref->kind == MS_REF_OPERATION &&
             !hl_bound_resolve_op(cx, hl->facts, hl->subst, rv, &callee, &mutating, &op_entry)) {
    const MsMethod *op_decl = hl_iface_op_decl(cx, hl->facts, hl->subst, mem, ref, ref->index, NULL);
    mutating = op_decl != NULL && op_decl->mutating;
  }

  MirTy cap_ty = MIR_VOID;
  bool scoped = false;
  bool deny_clone = false;
  MirCaptureCloser *closers = NULL;
  uint32_t nclosers = 0;
  const MirValue recv = hl_acquire_bound_recv(hl, rv, mutating, &cap_ty, &scoped, &deny_clone, &closers, &nclosers);
  MirBuilder b;
  uint32_t slot = MIR_NONE;
  MirFunc stub;
  MirValue stack_p[17];
  const LowerCapture cap = {.kind = MS_REF_LOCAL, .ty = cap_ty};
  MirValue *pvals = hl_closure_begin(cx, &b, dst_ty, &cap, 1,
                                     ref->kind == MS_REF_METHOD ? lower_file(cx, ref->decl.module) : MIR_NONE, &slot,
                                     &stub, stack_p);
  b.func.capture_closers = closers;
  b.func.ncapture_closers = nclosers;
  b.func.scoped = scoped;
  b.func.deny_clone = deny_clone;
  MirValue cap0 = mir_b_closure_cap(&b, pvals[0], 0, cap_ty);

  const MsTy raw_fn = ms_facts_type(hl->facts, rv->ref_id);
  const MsTy fn_ms = raw_fn != MS_TY_NONE ? lower_apply_subst(cx, hl->subst, raw_fn) : MS_TY_NONE;
  const MsTy raw_ct = rv->a.ast != 0 ? ms_facts_type(hl->facts, rv->a.ast) : MS_TY_NONE;
  const MsTy recv_ms = raw_ct != MS_TY_NONE ? ms_ty_unref(&cx->program->types, lower_apply_subst(cx, hl->subst, raw_ct)) : MS_TY_NONE;
  MirValue res = MIR_NONE;
  bool is_empty = false;
  if (d->nargs == 0 && !mutating && hl_bound_is_len_or_empty(cx, mem, cap_ty, &is_empty)) {
    res = hl_emit_len_or_empty_val(cx, &b, cap0, cap_ty, stub.ret, is_empty);
  } else if (ref->kind == MS_REF_OPERATION && callee == MIR_NONE) {
    MirTy iface_ty = cap_ty;
    if (mutating) {
      const MirTy expected = hl_post_conv_mty(cx, hl->facts, hl->subst, hl->hfn, rv->a, hl->receiver_mty);
      const MirTyData *ed = expected != MIR_NONE ? mir_ty_data(cx->module, expected) : NULL;
      iface_ty = ed != NULL && ed->kind == MK_REF ? ed->elem : expected;
    }
    const MirTyData *rd = mir_ty_data(cx->module, iface_ty);
    const uint32_t mid = hl_member_op_index(cx, hl->facts, hl->subst, mem, ref->index);
    const MirMethodSig *msig = &cx->module->ifaces.ptr[rd->id].methods[mid];
    MirValue stack_a[17], stack_df[16];
    MirValue *args = d->nargs + 1 <= 17 ? stack_a : ms_alloc((d->nargs + 1u) * sizeof *args);
    MirValue *drop_flags = d->nargs <= 16 ? stack_df : ms_alloc((d->nargs + 1u) * sizeof *drop_flags);
    MirValue self_val = mutating ? mir_b_load(&b, cap0, iface_ty) : cap0;
    MirValue cap_drop = MIR_NONE;
    if (!mutating && msig->consumes && mir_needs_clone(cx->module, iface_ty)) {
      self_val = mir_b_clone(&b, self_val, iface_ty);
      hl_emit_bound_clone_unwind(cx, &b, &stub, pvals, fn_ms);
      if (mir_needs_drop(cx->module, iface_ty)) cap_drop = self_val;
    }
    args[0] = self_val;
    const bool place_read = msig->ret == MIR_PTR && stub.ret != MIR_PTR;
    for (uint32_t i = 0; i < d->nargs; i++) {
      uint32_t dmod = ref->decl.module;
      const MsExpr *def = hl_iface_op_default(cx, hl->facts, hl->subst, mem, ref, mid, i, &dmod);
      const MirMode want_mode = mir_owns(msig->owned, i) ? MM_MOVE : MM_BORROW;
      MirTy want_ty = msig->params[i];
      if (place_read && want_ty == MIR_PTR) {
        const MirTy pty = mir_b_ty(&b, pvals[i + 1]);
        const MirTyData *pd = mir_ty_data(cx->module, pty);
        const bool lifted = fn_ms != MS_TY_NONE && i < ms_ty_param_count(&cx->program->types, fn_ms) &&
                            (ms_ty_params(&cx->program->types, fn_ms)[i].flags & MS_PARAM_LIFTED) != 0;
        want_ty = lifted && pd != NULL && pd->is_opt ? pd->elem : pty;
      }
      const HlUnliftCtx uc = {&stub, NULL, msig, 1, cap_drop, recv_ms, fn_ms, pvals, args, drop_flags, i};
      args[i + 1] = hl_unlift_opt_arg(cx, &b, pvals[i + 1], want_ty, want_mode, dmod, (MsParams){0}, MS_TY_NONE,
                                      def, args, &drop_flags[i], &uc);
    }
    if (place_read) {
      MirTy stack_g[17];
      MirTy *given = d->nargs + 1 <= 17 ? stack_g : ms_alloc((d->nargs + 1u) * sizeof *given);
      given[0] = iface_ty;
      for (uint32_t i = 0; i < d->nargs; i++) given[i + 1] = mir_b_ty(&b, args[i + 1]);
      const uint32_t reader = lower_operation_reader(cx, iface_ty, mid, mir_ty_data(cx->module, stub.ret)->is_opt,
                                                     given, d->nargs + 1, stub.ret);
      if (given != stack_g) ms_free(given);
      const MirFunc *rf = &cx->module->funcs.ptr[reader];
      res = hl_clone_borrowed_ret(cx, &b, mir_b_call(&b, reader, args, d->nargs + 1), rf->ret_borrowed, rf->ret_view,
                                  &stub);
    } else {
      res = hl_clone_borrowed_ret(cx, &b,
                                  mir_b_emit(&b, MOP_Call, args, d->nargs + 1,
                                             (MirImm){.tag = MI_METHOD, .a = rd->id, .b = mid}, stub.ret),
                                  msig->ret_borrowed, msig->ret_view, &stub);
    }
    hl_drop_unlifted_args(cx, &b, args + 1, drop_flags, d->nargs, fn_ms);
    hl_release_unconsumed_params(cx, &b, &stub, pvals, d->nargs, NULL, msig, 1, fn_ms);
    if (args != stack_a) ms_free(args);
    if (drop_flags != stack_df) ms_free(drop_flags);
  } else if (ref->kind == MS_REF_NATIVE) {
    res = hl_emit_bound_native(hl, rv, ref, dst_ty, &b, cap0, pvals);
    const MsTyParam *fp = fn_ms != MS_TY_NONE ? ms_ty_params(&cx->program->types, fn_ms) : NULL;
    const size_t fp_len = fp != NULL ? ms_ty_param_count(&cx->program->types, fn_ms) : 0;
    for (uint32_t i = 0; i < d->nargs && i < fp_len; i++) {
      if (stub.params[i + 1].mode == MM_MOVE && (fp[i].flags & MS_PARAM_MOVE) == 0) {
        hl_release_moved_param(cx, &b, pvals[i + 1], stub.params[i + 1].ty, fp[i].ty);
      }
    }
  } else if (callee == MIR_NONE) {
    if (pvals != stack_p) ms_free(pvals);
    (void)lower_install_built(cx, slot, &b, false, MFK_CLOSURE, ML_INTERNAL);
    (void)lower_fail(cx, "cannot resolve bound method value");
    return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), dst_ty);
  } else {
    const MirFunc *cf = &cx->module->funcs.ptr[callee];
    b.func.display = cf->display;
    const MsMethodEntry *entry = op_entry != NULL ? op_entry : ms_check_method_at(cx->program, ref->decl.module, ref->decl.node);
    const uint32_t entry_mod = entry != NULL ? entry->module : ref->decl.module;
    MirValue stack_a[17], stack_df[16];
    MirValue *args = d->nargs + 1 <= 17 ? stack_a : ms_alloc((d->nargs + 1u) * sizeof *args);
    MirValue *drop_flags = d->nargs <= 16 ? stack_df : ms_alloc((d->nargs + 1u) * sizeof *drop_flags);
    MirValue cap_drop = MIR_NONE;
    if (!mutating && cf->params[0].mode == MM_MOVE && mir_needs_clone(cx->module, cap_ty)) {
      cap0 = mir_b_clone(&b, cap0, cap_ty);
      hl_emit_bound_clone_unwind(cx, &b, &stub, pvals, fn_ms);
      if (hl_type_needs_release(cx, cap_ty, recv_ms)) cap_drop = cap0;
    }
    args[0] = cap0;
    for (uint32_t i = 0; i < d->nargs; i++) {
      cf = &cx->module->funcs.ptr[callee];
      const MsParam *p = entry != NULL && i < entry->source->func.params.len ? entry->source->func.params.ptr[i] : NULL;
      const MsParams prev = {.ptr = entry != NULL ? entry->source->func.params.ptr : NULL, .len = entry != NULL ? i : 0};
      const HlUnliftCtx uc = {&stub, cf, NULL, 1, cap_drop, recv_ms, fn_ms, pvals, args, drop_flags, i};
      args[i + 1] = hl_unlift_opt_arg(cx, &b, pvals[i + 1], cf->params[i + 1].ty, (MirMode)cf->params[i + 1].mode,
                                      entry_mod, prev, entry != NULL ? entry->receiver : recv_ms,
                                      p != NULL ? p->def : NULL, args, &drop_flags[i], &uc);
    }
    cf = &cx->module->funcs.ptr[callee];
    res = hl_clone_borrowed_ret(cx, &b, mir_b_call(&b, callee, args, d->nargs + 1), cf->ret_borrowed, cf->ret_view,
                                &stub);
    hl_drop_unlifted_args(cx, &b, args + 1, drop_flags, d->nargs, fn_ms);
    hl_release_unconsumed_params(cx, &b, &stub, pvals, d->nargs, cf, NULL, 1, fn_ms);
    if (args != stack_a) ms_free(args);
    if (drop_flags != stack_df) ms_free(drop_flags);
  }
  return hl_closure_finish(cx, hl->b, &b, slot, dst_ty, res, pvals, stack_p, &recv, 1);
}

MirValue hl_emit_default_val(HirLowerCtx *hl, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty) {
  const MirValue lit = hl_emit_literal_expr(hl, expr_mod, e, dst_ty);
  if (lit != MIR_NONE) return lit;
  if (e == NULL) {
    if (mir_ty_data(hl->cx->module, dst_ty)->is_opt) return mir_b_opt_none(hl->b, dst_ty);
    if (dst_ty == MIR_PTR) return mir_b_ptr_null(hl->b);
    if (dst_ty == MIR_FLOAT || dst_ty == MIR_FLOAT32) {
      return mir_b_emit0(hl->b, MOP_Const, (MirImm){.tag = MI_FLOAT, .i = 0}, dst_ty);
    }
    if (mir_is_scalar(hl->cx->module, dst_ty)) {
      return mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), dst_ty);
    }
    return mir_b_load(hl->b, mir_b_slot(hl->b, dst_ty), dst_ty);
  }
  const LowerSubst empty_subst = {0};
  const uint32_t slot = hl_build_default_thunk(hl->cx, expr_mod, e, (MsParams){0}, NULL, MS_TY_NONE, &empty_subst,
                                               MIR_VOID, dst_ty, MS_NAME_EMPTY, NULL, NULL, NULL, NULL, NULL);
  const MirValue res = mir_b_call(hl->b, slot, NULL, 0);
  hl_emit_unwind_check(hl);
  return dst_ty == MIR_VOID ? mir_b_unit(hl->b) : res;
}

typedef struct HlDropVal { MirValue val; MsTy ms; } HlDropVal;

static MirValue hl_adapt_clone(Lower *cx, MirBuilder *b, const MirTyData *from, const MirTyData *to,
                               MsTy from_ms, MsTy to_ms, const MirValue *pvals, const MirValue *args,
                               const HlDropVal *dropped, uint32_t ndropped, uint32_t cur, MirValue val, MirTy ty) {
  const MirValue cl = mir_b_clone(b, val, ty);
  if (!mir_clone_can_unwind(cx->module, ty)) return cl;
  if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
  const MirBlock ok_bb = lower_branch_fail(b, mir_b_call_rt(b, cx->unwinding, NULL, 0), true, true);
  for (uint32_t k = 0; k < ndropped; k++) hl_release_moved_param(cx, b, dropped[k].val, mir_b_ty(b, dropped[k].val), dropped[k].ms);
  for (uint32_t k = 0; k < cur; k++) {
    if (mir_owns(from->owned, k)) hl_release_moved_param(cx, b, args[k + 1], from->args[k], hl_fn_param_ms(cx, from_ms, k));
  }
  for (uint32_t k = cur; k < from->nargs; k++) {
    if (mir_owns(to->owned, k)) hl_release_moved_param(cx, b, pvals[k + 1], to->args[k], hl_fn_param_ms(cx, to_ms, k));
  }
  lower_ret_undef(b, false);
  mir_b_switch_to(b, ok_bb);
  return cl;
}

MirValue hl_emit_adapt_fn(HirLowerCtx *hl, MirValue value, MsTy from_ms, MsTy to_ms, MirTy to_ty, bool owned) {
  Lower *cx = hl->cx;
  const MirTy from_ty = mir_b_ty(hl->b, value);
  if (from_ty == to_ty) return value;
  const MirTyData *from = mir_ty_data(cx->module, from_ty), *to = mir_ty_data(cx->module, to_ty);
  const MsTy src_ms = from_ms != MS_TY_NONE ? lower_apply_subst(cx, hl->subst, from_ms) : MS_TY_NONE;
  const MsTy dst_ms = to_ms != MS_TY_NONE ? lower_apply_subst(cx, hl->subst, to_ms) : MS_TY_NONE;
  const MsTyParam *src_params = src_ms != MS_TY_NONE && ms_ty_kind(&cx->program->types, src_ms) == MS_TY_FUNCTION
                                    ? ms_ty_params(&cx->program->types, src_ms) : NULL;
  const size_t src_nparams = src_params != NULL ? ms_ty_param_count(&cx->program->types, src_ms) : 0;
  const MirValue held = (!owned && mir_needs_clone(cx->module, from_ty)) ? hl_emit_clone(hl, value, from_ty) : value;
  const LowerCapture cap = {.kind = MS_REF_LOCAL, .ty = from_ty};
  MirBuilder b;
  uint32_t slot = MIR_NONE;
  MirFunc stub;
  MirValue stack_p[17], stack_a[17];
  MirValue *pvals = hl_closure_begin(cx, &b, to_ty, &cap, 1, hl->b->func.loc.file, &slot, &stub, stack_p);
  MirValue *args = stub.nparams <= 17 ? stack_a : ms_alloc(stub.nparams * sizeof *args);
  args[0] = mir_b_closure_cap(&b, pvals[0], 0, from_ty);
  HlDropVal stack_dr[16];
  HlDropVal *dropped = from->nargs <= 16 ? stack_dr : ms_alloc((from->nargs + 1u) * sizeof *dropped);
  uint32_t ndropped = 0;
  for (uint32_t i = 0; i < from->nargs; i++) {
    const bool gives = mir_owns(to->owned, i), takes = mir_owns(from->owned, i);
    const MsTy from_pms = hl_fn_param_ms(cx, src_ms, i), to_pms = hl_fn_param_ms(cx, dst_ms, i);
    args[i + 1] = pvals[i + 1];
    if (from->args[i] != to->args[i]) {
      const MirTyData *want = mir_ty_data(cx->module, from->args[i]), *have = mir_ty_data(cx->module, to->args[i]);
      const bool lifted = src_params != NULL && i < src_nparams && (src_params[i].flags & MS_PARAM_LIFTED) != 0;
      if (want->is_opt && want->elem == to->args[i]) {
        const bool plain = !mir_needs_drop(cx->module, to->args[i]);
        const bool clones = mir_needs_clone(cx->module, to->args[i]);
        if (!gives && ((takes && clones) || (!takes && !plain && mir_ty_opt_boxed(cx->module, to->args[i])))) {
          const MirValue cl = hl_adapt_clone(cx, &b, from, to, src_ms, dst_ms, pvals, args, dropped, ndropped, i, pvals[i + 1], to->args[i]);
          args[i + 1] = mir_b_opt_some(&b, cl, from->args[i]);
          if (!takes && !plain) dropped[ndropped++] = (HlDropVal){args[i + 1], from_pms};
        } else if (plain || gives) {
          args[i + 1] = mir_b_opt_some(&b, pvals[i + 1], from->args[i]);
          if (!takes && (gives ? hl_type_needs_release(cx, to->args[i], to_pms) : !plain))
            dropped[ndropped++] = (HlDropVal){args[i + 1], from_pms};
        } else {
          args[i + 1] = mir_b_opt_view(&b, pvals[i + 1], from->args[i]);
        }
      } else if (to->args[i] == MIR_PTR && from->args[i] != MIR_PTR && !takes) {
        if (lifted && want->is_opt) {
          const MirValue loaded = mir_b_load(&b, pvals[i + 1], want->elem);
          if (!mir_needs_drop(cx->module, want->elem)) {
            args[i + 1] = mir_b_opt_some(&b, loaded, from->args[i]);
          } else if (mir_ty_opt_boxed(cx->module, want->elem)) {
            const MirValue cl = hl_adapt_clone(cx, &b, from, to, src_ms, dst_ms, pvals, args, dropped, ndropped, i, loaded, want->elem);
            args[i + 1] = mir_b_opt_some(&b, cl, from->args[i]);
            dropped[ndropped++] = (HlDropVal){args[i + 1], from_pms};
          } else {
            args[i + 1] = mir_b_opt_view(&b, loaded, from->args[i]);
          }
        } else {
          args[i + 1] = mir_b_load(&b, pvals[i + 1], from->args[i]);
        }
      } else if (have->is_opt && have->elem == from->args[i]) {
        args[i + 1] = mir_b_opt_get(&b, pvals[i + 1], from->args[i]);
        if (takes && mir_needs_clone(cx->module, from->args[i])) {
          args[i + 1] = hl_adapt_clone(cx, &b, from, to, src_ms, dst_ms, pvals, args, dropped, ndropped, i, args[i + 1], from->args[i]);
        }
        if (gives && hl_type_needs_release(cx, to->args[i], to_pms)) dropped[ndropped++] = (HlDropVal){pvals[i + 1], to_pms};
      }
    } else if (gives && !takes) {
      dropped[ndropped++] = (HlDropVal){pvals[i + 1], to_pms};
    } else if (!gives && takes && mir_needs_clone(cx->module, from->args[i])) {
      args[i + 1] = hl_adapt_clone(cx, &b, from, to, src_ms, dst_ms, pvals, args, dropped, ndropped, i, pvals[i + 1], from->args[i]);
    }
  }
  const MirValue res = mir_b_emit(&b, MOP_Call, args, from->nargs + 1, (MirImm){0}, from->elem);
  for (uint32_t i = 0; i < ndropped; i++) hl_release_moved_param(cx, &b, dropped[i].val, mir_b_ty(&b, dropped[i].val), dropped[i].ms);
  if (dropped != stack_dr) ms_free(dropped);
  if (args != stack_a) ms_free(args);
  return hl_closure_finish(cx, hl->b, &b, slot, to_ty, res, pvals, stack_p, &held, 1);
}

typedef struct HlDefaultInfo {
  const MsExpr *expr;
  MsParams prev;
  const MsDef *rec_def;
  MsTy self_ty;
  MsTy vars[16], args[16];
  uint32_t nvars;
} HlDefaultInfo;

static const MsExpr *hl_find_default_in_params(MsParams params, uint32_t idx, MsNode def_node) {
  if (def_node != 0) {
    for (size_t i = 0; i < params.len; i++) {
      if (params.ptr[i]->def != NULL && params.ptr[i]->def->id == def_node) return params.ptr[i]->def;
    }
  }
  return idx < params.len ? params.ptr[idx]->def : NULL;
}

static void hl_bind_default_tparams(Lower *cx, const LowerSubst *subst, MsSymbolId sym, MsTypeParams tparams,
                                    const MsTy *vars, size_t nvars_src, const MsTy *src_args, bool do_subst,
                                    HlDefaultInfo *out) {
  const uint32_t nt = (uint32_t)tparams.len;
  if (nt == 0 || nt > 16) return;
  const MsFacts *df = &cx->program->modules.ptr[cx->program->symbols.ptr[sym].module].facts;
  for (uint32_t k = 0; k < nt; k++) {
    out->vars[k] = (vars != NULL && k < nvars_src) ? vars[k] : ms_facts_type(df, tparams.ptr[k]->id);
    out->args[k] = do_subst ? ms_ty_subst(&cx->program->types, src_args[k], subst->vars, subst->args, subst->count) : src_args[k];
  }
  out->nvars = nt;
}

/* Resolves the default expression, preceding parameters/fields, receiver type, and generic substitution in one pass. */
static void hl_resolve_default_param(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t,
                                     const MsCall *call, uint32_t param_idx, HlDefaultInfo *out) {
  *out = (HlDefaultInfo){.self_ty = MS_TY_NONE};
  MsTyTable *types = &cx->program->types;
  const MsNode def_node = call->args[param_idx].node.node;
  const bool want_expr = call->args[param_idx].source == MS_ARG_DEFAULT;
  MsParams all = {0};
  uint32_t idx = param_idx;
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_FN) {
      all = decl->u.fn.params;
      if (decl->u.fn.type_params.len == call->type_arg_count) {
        const LowerTarget tgt = lower_symbol_target(cx, sym);
        hl_bind_default_tparams(cx, subst, sym, decl->u.fn.type_params, tgt.variables, tgt.nvariables, call->type_args, true, out);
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
      all = decl->u.type.fields;
      out->rec_def = def;
      if (dst_ms != MS_TY_NONE && ms_ty_arg_count(types, dst_ms) == decl->u.type.type_params.len) {
        hl_bind_default_tparams(cx, subst, sym, decl->u.type.type_params, def != NULL ? def->variables.ptr : NULL,
                                def != NULL ? def->variables.len : 0, ms_ty_args(types, dst_ms), false, out);
      }
    }
  } else if (call->callee.kind == MS_REF_CASE) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_ENUM && call->callee.index < decl->u.enumeration.cases.len) {
      if (want_expr) out->expr = hl_find_default_in_params(decl->u.enumeration.cases.ptr[call->callee.index]->fields, idx, def_node);
      return;
    }
  } else if (call->callee.kind == MS_REF_METHOD && param_idx > 0) {
    const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
    if (entry != NULL && entry->source != NULL) {
      all = entry->source->func.params;
      idx = param_idx - 1;
      out->self_ty = entry->receiver;
    }
  } else if (call->callee.kind == MS_REF_OPERATION && param_idx > 0) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_INTERFACE && call->callee.index < decl->u.iface.methods.len) {
      if (want_expr) out->expr = hl_find_default_in_params(decl->u.iface.methods.ptr[call->callee.index]->func.params, param_idx - 1, def_node);
      if (out->expr != NULL) return;
    }
  }
  if (all.len > 0) {
    out->prev = (MsParams){.ptr = all.ptr, .len = idx < all.len ? idx : all.len};
    if (want_expr) out->expr = hl_find_default_in_params(all, idx, def_node);
  }
  const uint32_t mod = call->args[param_idx].node.module;
  if (want_expr && out->expr == NULL && def_node != 0 && mod < cx->program->modules.len) {
    const MsModuleInfo *info = &cx->program->modules.ptr[mod];
    for (MsSymbolId id = info->symbols_from; id < info->symbols_to && out->expr == NULL; id++) {
      const MsDecl *decl = cx->program->symbols.ptr[id].decl;
      if (decl != NULL && decl->kind == MS_D_FN) out->expr = hl_find_default_in_params(decl->u.fn.params, UINT32_MAX, def_node);
      else if (decl != NULL && decl->kind == MS_D_INTERFACE) {
        for (uint32_t m = 0; m < decl->u.iface.methods.len && out->expr == NULL; m++) {
          out->expr = hl_find_default_in_params(decl->u.iface.methods.ptr[m]->func.params, UINT32_MAX, def_node);
        }
      }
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

uint32_t hl_build_default_thunk(Lower *cx, uint32_t expr_mod, const MsExpr *def, MsParams prev, const MsDef *rec_def,
                                MsTy self_ty, const LowerSubst *dsubst, MirTy drecv, MirTy thunk_ret,
                                MsName display, MirBuilder *fallback_b, const MirValue *fallback_args,
                                const HirFunc *pre_hfn, uint32_t *nparams_out, MirParam **mp_out) {
  const HirFunc *hfn = pre_hfn;
  if (hfn == NULL) {
    HirProgram *hir = ms_hir_attach(cx->program);
    const uint32_t hid = (prev.len == 0 && rec_def == NULL && self_ty == MS_TY_NONE)
                             ? ms_hir_build_expr_func(hir, cx->program, expr_mod, def)
                             : ms_hir_build_default_func(hir, cx->program, expr_mod, prev, rec_def, self_ty, def);
    if (hid == HIR_NO_FUNC || hid >= hir->funcs.len) return MIR_NONE;
    hfn = &hir->funcs.ptr[hid];
  }
  const uint32_t nparams = hfn->nparams;
  MirParam *mp = nparams > 0 ? MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, nparams) : NULL;
  for (uint32_t k = 0; k < nparams; k++) {
    const HirLocalInfo *li = &hfn->locals.ptr[k];
    MirTy pty = hl_local_mty(cx, dsubst, li, drecv);
    if (pty == MIR_NONE && fallback_b != NULL && fallback_args != NULL) pty = mir_b_ty(fallback_b, fallback_args[k]);
    mp[k] = (MirParam){(li->flags & HIR_LF_VAR) != 0 ? MIR_PTR : pty, (uint8_t)MM_BORROW};
  }
  const MsName nm = lower_fmt_name(cx, "default.%u.%u.%zu", expr_mod, def->id, (size_t)cx->module->funcs.len);
  const uint32_t slot = (uint32_t)cx->module->funcs.len;
  mir_func_list_push(&cx->module->funcs,
                     (MirFunc){.name = nm, .display = display != MS_NAME_EMPTY ? display : nm,
                               .loc = {.file = lower_file(cx, expr_mod)}, .params = mp, .nparams = nparams,
                               .ret = thunk_ret, .linkage = ML_INTERNAL});
  const MirFunc stub = cx->module->funcs.ptr[slot];
  if (!hl_lower_body_into(cx, NULL, &stub, slot, dsubst, hfn, drecv, false)) return MIR_NONE;
  if (nparams_out != NULL) *nparams_out = nparams;
  if (mp_out != NULL) *mp_out = mp;
  return slot;
}

MirValue hl_emit_default_arg(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, uint32_t param_idx,
                             MirTy dst_ty, const MirValue *prev_args, const HlConvDrop *conv_drops,
                             uint32_t nconv_drops, uint64_t owned_mask, MirValue *err_out, MirTy *err_ty_out) {
  if (err_out != NULL) *err_out = MIR_NONE;
  if (err_ty_out != NULL) *err_ty_out = MIR_NONE;
  Lower *cx = hl->cx;
  const uint32_t expr_mod = call->args[param_idx].node.module;
  HlDefaultInfo di;
  hl_resolve_default_param(cx, hl->facts, hl->subst, t, call, param_idx, &di);
  const MirValue lit = hl_emit_literal_expr(hl, expr_mod, di.expr, dst_ty);
  if (lit != MIR_NONE) return lit;
  if (di.expr == NULL) return hl_emit_default_val(hl, expr_mod, NULL, dst_ty);
  HirProgram *hir = ms_hir_attach(cx->program);
  const uint32_t hid = ms_hir_build_default_func(hir, cx->program, expr_mod, di.prev, di.rec_def, di.self_ty, di.expr);
  const HirFunc *hfn = &hir->funcs.ptr[hid];
  const LowerSubst dsubst = {di.vars, di.args, di.nvars};
  const MirTy drecv = di.self_ty != MS_TY_NONE ? lower_type(cx, &dsubst, di.self_ty) : MIR_VOID;
  const MirTy call_ret = lower_type(cx, hl->subst, ms_facts_type(hl->facts, t->ast));
  MirTy thunk_ret = dst_ty;
  (void)hl_default_thunk_ret(cx, hfn, &cx->program->modules.ptr[expr_mod].facts, &dsubst, drecv, dst_ty, call_ret, &thunk_ret);
  uint32_t nparams = 0;
  MirParam *mp = NULL;
  const uint32_t slot = hl_build_default_thunk(cx, expr_mod, di.expr, di.prev, di.rec_def, di.self_ty, &dsubst, drecv, thunk_ret,
                                               hl_default_callee_display(cx, call, MS_NAME_EMPTY), hl->b, prev_args, hfn, &nparams, &mp);
  if (slot == MIR_NONE) return MIR_NONE;
  const MsDef *rec_def = di.rec_def;
  MirValue scargs[16], smut[16];
  MirTy smty[16];
  MirValue *cargs = nparams <= 16 ? scargs : ms_alloc(nparams * sizeof *cargs);
  MirValue *mut_slots = nparams <= 16 ? smut : ms_alloc(nparams * sizeof *mut_slots);
  MirTy *mut_tys = nparams <= 16 ? smty : ms_alloc(nparams * sizeof *mut_tys);
  for (uint32_t k = 0; k < nparams; k++) {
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
  const MirValue res = mir_b_call(hl->b, slot, cargs, nparams);
  if (rec_def != NULL || owned_mask != 0 || nconv_drops > 0) {
    const MirValue unw = mir_b_call_rt(hl->b, lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false), NULL, 0);
    const MirBlock uw_bb = mir_b_new_block(hl->b), cont_bb = mir_b_new_block(hl->b);
    mir_b_cond_seal(hl->b, unw, uw_bb, cont_bb);
    mir_b_switch_to(hl->b, uw_bb);
    hl_emit_conv_drops(hl, conv_drops, nconv_drops);
    const MirTyData *rtd = rec_def != NULL ? mir_ty_data(cx->module, call_ret) : NULL;
    const MirField *rfields = rtd != NULL && rtd->kind == MK_TYPE ? cx->module->type_defs.ptr[rtd->id].fields : NULL;
    const uint32_t nrfields = rtd != NULL && rtd->kind == MK_TYPE ? cx->module->type_defs.ptr[rtd->id].nfields : 0;
    for (uint32_t k = param_idx; k > 0; k--) {
      const uint32_t fi = k - 1;
      const MirValue pv = (fi < nparams && mut_slots[fi] != MIR_NONE) ? mir_b_load(hl->b, mut_slots[fi], mut_tys[fi]) : prev_args[fi];
      const MirTy fty = mir_b_ty(hl->b, pv);
      if (rec_def != NULL) {
        if (fi >= rec_def->fields.len) continue;
        if (rfields != NULL && fi < nrfields && rfields[fi].borrowed) {
          if (mir_ty_data(cx->module, fty)->kind == MK_IFACE) mir_b_drop(hl->b, pv);
          continue;
        }
        const MsTy fms = ms_ty_subst(&cx->program->types, rec_def->fields.ptr[fi].ty, dsubst.vars, dsubst.args, dsubst.count);
        hl_release_moved_param(cx, hl->b, pv, fty, fms);
      } else if (fi < 64 && ((owned_mask >> fi) & 1u) != 0 &&
                 !((call->args[fi].flags & MS_PARAM_VAR) != 0 && fty == MIR_PTR)) {
        hl_release_moved_param(cx, hl->b, pv, fty, hl_call_arg_ms(cx, hl->facts, hl->subst, t, call, fi));
      }
    }
    for (uint32_t j = hl->inflight_len; j > 0; j--)
      if (hl->inflight[j - 1].slot_ty != MIR_NONE)
        mir_b_drop(hl->b, mir_b_take(hl->b, hl->inflight[j - 1].val, hl->inflight[j - 1].slot_ty));
    const uint32_t saved_inf = hl->inflight_len;
    hl->inflight_len = 0;
    hl_emit_unwind_exit(hl);
    hl->inflight_len = saved_inf;
    mir_b_switch_to(hl->b, cont_bb);
  } else {
    hl_emit_unwind_check(hl);
  }
  /* Write back any record field mutated in place by a field default (e.g. `mark(counter, 3)`). */
  for (uint32_t k = 0; k < nparams; k++) {
    if (mut_slots[k] != MIR_NONE) {
      const MirValue old_v = prev_args[k], new_v = mir_b_load(hl->b, mut_slots[k], mut_tys[k]);
      ((MirValue *)(uintptr_t)prev_args)[k] = new_v;
      for (uint32_t j = 0; j < hl->inflight_len; j++) {
        if (hl->inflight[j].val == old_v) hl->inflight[j].val = new_v;
      }
    }
  }
  if (cargs != scargs) ms_free(cargs);
  if (mut_slots != smut) ms_free(mut_slots);
  if (mut_tys != smty) ms_free(mut_tys);
  if (thunk_ret != dst_ty && err_out != NULL && err_ty_out != NULL) {
    *err_out = res;
    *err_ty_out = thunk_ret;
    return res;
  }
  return dst_ty == MIR_VOID ? mir_b_unit(hl->b) : res;
}

MirValue hl_emit_fallible_default_unwrap(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, const MirFunc *cf,
                                         uint32_t param_idx, MirTy dst_ty, MirValue err_res, MirTy err_rty,
                                         const MirValue *args, const MirValue *dbslots, const MirTy *dbtys,
                                         const MirValue *dwb, uint32_t dnbox, const HlConvDrop *conv_drops,
                                         uint32_t nconv_drops) {
  uint32_t ralt = 0;
  (void)lower_result_def(hl->cx->module, err_rty, &ralt);
  const MirValue is_ok = mir_b_icmp(hl->b, MCC_EQ, mir_b_alt_tag(hl->b, err_res), mir_b_iconst(hl->b, 0));
  const MirBlock ok_bb = mir_b_new_block(hl->b), err_bb = mir_b_new_block(hl->b);
  mir_b_cond_seal(hl->b, is_ok, ok_bb, err_bb);
  mir_b_switch_to(hl->b, err_bb);
  const MirValue conv_err = hl_convert_result_alt(hl, err_res, dst_ty, true);
  hl_emit_conv_drops(hl, conv_drops, nconv_drops);
  for (uint32_t k = 0; k < dnbox; k++) {
    if ((dwb == NULL || dwb[k] == MIR_NONE) && mir_needs_drop(hl->cx->module, dbtys[k]))
      mir_b_drop(hl->b, mir_b_take(hl->b, dbslots[k], dbtys[k]));
  }
  for (uint32_t k = param_idx; k > 0; k--) {
    if (cf->params[k - 1].mode == MM_MOVE)
      hl_release_moved_param(hl->cx, hl->b, args[k - 1], cf->params[k - 1].ty,
                             hl_call_arg_ms(hl->cx, hl->facts, hl->subst, t, call, k - 1));
  }
  const uint32_t saved_inf = hl->inflight_len;
  hl->inflight_len = 0;
  hl_emit_unwind_check_dropping(hl, conv_err);
  hl->inflight_len = saved_inf;
  hl_store_place(hl, t->dst, conv_err);
  mir_b_jmp(hl->b, hl->mblocks[t->target]);
  mir_b_switch_to(hl->b, ok_bb);
  const MirValue ok_val = mir_b_alt_take(hl->b, err_res, ralt, 0, 0, cf->params[param_idx].ty);
  mir_b_alt_release(hl->b, err_res, ralt, 0, 1u);
  return ok_val;
}
