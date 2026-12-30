/* compiler/emit/emit_ops.c: memory, checked/faulting, raw pointer, stack check, scalar, and SIMD ops. */
#include "compiler/emit/emit_cx.h"

#include "abi/layout.h"
#include "base/fatal.h"
#include "compiler/mir/mir_analysis.h"
#include <stdio.h>

#define MEMORY_TBAA ", !tbaa !900009"

static const char *const INT_CC[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
static const char *const FLOAT_CC[] = {"oeq", "une", "olt", "ole", "ogt", "oge"};

static inline const char *tbaa_text(const EmitCx *cx) { return cx->tbaa != NULL ? cx->tbaa : ""; }
static inline const char *align_text(const EmitCx *cx) { return cx->unaligned ? ", align 1" : ""; }
static inline const char *leaf_align_text(const EmitCx *cx, MirLeaf leaf) { return mir_leaf_is_vec(leaf) ? ", align 1" : align_text(cx); }

/* ---- leaf memory helpers ---- */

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
  case EMIT_BOOL: ms_strbuild_printf(out, " = icmp ne i8 %%l%u, 0\n", n); break;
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
  uint32_t n = cx->next++;
  if (kind->widen == EMIT_VBOOL) {
    ms_strbuild_printf(out, "  %%t%u = zext %s ", n, kind->reg);
    emit_name(cx, out, src, index);
    ms_strbuild_printf(out, " to %s\n  store %s %%t%u, ptr %s, align 1%s\n", kind->mem, kind->mem, n, address.text, tbaa_text(cx));
    return;
  }
  const char *op = kind->widen == EMIT_BOOL ? "zext i1 " : (kind->widen == EMIT_FPEXT ? "fptrunc double " : "trunc i64 ");
  ms_strbuild_printf(out, "  %%t%u = %s", n, op);
  emit_name(cx, out, src, index);
  ms_strbuild_printf(out, " to %s\n  store %s %%t%u, ptr %s%s%s\n", kind->mem, kind->mem, n, address.text, align_text(cx), tbaa_text(cx));
}

/* Only projections with a known span may be removed from the count of
 * whole-value consumers. Every other use requires all incoming fields. */
void emit_mark_param_read(EmitCx *cx, const MirInst *inst, uint32_t *uses) {
  MirValue value = inst->args[0];
  bool *read = cx->param_reads[value];
  /* Inline string data needs both words, including the tag. */
  if (read == NULL || emit_value_type(cx, value) == MIR_STR) return;
  uint32_t start = 0, count = 1;
  if (inst->op == MOP_Leaf) start = mir_word_leaf((MirWord)inst->imm.a);
  else if (inst->op != MOP_TypeGet || !mir_record_field_span(cx->layouts, emit_value_type(cx, value), inst->imm.b, &start, &count)) return;
  for (uint32_t i = 0; i < count; i++) read[start + i] = true;
  uses[value]--;
}

/* Undef and inline zero-tagged unit cases already zero every result leaf.
 * Fold them into the existing stores only for a sole return use at the same
 * source location. Preserve scalar returns and the gaps between fields. */
bool emit_zero_result(EmitCx *cx, const MirBlockData *block, const uint32_t *uses) {
  if (cx->standalone || block->term.kind != MT_RET || block->insts.len == 0) return false;
  const MirValue value = block->term.value;
  const MirInst *last = &block->insts.ptr[block->insts.len - 1];
  if (value == MIR_NONE || last->res != value || uses[value] != 1) return false;
  if (!mir_const_is_undef(last) && !cx->is_opt_none[value]) return false;
  if (emit_value_leaves(cx, value).len <= 1) return false;
  const MirLoc a = last->loc, b = block->term_loc;
  return a.file == b.file && a.line == b.line && a.col == b.col && a.scope == b.scope;
}

void emit_leaves_at(EmitCx *cx, MirValue value, const char *base, EmitTransfer transfer) {
  const MirShape *shape = mir_shape(cx->layouts, emit_value_type(cx, value));
  for (uint32_t leaf = 0; leaf < shape->leaves.len; leaf++) {
    if (transfer == EMIT_LOAD && cx->param_reads != NULL && cx->param_reads[value] != NULL && !cx->param_reads[value][leaf]) continue;
    EmitAddr address = emit_address(cx, base, shape->offsets[leaf]);
    const MirLeaf kind = shape->leaves.ptr[leaf];
    const bool prev_unaligned = cx->unaligned;
    const uint32_t lsize = mir_leaf_size(kind);
    if (shape->align == 1 || (lsize > 1 && (shape->offsets[leaf] % lsize) != 0)) cx->unaligned = true;
    if (transfer == EMIT_LOAD) emit_load_leaf(cx, kind, value, leaf, address);
    else if (transfer == EMIT_STORE_ZERO)
      ms_strbuild_printf(cx->out, "  store %s zeroinitializer, ptr %s%s%s\n", emit_leaf_kind(kind)->mem, address.text,
                         leaf_align_text(cx, kind), tbaa_text(cx));
    else emit_store_leaf(cx, kind, value, leaf, address);
    cx->unaligned = prev_unaligned;
  }
}

void emit_store_value(EmitCx *cx, MirValue value, const char *base) {
  if (cx->is_opt_none != NULL && cx->is_opt_none[value]) {
    ms_strbuild_printf(cx->out, "  store i8 0, ptr %s%s\n", base, tbaa_text(cx));
    return;
  }
  emit_leaves_at(cx, value, base, EMIT_STORE);
}

static void emit_load_value(EmitCx *cx, MirValue value, const char *base) {
  emit_leaves_at(cx, value, base, EMIT_LOAD);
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

void emit_pointer(EmitCx *cx, MirValue value, char *name, size_t capacity) { emit_leaf_as(cx, MIR_LEAF_PTR, value, 0, name, capacity); }

void emit_define_leaf(EmitCx *cx, MirValue res, uint32_t leaf, MirLeaf have, MsSpan source) {
  const bool address = emit_value_leaves(cx, res).ptr[leaf] == MIR_LEAF_PTR, from = have == MIR_LEAF_PTR;
  ms_strbuild_append_text(cx->out, "  ");
  emit_name(cx, cx->out, res, leaf);
  ms_strbuild_printf(cx->out, address ? (from ? " = getelementptr i8, ptr %.*s, i64 0\n" : " = inttoptr i64 %.*s to ptr\n")
                                      : (from ? " = ptrtoint ptr %.*s to i64\n" : " = or i64 %.*s, 0\n"),
                     (int)source.len, (const char *)source.ptr);
}

static void emit_define_offset(EmitCx *cx, MirValue res, MirValue base, const char *offset) {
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
  ms_strbuild_printf(cx->out, "  %%q%u = call ptr @%s(i64 %s)\n", n, emit_builtin(cx, EMIT_ALLOC), bytes);
  emit_register_name(name, capacity, "q", n);
  if (res != MIR_NONE) emit_define_leaf(cx, res, 0, MIR_LEAF_PTR, ms_span_of_text(name));
}

void emit_copy_leaf(EmitCx *cx, MirValue dst, uint32_t out_index, MirValue src, uint32_t src_index) {
  MsStrBuild *out = cx->out;
  const MirLeaf have = emit_value_leaves(cx, src).ptr[src_index];
  const char *type = emit_leaf_type(emit_value_leaves(cx, dst).ptr[out_index]), *from = emit_leaf_type(have);
  if (mir_leaf_is_vec(have)) {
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
  if (mir_leaf_is_vec(leaf)) { ms_strbuild_printf(cx->out, " = bitcast %s zeroinitializer to %s\n", type, type); return; }
  ms_strbuild_append_text(cx->out, type[0] == 'd'   ? " = fadd double 0.0, 0.0\n"
                                   : type[0] == 'p' ? " = getelementptr i8, ptr null, i64 0\n"
                                   : type[1] == '1' ? " = or i1 false, false\n"
                                                    : " = add i64 0, 0\n");
}

typedef struct TyWalk { MirTy ty; const struct TyWalk *prev; } TyWalk;

static bool type_has_buf_header(const MirModule *m, MirTy ty, const TyWalk *prev) {
  for (const TyWalk *w = prev; w != NULL; w = w->prev) if (w->ty == ty) return false;
  const MirTyData *d = mir_ty_data(m, ty);
  switch ((MirTyKind)d->kind) {
  case MK_VOID: case MK_BOOL: case MK_INT: case MK_FLOAT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_FLOAT32: case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64: case MK_STR: case MK_PTR:
  case MK_REF: case MK_VEC: return false;
  case MK_ARRAY: { const TyWalk cur = {ty, prev}; return type_has_buf_header(m, d->elem, &cur); }
  case MK_TYPE: {
    if (d->id >= m->type_defs.len) return true;
    if (emit_is_buf_header_def(m, d->id)) return true;
    const TyWalk cur = {ty, prev};
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    for (uint32_t i = 0; i < td->nfields; i++) if (type_has_buf_header(m, td->fields[i].ty, &cur)) return true;
    return false;
  }
  case MK_ALTERNATIVE: {
    const TyWalk cur = {ty, prev};
    if (d->is_opt) return type_has_buf_header(m, d->elem, &cur);
    if (d->id >= m->alts.len) return true;
    const MirAltDef *ad = &m->alts.ptr[d->id];
    for (uint32_t c = 0; c < ad->ncases; c++)
      for (uint32_t i = 0; i < ad->cases[c].nfields; i++)
        if (type_has_buf_header(m, ad->cases[c].fields[i].ty, &cur)) return true;
    return false;
  }
  default: return true;
  }
}

static const char *header_tbaa(const EmitCx *cx, const MirInst *inst, MirValue value) {
  if (inst->imm.b == 2) return ", !tbaa !900004";
  const MirTy vty = emit_value_type(cx, value);
  const MirTyData *d = mir_ty_data(cx->module, vty);
  if (d->kind == MK_TYPE && emit_is_buf_header_def(cx->module, d->id)) return ", !tbaa !900004";
  const uint8_t pt = cx->ptr_tbaa != NULL && inst->nargs > 0 ? cx->ptr_tbaa[inst->args[0]] : 0;
  /* An unaligned SIMD transfer accesses element bytes, never a buffer header. */
  if (pt == 1 && !(inst->imm.b == 1 && d->kind == MK_VEC)) return ", !tbaa !900004";
  if ((pt == 2 || pt == 3) && !type_has_buf_header(cx->module, vty, NULL)) return ", !tbaa !900002";
  return MEMORY_TBAA;
}

bool emit_memory_inst(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  char base[40];
  switch ((MirOp)inst->op) {
  case MOP_Slot:
    emit_register_name(base, sizeof base, "s", inst->res);
    if (inst->imm.tag != MI_INT) emit_memset0(cx, base, mir_slot_bytes(cx->layouts, inst->imm.a));
    emit_define_leaf(cx, inst->res, 0, MIR_LEAF_PTR, ms_span_of_text(base));
    return true;
  case MOP_Load:
    emit_pointer(cx, inst->args[0], base, sizeof base);
    cx->tbaa = header_tbaa(cx, inst, inst->res);
    cx->unaligned = inst->imm.b == 1;
    emit_load_value(cx, inst->res, base);
    cx->unaligned = false; cx->tbaa = NULL;
    return true;
  case MOP_Store:
    emit_pointer(cx, inst->args[0], base, sizeof base);
    cx->tbaa = header_tbaa(cx, inst, inst->args[1]);
    cx->unaligned = inst->imm.b == 1;
    if (mir_store_is_put(inst) && inst->imm.tag == MI_INT) {
      const MirShape *shape = mir_shape(cx->layouts, emit_value_type(cx, inst->args[1]));
      const uint32_t leaf = (uint32_t)inst->imm.i;
      emit_store_leaf(cx, shape->leaves.ptr[leaf], inst->args[1], leaf, emit_address(cx, base, shape->offsets[leaf]));
    } else emit_store_value(cx, inst->args[1], base);
    cx->unaligned = false; cx->tbaa = NULL;
    return true;
  case MOP_PtrAdd:
  case MOP_PtrField:
    if (inst->op == MOP_PtrField && inst->imm.tag == MI_ALTFIELD) {
      uint32_t offset = 0; bool boxed = false;
      if (!mir_alt_field_place(cx->layouts, inst->imm.a, inst->imm.b, inst->imm.c, &offset, &boxed)) { cx->why = "a case field with no address"; return false; }
      char from[40];
      emit_pointer(cx, inst->args[0], from, sizeof from);
      if (boxed) { ms_strbuild_printf(cx->out, "  %%pa%u = load ptr, ptr %s\n", inst->res, from); snprintf(from, sizeof from, "%%pa%u", inst->res); }
      const bool address = emit_value_leaves(cx, inst->res).ptr[0] == MIR_LEAF_PTR;
      ms_strbuild_printf(cx->out, address ? "  %%v%u = getelementptr i8, ptr %s, i64 %u\n" : "  %%pb%u = getelementptr i8, ptr %s, i64 %u\n", inst->res, from, offset);
      if (!address) ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr %%pb%u to i64\n", inst->res, inst->res);
      return true;
    }
    if (inst->op == MOP_PtrAdd) emit_leaf_as(cx, MIR_LEAF_I64, inst->args[1], 0, base, sizeof base);
    else {
      uint32_t offset;
      if (!mir_ptr_field_offset(cx->layouts, cx->func, &inst->imm, &offset)) { cx->why = "capture out of range"; return false; }
      snprintf(base, sizeof base, "%u", offset);
    }
    emit_define_offset(cx, inst->res, inst->args[0], base);
    return true;
  case MOP_PtrOf: {
    const MirValue value = inst->args[0];
    for (uint32_t p = 0; p < cx->func->nparams; p++) {
      if (cx->func->blocks.ptr[0].params.ptr[p].value != value || !emit_is_indirect(cx, cx->func->params[p].ty)) continue;
      emit_register_name(base, sizeof base, "in", value);
      emit_define_leaf(cx, inst->res, 0, MIR_LEAF_PTR, ms_span_of_text(base));
      return true;
    }
    emit_register_name(base, sizeof base, "po", inst->res);
    emit_define_leaf(cx, inst->res, 0, MIR_LEAF_PTR, ms_span_of_text(base));
    MirValue pair[2] = {inst->res, value};
    MirInst store = *inst;
    store.op = MOP_Store; store.args = pair; store.nargs = 2; store.res = MIR_NONE; store.imm = mir_imm_none();
    return emit_memory_inst(cx, &store, handled);
  }
  default: *handled = false; return true;
  }
}

/* ---- checked, pointer, stack, and scalar operations ---- */

void emit_fault_if(EmitCx *cx, const char *condition, EmitBuiltin fault) {
  MsStrBuild *out = cx->out;
  uint32_t n = cx->next++, exit = 0;
  const bool leaves = mir_fault_exit(cx->module, cx->func, cx->cur_block, cx->cur_index, &exit);
  cx->cur_part++;
  ms_strbuild_printf(out, "  br i1 %s, label %%f%u, label %%", condition, n);
  emit_label(out, cx->cur_block, cx->cur_part);
  ms_strbuild_printf(out, ", !prof !%d\nf%u:\n  call void @%s()", EMIT_PROF_FIRST_COLD, n, emit_builtin(cx, fault));
  if (leaves) {
    ms_strbuild_append_text(out, " nomerge\n");
    emit_assume_unwinding(cx);
    ms_strbuild_printf(out, "  br label %%b%u\n", emit_block_target(cx, exit));
  } else ms_strbuild_printf(out, " nomerge\n  call void @%s() noreturn\n  unreachable\n", emit_builtin(cx, EMIT_FAULT_POSTED));
  emit_label(out, cx->cur_block, cx->cur_part);
  ms_strbuild_append_text(out, ":\n");
}

bool emit_checked_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  static const struct { const char *intrinsic; EmitBuiltin fault; MirOp op; } OVERFLOWS[] = {
      {"sadd", EMIT_POST_INT_OVERFLOW, MOP_IAddChk}, {"ssub", EMIT_POST_INT_OVERFLOW, MOP_ISubChk},
      {"smul", EMIT_POST_INT_OVERFLOW, MOP_IMulChk}, {"uadd", EMIT_POST_INT_RANGE, MOP_UAddChk},
      {"usub", EMIT_POST_INT_RANGE, MOP_USubChk},    {"umul", EMIT_POST_INT_RANGE, MOP_UMulChk},
  };
  for (size_t i = 0; i < MS_COUNT_OF(OVERFLOWS); i++) {
    if (OVERFLOWS[i].op != mir_key(inst)) continue;
    uint32_t n = cx->next++;
    ms_strbuild_printf(cx->out, "  %%x%u = call { i64, i1 } @llvm.%s.with.overflow.i64(i64 %%v%u, i64 %%v%u)\n"
                                "  %%v%u = extractvalue { i64, i1 } %%x%u, 0\n  %%o%u = extractvalue { i64, i1 } %%x%u, 1\n",
                       n, OVERFLOWS[i].intrinsic, inst->args[0], inst->args[1], inst->res, n, n, n);
    char flag[24];
    emit_register_name(flag, sizeof flag, "o", n);
    int64_t lo = 0, hi = 0;
    emit_fault_if(cx, flag, mir_sized_result_range(cx->module, cx->func, inst, &lo, &hi) ? EMIT_POST_INT_RANGE : OVERFLOWS[i].fault);
    return true;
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
    emit_fault_if(cx, name, is_div ? EMIT_POST_DIV_ZERO : EMIT_POST_REM_ZERO);
    return true;
  }
  case MOP_FaultSite: ms_strbuild_printf(cx->out, "  %%v%u = icmp ne i1 0, 0\n", inst->res); return true;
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
  default: *handled = false; return true;
  }
}

static void round_to_float32(EmitCx *cx, MirValue res, const char *source) {
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%r%u = fptrunc double %s to float\n  %%v%u = fpext float %%r%u to double\n", n, source, res, n);
}

static bool emit_cast(EmitCx *cx, const MirInst *inst, uint32_t n) {
  const MirValue *args = inst->args;
  switch ((MirCast)inst->imm.a) {
  case MCA_NARROW_OPT: {
    int64_t lo = 0, hi = 0;
    mir_narrow_range(cx->module, emit_value_type(cx, args[0]), mir_ty_data(cx->module, emit_value_type(cx, inst->res))->elem, &lo, &hi);
    ms_strbuild_printf(cx->out, "  %%o%ua = icmp sge i64 %%v%u, %lld\n  %%o%ub = icmp sle i64 %%v%u, %lld\n  %%v%u = and i1 %%o%ua, %%o%ub\n",
                       n, args[0], (long long)lo, n, args[0], (long long)hi, inst->res, n, n);
    emit_copy_leaf(cx, inst->res, 1, args[0], 0);
    return true;
  }
  case MCA_F2I_OPT:
    ms_strbuild_printf(cx->out, "  %%o%ua = fcmp oge double %%v%u, -9223372036854775808.0\n  %%o%ub = fcmp olt double %%v%u, 9223372036854775808.0\n"
                                "  %%v%u = and i1 %%o%ua, %%o%ub\n  %%v%u.1 = call i64 @llvm.fptosi.sat.i64.f64(double %%v%u)\n",
                       n, args[0], n, args[0], inst->res, n, n, inst->res, args[0]);
    return true;
  case MCA_I2F:
  case MCA_U2F: {
    const char *conv = inst->imm.a == MCA_U2F ? "uitofp" : "sitofp";
    if (emit_value_leaves(cx, inst->res).ptr[0] == MIR_LEAF_F32)
      ms_strbuild_printf(cx->out, "  %%i%u = %s i64 %%v%u to float\n  %%v%u = fpext float %%i%u to double\n", n, conv, args[0], inst->res, n);
    else ms_strbuild_printf(cx->out, "  %%v%u = %s i64 %%v%u to double\n", inst->res, conv, args[0]);
    return true;
  }
  case MCA_FBITS:
    if (inst->imm.i == 32)
      ms_strbuild_printf(cx->out, "  %%i%ua = fptrunc double %%v%u to float\n  %%i%ub = bitcast float %%i%ua to i32\n  %%v%u = zext i32 %%i%ub to i64\n",
                         n, args[0], n, n, inst->res, n);
    else ms_strbuild_printf(cx->out, "  %%v%u = bitcast double %%v%u to i64\n", inst->res, args[0]);
    return true;
  case MCA_BITSF:
    if (inst->imm.i == 32)
      ms_strbuild_printf(cx->out, "  %%i%ua = trunc i64 %%v%u to i32\n  %%i%ub = bitcast i32 %%i%ua to float\n  %%v%u = fpext float %%i%ub to double\n",
                         n, args[0], n, n, inst->res, n);
    else ms_strbuild_printf(cx->out, "  %%v%u = bitcast i64 %%v%u to double\n", inst->res, args[0]);
    return true;
  case MCA_B2I: ms_strbuild_printf(cx->out, "  %%v%u = zext i1 %%v%u to i64\n", inst->res, args[0]); return true;
  default: return false;
  }
}

bool emit_scalar_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  static const char *const INT_OP[MB_COUNT] = {"add", "sub", "mul", "and", "or", "xor", "sdiv", "srem",
                                              [MB_SHL] = "shl", [MB_LSHR] = "lshr", [MB_ASHR] = "ashr"};
  static const char *const FLOAT_OP[MB_COUNT] = {[MB_ADD] = "fadd", [MB_SUB] = "fsub", [MB_MUL] = "fmul", [MB_FDIV] = "fdiv"};
  const char *mn = inst->op == MOP_Bin ? (mir_operand_is_float(cx->module, cx->func, inst) ? FLOAT_OP : INT_OP)[inst->imm.a] : NULL;
  if (mn != NULL) {
    const char *type = emit_value_register_type(cx, inst->res);
    uint32_t n = cx->next++;
    const bool shift = emit_scalar_shift(cx, inst);
    if (shift && cx->is_iconst != NULL && cx->is_iconst[inst->args[1]])
      ms_strbuild_printf(cx->out, "  %%v%u = %s %s %%v%u, %lld\n", inst->res, mn, type, inst->args[0], (long long)(cx->iconst[inst->args[1]] & 63));
    else if (shift)
      ms_strbuild_printf(cx->out, "  %%m%u = and %s %%v%u, 63\n  %%v%u = %s %s %%v%u, %%m%u\n", n, type, inst->args[1], inst->res, mn, type, inst->args[0], n);
    else if (type[0] == 'd' && mir_is_float32(cx->layouts, emit_value_type(cx, inst->res))) {
      char src[24];
      ms_strbuild_printf(cx->out, "  %%t%u = %s double %%v%u, %%v%u\n", n, mn, inst->args[0], inst->args[1]);
      emit_register_name(src, sizeof src, "t", n);
      round_to_float32(cx, inst->res, src);
    } else ms_strbuild_printf(cx->out, "  %%v%u = %s %s %%v%u, %%v%u\n", inst->res, mn, type, inst->args[0], inst->args[1]);
    return true;
  }
  const MirValue *args = inst->args;
  uint32_t n = cx->next++;
  switch (mir_key(inst)) {
  case MOP_Bin: {
    if (inst->imm.a == MB_ROTL || inst->imm.a == MB_ROTR) {
      ms_strbuild_printf(cx->out, "  %%v%u = call i64 @llvm.%s.i64(i64 %%v%u, i64 %%v%u, i64 %%v%u)\n", inst->res,
                         inst->imm.a == MB_ROTL ? "fshl" : "fshr", args[0], args[0], args[1]);
      return true;
    }
    /* Only vector min and max require a compare and select. */
    static const char *const CC[MB_COUNT] = {[MB_SMIN] = "slt", [MB_SMAX] = "sgt", [MB_UMIN] = "ult",
                                             [MB_UMAX] = "ugt", [MB_FMIN] = "olt", [MB_FMAX] = "ogt"};
    const MirTyData *vec = mir_ty_data(cx->module, emit_value_type(cx, inst->res));
    const char *type = emit_value_register_type(cx, inst->res);
    const uint32_t cmp = cx->next++;
    ms_strbuild_printf(cx->out, "  %%c%u = %s %s %s %%v%u, %%v%u\n", cmp, mir_operand_is_float(cx->module, cx->func, inst) ? "fcmp" : "icmp",
                       CC[inst->imm.a], type, args[0], args[1]);
    ms_strbuild_printf(cx->out, "  %%v%u = select <%u x i1> %%c%u, %s %%v%u, %s %%v%u\n", inst->res, vec->id, cmp, type, args[0], type, args[1]);
    return true;
  }
  case MOP_Select: {
    const char *type = emit_value_register_type(cx, inst->res);
    ms_strbuild_printf(cx->out, "  %%v%u = select %s %%v%u, %s %%v%u, %s %%v%u\n",
                       inst->res, emit_value_register_type(cx, args[0]), args[0], type, args[1], type, args[2]);
    return true;
  }
  case MOP_Unary: {
    if (inst->imm.a == MU_NOT) {
      const char *type = emit_value_register_type(cx, inst->res);
      ms_strbuild_printf(cx->out, "  %%v%u = xor %s %%v%u, %s\n", inst->res, type, args[0], type[1] == '1' ? "true" : "1");
      return true;
    }
    if (inst->imm.a == MU_NEG) { ms_strbuild_printf(cx->out, "  %%v%u = fneg double %%v%u\n", inst->res, args[0]); return true; }
    static const char *const INTR[MU_COUNT] = {NULL, "sqrt.f64", "fabs.f64", "floor.f64", "ceil.f64", "trunc.f64", "ctlz.i64", "cttz.i64", "ctpop.i64"};
    const char *type = emit_value_register_type(cx, inst->res);
    const bool round = inst->imm.a == MU_SQRT && mir_is_float32(cx->layouts, emit_value_type(cx, inst->res));
    const bool defined_zero = inst->imm.a == MU_CLZ || inst->imm.a == MU_CTZ;
    ms_strbuild_printf(cx->out, "  %%%s%u = call %s @llvm.%s(%s %%v%u%s)\n", round ? "t" : "v", round ? n : inst->res,
                       type, INTR[inst->imm.a], type, args[0], defined_zero ? ", i1 false" : "");
    if (round) {
      char src[24];
      emit_register_name(src, sizeof src, "t", n);
      round_to_float32(cx, inst->res, src);
    }
    return true;
  }
  case MOP_Const:
    if (mir_lit_str(inst) || mir_lit_bytes(inst) || mir_lit_view(inst)) { *handled = false; return true; }
    if (mir_const_is_undef(inst)) {
      MsSpan leaves = emit_value_leaves(cx, inst->res);
      for (uint32_t leaf = 0; leaf < leaves.len; leaf++) emit_zero_leaf(cx, inst->res, leaf, leaves.ptr[leaf]);
      return true;
    }
    if (inst->imm.tag == MI_BOOL) { ms_strbuild_printf(cx->out, "  %%v%u = or i1 false, %s\n", inst->res, inst->imm.a != 0 ? "true" : "false"); return true; }
    if (inst->imm.tag == MI_FLOAT) { ms_strbuild_printf(cx->out, "  %%v%u = bitcast i64 %lld to double\n", inst->res, (long long)inst->imm.i); return true; }
    if (inst->imm.tag == MI_NONE) return true;
    if (emit_value_leaves(cx, inst->res).ptr[0] == MIR_LEAF_PTR) { emit_zero_leaf(cx, inst->res, 0, MIR_LEAF_PTR); return true; }
    ms_strbuild_printf(cx->out, "  %%v%u = add %s 0, %lld\n", inst->res, emit_value_register_type(cx, inst->res), (long long)inst->imm.i);
    return true;
  case MOP_Cmp: {
    const bool flt = mir_operand_is_float(cx->module, cx->func, inst);
    ms_strbuild_printf(cx->out, "  %%v%u = %s %s %s %%v%u, %%v%u\n", inst->res, flt ? "fcmp" : "icmp",
                       flt ? FLOAT_CC[inst->imm.a] : INT_CC[inst->imm.a], emit_value_register_type(cx, args[0]), args[0], args[1]);
    return true;
  }
  case MOP_Conv: {
    if (mir_conv_alt_plain(inst) || mir_conv_alt_borrow(inst)) { *handled = false; return true; }
    if (inst->imm.tag == MI_KIND) return emit_cast(cx, inst, n);
    MsSpan out = emit_value_leaves(cx, inst->res);
    if (out.len == 1 && out.ptr[0] == MIR_LEAF_F32 && emit_value_leaves(cx, args[0]).ptr[0] == MIR_LEAF_F64) {
      char src[24];
      emit_register_name(src, sizeof src, "v", args[0]);
      round_to_float32(cx, inst->res, src);
    } else for (uint32_t leaf = 0; leaf < out.len; leaf++) emit_copy_leaf(cx, inst->res, leaf, args[0], leaf);
    return true;
  }
  default: *handled = false; return true;
  }
}

/* ---- SIMD vector operations ---- */

typedef struct VecShape { const char *vec, *lane; uint32_t lanes; MirTyKind kind; } VecShape;

static bool lane_is_unsigned(MirTyKind k) { return k == MK_UINT8 || k == MK_UINT16 || k == MK_UINT32 || k == MK_UINT64; }
static bool lane_is_whole(MirTyKind k) { return k == MK_BOOL || k == MK_INT || k == MK_UINT64 || k == MK_FLOAT; }

static VecShape vec_shape(EmitCx *cx, MirTy type) {
  const MirTyData *data = mir_ty_data(cx->module, type);
  const EmitLeafKind *leaf = emit_leaf_kind(emit_leaves(cx, type).ptr[0]);
  const MirTyKind k = (MirTyKind)mir_ty_data(cx->module, data->elem)->kind;
  const char *lane = k == MK_BOOL ? "i1" : (k == MK_INT8 || k == MK_UINT8) ? "i8" : (k == MK_INT16 || k == MK_UINT16) ? "i16"
                   : (k == MK_INT32 || k == MK_UINT32) ? "i32" : k == MK_FLOAT32 ? "float" : k == MK_FLOAT ? "double" : "i64";
  return (VecShape){leaf->reg, lane, data->id, k};
}

bool emit_vector_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  if (inst->op != MOP_Vec) { *handled = false; return true; }
  const MirVec kind = (MirVec)inst->imm.a;
  const bool arg_is_vec = kind == MV_LANE || kind == MV_ANY || kind == MV_ALL || kind == MV_MASK;
  const VecShape s = vec_shape(cx, emit_value_type(cx, arg_is_vec ? inst->args[0] : inst->res));
  char buf[40];
  switch (kind) {
  case MV_SPLAT: {
    if (lane_is_whole(s.kind)) emit_register_name(buf, sizeof buf, "v", inst->args[0]);
    else {
      uint32_t m = cx->next++;
      ms_strbuild_printf(cx->out, "  %%s%u = %s %s %%v%u to %s\n", m, s.kind == MK_FLOAT32 ? "fptrunc" : "trunc",
                         s.kind == MK_FLOAT32 ? "double" : "i64", inst->args[0], s.lane);
      emit_register_name(buf, sizeof buf, "s", m);
    }
    const uint32_t n = cx->next++;
    ms_strbuild_printf(cx->out, "  %%i%u = insertelement %s poison, %s %s, i64 0\n  %%v%u = shufflevector %s %%i%u, %s poison, <%u x i32> zeroinitializer\n",
                       n, s.vec, s.lane, buf, inst->res, s.vec, n, s.vec, s.lanes);
    return true;
  }
  case MV_LANE: {
    const uint32_t n = cx->next++;
    ms_strbuild_printf(cx->out, "  %%e%u = extractelement %s ", n, s.vec);
    emit_name(cx, cx->out, inst->args[0], 0);
    ms_strbuild_printf(cx->out, ", i64 %%v%u\n", inst->args[1]);
    if (lane_is_whole(s.kind)) ms_strbuild_printf(cx->out, "  %%v%u = bitcast %s %%e%u to %s\n", inst->res, s.lane, n, s.lane);
    else ms_strbuild_printf(cx->out, "  %%v%u = %s %s %%e%u to %s\n", inst->res,
                            s.kind == MK_FLOAT32 ? "fpext" : (lane_is_unsigned(s.kind) ? "zext" : "sext"),
                            s.lane, n, s.kind == MK_FLOAT32 ? "double" : "i64");
    return true;
  }
  case MV_ROT: case MV_ZIP_LO: case MV_ZIP_HI: case MV_EVEN: case MV_ODD: case MV_REVERSE:
    ms_strbuild_printf(cx->out, "  %%v%u = shufflevector %s ", inst->res, s.vec);
    emit_name(cx, cx->out, inst->args[0], 0);
    ms_strbuild_printf(cx->out, ", %s ", s.vec);
    emit_name(cx, cx->out, inst->args[1], 0);
    ms_strbuild_printf(cx->out, ", <%u x i32> <", s.lanes);
    for (uint32_t i = 0; i < s.lanes; i++)
      ms_strbuild_printf(cx->out, "%si32 %u", i == 0 ? "" : ", ", mir_vec_shuffle_source(kind, inst->imm.i, s.lanes, i));
    ms_strbuild_append_text(cx->out, ">\n");
    return true;
  case MV_ANY: case MV_ALL: case MV_MASK: {
    const uint32_t n = cx->next++;
    ms_strbuild_printf(cx->out, "  %%mask%u = bitcast %s ", n, s.vec);
    emit_name(cx, cx->out, inst->args[0], 0);
    ms_strbuild_printf(cx->out, " to i%u\n", s.lanes);
    if (kind == MV_MASK) {
      if (s.lanes == 64) ms_strbuild_printf(cx->out, "  %%v%u = add i64 %%mask%u, 0\n", inst->res, n);
      else ms_strbuild_printf(cx->out, "  %%v%u = zext i%u %%mask%u to i64\n", inst->res, s.lanes, n);
    } else ms_strbuild_printf(cx->out, "  %%v%u = icmp %s i%u %%mask%u, %s\n", inst->res,
                              kind == MV_ANY ? "ne" : "eq", s.lanes, n, kind == MV_ANY ? "0" : "-1");
    return true;
  }
  default: *handled = false; return true;
  }
}
