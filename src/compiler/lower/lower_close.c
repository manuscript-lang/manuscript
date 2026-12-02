/* compiler/lower/lower_close.c: resources closed where their scope ends. A local whose type implements Closeable
 * (the `closers` fact) lives in a memory slot owned by its scope (`scope.own S K slot`, K = the close thunk + 2);
 * drop elaboration closes it on every path that still holds it. The thunks take the slot's address, so the same
 * close serves the scope end and an unwinding fault. A fallible close hands its Result to the function's close
 * exit, which returns the error, or faults when the function has no error to return. */
#include <stdio.h>
#include "compiler/lower/lower_fn.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/check/properties.h"
#include "compiler/own/closers.h"

enum { OK_CASE = 0, ERR_CASE = 1 };
static const char *const NO_ERROR_MESSAGE = "a resource could not be closed: its close returned an error";

static MirImm imm_ty(MirTy ty) {
  return (MirImm){.tag = MI_TY, .a = ty};
}

static MsName named(Lower *cx, const char *base, uint32_t first, uint32_t second) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "%s.%u.%u", base, first, second);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

/* Ends a generated function with a posted fault: the message is posted and an undefined value returned, so the
 * caller finds the fault pending and leaves by its own exit. */
static void post_fault(MirBuilder *b) {
  const MirTy one[1] = {MIR_STR};
  const MirImm text = {.tag = MI_STR, .a = (uint32_t)ms_names_intern(&b->module->strings, ms_span_of_text(NO_ERROR_MESSAGE))};
  const MirValue message = mir_b_emit(b, MOP_StrLit, NULL, 0, text, MIR_STR);
  const uint32_t post = mir_extern_get(b->module, ms_span_of_text("msrt_panic"), one, 1, MIR_VOID, false, MR_POSTS_FAULT);
  (void)mir_b_emit(b, MOP_CallRt, &message, 1, mir_imm_ext(post), MIR_VOID);
}

static void fault_return(MirBuilder *b) {
  post_fault(b);
  MirValue undef = MIR_NONE;
  if (b->func.ret != MIR_VOID) {
    undef = mir_b_emit(b, MOP_Undef, NULL, 0, mir_imm_none(), b->func.ret);
  }
  mir_b_ret(b, undef);
}

/* ---- close thunks: `fn(slot: ptr)` ---- */

/* The value in the slot at `slot`, taken out when it owns something. */
static MirValue take_from(MirBuilder *b, MirValue slot, MirTy ty, bool owns) {
  return mir_b_emit(b, owns ? MOP_Take : MOP_Load, &slot, 1, imm_ty(ty), ty);
}

/* `fn(slot)`: closes the value the slot holds. `result` returns the close's own result, else it is dropped. */
static uint32_t add_thunk(Lower *cx, MsName name, uint32_t method, MirTy ty, bool result) {
  MirModule *module = cx->module;
  const MirTy method_ret = module->funcs.ptr[method].ret;
  MirBuilder b;
  const MirParam param = {MIR_PTR, (uint8_t)MM_BORROW};
  mir_b_init(&b, module, name, &param, 1, result ? method_ret : MIR_VOID);
  b.func.linkage = ML_INTERNAL;
  MirValue slot = MIR_NONE;
  mir_b_params(&b, &slot, 1);
  const MirValue value = take_from(&b, slot, ty, mir_needs_drop(module, ty));
  const MirValue closed = mir_b_call(&b, method, &value, 1);
  if (result) {
    mir_b_ret(&b, closed);
  } else {
    if (closed != MIR_NONE && mir_needs_drop(module, method_ret)) {
      (void)mir_b_emit(&b, MOP_Drop, &closed, 1, (MirImm){0}, MIR_NONE);
    }
    mir_b_ret(&b, mir_b_unit(&b));
  }
  uint32_t id = MIR_NONE;
  return mir_b_finish(&b, &id) ? id : MIR_NONE;
}

static bool result_def(const MirModule *module, MirTy ty, const MirAltDef **def) {
  const MirTyData *data = mir_ty_data(module, ty);
  if (data->kind != MK_ALT || module->alts.ptr[data->id].std != MSTD_RESULT) {
    return false;
  }
  *def = &module->alts.ptr[data->id];
  return true;
}

/* The silent thunk of `method` on `ty` and, for a fallible close, the thunk that returns its Result. */
static bool close_thunks(Lower *cx, uint32_t method, MirTy ty, uint32_t *silent) {
  const MsName name = named(cx, "close.slot", method, 0);
  *silent = mir_func_by_name(cx->module, name);
  if (*silent != MIR_NONE) {
    return true;
  }
  const MirAltDef *def = NULL;
  const bool fallible = result_def(cx->module, cx->module->funcs.ptr[method].ret, &def);
  uint32_t result = MIR_NONE;
  if (fallible) {
    result = add_thunk(cx, named(cx, "close.result", method, 0), method, ty, true);
    if (result == MIR_NONE) {
      return false;
    }
  }
  *silent = add_thunk(cx, name, method, ty, false);
  if (*silent == MIR_NONE) {
    return false;
  }
  if (fallible) {
    cx->module->funcs.ptr[*silent].has_slot_result = true;
    cx->module->funcs.ptr[*silent].slot_result = result;
  }
  return true;
}

/* ---- close exits: the error edge of a failing close ---- */

/* The error a failed close `Result` carries, as a `Result` of the function's type. The outcome's other parts are
 * released: nothing else holds them. */
static MirValue convert(MirBuilder *b, MirModule *module, MirValue outcome, uint32_t from, MirTy ret, uint32_t to) {
  const MirTy error = module->alts.ptr[from].cases[ERR_CASE].fields[0].ty;
  const bool owns = mir_needs_drop(module, error);
  const MirImm field = {.tag = MI_ALTFIELD, .a = from, .b = ERR_CASE, .c = 0};
  const MirValue payload = mir_b_emit(b, owns ? MOP_AltTake : MOP_AltGet, &outcome, 1, field, error);
  if (owns) {
    const MirImm taken = {.tag = MI_ALTMASK, .a = from, .b = ERR_CASE, .c = 1};
    (void)mir_b_emit(b, MOP_AltRelease, &outcome, 1, taken, MIR_NONE);
  }
  const MirImm failed = {.tag = MI_CASE, .a = to, .b = ERR_CASE};
  return mir_b_emit(b, MOP_AltNew, &payload, 1, failed, ret);
}

/* Drops `value` when it owns anything: a scalar wrapper's `Result` has nothing to release. */
static void drop_owned(MirBuilder *b, const MirModule *module, MirValue value) {
  if (mir_needs_drop(module, mir_b_ty(b, value))) {
    (void)mir_b_emit(b, MOP_Drop, &value, 1, (MirImm){0}, MIR_NONE);
  }
}

/* The resources a pending result holds close before the close that failed faults; their own errors are lost. */
static void pending_close(Lower *cx, MirBuilder *b, MsTy checked, MirValue pending) {
  const uint32_t close = lower_part_close(cx, checked);
  if (close == MIR_NONE) {
    drop_owned(b, cx->module, pending);
    return;
  }
  drop_owned(b, cx->module, mir_b_call(b, close, &pending, 1));
}

/* `fn(move outcome [, move pending]) -> ret`: the function's result for a failed close, `outcome` being the
 * close's `Result`. A function returning a Result with the same error type returns that error (the pending result
 * wins when it already failed); any other function faults, since the close has nowhere to return its error. */
static uint32_t add_exit(Lower *cx, MirTy ret, MsTy ret_checked, MirTy outcome_ty, bool pending) {
  MirModule *module = cx->module;
  /* A pending result that holds a resource closes it before the fault, through the checked type: it is part of the name. */
  const bool closes_pending = pending && ret_checked != MS_TY_NONE && ms_check_holds_resource(cx->program, ret_checked) &&
                              lower_parts_supported(cx, ret_checked);
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "%s.%u.%u", pending ? "close.exit.pending" : "close.exit", (unsigned)ret, (unsigned)outcome_ty);
  if (closes_pending) {
    ms_strbuild_printf(&text, ".t%u", (unsigned)ret_checked);
  }
  const MsName name = mir_name(module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  const uint32_t found = mir_func_by_name(module, name);
  if (found != MIR_NONE) {
    return found;
  }
  const MirAltDef *from = NULL, *to = NULL;
  const bool known = result_def(module, outcome_ty, &from) && from->cases[ERR_CASE].nfields > 0;
  const bool returns = known && result_def(module, ret, &to) && to->cases[ERR_CASE].nfields > 0 &&
                       to->cases[ERR_CASE].fields[0].ty == from->cases[ERR_CASE].fields[0].ty;
  const MirParam params[2] = {{outcome_ty, (uint8_t)MM_MOVE}, {ret, (uint8_t)MM_MOVE}};
  MirBuilder b;
  mir_b_init(&b, module, name, params, pending ? 2 : 1, ret);
  b.func.linkage = ML_INTERNAL;
  MirValue values[2] = {MIR_NONE, MIR_NONE};
  mir_b_params(&b, values, pending ? 2 : 1);
  const MirImm none = {0};
  /* A pending failure of another error type still wins: the close error has nowhere to go, but the body's does. */
  const bool keeps_pending = pending && !returns && result_def(module, ret, &to) && to->cases[ERR_CASE].nfields > 0;
  if (returns || keeps_pending) {
    if (pending) {
      const MirValue tag = mir_b_emit(&b, MOP_AltTag, &values[1], 1, none, MIR_INT);
      const MirValue is_error = mir_b_icmp(&b, MCC_NE, tag, mir_b_iconst(&b, OK_CASE));
      const MirBlock keep = mir_b_new_block(&b);
      const MirBlock replace = mir_b_new_block(&b);
      mir_b_br_if(&b, is_error, keep, NULL, 0, replace, NULL, 0);
      mir_b_seal_block(&b, keep);
      mir_b_seal_block(&b, replace);
      mir_b_switch_to(&b, keep);
      drop_owned(&b, module, values[0]);
      mir_b_ret(&b, values[1]);
      mir_b_switch_to(&b, replace);
      if (closes_pending) {
        pending_close(cx, &b, ret_checked, values[1]);
      } else {
        drop_owned(&b, module, values[1]);
      }
    }
    if (keeps_pending) {
      drop_owned(&b, module, values[0]);
      fault_return(&b);
      uint32_t built = MIR_NONE;
      return mir_b_finish(&b, &built) ? built : MIR_NONE;
    }
    mir_b_ret(&b, convert(&b, module, values[0], (uint32_t)(from - module->alts.ptr), ret, (uint32_t)(to - module->alts.ptr)));
  } else {
    for (uint32_t at = 0; at < (pending ? 2u : 1u); at++) {
      if (at == 1 && closes_pending) {
        pending_close(cx, &b, ret_checked, values[1]);
      } else {
        drop_owned(&b, module, values[at]);
      }
    }
    fault_return(&b);
  }
  uint32_t id = MIR_NONE;
  return mir_b_finish(&b, &id) ? id : MIR_NONE;
}

/* The function's close exits, made on its first fallible resource; `outcome_ty` is the close's `Result`. */
static bool ensure_exits(LowerFn *fn, MirTy outcome_ty) {
  if (fn->b.func.has_close_exit) {
    return true;
  }
  const uint32_t plain = add_exit(fn->cx, fn->ret, fn->ret_checked, outcome_ty, false);
  const uint32_t pending = add_exit(fn->cx, fn->ret, fn->ret_checked, outcome_ty, true);
  if (plain == MIR_NONE || pending == MIR_NONE) {
    return fn_fail(fn, "the close exit functions were not built");
  }
  fn->b.func.has_close_exit = true;
  fn->b.func.close_exit[0] = plain;
  fn->b.func.close_exit[1] = pending;
  return true;
}

/* After the close of a part returned `result`: a failure posts a fault, and the code goes on closing what it still
 * holds; the fault leaves by the next exit site. The result is dropped. */
void lower_close_check(MirBuilder *b, MirValue result) {
  const MirAltDef *def = NULL;
  if (result == MIR_NONE || !result_def(b->module, mir_b_ty(b, result), &def)) {
    return;
  }
  const MirImm none = {0};
  const MirValue tag = mir_b_emit(b, MOP_AltTag, &result, 1, none, MIR_INT);
  const MirBlock failed = mir_b_new_block(b);
  const MirBlock ok = mir_b_new_block(b);
  mir_b_br_if(b, mir_b_icmp(b, MCC_NE, tag, mir_b_iconst(b, OK_CASE)), failed, NULL, 0, ok, NULL, 0);
  mir_b_seal_block(b, failed);
  mir_b_switch_to(b, failed);
  post_fault(b);
  mir_b_br(b, ok, NULL, 0);
  mir_b_seal_block(b, ok);
  mir_b_switch_to(b, ok);
  if (mir_needs_drop(b->module, mir_b_ty(b, result))) {
    (void)mir_b_emit(b, MOP_Drop, &result, 1, none, MIR_NONE);
  }
}

/* ---- the binding ---- */

/* A `var` slot that only drops serves a `var` that moves: the others keep their value in a variable. */
/* `in_slot`: the binding is a parameter, whose slot an assignment into it takes from and puts back into. */
static bool lowerable(uint16_t flags, bool in_slot) {
  if ((flags & MS_CLOSER_DROP) != 0 && (flags & MS_CLOSER_MOVED) == 0) {
    return false;
  }
  const bool taken = (flags & MS_CLOSER_PARTS) != 0 && (flags & MS_CLOSER_TAKEN) != 0;
  /* A `var` slot changes in place through its slot; any other closer must not be changed. */
  const bool changed = !in_slot && (flags & MS_CLOSER_MUTATED) != 0 && (flags & (MS_CLOSER_DROP | MS_CLOSER_VAR)) == 0;
  return (flags & MS_CLOSER_CONSUMES) != 0 && !taken && !changed &&
         (flags & (MS_CLOSER_WRITES_BACK | MS_CLOSER_PARTIAL)) == 0;
}

static bool closer_for(LowerFn *fn, const MsCloser *closer, MsTy checked, bool in_slot) {
  if (closer == NULL || fn->closing == NULL) {
    return false;
  }
  /* A type that mentions a type variable closes only in the instances whose type does. */
  const MsTy ty = ms_ty_subst(&fn->cx->program->types, checked, fn->subst.vars, fn->subst.args, fn->subst.count);
  uint16_t flags = closer->flags;
  MsCloser instance;
  if ((flags & MS_CLOSER_GENERIC) != 0) {
    if (!ms_own_closer_of(fn->cx->program, ty, &instance)) {
      if ((flags & MS_CLOSER_VAR) == 0) {
        return false;
      }
      /* A `var` of an instance with nothing to close still holds its value in a slot that drops it. */
      instance = (MsCloser){.flags = MS_CLOSER_DROP | MS_CLOSER_CONSUMES};
      flags = (uint16_t)(flags & ~MS_CLOSER_VAR);
    }
    flags = (uint16_t)((flags & ~MS_CLOSER_GENERIC) | instance.flags);
  }
  if ((flags & MS_CLOSER_DROP) != 0 && !mir_needs_drop(fn->cx->module, fn_type(fn, ty))) {
    return false;
  }
  return lowerable(flags, in_slot) && ((flags & MS_CLOSER_PARTS) == 0 || lower_parts_supported(fn->cx, ty));
}

bool fn_closer_for(LowerFn *fn, const MsCloser *closer, MsTy checked) {
  return closer_for(fn, closer, checked, false);
}

bool fn_param_closer_for(LowerFn *fn, const MsCloser *closer, MsTy checked) {
  return closer_for(fn, closer, checked, true);
}

/* Puts `value` in a fresh slot owned by the innermost scope and returns the slot; `owns` says it needs a drop. */
static MirValue own_slot_in(LowerFn *fn, uint32_t scope, MirTy ty, MirValue value, uint32_t silent) {
  const MirImm none = {0};
  const bool owns = mir_needs_drop(fn->cx->module, ty);
  const MirValue slot = mir_b_emit(&fn->b, MOP_Slot, NULL, 0, imm_ty(ty), MIR_PTR);
  const MirValue stored[2] = {slot, value};
  (void)mir_b_emit(&fn->b, owns ? MOP_Put : MOP_Store, stored, 2, none, MIR_NONE);
  /* A temporary of a bind statement ends before the name the statement binds, which is registered above it. */
  const MirImm own = {.tag = MI_SCOPE, .a = scope, .b = silent + 2, .c = fn->bind_scope != 0 && scope + 1 != fn->bind_scope ? 1u : 0u};
  (void)mir_b_emit(&fn->b, MOP_ScopeOwn, &slot, 1, own, MIR_NONE);
  for (uint32_t depth = fn->nopen; depth > 0; depth--) {
    if (fn->open[depth - 1] == scope) {
      fn->open_closes[depth - 1] = ++fn->own_seq;
      break;
    }
  }
  return slot;
}

static MirValue own_slot(LowerFn *fn, MirTy ty, MirValue value, uint32_t silent) {
  return own_slot_in(fn, fn_scope(fn), ty, value, silent);
}

/* `fn(slot)`: takes the value the slot holds and drops it. */
static uint32_t drop_thunk(Lower *cx, MirTy ty) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "close.drop.%u", (unsigned)ty);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) {
    return found;
  }
  MirBuilder b;
  const MirParam param = {MIR_PTR, (uint8_t)MM_BORROW};
  mir_b_init(&b, cx->module, name, &param, 1, MIR_VOID);
  b.func.linkage = ML_INTERNAL;
  MirValue slot = MIR_NONE;
  mir_b_params(&b, &slot, 1);
  const MirValue value = take_from(&b, slot, ty, true);
  (void)mir_b_emit(&b, MOP_Drop, &value, 1, (MirImm){0}, MIR_NONE);
  mir_b_ret(&b, mir_b_unit(&b));
  uint32_t id = MIR_NONE;
  return mir_b_finish(&b, &id) ? id : MIR_NONE;
}

/* The silent close thunk for the type `checked` (in the function's terms), with its exits made. A type that is not
 * Closeable closes its parts. */
static bool prepare_method(LowerFn *fn, MsTy checked, MirTy ty, bool fields_only, uint32_t *silent, uint32_t *method_out) {
  Lower *cx = fn->cx;
  const MsTy concrete = ms_ty_subst(&cx->program->types, checked, fn->subst.vars, fn->subst.args, fn->subst.count);
  MsCloser plain;
  if (!ms_own_closer_of(cx->program, concrete, &plain)) { /* a `var` that only drops its value */
    *silent = drop_thunk(cx, ty);
    return *silent != MIR_NONE || fn_fail(fn, "the drop of a variable could not be lowered");
  }
  const bool parts = fields_only || (!ms_check_closeable(cx->program, concrete) && ms_ty_kind(&cx->program->types, concrete) != MS_TY_CONTRACT);
  const bool iface = ms_ty_kind(&cx->program->types, concrete) == MS_TY_CONTRACT;
  const uint32_t method = iface ? lower_close_iface(cx, concrete)
                          : parts ? lower_close_parts(cx, concrete) : lower_named_method(cx, concrete, MS_HOOK_CLOSE);
  if (method == MIR_NONE || !close_thunks(cx, method, ty, silent)) {
    return fn_fail(fn, "the close of a resource binding could not be lowered");
  }
  if (method_out != NULL) {
    *method_out = method;
  }
  const MirAltDef *def = NULL;
  if (result_def(cx->module, cx->module->funcs.ptr[method].ret, &def) && !ensure_exits(fn, cx->module->funcs.ptr[method].ret)) {
    return false;
  }
  return true;
}

static bool prepare(LowerFn *fn, MsTy checked, MirTy ty, bool fields_only, uint32_t *silent) {
  return prepare_method(fn, checked, ty, fields_only, silent, NULL);
}

/* `fn(slot)`: closes the value the slot holds; a close that returns an error faults. A pending constructor field or
 * temporary has no caller to take the error. */
static uint32_t fault_thunk(Lower *cx, uint32_t method, MirTy ty) {
  MirModule *module = cx->module;
  const MsName name = named(cx, "close.fault", method, 0);
  const uint32_t found = mir_func_by_name(module, name);
  if (found != MIR_NONE) {
    return found;
  }
  const MirTy method_ret = module->funcs.ptr[method].ret;
  const MirAltDef *def = NULL;
  MirBuilder b;
  const MirParam param = {MIR_PTR, (uint8_t)MM_BORROW};
  mir_b_init(&b, module, name, &param, 1, MIR_VOID);
  b.func.linkage = ML_INTERNAL;
  MirValue slot = MIR_NONE;
  mir_b_params(&b, &slot, 1);
  const MirValue value = take_from(&b, slot, ty, mir_needs_drop(module, ty));
  const MirValue closed = mir_b_call(&b, method, &value, 1);
  if (closed != MIR_NONE && result_def(module, method_ret, &def)) {
    const MirImm none = {0};
    const MirValue tag = mir_b_emit(&b, MOP_AltTag, &closed, 1, none, MIR_INT);
    const MirValue failed = mir_b_icmp(&b, MCC_NE, tag, mir_b_iconst(&b, OK_CASE));
    const MirBlock bad = mir_b_new_block(&b);
    const MirBlock good = mir_b_new_block(&b);
    mir_b_br_if(&b, failed, bad, NULL, 0, good, NULL, 0);
    mir_b_seal_block(&b, bad);
    mir_b_seal_block(&b, good);
    mir_b_switch_to(&b, bad);
    (void)mir_b_emit(&b, MOP_Drop, &closed, 1, none, MIR_NONE);
    fault_return(&b);
    mir_b_switch_to(&b, good);
  }
  if (closed != MIR_NONE && mir_needs_drop(module, method_ret)) {
    (void)mir_b_emit(&b, MOP_Drop, &closed, 1, (MirImm){0}, MIR_NONE);
  }
  mir_b_ret(&b, mir_b_unit(&b));
  uint32_t id = MIR_NONE;
  return mir_b_finish(&b, &id) ? id : MIR_NONE;
}

uint32_t lower_vtable_close_drop(Lower *cx, MsTy receiver, MirTy data_ty) {
  MsCloser closer;
  if (!ms_own_closer_of(cx->program, receiver, &closer) || !lowerable(closer.flags, false) ||
      ((closer.flags & MS_CLOSER_PARTS) != 0 && !lower_parts_supported(cx, receiver))) {
    return MIR_NONE;
  }
  LowerFn fn = {.cx = cx, .facts = &cx->program->modules.ptr[0].facts, .module_index = 0, .file = lower_file(cx, 0), .ret = MIR_VOID};
  uint32_t silent = MIR_NONE;
  if (!prepare(&fn, receiver, data_ty, false, &silent)) {
    return MIR_NONE;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "vtable.close.%u", (unsigned)data_ty);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) {
    return found;
  }
  /* The vtable's payload drop of an owned interface value: close the resource the block holds, then free the block. */
  MirBuilder b;
  const MirParam param = {MIR_PTR, (uint8_t)MM_BORROW};
  mir_b_init(&b, cx->module, name, &param, 1, MIR_VOID);
  b.func.linkage = ML_INTERNAL;
  MirValue block = MIR_NONE;
  mir_b_params(&b, &block, 1);
  (void)mir_b_call(&b, silent, &block, 1);
  (void)mir_b_emit(&b, MOP_Free, &block, 1, (MirImm){0}, MIR_NONE);
  mir_b_ret(&b, mir_b_unit(&b));
  uint32_t id = MIR_NONE;
  return mir_b_finish(&b, &id) ? id : MIR_NONE;
}

bool fn_capture_closer(LowerFn *fn, MsTy checked, MirTy ty, uint32_t *silent) {
  const MsTy concrete = ms_ty_subst(&fn->cx->program->types, checked, fn->subst.vars, fn->subst.args, fn->subst.count);
  MsCloser plain;
  if (!ms_own_closer_of(fn->cx->program, concrete, &plain) || (plain.flags & MS_CLOSER_DROP) != 0 ||
      ((plain.flags & MS_CLOSER_PARTS) != 0 && !lower_parts_supported(fn->cx, concrete))) {
    return false;
  }
  return prepare(fn, checked, ty, false, silent);
}

bool fn_own_param(LowerFn *fn, uint32_t index, MsTy checked, MirValue value, MirVar var, bool fields_only) {
  const MirTy ty = mir_b_ty(&fn->b, value);
  uint32_t silent = MIR_NONE;
  if (!prepare(fn, checked, ty, fields_only, &silent)) {
    return false;
  }
  const MirValue slot = own_slot(fn, ty, value, silent);
  const MirValue view = mir_b_emit(&fn->b, MOP_Load, &slot, 1, imm_ty(ty), ty);
  mir_b_def_var(&fn->b, var, view);
  fn->closing[fn->nvars + index] = slot;
  return !fn->failed;
}

void fn_init_closing(LowerFn *fn) {
  const size_t count = (size_t)fn->nvars + LOWER_MAX_CLOSING_PARAMS + 1;
  fn->closing = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, count);
  fn->closing_var = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, bool, count);
  fn->closing_types = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirTy, count);
  for (size_t at = 0; at < count; at++) {
    fn->closing[at] = MIR_NONE;
    fn->closing_var[at] = false;
    fn->closing_types[at] = MIR_VOID;
  }
}

bool fn_close_replaced(LowerFn *fn, MsTy checked, MirValue old) {
  uint32_t silent = MIR_NONE;
  if (!prepare(fn, checked, mir_b_ty(&fn->b, old), false, &silent)) {
    return false;
  }
  (void)own_slot(fn, mir_b_ty(&fn->b, old), old, silent); /* closed where the scope ends */
  return !fn->failed;
}

bool fn_bind_closing(LowerFn *fn, uint32_t local, MsTy checked, MirValue value, bool is_var) {
  return fn_bind_closing_in(fn, fn_scope(fn), local, checked, value, is_var);
}

bool fn_bind_closing_in(LowerFn *fn, uint32_t scope, uint32_t local, MsTy checked, MirValue value, bool is_var) {
  const MirTy ty = mir_b_ty(&fn->b, value);
  MsCloser plain_closer;
  const bool closes = checked != MS_TY_NONE && ms_own_closer_of(fn->cx->program, checked, &plain_closer);
  const bool shared_plain = fn->shared != NULL && local < fn->nvars && fn->shared[local] == LOWER_SHARED && !closes;
  const bool plain_record = is_var && local < fn->nvars && mir_ty_data(fn->cx->module, ty)->kind == MK_TYPE && !closes;
  if ((shared_plain || plain_record) && !mir_needs_drop(fn->cx->module, ty)) {
    /* A variable of plain data that a lambda changes, or a `var` record: a slot nothing closes. */
    if (shared_plain) {
      fn->shared[local] = LOWER_SHARED_PLAIN;
    }
    const MirValue plain = mir_b_emit(&fn->b, MOP_Slot, NULL, 0, imm_ty(ty), MIR_PTR);
    const MirValue stored[2] = {plain, value};
    (void)mir_b_emit(&fn->b, MOP_Store, stored, 2, (MirImm){0}, MIR_NONE);
    fn->closing[local] = plain;
    fn->closing_var[local] = true;
    fn->closing_types[local] = ty;
    return !fn->failed;
  }
  uint32_t silent = MIR_NONE;
  if (!prepare(fn, checked, ty, false, &silent)) {
    return false;
  }
  if (mir_needs_drop(fn->cx->module, ty)) {
    (void)mir_b_emit(&fn->b, MOP_ScopeDisown, &value, 1, (MirImm){0}, MIR_NONE);
  }
  const MirValue slot = own_slot_in(fn, scope, ty, value, silent);
  fn->closing[local] = slot;
  fn->closing_var[local] = is_var;
  fn->closing_types[local] = ty;
  if (!is_var) {
    const MirValue view = mir_b_emit(&fn->b, MOP_Load, &slot, 1, imm_ty(ty), ty);
    mir_b_def_var(&fn->b, fn_local(fn, local, ty), view);
  }
  return !fn->failed;
}

bool fn_temp_closes(LowerFn *fn, MsTy checked) {
  MsCloser closer;
  if (fn->closing == NULL || !ms_own_closer_of(fn->cx->program, checked, &closer)) {
    return false;
  }
  return lowerable(closer.flags, false) && ((closer.flags & MS_CLOSER_PARTS) == 0 || lower_parts_supported(fn->cx, checked));
}

MirValue fn_own_temporary(LowerFn *fn, MsTy checked, MirValue value) {
  return fn_own_temporary_in(fn, fn_scope(fn), checked, value);
}

MirValue fn_own_temporary_in(LowerFn *fn, uint32_t scope, MsTy checked, MirValue value) {
  const MirTy ty = mir_b_ty(&fn->b, value);
  uint32_t silent = MIR_NONE;
  if (!prepare(fn, checked, ty, false, &silent)) {
    return value;
  }
  if (mir_needs_drop(fn->cx->module, ty)) {
    (void)mir_b_emit(&fn->b, MOP_ScopeDisown, &value, 1, (MirImm){0}, MIR_NONE);
  }
  const MirValue slot = own_slot_in(fn, scope, ty, value, silent);
  return mir_b_emit(&fn->b, MOP_Load, &slot, 1, imm_ty(ty), ty);
}

/* A constructor argument built before the arguments after it: a resource waits in a closing slot, so an early exit or a
 * fault in a later argument closes it. `fn_pending_take` gives it up once the value is built. MIR_NONE when `value` is
 * not a fresh owner of a type that closes. */
MirValue fn_pending_own(LowerFn *fn, MsTy checked, MirValue value) {
  const MirTy ty = mir_b_ty(&fn->b, value);
  uint32_t silent = MIR_NONE;
  uint32_t method = MIR_NONE;
  if (!fn_temp_closes(fn, checked) || fn_type(fn, checked) != ty ||
      (mir_needs_drop(fn->cx->module, ty) && !fn_fresh_owner(fn, value)) ||
      !prepare_method(fn, checked, ty, false, &silent, &method)) {
    return MIR_NONE;
  }
  if (fn->cx->module->funcs.ptr[silent].has_slot_result) {
    silent = fault_thunk(fn->cx, method, ty);
    if (silent == MIR_NONE) {
      return MIR_NONE;
    }
  }
  if (mir_needs_drop(fn->cx->module, ty)) {
    (void)mir_b_emit(&fn->b, MOP_ScopeDisown, &value, 1, (MirImm){0}, MIR_NONE);
  }
  return own_slot(fn, ty, value, silent);
}

MirValue fn_pending_take(LowerFn *fn, MirValue slot, MirTy ty) {
  (void)mir_b_emit(&fn->b, MOP_ScopeDisown, &slot, 1, (MirImm){0}, MIR_NONE);
  return fn_emit(fn, mir_needs_drop(fn->cx->module, ty) ? MOP_Take : MOP_Load, &slot, 1, imm_ty(ty), ty);
}

/* The index in `closing` a local reference names, whether or not it has a slot. */
static uint32_t closing_index(const LowerFn *fn, const MsRef *ref, MsName name) {
  if (fn->closing == NULL || ref == NULL) {
    return UINT32_MAX;
  }
  if (ref->kind == MS_REF_PARAM && fn->lambda != NULL) {
    /* A lambda's own parameters share indices with the captured ones: only a captured name is one of these. */
    const MsParams *own = (const MsParams *)&fn->lambda->expr->u.lambda.params;
    if (ref->local < own->len && own->ptr[ref->local]->name == name) {
      return UINT32_MAX;
    }
  }
  uint32_t at = UINT32_MAX;
  if (ref->kind == MS_REF_LOCAL && ref->local < fn->nvars) {
    at = ref->local;
  } else if (ref->kind == MS_REF_PARAM && ref->local < LOWER_MAX_CLOSING_PARAMS) {
    at = fn->nvars + ref->local; /* a `var` parameter a lambda changes stays in the caller's slot */
  }
  return at;
}

uint32_t fn_closing_at(const LowerFn *fn, const MsRef *ref, MsName name) {
  const uint32_t at = closing_index(fn, ref, name);
  return at != UINT32_MAX && fn->closing_var[at] && fn->cell_old_at != at + 1 ? at : UINT32_MAX;
}

bool fn_slot_hands_over(const LowerFn *fn, const MsExpr *name) {
  const uint32_t at = closing_index(fn, ms_facts_ref(fn->facts, name->id), name->u.sym);
  return at != UINT32_MAX && fn->closing[at] != MIR_NONE && fn_leaves_binding(fn, name) &&
         ms_facts_conversion(fn->facts, name->id) == NULL && ms_check_holds_resource(fn->cx->program, ms_facts_type(fn->facts, name->id));
}

bool fn_cell_old_read(const LowerFn *fn, const MsRef *ref, MsName name, MirValue *value) {
  const uint32_t at = fn->cell_old_at == 0 ? UINT32_MAX : closing_index(fn, ref, name);
  *value = fn->cell_old;
  return at != UINT32_MAX && fn->cell_old_at == at + 1;
}

bool fn_cell_gives_up(LowerFn *fn, const MsRef *ref, MsName name, MsTy checked) {
  const uint32_t at = fn_closing_at(fn, ref, name);
  const MirTy ty = at == UINT32_MAX ? MIR_VOID : fn->closing_types[at];
  MsCloser closer;
  const MsTy instance = checked == MS_TY_NONE ? checked : ms_ty_subst(&fn->cx->program->types, checked, fn->subst.vars,
                                                                     fn->subst.args, fn->subst.count);
  if (at == UINT32_MAX || ref->kind != MS_REF_LOCAL || (fn->shared != NULL && fn->shared[ref->local] != 0) ||
      mir_ty_data(fn->cx->module, ty)->kind != MK_TYPE || !mir_needs_drop(fn->cx->module, ty) ||
      (instance != MS_TY_NONE && ms_own_closer_of(fn->cx->program, instance, &closer))) {
    return false;
  }
  /* The record leaves its cell for the statement, as an owned variable's value does: what `x = f(x)` hands on moves,
   * and what it does not is dropped once the new value is known. */
  const MirValue slot = fn->closing[at];
  (void)mir_b_emit(&fn->b, MOP_ScopeDisown, &slot, 1, (MirImm){0}, MIR_NONE);
  fn->cell_old = mir_b_emit(&fn->b, MOP_Take, &slot, 1, imm_ty(ty), ty);
  fn_own(fn, fn_scope(fn), fn->cell_old);
  fn->cell_old_at = at + 1;
  return true;
}

void fn_cell_takes_back(LowerFn *fn, const MsRef *ref, MsName name, MirValue value) {
  const uint32_t at = closing_index(fn, ref, name);
  const MirValue old = fn->cell_old;
  const MirTy ty = mir_b_ty(&fn->b, old);
  fn->cell_old_at = 0;
  fn_disown(fn, old);
  bool handed_on = false; /* `x = f(x)` moved the old value into the new one */
  for (uint32_t index = 0; index < fn->nmoved_names; index++) {
    handed_on |= fn->moved_names[index] == old;
  }
  if (!handed_on) {
    (void)mir_b_emit(&fn->b, MOP_Drop, &old, 1, (MirImm){0}, MIR_NONE);
  }
  const MirValue slot = fn->closing[at];
  const MirImm refill = {.tag = MI_INT, .i = 3}; /* the lent value comes back */
  (void)mir_b_emit(&fn->b, MOP_ScopeMark, &slot, 1, refill, MIR_NONE);
  const MirValue stored[2] = {slot, value};
  (void)mir_b_emit(&fn->b, mir_needs_drop(fn->cx->module, ty) ? MOP_Put : MOP_Store, stored, 2, (MirImm){0}, MIR_NONE);
}

/* The slot of the `var` resource a local reference names, or MIR_NONE. */
static MirValue var_slot_of(const LowerFn *fn, const MsRef *ref, MsName name) {
  const uint32_t at = fn_closing_at(fn, ref, name);
  return at == UINT32_MAX ? MIR_NONE : fn->closing[at];
}

bool fn_closing_read(LowerFn *fn, const MsRef *ref, MsName name, MirValue *view) {
  const MirValue slot = var_slot_of(fn, ref, name);
  if (slot == MIR_NONE) {
    return false;
  }
  const MirTy ty = fn->closing_types[fn_closing_at(fn, ref, name)];
  *view = mir_b_emit(&fn->b, MOP_Load, &slot, 1, imm_ty(ty), ty);
  return true;
}

bool fn_closing_assign(LowerFn *fn, const MsRef *ref, MsName name, MsTy checked, MirValue value, bool *done) {
  const MirValue slot = var_slot_of(fn, ref, name);
  *done = slot != MIR_NONE;
  if (slot == MIR_NONE) {
    return true;
  }
  const MirTy ty = mir_b_ty(&fn->b, value);
  const bool owns = mir_needs_drop(fn->cx->module, ty);
  MsCloser slot_closer;
  /* A plain-data cell nothing closes keeps no scope entry to refill; a resource's slot always has one. */
  const bool scoped = owns || (checked != MS_TY_NONE && ms_own_closer_of(fn->cx->program, ms_ty_subst(&fn->cx->program->types, checked, fn->subst.vars, fn->subst.args, fn->subst.count), &slot_closer));
  if (owns) {
    (void)mir_b_emit(&fn->b, MOP_ScopeDisown, &value, 1, (MirImm){0}, MIR_NONE);
  }
  const uint8_t kind = fn->shared != NULL && ref->kind == MS_REF_LOCAL ? fn->shared[ref->local] : (ref->kind == MS_REF_PARAM ? LOWER_SHARED_BORROWED : 0);
  if (kind == LOWER_SHARED_BORROWED && owns) {
    /* The slot belongs to the function that made the closure: what it holds is dropped here. */
    const MirValue old = mir_b_emit(&fn->b, MOP_Take, &slot, 1, imm_ty(ty), ty);
    MsCloser closer;
    const MsTy instance = checked == MS_TY_NONE ? checked : ms_ty_subst(&fn->cx->program->types, checked, fn->subst.vars,
                                                                       fn->subst.args, fn->subst.count);
    if (instance != MS_TY_NONE && ms_own_closer_of(fn->cx->program, instance, &closer)) {
      if (!fn_close_replaced(fn, checked, old)) { /* a resource the assignment replaces closes, it is not dropped */
        return false;
      }
    } else {
      (void)mir_b_emit(&fn->b, MOP_Drop, &old, 1, (MirImm){0}, MIR_NONE);
    }
  } else if (scoped && kind != LOWER_SHARED_PLAIN && kind != LOWER_SHARED_BORROWED) {
    /* The slot closes what it holds, and holds the new value from here. */
    const MirImm refill = {.tag = MI_INT, .i = 2};
    (void)mir_b_emit(&fn->b, MOP_ScopeMark, &slot, 1, refill, MIR_NONE);
  }
  const MirValue stored[2] = {slot, value};
  (void)mir_b_emit(&fn->b, owns ? MOP_Put : MOP_Store, stored, 2, (MirImm){0}, MIR_NONE);
  return !fn->failed;
}

bool fn_closing_take(LowerFn *fn, const MsRef *ref, MirValue view, MirValue *taken) {
  if (fn->closing == NULL || ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM)) {
    return false;
  }
  const uint32_t at = ref->kind == MS_REF_LOCAL ? ref->local : fn->nvars + ref->local;
  if (at >= fn->nvars + LOWER_MAX_CLOSING_PARAMS || fn->closing[at] == MIR_NONE) {
    return false;
  }
  if (fn->cell_old_at == at + 1) {
    /* `x = f(x)` already took the value out of the cell: the consumer takes that. */
    fn->moved_names = fn_grow(fn, fn->moved_names, &fn->moved_names_cap, fn->nmoved_names, sizeof(MirValue));
    fn->moved_names[fn->nmoved_names++] = fn->cell_old;
    *taken = fn->cell_old;
    return true;
  }
  /* The slot gives its value up: its scope no longer closes it, the consumer owns what is taken. */
  const MirValue slot = fn->closing[at];
  const MirTy ty = mir_b_ty(&fn->b, view);
  (void)mir_b_emit(&fn->b, MOP_ScopeDisown, &slot, 1, (MirImm){0}, MIR_NONE);
  *taken = fn_emit(fn, mir_needs_drop(fn->cx->module, ty) ? MOP_Take : MOP_Load, &slot, 1, imm_ty(ty), ty);
  return true;
}

bool fn_closing_move(LowerFn *fn, const MsExpr *name, MirValue view, MirValue *taken) {
  const MsRef *ref = ms_facts_ref(fn->facts, name->id);
  return ref != NULL && ms_facts_use(fn->facts, name->id) == MS_USE_MOVE && fn_closing_take(fn, ref, view, taken);
}

LowerFnLocals fn_locals_save(const LowerFn *fn) {
  return (LowerFnLocals){fn->vars, fn->local_owns, fn->closing, fn->closing_var, fn->shared, fn->holds_value, fn->closing_types, fn->nvars};
}

void fn_locals_fresh(LowerFn *fn, uint32_t nvars) {
  fn->nvars = nvars;
  fn->vars = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirVar, (size_t)nvars + 1);
  fn->local_owns = NULL;
  fn->shared = NULL;
  fn->holds_value = NULL;
  fn_init_closing(fn);
}

void fn_locals_restore(LowerFn *fn, const LowerFnLocals *saved) {
  fn->vars = saved->vars;
  fn->local_owns = saved->local_owns;
  fn->closing = saved->closing;
  fn->closing_var = saved->closing_var;
  fn->shared = saved->shared;
  fn->holds_value = saved->holds_value;
  fn->closing_types = saved->closing_types;
  fn->nvars = saved->nvars;
}

/* The owned value of `base`, a place a part of it is assigned in: an owning local's value is taken out (stored
 * back by `fn_put_place`), a member or element path's value is copied. */
bool fn_take_place(LowerFn *fn, const MsExpr *base, MirValue *out) {
  uint32_t position;
  if (fn_default_param_place(fn, base, &position)) {
    *out = fn->default_args[position]; /* the value the call passes: the default changes it and `fn_put_place` hands the change back */
    return true;
  }
  MirVar var;
  if (fn_owned_local(fn, base, &var)) {
    *out = mir_b_use_var(&fn->b, var);
    return true;
  }
  MirValue slot;
  MirTy slot_ty;
  if (fn_closing_local(fn, base, &slot, &slot_ty)) {
    if (mir_needs_drop(fn->cx->module, slot_ty)) {
      /* The value is lent out: its owner now is whoever holds it, and the slot closes it again once `fn_put_place`
       * refills it. A cancellation while it is out must not close the bytes the borrower is changing. */
      (void)mir_b_emit(&fn->b, MOP_ScopeDisown, &slot, 1, (MirImm){0}, MIR_NONE);
    }
    *out = mir_b_emit(&fn->b, mir_needs_drop(fn->cx->module, slot_ty) ? MOP_Take : MOP_Load, &slot, 1,
                      (MirImm){.tag = MI_TY, .a = slot_ty}, slot_ty);
    return true;
  }
  if (fn_closing_param(fn, base, &slot, &var)) {
    const MirTy ty = fn->b.vars.ptr[var].ty; /* the declared type: reading the variable would carry it through every loop */
    *out = mir_b_emit(&fn->b, MOP_Take, &slot, 1, (MirImm){.tag = MI_TY, .a = ty}, ty);
    return true;
  }
  MsExpr *index_left = NULL;
  MsExpr *index_key = NULL;
  if (base->kind != MS_E_MEMBER && !ms_expr_index(base, &index_left, &index_key)) {
    return fn_fail(fn, "assignment into this place is not lowered yet (expression kind %d at %u:%u)", (int)base->kind, base->pos.line, base->pos.column);
  }
  MirValue element = MIR_NONE;
  MirTy element_ty = MIR_VOID;
  if (index_left != NULL && fn_place_address(fn, base, &element, &element_ty) && mir_needs_drop(fn->cx->module, element_ty)) {
    /* An element of a place held in place leaves its cell for the change, which owns it; the hole it leaves drops as
     * nothing, and `fn_put_place` fills it again. */
    *out = mir_b_emit(&fn->b, MOP_Take, &element, 1, (MirImm){.tag = MI_TY, .a = element_ty}, element_ty);
    fn_field_hole(fn, element, element_ty);
    return true;
  }
  const MirValue inner = fn_expr(fn, base, LW_BORROW);
  if (inner == MIR_NONE) {
    return false;
  }
  *out = fn_implicit_clone(fn, inner, true);
  if (*out == MIR_NONE) {
    return false; /* the copy was refused and said why: there is no value to change */
  }
  fn_disown(fn, *out);
  return true;
}
