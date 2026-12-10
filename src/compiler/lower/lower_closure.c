/* compiler/lower/lower_closure.c: lambdas, captures, function-value calls, adapters, and bound methods. */
#include "compiler/lower/lower_internal.h"
#include "compiler/syntax/walk.h"

uint32_t lower_closure_func(Lower *cx, MirTy fn_ty, const LowerCapture *captures, uint32_t count) {
  const MirTyData *data = mir_ty_data(cx->module, fn_ty);
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)data->nargs + 1);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  for (uint32_t i = 0; i < data->nargs; i++) params[i + 1] = (MirParam){data->args[i], (uint8_t)(mir_owns(data->owned, i) ? MM_MOVE : MM_BORROW)};
  MirFunc func;
  mir_func_init(cx->module, &func, lower_fmt_name(cx, "closure.%zu", (size_t)cx->module->funcs.len), params, data->nargs + 1, data->elem);
  func.kind = MFK_CLOSURE;
  func.linkage = ML_INTERNAL;
  func.ret_borrowed = data->ret_borrowed;
  func.captures = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) func.captures[i] = captures[i].ty;
  func.ncaptures = count;
  return mir_add_func(cx->module, &func);
}

/* ---- single-pass capture + mutation scan ---- */

typedef struct ScanUse { const MsExpr *expr; const MsRef *ref; MsName sym; } ScanUse;
typedef struct ScanMut { const MsRef *ref; MsName sym; } ScanMut;

typedef struct Scan {
  LowerFn *fn;
  const MsExpr *root;
  uint8_t *declared;
  ScanUse *uses;
  uint32_t nuses, cuses, nmuts, cmuts, ninner, cinner;
  ScanMut *muts;
  const MsExpr **inner;
} Scan;

static void declare_name(void *ctx, const MsPattern *pat) {
  Scan *s = ctx;
  const MsRef *ref = pat->kind == MS_P_NAME ? ms_facts_ref(s->fn->facts, pat->id) : NULL;
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < s->fn->nvars) s->declared[ref->local] = 1;
}

static void push_mut(Scan *s, const MsRef *ref, MsName sym) {
  if (ref != NULL) FN_PUSH(s->fn, s->muts, s->nmuts, s->cmuts, ((ScanMut){ref, sym}));
}

static void push_use(Scan *s, const MsExpr *expr, const MsRef *ref, MsName sym) {
  if (ref != NULL) FN_PUSH(s->fn, s->uses, s->nuses, s->cuses, ((ScanUse){expr, ref, sym}));
}

/* A `var` bound to a place call may change the part, so the captures it is held from are changed captures. */
static void push_owner_mut(void *ctx, const MsExpr *root) {
  Scan *s = ctx;
  push_mut(s, ms_facts_ref(s->fn->facts, root->id), root->u.sym);
}

static void scan_stmt(void *ctx, const MsStmt *stmt) {
  Scan *s = ctx;
  const MsRef *ref = ms_facts_ref(s->fn->facts, stmt->id);
  if (stmt->kind == MS_S_BIND && stmt->u.bind.is_mutable) fn_place_call_owners(s->fn, stmt->u.bind.value, push_owner_mut, s);
  if (fn_borrows_var_field(s->fn, stmt)) push_owner_mut(s, fn_member_root(stmt->u.bind.value));
  if (stmt->kind == MS_S_BIND) ms_walk_pattern(stmt->u.bind.pattern, declare_name, s);
  else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) ms_walk_pattern(stmt->u.branch.binding, declare_name, s);
  else if (stmt->kind == MS_S_FOR && ref != NULL && ref->local < s->fn->nvars) s->declared[ref->local] = 1;
  else if (stmt->kind == MS_S_ASSIGN && !(stmt->u.assign.target != NULL && fn_is_c_place(s->fn, stmt->u.assign.target))) {
    /* a write into a captured `CMemory` changes its C memory, not the capture */
    const MsExpr *root = fn_place_root(stmt->u.assign.target, true, false);
    const MsRef *tref = ms_facts_ref(s->fn->facts, root != NULL && root->kind == MS_E_NAME ? root->id : stmt->id);
    push_mut(s, tref, root != NULL && root->kind == MS_E_NAME ? root->u.sym : (stmt->u.assign.member_target ? 0 : stmt->u.assign.name));
    if (root == NULL && !stmt->u.assign.member_target) push_use(s, NULL, ref, stmt->u.assign.name);
  }
}

static void scan_expr(void *ctx, const MsExpr *expr) {
  Scan *s = ctx;
  if (expr->kind == MS_E_LAMBDA && expr != s->root) { FN_PUSH(s->fn, s->inner, s->ninner, s->cinner, expr); return; }
  if (expr->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      const MsRef *r = ms_facts_ref(s->fn->facts, expr->u.match.arms.ptr[i]->id);
      for (uint32_t at = 0; r != NULL && at < expr->u.match.arms.ptr[i]->bindings.len; at++) {
        if (r->local + at < s->fn->nvars) s->declared[r->local + at] = 1;
      }
    }
  } else if (expr->kind == MS_E_NAME) {
    push_use(s, expr, ms_facts_ref(s->fn->facts, expr->id), expr->u.sym);
  } else if (expr->kind == MS_E_CALL) {
    const MsCall *call = ms_facts_call(s->fn->facts, expr->id);
    if (expr->u.call.callee->kind == MS_E_NAME && call != NULL && (call->callee.kind == MS_REF_PARAM || call->callee.kind == MS_REF_LOCAL)) {
      push_use(s, expr->u.call.callee, &call->callee, expr->u.call.callee->u.sym);
    }
    for (uint32_t i = 0; call != NULL && i < call->arg_count; i++) {
      if ((call->args[i].flags & MS_PARAM_VAR) == 0 || call->args[i].source != MS_ARG_WRITTEN) continue;
      const MsExpr *written = fn_written_arg(expr, call->args[i].node.node);
      if (written != NULL && fn_is_c_place(s->fn, written)) continue; /* C memory changes, not the capture */
      const MsExpr *root = fn_place_root(written, true, true);
      if (root != NULL && root->kind == MS_E_NAME) push_mut(s, ms_facts_ref(s->fn->facts, root->id), root->u.sym);
    }
  }
}

static bool is_own_param(const MsExpr *lambda, MsName sym, const MsRef *ref) {
  return ref->local < lambda->u.lambda.params.len && lambda->u.lambda.params.ptr[ref->local]->name == sym;
}

static void find_captures(LowerFn *fn, const MsExpr *lambda, LowerCapture **out, uint32_t *count, bool **changed_out) {
  Scan s = {.fn = fn, .root = lambda, .declared = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, uint8_t, (size_t)fn->nvars + 1)};
  const MsVisitor v = {.ctx = &s, .stmt = scan_stmt, .expr = scan_expr};
  for (size_t i = 0; i < lambda->u.lambda.params.len; i++) if (lambda->u.lambda.params.ptr[i]->def != NULL) ms_walk_expr(&v, lambda->u.lambda.params.ptr[i]->def);
  ms_walk_block(&v, lambda->u.lambda.body);
  LowerCapture *caps = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, LowerCapture, (size_t)s.nuses + 1);
  uint32_t used = 0;
  for (uint32_t i = 0; i < s.nuses; i++) {
    const MsRef *ref = s.uses[i].ref;
    const MsName sym = s.uses[i].sym;
    if (ref->kind != MS_REF_PARAM && ref->kind != MS_REF_LOCAL) continue;
    bool bound = ref->kind == MS_REF_PARAM ? is_own_param(lambda, sym, ref) : (ref->local < fn->nvars && s.declared[ref->local] != 0);
    for (uint32_t k = 0; ref->kind == MS_REF_PARAM && !bound && k < s.ninner; k++) bound = is_own_param(s.inner[k], sym, ref);
    bool dup = false;
    for (uint32_t k = 0; !bound && k < used; k++) dup |= caps[k].kind == ref->kind && caps[k].index == ref->local && caps[k].name == sym;
    if (!bound && !dup) caps[used++] = (LowerCapture){(uint8_t)ref->kind, false, false, MIR_VOID, ref->local, sym, s.uses[i].expr, MIR_VOID, MIR_VOID};
  }
  bool *chg = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, bool, (size_t)used + 1);
  for (uint32_t m = 0; m < s.nmuts; m++) {
    for (uint32_t k = 0; k < used; k++) {
      if (caps[k].kind == s.muts[m].ref->kind && caps[k].index == s.muts[m].ref->local && (s.muts[m].sym == 0 || caps[k].name == s.muts[m].sym)) chg[k] = true;
    }
  }
  *out = caps; *count = used; *changed_out = chg;
}

void fn_lambda_mark_shared(LowerFn *fn, const MsExpr *lambda) {
  LowerCapture *caps = NULL; uint32_t count = 0; bool *changed = NULL;
  find_captures(fn, lambda, &caps, &count, &changed);
  for (uint32_t i = 0; i < count; i++) {
    if (!changed[i]) continue;
    if (caps[i].kind == MS_REF_LOCAL && caps[i].index < fn->nvars) fn->shared[caps[i].index] = LOWER_SHARED;
    else if (caps[i].kind == MS_REF_PARAM && caps[i].index < 32) fn->shared_params |= 1u << caps[i].index;
  }
}

/* Shared capture/receiver ownership helper for both closures and bound methods. */
static bool acquire_closure_owner(LowerFn *fn, const MsExpr *use, const MsRef *ref, MirValue *val, MirTy ty,
                                  bool escapes, bool is_cap, bool cap_moves, bool *borrows, MirCaptureCloser *closers, uint32_t *nclosers, uint32_t slot_idx) {
  uint32_t silent = MIR_NONE;
  const MsTy checked = use != NULL ? ms_facts_type(fn->facts, use->id) : MS_TY_NONE;
  const bool has_closer = checked != MS_TY_NONE && fn_capture_closer(fn, checked, ty, &silent);
  if (!fn_drops(fn, ty) && !has_closer) return true;
  if (!escapes && (!is_cap || use == NULL || (use->kind == MS_E_NAME || true))) {
    if (is_cap || (use != NULL && (use->kind == MS_E_NAME || use->kind == MS_E_MEMBER))) { *borrows = true; return true; }
  }
  const bool place = use != NULL && (use->kind == MS_E_NAME || use->kind == MS_E_MEMBER);
  if (place || is_cap) {
    MirValue taken = MIR_NONE; MirVar ovar = 0;
    const MsRef *lref = ref != NULL ? ref : (use != NULL && use->kind == MS_E_NAME ? ms_facts_ref(fn->facts, use->id) : NULL);
    if (is_cap && cap_moves) {
      if (fn_ty_data(fn, ty)->kind == MK_FN && use != NULL && ms_facts_use(fn->facts, use->id) == MS_USE_CLONE) *val = fn_implicit_clone(fn, *val, true);
      else if (lref != NULL && fn_closing_take(fn, lref, *val, &taken)) *val = taken;
    } else if (lref != NULL && fn_closing_take(fn, lref, *val, &taken)) *val = taken;
    else if (lref != NULL && lref->kind == MS_REF_LOCAL && use != NULL && fn_owned_local(fn, use, &ovar) && fn->b.vars.ptr[ovar].mode == MM_MOVE) {
      fn_scope_var_released(fn, ovar, true);
    } else if (!is_cap && lref != NULL && lref->kind == MS_REF_LOCAL && lref->local < fn->nvars && fn->local_owns != NULL && fn->local_owns[lref->local] == 1) {
      mir_b_disown(&fn->b, *val);
    } else {
      *val = fn_implicit_clone(fn, *val, !is_cap);
      if (!is_cap && *val == MIR_NONE) return false;
    }
  } else {
    const bool plain_call = use != NULL && use->kind == MS_E_CALL && !fn_drops(fn, ty);
    if (!plain_call && use != NULL && fn_is_text_literal(use)) *val = fn_clone(fn, *val, ty);
    else if (!plain_call && !fn_fresh_owner(fn, *val)) { *val = fn_implicit_clone(fn, *val, true); if (*val == MIR_NONE) return false; }
    if (!plain_call) mir_b_disown(&fn->b, *val);
  }
  if (has_closer) {
    uint32_t s2 = MIR_NONE;
    if (fn_capture_closer(fn, checked, fn_val_ty(fn, *val), &s2)) closers[(*nclosers)++] = (MirCaptureCloser){slot_idx, s2};
  }
  return true;
}

MirValue fn_lambda(LowerFn *fn, const MsExpr *expr) {
  const MirTy fn_ty = fn_node_ty(fn, expr->id);
  if (fn_ty_data(fn, fn_ty)->kind != MK_FN) return fn_fail_val(fn, "a lambda is not typed as a function");
  LowerCapture *caps = NULL; uint32_t count = 0; bool *changed = NULL;
  find_captures(fn, expr, &caps, &count, &changed);
  MirValue *values = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, (size_t)count + 1);
  MirCaptureCloser *closers = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirCaptureCloser, (size_t)count + 1);
  const bool escapes = ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE;
  bool borrows = false;
  uint32_t nclosers = 0;
  for (uint32_t i = 0; i < count; i++) {
    caps[i].c_view = caps[i].kind == MS_REF_LOCAL && caps[i].index < fn->nvars ? fn->c_view[caps[i].index] : MIR_VOID;
    if (caps[i].c_view != MIR_VOID) { caps[i].ty = MIR_PTR; values[i] = mir_b_use_var(&fn->b, fn->vars[caps[i].index] - 1); continue; }
    if (changed[i] && !escapes) {
      const uint32_t at = caps[i].kind == MS_REF_LOCAL ? caps[i].index : fn->nvars + caps[i].index;
      const bool in_range = caps[i].kind == MS_REF_LOCAL ? caps[i].index < fn->nvars : caps[i].index < LOWER_MAX_CLOSING_PARAMS;
      if (!in_range || fn->closing == NULL || !fn->closing_var[at]) return fn_fail_val(fn, "a lambda changes a captured variable that does not live in a slot (%s %u)", caps[i].kind == MS_REF_LOCAL ? "local" : "parameter", caps[i].index);
      caps[i].shared = true; caps[i].elem = fn->closing_types[at]; caps[i].ty = MIR_PTR;
      values[i] = fn->closing[at];
      continue;
    }
    const MsRef ref = {.kind = caps[i].kind, .local = caps[i].index};
    MirValue val = fn_name_ref(fn, caps[i].use, &ref);
    if (val == MIR_NONE) return MIR_NONE;
    caps[i].ty = fn_val_ty(fn, val);
    if (changed[i]) { caps[i].shared = true; caps[i].cell = true; caps[i].elem = caps[i].ty; }
    const uint32_t pat = caps[i].index + (fn->lambda != NULL ? 1u : 0u);
    const bool moves = caps[i].kind == MS_REF_LOCAL
                       ? (caps[i].index < fn->nvars && fn->local_owns != NULL && fn->local_owns[caps[i].index] == 1 && (fn->closing == NULL || !fn->closing_var[caps[i].index]))
                       : (pat < fn->b.func.nparams && fn->b.func.params[pat].mode == MM_MOVE && (fn->closing == NULL || caps[i].index >= LOWER_MAX_CLOSING_PARAMS || !fn->closing_var[fn->nvars + caps[i].index]));
    if (!acquire_closure_owner(fn, caps[i].use, &ref, &val, caps[i].ty, escapes, true, moves, &borrows, closers, &nclosers, i)) return MIR_NONE;
    values[i] = val;
  }
  const uint32_t func = lower_closure_func(fn->cx, fn_ty, caps, count);
  MirFunc *mf = &fn->cx->module->funcs.ptr[func];
  mf->capture_closers = closers; mf->ncapture_closers = nclosers; mf->scoped = borrows;
  for (uint32_t i = 0; escapes && fn->keeps_scoped && i < count; i++) mf->keeps_scoped |= fn_ty_data(fn, caps[i].ty)->kind == MK_FN;
  const MsName enc = fn->b.func.display != MS_NAME_EMPTY ? fn->b.func.display : fn->b.func.name;
  const MsSpan pfx = ms_names_span(&fn->cx->module->names, enc);
  mf->display = lower_fmt_name(fn->cx, "%.*s.closure", (int)pfx.len, (const char *)pfx.ptr);
  lower_lambda_list_push(&fn->cx->lambdas, (LowerLambda){.expr = expr, .module = fn->module_index, .func = func, .nvars = fn->nvars, .ncaptures = count, .subst = lower_subst_copy(&fn->cx->program->arena, fn->subst), .captures = caps, .lowered = false});
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  return fn_emit(fn, MOP_ClosureNew, values, count, mir_imm_func(func), fn_ty);
}

bool fn_lambda_name(LowerFn *fn, const MsExpr *expr, const MsRef *ref, MirValue *out) {
  const LowerLambda *l = fn->lambda;
  if (l == NULL || ref == NULL || ref->kind != MS_REF_PARAM || is_own_param(l->expr, expr->u.sym, ref)) return false;
  for (uint32_t i = 0; i < l->ncaptures; i++) {
    if (l->captures[i].kind == MS_REF_PARAM && l->captures[i].index == ref->local && l->captures[i].name == expr->u.sym && !l->captures[i].shared) {
      *out = mir_b_use_var(&fn->b, fn->cap_vars[i]); return true;
    }
  }
  return false;
}

static bool lower_lambda_body(Lower *cx, uint32_t index) {
  const LowerLambda lambda = cx->lambdas.ptr[index];
  const MirFunc reserved = cx->module->funcs.ptr[lambda.func];
  LowerFn fn = lower_fn_begin(cx, lambda.module, &reserved, MFK_CLOSURE, lambda.nvars, true);
  fn.subst = lambda.subst; fn.lambda = &lambda;
  MirValue *values = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
  mir_b_params(&fn.b, values, reserved.nparams);
  fn.param_vars = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirVar, (size_t)reserved.nparams + 1);
  const MirTyData *ldata = fn_ty_data(&fn, fn_node_ty(&fn, lambda.expr->id));
  const MsTy source_ty = ms_ty_subst(&cx->program->types, ms_facts_type(fn.facts, lambda.expr->id), lambda.subst.vars, lambda.subst.args, lambda.subst.count);
  fn.returns_view = !reserved.ret_borrowed && ms_ty_result_ref(&cx->program->types, source_ty) && lower_is_iface_or_opt(cx->module, reserved.ret);
  fn.place = mir_fn_place(ldata);
  bool lifted[LOWER_MAX_ARGS + 1] = {false};
  for (uint32_t at = 1; at < reserved.nparams; at++) {
    const MirTy decl_ty = fn_type(&fn, ms_ty_params(&cx->program->types, source_ty)[at - 1].ty);
    if (mir_param_is_var(ldata->owned, at - 1)) { fn_bind_var_param(&fn, &fn.param_vars[at - 1], values[at], decl_ty); continue; }
    if (fn.place && lower_fn_param_held(ldata, at - 1) && at - 1 < LOWER_MAX_CLOSING_PARAMS) {
      /* A lambda that returns an address reads each parameter it does not consume at its address. */
      const uint32_t cell = fn.nvars + LOWER_MAX_CLOSING_PARAMS + at - 1;
      fn.param_vars[at - 1] = mir_b_declare_var(&fn.b, decl_ty, MM_BORROW);
      fn.closing[cell] = values[at]; fn.closing_var[cell] = true; fn.closing_types[cell] = decl_ty;
      continue;
    }
    const MirTy ty = fn_val_ty(&fn, values[at]);
    const MirMode mode = (MirMode)reserved.params[at].mode;
    const MsParam *written = at - 1 < lambda.expr->u.lambda.params.len ? lambda.expr->u.lambda.params.ptr[at - 1] : NULL;
    if (written != NULL && written->def != NULL && fn_ty_data(&fn, ty)->is_opt && ty != decl_ty) {
      fn.param_vars[at - 1] = mir_b_declare_var(&fn.b, decl_ty, mode == MM_MOVE ? MM_MOVE : MM_BORROW);
      lifted[at] = true;
      continue;
    }
    if (written != NULL && mode == MM_MOVE && at - 1 < LOWER_MAX_CLOSING_PARAMS && ms_facts_closer(fn.facts, written->id) != NULL) {
      const MsTy checked = ms_facts_type(fn.facts, written->id);
      if (fn_closer_for(&fn, ms_facts_closer(fn.facts, written->id), checked, false)) {
        fn.param_vars[at - 1] = mir_b_declare_var(&fn.b, ty, MM_BORROW);
        (void)fn_own_param(&fn, at - 1, checked, values[at], fn.param_vars[at - 1], false);
      } else {
        fn_bind_move_param(&fn, at - 1, checked, values[at], &fn.param_vars[at - 1], fn_drops(&fn, ty) && fn_ty_data(&fn, ty)->kind == MK_TYPE, false, false);
      }
      continue;
    }
    fn.param_vars[at - 1] = mir_b_declare_var(&fn.b, ty, mode);
    mir_b_def_var(&fn.b, fn.param_vars[at - 1], values[at]);
    if (mode == MM_MOVE && fn_drops(&fn, ty)) fn_own(&fn, fn_scope(&fn), values[at]);
  }
  fn_find_shared(&fn, lambda.expr->u.lambda.body);
  fn.cap_vars = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirVar, (size_t)lambda.ncaptures + 1);
  bool ok = true;
  for (uint32_t i = 0; i < lambda.ncaptures; i++) {
    const LowerCapture *c = &lambda.captures[i];
    const MirValue v = c->cell ? mir_b_emit1(&fn.b, MOP_ClosureCapAddr, values[0], mir_imm_idx(i), MIR_PTR) : mir_b_closure_cap(&fn.b, values[0], i, c->ty);
    if (c->shared && c->kind == MS_REF_LOCAL && c->index < fn.nvars) {
      fn.closing[c->index] = v; fn.closing_var[c->index] = true; fn.closing_types[c->index] = c->elem; fn.shared[c->index] = LOWER_SHARED_BORROWED;
    } else if (c->shared && c->kind == MS_REF_PARAM && c->index < LOWER_MAX_CLOSING_PARAMS) {
      fn.closing[fn.nvars + c->index] = v; fn.closing_var[fn.nvars + c->index] = true; fn.closing_types[fn.nvars + c->index] = c->elem;
    } else {
      fn.cap_vars[i] = mir_b_declare_var(&fn.b, c->ty, MM_BORROW);
      mir_b_def_var(&fn.b, fn.cap_vars[i], v);
      if (c->kind == MS_REF_LOCAL) {
        if (c->index >= fn.nvars) { ok = fn_fail(&fn, "a captured local is outside the function's locals"); break; }
        fn.vars[c->index] = fn.cap_vars[i] + 1;
        fn.c_view[c->index] = c->c_view;
      }
    }
  }
  for (uint32_t at = 1; ok && at < reserved.nparams && at <= LOWER_MAX_ARGS; at++) {
    if (!lifted[at]) continue;
    const MirValue filled = fn_unlift(&fn, values[at], lambda.expr->u.lambda.params.ptr[at - 1]->def,
                                      fn_type(&fn, ms_ty_params(&cx->program->types, source_ty)[at - 1].ty), (MirMode)reserved.params[at].mode);
    if (!(ok = filled != MIR_NONE)) break;
    mir_b_def_var(&fn.b, fn.param_vars[at - 1], filled);
  }
  ok = ok && fn_stmts(&fn, lambda.expr->u.lambda.body) && !fn.failed;
  fn_finish_body(&fn, true);
  fn.b.func.ret_view = fn.returns_view;
  if (!lower_fn_finish(&fn, lambda.func, ok, MFK_CLOSURE, ML_INTERNAL, "a closure could not be built")) return false;
  cx->lambdas.ptr[index].lowered = true;
  return true;
}

bool lower_lambda_bodies(Lower *cx, bool *progressed) {
  for (size_t i = 0; i < cx->lambdas.len; i++) {
    if (cx->lambdas.ptr[i].lowered) continue;
    *progressed = true;
    if (!lower_lambda_body(cx, (uint32_t)i)) return lower_user_fail(cx, "  while lowering a lambda at %u:%u", cx->lambdas.ptr[i].expr->pos.line, cx->lambdas.ptr[i].expr->pos.column);
  }
  return true;
}

/* ---- function values, adapters, calls, and bound methods (absorbed from lower_funcval.c) ---- */

static LowerFn lower_closure_begin(Lower *cx, uint32_t module_index, uint32_t slot, bool init_closing, MirFunc *res_out, MirValue **vals_out) {
  const MirFunc res = cx->module->funcs.ptr[slot];
  LowerFn body = lower_fn_begin(cx, module_index, &res, MFK_CLOSURE, 0, init_closing);
  MirValue *vals = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)res.nparams + 1);
  mir_b_params(&body.b, vals, res.nparams);
  *res_out = res; *vals_out = vals;
  return body;
}

static bool lower_closure_end(LowerFn *body, uint32_t slot, MirTy ret, MirValue result) {
  fn_scope_unwind(body, 0);
  mir_b_ret(&body->b, ret == MIR_VOID ? MIR_NONE : result);
  return lower_fn_finish(body, slot, true, MFK_CLOSURE, ML_INTERNAL, NULL);
}

bool fn_adapt_function_args(LowerFn *fn, uint32_t func, const MsCall *call, MirValue *args) {
  const MirFunc *callee = &fn->cx->module->funcs.ptr[func];
  const MsTyTable *types = &fn->cx->program->types;
  const size_t decl = call->callee_ty != MS_TY_NONE && ms_ty_kind(types, call->callee_ty) == MS_TY_FUNCTION ? ms_ty_param_count(types, call->callee_ty) : 0;
  for (uint32_t at = 0; at < call->arg_count && at < callee->nparams; at++) {
    const MirTy have = fn_val_ty(fn, args[at]), want = callee->params[at].ty;
    if (have != want && fn_ty_data(fn, have)->kind == MK_FN && fn_ty_data(fn, want)->kind == MK_FN) {
      const MsTy checked = at + decl >= call->arg_count ? ms_ty_params(types, call->callee_ty)[at + decl - call->arg_count].ty : MS_TY_NONE;
      if ((args[at] = fn_adapt_function(fn, args[at], want, checked)) == MIR_NONE) return false;
    }
  }
  return true;
}

typedef struct { LowerFn *inner; const MirTyData *from, *to; MirValue *values, *args, dropped[16]; uint32_t ndropped; } Adapter;

static bool adapt_argument(LowerFn *fn, Adapter *a, uint32_t at, MsTy to_checked) {
  Lower *cx = fn->cx;
  LowerFn *inner = a->inner;
  const MirTyData *from = a->from, *to = a->to;
  a->args[at + 1] = a->values[at + 1];
  const bool gives = mir_owns(to->owned, at), takes = mir_owns(from->owned, at);
  if (from->args[at] != to->args[at]) {
    const MirTyData *want = mir_ty_data(cx->module, from->args[at]), *have = mir_ty_data(cx->module, to->args[at]);
    if (want->is_opt && want->elem == to->args[at]) {
      const bool plain = !mir_needs_drop(cx->module, to->args[at]);
      if (!plain && ((takes && !gives) || (!takes && !gives && mir_ty_opt_boxed(cx->module, to->args[at])))) {
        a->args[at + 1] = mir_b_opt_some(&inner->b, mir_b_clone(&inner->b, a->values[at + 1], to->args[at]), from->args[at]);
        if (!takes && a->ndropped < 16) a->dropped[a->ndropped++] = a->args[at + 1];
      } else if (plain || gives) {
        a->args[at + 1] = mir_b_opt_some(&inner->b, a->values[at + 1], from->args[at]);
        if (!takes && !plain && a->ndropped < 16) a->dropped[a->ndropped++] = a->args[at + 1];
      } else a->args[at + 1] = mir_b_opt_view(&inner->b, a->values[at + 1], from->args[at]);
      return true;
    }
    if (to->args[at] == MIR_PTR && from->args[at] != MIR_PTR && !takes) { a->args[at + 1] = mir_b_load(&inner->b, a->values[at + 1], from->args[at]); return true; }
    if (have->is_opt && have->elem == from->args[at]) {
      a->args[at + 1] = mir_b_opt_get(&inner->b, a->values[at + 1], from->args[at]);
      if (takes && mir_needs_drop(cx->module, from->args[at])) a->args[at + 1] = mir_b_clone(&inner->b, a->args[at + 1], from->args[at]);
      if (gives && mir_needs_drop(cx->module, to->args[at]) && a->ndropped < 16) a->dropped[a->ndropped++] = a->values[at + 1];
      return true;
    }
    return fn_fail(fn, "a function value of another shape cannot be adapted");
  }
  const MsTy param = to_checked != MS_TY_NONE && at < ms_ty_param_count(&cx->program->types, to_checked) ? ms_ty_params(&cx->program->types, to_checked)[at].ty : MS_TY_NONE;
  if (gives && !takes && param != MS_TY_NONE && fn_temp_closes(inner, param)) {
    if (mir_needs_drop(cx->module, to->args[at])) fn_own(inner, fn_scope(inner), a->values[at + 1]);
    const MirValue kept = fn_pending_own(inner, param, a->values[at + 1]);
    if (kept != MIR_NONE) a->args[at + 1] = mir_b_load(&inner->b, kept, fn_val_ty(inner, a->values[at + 1]));
  } else if (gives && !takes && mir_needs_drop(cx->module, to->args[at])) {
    if (a->ndropped < 16) a->dropped[a->ndropped++] = a->values[at + 1];
  } else if (!gives && takes && mir_needs_drop(cx->module, from->args[at])) {
    a->args[at + 1] = mir_b_clone(&inner->b, a->args[at + 1], from->args[at]);
  }
  return true;
}

MirValue fn_adapt_function(LowerFn *fn, MirValue value, MirTy to_ty, MsTy to_checked) {
  Lower *cx = fn->cx;
  const MirTy from_ty = fn_val_ty(fn, value);
  if (from_ty == to_ty) return value;
  const MirTyData *from = mir_ty_data(cx->module, from_ty), *to = mir_ty_data(cx->module, to_ty);
  if (from->kind != MK_FN || to->kind != MK_FN || from->nargs != to->nargs || from->elem != to->elem || from->ret_borrowed != to->ret_borrowed) {
    return fn_fail_val(fn, "a function value of another shape cannot be adapted");
  }
  const MirValue held = mir_needs_drop(cx->module, from_ty) ? fn_implicit_clone(fn, value, true) : value;
  const uint32_t slot = lower_closure_func(cx, to_ty, &(const LowerCapture){.kind = MS_REF_LOCAL, .ty = from_ty}, 1);
  MirFunc reserved; MirValue *values = NULL;
  LowerFn inner = lower_closure_begin(cx, fn->module_index, slot, true, &reserved, &values);
  MirValue *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
  args[0] = mir_b_closure_cap(&inner.b, values[0], 0, from_ty);
  Adapter ad = {.inner = &inner, .from = from, .to = to, .values = values, .args = args};
  for (uint32_t at = 0; at < from->nargs; at++) if (!adapt_argument(fn, &ad, at, to_checked)) return MIR_NONE;
  const MirValue res = mir_b_emit(&inner.b, MOP_Call, args, from->nargs + 1, (MirImm){0}, from->elem);
  for (uint32_t at = 0; at < ad.ndropped; at++) mir_b_drop(&inner.b, ad.dropped[at]);
  if (!lower_closure_end(&inner, slot, reserved.ret, res)) return fn_fail_val(fn, "a function value could not be adapted");
  return fn_emit1(fn, MOP_ClosureNew, held, mir_imm_func(slot), to_ty);
}

/* Calls the function value `expr` calls. One whose type returns the address of a part gives that address in
 * `addr`; a reading call loads the part from it. */
static MirValue call_value(LowerFn *fn, const MsExpr *expr, const MsRef *ref, MirValue *addr) {
  const MirValue callee = ref != NULL ? fn_convert(fn, expr->u.call.callee, fn_name_ref(fn, expr->u.call.callee, ref)) : fn_expr(fn, expr->u.call.callee, LW_BORROW);
  if (callee == MIR_NONE) return MIR_NONE;
  const MirTyData *data = fn_ty_data(fn, fn_val_ty(fn, callee));
  if (data->kind != MK_FN || expr->u.call.args.len > data->nargs || data->nargs > 15) return fn_fail_val(fn, "a call of a function value does not match its type");
  const MsCall *fact = ms_facts_call(fn->facts, expr->id);
  const bool facts = fact != NULL && fact->arg_count == data->nargs;
  const MsExpr *written_args[16] = {0};
  uint32_t order[16];
  for (uint32_t i = 0; i < data->nargs; i++) {
    written_args[i] = facts ? (fact->args[i].source == MS_ARG_WRITTEN ? fn_written_arg(expr, fact->args[i].node.node) : NULL)
                            : (i < expr->u.call.args.len ? expr->u.call.args.ptr[i].value : NULL);
  }
  for (uint32_t at = 0; at < data->nargs; at++) {
    uint32_t place = at;
    while (place > 0) {
      const MsExpr *p = written_args[order[place - 1]], *c = written_args[at];
      if (p != NULL && (c == NULL || (ms_expr_start(p).line != ms_expr_start(c).line ? ms_expr_start(p).line < ms_expr_start(c).line : ms_expr_start(p).column < ms_expr_start(c).column))) break;
      order[place] = order[place - 1];
      place--;
    }
    order[place] = at;
  }
  MirValue bound_recv = MIR_NONE, args[16], pending[16];
  const MsParams *bound_params = NULL;
  LowerSubst bound_vars = {0};
  for (uint32_t at = 0; ref != NULL && ref->kind == MS_REF_LOCAL && at < fn->nbound_self; at++) {
    if (fn->bound_self[at].local == ref->local) { bound_recv = fn->bound_self[at].receiver; bound_params = fn->bound_self[at].params; bound_vars = fn->bound_self[at].vars; }
  }
  for (uint32_t i = 0; i < 16; i++) pending[i] = MIR_NONE;
  VarSlot slots[16]; uint32_t nslots = 0;
  args[0] = callee;
  for (uint32_t step = 0; step < data->nargs; step++) {
    const uint32_t i = order[step];
    const MirTy pty = data->args[i];
    const MsExpr *w = written_args[i];
    if (w == NULL && lower_fn_param_held(data, i)) return fn_fail_val(fn, "a call of a function value that returns `&` leaves out an argument it borrows from (at %u:%u)", expr->pos.line, expr->pos.column);
    if (w == NULL && facts && fact->args[i].source == MS_ARG_DEFAULT && (bound_params != NULL || fn_ty_data(fn, pty)->is_opt == false)) {
      const LowerOuterEnv caller = fn_env_capture(fn);
      fn->default_call = fact; fn->default_args = args + 1; fn->default_params = bound_params;
      fn->default_vars = bound_vars; fn->default_self = bound_recv; fn->default_has_self = bound_recv != MIR_NONE;
      args[i + 1] = fn_default_argument(fn, fact, &fact->args[i], pty, &caller);
      fn->default_call = NULL; fn->default_args = NULL; fn->default_has_self = false; fn->default_params = NULL;
      if (args[i + 1] == MIR_NONE) return MIR_NONE;
      continue;
    }
    if (w == NULL && facts && fact->args[i].source == MS_ARG_MISSING_VALUE) {
      args[i + 1] = fn_missing_value(fn, expr->pos);
      if (args[i + 1] != MIR_NONE && fn_ty_data(fn, pty)->is_opt) args[i + 1] = fn_opt_some(fn, args[i + 1], pty);
      if (args[i + 1] == MIR_NONE) return MIR_NONE;
      continue;
    }
    if (w == NULL) { args[i + 1] = pty == MIR_VOID ? mir_b_unit(&fn->b) : mir_b_opt_none(&fn->b, pty); continue; }
    if (mir_param_is_var(data->owned, i)) {
      args[i + 1] = fn_var_slot(fn, w, &slots[nslots], slots, nslots);
      nslots++;
    } else if (lower_fn_param_held(data, i)) {
      if (!fn_held_argument(fn, facts ? fact : NULL, i, w, &args[i + 1])) return MIR_NONE;
    } else {
      const bool moves = mir_owns(data->owned, i);
      args[i + 1] = fn_expr(fn, w, moves ? LW_MOVE : LW_BORROW);
      if (!moves && args[i + 1] != MIR_NONE) args[i + 1] = fn_closing_temporary(fn, expr, i, w, args[i + 1]);
      const MirTyData *p = fn_ty_data(fn, pty);
      if (args[i + 1] != MIR_NONE && p->is_opt && fn_val_ty(fn, args[i + 1]) == p->elem) {
        args[i + 1] = fn_emit1(fn, moves ? MOP_AltNew : MOP_AltView, args[i + 1], mir_imm_case(mir_b_opt_alt(&fn->b, pty), MIR_OPT_SOME), pty);
      }
      if (moves && args[i + 1] != MIR_NONE && step + 1 < data->nargs &&
          (w->kind == MS_E_CALL || w->kind == MS_E_LIST || (w->kind == MS_E_NAME && ms_facts_use(fn->facts, w->id) == MS_USE_MOVE))) {
        MsTyTable *types = &fn->cx->program->types;
        MsTy checked = fn_subst(fn, fn_read_type(fn, w));
        const size_t decl = facts ? ms_ty_param_count(types, fact->callee_ty) : 0;
        if (decl != 0 && i + decl >= fact->arg_count && fn_type(fn, checked) != fn_val_ty(fn, args[i + 1])) {
          checked = fn_subst(fn, ms_ty_params(types, fact->callee_ty)[i + decl - fact->arg_count].ty);
        }
        pending[i] = fn_pending_own(fn, checked, args[i + 1]);
      }
    }
    if (args[i + 1] == MIR_NONE) return MIR_NONE;
  }
  for (uint32_t i = 0; i < data->nargs; i++) if (pending[i] != MIR_NONE) args[i + 1] = fn_pending_take(fn, pending[i], fn_val_ty(fn, args[i + 1]));
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  MirValue res = fn_emit(fn, MOP_Call, args, data->nargs + 1, (MirImm){0}, data->elem);
  if (!fn_var_slots_back(fn, slots, nslots)) return MIR_NONE;
  if (!mir_fn_place(data)) return res;
  fn_unwind_site(fn, res); /* a fault inside leaves no address to read */
  if (addr != NULL) { *addr = res; return res; }
  const MirTy part = fn_node_ty(fn, expr->id);
  return fn_ty_data(fn, part)->kind == MK_VOID ? mir_b_unit(&fn->b) : mir_b_load(&fn->b, res, part);
}

MirValue fn_call_value(LowerFn *fn, const MsExpr *expr, const MsRef *ref) { return call_value(fn, expr, ref, NULL); }

bool fn_call_value_address(LowerFn *fn, const MsExpr *expr, const MsRef *ref, MirValue *addr) {
  *addr = MIR_NONE;
  return call_value(fn, expr, ref, addr) != MIR_NONE && *addr != MIR_NONE && !fn->failed;
}

static uint32_t build_forwarding_or_defaulting(Lower *cx, MirTy fn_ty, uint32_t callee, MsSymbolId id, bool defaulting) {
  const uint32_t slot = lower_closure_func(cx, fn_ty, NULL, 0);
  const MsSymbol *sym = defaulting ? &cx->program->symbols.ptr[id] : NULL;
  MirFunc reserved; MirValue *values = NULL;
  LowerFn fn = lower_closure_begin(cx, defaulting ? sym->module : 0, slot, false, &reserved, &values);
  MirValue *args = defaulting ? MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1) : values + 1;
  const MirFunc target = cx->module->funcs.ptr[callee];
  if (defaulting) {
    const MsParams *decl = &sym->decl->u.fn.params;
    for (uint32_t at = 1; at < reserved.nparams; at++) {
      const MirTy want = target.params[at - 1].ty;
      if (reserved.params[at].ty == want) { args[at - 1] = values[at]; continue; }
      const MsParam *w = at - 1 < decl->len ? decl->ptr[at - 1] : NULL;
      /* A function that returns an address takes the filled-in value at an address too. */
      const bool held = want == MIR_PTR && mir_ty_data(cx->module, reserved.params[at].ty)->is_opt;
      const MirTy filled = held ? mir_ty_data(cx->module, reserved.params[at].ty)->elem : want;
      if ((args[at - 1] = fn_unlift(&fn, values[at], w != NULL ? w->def : NULL, filled, (MirMode)target.params[at - 1].mode)) == MIR_NONE) return MIR_NONE;
      if (held) args[at - 1] = mir_b_slot_with(&fn.b, filled, args[at - 1], false);
    }
  }
  MirValue res = mir_b_call(&fn.b, callee, args, reserved.nparams - 1);
  if (res != MIR_NONE && target.ret_borrowed && !reserved.ret_borrowed && mir_needs_drop(cx->module, reserved.ret)) {
    if (!defaulting) return lower_fail_val(cx, "a function value returns what its function borrows: the result type must say so, or the function must return an owner");
    res = fn_implicit_clone(&fn, res, false);
  }
  return lower_closure_end(&fn, slot, reserved.ret, res) ? slot : MIR_NONE;
}

uint32_t lower_forwarding_closure(Lower *cx, MirTy fn_ty, uint32_t callee) {
  return build_forwarding_or_defaulting(cx, fn_ty, callee, 0, false);
}

MirValue fn_function_value(LowerFn *fn, const MsExpr *expr, const MsRef *ref) {
  Lower *cx = fn->cx;
  MirTy fn_ty = fn_node_ty(fn, expr->id);
  if (fn->hint != MIR_VOID && fn_ty_data(fn, fn->hint)->kind == MK_FN && fn_ty_data(fn, fn->hint)->nargs == fn_ty_data(fn, fn_ty)->nargs) fn_ty = fn->hint;
  const MirTyData *data = fn_ty_data(fn, fn_ty);
  const MsSymbolId id = fn_symbol_at(cx, ref->decl);
  if (data->kind != MK_FN || id == 0) return fn_fail_val(fn, "this function cannot be used as a value yet");
  const MsSymbol *named = &cx->program->symbols.ptr[id];
  uint32_t slot = MIR_NONE;
  const bool written = named->native == MS_NATIVE_SOURCE && named->decl != NULL && named->decl->kind == MS_D_FN && !named->decl->u.fn.bodiless;
  if (mir_fn_place(data) && !written) return fn_fail_val(fn, "a function with no Manuscript body has no address to return, so it cannot be a value of a type with a `&` result yet (at %u:%u)", expr->pos.line, expr->pos.column);
  if (named->native == MS_NATIVE_EXTERN) {
    if (!ms_check_is_user_module(cx->program, named->module)) return fn_fail_val(fn, "this function cannot be used as a value yet");
    slot = lower_closure_func(cx, fn_ty, NULL, 0);
    MirFunc reserved; MirValue *values = NULL;
    LowerFn body = lower_closure_begin(cx, named->module, slot, false, &reserved, &values);
    const uint32_t argc = reserved.nparams - 1;
    MirParam *mp = argc == 0 ? NULL : MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, argc);
    for (uint32_t i = 0; i < argc; i++) mp[i] = (MirParam){reserved.params[i + 1].ty, (uint8_t)MM_BORROW};
    const MsName sname = mir_name(cx->module, ms_names_span(cx->program->names, named->name));
    const MsSpan ss = ms_names_span(&cx->module->names, sname);
    const uint32_t ext = mir_extern_intern(cx->module, &(const MirExtern){.name = sname, .params = mp, .nparams = argc, .ret = reserved.ret,
                                                                            .c_abi = !ms_span_starts_with_text(ss, "msrt_") && !ms_span_starts_with_text(ss, "msstd_")});
    if (!lower_closure_end(&body, slot, reserved.ret, mir_b_call_rt(&body.b, ext, values + 1, argc))) slot = MIR_NONE;
  } else if (named->native != MS_NATIVE_SOURCE) {
    return fn_fail_val(fn, "this function cannot be used as a value yet");
  } else if (named->decl != NULL && named->decl->kind == MS_D_FN && named->decl->u.fn.bodiless) {
    slot = lower_closure_func(cx, fn_ty, NULL, 0);
    MirFunc reserved; MirValue *values = NULL;
    LowerFn body = lower_closure_begin(cx, named->module, slot, false, &reserved, &values);
    const MirValue res = fn_builtin_named(&body, id, reserved.nparams - 1, values + 1, reserved.ret);
    if (res != MIR_NONE && fn_fresh_owner(&body, res)) mir_b_disown(&body.b, res);
    if (!lower_closure_end(&body, slot, reserved.ret, res)) slot = MIR_NONE;
  } else {
    LowerTarget target = lower_symbol_target(cx, id);
    MsTy bound[16] = {0};
    if (target.nvariables != 0 && (target.nvariables > 16 || !ms_check_unify(&cx->program->types, target.ty, fn_node_checked(fn, expr->id), target.variables, target.nvariables, bound))) {
      return fn_fail_val(fn, "a generic function's type arguments could not be found from its use as a value");
    }
    target.place = mir_fn_place(data) && lower_target_place(cx, &target) == MS_PLACE_PART;
    if (mir_fn_place(data) && !target.place) return fn_fail_val(fn, "a function that does not return the address of a part cannot be a value of a type with a `&` result (at %u:%u)", expr->pos.line, expr->pos.column);
    const uint32_t callee = lower_instance(cx, &target, target.nvariables != 0 ? bound : NULL, target.nvariables, &fn->subst);
    if (callee == MIR_NONE) return MIR_NONE;
    bool lifted = false;
    for (uint32_t at = 0; at < data->nargs && at < cx->module->funcs.ptr[callee].nparams; at++) lifted |= data->args[at] != cx->module->funcs.ptr[callee].params[at].ty;
    slot = build_forwarding_or_defaulting(cx, fn_ty, callee, id, lifted);
  }
  if (slot == MIR_NONE) return fn_fail_val(fn, "a function value could not be built");
  return fn_emit0(fn, MOP_ClosureNew, mir_imm_func(slot), fn_ty);
}

static uint32_t reserve_bound_closure(LowerFn *fn, const MsExpr *expr, MirTy fn_ty, MirValue *receiver, MirTy receiver_ty, MirTy cap_ty, bool check_owned) {
  Lower *cx = fn->cx;
  bool borrowed = false;
  MirCaptureCloser *closer = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirCaptureCloser, 1);
  uint32_t nclosers = 0;
  if (check_owned) (void)acquire_closure_owner(fn, expr->u.member.left, NULL, receiver, receiver_ty, ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE, false, false, &borrowed, closer, &nclosers, 0);
  const uint32_t slot = lower_closure_func(cx, fn_ty, &(const LowerCapture){.kind = MS_REF_LOCAL, .ty = cap_ty}, 1);
  MirFunc *res = &cx->module->funcs.ptr[slot];
  res->scoped = borrowed; res->capture_closers = nclosers != 0 ? closer : NULL; res->ncapture_closers = nclosers;
  return slot;
}

static MirValue finish_bound(LowerFn *fn, uint32_t slot, LowerFn *body, const MirFunc *res, MirValue result, bool src_borrowed, MirValue recv, MirTy fn_ty, const char *err) {
  if (result != MIR_NONE && src_borrowed && !res->ret_borrowed && fn_drops(fn, res->ret)) result = mir_b_clone(&body->b, result, res->ret);
  if (!lower_closure_end(body, slot, res->ret, result)) return fn_fail_val(fn, "%s", err);
  return fn_emit1(fn, MOP_ClosureNew, recv, mir_imm_func(slot), fn_ty);
}

MirValue fn_bound_method(LowerFn *fn, const MsExpr *expr, const MsRef *ref, const MsExpr *typed) {
  Lower *cx = fn->cx;
  const MirTy fn_ty = fn_node_ty(fn, typed->id);
  const MirTyData *data = fn_ty_data(fn, fn_ty);
  MsCall call = {.callee = *ref, .callee_ty = ms_facts_type(fn->facts, typed->id)};
  LowerTarget target;
  const MsExpr *left = expr->u.member.left;
  if (data->kind == MK_FN && (ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_METHOD) && !fn_callee_target(fn, &call, &target)) {
    if (mir_fn_place(data)) return fn_fail_val(fn, "an operation with no Manuscript body has no address to return, so it cannot be a value of a type with a `&` result yet (at %u:%u)", expr->pos.line, expr->pos.column);
    const MsTy owner = fn_node_checked(fn, left->id);
    const MsSpan op = ms_names_span(cx->program->names, expr->u.member.name);
    const bool changes = fn_native_changes_receiver(fn, owner, op);
    MirValue recv = MIR_NONE; MirTy sty = MIR_VOID;
    if (changes) {
      const MsRef *p = fn_name_fact(fn, left);
      const uint32_t at = p != NULL && fn->closing != NULL ? (p->kind == MS_REF_LOCAL && p->local < fn->nvars ? p->local : p->kind == MS_REF_PARAM && p->local < LOWER_MAX_CLOSING_PARAMS ? fn->nvars + p->local : UINT32_MAX) : UINT32_MAX;
      if (at == UINT32_MAX || !fn->closing_var[at]) return fn_fail_val(fn, "an operation that changes its receiver as a value needs a local `var` receiver");
      recv = fn->closing[at]; sty = fn->closing_types[at];
    } else recv = fn_expr(fn, left, LW_BORROW);
    if (recv == MIR_NONE) return MIR_NONE;
    const MirTy rty = changes ? sty : fn_val_ty(fn, recv), cty = changes ? MIR_PTR : rty;
    const uint32_t slot = reserve_bound_closure(fn, expr, fn_ty, &recv, rty, cty, !changes);
    MirFunc reserved; MirValue *vals = NULL;
    LowerFn body = lower_closure_begin(cx, fn->module_index, slot, true, &reserved, &vals);
    body.subst = fn->subst;
    MirValue *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
    const MirValue addr = mir_b_closure_cap(&body.b, vals[0], 0, cty);
    args[0] = changes ? mir_b_load(&body.b, addr, rty) : addr;
    body.native_arg_moves = 0;
    for (uint32_t at = 1; at < reserved.nparams; at++) {
      args[at] = vals[at];
      if (at < 32 && reserved.params[at].mode == MM_MOVE) { body.native_arg_moves |= 1u << at; if (fn_drops(fn, reserved.params[at].ty)) fn_own(&body, fn_scope(&body), vals[at]); }
    }
    MirValue result = MIR_NONE;
    fn_native_returns_view(&body, owner, op, reserved.ret_borrowed);
    bool done = changes ? fn_native_through(&body, addr, owner, op, data->nargs + 1, args, reserved.ret, &result) : fn_native_on(&body, NULL, owner, op, data->nargs + 1, args, reserved.ret, &result);
    if (!done && !changes && !body.failed) { result = fn_native_default(&body, owner, op, data->nargs + 1, args, reserved.ret); done = result != MIR_NONE || reserved.ret == MIR_VOID; }
    fn_native_returns_view(&body, owner, op, false);
    if (!done || body.failed) return fn_fail_val(fn, "the operation `%.*s` cannot be used as a value yet", (int)op.len, (const char *)op.ptr);
    if (reserved.ret != MIR_VOID && result != MIR_NONE) {
      if (!fn_owns_result(&body, result) && !reserved.ret_borrowed && fn_drops(fn, reserved.ret)) result = fn_relay_clone(&body, result);
      else if (fn_owns_result(&body, result)) mir_b_disown(&body.b, result);
    }
    return finish_bound(fn, slot, &body, &reserved, result, false, recv, fn_ty, "a bound method could not be built");
  }
  if (ref->kind == MS_REF_OPERATION) {
    MirValue recv = fn_expr(fn, left, LW_BORROW);
    if (recv == MIR_NONE) return MIR_NONE;
    const MirTy rty = fn_val_ty(fn, recv);
    const MirTyData *view = fn_ty_data(fn, rty);
    if (data->kind != MK_FN || view->kind != MK_IFACE) return fn_fail_val(fn, "an operation of a bound type cannot be used as a value yet (at %u:%u)", expr->pos.line, expr->pos.column);
    const uint32_t slot = reserve_bound_closure(fn, expr, fn_ty, &recv, rty, rty, true);
    MirFunc reserved; MirValue *vals = NULL;
    LowerFn body = lower_closure_begin(cx, fn->module_index, slot, false, &reserved, &vals);
    MirValue *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
    args[0] = mir_b_closure_cap(&body.b, vals[0], 0, rty);
    const MirImm method = {.tag = MI_METHOD, .a = view->id, .b = fn_operation_index(fn, expr, ref->index)};
    const MirMethodSig *op = &cx->module->ifaces.ptr[view->id].methods[method.b];
    if (op->ret == MIR_PTR && !mir_fn_place(data)) {
      /* The operation returns an address and this value's type reads the part: it calls the operation's reader. */
      MirTy given[LOWER_MAX_ARGS];
      if (reserved.nparams > LOWER_MAX_ARGS) return fn_fail_val(fn, "an interface operation takes too many arguments");
      given[0] = rty;
      for (uint32_t at = 1; at < reserved.nparams; at++) { given[at] = reserved.params[at].ty; args[at] = vals[at]; }
      const uint32_t reader = lower_operation_reader(cx, rty, method.b, fn_ty_data(fn, reserved.ret)->is_opt, given, reserved.nparams, reserved.ret);
      if (reader == MIR_NONE) return fn_fail_val(fn, "an interface operation's reader could not be built");
      return finish_bound(fn, slot, &body, &reserved, mir_b_call(&body.b, reader, args, reserved.nparams), cx->module->funcs.ptr[reader].ret_borrowed, recv, fn_ty, "a bound operation could not be built");
    }
    /* An operation that returns an address takes an interface-typed argument as the value it is. */
    for (uint32_t at = 1; at < reserved.nparams; at++) {
      const bool by_value = at - 1 < op->nparams && reserved.params[at].ty == MIR_PTR && op->params[at - 1] != MIR_PTR;
      args[at] = by_value ? mir_b_load(&body.b, vals[at], op->params[at - 1]) : vals[at];
    }
    const MirValue result = mir_b_emit(&body.b, MOP_Call, args, reserved.nparams, method, reserved.ret);
    return finish_bound(fn, slot, &body, &reserved, result, op->ret_borrowed, recv, fn_ty, "a bound operation could not be built");
  }
  if (data->kind != MK_FN || ref->kind != MS_REF_METHOD) return fn_fail_val(fn, "this method cannot be used as a value yet (reference kind %d at %u:%u)", (int)ref->kind, expr->pos.line, expr->pos.column);
  const bool changes = (target.receiver_flags & MS_PARAM_VAR) != 0;
  MirValue shared = MIR_NONE;
  if (changes) {
    const MsRef *p = fn_name_fact(fn, left);
    const uint32_t at = p != NULL && fn->closing != NULL ? (p->kind == MS_REF_LOCAL && p->local < fn->nvars ? p->local : p->kind == MS_REF_PARAM && p->local < LOWER_MAX_CLOSING_PARAMS ? fn->nvars + p->local : UINT32_MAX) : UINT32_MAX;
    if (at == UINT32_MAX || !fn->closing_var[at]) return fn_fail_val(fn, "a method that changes its receiver as a value needs a local `var` receiver");
    shared = fn->closing[at];
  }
  MsTy bound[16] = {0}; uint32_t nta = 0;
  if (target.variables != NULL) {
    MsTy pattern = target.ty;
    if (ms_ty_kind(&cx->program->types, pattern) == MS_TY_FUNCTION && ms_ty_result_ref(&cx->program->types, pattern) && !ms_ty_result_ref(&cx->program->types, call.callee_ty)) {
      const MsTyRow *row = ms_ty_row(&cx->program->types, pattern);
      MsTyParam tmp[32];
      const uint32_t pc = row->param_count <= 32 ? row->param_count : 32;
      __builtin_memcpy(tmp, ms_ty_params(&cx->program->types, pattern), pc * sizeof(MsTyParam));
      pattern = ms_ty_intern(&cx->program->types, &(const MsTyDesc){.name = row->name, .id = row->id, .kind = MS_TY_FUNCTION, .params = tmp, .param_count = pc, .result = row->result, .result_ref = false});
    }
    if (target.nvariables > 16 || !ms_check_unify(&cx->program->types, pattern, call.callee_ty, target.variables, target.nvariables, bound)) {
      return fn_fail_val(fn, "a method's type arguments could not be found from its use as a value");
    }
    (void)ms_check_unify(&cx->program->types, target.receiver, fn_node_checked(fn, left->id), target.variables, target.nvariables, bound);
    nta = target.nvariables;
  }
  fn->last_vars = (LowerSubst){0};
  if (nta != 0) {
    MsTy *conc = MS_ARENA_NEW_ARRAY(&cx->program->arena, MsTy, nta);
    for (uint32_t at = 0; at < nta; at++) conc[at] = fn_subst(fn, bound[at]);
    fn->last_vars = (LowerSubst){target.variables, conc, nta};
  }
  target.place = mir_fn_place(data) && lower_target_place(cx, &target) == MS_PLACE_PART;
  if (mir_fn_place(data) && !target.place) return fn_fail_val(fn, "a method that does not return the address of a part cannot be a value of a type with a `&` result (at %u:%u)", expr->pos.line, expr->pos.column);
  const uint32_t callee = lower_instance(cx, &target, nta != 0 ? bound : NULL, nta, &fn->subst);
  if (callee == MIR_NONE) return MIR_NONE;
  MirValue recv = changes ? shared : fn_expr(fn, left, LW_BORROW);
  if (recv == MIR_NONE) return MIR_NONE;
  const MirTy rty = fn_val_ty(fn, recv);
  fn->last_receiver = changes ? MIR_NONE : recv; fn->has_last_receiver = !changes;
  uint32_t silent = MIR_NONE;
  const bool owns = !changes && (fn_drops(fn, rty) || fn_capture_closer(fn, fn_read_type(fn, left), rty, &silent));
  const uint32_t slot = reserve_bound_closure(fn, expr, fn_ty, &recv, rty, rty, !changes);
  MirFunc reserved; MirValue *vals = NULL;
  LowerFn body = lower_closure_begin(cx, fn->module_index, slot, false, &reserved, &vals);
  MirValue *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
  args[0] = mir_b_closure_cap(&body.b, vals[0], 0, rty);
  for (uint32_t at = 1; at < reserved.nparams; at++) args[at] = vals[at];
  /* A method that returns an address reads the receiver the closure holds at its address there. */
  if (target.place && !changes && (target.receiver_flags & MS_PARAM_MOVE) == 0) args[0] = mir_b_emit1(&body.b, MOP_ClosureCapAddr, vals[0], mir_imm_idx(0), MIR_PTR);
  if (owns && (target.receiver_flags & MS_PARAM_MOVE) != 0) args[0] = mir_b_clone(&body.b, args[0], rty);
  const MirValue result = mir_b_call(&body.b, callee, args, reserved.nparams);
  return finish_bound(fn, slot, &body, &reserved, result, cx->module->funcs.ptr[callee].ret_borrowed, recv, fn_ty, "a bound method could not be built");
}
