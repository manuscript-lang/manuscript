/* compiler/lower/lower_funcval.c: function values whose parameters a call may leave out, and calls of function values.
 * A parameter the function type lets a caller omit crosses it as an optional: a call fills a missing argument with
 * none, and the function takes a none to its default. */
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/own/own.h"
#include "compiler/syntax/walk.h"
#include "compiler/mir/mir_analysis.h"

static void closure_hold(Lower *cx, uint32_t slot, bool borrowed, MirCaptureCloser *closer, uint32_t nclosers) {
  MirFunc *reserved = &cx->module->funcs.ptr[slot];
  reserved->scoped = borrowed;
  reserved->capture_closers = nclosers != 0 ? closer : NULL;
  reserved->ncapture_closers = nclosers;
}

static MirValue clone_borrowed_ret(MirBuilder *b, Lower *cx, bool src_borrowed, bool dst_borrowed, MirValue result,
                                   MirTy ret) {
  if (result != MIR_NONE && src_borrowed && !dst_borrowed && mir_needs_drop(cx->module, ret)) {
    return mir_b_clone(b, result, ret);
  }
  return result;
}

static LowerFn lower_closure_begin(Lower *cx, uint32_t module_index, uint32_t slot, bool init_closing,
                                   MirFunc *reserved_out, MirValue **values_out) {
  const MirFunc reserved = cx->module->funcs.ptr[slot];
  LowerFn body = lower_fn_begin(cx, module_index, &reserved, MFK_CLOSURE, 0, init_closing);
  body.returns_borrow = reserved.ret_borrowed;
  MirValue *values = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
  mir_b_params(&body.b, values, reserved.nparams);
  *reserved_out = reserved;
  *values_out = values;
  return body;
}

static bool lower_closure_end(LowerFn *body, uint32_t slot, MirTy ret, MirValue result) {
  fn_scope_unwind(body, 0);
  mir_b_ret(&body->b, ret == MIR_VOID ? MIR_NONE : result);
  return lower_fn_finish(body, slot, true, MFK_CLOSURE, ML_INTERNAL, NULL);
}

/* ---- parameters a function value may leave out ---- */

/* A borrowed parameter filled from `opt`: the payload of a given argument is the caller's, read in place; a default is
 * moved into a holder (an optional the enclosing scope owns, empty on the given path) and viewed from there. */
static MirValue unlift_view(LowerFn *fn, MirValue opt, const MsExpr *fallback, MirTy elem) {
  const MirTy opt_ty = mir_b_ty(&fn->b, opt);
  const MirValue present = mir_b_opt_is_some(&fn->b, opt);
  const MirBlock some_block = mir_b_new_block(&fn->b);
  const MirBlock none_block = mir_b_new_block(&fn->b);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirVar either = mir_b_declare_var(&fn->b, opt_ty, MM_BORROW);
  const MirVar holder = mir_b_declare_var(&fn->b, opt_ty, MM_MOVE);
  mir_b_cond_enter(&fn->b, present, some_block, none_block);
  mir_b_def_var(&fn->b, either, opt);
  mir_b_def_var(&fn->b, holder, mir_b_opt_none(&fn->b, opt_ty));
  mir_b_jmp(&fn->b, join);
  mir_b_switch_to(&fn->b, none_block);
  const MirTy saved_hint = fn->hint;
  fn->hint = elem;
  (void)fn_scope_begin(fn); /* the default's temporaries live only on this path */
  const MirValue other = fallback != NULL ? fn_expr(fn, fallback, LW_MOVE) : MIR_NONE;
  fn->hint = saved_hint;
  if (other == MIR_NONE) {
    return MIR_NONE;
  }
  mir_b_disown(&fn->b, other);
  const MirValue held = mir_b_opt_some(&fn->b, other, opt_ty);
  mir_b_def_var(&fn->b, either, held);
  mir_b_def_var(&fn->b, holder, held);
  fn_scope_end(fn);
  mir_b_jmp(&fn->b, join);
  mir_b_enter(&fn->b, join);
  fn_own(fn, fn_scope(fn), mir_b_use_var(&fn->b, holder));
  return mir_b_opt_get(&fn->b, mir_b_use_var(&fn->b, either), elem);
}

MirValue fn_unlift(LowerFn *fn, MirValue opt, const MsExpr *fallback, MirTy elem, MirMode mode) {
  if (mode != MM_MOVE && mir_needs_drop(fn->cx->module, elem)) {
    return unlift_view(fn, opt, fallback, elem);
  }
  const MirValue present = mir_b_opt_is_some(&fn->b, opt);
  const MirBlock some_block = mir_b_new_block(&fn->b);
  const MirBlock none_block = mir_b_new_block(&fn->b);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirValue result = mir_b_add_block_param(&fn->b, join, elem, MM_MOVE);
  const bool owns = mir_needs_drop(fn->cx->module, elem);
  mir_b_cond_enter(&fn->b, present, some_block, none_block);
  MirValue value = mir_b_opt_get(&fn->b, opt, elem);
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
  mir_b_enter(&fn->b, join);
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
    if (want->kind == MK_OPT && want->elem == to->args[at]) {
      /* The function wants a nullable of the argument: it moves in a copy, or looks at the argument as one. */
      const bool plain = !mir_needs_drop(cx->module, to->args[at]);
      if (takes && !plain && !gives) {
        const MirValue copy = mir_b_clone(&inner->b, a->values[at + 1], to->args[at]);
        a->args[at + 1] = mir_b_opt_some(&inner->b, copy, from->args[at]);
      } else if (plain || gives) {
        a->args[at + 1] = mir_b_opt_some(&inner->b, a->values[at + 1], from->args[at]);
        if (!takes && !plain && a->ndropped < 16) {
          a->dropped[a->ndropped++] = a->args[at + 1];
        }
        return true;
      } else if (mir_ty_opt_boxed(cx->module, to->args[at])) {
        const MirValue copy = mir_b_clone(&inner->b, a->values[at + 1], to->args[at]);
        a->args[at + 1] = mir_b_opt_some(&inner->b, copy, from->args[at]);
        if (a->ndropped < 16) {
          a->dropped[a->ndropped++] = a->args[at + 1];
        }
      } else {
        a->args[at + 1] = mir_b_opt_view(&inner->b, a->values[at + 1], from->args[at]);
      }
      return true;
    } else if (to->args[at] == MIR_PTR && from->args[at] != MIR_PTR && !takes) {
      /* A function that only reads its argument stands in for one that changes it (`var`): the wrapper is handed the
       * slot and reads the value out of it. */
      a->args[at + 1] = mir_b_load(&inner->b, a->values[at + 1], from->args[at]);
      return true;
    } else if (have->kind == MK_OPT && have->elem == from->args[at]) {
      a->args[at + 1] = mir_b_opt_get(&inner->b, a->values[at + 1], from->args[at]);
      if (takes && mir_needs_drop(cx->module, from->args[at])) {
        a->args[at + 1] = mir_b_clone(&inner->b, a->args[at + 1], from->args[at]);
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
      a->args[at + 1] = mir_b_load(&inner->b, kept, mir_b_ty(&inner->b, a->values[at + 1]));
    }
  } else if (gives && !takes && mir_needs_drop(cx->module, to->args[at])) {
    if (a->ndropped < 16) {
      a->dropped[a->ndropped++] = a->values[at + 1];
    }
  } else if (!gives && takes && mir_needs_drop(cx->module, from->args[at])) {
    a->args[at + 1] = mir_b_clone(&inner->b, a->args[at + 1], from->args[at]);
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
  MirFunc reserved;
  MirValue *values = NULL;
  LowerFn inner = lower_closure_begin(cx, fn->module_index, slot, true, &reserved, &values);
  MirValue *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
  args[0] = mir_b_closure_cap(&inner.b, values[0], 0, from_ty);
  Adapter adapter = {.inner = &inner, .from = from, .to = to, .values = values, .args = args};
  for (uint32_t at = 0; at < from->nargs; at++) {
    if (!adapt_argument(fn, &adapter, at, to_checked)) {
      return MIR_NONE;
    }
  }
  const MirValue result = mir_b_emit(&inner.b, MOP_CallInd, args, from->nargs + 1, (MirImm){0}, from->elem);
  for (uint32_t at = 0; at < adapter.ndropped; at++) {
    mir_b_drop(&inner.b, adapter.dropped[at]);
  }
  if (!lower_closure_end(&inner, slot, reserved.ret, result)) {
    (void)fn_fail(fn, "a function value could not be adapted");
    return MIR_NONE;
  }
  return fn_emit1(fn, MOP_ClosureNew, held, mir_imm_func(slot), to_ty);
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
  const MsCall *fact = ms_facts_call(fn->facts, expr->id);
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
        args[index + 1] = fn_opt_some(fn, args[index + 1], param_ty);
      }
      if (args[index + 1] == MIR_NONE) {
        return MIR_NONE;
      }
      continue;
    }
    if (written == NULL) {
      /* A parameter the call leaves out is none. */
      args[index + 1] = param_ty == MIR_VOID ? mir_b_unit(&fn->b) : mir_b_opt_none(&fn->b, param_ty);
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
        args[index + 1] = fn_emit1(fn, moves ? MOP_OptSome : MOP_OptView, args[index + 1], mir_imm_none(), param_ty);
      }
      if (moves && args[index + 1] != MIR_NONE && step + 1 < data->nargs &&
          (written->kind == MS_E_CALL || written->kind == MS_E_LIST ||
           (written->kind == MS_E_NAME && ms_facts_use(fn->facts, written->id) == MS_USE_MOVE))) {
        /* A fault in a later argument (`f(open(), g()?)`) closes what an earlier one already built. A value converted to
         * the nullable the parameter takes closes as that nullable. */
        MsTyTable *types = &fn->cx->program->types;
        MsTy checked = fn_subst(fn, fn_read_type(fn, written));
        const size_t declared = facts ? ms_ty_param_count(types, fact->callee_ty) : 0;
        if (declared != 0 && index + declared >= fact->arg_count && fn_type(fn, checked) != mir_b_ty(&fn->b, args[index + 1])) {
          checked = fn_subst(fn, ms_ty_params(types, fact->callee_ty)[index + declared - fact->arg_count].ty);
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

/* ---- a named function as a value ---- */

/* A closure without captures whose body calls `callee` with the closure's own arguments. */
uint32_t lower_forwarding_closure(Lower *cx, MirTy fn_ty, uint32_t callee) {
  const uint32_t slot = lower_closure_func(cx, fn_ty, NULL, 0);
  const MirFunc reserved = cx->module->funcs.ptr[slot];
  MirBuilder b;
  mir_b_init(&b, cx->module, reserved.name, reserved.params, reserved.nparams, reserved.ret);
  b.func.ret_borrowed = reserved.ret_borrowed;
  MirValue *values = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
  mir_b_params(&b, values, reserved.nparams);
  MirValue result = mir_b_call(&b, callee, values + 1, reserved.nparams - 1);
  if (result != MIR_NONE && cx->module->funcs.ptr[callee].ret_borrowed && !reserved.ret_borrowed &&
      mir_needs_drop(cx->module, reserved.ret)) {
    (void)lower_fail(cx, "a function value returns what its function borrows: the result type must say so, or the function must return an owner");
    return MIR_NONE;
  }
  mir_b_ret(&b, reserved.ret == MIR_VOID ? MIR_NONE : result);
  return lower_install_built(cx, slot, &b, true, MFK_CLOSURE, ML_INTERNAL) ? slot : MIR_NONE;
}

/* A forwarding closure whose type makes some parameters optional: a none is filled with the declared default of the
 * function `id`, whose copy `callee` the closure calls. */
static uint32_t lower_defaulting_closure(Lower *cx, MirTy fn_ty, uint32_t callee, MsSymbolId id) {
  const MsSymbol *symbol = &cx->program->symbols.ptr[id];
  const uint32_t slot = lower_closure_func(cx, fn_ty, NULL, 0);
  MirFunc reserved;
  MirValue *values = NULL;
  LowerFn fn = lower_closure_begin(cx, symbol->module, slot, false, &reserved, &values);
  MirValue *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
  const MirFunc target = cx->module->funcs.ptr[callee];
  const MsParams *declared = &symbol->decl->u.fn.params;
  for (uint32_t at = 1; at < reserved.nparams; at++) {
    args[at - 1] = values[at];
    const MirTy want = target.params[at - 1].ty;
    if (reserved.params[at].ty == want) {
      continue;
    }
    const MsParam *written = at - 1 < declared->len ? declared->ptr[at - 1] : NULL;
    args[at - 1] = fn_unlift(&fn, values[at], written != NULL ? written->def : NULL, want, (MirMode)target.params[at - 1].mode);
    if (args[at - 1] == MIR_NONE) {
      return MIR_NONE;
    }
  }
  MirValue result = mir_b_call(&fn.b, callee, args, reserved.nparams - 1);
  if (result != MIR_NONE && cx->module->funcs.ptr[callee].ret_borrowed && !reserved.ret_borrowed &&
      mir_needs_drop(cx->module, reserved.ret)) {
    result = fn_implicit_clone(&fn, result, false); /* the closure's result is its caller's to own */
  }
  return lower_closure_end(&fn, slot, reserved.ret, result) ? slot : MIR_NONE;
}

/* A function the standard library declares without a body, used as a value: a closure whose body is the runtime call. */
static uint32_t lower_native_closure(Lower *cx, MirTy fn_ty, MsSymbolId id) {
  const MsSymbol *symbol = &cx->program->symbols.ptr[id];
  const uint32_t slot = lower_closure_func(cx, fn_ty, NULL, 0);
  MirFunc reserved;
  MirValue *values = NULL;
  LowerFn fn = lower_closure_begin(cx, symbol->module, slot, false, &reserved, &values);
  const MirValue result = fn_builtin_named(&fn, id, reserved.nparams - 1, values + 1, reserved.ret);
  if (result != MIR_NONE && fn_fresh_owner(&fn, result)) {
    mir_b_disown(&fn.b, result);
  }
  return lower_closure_end(&fn, slot, reserved.ret, result) ? slot : MIR_NONE;
}

/* A user `extern fn` used as a value: a closure with no captures whose body calls the C function. */
static uint32_t lower_extern_closure(Lower *cx, MirTy fn_ty, MsSymbolId id) {
  const MsSymbol *symbol = &cx->program->symbols.ptr[id];
  const uint32_t slot = lower_closure_func(cx, fn_ty, NULL, 0);
  MirFunc reserved;
  MirValue *values = NULL;
  LowerFn fn = lower_closure_begin(cx, symbol->module, slot, false, &reserved, &values);
  const uint32_t argc = reserved.nparams - 1;
  MirParam *mir_params = argc == 0 ? NULL : MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, argc);
  for (uint32_t i = 0; i < argc; i++) {
    mir_params[i] = (MirParam){.ty = reserved.params[i + 1].ty, .mode = (uint8_t)MM_BORROW};
  }
  const MsName name = mir_name(cx->module, ms_names_span(cx->program->names, symbol->name));
  const MsSpan sym_name = ms_names_span(&cx->module->names, name);
  const MirExtern def = {.name = name,
                         .params = mir_params,
                         .nparams = argc,
                         .ret = reserved.ret,
                         .c_abi = !ms_span_starts_with_text(sym_name, "msrt_") &&
                                  !ms_span_starts_with_text(sym_name, "msstd_")};
  const uint32_t ext = mir_extern_intern(cx->module, &def);
  const MirValue result = mir_b_call_rt(&fn.b, ext, values + 1, argc);
  return lower_closure_end(&fn, slot, reserved.ret, result) ? slot : MIR_NONE;
}

/* A module function used as a value: a closure with no captures whose body calls it. */
MirValue fn_function_value(LowerFn *fn, const MsExpr *expr, const MsRef *ref) {
  Lower *cx = fn->cx;
  MirTy fn_ty = fn_node_ty(fn, expr->id);
  /* The type a binding gives the value may make parameters optional. */
  if (fn->hint != MIR_VOID && mir_ty_data(cx->module, fn->hint)->kind == MK_FN &&
      mir_ty_data(cx->module, fn->hint)->nargs == mir_ty_data(cx->module, fn_ty)->nargs) {
    fn_ty = fn->hint;
  }
  const MirTyData *data = mir_ty_data(cx->module, fn_ty);
  const MsSymbolId id = fn_symbol_at(cx, ref->decl);
  if (data->kind != MK_FN || id == 0) {
    (void)fn_fail(fn, "this function cannot be used as a value yet");
    return MIR_NONE;
  }
  const MsSymbol *named = &cx->program->symbols.ptr[id];
  uint32_t slot = MIR_NONE;
  if (named->native == MS_NATIVE_EXTERN) {
    if (!ms_check_is_user_module(cx->program, named->module)) {
      (void)fn_fail(fn, "this function cannot be used as a value yet");
      return MIR_NONE;
    }
    slot = lower_extern_closure(cx, fn_ty, id);
  } else if (named->native != MS_NATIVE_SOURCE) {
    (void)fn_fail(fn, "this function cannot be used as a value yet");
    return MIR_NONE;
  } else if (named->decl != NULL && named->decl->kind == MS_D_FN && named->decl->u.fn.bodiless) {
    slot = lower_native_closure(cx, fn_ty, id);
  } else {
    const LowerTarget target = lower_symbol_target(cx, id);
    MsTy bound[16] = {0};
    if (target.nvariables != 0 &&
        (target.nvariables > 16 || !ms_check_unify(&cx->program->types, target.ty, fn_node_checked(fn, expr->id),
                                                  target.variables, target.nvariables, bound))) {
      (void)fn_fail(fn, "a generic function's type arguments could not be found from its use as a value");
      return MIR_NONE;
    }
    const uint32_t callee = lower_instance(cx, &target, target.nvariables != 0 ? bound : NULL, target.nvariables, &fn->subst);
    if (callee == MIR_NONE) {
      return MIR_NONE;
    }
    bool lifted = false;
    for (uint32_t at = 0; at < data->nargs && at < cx->module->funcs.ptr[callee].nparams; at++) {
      lifted = lifted || data->args[at] != cx->module->funcs.ptr[callee].params[at].ty;
    }
    slot = lifted ? lower_defaulting_closure(cx, fn_ty, callee, id) : lower_forwarding_closure(cx, fn_ty, callee);
  }
  if (slot == MIR_NONE) {
    (void)fn_fail(fn, "a function value could not be built");
    return MIR_NONE;
  }
  return fn_emit0(fn, MOP_ClosureNew, mir_imm_func(slot), fn_ty);
}

/* Whether a bound-method closure must take the receiver `written` (of MIR type `ty`): it has parts to free, or it is a
 * resource of plain memory with a `close`. */
static bool fn_receiver_owned(LowerFn *fn, const MsExpr *written, MirTy ty) {
  uint32_t silent = MIR_NONE;
  return mir_needs_drop(fn->cx->module, ty) || fn_capture_closer(fn, fn_read_type(fn, written), ty, &silent);
}

/* The receiver a bound-method closure keeps: a dying temporary moves into the closure; a value some binding still owns
 * is a hidden copy. */
static MirValue fn_closure_owns(LowerFn *fn, const MsExpr *written, MirValue receiver, bool *borrowed, bool escapes,
                                MirCaptureCloser *closer, uint32_t *nclosers) {
  const bool place = written->kind == MS_E_NAME || written->kind == MS_E_MEMBER;
  if (place && !escapes) {
    *borrowed = true;
    return receiver;
  }
  if (place) {
    const MsRef *ref = written->kind == MS_E_NAME ? ms_facts_ref(fn->facts, written->id) : NULL;
    MirValue taken = MIR_NONE;
    MirVar owned_var = 0;
    if (ref != NULL && fn_closing_take(fn, ref, receiver, &taken)) {
      receiver = taken; /* a resource its scope closes gives its value to the closure */
    } else if (ref != NULL && ref->kind == MS_REF_LOCAL && fn_owned_local(fn, written, &owned_var) &&
               fn->b.vars.ptr[owned_var].mode == MM_MOVE) {
      fn_scope_var_released(fn, owned_var, true); /* an owning binding the maker does not use again goes to the closure */
    } else if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars &&
               fn->local_owns != NULL && fn->local_owns[ref->local] == 1) {
      mir_b_disown(&fn->b, receiver);
    } else {
      return fn_implicit_clone(fn, receiver, true);
    }
  } else {
    /* A call's result of plain memory is no scope's owner, but it is still a fresh value the closure must close. */
    const bool plain_call = written->kind == MS_E_CALL && !mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, receiver));
    if (!plain_call && fn_is_text_literal(written)) {
      receiver = fn_clone(fn, receiver, mir_b_ty(&fn->b, receiver)); /* a literal is static: the closure owns a copy */
    } else if (!plain_call && !fn_fresh_owner(fn, receiver)) {
      return fn_implicit_clone(fn, receiver, true);
    }
    if (!plain_call) {
      mir_b_disown(&fn->b, receiver);
    }
  }
  uint32_t silent = MIR_NONE;
  if (fn_capture_closer(fn, fn_read_type(fn, written), mir_b_ty(&fn->b, receiver), &silent)) {
    *closer = (MirCaptureCloser){0, silent}; /* the closure closes the resource it took when it is dropped */
    *nclosers = 1;
  }
  return receiver;
}

/* The slot-table index a mutating bound method shares (a `var` local or shared `var` param), else UINT32_MAX. */
static uint32_t shared_receiver_slot(LowerFn *fn, const MsExpr *left, const char *err) {
  const MsRef *place = left->kind == MS_E_NAME ? ms_facts_ref(fn->facts, left->id) : NULL;
  uint32_t at = UINT32_MAX;
  if (place != NULL && fn->closing != NULL) {
    at = place->kind == MS_REF_LOCAL && place->local < fn->nvars ? place->local
         : place->kind == MS_REF_PARAM && place->local < LOWER_MAX_CLOSING_PARAMS ? fn->nvars + place->local
                                                                                   : UINT32_MAX;
  }
  if (at == UINT32_MAX || !fn->closing_var[at]) {
    (void)fn_fail(fn, "%s", err);
    return UINT32_MAX;
  }
  return at;
}

static uint32_t reserve_bound_closure(LowerFn *fn, const MsExpr *expr, MirTy fn_ty, MirValue *receiver,
                                      MirTy receiver_ty, MirTy cap_ty, bool check_owned) {
  Lower *cx = fn->cx;
  bool borrowed = false;
  MirCaptureCloser *closer = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirCaptureCloser, 1);
  uint32_t nclosers = 0;
  if (check_owned && fn_receiver_owned(fn, expr->u.member.left, receiver_ty)) {
    *receiver = fn_closure_owns(fn, expr->u.member.left, *receiver, &borrowed,
                                ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE, closer, &nclosers);
  }
  const LowerCapture capture = {.kind = MS_REF_LOCAL, .ty = cap_ty};
  const uint32_t slot = lower_closure_func(cx, fn_ty, &capture, 1);
  closure_hold(cx, slot, borrowed, closer, nclosers);
  return slot;
}

static void bound_builder_params(Lower *cx, MirBuilder *b, const MirFunc *reserved, MirValue **values_out,
                                 MirValue **args_out, MirTy cap_ty) {
  mir_b_init(b, cx->module, reserved->name, reserved->params, reserved->nparams, reserved->ret);
  b->func.ret_borrowed = reserved->ret_borrowed;
  MirValue *values = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved->nparams + 2);
  mir_b_params(b, values, reserved->nparams);
  MirValue *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved->nparams + 1);
  args[0] = mir_b_closure_cap(b, values[0], 0, cap_ty);
  for (uint32_t at = 1; at < reserved->nparams; at++) {
    args[at] = values[at];
  }
  *values_out = values;
  *args_out = args;
}

static MirValue finish_bound_closure(LowerFn *fn, uint32_t slot, MirBuilder *b, const MirFunc *reserved,
                                     MirValue result, bool src_borrowed, MirValue receiver, MirTy fn_ty,
                                     const char *err) {
  result = clone_borrowed_ret(b, fn->cx, src_borrowed, reserved->ret_borrowed, result, reserved->ret);
  mir_b_ret(b, reserved->ret == MIR_VOID ? MIR_NONE : result);
  if (!lower_install_built(fn->cx, slot, b, true, MFK_CLOSURE, ML_INTERNAL)) {
    (void)fn_fail(fn, "%s", err);
    return MIR_NONE;
  }
  return fn_emit1(fn, MOP_ClosureNew, receiver, mir_imm_func(slot), fn_ty);
}

/* `receiver.operation` where the standard library declares the operation without a body: a closure holding a copy of
 * the receiver whose body is the runtime call, made as a call of the operation is. */
static MirValue bound_native_method(LowerFn *fn, const MsExpr *expr, MirTy fn_ty) {
  Lower *cx = fn->cx;
  const MirTyData *data = mir_ty_data(cx->module, fn_ty);
  const MsTy owner = fn_node_checked(fn, expr->u.member.left->id);
  const MsSpan operation = ms_names_span(cx->program->names, expr->u.member.name);
  const bool changes = fn_native_changes_receiver(fn, owner, operation, data->elem);
  MirValue receiver = MIR_NONE;
  MirTy slot_ty = MIR_VOID;
  if (changes) {
    const uint32_t at = shared_receiver_slot(fn, expr->u.member.left,
                                             "an operation that changes its receiver as a value needs a local `var` receiver");
    if (at == UINT32_MAX) {
      return MIR_NONE;
    }
    receiver = fn->closing[at];
    slot_ty = fn->closing_types[at];
  } else {
    receiver = fn_expr(fn, expr->u.member.left, LW_BORROW);
  }
  if (receiver == MIR_NONE) {
    return MIR_NONE;
  }
  const MirTy receiver_ty = changes ? slot_ty : mir_b_ty(&fn->b, receiver);
  const MirTy cap_ty = changes ? MIR_PTR : receiver_ty;
  const uint32_t slot = reserve_bound_closure(fn, expr, fn_ty, &receiver, receiver_ty, cap_ty, !changes);
  MirFunc reserved;
  MirValue *values = NULL;
  LowerFn body = lower_closure_begin(cx, fn->module_index, slot, true, &reserved, &values);
  body.subst = fn->subst;
  MirValue *args = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)reserved.nparams + 1);
  args[0] = mir_b_closure_cap(&body.b, values[0], 0, cap_ty);
  const MirValue address = args[0];
  if (changes) {
    args[0] = mir_b_load(&body.b, address, receiver_ty);
  }
  body.native_arg_moves = 0;
  for (uint32_t at = 1; at < reserved.nparams; at++) {
    args[at] = values[at];
    if (at < 32 && reserved.params[at].mode == MM_MOVE) {
      body.native_arg_moves |= 1u << at;
      if (mir_needs_drop(cx->module, reserved.params[at].ty)) {
        fn_own(&body, fn_scope(&body), values[at]);
      }
    }
  }
  MirValue result = MIR_NONE;
  fn_native_returns_view(&body, owner, operation, reserved.ret_borrowed);
  bool done = changes ? fn_native_through(&body, address, owner, operation, data->nargs + 1, args, reserved.ret, &result)
                      : fn_native_on(&body, NULL, owner, operation, data->nargs + 1, args, reserved.ret, &result);
  if (!done && !changes && !body.failed) {
    result = fn_native_default(&body, owner, operation, data->nargs + 1, args, reserved.ret);
    done = result != MIR_NONE || reserved.ret == MIR_VOID;
  }
  fn_native_returns_view(&body, owner, operation, false);
  if (!done || body.failed) {
    (void)fn_fail(fn, "the operation `%.*s` cannot be used as a value yet", (int)operation.len, (const char *)operation.ptr);
    return MIR_NONE;
  }
  if (reserved.ret != MIR_VOID && result != MIR_NONE) {
    if (!fn_owns_result(&body, result) && !reserved.ret_borrowed && mir_needs_drop(cx->module, reserved.ret)) {
      result = fn_relay_clone(&body, result);
    } else if (fn_owns_result(&body, result)) {
      mir_b_disown(&body.b, result);
    }
  }
  if (!lower_closure_end(&body, slot, reserved.ret, result)) {
    (void)fn_fail(fn, "a bound method could not be built");
    return MIR_NONE;
  }
  return fn_emit1(fn, MOP_ClosureNew, receiver, mir_imm_func(slot), fn_ty);
}

/* `view.operation` where `view` is an interface value: a closure that holds a copy of the view and dispatches the
 * operation through it when called. */
static MirValue bound_operation(LowerFn *fn, const MsExpr *expr, const MsRef *ref, MirTy fn_ty) {
  Lower *cx = fn->cx;
  const MirTyData *data = mir_ty_data(cx->module, fn_ty);
  MirValue receiver = fn_expr(fn, expr->u.member.left, LW_BORROW);
  if (receiver == MIR_NONE) {
    return MIR_NONE;
  }
  const MirTy receiver_ty = mir_b_ty(&fn->b, receiver);
  const MirTyData *view = mir_ty_data(cx->module, receiver_ty);
  if (data->kind != MK_FN || view->kind != MK_IFACE) {
    (void)fn_fail(fn, "an operation of a bound type cannot be used as a value yet (at %u:%u)", expr->pos.line, expr->pos.column);
    return MIR_NONE;
  }
  const uint32_t slot = reserve_bound_closure(fn, expr, fn_ty, &receiver, receiver_ty, receiver_ty, true);
  const MirFunc reserved = cx->module->funcs.ptr[slot];
  MirBuilder b;
  MirValue *values = NULL, *args = NULL;
  bound_builder_params(cx, &b, &reserved, &values, &args, receiver_ty);
  const MirImm method = {.tag = MI_METHOD, .a = view->id, .b = fn_operation_index(fn, expr, ref->index)};
  const MirValue result = mir_b_emit(&b, MOP_CallMethod, args, reserved.nparams, method, reserved.ret);
  return finish_bound_closure(fn, slot, &b, &reserved, result,
                              cx->module->ifaces.ptr[view->id].methods[method.b].ret_borrowed, receiver, fn_ty,
                              "a bound operation could not be built");
}

/* `receiver.method` used as a value: a closure that holds a copy of the receiver and calls the method with it. */
MirValue fn_bound_method(LowerFn *fn, const MsExpr *expr, const MsRef *ref, const MsExpr *typed) {
  Lower *cx = fn->cx;
  const MirTy fn_ty = fn_node_ty(fn, typed->id);
  const MirTyData *data = mir_ty_data(cx->module, fn_ty);
  MsCall call = {.callee = *ref, .callee_ty = ms_facts_type(fn->facts, typed->id)};
  LowerTarget target;
  if (data->kind == MK_FN && (ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_METHOD) &&
      !fn_callee_target(fn, &call, &target)) {
    return bound_native_method(fn, expr, fn_ty);
  }
  if (ref->kind == MS_REF_OPERATION) {
    return bound_operation(fn, expr, ref, fn_ty);
  }
  if (data->kind != MK_FN || ref->kind != MS_REF_METHOD) {
    (void)fn_fail(fn, "this method cannot be used as a value yet (reference kind %d at %u:%u)", (int)ref->kind, expr->pos.line,
                  expr->pos.column);
    return MIR_NONE;
  }
  const bool changes = (target.receiver_flags & MS_PARAM_VAR) != 0;
  MirValue shared = MIR_NONE;
  if (changes) {
    const uint32_t at = shared_receiver_slot(fn, expr->u.member.left,
                                             "a method that changes its receiver as a value needs a local `var` receiver");
    if (at == UINT32_MAX) {
      return MIR_NONE;
    }
    shared = fn->closing[at];
  }
  MsTy bound[16] = {0};
  uint32_t ntype_args = 0;
  if (target.variables != NULL) {
    MsTy pattern = target.ty;
    if (ms_ty_kind(&cx->program->types, pattern) == MS_TY_FUNCTION &&
        ms_ty_result_ref(&cx->program->types, pattern) &&
        !ms_ty_result_ref(&cx->program->types, call.callee_ty)) {
      const MsTyRow *row = ms_ty_row(&cx->program->types, pattern);
      MsTyParamList params = {0};
      for (uint32_t at = 0; at < row->param_count; at++) {
        ms_ty_param_list_push(&params, ms_ty_params(&cx->program->types, pattern)[at]);
      }
      const MsTyDesc desc = {.name = row->name, .id = row->id, .kind = MS_TY_FUNCTION, .params = params.ptr,
                             .param_count = row->param_count, .result = row->result, .result_ref = false};
      pattern = ms_ty_intern(&cx->program->types, &desc);
      ms_ty_param_list_free(&params);
    }
    if (target.nvariables > 16 || !ms_check_unify(&cx->program->types, pattern, call.callee_ty, target.variables,
                                                  target.nvariables, bound)) {
      (void)fn_fail(fn, "a method's type arguments could not be found from its use as a value");
      return MIR_NONE;
    }
    (void)ms_check_unify(&cx->program->types, target.receiver, fn_node_checked(fn, expr->u.member.left->id),
                         target.variables, target.nvariables, bound);
    ntype_args = target.nvariables;
  }
  fn->last_vars = (LowerSubst){0};
  if (ntype_args != 0) {
    MsTy *concrete = MS_ARENA_NEW_ARRAY(&cx->program->arena, MsTy, ntype_args);
    for (uint32_t at = 0; at < ntype_args; at++) {
      concrete[at] = fn_subst(fn, bound[at]);
    }
    fn->last_vars = (LowerSubst){target.variables, concrete, ntype_args};
  }
  const uint32_t callee = lower_instance(cx, &target, ntype_args != 0 ? bound : NULL, ntype_args, &fn->subst);
  if (callee == MIR_NONE) {
    return MIR_NONE;
  }
  MirValue receiver = changes ? shared : fn_expr(fn, expr->u.member.left, LW_BORROW);
  if (receiver == MIR_NONE) {
    return MIR_NONE;
  }
  const MirTy receiver_ty = mir_b_ty(&fn->b, receiver);
  fn->last_receiver = changes ? MIR_NONE : receiver;
  fn->has_last_receiver = !changes;
  const bool owns = !changes && fn_receiver_owned(fn, expr->u.member.left, receiver_ty);
  const uint32_t slot = reserve_bound_closure(fn, expr, fn_ty, &receiver, receiver_ty, receiver_ty, !changes);
  const MirFunc reserved = cx->module->funcs.ptr[slot];
  MirBuilder b;
  MirValue *values = NULL, *args = NULL;
  bound_builder_params(cx, &b, &reserved, &values, &args, receiver_ty);
  if (owns && (target.receiver_flags & MS_PARAM_MOVE) != 0) {
    args[0] = mir_b_clone(&b, args[0], receiver_ty);
  }
  const MirValue result = mir_b_call(&b, callee, args, reserved.nparams);
  return finish_bound_closure(fn, slot, &b, &reserved, result, cx->module->funcs.ptr[callee].ret_borrowed, receiver,
                              fn_ty, "a bound method could not be built");
}
