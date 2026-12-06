/* compiler/lower/lower_c.c: the operations of @std/c.ms. A `Ptr[T]` is a C address: each operation is one MIR pointer
 * instruction, and a value read or written through it is a C value of `T`'s own size. */
#include "compiler/lower/lower_fn.h"

/* The size in memory of a value C can hold, or 0 for a type that has no C form. */
uint32_t fn_c_value_size(MirTy ty) {
  switch (ty) {
  case MIR_INT: case MIR_UINT64: case MIR_FLOAT: case MIR_PTR: return 8;
  case MIR_INT32: case MIR_UINT32: case MIR_FLOAT32: return 4;
  case MIR_INT16: case MIR_UINT16: return 2;
  case MIR_INT8: case MIR_UINT8: case MIR_BOOL: return 1;
  default: return 0;
  }
}

/* Whether the bodiless function `id` is one of @std/c.ms. */
bool fn_is_c_function(LowerFn *fn, MsSymbolId id) {
  const MsCheckProgram *program = fn->cx->program;
  const MsSymbol *symbol = &program->symbols.ptr[id];
  return ms_span_is_text(ms_names_span(program->names, program->modules.ptr[symbol->module].id), "@std/c.ms");
}

MirValue fn_c_function(LowerFn *fn, MsSymbolId id, MirTy ret) {
  const MsSpan name = ms_names_span(fn->cx->program->names, fn->cx->program->symbols.ptr[id].name);
  if (ms_span_is_text(name, "null_ptr")) {
    return fn_emit(fn, MOP_PtrNull, NULL, 0, (MirImm){0}, ret);
  }
  (void)fn_fail(fn, "@std/c.ms declares `%.*s`, which has no lowering", (int)name.len, (const char *)name.ptr);
  return MIR_NONE;
}

/* The C value type `ty` that `operation` reads or writes, or a failure naming the operation. */
static bool c_value(LowerFn *fn, MsSpan operation, MirTy ty) {
  if (fn_c_value_size(ty) != 0) {
    return true;
  }
  (void)fn_fail(fn, "Ptr.%.*s needs a C value type", (int)operation.len, (const char *)operation.ptr);
  return false;
}

MirValue fn_ptr_operation(LowerFn *fn, MsTy owner, MsSpan operation, const MirValue *args, uint32_t argc, MirTy ret) {
  if (ms_span_is_text(operation, "is_null") && argc == 1) {
    return fn_emit(fn, MOP_PtrIsNull, args, 1, (MirImm){0}, MIR_BOOL);
  }
  if (ms_span_is_text(operation, "read") && argc == 1) {
    if (!c_value(fn, operation, ret)) {
      return MIR_NONE;
    }
    if (ret != MIR_BOOL) {
      return fn_emit(fn, MOP_Load, args, 1, (MirImm){.tag = MI_TY, .a = ret}, ret);
    }
    /* A C `bool` is a byte, and any byte but 0 is true: the byte is read and compared, so `Bool` stays 0 or 1. */
    const MirValue byte = fn_emit(fn, MOP_Load, args, 1, (MirImm){.tag = MI_TY, .a = MIR_UINT8}, MIR_UINT8);
    const MirValue zero = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = 0}, MIR_UINT8);
    const MirValue compared[2] = {byte, zero};
    return fn_emit(fn, MOP_ICmp, compared, 2, (MirImm){.tag = MI_CC, .a = MCC_NE}, MIR_BOOL);
  }
  if (ms_span_is_text(operation, "write") && argc == 2) {
    if (!c_value(fn, operation, mir_b_ty(&fn->b, args[1]))) {
      return MIR_NONE;
    }
    (void)mir_b_emit(&fn->b, MOP_Store, args, 2, (MirImm){0}, MIR_NONE);
    return fn_emit(fn, MOP_VoidConst, NULL, 0, (MirImm){0}, MIR_VOID);
  }
  if (ms_span_is_text(operation, "at") && argc == 2) {
    const MirTy element = fn_type(fn, ms_ty_args(&fn->cx->program->types, owner)[0]);
    if (!c_value(fn, operation, element)) {
      return MIR_NONE;
    }
    const MirValue size = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = fn_c_value_size(element)}, MIR_INT);
    const MirValue scaled[2] = {args[1], size};
    const MirValue offset = fn_emit(fn, MOP_IMul, scaled, 2, (MirImm){0}, MIR_INT);
    const MirValue moved[2] = {args[0], offset};
    return fn_emit(fn, MOP_PtrAdd, moved, 2, (MirImm){0}, MIR_PTR);
  }
  if (ms_span_is_text(operation, "equals") && argc == 2) {
    return fn_emit(fn, MOP_ICmp, args, 2, (MirImm){.tag = MI_CC, .a = MCC_EQ}, MIR_BOOL);
  }
  if (ms_span_is_text(operation, "address") && argc == 1) {
    return fn_emit(fn, MOP_Conv, args, 1, (MirImm){0}, MIR_UINT64);
  }
  (void)fn_fail(fn, "Ptr.%.*s has no lowering", (int)operation.len, (const char *)operation.ptr);
  return MIR_NONE;
}
