/* Owns closures and indirect calls. A closure object is a header of three words, the clone, drop and code
 * entries, then each capture at its offset (`mir_closure_layout`). Its value is the object's address; the code
 * takes that address as its first leaf, so `call.ind` loads the code word and calls it with the closure first. */
#include "compiler/emit/emit_cx.h"

/* The header word offset of a closure object's code entry. */
enum { CLOSURE_CODE = 16 };

void emit_offset_pointer(EmitCx *cx, const char *base, uint32_t offset, char *out, size_t capacity) {
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out, "  %%q%u = getelementptr i8, ptr %s, i64 %u\n", number, base, offset);
  emit_register_name(out, capacity, "q", number);
}

/* `call.ind`: the code word of the closure in the first operand, called with the closure first. */
static void call_indirect(EmitCx *cx, const MirInst *inst) {
  char env[24];
  char code_at[24];
  char callee[24];
  emit_pointer(cx, inst->args[0], env, sizeof env);
  emit_offset_pointer(cx, env, CLOSURE_CODE, code_at, sizeof code_at);
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out, "  %%k%u = load ptr, ptr %s\n", number, code_at);
  emit_register_name(callee, sizeof callee, "k", number);
  emit_call_to(cx, inst, callee, NULL);
}

/* `closure.cap`, `closure.cap_addr`: capture `i` of the closure being run, by value or by address. */
static bool closure_capture(EmitCx *cx, const MirInst *inst) {
  MirClosureLayout layout = mir_closure_layout(cx->layouts, cx->func);
  uint32_t index = inst->imm.a;
  if (index >= layout.ncaptures) {
    cx->why = "capture out of range";
    return false;
  }
  uint32_t offset = layout.captures[index].offset;
  if (inst->op == MOP_ClosureCapAddr) {
    ms_strbuild_printf(cx->out, "  %%v%u = add i64 %%v%u, %u\n", inst->res, inst->args[0], offset);
    return true;
  }
  if (layout.captures[index].leaves.len == 0) {
    return true;
  }
  char env[24];
  char at[24];
  emit_pointer(cx, inst->args[0], env, sizeof env);
  emit_offset_pointer(cx, env, offset, at, sizeof at);
  emit_load_value(cx, inst->res, at);
  emit_entry_assume(cx, inst->res, cx->func->nparams + index);
  return true;
}

bool emit_closure_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_FuncAddr:
    ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr ", inst->res);
    emit_function_symbol(cx, inst->imm.a);
    ms_strbuild_append_text(cx->out, " to i64\n");
    return true;
  case MOP_ClosureCap:
  case MOP_ClosureCapAddr:
    return closure_capture(cx, inst);
  case MOP_CallInd:
    call_indirect(cx, inst);
    return true;
  default:
    *handled = false;
    return true;
  }
}
