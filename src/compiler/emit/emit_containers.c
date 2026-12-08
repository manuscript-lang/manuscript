#include "compiler/emit/emit_cx.h"

#include "abi/layout.h"

/* Owns closures and indirect calls. A closure object is a header of three words, the clone, drop and code
 * entries, then each capture at its offset (`mir_closure_layout`). Its value is the object's address; the code
 * takes that address as its first leaf, so `call.ind` loads the code word and calls it with the closure first. */

/* The header word offset of a closure object's code entry. */
enum { CLOSURE_CODE = 16 };

static void emit_offset_pointer(EmitCx *cx, const char *base, uint32_t offset, char *out, size_t capacity) {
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

/* Owns interfaces. A value is two words: the data address and the address of its vtable with a tag in the low two
 * bits (owned, boxed, view). Slot 0 of a vtable is the payload drop, slot 1 + k the code of method k. */

enum { TAG_OWNED = 0, TAG_BOX = 1, TAG_VIEW = 2, TAG_MASK = 3 };

/* Writes `%t<n> = and i64 <word>, -4` (the vtable address) and names it in `out`. */
static void untag(EmitCx *cx, MirValue iface, char *out, size_t capacity) {
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out, "  %%t%u = and i64 %%v%u.1, %d\n", number, iface, -(TAG_MASK + 1));
  emit_register_name(out, capacity, "t", number);
}

/* Writes `%t<n> = ptrtoint ptr @vtable to i64` and names it in `out`. */
static bool vtable_word(EmitCx *cx, uint32_t vtable, char *out, size_t capacity) {
  if (cx->data == NULL || vtable >= cx->module->vtables.len) {
    cx->why = "vtable without static data";
    return false;
  }
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out, "  %%t%u = ptrtoint ptr ", number);
  emit_symbol(cx->out, cx->data->syms.ptr[cx->data->vtables.ptr[vtable]].name);
  ms_strbuild_append_text(cx->out, " to i64\n");
  emit_register_name(out, capacity, "t", number);
  return true;
}

/* `iface.new` boxes the operand on the heap (owned); `iface.borrow` keeps it in the frame when nothing outlives
 * it (view) and on the heap otherwise (boxed, freed with the value). */
static bool iface_new(EmitCx *cx, const MirInst *inst) {
  MirTy type = emit_value_type(cx, inst->args[0]);
  bool framed = inst->op == MOP_IfaceBorrow && cx->borrowed != NULL && cx->borrowed[inst->res];
  uint32_t tag = TAG_OWNED;
  char table[24];
  char object[24];
  if (!vtable_word(cx, inst->imm.a, table, sizeof table)) {
    return false;
  }
  if (framed) {
    tag = TAG_VIEW;
    emit_text_name(object, sizeof object, "i", cx->cur_block, "_", cx->cur_index);
    ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr %s to i64\n", inst->res, object);
  } else {
    tag = inst->op == MOP_IfaceNew ? TAG_OWNED : TAG_BOX;
    uint32_t size = mir_type_mem(cx->layouts, type).size;
    ms_strbuild_printf(cx->out, "  %%v%u = call i64 @msrt_alloc(i64 %u)\n", inst->res, size > 0 ? size : 1);
    emit_pointer(cx, inst->res, object, sizeof object);
  }
  if (emit_leaves(cx, type).len > 0) {
    emit_store_value(cx, inst->args[0], object);
  }
  ms_strbuild_printf(cx->out, "  %%v%u.1 = add i64 %s, %u\n", inst->res, table, tag);
  return true;
}

/* `iface.own`: a box of its own holding a bitwise copy of the payload `iface` points at (the payload's size is the
 * word after the clone in its vtable), tagged box-only, so dropping the copy frees the box and leaves the payload to the
 * value it was borrowed from. */
static void iface_own(EmitCx *cx, const MirInst *inst) {
  const MirTyData *data = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]));
  char table[24];
  untag(cx, inst->args[0], table, sizeof table);
  const uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%t%ua = add i64 %s, %u\n", n, table, 8 * (2 + cx->module->ifaces.ptr[data->id].nmethods));
  ms_strbuild_printf(cx->out, "  %%p%u = inttoptr i64 %%t%ua to ptr\n  %%k%u = load i64, ptr %%p%u\n", n, n, n, n);
  ms_strbuild_printf(cx->out, "  %%z%u = icmp eq i64 %%k%u, 0\n  %%m%u = select i1 %%z%u, i64 1, i64 %%k%u\n", n, n, n, n, n);
  ms_strbuild_printf(cx->out, "  %%v%u = call i64 @msrt_alloc(i64 %%m%u)\n", inst->res, n);
  /* `%s<value>` names a slot's alloca, so the source pointer takes another prefix: the counter and the value numbers overlap. */
  ms_strbuild_printf(cx->out, "  %%d%u = inttoptr i64 %%v%u to ptr\n  %%from%u = inttoptr i64 %%v%u to ptr\n", n, inst->res, n,
                     inst->args[0]);
  ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %%d%u, ptr %%from%u, i64 %%k%u, i1 false)\n", n, n, n);
  ms_strbuild_printf(cx->out, "  %%v%u.1 = add i64 %s, %u\n", inst->res, table, TAG_BOX);
}

/* `call.method`: the code word of the method's slot, called with the data address first. */
static void call_method(EmitCx *cx, const MirInst *inst) {
  char table[24];
  char slot[24];
  char lead[24];
  char callee[24];
  untag(cx, inst->args[0], table, sizeof table);
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out, "  %%p%u = inttoptr i64 %s to ptr\n", number, table);
  emit_register_name(table, sizeof table, "p", number);
  emit_offset_pointer(cx, table, 8 * (1 + inst->imm.b), slot, sizeof slot);
  uint32_t code = cx->next++;
  ms_strbuild_printf(cx->out, "  %%k%u = load ptr, ptr %s\n", code, slot);
  emit_register_name(callee, sizeof callee, "k", code);
  lead[0] = 'i';
  lead[1] = '6';
  lead[2] = '4';
  lead[3] = ' ';
  emit_register_name(lead + 4, sizeof lead - 4, "v", inst->args[0]);
  emit_call_to(cx, inst, callee, lead);
}

/* `iface.destroy`: calls the payload drop in slot 0 with the data address. */
static void iface_destroy(EmitCx *cx, const MirInst *inst) {
  char table[24];
  untag(cx, inst->args[0], table, sizeof table);
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out, "  %%p%u = inttoptr i64 %s to ptr\n  %%k%u = load ptr, ptr %%p%u\n", number, table, number,
                     number);
  ms_strbuild_printf(cx->out, "  call void %%k%u(i64 %%v%u)\n", number, inst->args[0]);
}

/* `clone` of an interface value: the payload copier sits in the vtable after the methods. The copy owns its
 * payload whatever the source did, so the tag bits come off. */
static bool iface_clone(EmitCx *cx, const MirInst *inst) {
  const MirTyData *data = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]));
  if (data->kind != MK_IFACE) {
    return false;
  }
  char table[24];
  untag(cx, inst->args[0], table, sizeof table);
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out,
                     "  %%t%ua = add i64 %s, %u\n  %%p%u = inttoptr i64 %%t%ua to ptr\n"
                     "  %%k%u = load ptr, ptr %%p%u\n",
                     number, table, 8 * (1 + cx->module->ifaces.ptr[data->id].nmethods), number, number, number,
                     number);
  ms_strbuild_printf(cx->out, "  %%v%u = call i64 %%k%u(i64 %%v%u)\n  %%v%u.1 = add i64 %s, 0\n", inst->res, number,
                     inst->args[0], inst->res, table);
  return true;
}

bool emit_iface_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  char table[24];
  switch ((MirOp)inst->op) {
  case MOP_IfaceNew:
  case MOP_IfaceBorrow:
    return iface_new(cx, inst);
  case MOP_IfaceOwn:
    iface_own(cx, inst);
    return true;
  case MOP_CallMethod:
    call_method(cx, inst);
    return true;
  case MOP_IfaceData:
    ms_strbuild_printf(cx->out, "  %%v%u = add i64 %%v%u, 0\n", inst->res, inst->args[0]);
    return true;
  case MOP_IfaceTag:
    ms_strbuild_printf(cx->out, "  %%v%u = and i64 %%v%u.1, %d\n", inst->res, inst->args[0], TAG_MASK);
    return true;
  case MOP_Clone:
    if (iface_clone(cx, inst)) {
      return true;
    }
    *handled = false;
    return true;
  case MOP_IfaceIs: {
    if (inst->imm.a >= cx->module->vtables.len) {
      return false;
    }
    const MirVtable *vt = &cx->module->vtables.ptr[inst->imm.a];
    untag(cx, inst->args[0], table, sizeof table);
    if (vt->type_id != 0) {
      const uint32_t n = cx->next++;
      ms_strbuild_printf(cx->out, "  %%t%uid = add i64 %s, %u\n", n, table, (vt->nmethods + 3) * 8);
      ms_strbuild_printf(cx->out, "  %%p%uid = inttoptr i64 %%t%uid to ptr\n  %%k%uid = load i64, ptr %%p%uid, align 8\n",
                         n, n, n, n);
      ms_strbuild_printf(cx->out, "  %%v%u = icmp eq i64 %%k%uid, %lld\n", inst->res, n, (long long)vt->type_id);
      return true;
    }
    char want[24];
    if (!vtable_word(cx, inst->imm.a, want, sizeof want)) {
      return false;
    }
    ms_strbuild_printf(cx->out, "  %%v%u = icmp eq i64 %s, %s\n", inst->res, table, want);
    return true;
  }
  case MOP_IfaceDestroy:
    iface_destroy(cx, inst);
    return true;
  default:
    *handled = false;
    return true;
  }
}

/* Owns the unchecked list operations: the index is in range or the length is known; the layout is the one the
 * runtime uses. Dropping an old element is the job of lowering, which runs first. */


/* The element type of the list or bytes value `list_type`. */
static MirTy list_elem(const EmitCx *cx, MirTy list_type) {
  const MirTyData *data = mir_ty_data(cx->module, list_type);
  return data->kind == MK_BYTES ? MIR_UINT8 : data->elem;
}

/* The access tag of a list of scalars, or of records made only of them (nothing in one owns anything, so
 * no list header lies inside an element), which no other memory aliases. */
static const char *elem_tbaa(const EmitCx *cx, MirTy elem) {
  switch ((MirTyKind)mir_ty_data(cx->module, elem)->kind) {
  case MK_BOOL:
  case MK_INT:
  case MK_FLOAT:
  case MK_INT8:
  case MK_INT16:
  case MK_INT32:
  case MK_FLOAT32:
  case MK_UINT8:
  case MK_UINT16:
  case MK_UINT32:
  case MK_UINT64:
    return ", !tbaa !900002";
  case MK_TYPE:
    return mir_needs_drop(cx->module, elem) ? NULL : ", !tbaa !900002";
  default:
    return NULL;
  }
}

/* Writes the address of element `index` (a register text) of list value `list` and names it in `out`. */
static void element_base(EmitCx *cx, MirValue list, const char *index, uint32_t size, char *out, size_t capacity) {
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out,
                     "  %%t%u = mul i64 %s, %u\n  %%lb%u = inttoptr i64 %%v%u to ptr\n"
                     "  %%p%u = getelementptr i8, ptr %%lb%u, i64 %%t%u\n",
                     number, index, size, number, list, number, number, number);
  emit_register_name(out, capacity, "p", number);
}

/* The result takes the address and capacity of `from`; the caller writes the length. */
static void copy_list(EmitCx *cx, const MirInst *inst, MirValue from) {
  emit_copy_leaf(cx, inst->res, 0, from, 0);
  emit_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, from, MIR_LIST_CAP_LEAF);
}

/* Writes `element` at `base`, an element address of `list`, tagged with the alias class of its elements. */
static void store_element(EmitCx *cx, MirValue list, MirValue element, const char *base) {
  cx->tbaa = elem_tbaa(cx, list_elem(cx, emit_value_type(cx, list)));
  emit_store_value(cx, element, base);
  cx->tbaa = NULL;
}

/* `list.new`: a block of `capacity` elements, none for capacity 0 (the null pointer owns nothing). The
 * allocation is a block of its own and the rest of the instruction continues in a new piece. */
static void list_new(EmitCx *cx, const MirInst *inst, uint32_t size) {
  MsStrBuild *out = cx->out;
  uint32_t number = cx->next++;
  ms_strbuild_printf(out, "  %%o%ub = mul i64 %%v%u, %u\n  %%o%us = icmp ne i64 %%v%u, 0\n", number, inst->args[0],
                     size > 0 ? size : 1, number, inst->args[0]);
  /* The piece that holds the branch is named by the previous part; the join is the next one. */
  uint32_t from = cx->cur_part;
  cx->cur_part += 1;
  ms_strbuild_printf(out, "  br i1 %%o%us, label %%ln%u, label %%", number, number);
  emit_label(out, cx->cur_block, cx->cur_part);
  ms_strbuild_printf(out, "\nln%u:\n  %%o%up = call i64 @msrt_alloc(i64 %%o%ub)\n  br label %%", number, number,
                     number);
  emit_label(out, cx->cur_block, cx->cur_part);
  ms_strbuild_append_byte(out, '\n');
  emit_label(out, cx->cur_block, cx->cur_part);
  ms_strbuild_append_text(out, ":\n");
  ms_strbuild_printf(out, "  %%v%u = phi i64 [ %%o%up, %%ln%u ], [ 0, %%", inst->res, number, number);
  emit_label(out, cx->cur_block, from);
  ms_strbuild_append_text(out, " ]\n");
  ms_strbuild_printf(out, "  %%v%u.%u = add i64 0, 0\n", inst->res, MIR_LIST_LEN_LEAF);
  emit_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, inst->args[0], 0);
}

/* `list.lit`: a block holding the operands, or the empty list for none. */
static void list_lit(EmitCx *cx, const MirInst *inst, uint32_t size) {
  MsStrBuild *out = cx->out;
  if (inst->nargs == 0) {
    ms_strbuild_printf(out, "  %%v%u = add i64 0, 0\n  %%v%u.1 = add i64 0, 0\n  %%v%u.2 = add i64 0, 0\n", inst->res,
                       inst->res, inst->res);
    return;
  }
  ms_strbuild_printf(out, "  %%v%u = call i64 @msrt_alloc(i64 %u)\n", inst->res, inst->nargs * (size > 0 ? size : 1));
  for (uint32_t arg = 0; arg < inst->nargs; arg++) {
    uint32_t number = cx->next++;
    ms_strbuild_printf(out, "  %%a%u = add i64 %%v%u, %u\n  %%p%u = inttoptr i64 %%a%u to ptr\n", number, inst->res,
                       arg * size, number, number);
    char base[24];
    emit_register_name(base, sizeof base, "p", number);
    emit_store_value(cx, inst->args[arg], base);
  }
  ms_strbuild_printf(out, "  %%v%u.1 = add i64 0, %u\n  %%v%u.2 = add i64 0, %u\n", inst->res, inst->nargs, inst->res,
                     inst->nargs);
}

/* `list.grow`: a block of capacity 0 is a view or empty; it is never resized, a fresh block is made. */
static void list_grow(EmitCx *cx, const MirInst *inst, uint32_t size) {
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out,
                     "  %%t%u = icmp eq i64 %%v%u.%u, 0\n  %%q%u = select i1 %%t%u, i64 0, i64 %%v%u\n"
                     "  %%gb%u = mul i64 %%v%u, %u\n  %%v%u = call i64 @msrt_realloc(i64 %%q%u, i64 %%gb%u)\n",
                     number, inst->args[0], MIR_LIST_CAP_LEAF, number, number, inst->args[0], number, inst->args[1],
                     size > 0 ? size : 1, inst->res, number, number);
  emit_copy_leaf(cx, inst->res, MIR_LIST_LEN_LEAF, inst->args[0], MIR_LIST_LEN_LEAF);
  emit_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, inst->args[1], 0);
}

static void list_write(EmitCx *cx, const MirInst *inst, uint32_t size) {
  char base[24];
  char index[24];
  switch ((MirOp)inst->op) {
  case MOP_ListSetU:
    emit_register_name(index, sizeof index, "v", inst->args[1]);
    element_base(cx, inst->args[0], index, size, base, sizeof base);
    copy_list(cx, inst, inst->args[0]);
    emit_copy_leaf(cx, inst->res, MIR_LIST_LEN_LEAF, inst->args[0], MIR_LIST_LEN_LEAF);
    store_element(cx, inst->args[0], inst->args[2], base);
    return;
  case MOP_ListPushU:
    emit_text_name(index, sizeof index, "v", inst->args[0], ".", MIR_LIST_LEN_LEAF);
    element_base(cx, inst->args[0], index, size, base, sizeof base);
    copy_list(cx, inst, inst->args[0]);
    ms_strbuild_printf(cx->out, "  %%v%u.%u = add i64 %%v%u.%u, 1\n", inst->res, MIR_LIST_LEN_LEAF, inst->args[0],
                       MIR_LIST_LEN_LEAF);
    store_element(cx, inst->args[0], inst->args[1], base);
    return;
  case MOP_ListDropLast:
    copy_list(cx, inst, inst->args[0]);
    ms_strbuild_printf(cx->out, "  %%v%u.%u = sub i64 %%v%u.%u, 1\n", inst->res, MIR_LIST_LEN_LEAF, inst->args[0],
                       MIR_LIST_LEN_LEAF);
    return;
  default:
    list_grow(cx, inst, size);
  }
}

/* The address of element `args[1]` of list `args[0]`, unchecked. */
static void element_address(EmitCx *cx, const MirInst *inst, MirTy elem, char *out, size_t capacity) {
  uint32_t number = cx->next++;
  uint32_t stride = mir_type_mem(cx->layouts, elem).size;
  ms_strbuild_printf(cx->out,
                     "  %%e%u = mul i64 %%v%u, %u\n  %%e%ub = inttoptr i64 %%v%u to ptr\n"
                     "  %%e%up = getelementptr i8, ptr %%e%ub, i64 %%e%u\n",
                     number, inst->args[1], stride, number, inst->args[0], number, number, number);
  emit_text_name(out, capacity, "e", number, "p", MIR_NONE);
}

static void list_read(EmitCx *cx, const MirInst *inst) {
  char at[24];
  MirTy elem = list_elem(cx, emit_value_type(cx, inst->args[0]));
  element_address(cx, inst, elem, at, sizeof at);
  if (inst->op == MOP_ListAddrU) {
    ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr %s to i64\n", inst->res, at);
    return;
  }
  cx->tbaa = elem_tbaa(cx, elem);
  emit_load_value(cx, inst->res, at);
  cx->tbaa = NULL;
}

bool emit_list_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_ListNew:
    list_new(cx, inst, mir_list_elem_size(cx->layouts, emit_value_type(cx, inst->res)));
    return true;
  case MOP_ListLit:
    list_lit(cx, inst, mir_list_elem_size(cx->layouts, emit_value_type(cx, inst->res)));
    return true;
  case MOP_ListSetU:
  case MOP_ListPushU:
  case MOP_ListDropLast:
  case MOP_ListGrow:
    list_write(cx, inst, mir_list_elem_size(cx->layouts, emit_value_type(cx, inst->args[0])));
    return true;
  case MOP_ListGetU:
  case MOP_ListTake:
  case MOP_ListAddrU:
    list_read(cx, inst);
    return true;
  case MOP_ListLen:
    emit_copy_leaf(cx, inst->res, 0, inst->args[0], MIR_LIST_LEN_LEAF);
    return true;
  case MOP_ListCap:
    emit_copy_leaf(cx, inst->res, 0, inst->args[0], MIR_LIST_CAP_LEAF);
    return true;
  default:
    *handled = false;
    return true;
  }
}

/* Owns the string byte operations and constant byte and list data. A string is two words: the address (or,
 * inline, its first eight bytes) and the tagged word: bit 63 static, bit 62 inline, bit 61 ASCII, an inline
 * length in bits 56 to 59, a long string's byte length in the low 31 bits. */


/* Writes `%o<n>i` = whether the string is inline (kind bits 01). */
static void string_is_inline(EmitCx *cx, uint32_t number, MirValue text) {
  ms_strbuild_printf(cx->out, "  %%o%uk = lshr i64 %%v%u.1, %d\n  %%o%ui = icmp eq i64 %%o%uk, %u\n", number, text,
                     MS_STRING_TAG_SHIFT, number, number, MS_STRING_TAG_INLINE);
}

/* `str.bytes`: the byte length, from the inline length bits or the long length bits. */
static void string_bytes(EmitCx *cx, const MirInst *inst) {
  uint32_t number = cx->next++;
  MirValue text = inst->args[0];
  string_is_inline(cx, number, text);
  ms_strbuild_printf(cx->out,
                     "  %%o%us = lshr i64 %%v%u.1, %d\n  %%o%ush = and i64 %%o%us, %d\n"
                     "  %%o%ul = and i64 %%v%u.1, %llu\n"
                     "  %%v%u = select i1 %%o%ui, i64 %%o%ush, i64 %%o%ul\n",
                     number, text, MS_STRING_INLINE_SHIFT, number, number, MS_STRING_INLINE_MAX, number, text,
                     (unsigned long long)MS_STRING_LENGTH_MASK, inst->res, number, number, number);
}

/* `str.data`: the address of the bytes. An inline string's bytes are its two words, written to a frame slot first:
 * a shared cell when the address is never kept, else a slot of its own. */
static void string_data(EmitCx *cx, const MirInst *inst) {
  uint32_t number = cx->next++;
  MirValue text = inst->args[0];
  char base[32];
  if (cx->pool != NULL && cx->pool[inst->res] != UINT32_MAX) {
    emit_register_name(base, sizeof base, "cell", cx->pool[inst->res]);
  } else {
    emit_text_name(base, sizeof base, "y", cx->cur_block, "_", cx->cur_index);
  }
  ms_strbuild_printf(cx->out,
                     "  store i64 %%v%u, ptr %s\n  %%o%ua = getelementptr i8, ptr %s, i64 8\n"
                     "  store i64 %%v%u.1, ptr %%o%ua\n",
                     text, base, number, base, text, number);
  string_is_inline(cx, number, text);
  ms_strbuild_printf(cx->out,
                     "  %%o%uy = ptrtoint ptr %s to i64\n  %%v%u = select i1 %%o%ui, i64 %%o%uy, i64 %%v%u\n",
                     number, base, inst->res, number, number, text);
}

/* `mem.copy`: `len` bytes from `src` to `dst`, which do not overlap. */
static void memory_copy(EmitCx *cx, const MirInst *inst) {
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out,
                     "  %%o%ud = inttoptr i64 %%v%u to ptr\n  %%o%us = inttoptr i64 %%v%u to ptr\n"
                     "  call void @llvm.memcpy.p0.p0.i64(ptr %%o%ud, ptr %%o%us, i64 %%v%u, i1 false)\n",
                     number, inst->args[0], number, inst->args[1], number, number, inst->args[2]);
}

/* `bytes`, `list.const.view`: constant data, borrowed (capacity 0, nothing frees it). */
static bool const_data(EmitCx *cx, const MirInst *inst) {
  MsStrBuild *out = cx->out;
  uint32_t id = (uint32_t)inst->imm.i;
  bool is_bytes = inst->op == MOP_BytesLit;
  uint32_t count = is_bytes ? (uint32_t)cx->module->blobs.ptr[id].len : cx->module->list_consts.ptr[id].count;
  if (count == 0) {
    ms_strbuild_printf(out, "  %%v%u = add i64 0, 0\n  %%v%u.1 = add i64 0, 0\n  %%v%u.2 = add i64 0, 0\n", inst->res,
                       inst->res, inst->res);
    return true;
  }
  uint32_t symbol = MIR_NONE;
  if (cx->data != NULL) {
    symbol = is_bytes ? cx->data->blobs.ptr[id] : cx->data->list_consts.ptr[id];
  }
  if (symbol == MIR_NONE) {
    cx->why = "constant data without a symbol";
    return false;
  }
  uint32_t number = cx->next++;
  ms_strbuild_printf(out, "  %%t%u = ptrtoint ptr ", number);
  emit_symbol(out, cx->data->syms.ptr[symbol].name);
  ms_strbuild_append_text(out, " to i64\n");
  ms_strbuild_printf(out, "  %%v%u = add i64 %%t%u, 0\n  %%v%u.1 = add i64 0, %u\n  %%v%u.2 = add i64 0, 0\n", inst->res,
                     number, inst->res, count, inst->res);
  return true;
}

bool emit_string_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_StrBytes:
    string_bytes(cx, inst);
    return true;
  case MOP_StrData:
    string_data(cx, inst);
    return true;
  case MOP_MemCopy:
    memory_copy(cx, inst);
    return true;
  case MOP_BytesLit:
  case MOP_ListConstView:
    return const_data(cx, inst);
  default:
    *handled = false;
    return true;
  }
}
