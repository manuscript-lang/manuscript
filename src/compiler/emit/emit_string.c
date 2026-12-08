/* Owns the string byte operations and constant byte and list data. A string is two words: the address (or,
 * inline, its first eight bytes) and the tagged word: bit 63 static, bit 62 inline, bit 61 ASCII, an inline
 * length in bits 56 to 59, a long string's byte length in the low 31 bits. */
#include "compiler/emit/emit_cx.h"

#include "abi/layout.h"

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
