/* compiler/lower/lower_c_callback.c: `CFn[F]`, a C function pointer.
 *
 * `c_fn(f)` is the address of an entry function made for `f`: it checks that C called it on a thread the runtime owns
 * (`msrt_c_callback_enter`), then calls `f` with the C arguments. A call of a `CFn` is a call of C through the address
 * the pointer holds, in C's convention. */
#include <string.h>

#include "compiler/lower/lower_fn.h"
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"

/* The type C's register holds for a value of `ty`: a number narrower than 64 bits or a Bool travels as a word. */
static MirTy c_entry_word(MirTy ty) {
  switch (ty) {
  case MIR_BOOL: case MIR_INT8: case MIR_INT16: case MIR_INT32: case MIR_UINT8: case MIR_UINT16: case MIR_UINT32:
    return MIR_INT;
  case MIR_FLOAT32: /* C's `float` fills the low half of a vector register: the entry reads the whole register and
                     * takes the bits it needs, as it does for an integer */
    return MIR_FLOAT;
  default:
    return ty;
  }
}

/* The low `bits` of `word`, extended by the sign when `is_signed`. */
static MirValue c_entry_low_bits(MirBuilder *b, MirValue word, uint32_t bits, bool is_signed) {
  if (!is_signed) {
    return mir_b_binop(b, MOP_And, word, mir_b_iconst(b, (int64_t)((UINT64_C(1) << bits) - 1)));
  }
  const MirValue shift = mir_b_iconst(b, (int64_t)(64 - bits));
  return mir_b_binop(b, MOP_Sshr, mir_b_binop(b, MOP_Shl, word, shift), shift);
}

static MirValue c_entry_rebuild(MirBuilder *b, MirValue word, MirTy ty) {
  switch (ty) {
  case MIR_FLOAT32: {
    const MirValue bits = mir_b_emit(b, MOP_FBits, &word, 1, (MirImm){.tag = MI_INT, .i = 64}, MIR_INT);
    return mir_b_emit(b, MOP_BitsF, &bits, 1, (MirImm){.tag = MI_INT, .i = 32}, MIR_FLOAT32);
  }
  case MIR_BOOL: {
    const MirValue pair[2] = {c_entry_low_bits(b, word, 8, false), mir_b_iconst(b, 0)};
    return mir_b_emit(b, MOP_ICmp, pair, 2, (MirImm){.tag = MI_CC, .a = MCC_NE}, MIR_BOOL);
  }
  case MIR_INT8: case MIR_INT16: case MIR_INT32: {
    const uint32_t bits = ty == MIR_INT8 ? 8 : ty == MIR_INT16 ? 16 : 32;
    const MirValue value = c_entry_low_bits(b, word, bits, true);
    return mir_b_emit(b, MOP_Conv, &value, 1, (MirImm){0}, ty);
  }
  case MIR_UINT8: case MIR_UINT16: case MIR_UINT32: {
    const uint32_t bits = ty == MIR_UINT8 ? 8 : ty == MIR_UINT16 ? 16 : 32;
    const MirValue value = c_entry_low_bits(b, word, bits, false);
    return mir_b_emit(b, MOP_Conv, &value, 1, (MirImm){0}, ty);
  }
  default:
    return word;
  }
}

static MirValue c_entry_result(MirBuilder *b, MirValue value, MirTy ty) {
  if (ty == MIR_BOOL) {
    return mir_b_emit(b, MOP_B2I, &value, 1, (MirImm){0}, MIR_INT);
  }
  if (ty == MIR_FLOAT32) { /* the float's bits in the low half of the register C reads */
    const MirValue bits = mir_b_emit(b, MOP_FBits, &value, 1, (MirImm){.tag = MI_INT, .i = 32}, MIR_INT);
    return mir_b_emit(b, MOP_BitsF, &bits, 1, (MirImm){.tag = MI_INT, .i = 64}, MIR_FLOAT);
  }
  return c_entry_word(ty) == ty ? value : mir_b_emit(b, MOP_Conv, &value, 1, (MirImm){0}, MIR_INT);
}

/* The entry of function `callee`, made once: the function id. */
static uint32_t callback_entry(LowerFn *fn, uint32_t callee) {
  MirModule *module = fn->cx->module;
  const MirFunc target = module->funcs.ptr[callee];
  const MsSpan callee_name = ms_names_span(&module->names, target.name);
  char *text = MS_ARENA_NEW_ARRAY(&module->arena, char, callee_name.len + sizeof "cfn.");
  memcpy(text, "cfn.", 4);
  memcpy(text + 4, callee_name.ptr, callee_name.len);
  text[4 + callee_name.len] = '\0';
  const MsName name = mir_name(module, ms_span_of_text(text));
  for (uint32_t index = 0; index < module->funcs.len; index++) {
    if (module->funcs.ptr[index].name == name) {
      return index;
    }
  }
  /* C passes a number narrower than a word in the low bits of a register and leaves the rest undefined, and a Bool as
   * a byte. The entry takes each of them as a whole word and rebuilds the Manuscript value from the bits C defines. */
  MirParam *wide = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, (size_t)target.nparams + 1);
  for (uint32_t i = 0; i < target.nparams; i++) {
    wide[i] = target.params[i];
    wide[i].ty = c_entry_word(target.params[i].ty);
  }
  MirBuilder b;
  mir_b_init(&b, module, name, wide, target.nparams, c_entry_word(target.ret));
  MirValue *args = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, (size_t)target.nparams + 1);
  mir_b_params(&b, args, target.nparams);
  for (uint32_t i = 0; i < target.nparams; i++) {
    args[i] = c_entry_rebuild(&b, args[i], target.params[i].ty);
  }
  const MirExtern guard = {.name = mir_name(module, ms_span_of_text("msrt_c_callback_enter")), .ret = MIR_VOID};
  (void)mir_b_call_rt(&b, mir_extern_intern(module, &guard), NULL, 0);
  const MirValue result = mir_b_call(&b, callee, args, target.nparams);
  mir_b_ret(&b, target.ret == MIR_VOID ? MIR_NONE : c_entry_result(&b, result, target.ret));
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
  const uint32_t cwb_mark = fn->nc_writebacks; /* what C writes through a `pointer_to` argument goes back after the call */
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
      fn->nc_writebacks = cwb_mark;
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
  const MirValue answer = mir_b_call_rt(&fn->b, mir_extern_intern(fn->cx->module, &def), args, count + 1);
  return fn_c_writebacks_finish(fn, cwb_mark) ? answer : MIR_NONE;
}
