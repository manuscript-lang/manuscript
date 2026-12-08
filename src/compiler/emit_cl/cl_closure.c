/* Owns closures. A closure object is a header of three words, the clone, drop and code entries, then each capture at its
 * offset (`mir_closure_layout`). Its value is the object's address; the code takes that address as its first leaf, so
 * `call.ind` (cl_call.c) loads the code word and calls it with the closure first. */
#include "compiler/emit_cl/cl_cx.h"

/* `closure.cap`, `closure.cap_addr`: capture `i` of the closure being run, by value or by address. */
static bool closure_capture(ClCx *cx, const MirInst *inst) {
  const MirClosureLayout layout = mir_closure_layout(cx->layouts, cx->func);
  const uint32_t index = inst->imm.a;
  if (index >= layout.ncaptures) {
    cx->why = "capture out of range";
    return false;
  }
  const cl_val at = cl_iadd(cx->fb, clx_arg(cx, inst, 0), clx_const(cx, layout.captures[index].offset));
  if (inst->op == MOP_ClosureCapAddr) {
    clx_set(cx, inst->res, 0, at);
  } else if (layout.captures[index].leaves.len != 0) {
    clx_leaves_at(cx, inst->res, at, true);
  }
  return true;
}

bool clx_closure_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_ClosureCap:
  case MOP_ClosureCapAddr:
    return closure_capture(cx, inst);
  default:
    *handled = false;
    return true;
  }
}
