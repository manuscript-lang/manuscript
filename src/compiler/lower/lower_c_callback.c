/* compiler/lower/lower_c_callback.c: `CFn[F]`, a C function pointer.
 *
 * `c_fn(f)` is the address of an entry function made for `f`: it checks that C called it on a thread the runtime owns
 * (`msrt_c_callback_enter`), then calls `f` with the C arguments. A call of a `CFn` is a call of C through the address
 * the pointer holds, in C's convention. */
#include <stdio.h>

#include "compiler/lower/lower_fn.h"
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"

/* The entry of function `callee`, made once: the function id. */
static uint32_t callback_entry(LowerFn *fn, uint32_t callee) {
  MirModule *module = fn->cx->module;
  const MirFunc target = module->funcs.ptr[callee];
  char text[256];
  const MsSpan callee_name = ms_names_span(&module->names, target.name);
  const int length = snprintf(text, sizeof text, "cfn.%.*s", (int)callee_name.len, (const char *)callee_name.ptr);
  if (length < 0 || (size_t)length >= sizeof text) {
    (void)fn_fail(fn, "the name of a function handed to C is too long");
    return MIR_NONE;
  }
  const MsName name = mir_name(module, ms_span_of_text(text));
  for (uint32_t index = 0; index < module->funcs.len; index++) {
    if (module->funcs.ptr[index].name == name) {
      return index;
    }
  }
  MirBuilder b;
  mir_b_init(&b, module, name, target.params, target.nparams, target.ret);
  MirValue *args = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, (size_t)target.nparams + 1);
  mir_b_params(&b, args, target.nparams);
  const MirExtern guard = {.name = mir_name(module, ms_span_of_text("msrt_c_callback_enter")), .ret = MIR_VOID};
  (void)mir_b_call_rt(&b, mir_extern_intern(module, &guard), NULL, 0);
  const MirValue result = mir_b_call(&b, callee, args, target.nparams);
  mir_b_ret(&b, target.ret == MIR_VOID ? MIR_NONE : result);
  uint32_t id = MIR_NONE;
  if (!mir_b_finish(&b, &id)) {
    (void)fn_fail(fn, "a function handed to C could not be built");
    return MIR_NONE;
  }
  module->funcs.ptr[id].linkage = ML_INTERNAL;
  return id;
}

MirValue fn_c_callback_address(LowerFn *fn, const MsExpr *expr) {
  const MsExpr *named = expr->u.call.args.len == 1 ? expr->u.call.args.ptr[0].value : NULL;
  const MsRef *ref = named != NULL && named->kind == MS_E_NAME ? ms_facts_ref(fn->facts, named->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_FUNCTION) {
    (void)fn_fail(fn, "`c_fn` needs the name of a top-level function");
    return MIR_NONE;
  }
  const MsSymbolId id = fn_symbol_at(fn->cx, ref->decl);
  const LowerTarget target = lower_symbol_target(fn->cx, id);
  if (id == 0 || target.nvariables != 0) {
    (void)fn_fail(fn, "`c_fn` needs a function with no type parameters");
    return MIR_NONE;
  }
  const uint32_t callee = lower_instance(fn->cx, &target, NULL, 0, &fn->subst);
  const uint32_t entry = callee == MIR_NONE ? MIR_NONE : callback_entry(fn, callee);
  if (entry == MIR_NONE) {
    return MIR_NONE;
  }
  return fn_emit(fn, MOP_FuncAddr, NULL, 0, (MirImm){.tag = MI_FUNC, .a = entry}, MIR_PTR);
}

bool fn_is_c_function_pointer(LowerFn *fn, const MsExpr *callee) {
  const MsTy checked = ms_ty_subst(&fn->cx->program->types, fn_read_type(fn, callee), fn->subst.vars, fn->subst.args,
                                   fn->subst.count);
  return ms_ty_is(&fn->cx->program->types, checked, MS_BUILTIN_CFn);
}

MirValue fn_call_c_function_pointer(LowerFn *fn, const MsExpr *expr) {
  MsTyTable *types = &fn->cx->program->types;
  const MsExpr *callee = expr->u.call.callee;
  const MsTy checked = ms_ty_subst(types, fn_read_type(fn, callee), fn->subst.vars, fn->subst.args, fn->subst.count);
  const MsTy signature = ms_ty_arg_count(types, checked) == 1 ? ms_ty_args(types, checked)[0] : MS_TY_NONE;
  const uint32_t count = signature == MS_TY_NONE ? 0 : (uint32_t)ms_ty_param_count(types, signature);
  if (signature == MS_TY_NONE || ms_ty_kind(types, signature) != MS_TY_FUNCTION || expr->u.call.args.len != count) {
    (void)fn_fail(fn, "a call through a C function pointer does not match its type");
    return MIR_NONE;
  }
  MirParam *params = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, (size_t)count + 1);
  MirValue *args = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, (size_t)count + 1);
  params[0] = (MirParam){MIR_PTR, MM_BORROW};
  args[0] = fn_expr(fn, callee, LW_BORROW);
  if (args[0] == MIR_NONE) {
    return MIR_NONE;
  }
  for (uint32_t index = 0; index < count; index++) {
    const MsTy param = ms_ty_subst(types, ms_ty_params(types, signature)[index].ty, fn->subst.vars, fn->subst.args,
                                   fn->subst.count);
    params[index + 1] = (MirParam){fn_type(fn, param), MM_BORROW};
    args[index + 1] = fn_expr(fn, expr->u.call.args.ptr[index].value, LW_BORROW);
    if (args[index + 1] == MIR_NONE) {
      return MIR_NONE;
    }
  }
  const MsTy result = ms_ty_subst(types, ms_ty_result(types, signature), fn->subst.vars, fn->subst.args, fn->subst.count);
  const MirTy ret = result == MS_TY_NONE ? MIR_VOID : fn_type(fn, result);
  const MirExtern def = {.name = mir_name(fn->cx->module, ms_span_of_text("cfn.call")),
                         .params = params,
                         .nparams = count + 1,
                         .ret = ret,
                         .c_abi = true,
                         .indirect = true};
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  return mir_b_call_rt(&fn->b, mir_extern_intern(fn->cx->module, &def), args, count + 1);
}
