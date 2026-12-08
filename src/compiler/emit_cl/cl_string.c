/* Owns the string byte operations and constant byte and list data. A string is two words: the address (or, inline,
 * its first eight bytes) and the tagged word: bit 63 static, bit 62 inline, bit 61 ASCII, an inline length in bits 56
 * to 59, a long string's byte length in the low 31 bits. */
#include "compiler/emit_cl/cl_cx.h"

#include "abi/layout.h"

static cl_val kind_is_inline(ClCx *cx, MirValue text) {
  cl_fn *f = cx->fb;
  return cl_icmp(f, CL_EQ, cl_ushr(f, clx_get(cx, text, 1), clx_const(cx, MS_STRING_TAG_SHIFT)),
                    clx_const(cx, MS_STRING_TAG_INLINE));
}

static cl_val inline_length(ClCx *cx, MirValue text) {
  cl_fn *f = cx->fb;
  return cl_band(f, cl_ushr(f, clx_get(cx, text, 1), clx_const(cx, MS_STRING_INLINE_SHIFT)),
                    clx_const(cx, MS_STRING_INLINE_MAX));
}

static cl_val long_length(ClCx *cx, MirValue text) {
  return cl_band(cx->fb, clx_get(cx, text, 1), clx_const(cx, (int64_t)MS_STRING_LENGTH_MASK));
}

/* `str.bytes`: the byte length, from the inline length bits or the long length bits. */
static void string_bytes(ClCx *cx, const MirInst *inst) {
  const MirValue text = inst->args[0];
  clx_set(cx, inst->res, 0, cl_select(cx->fb, kind_is_inline(cx, text), inline_length(cx, text), long_length(cx, text)));
}

/* The address of the bytes of `text`: an inline string's bytes are its two words, written to the 16 bytes at `cell`
 * first; any other string is read at its address. */
static cl_val text_address(ClCx *cx, MirValue text, cl_val cell) {
  cl_fn *f = cx->fb;
  cl_store(f, CL_NOTRAP, clx_get(cx, text, 0), cell, 0);
  cl_store(f, CL_NOTRAP, clx_get(cx, text, 1), cell, 8);
  return cl_select(f, kind_is_inline(cx, text), cell, clx_get(cx, text, 0));
}

static cl_val text_cell(ClCx *cx) {
  return cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, 16, 3), 0);
}

/* `str.data`: the address of the bytes, in a cell of the frame of its own: the address may be kept. */
static void string_data(ClCx *cx, const MirInst *inst) {
  clx_set(cx, inst->res, 0, text_address(cx, inst->args[0], text_cell(cx)));
}

/* `bytes`, `list.const.view`: constant data, borrowed (capacity 0, nothing frees it). */
static bool const_data(ClCx *cx, const MirInst *inst) {
  const uint32_t id = (uint32_t)inst->imm.i;
  const bool is_bytes = inst->op == MOP_BytesLit;
  const uint32_t count = is_bytes ? (uint32_t)cx->module->blobs.ptr[id].len : cx->module->list_consts.ptr[id].count;
  if (count == 0) {
    for (uint32_t leaf = 0; leaf < 3; leaf++) {
      clx_set(cx, inst->res, leaf, clx_const(cx, 0));
    }
    return true;
  }
  const uint32_t symbol = is_bytes ? cx->mod->data->blobs.ptr[id] : cx->mod->data->list_consts.ptr[id];
  if (symbol == MIR_NONE) {
    cx->why = "constant data without a symbol";
    return false;
  }
  const cl_val source = cl_data_addr(cx->fb, cx->mod->syms[symbol]);
  clx_set(cx, inst->res, 0, source);
  clx_set(cx, inst->res, 2, clx_const(cx, 0));
  clx_set(cx, inst->res, 1, clx_const(cx, count));
  return true;
}

bool clx_string_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_StrBytes:
    string_bytes(cx, inst);
    return true;
  case MOP_StrData:
    string_data(cx, inst);
    return true;
  case MOP_MemCopy:
    cl_copy_dyn(cx->fb, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1), clx_arg(cx, inst, 2));
    return true;
  case MOP_BytesLit:
  case MOP_ListConstView:
    return const_data(cx, inst);
  default:
    *handled = false;
    return true;
  }
}
