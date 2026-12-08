#include "compiler/emit_cl/cl_cx.h"

#include "base/alloc.h"
#include "base/fatal.h"
#include "abi/layout.h"

static cl_val clx_load_at(ClCx *cx, MirLeaf leaf, cl_val base, int32_t offset);
static void clx_store_at(ClCx *cx, MirLeaf leaf, cl_val v, cl_val base, int32_t offset);

/* Owns what Cranelift needs to know about leaves: their register types, the value table of the function being
 * lowered, and widening (see cl_cx.h). */

MsSpan clx_leaves(ClCx *cx, MirTy type) {
  return mir_leaves(cx->layouts, type);
}

MirTy clx_value_type(const ClCx *cx, MirValue value) {
  return mir_value_ty(cx->func, value);
}

MsSpan clx_value_leaves(ClCx *cx, MirValue value) {
  return clx_leaves(cx, clx_value_type(cx, value));
}

cl_type clx_reg_type(MirLeaf leaf) {
  switch (leaf) {
  case MIR_LEAF_F64:
  case MIR_LEAF_F32:
    return CL_F64;
  case MIR_LEAF_I8:
    return CL_I8;
  default:
    return CL_I64;
  }
}

cl_type clx_value_reg_type(ClCx *cx, MirValue value) {
  MsSpan leaves = clx_value_leaves(cx, value);
  return leaves.len == 1 ? clx_reg_type(leaves.ptr[0]) : CL_I64;
}

bool clx_is_indirect(ClCx *cx, MirTy type) {
  return mir_type_mem(cx->layouts, type).size > CLX_DIRECT_BYTES;
}

uint32_t clx_slot_bytes(ClCx *cx, MirTy type) {
  uint32_t size = mir_type_mem(cx->layouts, type).size;
  if (size < 8) {
    size = 8;
  }
  return (size + 7U) / 8U * 8U;
}

cl_val clx_get(ClCx *cx, MirValue value, uint32_t leaf) {
  if (cx->cells != NULL && cx->cells[value].wide) {
    const ClCell *cell = &cx->cells[value];
    return clx_load_at(cx, clx_value_leaves(cx, value).ptr[leaf], clx_cell(cx, value), (int32_t)cell->offsets[leaf]);
  }
  return cx->regs[cx->first[value] + leaf];
}

void clx_set(ClCx *cx, MirValue value, uint32_t leaf, cl_val reg) {
  if (cx->cells != NULL && cx->cells[value].wide) {
    const ClCell *cell = &cx->cells[value];
    clx_store_at(cx, clx_value_leaves(cx, value).ptr[leaf], reg, clx_cell(cx, value), (int32_t)cell->offsets[leaf]);
    return;
  }
  cx->regs[cx->first[value] + leaf] = reg;
}

cl_val clx_arg(ClCx *cx, const MirInst *inst, uint32_t arg) {
  return clx_get(cx, inst->args[arg], 0);
}

cl_val clx_const(ClCx *cx, int64_t k) {
  return cl_i64const(cx->fb, k);
}

/* Owns loads, stores and copies of leaves, and the memory operations on them (see cl_cx.h). */


/* Memory the program owns cannot trap, and every access here is a plain one. */
#define CLX_MEM CL_NOTRAP

static cl_val clx_load_at(ClCx *cx, MirLeaf leaf, cl_val base, int32_t offset) {
  cl_fn *f = cx->fb;
  switch (leaf) {
  case MIR_LEAF_I64:
    return cl_load(f, CL_I64, CLX_MEM, base, offset);
  case MIR_LEAF_F64:
    return cl_load(f, CL_F64, CLX_MEM, base, offset);
  case MIR_LEAF_I8:
    return cl_load(f, CL_I8, CLX_MEM, base, offset);
  case MIR_LEAF_N8:
    return cl_load_ext(f, 8, 1, CL_I64, CLX_MEM, base, offset);
  case MIR_LEAF_N16:
    return cl_load_ext(f, 16, 1, CL_I64, CLX_MEM, base, offset);
  case MIR_LEAF_N32:
    return cl_load_ext(f, 32, 1, CL_I64, CLX_MEM, base, offset);
  case MIR_LEAF_U8:
    return cl_load_ext(f, 8, 0, CL_I64, CLX_MEM, base, offset);
  case MIR_LEAF_U16:
    return cl_load_ext(f, 16, 0, CL_I64, CLX_MEM, base, offset);
  case MIR_LEAF_U32:
    return cl_load_ext(f, 32, 0, CL_I64, CLX_MEM, base, offset);
  default: /* MIR_LEAF_F32 */
    return cl_cast(f, CL_FPROMOTE, CL_F64, cl_load(f, CL_F32, CLX_MEM, base, offset));
  }
}

static void clx_store_at(ClCx *cx, MirLeaf leaf, cl_val v, cl_val base, int32_t offset) {
  cl_fn *f = cx->fb;
  switch (leaf) {
  case MIR_LEAF_I64:
  case MIR_LEAF_F64:
  case MIR_LEAF_I8:
    cl_store(f, CLX_MEM, v, base, offset);
    return;
  case MIR_LEAF_N8:
  case MIR_LEAF_U8:
    cl_store_trunc(f, 8, CLX_MEM, v, base, offset);
    return;
  case MIR_LEAF_N16:
  case MIR_LEAF_U16:
    cl_store_trunc(f, 16, CLX_MEM, v, base, offset);
    return;
  case MIR_LEAF_N32:
  case MIR_LEAF_U32:
    cl_store_trunc(f, 32, CLX_MEM, v, base, offset);
    return;
  default: /* MIR_LEAF_F32 */
    cl_store(f, CLX_MEM, cl_cast(f, CL_FDEMOTE, CL_F32, v), base, offset);
    return;
  }
}

void clx_load_leaf(ClCx *cx, MirLeaf leaf, MirValue dst, uint32_t index, cl_val base, int32_t offset) {
  clx_set(cx, dst, index, clx_load_at(cx, leaf, base, offset));
}

void clx_store_leaf(ClCx *cx, MirLeaf leaf, MirValue src, uint32_t index, cl_val base, int32_t offset) {
  clx_store_at(cx, leaf, clx_get(cx, src, index), base, offset);
}

void clx_leaves_at(ClCx *cx, MirValue value, cl_val base, bool load) {
  MsSpan leaves = clx_value_leaves(cx, value);
  if (clx_is_wide(cx, value)) {
    clx_copy_cell_bytes(cx, value, base, load);
    return;
  }
  size_t bytes = 0;
  if (!ms_size_mul(leaves.len + 1, sizeof(uint32_t), &bytes)) {
    ms_fatal(MS_FATAL_OVERFLOW, "leaf count");
  }
  uint32_t *offsets = ms_alloc_zeroed(bytes);
  (void)mir_mem_layout(leaves, offsets);
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
    if (load) {
      clx_load_leaf(cx, leaves.ptr[leaf], value, leaf, base, (int32_t)offsets[leaf]);
    } else {
      clx_store_leaf(cx, leaves.ptr[leaf], value, leaf, base, (int32_t)offsets[leaf]);
    }
  }
  ms_free(offsets);
}

/* A zeroed slot: padding bytes compare equal when a descriptor compares a slot as bytes. */
static cl_val clx_slot(ClCx *cx, uint32_t bytes) {
  cl_val address = cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, bytes, 3), 0);
  cl_fill(cx->fb, address, 0, bytes);
  return address;
}

void clx_zero_leaf(ClCx *cx, MirValue dst, uint32_t index, MirLeaf leaf) {
  cl_fn *f = cx->fb;
  switch (clx_reg_type(leaf)) {
  case CL_F64:
    clx_set(cx, dst, index, cl_f64const(f, 0.0));
    return;
  case CL_I8:
    clx_set(cx, dst, index, cl_iconst(f, CL_I8, 0));
    return;
  default:
    clx_set(cx, dst, index, cl_i64const(f, 0));
    return;
  }
}

/* A slot an alternative's cases share has the widest leaf type: a narrower payload is read out of it by converting. */
void clx_copy_leaf(ClCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from) {
  cl_fn *f = cx->fb;
  const cl_type want = clx_reg_type(clx_value_leaves(cx, dst).ptr[to]);
  const cl_type have = clx_reg_type(clx_value_leaves(cx, src).ptr[from]);
  cl_val v = clx_get(cx, src, from);
  if (want != have) {
    if (want == CL_I8) {
      v = cl_icmp(f, CL_NE, v, cl_i64const(f, 0));
    } else if (have == CL_I8) {
      v = cl_cast(f, CL_UEXTEND, CL_I64, v);
    } else {
      v = cl_cast(f, CL_BITCAST, want, v);
    }
  }
  clx_set(cx, dst, to, v);
}

/* `load`, `take`: the result's leaves from the pointer in the first operand. */
static void lower_load(ClCx *cx, const MirInst *inst) {
  clx_leaves_at(cx, inst->res, clx_arg(cx, inst, 0), true);
}

/* `store`, `put`: the second operand's leaves to the pointer in the first. */
static void lower_store(ClCx *cx, const MirInst *inst) {
  clx_leaves_at(cx, inst->args[1], clx_arg(cx, inst, 0), false);
}

/* `ptr.field`: the address of a field of the inline record the operand points to. */
static bool lower_ptr_field(ClCx *cx, const MirInst *inst) {
  if (cx->module->type_defs.ptr[inst->imm.a].indirect) {
    cx->why = "record behind a pointer";
    return false;
  }
  const uint32_t offset = inst->imm.c == 0 ? mir_field_offset(cx->layouts, inst->imm.a, inst->imm.b)
                                           : mir_nested_field_offset(cx->layouts, inst->imm.a, inst->imm.b, inst->imm.c - 1);
  clx_set(cx, inst->res, 0, cl_iadd(cx->fb, clx_arg(cx, inst, 0), clx_const(cx, offset)));
  return true;
}

bool clx_memory_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_Slot:
    if (inst->imm.tag == MI_INT) {
      clx_set(cx, inst->res, 0, cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, (uint32_t)inst->imm.i, 4), 0));
      return true;
    }
    clx_set(cx, inst->res, 0, clx_slot(cx, clx_slot_bytes(cx, inst->imm.a)));
    return true;
  case MOP_Load:
  case MOP_Take:
    lower_load(cx, inst);
    return true;
  case MOP_Store:
  case MOP_Put:
    lower_store(cx, inst);
    return true;
  case MOP_PtrField:
    return lower_ptr_field(cx, inst);
  default:
    *handled = false;
    return true;
  }
}

/* Owns the unchecked list operations: the index is in range or the length is known; the layout is the one the
 * runtime uses. A list is three leaves: the address of its elements, its length and its capacity. */


static MirTy list_elem(const ClCx *cx, MirTy list_type) {
  const MirTyData *data = mir_ty_data(cx->module, list_type);
  return data->kind == MK_BYTES ? MIR_UINT8 : data->elem;
}

/* The address of element `index` of a list at `list`, `size` bytes apart. */
static cl_val element_base(ClCx *cx, MirValue list, cl_val index, uint32_t size) {
  return cl_iadd(cx->fb, clx_get(cx, list, 0), cl_imul(cx->fb, index, clx_const(cx, size)));
}

/* The result takes the address and capacity of `from`; the caller writes the length. */
static void copy_list(ClCx *cx, const MirInst *inst, MirValue from) {
  clx_copy_leaf(cx, inst->res, 0, from, 0);
  clx_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, from, MIR_LIST_CAP_LEAF);
}

/* `list.new`: a block of `capacity` elements, none for capacity 0 (the null pointer owns nothing). */
static void list_new(ClCx *cx, const MirInst *inst, uint32_t size) {
  cl_fn *f = cx->fb;
  const cl_val capacity = clx_arg(cx, inst, 0);
  const ClIf branch = clx_if_begin(cx, cl_icmp(f, CL_NE, capacity, clx_const(cx, 0)), 1);
  const cl_func alloc = clx_runtime_func(cx->mod, "msrt_alloc", 1, true);
  cl_val block = cl_call1(f, alloc, (cl_val[]){cl_imul(f, capacity, clx_const(cx, size > 0 ? size : 1))}, 1);
  cl_val joined[CLX_IF_WORDS];
  clx_if_end(cx, &branch, &block, joined);
  clx_set(cx, inst->res, 0, joined[0]);
  clx_set(cx, inst->res, MIR_LIST_LEN_LEAF, clx_const(cx, 0));
  clx_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, inst->args[0], 0);
}

/* `list.lit`: a block holding the operands, or the empty list for none. */
static void list_lit(ClCx *cx, const MirInst *inst, uint32_t size) {
  if (inst->nargs == 0) {
    for (uint32_t leaf = 0; leaf < 3; leaf++) {
      clx_set(cx, inst->res, leaf, clx_const(cx, 0));
    }
    return;
  }
  const cl_val block = clx_alloc(cx, inst->nargs * (size > 0 ? size : 1));
  clx_set(cx, inst->res, 0, block);
  for (uint32_t arg = 0; arg < inst->nargs; arg++) {
    clx_leaves_at(cx, inst->args[arg], cl_iadd(cx->fb, block, clx_const(cx, arg * size)), false);
  }
  clx_set(cx, inst->res, MIR_LIST_LEN_LEAF, clx_const(cx, inst->nargs));
  clx_set(cx, inst->res, MIR_LIST_CAP_LEAF, clx_const(cx, inst->nargs));
}

/* `list.grow`: a block of capacity 0 is a view or empty; it is never resized, a fresh block is made. */
static void list_grow(ClCx *cx, const MirInst *inst, uint32_t size) {
  cl_fn *f = cx->fb;
  const cl_val view = cl_icmp(f, CL_EQ, clx_get(cx, inst->args[0], MIR_LIST_CAP_LEAF), clx_const(cx, 0));
  const cl_val old = cl_select(f, view, clx_const(cx, 0), clx_get(cx, inst->args[0], 0));
  const cl_val bytes = cl_imul(f, clx_arg(cx, inst, 1), clx_const(cx, size > 0 ? size : 1));
  const cl_func grow = clx_runtime_func(cx->mod, "msrt_realloc", 2, true);
  clx_set(cx, inst->res, 0, cl_call1(f, grow, (cl_val[]){old, bytes}, 2));
  clx_copy_leaf(cx, inst->res, MIR_LIST_LEN_LEAF, inst->args[0], MIR_LIST_LEN_LEAF);
  clx_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, inst->args[1], 0);
}

static void list_write(ClCx *cx, const MirInst *inst, uint32_t size) {
  cl_fn *f = cx->fb;
  switch ((MirOp)inst->op) {
  case MOP_ListSetU:
    copy_list(cx, inst, inst->args[0]);
    clx_copy_leaf(cx, inst->res, MIR_LIST_LEN_LEAF, inst->args[0], MIR_LIST_LEN_LEAF);
    clx_leaves_at(cx, inst->args[2], element_base(cx, inst->args[0], clx_get(cx, inst->args[1], 0), size), false);
    return;
  case MOP_ListPushU:
    copy_list(cx, inst, inst->args[0]);
    clx_set(cx, inst->res, MIR_LIST_LEN_LEAF, cl_iadd(f, clx_get(cx, inst->args[0], MIR_LIST_LEN_LEAF), clx_const(cx, 1)));
    clx_leaves_at(cx, inst->args[1], element_base(cx, inst->args[0], clx_get(cx, inst->args[0], MIR_LIST_LEN_LEAF), size),
                 false);
    return;
  case MOP_ListDropLast:
    copy_list(cx, inst, inst->args[0]);
    clx_set(cx, inst->res, MIR_LIST_LEN_LEAF, cl_isub(f, clx_get(cx, inst->args[0], MIR_LIST_LEN_LEAF), clx_const(cx, 1)));
    return;
  default:
    list_grow(cx, inst, size);
  }
}

static void list_read(ClCx *cx, const MirInst *inst) {
  const MirTy elem = list_elem(cx, clx_value_type(cx, inst->args[0]));
  const cl_val at = element_base(cx, inst->args[0], clx_get(cx, inst->args[1], 0), mir_type_mem(cx->layouts, elem).size);
  if (inst->op == MOP_ListAddrU) {
    clx_set(cx, inst->res, 0, at);
    return;
  }
  clx_leaves_at(cx, inst->res, at, true);
}

bool clx_list_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_ListNew:
    list_new(cx, inst, mir_list_elem_size(cx->layouts, clx_value_type(cx, inst->res)));
    return true;
  case MOP_ListLit:
    list_lit(cx, inst, mir_list_elem_size(cx->layouts, clx_value_type(cx, inst->res)));
    return true;
  case MOP_ListSetU:
  case MOP_ListPushU:
  case MOP_ListDropLast:
  case MOP_ListGrow:
    list_write(cx, inst, mir_list_elem_size(cx->layouts, clx_value_type(cx, inst->args[0])));
    return true;
  case MOP_ListGetU:
  case MOP_ListTake:
  case MOP_ListAddrU:
    list_read(cx, inst);
    return true;
  case MOP_ListLen:
    clx_copy_leaf(cx, inst->res, 0, inst->args[0], MIR_LIST_LEN_LEAF);
    return true;
  case MOP_ListCap:
    clx_copy_leaf(cx, inst->res, 0, inst->args[0], MIR_LIST_CAP_LEAF);
    return true;
  default:
    *handled = false;
    return true;
  }
}

/* Owns the string byte operations and constant byte and list data. A string is two words: the address (or, inline,
 * its first eight bytes) and the tagged word: bit 63 static, bit 62 inline, bit 61 ASCII, an inline length in bits 56
 * to 59, a long string's byte length in the low 31 bits. */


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
