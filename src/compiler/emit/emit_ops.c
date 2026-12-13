/* Owns memory operations, checked/faulting ops, raw pointer ops, stack check, and scalar ops. */
#include "compiler/emit/emit_cx.h"

#include "abi/layout.h"
#include "base/alloc.h"
#include "base/fatal.h"
#include "compiler/mir/mir_analysis.h"
#include <stdio.h>

/* ---- leaf memory helpers ---- */

static inline const char *tbaa_text(const EmitCx *cx) { return cx->tbaa != NULL ? cx->tbaa : ""; }
static inline const char *align_text(const EmitCx *cx) { return cx->unaligned ? ", align 1" : ""; }
/* A vector is as wide as its lanes in a list or record that placed it at a lane's alignment, not its own: always say so. */
static inline const char *leaf_align_text(const EmitCx *cx, MirLeaf leaf) { return mir_leaf_is_vec(leaf) ? ", align 1" : align_text(cx); }

EmitAddr emit_address(EmitCx *cx, const char *base, uint32_t offset) {
  EmitAddr address;
  if (offset == 0) {
    const MsSpan name = ms_span_of_text(base);
    if (name.len >= sizeof address.text) ms_fatal(MS_FATAL_OVERFLOW, "address name");
    __builtin_memcpy(address.text, name.ptr, name.len);
    address.text[name.len] = '\0';
    return address;
  }
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%a%u = getelementptr i8, ptr %s, i64 %u\n", n, base, offset);
  emit_register_name(address.text, sizeof address.text, "a", n);
  return address;
}

void emit_load_leaf(EmitCx *cx, MirLeaf leaf, MirValue dst, uint32_t index, EmitAddr address) {
  MsStrBuild *out = cx->out;
  const EmitLeafKind *kind = emit_leaf_kind(leaf);
  if (kind->widen == EMIT_SAME) {
    ms_strbuild_append_text(out, "  ");
    emit_name(cx, out, dst, index);
    ms_strbuild_printf(out, " = load %s, ptr %s%s%s\n", kind->mem, address.text, leaf_align_text(cx, leaf), tbaa_text(cx));
    return;
  }
  uint32_t n = cx->next++;
  ms_strbuild_printf(out, "  %%l%u = load %s, ptr %s%s%s\n  ", n, kind->mem, address.text, leaf_align_text(cx, leaf), tbaa_text(cx));
  emit_name(cx, out, dst, index);
  switch (kind->widen) {
  case EMIT_SEXT: ms_strbuild_printf(out, " = sext %s %%l%u to i64\n", kind->mem, n); break;
  case EMIT_ZEXT: ms_strbuild_printf(out, " = zext %s %%l%u to i64\n", kind->mem, n); break;
  case EMIT_BOOL: ms_strbuild_printf(out, " = trunc i8 %%l%u to i1\n", n); break;
  case EMIT_VBOOL: ms_strbuild_printf(out, " = trunc %s %%l%u to %s\n", kind->mem, n, kind->reg); break;
  default: ms_strbuild_printf(out, " = fpext float %%l%u to double\n", n); break;
  }
}

void emit_store_leaf(EmitCx *cx, MirLeaf leaf, MirValue src, uint32_t index, EmitAddr address) {
  MsStrBuild *out = cx->out;
  const EmitLeafKind *kind = emit_leaf_kind(leaf);
  if (kind->widen == EMIT_SAME) {
    ms_strbuild_printf(out, "  store %s ", kind->mem);
    emit_name(cx, out, src, index);
    ms_strbuild_printf(out, ", ptr %s%s%s\n", address.text, leaf_align_text(cx, leaf), tbaa_text(cx));
    return;
  }
  const char *op = kind->widen == EMIT_BOOL ? "zext i1 " : (kind->widen == EMIT_FPEXT ? "fptrunc double " : "trunc i64 ");
  uint32_t n = cx->next++;
  if (kind->widen == EMIT_VBOOL) {
    ms_strbuild_printf(out, "  %%t%u = zext %s ", n, kind->reg);
    emit_name(cx, out, src, index);
    ms_strbuild_printf(out, " to %s\n  store %s %%t%u, ptr %s, align 1%s\n", kind->mem, kind->mem, n, address.text, tbaa_text(cx));
    return;
  }
  ms_strbuild_printf(out, "  %%t%u = %s", n, op);
  emit_name(cx, out, src, index);
  ms_strbuild_printf(out, " to %s\n  store %s %%t%u, ptr %s%s%s\n", kind->mem, kind->mem, n, address.text,
                     align_text(cx), tbaa_text(cx));
}

uint32_t *emit_leaf_offsets(EmitCx *cx, MirValue value) {
  MsSpan leaves = emit_value_leaves(cx, value);
  size_t bytes = 0;
  if (!ms_size_mul(leaves.len + 1, sizeof(uint32_t), &bytes)) ms_fatal(MS_FATAL_OVERFLOW, "leaf count");
  uint32_t *offsets = ms_alloc_zeroed(bytes);
  (void)mir_type_layout(cx->layouts, emit_value_type(cx, value), offsets);
  return offsets;
}

void emit_leaves_at(EmitCx *cx, MirValue value, const char *base, bool load) {
  MsSpan leaves = emit_value_leaves(cx, value);
  uint32_t *offsets = emit_leaf_offsets(cx, value);
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
    EmitAddr address = emit_address(cx, base, offsets[leaf]);
    if (load) emit_load_leaf(cx, leaves.ptr[leaf], value, leaf, address);
    else emit_store_leaf(cx, leaves.ptr[leaf], value, leaf, address);
  }
  ms_free(offsets);
}

void emit_store_value(EmitCx *cx, MirValue value, const char *base) {
  if (cx->is_opt_none != NULL && cx->is_opt_none[value]) {
    ms_strbuild_printf(cx->out, "  store i8 0, ptr %s%s\n", base, tbaa_text(cx));
    return;
  }
  char cell[24];
  MsSpan leaves = emit_value_leaves(cx, value);
  if (leaves.len >= 4 && emit_wide_address(cx, value, cell, sizeof cell)) {
    ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n", base, cell,
                       mir_type_mem(cx->layouts, emit_value_type(cx, value)).size);
    return;
  }
  emit_leaves_at(cx, value, base, false);
}

void emit_load_value(EmitCx *cx, MirValue value, const char *base) {
  if (!emit_wide_fill(cx, value, base, NULL)) emit_leaves_at(cx, value, base, true);
}

void emit_leaf_as(EmitCx *cx, MirLeaf want, MirValue value, uint32_t leaf, char *name, size_t capacity) {
  const bool address = emit_value_leaves(cx, value).ptr[leaf] == MIR_LEAF_PTR;
  MsStrBuild text = ms_strbuild_new();
  emit_name(cx, &text, value, leaf);
  const MsSpan span = ms_strbuild_span(&text);
  if (span.len >= capacity) ms_fatal(MS_FATAL_OVERFLOW, "register name");
  __builtin_memcpy(name, span.ptr, span.len);
  name[span.len] = '\0';
  ms_strbuild_free(&text);
  if (address == (want == MIR_LEAF_PTR)) return;
  const uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, address ? "  %%p%u = ptrtoint ptr %s to i64\n" : "  %%p%u = inttoptr i64 %s to ptr\n", n, name);
  emit_register_name(name, capacity, "p", n);
}

void emit_pointer(EmitCx *cx, MirValue value, char *name, size_t capacity) {
  emit_leaf_as(cx, MIR_LEAF_PTR, value, 0, name, capacity);
}

void emit_define_leaf(EmitCx *cx, MirValue res, uint32_t leaf, MirLeaf have, MsSpan source) {
  const bool address = emit_value_leaves(cx, res).ptr[leaf] == MIR_LEAF_PTR, from = have == MIR_LEAF_PTR;
  ms_strbuild_append_text(cx->out, "  ");
  emit_name(cx, cx->out, res, leaf);
  ms_strbuild_printf(cx->out, address ? (from ? " = getelementptr i8, ptr %.*s, i64 0\n" : " = inttoptr i64 %.*s to ptr\n")
                                      : (from ? " = ptrtoint ptr %.*s to i64\n" : " = or i64 %.*s, 0\n"),
                     (int)source.len, (const char *)source.ptr);
}

void emit_define_offset(EmitCx *cx, MirValue res, MirValue base, const char *offset) {
  char from[40];
  if (emit_value_leaves(cx, res).ptr[0] == MIR_LEAF_PTR) {
    emit_pointer(cx, base, from, sizeof from);
    ms_strbuild_printf(cx->out, "  %%v%u = getelementptr i8, ptr %s, i64 %s\n", res, from, offset);
  } else {
    emit_leaf_as(cx, MIR_LEAF_I64, base, 0, from, sizeof from);
    ms_strbuild_printf(cx->out, "  %%v%u = add i64 %s, %s\n", res, from, offset);
  }
}

void emit_alloc(EmitCx *cx, MirValue res, const char *bytes, char *name, size_t capacity) {
  const uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%q%u = call ptr @msrt_alloc(i64 %s)\n", n, bytes);
  emit_register_name(name, capacity, "q", n);
  if (res != MIR_NONE) emit_define_leaf(cx, res, 0, MIR_LEAF_PTR, ms_span_of_text(name));
}

void emit_copy_leaf(EmitCx *cx, MirValue dst, uint32_t out_index, MirValue src, uint32_t src_index) {
  MsStrBuild *out = cx->out;
  const MirLeaf have = emit_value_leaves(cx, src).ptr[src_index];
  const char *type = emit_leaf_type(emit_value_leaves(cx, dst).ptr[out_index]), *from = emit_leaf_type(have);
  if (mir_leaf_is_vec(have)) { /* a vector register copies as itself */
    ms_strbuild_append_text(out, "  ");
    emit_name(cx, out, dst, out_index);
    ms_strbuild_printf(out, " = bitcast %s ", type);
    emit_name(cx, out, src, src_index);
    ms_strbuild_printf(out, " to %s\n", type);
    return;
  }
  if (type[0] == 'p' || from[0] == 'p') {
    char name[40];
    emit_leaf_as(cx, have, src, src_index, name, sizeof name);
    emit_define_leaf(cx, dst, out_index, have, ms_span_of_text(name));
    return;
  }
  ms_strbuild_append_text(out, "  ");
  emit_name(cx, out, dst, out_index);
  if (type[0] != from[0] || type[1] != from[1]) {
    if (type[1] == '1') ms_strbuild_printf(out, " = icmp ne %s ", from);
    else if (from[1] == '1') ms_strbuild_append_text(out, " = zext i1 ");
    else ms_strbuild_printf(out, " = bitcast %s ", from);
    emit_name(cx, out, src, src_index);
    if (type[1] == '1') ms_strbuild_append_text(out, ", 0\n");
    else ms_strbuild_printf(out, " to %s\n", type);
    return;
  }
  ms_strbuild_printf(out, "%s%s ", type[0] == 'd' ? " = fadd " : " = or ", type);
  emit_name(cx, out, src, src_index);
  ms_strbuild_append_text(out, type[0] == 'd' ? ", -0.0\n" : (type[1] == '1' ? ", false\n" : ", 0\n"));
}

void emit_zero_leaf(EmitCx *cx, MirValue dst, uint32_t index, MirLeaf leaf) {
  const char *type = emit_leaf_type(leaf);
  ms_strbuild_append_text(cx->out, "  ");
  emit_name(cx, cx->out, dst, index);
  if (mir_leaf_is_vec(leaf)) {
    ms_strbuild_printf(cx->out, " = bitcast %s zeroinitializer to %s\n", type, type);
    return;
  }
  ms_strbuild_append_text(cx->out, type[0] == 'd'   ? " = fadd double 0.0, 0.0\n"
                                   : type[0] == 'p' ? " = getelementptr i8, ptr null, i64 0\n"
                                   : type[1] == '1' ? " = or i1 false, false\n"
                                                    : " = add i64 0, 0\n");
}

/* A load or store through an address reaches memory the program can name, never the unwinding flag. */
#define MEMORY_TBAA ", !tbaa !900009"

static const char *header_tbaa(const EmitCx *cx, const MirInst *inst, MirValue value) {
  if (inst->imm.b == 2) return ", !tbaa !900004";
  const MirTyKind kind = (MirTyKind)mir_ty_data(cx->module, emit_value_type(cx, value))->kind;
  return kind == MK_LIST || kind == MK_BYTES ? ", !tbaa !900004" : MEMORY_TBAA;
}

bool emit_memory_inst(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  char base[40], cell[24];
  switch ((MirOp)inst->op) {
  case MOP_Slot:
    if (cx->pool != NULL && inst->imm.tag != MI_INT && cx->pool[inst->res] != UINT32_MAX) emit_register_name(base, sizeof base, "cell", cx->pool[inst->res]);
    else emit_register_name(base, sizeof base, "s", inst->res);
    if (inst->imm.tag != MI_INT) {
      ms_strbuild_printf(cx->out, "  call void @llvm.memset.p0.i64(ptr %s, i8 0, i64 %u, i1 false)\n", base,
                         mir_slot_bytes(cx->layouts, inst->imm.a));
    }
    emit_define_leaf(cx, inst->res, 0, MIR_LEAF_PTR, ms_span_of_text(base));
    return true;
  case MOP_Load:
  case MOP_Take:
    emit_pointer(cx, inst->args[0], base, sizeof base);
    if (emit_wide_result(cx, inst->res, cell, sizeof cell)) {
      ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n", cell, base,
                         mir_type_mem(cx->layouts, emit_value_type(cx, inst->res)).size);
      return true;
    }
    cx->tbaa = header_tbaa(cx, inst, inst->res);
    cx->unaligned = inst->imm.b == 1;
    emit_load_value(cx, inst->res, base);
    cx->unaligned = false;
    cx->tbaa = NULL;
    return true;
  case MOP_Store:
  case MOP_Put:
    emit_pointer(cx, inst->args[0], base, sizeof base);
    if (emit_wide_address(cx, inst->args[1], cell, sizeof cell)) {
      ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n", base, cell,
                         mir_type_mem(cx->layouts, emit_value_type(cx, inst->args[1])).size);
      return true;
    }
    cx->tbaa = header_tbaa(cx, inst, inst->args[1]);
    cx->unaligned = inst->imm.b == 1;
    if (inst->op == MOP_Put && inst->imm.tag == MI_INT) {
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
    return true;
  case MOP_PtrField:
    if (cx->module->type_defs.ptr[inst->imm.a].indirect) {
      cx->why = "record behind a pointer";
      return false;
    }
    snprintf(base, sizeof base, "%u", inst->imm.c == 0 ? mir_field_offset(cx->layouts, inst->imm.a, inst->imm.b)
                                                       : mir_nested_field_offset(cx->layouts, inst->imm.a, inst->imm.b, inst->imm.c - 1));
    emit_define_offset(cx, inst->res, inst->args[0], base);
    return true;
  case MOP_PtrOf: {
    /* A parameter passed behind a pointer is read where the caller keeps it; any other value gets a copy here. */
    const MirValue value = inst->args[0];
    for (uint32_t p = 0; p < cx->func->nparams; p++) {
      if (cx->func->blocks.ptr[0].params.ptr[p].value != value || !emit_is_indirect(cx, cx->func->params[p].ty)) continue;
      emit_register_name(base, sizeof base, "in", value);
      emit_define_leaf(cx, inst->res, 0, MIR_LEAF_PTR, ms_span_of_text(base));
      return true;
    }
    emit_register_name(base, sizeof base, "po", inst->res);
    ms_strbuild_printf(cx->out, "  %s = alloca [%u x i8], align 8\n", base, mir_type_mem(cx->layouts, emit_value_type(cx, value)).size);
    emit_define_leaf(cx, inst->res, 0, MIR_LEAF_PTR, ms_span_of_text(base));
    MirValue pair[2] = {inst->res, value};
    MirInst store = *inst;
    store.op = MOP_Store; store.args = pair; store.nargs = 2; store.res = MIR_NONE; store.imm = mir_imm_none();
    return emit_memory_inst(cx, &store, handled);
  }
  case MOP_PtrAlt: {
    uint32_t offset = 0;
    bool boxed = false;
    if (!mir_alt_field_place(cx->layouts, inst->imm.a, inst->imm.b, inst->imm.c, &offset, &boxed)) {
      cx->why = "a case field with no address";
      return false;
    }
    char from[40];
    emit_pointer(cx, inst->args[0], from, sizeof from);
    if (boxed) {
      ms_strbuild_printf(cx->out, "  %%pa%u = load ptr, ptr %s\n", inst->res, from);
      snprintf(from, sizeof from, "%%pa%u", inst->res);
    }
    const bool address = emit_value_leaves(cx, inst->res).ptr[0] == MIR_LEAF_PTR;
    ms_strbuild_printf(cx->out, address ? "  %%v%u = getelementptr i8, ptr %s, i64 %u\n" : "  %%pb%u = getelementptr i8, ptr %s, i64 %u\n", inst->res, from, offset);
    if (!address) ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr %%pb%u to i64\n", inst->res, inst->res);
    return true;
  }
  default:
    *handled = false;
    return true;
  }
}

/* ---- checked, pointer, stack, and scalar operations ---- */

void emit_fault_if(EmitCx *cx, const char *condition, const char *fault, const MirValue *args, uint32_t arg_count) {
  MsStrBuild *out = cx->out;
  uint32_t n = cx->next++, exit = 0;
  const bool leaves = mir_fault_exit(cx->func, cx->cur_block, cx->cur_index, &exit);
  cx->cur_part += 1;
  ms_strbuild_printf(out, "  br i1 %s, label %%f%u, label %%", condition, n);
  emit_label(out, cx->cur_block, cx->cur_part);
  ms_strbuild_printf(out, "\nf%u:\n  call void @%s(", n, fault);
  for (uint32_t arg = 0; arg < arg_count; arg++) ms_strbuild_printf(out, "%si64 %%v%u", arg == 0 ? "" : ", ", args[arg]);
  if (leaves) ms_strbuild_printf(out, ") nomerge\n  br label %%b%u\n", emit_block_target(cx, exit));
  else ms_strbuild_append_text(out, ") nomerge\n  call void @msrt_fault_posted() noreturn\n  unreachable\n");
  emit_label(out, cx->cur_block, cx->cur_part);
  ms_strbuild_append_text(out, ":\n");
}

static const char *word_type(int64_t bytes) {
  switch (bytes) {
  case 1: return "i8";
  case 2: return "i16";
  case 4: return "i32";
  default: return "i64";
  }
}

bool emit_checked_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  static const struct { const char *intrinsic, *fault; MirOp op; } OVERFLOWS[] = {
      {"sadd", "msrt_post_int_overflow", MOP_IAddChk}, {"ssub", "msrt_post_int_overflow", MOP_ISubChk},
      {"smul", "msrt_post_int_overflow", MOP_IMulChk},
      {"uadd", "msrt_post_int_range", MOP_UAddChk},    {"usub", "msrt_post_int_range", MOP_USubChk},
      {"umul", "msrt_post_int_range", MOP_UMulChk},
  };
  for (size_t i = 0; i < MS_COUNT_OF(OVERFLOWS); i++) {
    if (OVERFLOWS[i].op == mir_key(inst)) {
      uint32_t n = cx->next++;
      ms_strbuild_printf(cx->out, "  %%x%u = call { i64, i1 } @llvm.%s.with.overflow.i64(i64 %%v%u, i64 %%v%u)\n", n, OVERFLOWS[i].intrinsic, inst->args[0], inst->args[1]);
      ms_strbuild_printf(cx->out, "  %%v%u = extractvalue { i64, i1 } %%x%u, 0\n  %%o%u = extractvalue { i64, i1 } %%x%u, 1\n", inst->res, n, n, n);
      char flag[24];
      emit_register_name(flag, sizeof flag, "o", n);
      int64_t lo = 0, hi = 0;
      emit_fault_if(cx, flag, mir_sized_result_range(cx->module, cx->func, inst, &lo, &hi) ? "msrt_post_int_range" : OVERFLOWS[i].fault, NULL, 0);
      return true;
    }
  }
  switch (mir_key(inst)) {
  case MOP_UDivChk:
  case MOP_URemChk: {
    const bool is_div = mir_key(inst) == MOP_UDivChk;
    uint32_t n = cx->next++;
    char name[24];
    ms_strbuild_printf(cx->out, "  %%z%u = icmp eq i64 %%v%u, 0\n  %%d%u = select i1 %%z%u, i64 1, i64 %%v%u\n  %%v%u = %s i64 %%v%u, %%d%u\n",
                       n, inst->args[1], n, n, inst->args[1], inst->res, is_div ? "udiv" : "urem", inst->args[0], n);
    emit_register_name(name, sizeof name, "z", n);
    emit_fault_if(cx, name, is_div ? "msrt_post_div_zero" : "msrt_post_rem_zero", NULL, 0);
    return true;
  }
  case MOP_FaultSite:
    ms_strbuild_printf(cx->out, "  %%v%u = icmp ne i1 0, 0\n", inst->res);
    return true;
  case MOP_StackNear: {
    uint32_t n = cx->next++;
    ms_strbuild_printf(cx->out,
                       "  %%f%u = call ptr @llvm.frameaddress.p0(i32 0)\n  %%sp%u = ptrtoint ptr %%f%u to i64\n"
                       "  %%so%u = call i64 asm \"\", \"=r,0\"(i64 %%sp%u) nounwind memory(none)\n  %%sm%u = and i64 %%so%u, %lld\n"
                       "  %%c%u = add i64 %%sm%u, %lld\n  %%l%up = inttoptr i64 %%c%u to ptr\n  %%l%u = load i64, ptr %%l%up\n"
                       "  %%lm%u = add i64 %%l%u, %lld\n  %%v%u = icmp ult i64 %%sp%u, %%lm%u\n",
                       n, n, n, n, n, n, n, -(long long)MS_STACK_REGION, n, n, (long long)(MS_STACK_REGION - MS_STACK_CELL_LIMIT),
                       n, n, n, n, n, n, (long long)inst->imm.i, inst->res, n, n);
    return true;
  }
  case MOP_Free:
    if (inst->imm.tag != MI_NONE) { *handled = false; return true; }
    { char block[40]; emit_pointer(cx, inst->args[0], block, sizeof block); ms_strbuild_printf(cx->out, "  call void @msrt_free(ptr %s)\n", block); }
    return true;
  case MOP_PtrAdd: {
    char by[40];
    emit_leaf_as(cx, MIR_LEAF_I64, inst->args[1], 0, by, sizeof by);
    emit_define_offset(cx, inst->res, inst->args[0], by);
    return true;
  }
  case MOP_PtrLoadU:
  case MOP_PtrStoreU: {
    const char *type = word_type(inst->imm.tag == MI_INT ? inst->imm.i : 8);
    bool word = type[1] == '6';
    char base[40];
    emit_pointer(cx, inst->args[0], base, sizeof base);
    uint32_t n = cx->next++;
    if (inst->op == MOP_PtrLoadU) {
      if (word) ms_strbuild_printf(cx->out, "  %%v%u = load %s, ptr %s" MEMORY_TBAA "\n", inst->res, emit_value_register_type(cx, inst->res), base);
      else ms_strbuild_printf(cx->out, "  %%l%u = load %s, ptr %s" MEMORY_TBAA "\n  %%v%u = zext %s %%l%u to i64\n", n, type, base, inst->res, type, n);
    } else if (word) {
      ms_strbuild_printf(cx->out, "  store %s %%v%u, ptr %s" MEMORY_TBAA "\n", emit_value_register_type(cx, inst->args[1]), inst->args[1], base);
    } else {
      ms_strbuild_printf(cx->out, "  %%t%u = trunc i64 %%v%u to %s\n  store %s %%t%u, ptr %s%s\n",
                         n, inst->args[1], type, type, n, base, type[1] == '8' && type[2] == 0 ? ", !tbaa !900002" : MEMORY_TBAA);
    }
    return true;
  }
  default:
    *handled = false;
    return true;
  }
}

static void round_to_float32(EmitCx *cx, MirValue res, const char *source) {
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%r%u = fptrunc double %s to float\n  %%v%u = fpext float %%r%u to double\n",
                     n, source, res, n);
}

static bool emit_cast(EmitCx *cx, const MirInst *inst, uint32_t n) {
  const MirValue *args = inst->args;
  switch ((MirCast)inst->imm.a) {
  case MCA_NARROW_OPT:
  case MCA_F2I_OPT: {
    MirValue src = inst->args[0];
    if (inst->imm.a == MCA_NARROW_OPT) {
      int64_t lo = 0, hi = 0;
      mir_narrow_range(cx->module, emit_value_type(cx, src), mir_ty_data(cx->module, emit_value_type(cx, inst->res))->elem, &lo, &hi);
      ms_strbuild_printf(cx->out, "  %%o%ua = icmp sge i64 %%v%u, %lld\n  %%o%ub = icmp sle i64 %%v%u, %lld\n  %%v%u = and i1 %%o%ua, %%o%ub\n",
                         n, src, (long long)lo, n, src, (long long)hi, inst->res, n, n);
      emit_copy_leaf(cx, inst->res, 1, src, 0);
    } else {
      ms_strbuild_printf(cx->out, "  %%o%ua = fcmp oge double %%v%u, -9223372036854775808.0\n  %%o%ub = fcmp olt double %%v%u, 9223372036854775808.0\n"
                                  "  %%v%u = and i1 %%o%ua, %%o%ub\n  %%v%u.1 = call i64 @llvm.fptosi.sat.i64.f64(double %%v%u)\n",
                         n, src, n, src, inst->res, n, n, inst->res, src);
    }
    return true;
  }
  case MCA_I2F:
  case MCA_U2F: {
    const char *conv = inst->imm.a == MCA_U2F ? "uitofp" : "sitofp";
    if (emit_value_leaves(cx, inst->res).ptr[0] == MIR_LEAF_F32) {
      ms_strbuild_printf(cx->out, "  %%i%u = %s i64 %%v%u to float\n  %%v%u = fpext float %%i%u to double\n",
                         n, conv, args[0], inst->res, n);
    } else {
      ms_strbuild_printf(cx->out, "  %%v%u = %s i64 %%v%u to double\n", inst->res, conv, args[0]);
    }
    return true;
  }
  case MCA_FBITS:
    if (inst->imm.i == 32) {
      ms_strbuild_printf(cx->out, "  %%i%ua = fptrunc double %%v%u to float\n  %%i%ub = bitcast float %%i%ua to i32\n  %%v%u = zext i32 %%i%ub to i64\n",
                         n, args[0], n, n, inst->res, n);
    } else {
      ms_strbuild_printf(cx->out, "  %%v%u = bitcast double %%v%u to i64\n", inst->res, args[0]);
    }
    return true;
  case MCA_BITSF:
    if (inst->imm.i == 32) {
      ms_strbuild_printf(cx->out, "  %%i%ua = trunc i64 %%v%u to i32\n  %%i%ub = bitcast i32 %%i%ua to float\n  %%v%u = fpext float %%i%ub to double\n",
                         n, args[0], n, n, inst->res, n);
    } else {
      ms_strbuild_printf(cx->out, "  %%v%u = bitcast i64 %%v%u to double\n", inst->res, args[0]);
    }
    return true;
  case MCA_B2I: ms_strbuild_printf(cx->out, "  %%v%u = zext i1 %%v%u to i64\n", inst->res, args[0]); return true;
  default: return false;
  }
}

bool emit_scalar_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  static const char *const IBIN_MNEMONICS[MIB_COUNT] = {"add", "sub", "mul", "and", "or", "xor", NULL, "sdiv", "srem"}; /* by MirIBin */
  static const char *const FBIN_MNEMONICS[MFB_COUNT] = {"fadd", "fsub", "fmul", "fdiv"}; /* by MirFBin */
  static const char *const SHIFT_MNEMONICS[MSH_COUNT] = {"shl", "ashr", "lshr", NULL, NULL}; /* by MirShift; rotates are intrinsics */
  const char *mnemonic = inst->op == MOP_IBin ? IBIN_MNEMONICS[inst->imm.a] : NULL;
  if (inst->op == MOP_FBin) mnemonic = FBIN_MNEMONICS[inst->imm.a];
  if (inst->op == MOP_Shift) mnemonic = SHIFT_MNEMONICS[inst->imm.a];
  const bool masked = inst->op == MOP_Shift;
  if (mnemonic != NULL) {
    const char *type = emit_value_register_type(cx, inst->res);
    uint32_t n = cx->next++;
    if (masked && cx->is_iconst != NULL && cx->is_iconst[inst->args[1]]) {
      ms_strbuild_printf(cx->out, "  %%v%u = %s %s %%v%u, %lld\n", inst->res, mnemonic, type, inst->args[0],
                         (long long)(cx->iconst[inst->args[1]] & 63));
    } else if (masked) {
      ms_strbuild_printf(cx->out, "  %%m%u = and %s %%v%u, 63\n  %%v%u = %s %s %%v%u, %%m%u\n", n, type,
                         inst->args[1], inst->res, mnemonic, type, inst->args[0], n);
    } else if (type[0] == 'd' && mir_is_float32(cx->layouts, emit_value_type(cx, inst->res))) {
      char src[24];
      ms_strbuild_printf(cx->out, "  %%t%u = %s double %%v%u, %%v%u\n", n, mnemonic, inst->args[0], inst->args[1]);
      emit_register_name(src, sizeof src, "t", n);
      round_to_float32(cx, inst->res, src);
    } else {
      ms_strbuild_printf(cx->out, "  %%v%u = %s %s %%v%u, %%v%u\n", inst->res, mnemonic, type, inst->args[0], inst->args[1]);
    }
    return true;
  }
  const MirValue *args = inst->args;
  uint32_t n = cx->next++;
  switch (mir_key(inst)) {
  case MOP_Shift: /* a rotate: the shifts took the binary path above */
    ms_strbuild_printf(cx->out, "  %%v%u = call i64 @llvm.%s.i64(i64 %%v%u, i64 %%v%u, i64 %%v%u)\n", inst->res,
                       inst->imm.a == MSH_ROTL ? "fshl" : "fshr", args[0], args[0], args[1]);
    return true;
  case MOP_UMulHi:
    ms_strbuild_printf(cx->out, "  %%w%ua = zext i64 %%v%u to i128\n  %%w%ub = zext i64 %%v%u to i128\n"
                                "  %%w%uc = mul i128 %%w%ua, %%w%ub\n  %%w%ud = lshr i128 %%w%uc, 64\n  %%v%u = trunc i128 %%w%ud to i64\n",
                       n, args[0], n, args[1], n, n, n, n, n, inst->res, n);
    return true;
  case MOP_Select: {
    const char *type = emit_value_register_type(cx, inst->res);
    ms_strbuild_printf(cx->out, "  %%v%u = select i1 %%v%u, %s %%v%u, %s %%v%u\n", inst->res, args[0], type, args[1], type, args[2]);
    return true;
  }
  case MOP_Not: {
    const char *type = emit_value_register_type(cx, inst->res);
    ms_strbuild_printf(cx->out, "  %%v%u = xor %s %%v%u, %s\n", inst->res, type, args[0], type[1] == '1' ? "true" : "1");
    return true;
  }
  case MOP_Cast: return emit_cast(cx, inst, n);
  case MOP_BitCount: {
    static const char *const INTRINSICS[MBC_COUNT] = {"ctlz", "cttz", "ctpop"}; /* by MirBitCount */
    ms_strbuild_printf(cx->out, "  %%v%u = call i64 @llvm.%s.i64(i64 %%v%u%s)\n", inst->res, INTRINSICS[inst->imm.a], args[0],
                       inst->imm.a == MBC_POPCNT ? "" : ", i1 false");
    return true;
  }
  case MOP_FUn: {
    if (inst->imm.a == MFU_NEG) { ms_strbuild_printf(cx->out, "  %%v%u = fneg double %%v%u\n", inst->res, args[0]); return true; }
    static const char *const FNS[MFU_COUNT] = {NULL, "sqrt", "fabs", "floor", "ceil", "trunc"}; /* by MirFUn */
    if (inst->imm.a == MFU_SQRT && mir_is_float32(cx->layouts, emit_value_type(cx, inst->res))) {
      char src[24];
      ms_strbuild_printf(cx->out, "  %%t%u = call double @llvm.sqrt.f64(double %%v%u)\n", n, args[0]);
      emit_register_name(src, sizeof src, "t", n);
      round_to_float32(cx, inst->res, src);
    } else {
      ms_strbuild_printf(cx->out, "  %%v%u = call double @llvm.%s.f64(double %%v%u)\n", inst->res, FNS[inst->imm.a], args[0]);
    }
    return true;
  }
  case MOP_Const:
    if (inst->imm.tag == MI_BOOL) {
      ms_strbuild_printf(cx->out, "  %%v%u = or i1 false, %s\n", inst->res, inst->imm.a != 0 ? "true" : "false");
      return true;
    }
    if (inst->imm.tag == MI_FLOAT) {
      ms_strbuild_printf(cx->out, "  %%v%u = bitcast i64 %lld to double\n", inst->res, (long long)inst->imm.i);
      return true;
    }
    if (inst->imm.tag == MI_NONE) return true;
    if (emit_value_leaves(cx, inst->res).ptr[0] == MIR_LEAF_PTR) { /* the verifier allows only null */
      emit_zero_leaf(cx, inst->res, 0, MIR_LEAF_PTR);
      return true;
    }
    ms_strbuild_printf(cx->out, "  %%v%u = add %s 0, %lld\n", inst->res, emit_value_register_type(cx, inst->res), (long long)inst->imm.i);
    return true;
  case MOP_ICmp:
  case MOP_FCmp: {
    static const char *const IC[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
    static const char *const FC[] = {"oeq", "une", "olt", "ole", "ogt", "oge"};
    bool flt = inst->op == MOP_FCmp;
    ms_strbuild_printf(cx->out, "  %%v%u = %s %s %s %%v%u, %%v%u\n", inst->res, flt ? "fcmp" : "icmp",
                       flt ? FC[inst->imm.a] : IC[inst->imm.a], flt ? "double" : emit_value_register_type(cx, args[0]),
                       args[0], args[1]);
    return true;
  }
  case MOP_Conv: {
    MsSpan out = emit_value_leaves(cx, inst->res);
    if (out.len == 1 && out.ptr[0] == MIR_LEAF_F32 && emit_value_leaves(cx, args[0]).ptr[0] == MIR_LEAF_F64) {
      char src[24];
      emit_register_name(src, sizeof src, "v", args[0]);
      round_to_float32(cx, inst->res, src);
    } else {
      for (uint32_t leaf = 0; leaf < out.len; leaf++) emit_copy_leaf(cx, inst->res, leaf, args[0], leaf);
    }
    return true;
  }
  case MOP_Undef:
    if (!emit_wide_zero(cx, inst->res)) {
      MsSpan leaves = emit_value_leaves(cx, inst->res);
      for (uint32_t leaf = 0; leaf < leaves.len; leaf++) emit_zero_leaf(cx, inst->res, leaf, leaves.ptr[leaf]);
    }
    return true;
  default:
    *handled = false;
    return true;
  }
}

/* ---- SIMD vector operations ---- */
/* LLVM's own tag for tracing a vector load or store is the same as any other memory access. */
#define VEC_TBAA ", !tbaa !900009"

typedef struct VecShape {
  const char *vec;  /* `<16 x i16>`: the register type */
  const char *mem;  /* the type in memory: a bool lane is a byte */
  const char *lane; /* `i16`: one lane in the register */
  uint32_t lanes;
  MirTyKind kind;   /* the lane's MIR kind: its signedness and width */
} VecShape;

static const char *lane_text(MirTyKind kind) {
  switch (kind) {
  case MK_BOOL: return "i1";
  case MK_INT8: case MK_UINT8: return "i8";
  case MK_INT16: case MK_UINT16: return "i16";
  case MK_INT32: case MK_UINT32: return "i32";
  case MK_FLOAT32: return "float";
  case MK_FLOAT: return "double";
  default: return "i64";
  }
}

static bool lane_is_float(MirTyKind kind) { return kind == MK_FLOAT32 || kind == MK_FLOAT; }
static bool lane_is_unsigned(MirTyKind kind) { return kind == MK_UINT8 || kind == MK_UINT16 || kind == MK_UINT32 || kind == MK_UINT64; }

static VecShape vec_shape(EmitCx *cx, MirTy type) {
  const MirTyData *data = mir_ty_data(cx->module, type);
  const EmitLeafKind *leaf = emit_leaf_kind(emit_leaves(cx, type).ptr[0]);
  const MirTyKind kind = (MirTyKind)mir_ty_data(cx->module, data->elem)->kind;
  return (VecShape){.vec = leaf->reg, .mem = leaf->mem, .lane = lane_text(kind), .lanes = data->id, .kind = kind};
}

/* `%v<n>` for the one register of a vector. */
static void operand(EmitCx *cx, MsStrBuild *out, MirValue value) { emit_name(cx, out, value, 0); }

static const char *const INT_CC[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
static const char *const FLOAT_CC[] = {"oeq", "une", "olt", "ole", "ogt", "oge"};

/* Min or max as the compare and select the vectorizer and the selector both know: `select (a < b), a, b`. */
static void emit_min_max(EmitCx *cx, const MirInst *inst, const VecShape *shape, const char *cc) {
  const uint32_t n = cx->next++;
  const bool fp = lane_is_float(shape->kind);
  ms_strbuild_printf(cx->out, "  %%c%u = %s %s %s ", n, fp ? "fcmp" : "icmp", cc, shape->vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_append_text(cx->out, ", ");
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_printf(cx->out, "\n  %%v%u = select <%u x i1> %%c%u, %s ", inst->res, shape->lanes, n, shape->vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_printf(cx->out, ", %s ", shape->vec);
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_append_byte(cx->out, '\n');
}

static void emit_vec_bin(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->res));
  const bool fp = lane_is_float(shape.kind);
  switch ((MirVBin)inst->imm.a) {
  case MVB_SMIN: emit_min_max(cx, inst, &shape, "slt"); return;
  case MVB_SMAX: emit_min_max(cx, inst, &shape, "sgt"); return;
  case MVB_UMIN: emit_min_max(cx, inst, &shape, "ult"); return;
  case MVB_UMAX: emit_min_max(cx, inst, &shape, "ugt"); return;
  case MVB_FMIN: emit_min_max(cx, inst, &shape, "olt"); return;
  case MVB_FMAX: emit_min_max(cx, inst, &shape, "ogt"); return;
  default: break;
  }
  static const char *const INT_OPS[MVB_COUNT] = {[MVB_ADD] = "add", [MVB_SUB] = "sub", [MVB_MUL] = "mul", [MVB_DIV] = "sdiv",
                                                 [MVB_AND] = "and", [MVB_OR] = "or", [MVB_XOR] = "xor",
                                                 [MVB_SHL] = "shl", [MVB_LSHR] = "lshr", [MVB_ASHR] = "ashr"};
  static const char *const FLOAT_OPS[MVB_COUNT] = {[MVB_ADD] = "fadd", [MVB_SUB] = "fsub", [MVB_MUL] = "fmul", [MVB_DIV] = "fdiv"};
  const char *op = fp ? FLOAT_OPS[inst->imm.a] : INT_OPS[inst->imm.a];
  ms_strbuild_printf(cx->out, "  %%v%u = %s %s ", inst->res, op != NULL ? op : "add", shape.vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_append_text(cx->out, ", ");
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_append_byte(cx->out, '\n');
}

/* One scalar register converted to the lane type: the registers hold sized integers in 64 bits and Float32 as a double. */
static void narrow_to_lane(EmitCx *cx, MirValue scalar, const VecShape *shape, char *name, size_t capacity) {
  if (shape->kind == MK_BOOL || shape->kind == MK_INT || shape->kind == MK_UINT64 || shape->kind == MK_FLOAT) {
    emit_register_name(name, capacity, "v", scalar);
    return;
  }
  const uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%s%u = %s %s %%v%u to %s\n", n, shape->kind == MK_FLOAT32 ? "fptrunc" : "trunc",
                     shape->kind == MK_FLOAT32 ? "double" : "i64", scalar, shape->lane);
  emit_register_name(name, capacity, "s", n);
}

static void emit_splat(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->res));
  char lane[24];
  narrow_to_lane(cx, inst->args[0], &shape, lane, sizeof lane);
  const uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out,
                     "  %%i%u = insertelement %s poison, %s %s, i64 0\n  %%v%u = shufflevector %s %%i%u, %s poison, <%u x i32> zeroinitializer\n",
                     n, shape.vec, shape.lane, lane, inst->res, shape.vec, n, shape.vec, shape.lanes);
}

static void emit_cmp(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->args[0]));
  const bool fp = lane_is_float(shape.kind);
  MirCc cc = (MirCc)inst->imm.a;
  if (!fp && lane_is_unsigned(shape.kind)) cc = mir_cc_unsigned(cc);
  ms_strbuild_printf(cx->out, "  %%v%u = %s %s %s ", inst->res, fp ? "fcmp" : "icmp", fp ? FLOAT_CC[cc] : INT_CC[cc], shape.vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_append_text(cx->out, ", ");
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_append_byte(cx->out, '\n');
}

static void emit_select(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->res));
  ms_strbuild_printf(cx->out, "  %%v%u = select <%u x i1> ", inst->res, shape.lanes);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_printf(cx->out, ", %s ", shape.vec);
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_printf(cx->out, ", %s ", shape.vec);
  operand(cx, cx->out, inst->args[2]);
  ms_strbuild_append_byte(cx->out, '\n');
}

static void emit_load(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->res));
  char base[40];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  if (shape.kind == MK_BOOL) {
    const uint32_t n = cx->next++;
    ms_strbuild_printf(cx->out, "  %%l%u = load %s, ptr %s, align 1" VEC_TBAA "\n  %%v%u = trunc %s %%l%u to %s\n", n, shape.mem, base,
                       inst->res, shape.mem, n, shape.vec);
    return;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = load %s, ptr %s, align 1" VEC_TBAA "\n", inst->res, shape.vec, base);
}

static void emit_store(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->args[1]));
  char base[40];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  if (shape.kind == MK_BOOL) {
    const uint32_t n = cx->next++;
    ms_strbuild_printf(cx->out, "  %%t%u = zext %s ", n, shape.vec);
    operand(cx, cx->out, inst->args[1]);
    ms_strbuild_printf(cx->out, " to %s\n  store %s %%t%u, ptr %s, align 1" VEC_TBAA "\n", shape.mem, shape.mem, n, base);
    return;
  }
  ms_strbuild_printf(cx->out, "  store %s ", shape.vec);
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_printf(cx->out, ", ptr %s, align 1" VEC_TBAA "\n", base);
}

/* One lane as a scalar register: sized integers widen to 64 bits by their sign, Float32 widens to a double. */
static void emit_lane(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->args[0]));
  const uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%e%u = extractelement %s ", n, shape.vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_printf(cx->out, ", i64 %%v%u\n", inst->args[1]);
  const bool whole = shape.kind == MK_BOOL || shape.kind == MK_INT || shape.kind == MK_UINT64 || shape.kind == MK_FLOAT;
  if (whole) {
    ms_strbuild_printf(cx->out, "  %%v%u = bitcast %s %%e%u to %s\n", inst->res, shape.lane, n, shape.lane);
    return;
  }
  const char *widen = shape.kind == MK_FLOAT32 ? "fpext" : (lane_is_unsigned(shape.kind) ? "zext" : "sext");
  ms_strbuild_printf(cx->out, "  %%v%u = %s %s %%e%u to %s\n", inst->res, widen, shape.lane, n, shape.kind == MK_FLOAT32 ? "double" : "i64");
}

/* A shuffle is one `shufflevector` over the two operands with the constant lane list `mir_vec_shuffle_source` gives. */
static void emit_shuffle(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->res));
  ms_strbuild_printf(cx->out, "  %%v%u = shufflevector %s ", inst->res, shape.vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_printf(cx->out, ", %s ", shape.vec);
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_printf(cx->out, ", <%u x i32> <", shape.lanes);
  for (uint32_t i = 0; i < shape.lanes; i++) {
    ms_strbuild_printf(cx->out, "%si32 %u", i == 0 ? "" : ", ", mir_vec_shuffle_source((MirVShuf)inst->imm.a, inst->imm.i, shape.lanes, i));
  }
  ms_strbuild_append_text(cx->out, ">\n");
}

/* Any lane: some bit of the mask is set. Every lane: all of them are. The mask: bit `i` is lane `i`. A mask of up to 64 lanes is
 * one integer. */
static void emit_reduce(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->args[0]));
  const uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%mask%u = bitcast %s ", n, shape.vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_printf(cx->out, " to i%u\n", shape.lanes);
  if (inst->imm.a == MVR_MASK) {
    if (shape.lanes == 64) ms_strbuild_printf(cx->out, "  %%v%u = add i64 %%mask%u, 0\n", inst->res, n);
    else ms_strbuild_printf(cx->out, "  %%v%u = zext i%u %%mask%u to i64\n", inst->res, shape.lanes, n);
    return;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = icmp %s i%u %%mask%u, %s\n", inst->res, inst->imm.a == MVR_ANY ? "ne" : "eq", shape.lanes, n,
                     inst->imm.a == MVR_ANY ? "0" : "-1");
}

bool emit_vector_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_VecSplat: emit_splat(cx, inst); return true;
  case MOP_VecBin: emit_vec_bin(cx, inst); return true;
  case MOP_VecCmp: emit_cmp(cx, inst); return true;
  case MOP_VecSelect: emit_select(cx, inst); return true;
  case MOP_VecLoad: emit_load(cx, inst); return true;
  case MOP_VecStore: emit_store(cx, inst); return true;
  case MOP_VecLane: emit_lane(cx, inst); return true;
  case MOP_VecShuffle: emit_shuffle(cx, inst); return true;
  case MOP_VecReduce: emit_reduce(cx, inst); return true;
  default: *handled = false; return true;
  }
}
