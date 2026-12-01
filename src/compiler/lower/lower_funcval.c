/* compiler/lower/lower_funcval.c: function values whose parameters a call may leave out, and calls of function values.
 * A parameter the function type lets a caller omit crosses it as an optional: a call fills a missing argument with
 * none, and the function takes a none to its default. */
#include "compiler/lower/lower_fn.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/syntax/walk.h"
#include "compiler/mir/mir_analysis.h"

/* ---- parameters a function value may leave out ---- */

/* A borrowed parameter filled from `opt`: the payload of a given argument is the caller's, read in place; a default is
 * moved into a holder (an optional the enclosing scope owns, empty on the given path) and viewed from there. */
static MirValue unlift_view(LowerFn *fn, MirValue opt, const MsExpr *fallback, MirTy elem) {
  const MirTy opt_ty = mir_b_ty(&fn->b, opt);
  const MirValue present = mir_b_emit(&fn->b, MOP_OptIsSome, &opt, 1, (MirImm){0}, MIR_BOOL);
  const MirBlock some_block = mir_b_new_block(&fn->b);
  const MirBlock none_block = mir_b_new_block(&fn->b);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirVar either = mir_b_declare_var(&fn->b, opt_ty, MM_BORROW);
  const MirVar holder = mir_b_declare_var(&fn->b, opt_ty, MM_MOVE);
  mir_b_br_if(&fn->b, present, some_block, NULL, 0, none_block, NULL, 0);
  mir_b_seal_block(&fn->b, some_block);
  mir_b_seal_block(&fn->b, none_block);
  mir_b_switch_to(&fn->b, some_block);
  mir_b_def_var(&fn->b, either, opt);
  mir_b_def_var(&fn->b, holder, mir_b_emit(&fn->b, MOP_OptNone, NULL, 0, (MirImm){0}, opt_ty));
  mir_b_br(&fn->b, join, NULL, 0);
  mir_b_switch_to(&fn->b, none_block);
  const MirTy saved_hint = fn->hint;
  fn->hint = elem;
  (void)fn_scope_begin(fn); /* the default's temporaries live only on this path */
  const MirValue other = fallback != NULL ? fn_expr(fn, fallback, LW_MOVE) : MIR_NONE;
  fn->hint = saved_hint;
  if (other == MIR_NONE) {
    return MIR_NONE;
  }
  (void)mir_b_emit(&fn->b, MOP_ScopeDisown, &other, 1, (MirImm){0}, MIR_NONE);
  const MirValue held = mir_b_emit(&fn->b, MOP_OptSome, &other, 1, (MirImm){0}, opt_ty);
  mir_b_def_var(&fn->b, either, held);
  mir_b_def_var(&fn->b, holder, held);
  fn_scope_end(fn);
  mir_b_br(&fn->b, join, NULL, 0);
  mir_b_seal_block(&fn->b, join);
  mir_b_switch_to(&fn->b, join);
  fn_own(fn, fn_scope(fn), mir_b_use_var(&fn->b, holder));
  const MirValue chosen = mir_b_use_var(&fn->b, either);
  return mir_b_emit(&fn->b, MOP_OptGet, &chosen, 1, (MirImm){0}, elem);
}

MirValue fn_unlift(LowerFn *fn, MirValue opt, const MsExpr *fallback, MirTy elem, MirMode mode) {
  if (mode != MM_MOVE && mir_needs_drop(fn->cx->module, elem)) {
    return unlift_view(fn, opt, fallback, elem);
  }
  const MirValue present = mir_b_emit(&fn->b, MOP_OptIsSome, &opt, 1, (MirImm){0}, MIR_BOOL);
  const MirBlock some_block = mir_b_new_block(&fn->b);
  const MirBlock none_block = mir_b_new_block(&fn->b);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirValue result = mir_b_add_block_param(&fn->b, join, elem, MM_MOVE);
  const bool owns = mir_needs_drop(fn->cx->module, elem);
  mir_b_br_if(&fn->b, present, some_block, NULL, 0, none_block, NULL, 0);
  mir_b_seal_block(&fn->b, some_block);
  mir_b_seal_block(&fn->b, none_block);
  mir_b_switch_to(&fn->b, some_block);
  MirValue value = mir_b_emit(&fn->b, MOP_OptGet, &opt, 1, (MirImm){0}, elem);
  if (owns) {
    value = fn_implicit_clone(fn, value, false);
  }
  mir_b_br(&fn->b, join, &value, 1);
  mir_b_switch_to(&fn->b, none_block);
  const MirTy saved_hint = fn->hint;
  fn->hint = elem;
  /* The default's temporaries live only on this path. */
  (void)fn_scope_begin(fn);
  MirValue other = fallback != NULL ? fn_expr(fn, fallback, LW_MOVE) : MIR_NONE;
  fn->hint = saved_hint;
  if (other == MIR_NONE) {
    return MIR_NONE;
  }
  if (owns) {
    other = fn_move_out_of_scope(fn, other);
  }
  fn_scope_end(fn);
  mir_b_br(&fn->b, join, &other, 1);
  mir_b_seal_block(&fn->b, join);
  mir_b_switch_to(&fn->b, join);
  if (owns) {
    fn_own(fn, fn_scope(fn), result);
  }
  return result;
}

/* The arguments of a call of `func`, each a function value brought to the parameter's function type. */
bool fn_adapt_function_args(LowerFn *fn, uint32_t func, const MsCall *call, MirValue *args) {
  const MirFunc *callee = &fn->cx->module->funcs.ptr[func];
  const MsTyTable *types = &fn->cx->program->types;
  const size_t declared = call->callee_ty != MS_TY_NONE && ms_ty_kind(types, call->callee_ty) == MS_TY_FUNCTION
                              ? ms_ty_param_count(types, call->callee_ty)
                              : 0;
  for (uint32_t at = 0; at < call->arg_count && at < callee->nparams; at++) {
    const MirTy have = mir_b_ty(&fn->b, args[at]);
    const MirTy want = callee->params[at].ty;
    if (have != want && mir_ty_data(fn->cx->module, have)->kind == MK_FN && mir_ty_data(fn->cx->module, want)->kind == MK_FN) {
      const MsTy checked = at + declared >= call->arg_count ? ms_ty_params(types, call->callee_ty)[at + declared - call->arg_count].ty : MS_TY_NONE;
      args[at] = fn_adapt_function(fn, args[at], want, checked);
      if (args[at] == MIR_NONE) {
        return false;
      }
    }
  }
  return true;
}

/* A function value used where its type differs only in which parameters may be left out: a closure holding a copy of
 * it that wraps a supplied argument in an optional, or reads one out. */
typedef struct {
  LowerFn *inner; /* the wrapper being built */
  const MirTyData *from, *to;
  MirValue *values; /* the wrapper's parameters: the captured function, then the arguments */
  MirValue *args;   /* the arguments of the call it makes */
  MirValue dropped[16];
  uint32_t ndropped;
} Adapter;

/* Adapts argument `at` of the wrapper to the parameter of the function it calls. False after a failure. */
static bool adapt_argument(LowerFn *fn, Adapter *a, uint32_t at, MsTy to_checked) {
  Lower *cx = fn->cx;
  LowerFn *inner = a->inner;
  const MirTyData *from = a->from, *to = a->to;
  a->args[at + 1] = a->values[at + 1];
  const bool gives = mir_owns(to->owned, at), takes = mir_owns(from->owned, at);
  if (from->args[at] != to->args[at]) {
    const MirTyData *want = mir_ty_data(cx->module, from->args[at]);
    const MirTyData *have = mir_ty_data(cx->module, to->args[at]);
    const MirImm none = {0};
    if (want->kind == MK_OPT && want->elem == to->args[at]) {
      /* The function wants an Optional of the argument: it moves in a copy, or looks at the argument as one. */
      const bool plain = !mir_needs_drop(cx->module, to->args[at]);
      if (takes && !plain && !gives) {
        const MirValue copy = mir_b_emit(&inner->b, MOP_Clone, &a->values[at + 1], 1, none, to->args[at]);
        a->args[at + 1] = mir_b_emit(&inner->b, MOP_OptSome, &copy, 1, none, from->args[at]);
      } else if (plain || gives) {
        a->args[at + 1] = mir_b_emit(&inner->b, MOP_OptSome, &a->values[at + 1], 1, none, from->args[at]);
        if (!takes && !plain && a->ndropped < 16) {
          a->dropped[a->ndropped++] = a->args[at + 1];
        }
        return true;
      } else if (mir_ty_opt_boxed(cx->module, to->args[at])) {
        const MirValue copy = mir_b_emit(&inner->b, MOP_Clone, &a->values[at + 1], 1, none, to->args[at]);
        a->args[at + 1] = mir_b_emit(&inner->b, MOP_OptSome, &copy, 1, none, from->args[at]);
        if (a->ndropped < 16) {
          a->dropped[a->ndropped++] = a->args[at + 1];
        }
      } else {
        a->args[at + 1] = mir_b_emit(&inner->b, MOP_OptView, &a->values[at + 1], 1, none, from->args[at]);
      }
      return true;
    } else if (to->args[at] == MIR_PTR && from->args[at] != MIR_PTR && !takes) {
      /* A function that only reads its argument stands in for one that changes it (`var`): the wrapper is handed the
       * slot and reads the value out of it. */
      a->args[at + 1] = mir_b_emit(&inner->b, MOP_Load, &a->values[at + 1], 1, (MirImm){.tag = MI_TY, .a = from->args[at]},
                                from->args[at]);
      return true;
    } else if (have->kind == MK_OPT && have->elem == from->args[at]) {
      a->args[at + 1] = mir_b_emit(&inner->b, MOP_OptGet, &a->values[at + 1], 1, none, from->args[at]);
      if (takes && mir_needs_drop(cx->module, from->args[at])) {
        a->args[at + 1] = mir_b_emit(&inner->b, MOP_Clone, &a->args[at + 1], 1, none, from->args[at]);
      }
      if (gives && mir_needs_drop(cx->module, to->args[at]) && a->ndropped < 16) {
        a->dropped[a->ndropped++] = a->values[at + 1];
      }
      return true;
    } else {
      return fn_fail(fn, "a function value of another shape cannot be adapted");
    }
  }
  /* The wrapper takes the argument as the new type says and hands it on as the old one does: a value it owns that
   * the function only borrows is dropped after the call, and one the function moves but the wrapper borrows is
   * copied for it. */
  const MsTy param = to_checked != MS_TY_NONE && at < ms_ty_param_count(&cx->program->types, to_checked)
                         ? ms_ty_params(&cx->program->types, to_checked)[at].ty
                         : MS_TY_NONE;
  if (gives && !takes && param != MS_TY_NONE && fn_temp_closes(inner, param)) {
    /* A resource closes after the call: the wrapper's scope owns the parameter, and a closing slot holds it. */
    if (mir_needs_drop(cx->module, to->args[at])) {
      fn_own(inner, fn_scope(inner), a->values[at + 1]);
    }
    const MirValue kept = fn_pending_own(inner, param, a->values[at + 1]);
    if (kept != MIR_NONE) {
      const MirTy view = mir_b_ty(&inner->b, a->values[at + 1]);
      a->args[at + 1] = mir_b_emit(&inner->b, MOP_Load, &kept, 1, (MirImm){.tag = MI_TY, .a = view}, view);
    }
  } else if (gives && !takes && mir_needs_drop(cx->module, to->args[at])) {
    if (a->ndropped < 16) {
      a->dropped[a->ndropped++] = a->values[at + 1];
    }
  } else if (!gives && takes && mir_needs_drop(cx->module, from->args[at])) {
    a->args[at + 1] = mir_b_emit(&inner->b, MOP_Clone, &a->args[at + 1], 1, (MirImm){0}, from->args[at]);
  }
  return true;
}

MirValue fn_adapt_function(LowerFn *fn, MirValue value, MirTy to_ty, MsTy to_checked) {
  Lower *cx = fn->cx;
  const MirTy from_ty = mir_b_ty(&fn->b, value);
  const MirTyData *from = mir_ty_data(cx->module, from_ty);
  const MirTyData *to = mir_ty_data(cx->module, to_ty);
  if (from_ty == to_ty) {
    return value;
  }
  if (from->kind != MK_FN || to->kind != MK_FN || from->nargs != to->nargs || from->elem != to->elem ||
      from->ret_borrowed != to->ret_borrowed) {
    (void)fn_fail(fn, "a function value of another shape cannot be adapted");
    return MIR_NONE;
  }
  const MirValue held = mir_needs_drop(cx->module, from_ty) ? fn_implicit_clone(fn, value, true) : value;
  const LowerCapture capture = {.kind = MS_REF_LOCAL, .ty = from_ty};
  const uint32_t slot = lower_closure_func(cx, to_ty, &capture, 1);
  const MirFunc reserved = cx->module->funcs.ptr[slot];
  LowerFn inner = {.cx = cx, .facts = fn->facts, .module_index = fn->module_index, .file = fn->file,
                   .ret = reserved.ret, .returns_borrow = reserved.ret_borrowed};
  mir_b_init(&inner.b, cx->module, reserved.name, reserved.params, reserved.nparams, reserved.ret);
  inner.b.func.ret_borrowed = reserved.ret_borrowed;
  inner.b.func.loc = (MirLoc){inner.file, 0, 0, 0};
  (void)fn_scope_begin(&inner);
  fn_init_closing(&inner);
  MirValue *values = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
  mir_b_params(&inner.b, values, reserved.nparams);
  MirValue *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
  const MirImm cap_imm = {.tag = MI_IDX, .a = 0};
  args[0] = mir_b_emit(&inner.b, MOP_ClosureCap, &values[0], 1, cap_imm, from_ty);
  Adapter adapter = {.inner = &inner, .from = from, .to = to, .values = values, .args = args};
  for (uint32_t at = 0; at < from->nargs; at++) {
    if (!adapt_argument(fn, &adapter, at, to_checked)) {
      return MIR_NONE;
    }
  }
  const MirValue result = mir_b_emit(&inner.b, MOP_CallInd, args, from->nargs + 1, (MirImm){0}, from->elem);
  for (uint32_t at = 0; at < adapter.ndropped; at++) {
    (void)mir_b_emit(&inner.b, MOP_Drop, &adapter.dropped[at], 1, (MirImm){0}, MIR_NONE);
  }
  fn_scope_unwind(&inner, 0);
  mir_b_ret(&inner.b, reserved.ret == MIR_VOID ? MIR_NONE : result);
  MirFunc built;
  if (inner.failed || !mir_b_into_func(&inner.b, &built)) {
    (void)fn_fail(fn, "a function value could not be adapted");
    return MIR_NONE;
  }
  built.linkage = ML_INTERNAL;
  built.kind = MFK_CLOSURE;
  built.ret_borrowed = reserved.ret_borrowed;
  built.captures = reserved.captures;
  built.ncaptures = reserved.ncaptures;
  mir_func_release(&cx->module->funcs.ptr[slot]);
  cx->module->funcs.ptr[slot] = built;
  const MirImm imm = {.tag = MI_FUNC, .a = slot};
  return fn_emit(fn, MOP_ClosureNew, &held, 1, imm, to_ty);
}

/* Whether `a` is written before `b` in the source. */
static bool written_before_value(const MsExpr *a, const MsExpr *b) {
  const MsPos from = ms_expr_start(a), to = ms_expr_start(b);
  return from.line != to.line ? from.line < to.line : from.column < to.column;
}

/* ---- calling a function value ---- */

MirValue fn_call_value(LowerFn *fn, const MsExpr *expr, const MsRef *ref) {
  /* A function-valued local narrowed by `f != null` is read as its payload. */
  const MirValue callee = ref != NULL ? fn_convert(fn, expr->u.call.callee, fn_name_ref(fn, expr->u.call.callee, ref))
                                      : fn_expr(fn, expr->u.call.callee, LW_BORROW);
  if (callee == MIR_NONE) {
    return MIR_NONE;
  }
  const MirTyData *data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, callee));
  if (data->kind != MK_FN || expr->u.call.args.len > data->nargs || data->nargs > 15) {
    (void)fn_fail(fn, "a call of a function value does not match its type");
    return MIR_NONE;
  }
  /* The arguments as the call wrote them, in the function type's parameter order: labels may reorder them. The
   * checker's call fact says which written argument fills each parameter; without one they are positional. */
  const MsCall *fact = fn_find_call(fn->facts, expr->id);
  const bool facts = fact != NULL && fact->arg_count == data->nargs;
  const MsExpr *written_args[16] = {0};
  for (uint32_t index = 0; index < data->nargs; index++) {
    if (facts) {
      written_args[index] = fact->args[index].source == MS_ARG_WRITTEN ? fn_written_arg(expr, fact->args[index].node.node) : NULL;
    } else {
      written_args[index] = index < expr->u.call.args.len ? expr->u.call.args.ptr[index].value : NULL;
    }
  }
  /* Evaluation follows the written order; a parameter nobody wrote is filled after them. */
  uint32_t order[16];
  for (uint32_t at = 0; at < data->nargs; at++) {
    uint32_t place = at;
    while (place > 0 && (written_args[order[place - 1]] == NULL ||
                         (written_args[at] != NULL && written_before_value(written_args[at], written_args[order[place - 1]])))) {
      if (written_args[order[place - 1]] != NULL && written_args[at] == NULL) {
        break;
      }
      order[place] = order[place - 1];
      place--;
    }
    order[place] = at;
  }
  MirValue bound_receiver = MIR_NONE; /* a local bound to a method value: the receiver it captured */
  const MsParams *bound_params = NULL;
  LowerSubst bound_vars = {0};
  for (uint32_t at = 0; ref != NULL && ref->kind == MS_REF_LOCAL && at < fn->nbound_self; at++) {
    if (fn->bound_self[at].local == ref->local) {
      bound_receiver = fn->bound_self[at].receiver;
      bound_params = fn->bound_self[at].params;
      bound_vars = fn->bound_self[at].vars;
    }
  }
  MirValue args[16];
  MirValue pending[16]; /* a fresh resource waiting in a closing slot while a later argument is built */
  for (uint32_t at = 0; at < 16; at++) {
    pending[at] = MIR_NONE;
  }
  VarSlot slots[16];
  uint32_t nslots = 0;
  args[0] = callee;
  for (uint32_t step = 0; step < data->nargs; step++) {
    const uint32_t index = order[step];
    const MirTy param_ty = data->args[index];
    const MsExpr *written = written_args[index];
    if (written == NULL && facts && fact->args[index].source == MS_ARG_DEFAULT &&
        (bound_params != NULL || mir_ty_data(fn->cx->module, param_ty)->kind != MK_OPT)) {
      /* A method value keeps its parameters' defaults: the default is written in the call, over the arguments so far and
       * the receiver the value captured. */
      const LowerOuterEnv caller = fn_env_capture(fn);
      fn->default_call = fact;
      fn->default_args = args + 1;
      fn->default_params = bound_params;
      fn->default_vars = bound_vars;
      fn->default_self = bound_receiver;
      fn->default_has_self = bound_receiver != MIR_NONE;
      args[index + 1] = fn_default_argument(fn, fact, &fact->args[index], param_ty, &caller);
      fn->default_call = NULL;
      fn->default_args = NULL;
      fn->default_has_self = false;
      fn->default_params = NULL;
      if (args[index + 1] == MIR_NONE) {
        return MIR_NONE;
      }
      continue;
    }
    if (written == NULL && facts && fact->args[index].source == MS_ARG_MISSING_VALUE) {
      /* `ok_or` bound as a value keeps its cause optional: the call that leaves it out supplies the `Error` of its own line. */
      args[index + 1] = fn_missing_value(fn, expr->pos);
      if (args[index + 1] != MIR_NONE && mir_ty_data(fn->cx->module, param_ty)->kind == MK_OPT) {
        args[index + 1] = fn_emit(fn, MOP_OptSome, &args[index + 1], 1, (MirImm){0}, param_ty);
      }
      if (args[index + 1] == MIR_NONE) {
        return MIR_NONE;
      }
      continue;
    }
    if (written == NULL) {
      /* A parameter the call leaves out is none. */
      args[index + 1] = param_ty == MIR_VOID ? mir_b_unit(&fn->b) : fn_emit(fn, MOP_OptNone, NULL, 0, (MirImm){0}, param_ty);
      continue;
    }
    if (mir_param_is_var(data->owned, index)) {
      args[index + 1] = fn_var_slot(fn, written, &slots[nslots], slots, nslots);
      nslots++;
    } else {
      const bool moves = mir_owns(data->owned, index);
      args[index + 1] = fn_expr(fn, written, moves ? LW_MOVE : LW_BORROW);
      if (!moves && args[index + 1] != MIR_NONE) { /* a resource temporary the function only borrows closes with the statement */
        args[index + 1] = fn_closing_temporary(fn, expr, index, written, args[index + 1]);
      }
      const MirTyData *param = mir_ty_data(fn->cx->module, param_ty);
      if (args[index + 1] != MIR_NONE && param->kind == MK_OPT && mir_b_ty(&fn->b, args[index + 1]) == param->elem) {
        /* A supplied argument of a parameter the function type made optional. */
        args[index + 1] = fn_emit(fn, moves ? MOP_OptSome : MOP_OptView, &args[index + 1], 1, (MirImm){0}, param_ty);
      }
      if (moves && args[index + 1] != MIR_NONE && step + 1 < data->nargs &&
          (written->kind == MS_E_CALL || written->kind == MS_E_LIST ||
           (written->kind == MS_E_NAME && ms_facts_use(fn->facts, written->id) == MS_USE_MOVE))) {
        /* A fault in a later argument (`f(open(), g()?)`) closes what an earlier one already built. A value converted to
         * the Optional the parameter takes closes as that Optional. */
        MsTyTable *types = &fn->cx->program->types;
        MsTy checked = ms_ty_subst(types, fn_read_type(fn, written), fn->subst.vars, fn->subst.args,
                                   fn->subst.count);
        const size_t declared = facts ? ms_ty_param_count(types, fact->callee_ty) : 0;
        if (declared != 0 && index + declared >= fact->arg_count && fn_type(fn, checked) != mir_b_ty(&fn->b, args[index + 1])) {
          checked = ms_ty_subst(types, ms_ty_params(types, fact->callee_ty)[index + declared - fact->arg_count].ty,
                                fn->subst.vars, fn->subst.args, fn->subst.count);
        }
        pending[index] = fn_pending_own(fn, checked, args[index + 1]);
      }
    }
    if (args[index + 1] == MIR_NONE) {
      return MIR_NONE;
    }
  }
  for (uint32_t at = 0; at < data->nargs; at++) {
    if (pending[at] != MIR_NONE) {
      args[at + 1] = fn_pending_take(fn, pending[at], mir_b_ty(&fn->b, args[at + 1]));
    }
  }
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const MirValue result = fn_emit(fn, MOP_CallInd, args, data->nargs + 1, (MirImm){0}, data->elem);
  return fn_var_slots_back(fn, slots, nslots) ? result : MIR_NONE;
}
