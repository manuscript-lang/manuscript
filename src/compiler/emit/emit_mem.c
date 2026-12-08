#include "compiler/emit/emit_cx.h"

#include "base/alloc.h"
#include "base/fatal.h"
#include <string.h>

/* Owns what LLVM needs to know about leaves, value names, symbols and labels (see emit_cx.h). */

static const EmitLeafKind leaf_kinds[MIR_LEAF_COUNT] = {
    [MIR_LEAF_I64] = {"i64", "i64", EMIT_SAME},     [MIR_LEAF_F64] = {"double", "double", EMIT_SAME},
    [MIR_LEAF_I8] = {"i1", "i8", EMIT_BOOL},        [MIR_LEAF_N8] = {"i64", "i8", EMIT_SEXT},
    [MIR_LEAF_N16] = {"i64", "i16", EMIT_SEXT},     [MIR_LEAF_N32] = {"i64", "i32", EMIT_SEXT},
    [MIR_LEAF_U8] = {"i64", "i8", EMIT_ZEXT},       [MIR_LEAF_U16] = {"i64", "i16", EMIT_ZEXT},
    [MIR_LEAF_U32] = {"i64", "i32", EMIT_ZEXT},     [MIR_LEAF_F32] = {"double", "float", EMIT_FPEXT},
};

const EmitLeafKind *emit_leaf_kind(MirLeaf leaf) {
  return &leaf_kinds[leaf < MIR_LEAF_COUNT ? leaf : MIR_LEAF_I64];
}

const char *emit_leaf_type(MirLeaf leaf) {
  return emit_leaf_kind(leaf)->reg;
}

MsSpan emit_leaves(EmitCx *cx, MirTy type) {
  return mir_leaves(cx->layouts, type);
}

MirTy emit_value_type(const EmitCx *cx, MirValue value) {
  return mir_value_ty(cx->func, value);
}

MsSpan emit_value_leaves(EmitCx *cx, MirValue value) {
  return emit_leaves(cx, emit_value_type(cx, value));
}

const char *emit_value_register_type(EmitCx *cx, MirValue value) {
  MsSpan leaves = emit_value_leaves(cx, value);
  return leaves.len == 1 ? emit_leaf_type(leaves.ptr[0]) : "i64";
}

void emit_name(const EmitCx *cx, MsStrBuild *out, MirValue value, uint32_t leaf) {
  if (emit_wide_name(cx->wide, out, value, leaf)) {
    return;
  }
  ms_strbuild_printf(out, "%%v%u", value);
  if (leaf != 0) {
    ms_strbuild_printf(out, ".%u", leaf);
  }
}

void emit_symbol(MsStrBuild *out, MsSpan name) {
  ms_strbuild_append_text(out, "@\"");
  for (size_t index = 0; index < name.len; index++) {
    uint8_t byte = name.ptr[index];
    if (byte >= 0x20 && byte < 0x7f && byte != '"' && byte != '\\') {
      ms_strbuild_append_byte(out, byte);
      continue;
    }
    ms_strbuild_append_byte(out, '\\');
    if (byte < 16) {
      ms_strbuild_append_byte(out, '0');
    }
    ms_strbuild_append_u64_radix(out, byte, 16);
  }
  ms_strbuild_append_byte(out, '"');
}

void emit_function_symbol(const EmitCx *cx, uint32_t id) {
  emit_symbol(cx->out, ms_names_span(&cx->module->names, cx->module->funcs.ptr[id].name));
}

void emit_label(MsStrBuild *out, uint32_t block, uint32_t part) {
  if (part == 0) {
    ms_strbuild_printf(out, "b%u", block);
  } else {
    ms_strbuild_printf(out, "b%u.%u", block, part);
  }
}

bool emit_is_indirect(EmitCx *cx, MirTy type) {
  return mir_type_mem(cx->layouts, type).size > EMIT_DIRECT_BYTES;
}

uint32_t emit_slot_bytes(EmitCx *cx, MirTy type) {
  uint32_t size = mir_type_mem(cx->layouts, type).size;
  if (size < 8) {
    size = 8;
  }
  return (size + 7U) / 8U * 8U;
}

static size_t put_text(char *out, size_t capacity, size_t length, const char *text) {
  for (const char *at = text; *at != '\0' && length + 1 < capacity; at++) {
    out[length++] = *at;
  }
  return length;
}

static size_t put_number(char *out, size_t capacity, size_t length, uint32_t number) {
  char digits[16];
  size_t digit_count = 0;
  do {
    digits[digit_count++] = (char)('0' + number % 10);
    number /= 10;
  } while (number != 0);
  while (digit_count > 0 && length + 1 < capacity) {
    out[length++] = digits[--digit_count];
  }
  return length;
}

/* `%<prefix><number><suffix><second>` into `out` (NUL-terminated); `suffix` may be NULL, `second` MIR_NONE
 * for none. A name that does not fit is cut. */
void emit_text_name(char *out, size_t capacity, const char *prefix, uint32_t number, const char *suffix,
                    uint32_t second) {
  size_t length = 0;
  if (capacity > 1) {
    out[length++] = '%';
  }
  length = put_text(out, capacity, length, prefix);
  length = put_number(out, capacity, length, number);
  if (suffix != NULL) {
    length = put_text(out, capacity, length, suffix);
  }
  if (second != MIR_NONE) {
    length = put_number(out, capacity, length, second);
  }
  out[length] = '\0';
}

/* `%<prefix><number>` into `out`. */
void emit_register_name(char *out, size_t capacity, const char *prefix, uint32_t number) {
  emit_text_name(out, capacity, prefix, number, NULL, MIR_NONE);
}

/* Owns loads, stores and copies of leaves, and the memory operations on them (see emit_cx.h). */



EmitAddr emit_address(EmitCx *cx, const char *base, uint32_t offset) {
  EmitAddr address;
  if (offset == 0) {
    const MsSpan name = ms_span_of_text(base);
    if (name.len >= sizeof address.text) {
      ms_fatal(MS_FATAL_OVERFLOW, "address name");
    }
    memcpy(address.text, name.ptr, name.len);
    address.text[name.len] = '\0';
    return address;
  }
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out, "  %%a%u = getelementptr i8, ptr %s, i64 %u\n", number, base, offset);
  emit_register_name(address.text, sizeof address.text, "a", number);
  return address;
}

static const char *tbaa_text(const EmitCx *cx) {
  return cx->tbaa != NULL ? cx->tbaa : "";
}

static const char *align_text(const EmitCx *cx) {
  return cx->unaligned ? ", align 1" : "";
}

void emit_load_leaf(EmitCx *cx, MirLeaf leaf, MirValue dst, uint32_t index, EmitAddr address) {
  MsStrBuild *out = cx->out;
  const EmitLeafKind *kind = emit_leaf_kind(leaf);
  if (kind->widen == EMIT_SAME) {
    ms_strbuild_append_text(out, "  ");
    emit_name(cx, out, dst, index);
    ms_strbuild_printf(out, " = load %s, ptr %s%s%s\n", kind->mem, address.text, align_text(cx), tbaa_text(cx));
    return;
  }
  uint32_t number = cx->next++;
  ms_strbuild_printf(out, "  %%l%u = load %s, ptr %s%s%s\n  ", number, kind->mem, address.text, align_text(cx),
                     tbaa_text(cx));
  emit_name(cx, out, dst, index);
  switch (kind->widen) {
  case EMIT_SEXT:
    ms_strbuild_printf(out, " = sext %s %%l%u to i64\n", kind->mem, number);
    break;
  case EMIT_ZEXT:
    ms_strbuild_printf(out, " = zext %s %%l%u to i64\n", kind->mem, number);
    break;
  case EMIT_BOOL:
    ms_strbuild_printf(out, " = trunc i8 %%l%u to i1\n", number);
    break;
  case EMIT_FPEXT:
  case EMIT_SAME:
    ms_strbuild_printf(out, " = fpext float %%l%u to double\n", number);
    break;
  }
}

static const char *narrow_instruction(EmitWiden widen) {
  switch (widen) {
  case EMIT_BOOL:
    return "zext i1 ";
  case EMIT_FPEXT:
    return "fptrunc double ";
  case EMIT_SAME:
  case EMIT_SEXT:
  case EMIT_ZEXT:
    return "trunc i64 ";
  }
  return "trunc i64 ";
}

void emit_store_leaf(EmitCx *cx, MirLeaf leaf, MirValue src, uint32_t index, EmitAddr address) {
  MsStrBuild *out = cx->out;
  const EmitLeafKind *kind = emit_leaf_kind(leaf);
  if (kind->widen == EMIT_SAME) {
    ms_strbuild_printf(out, "  store %s ", kind->mem);
    emit_name(cx, out, src, index);
    ms_strbuild_printf(out, ", ptr %s%s%s\n", address.text, align_text(cx), tbaa_text(cx));
    return;
  }
  uint32_t number = cx->next++;
  ms_strbuild_printf(out, "  %%t%u = %s", number, narrow_instruction(kind->widen));
  emit_name(cx, out, src, index);
  ms_strbuild_printf(out, " to %s\n  store %s %%t%u, ptr %s%s%s\n", kind->mem, kind->mem, number, address.text,
                     align_text(cx), tbaa_text(cx));
}

/* The memory offsets of the leaves of `value`, from `mir_mem_layout`; free with ms_free. */
uint32_t *emit_leaf_offsets(EmitCx *cx, MirValue value) {
  MsSpan leaves = emit_value_leaves(cx, value);
  size_t bytes = 0;
  if (!ms_size_mul(leaves.len + 1, sizeof(uint32_t), &bytes)) {
    ms_fatal(MS_FATAL_OVERFLOW, "leaf count");
  }
  uint32_t *offsets = ms_alloc_zeroed(bytes);
  (void)mir_mem_layout(leaves, offsets);
  return offsets;
}

void emit_leaves_at(EmitCx *cx, MirValue value, const char *base, bool load) {
  MsSpan leaves = emit_value_leaves(cx, value);
  uint32_t *offsets = emit_leaf_offsets(cx, value);
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
    EmitAddr address = emit_address(cx, base, offsets[leaf]);
    if (load) {
      emit_load_leaf(cx, leaves.ptr[leaf], value, leaf, address);
    } else {
      emit_store_leaf(cx, leaves.ptr[leaf], value, leaf, address);
    }
  }
  ms_free(offsets);
}

/* Writes the leaves of `value` to memory at `base`: a held value is its cell, which has the
 * layout of that memory, so it is copied as one block. */
void emit_store_value(EmitCx *cx, MirValue value, const char *base) {
  if (cx->is_opt_none != NULL && cx->is_opt_none[value]) {
    ms_strbuild_printf(cx->out, "  store i8 0, ptr %s%s\n", base, tbaa_text(cx));
    return;
  }
  char cell[24];
  MsSpan leaves = emit_value_leaves(cx, value);
  if (leaves.len >= 4 && emit_wide_address(cx, value, cell, sizeof cell)) {
    ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n", base, cell,
                       mir_mem_layout(leaves, NULL).size);
    return;
  }
  emit_leaves_at(cx, value, base, false);
}

/* Reads the leaves of `value` from memory at `base`; see emit_wide_fill. */
void emit_load_value(EmitCx *cx, MirValue value, const char *base) {
  if (!emit_wide_fill(cx, value, base, NULL)) {
    emit_leaves_at(cx, value, base, true);
  }
}

void emit_pointer(EmitCx *cx, MirValue value, char *name, size_t capacity) {
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out, "  %%p%u = inttoptr i64 %%v%u to ptr\n", number, value);
  emit_register_name(name, capacity, "p", number);
}

void emit_copy_leaf(EmitCx *cx, MirValue dst, uint32_t out_index, MirValue src, uint32_t src_index) {
  MsStrBuild *out = cx->out;
  const char *type = emit_leaf_type(emit_value_leaves(cx, dst).ptr[out_index]);
  const char *from = emit_leaf_type(emit_value_leaves(cx, src).ptr[src_index]);
  if (type[0] != from[0] || type[1] != from[1]) {
    /* A slot an alternative's cases share has the widest leaf type: read a narrower payload out of it. */
    ms_strbuild_append_text(out, "  ");
    emit_name(cx, out, dst, out_index);
    if (type[1] == '1') {
      ms_strbuild_printf(out, " = icmp ne %s ", from);
    } else if (from[1] == '1') {
      ms_strbuild_printf(out, " = zext i1 ");
    } else {
      ms_strbuild_printf(out, " = bitcast %s ", from);
    }
    emit_name(cx, out, src, src_index);
    if (type[1] == '1') {
      ms_strbuild_append_text(out, ", 0\n");
    } else {
      ms_strbuild_printf(out, " to %s\n", type);
    }
    return;
  }
  const char *operation = " = or ";
  const char *identity = ", 0\n";
  if (type[0] == 'd') {
    operation = " = fadd ";
    identity = ", -0.0\n";
  } else if (type[1] == '1') {
    identity = ", false\n";
  }
  ms_strbuild_append_text(out, "  ");
  emit_name(cx, out, dst, out_index);
  ms_strbuild_printf(out, "%s%s ", operation, type);
  emit_name(cx, out, src, src_index);
  ms_strbuild_append_text(out, identity);
}

void emit_zero_leaf(EmitCx *cx, MirValue dst, uint32_t index, MirLeaf leaf) {
  const char *type = emit_leaf_type(leaf);
  ms_strbuild_append_text(cx->out, "  ");
  emit_name(cx, cx->out, dst, index);
  if (type[0] == 'd') {
    ms_strbuild_append_text(cx->out, " = fadd double 0.0, 0.0\n");
  } else if (type[1] == '1') {
    ms_strbuild_append_text(cx->out, " = or i1 false, false\n");
  } else {
    ms_strbuild_append_text(cx->out, " = add i64 0, 0\n");
  }
}

/* A whole list or bytes header moves between a slot and registers: tagged as header memory, which no scalar list
 * element aliases, so a store of an element does not make the loop reload the header from its slot. */
static const char *header_tbaa(const EmitCx *cx, const MirInst *inst, MirValue value) {
  if (inst->imm.b == 2) { /* a field of a builder header reached through a pointer: see `ob_load_header` */
    return ", !tbaa !900004";
  }
  const MirTyKind kind = (MirTyKind)mir_ty_data(cx->module, emit_value_type(cx, value))->kind;
  return kind == MK_LIST || kind == MK_BYTES ? ", !tbaa !900004" : NULL;
}

/* `load`, `take`: the result's leaves from the pointer in the first operand. */
static void emit_load(EmitCx *cx, const MirInst *inst) {
  char base[24];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  char cell[24];
  if (emit_wide_result(cx, inst->res, cell, sizeof cell)) {
    /* A held value is one copy into its cell, not a register per leaf that the register allocator then spills. */
    ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n", cell, base,
                       mir_type_mem(cx->layouts, emit_value_type(cx, inst->res)).size);
    return;
  }
  cx->tbaa = header_tbaa(cx, inst, inst->res);
  cx->unaligned = inst->imm.b == 1;
  emit_load_value(cx, inst->res, base);
  cx->unaligned = false;
  cx->tbaa = NULL;
}

/* `store`, `put`: the second operand's leaves to the pointer in the first. */
static void emit_store(EmitCx *cx, const MirInst *inst) {
  char base[24];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  char cell[24];
  if (emit_wide_address(cx, inst->args[1], cell, sizeof cell)) {
    ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n", base, cell,
                       mir_type_mem(cx->layouts, emit_value_type(cx, inst->args[1])).size);
    return;
  }
  cx->tbaa = header_tbaa(cx, inst, inst->args[1]);
  cx->unaligned = inst->imm.b == 1;
  if (inst->op == MOP_Put && inst->imm.tag == MI_INT) {
    /* The one leaf that differs from what the place holds (the length of a list that had room for the element). */
    uint32_t *offsets = emit_leaf_offsets(cx, inst->args[1]);
    const uint32_t leaf = (uint32_t)inst->imm.i;
    emit_store_leaf(cx, emit_value_leaves(cx, inst->args[1]).ptr[leaf], inst->args[1], leaf,
                    emit_address(cx, base, offsets[leaf]));
    ms_free(offsets);
  } else {
    emit_store_value(cx, inst->args[1], base);
  }
  cx->unaligned = false;
  cx->tbaa = NULL;
}

/* `ptr.field`: the address of a field of the inline record the operand points to. */
static bool emit_ptr_field(EmitCx *cx, const MirInst *inst) {
  if (cx->module->type_defs.ptr[inst->imm.a].indirect) {
    cx->why = "record behind a pointer";
    return false;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = add i64 %%v%u, %u\n", inst->res, inst->args[0],
                     inst->imm.c == 0 ? mir_field_offset(cx->layouts, inst->imm.a, inst->imm.b)
                                      : mir_nested_field_offset(cx->layouts, inst->imm.a, inst->imm.b, inst->imm.c - 1));
  return true;
}

bool emit_memory_inst(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_Slot:
    if (inst->imm.tag == MI_INT) {
      ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr %%s%u to i64\n", inst->res, inst->res);
      return true;
    }
    /* Allocated at the top of the entry block; it starts zeroed each time the instruction runs. */
    if (cx->pool != NULL && cx->pool[inst->res] != UINT32_MAX) {
      ms_strbuild_printf(cx->out,
                         "  call void @llvm.memset.p0.i64(ptr %%cell%u, i8 0, i64 %u, i1 false)\n"
                         "  %%v%u = ptrtoint ptr %%cell%u to i64\n",
                         cx->pool[inst->res], emit_slot_bytes(cx, inst->imm.a), inst->res, cx->pool[inst->res]);
    } else {
      /* Zeroed, so padding bytes compare equal when a descriptor compares a slot as bytes. */
      ms_strbuild_printf(cx->out,
                         "  call void @llvm.memset.p0.i64(ptr %%s%u, i8 0, i64 %u, i1 false)\n"
                         "  %%v%u = ptrtoint ptr %%s%u to i64\n",
                         inst->res, emit_slot_bytes(cx, inst->imm.a), inst->res, inst->res);
    }
    return true;
  case MOP_Load:
  case MOP_Take:
    emit_load(cx, inst);
    return true;
  case MOP_Store:
  case MOP_Put:
    emit_store(cx, inst);
    return true;
  case MOP_PtrField:
    return emit_ptr_field(cx, inst);
  default:
    *handled = false;
    return true;
  }
}

/* Owns static data: the definitions MIR decided on, and the operations that name them. */

/* The address a relocation or a data reference names, as an LLVM constant. */
static void write_ref(const EmitCx *cx, MirRef ref) {
  switch (ref.kind) {
  case MREF_DATA:
    emit_symbol(cx->out, cx->data->syms.ptr[ref.index].name);
    return;
  case MREF_FUNC:
    emit_function_symbol(cx, ref.index);
    return;
  default:
    emit_symbol(cx->out, ref.runtime);
  }
}

/* `typedesc`: the address of the descriptor for the type, as a word. */
static bool typedesc(EmitCx *cx, const MirInst *inst) {
  if (cx->data == NULL) {
    cx->why = "no static data";
    return false;
  }
  MirRef ref = mir_data_desc(cx->data, (MirTy)inst->imm.a);
  if (ref.kind == MREF_RUNTIME && ref.runtime.len == 0) {
    cx->why = "typedesc of a type the data table did not see";
    return false;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr ", inst->res);
  write_ref(cx, ref);
  ms_strbuild_append_text(cx->out, " to i64\n");
  return true;
}

/* `shape`: the address of the ShapeTable of the type, as a word. */
static bool shape_table(EmitCx *cx, const MirInst *inst) {
  const MirRef ref = cx->data != NULL ? mir_data_shape(cx->data, (MirTy)inst->imm.a) : (MirRef){.kind = MREF_RUNTIME};
  if (ref.kind == MREF_RUNTIME) {
    cx->why = "shape of a type the data table did not see";
    return false;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr ", inst->res);
  write_ref(cx, ref);
  ms_strbuild_append_text(cx->out, " to i64\n");
  return true;
}

/* `str`: a short literal is two constant words; a long one is the address of its bytes and a tag. */
static bool string_literal(EmitCx *cx, const MirInst *inst) {
  bool is_static = false;
  uint64_t lo = 0;
  uint64_t hi = 0;
  uint32_t id = inst->imm.a;
  mir_str_lit_words(ms_names_span(&cx->module->strings, id), &is_static, &lo, &hi);
  if (!is_static) {
    ms_strbuild_printf(cx->out, "  %%v%u = add i64 %lld, 0\n", inst->res, (long long)lo);
  } else if (cx->data == NULL || cx->data->strings.ptr[id] == MIR_NONE) {
    cx->why = "str without static data";
    return false;
  } else {
    ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr ", inst->res);
    write_ref(cx, (MirRef){MREF_DATA, cx->data->strings.ptr[id], ms_span_of(NULL, 0)});
    ms_strbuild_append_text(cx->out, " to i64\n");
  }
  ms_strbuild_printf(cx->out, "  %%v%u.1 = add i64 %lld, 0\n", inst->res, (long long)hi);
  return true;
}

bool emit_data_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_TypeDesc:
    return typedesc(cx, inst);
  case MOP_Shape:
    return shape_table(cx, inst);
  case MOP_StrLit:
    return string_literal(cx, inst);
  default:
    *handled = false;
    return true;
  }
}

/* The words of a data symbol: its bytes with each relocation's address in place. */
static void write_words(const EmitCx *cx, const MirDataSym *sym) {
  MsStrBuild *out = cx->out;
  uint32_t words = (sym->size + 7) / 8; /* the last word is zero padded */
  ms_strbuild_printf(out, "[%u x i64] [", words);
  for (uint32_t word = 0; word < words; word++) {
    const MirReloc *reloc = NULL;
    for (uint32_t index = 0; index < sym->nrelocs; index++) {
      if (sym->relocs[index].offset == word * 8) {
        reloc = &sym->relocs[index];
      }
    }
    ms_strbuild_printf(out, "%si64 ", word == 0 ? "" : ", ");
    if (reloc != NULL) {
      ms_strbuild_append_text(out, "ptrtoint (ptr ");
      write_ref(cx, reloc->to);
      ms_strbuild_append_text(out, " to i64)");
      continue;
    }
    uint64_t value = 0;
    for (uint32_t byte = 0; byte < 8 && word * 8 + byte < sym->size && word * 8 + byte < sym->bytes.len; byte++) {
      value |= (uint64_t)sym->bytes.ptr[word * 8 + byte] << (8 * byte);
    }
    ms_strbuild_printf(out, "%lld", (long long)value);
  }
  ms_strbuild_append_byte(out, ']');
}

/* The runtime's descriptors of the scalar types, which code (a `typedesc`) and data both name. */
static const char *const runtime_descs[] = {"msrt_desc_int",  "msrt_desc_float",  "msrt_desc_float32",
                                            "msrt_desc_bool", "msrt_desc_string", "msrt_desc_bytes"};

static void declare_runtime_symbol(EmitCx *cx, MsSpan name) {
  emit_symbol(cx->out, name);
  ms_strbuild_append_text(cx->out, " = external global i8\n");
}

/* Whether the relocations before (`sym`, `reloc`) already name runtime symbol `name`. */
static bool runtime_seen(const MirData *data, uint32_t sym, uint32_t reloc, MsSpan name) {
  for (uint32_t index = 0; index <= sym; index++) {
    uint32_t end = index < sym ? data->syms.ptr[index].nrelocs : reloc;
    for (uint32_t at = 0; at < end; at++) {
      MirRef other = data->syms.ptr[index].relocs[at].to;
      if (other.kind == MREF_RUNTIME && ms_span_equal(other.runtime, name)) {
        return true;
      }
    }
  }
  return false;
}

static bool is_runtime_desc(MsSpan name) {
  for (size_t index = 0; index < MS_COUNT_OF(runtime_descs); index++) {
    if (ms_span_equal(name, ms_span_of_text(runtime_descs[index]))) {
      return true;
    }
  }
  return false;
}

void emit_define_data(EmitCx *cx, bool define) {
  const MirData *data = cx->data;
  if (data == NULL) {
    return;
  }
  for (size_t index = 0; index < MS_COUNT_OF(runtime_descs); index++) {
    declare_runtime_symbol(cx, ms_span_of_text(runtime_descs[index]));
  }
  if (cx->cgu != NULL && !define) {
    for (uint32_t i = 0; i < cx->cgu->nref_data; i++) {
      const MirDataSym *sym = &data->syms.ptr[cx->cgu->ref_data[i]];
      emit_symbol(cx->out, sym->name);
      ms_strbuild_printf(cx->out, " = external hidden %s [%u x i8], align %u\n", sym->writable ? "global" : "constant",
                         sym->size, sym->align);
    }
    return;
  }
  for (uint32_t sym = 0; sym < data->syms.len; sym++) {
    for (uint32_t reloc = 0; reloc < data->syms.ptr[sym].nrelocs; reloc++) {
      MirRef ref = data->syms.ptr[sym].relocs[reloc].to;
      if (ref.kind == MREF_RUNTIME && !is_runtime_desc(ref.runtime) && !runtime_seen(data, sym, reloc, ref.runtime)) {
        declare_runtime_symbol(cx, ref.runtime);
      }
    }
  }
  for (uint32_t index = 0; index < data->syms.len; index++) {
    const MirDataSym *sym = &data->syms.ptr[index];
    emit_symbol(cx->out, sym->name);
    if (!define) {
      ms_strbuild_printf(cx->out, " = external hidden %s [%u x i8], align %u\n", sym->writable ? "global" : "constant",
                         sym->size, sym->align);
      continue;
    }
    ms_strbuild_printf(cx->out, " = hidden %s ", sym->writable ? "global" : "constant");
    if (sym->bytes.len == 0 && sym->nrelocs == 0) {
      ms_strbuild_printf(cx->out, "[%u x i8] zeroinitializer", sym->size);
    } else {
      write_words(cx, sym);
    }
    ms_strbuild_printf(cx->out, ", align %u\n", sym->align);
  }
}
