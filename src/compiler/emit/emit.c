#include "compiler/emit/emit_cx.h"

#include "base/fatal.h"
#include "base/file.h"
#include "compiler/llvm/llvm_inproc.h"
#include "compiler/mir/mir_analysis.h"
#include <stdio.h>

typedef struct EmitHints {
  MsArena arena;
  uint8_t *purity;
} EmitHints;

/* ---- leaves, value names, symbols, labels ---- */

static const EmitLeafKind LEAF_KINDS[MIR_LEAF_COUNT] = {
    [MIR_LEAF_I64] = {"i64", "i64", EMIT_SAME},     [MIR_LEAF_F64] = {"double", "double", EMIT_SAME},
    [MIR_LEAF_I8] = {"i1", "i8", EMIT_BOOL},        [MIR_LEAF_N8] = {"i64", "i8", EMIT_SEXT},
    [MIR_LEAF_N16] = {"i64", "i16", EMIT_SEXT},     [MIR_LEAF_N32] = {"i64", "i32", EMIT_SEXT},
    [MIR_LEAF_U8] = {"i64", "i8", EMIT_ZEXT},       [MIR_LEAF_U16] = {"i64", "i16", EMIT_ZEXT},
    [MIR_LEAF_U32] = {"i64", "i32", EMIT_ZEXT},     [MIR_LEAF_F32] = {"double", "float", EMIT_FPEXT},
    [MIR_LEAF_PTR] = {"ptr", "ptr", EMIT_SAME},
};

/* A vector leaf is its LLVM vector type in a register and in memory; a bool lane is an i1 in a register and a byte in memory. */
#define VEC_LANES(K, REG, MEM, W) \
  [(K) * 8 + 1] = {"<2 x " REG ">", "<2 x " MEM ">", W},   [(K) * 8 + 2] = {"<4 x " REG ">", "<4 x " MEM ">", W}, \
  [(K) * 8 + 3] = {"<8 x " REG ">", "<8 x " MEM ">", W},   [(K) * 8 + 4] = {"<16 x " REG ">", "<16 x " MEM ">", W}, \
  [(K) * 8 + 5] = {"<32 x " REG ">", "<32 x " MEM ">", W}, [(K) * 8 + 6] = {"<64 x " REG ">", "<64 x " MEM ">", W}
static const EmitLeafKind VEC_KINDS[MIR_LEAF_COUNT - MIR_LEAF_VEC] = {
    VEC_LANES(MIR_LANE_BOOL, "i1", "i8", EMIT_VBOOL), VEC_LANES(MIR_LANE_I8, "i8", "i8", EMIT_SAME),
    VEC_LANES(MIR_LANE_I16, "i16", "i16", EMIT_SAME), VEC_LANES(MIR_LANE_I32, "i32", "i32", EMIT_SAME),
    VEC_LANES(MIR_LANE_I64, "i64", "i64", EMIT_SAME), VEC_LANES(MIR_LANE_F32, "float", "float", EMIT_SAME),
    VEC_LANES(MIR_LANE_F64, "double", "double", EMIT_SAME)};

const EmitLeafKind *emit_leaf_kind(MirLeaf leaf) {
  if (mir_leaf_is_vec(leaf)) return &VEC_KINDS[leaf - MIR_LEAF_VEC];
  return &LEAF_KINDS[leaf < MIR_LEAF_COUNT ? leaf : MIR_LEAF_I64];
}
const char *emit_leaf_type(MirLeaf leaf) { return emit_leaf_kind(leaf)->reg; }

const char *emit_value_register_type(EmitCx *cx, MirValue value) {
  MsSpan leaves = emit_value_leaves(cx, value);
  return leaves.len == 1 ? emit_leaf_type(leaves.ptr[0]) : "i64";
}

void emit_name(const EmitCx *cx, MsStrBuild *out, MirValue value, uint32_t leaf) {
  if (emit_wide_name(cx->wide, out, value, leaf)) return;
  ms_strbuild_printf(out, leaf == 0 ? "%%v%u" : "%%v%u.%u", value, leaf);
}

/* A single-leaf value (an index, a count, a flag) is always a register `%vN`. Anything wider or held in a cell has no
 * such register, so naming it here is a compiler bug: stop instead of emitting IR that reads the wrong thing. */
void emit_scalar_name(EmitCx *cx, MsStrBuild *out, MirValue value) {
  if (emit_value_leaves(cx, value).len != 1 || emit_wide_held(cx, value)) {
    ms_fatal(MS_FATAL_INVARIANT, "emit_scalar_name on a value with no single register");
  }
  ms_strbuild_printf(out, "%%v%u", value);
}

void emit_append_escaped(MsStrBuild *out, MsSpan text) {
  for (size_t i = 0; i < text.len; i++) {
    uint8_t byte = text.ptr[i];
    if (byte >= 0x20 && byte < 0x7f && byte != '"' && byte != '\\') {
      const size_t run = i;
      while (i + 1 < text.len && text.ptr[i + 1] >= 0x20 && text.ptr[i + 1] < 0x7f &&
             text.ptr[i + 1] != '"' && text.ptr[i + 1] != '\\') {
        i++;
      }
      ms_strbuild_append(out, ms_span_of(text.ptr + run, i + 1 - run));
      continue;
    }
    ms_strbuild_append_byte(out, '\\');
    if (byte < 16) ms_strbuild_append_byte(out, '0');
    ms_strbuild_append_u64_radix(out, byte, 16);
  }
}

void emit_symbol(MsStrBuild *out, MsSpan name) {
  ms_strbuild_append_text(out, "@\"");
  emit_append_escaped(out, name);
  ms_strbuild_append_byte(out, '"');
}

void emit_function_symbol(const EmitCx *cx, uint32_t id) {
  emit_symbol(cx->out, ms_names_span(&cx->module->names, cx->module->funcs.ptr[id].name));
}

void emit_label(MsStrBuild *out, uint32_t block, uint32_t part) {
  ms_strbuild_printf(out, part == 0 ? "b%u" : "b%u.%u", block, part);
}

void emit_text_name(char *out, size_t cap, const char *prefix, uint32_t n, const char *suffix, uint32_t second) {
  if (second != MIR_NONE) snprintf(out, cap, "%%%s%u%s%u", prefix, n, suffix != NULL ? suffix : "", second);
  else snprintf(out, cap, "%%%s%u%s", prefix, n, suffix != NULL ? suffix : "");
}

void emit_register_name(char *out, size_t cap, const char *prefix, uint32_t n) {
  snprintf(out, cap, "%%%s%u", prefix, n);
}

/* ---- static data ---- */

static void write_ref(const EmitCx *cx, MirRef ref) {
  if (ref.kind == MREF_DATA) emit_symbol(cx->out, cx->data->syms.ptr[ref.index].name);
  else if (ref.kind == MREF_FUNC) emit_function_symbol(cx, ref.index);
  else emit_symbol(cx->out, ref.runtime);
}

static bool write_ptr_word(EmitCx *cx, MirValue res, MirRef ref, const char *err) {
  if (ref.kind == MREF_RUNTIME && ref.runtime.len == 0) {
    cx->why = err;
    return false;
  }
  MsStrBuild *out = cx->out, symbol = ms_strbuild_new();
  cx->out = &symbol;
  write_ref(cx, ref);
  cx->out = out;
  emit_define_leaf(cx, res, 0, MIR_LEAF_PTR, ms_strbuild_span(&symbol));
  ms_strbuild_free(&symbol);
  return true;
}

bool emit_data_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  if (inst->op == MOP_TypeDesc) {
    if (cx->data == NULL) { cx->why = "no static data"; return false; }
    return write_ptr_word(cx, inst->res, mir_data_desc(cx->data, (MirTy)inst->imm.a),
                          "typedesc of a type the data table did not see");
  }
  if (inst->op == MOP_Shape) {
    const MirRef ref = cx->data != NULL ? mir_data_shape(cx->data, (MirTy)inst->imm.a) : (MirRef){.kind = MREF_RUNTIME};
    return write_ptr_word(cx, inst->res, ref, "shape of a type the data table did not see");
  }
  if (mir_lit_str(inst)) {
    bool is_static = false;
    uint64_t lo = 0, hi = 0;
    uint32_t id = inst->imm.a;
    mir_str_lit_words(ms_names_span(&cx->module->strings, id), &is_static, &lo, &hi);
    if (!is_static) {
      ms_strbuild_printf(cx->out, "  %%v%u = add i64 %lld, 0\n", inst->res, (long long)lo);
    } else if (cx->data == NULL || cx->data->strings.ptr[id] == MIR_NONE) {
      cx->why = "str without static data";
      return false;
    } else {
      write_ptr_word(cx, inst->res, (MirRef){MREF_DATA, cx->data->strings.ptr[id], ms_span_of(NULL, 0)}, NULL);
    }
    ms_strbuild_printf(cx->out, "  %%v%u.1 = add i64 %lld, 0\n", inst->res, (long long)hi);
    return true;
  }
  *handled = false;
  return true;
}

static const char *const RUNTIME_DESCS[] = {"msrt_desc_int", "msrt_desc_float", "msrt_desc_float32",
                                            "msrt_desc_bool", "msrt_desc_string", "msrt_desc_bytes"};

static bool is_runtime_desc(MsSpan name) {
  for (size_t i = 0; i < MS_COUNT_OF(RUNTIME_DESCS); i++) {
    if (ms_span_equal(name, ms_span_of_text(RUNTIME_DESCS[i]))) return true;
  }
  return false;
}

static bool runtime_seen(const MirData *data, uint32_t sym, uint32_t reloc, MsSpan name) {
  for (uint32_t i = 0; i <= sym; i++) {
    uint32_t end = i < sym ? data->syms.ptr[i].nrelocs : reloc;
    for (uint32_t at = 0; at < end; at++) {
      MirRef other = data->syms.ptr[i].relocs[at].to;
      if (other.kind == MREF_RUNTIME && ms_span_equal(other.runtime, name)) return true;
    }
  }
  return false;
}

static void write_words(const EmitCx *cx, const MirDataSym *sym) {
  if (sym->bytes.len == 0 && sym->nrelocs == 0) {
    ms_strbuild_printf(cx->out, "[%u x i8] zeroinitializer", sym->size);
  } else {
    uint32_t words = (sym->size + 7) / 8;
    ms_strbuild_printf(cx->out, "[%u x i64] [", words);
    for (uint32_t w = 0; w < words; w++) {
      const MirReloc *reloc = NULL;
      for (uint32_t r = 0; r < sym->nrelocs; r++) {
        if (sym->relocs[r].offset == w * 8) reloc = &sym->relocs[r];
      }
      ms_strbuild_printf(cx->out, "%si64 ", w == 0 ? "" : ", ");
      if (reloc != NULL) {
        ms_strbuild_append_text(cx->out, "ptrtoint (ptr ");
        write_ref(cx, reloc->to);
        ms_strbuild_append_text(cx->out, " to i64)");
      } else {
        uint64_t val = 0;
        for (uint32_t b = 0; b < 8 && w * 8 + b < sym->size && w * 8 + b < sym->bytes.len; b++) {
          val |= (uint64_t)sym->bytes.ptr[w * 8 + b] << (8 * b);
        }
        ms_strbuild_printf(cx->out, "%lld", (long long)val);
      }
    }
    ms_strbuild_append_byte(cx->out, ']');
  }
}

void emit_define_data(EmitCx *cx, bool define) {
  const MirData *data = cx->data;
  if (data == NULL) return;
  for (size_t i = 0; i < MS_COUNT_OF(RUNTIME_DESCS); i++) {
    emit_symbol(cx->out, ms_span_of_text(RUNTIME_DESCS[i]));
    ms_strbuild_append_text(cx->out, " = external global i8\n");
  }
  if (cx->cgu != NULL && !define) {
    for (uint32_t i = 0; i < cx->cgu->nref_data; i++) {
      const MirDataSym *sym = &data->syms.ptr[cx->cgu->ref_data[i]];
      bool only_funcs = !sym->writable && sym->nrelocs > 0;
      for (uint32_t r = 0; only_funcs && r < sym->nrelocs; r++) only_funcs = sym->relocs[r].to.kind == MREF_FUNC;
      emit_symbol(cx->out, sym->name);
      if (only_funcs) {
        ms_strbuild_append_text(cx->out, " = available_externally hidden constant ");
        write_words(cx, sym);
        ms_strbuild_printf(cx->out, ", align %u\n", sym->align);
      } else {
        ms_strbuild_printf(cx->out, " = external hidden %s [%u x i8], align %u\n", sym->writable ? "global" : "constant",
                           sym->size, sym->align);
      }
    }
    return;
  }
  for (uint32_t sym = 0; sym < data->syms.len; sym++) {
    for (uint32_t r = 0; r < data->syms.ptr[sym].nrelocs; r++) {
      MirRef ref = data->syms.ptr[sym].relocs[r].to;
      if (ref.kind == MREF_RUNTIME && !is_runtime_desc(ref.runtime) && !runtime_seen(data, sym, r, ref.runtime)) {
        emit_symbol(cx->out, ref.runtime);
        ms_strbuild_append_text(cx->out, " = external global i8\n");
      }
    }
  }
  for (uint32_t i = 0; i < data->syms.len; i++) {
    const MirDataSym *sym = &data->syms.ptr[i];
    emit_symbol(cx->out, sym->name);
    if (!define) {
      ms_strbuild_printf(cx->out, " = external hidden %s [%u x i8], align %u\n", sym->writable ? "global" : "constant",
                         sym->size, sym->align);
      continue;
    }
    ms_strbuild_printf(cx->out, " = hidden %s ", sym->writable ? "global" : "constant");
    write_words(cx, sym);
    ms_strbuild_printf(cx->out, ", align %u\n", sym->align);
  }
}

/* ---- C entry, purity hint, declarations ---- */

void emit_entry_main(const MirModule *module, bool tables, MsStrBuild *out) {
  if (module->entry == MIR_NONE) return;
  ms_strbuild_printf(out,
                     "%sdeclare i32 @msrt_start(ptr, ptr, i32, ptr)\n\n"
                     "define i32 @main(i32 %%argc, ptr %%argv) {\n"
                     "  %%r = call i32 @msrt_start(ptr @\"" MIR_ENTRY_SYMBOL "\", ptr %s, i32 %%argc, ptr %%argv)\n"
                     "  ret i32 %%r\n}\n",
                     tables ? "@ms_tables = external global i8\n" : "", tables ? "@ms_tables" : "null");
}

static bool acyclic_from(const MirFunc *func, uint8_t *color, MirBlock block) {
  if (color[block] != 0) return color[block] == 2;
  color[block] = 1;
  const MirTerm *term = &func->blocks.ptr[block].term;
  for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
    if (!acyclic_from(func, color, mir_term_target_const(term, k)->block)) return false;
  }
  color[block] = 2;
  return true;
}

static bool emit_hint_pure(EmitCx *cx, EmitHints *hints, uint32_t index) {
  if (hints->purity[index] != 0) return hints->purity[index] == 2;
  hints->purity[index] = 1;
  const MirFunc *func = &cx->module->funcs.ptr[index];
  if (func->blocks.len == 0) {
    hints->purity[index] = 3;
    return false;
  }
  bool pure = emit_leaves(cx, func->ret).len <= 1;
  for (uint32_t p = 0; pure && p < func->nparams; p++) pure = !emit_is_indirect(cx, func->params[p].ty);
  for (uint32_t b = 0; pure && b < func->blocks.len; b++) {
    const MirBlockData *blk = &func->blocks.ptr[b];
    if (blk->term.kind != MT_BR && blk->term.kind != MT_CONDBR && blk->term.kind != MT_SWITCH && blk->term.kind != MT_RET) {
      pure = false;
      break;
    }
    for (uint32_t i = 0; pure && i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      pure = mir_call_fn(inst) ? emit_hint_pure(cx, hints, inst->imm.a)
                                  : mir_op_info[inst->op].effects == 0 && !mir_op_is_call((MirOp)inst->op);
    }
  }
  if (pure) {
    uint8_t *color = MS_ARENA_NEW_ARRAY(&hints->arena, uint8_t, func->blocks.len ? func->blocks.len : 1);
    pure = acyclic_from(func, color, 0);
  }
  hints->purity[index] = pure ? 2 : 3;
  return pure;
}

static bool has_extern(const EmitCx *cx, const char *name) {
  MsSpan wanted = ms_span_of_text(name);
  const uint32_t n = cx->cgu != NULL ? cx->cgu->nref_externs : (uint32_t)cx->module->externs.len;
  for (uint32_t i = 0; i < n; i++) {
    const uint32_t idx = cx->cgu != NULL ? cx->cgu->ref_externs[i] : i;
    if (ms_span_equal(ms_names_span(&cx->module->names, cx->module->externs.ptr[idx].name), wanted)) return true;
  }
  return false;
}

static const char *leaf_register_type(EmitCx *cx, const MirExtern *def, MirLeaf leaf) {
  return leaf == MIR_LEAF_F32 && emit_extern_is_c(cx, def) ? "float" : emit_leaf_type(leaf);
}

bool emit_extern_param_types(EmitCx *cx, const MirExtern *def, uint32_t count, MsStrBuild *out) {
  bool first = true;
  for (uint32_t p = 0; p < count; p++) {
    MirTy pty = def->params[p].ty;
    if (pty == MIR_PTR || !emit_rt_direct(cx, pty)) {
      /* A borrowed value goes by the address of the caller's copy, which the callee only reads and does not keep, so
       * the copy stays valid across calls and LLVM can build it once outside a loop. */
      const char *borrowed = pty != MIR_PTR && !def->c_abi && def->params[p].mode == MM_BORROW ? " nocapture readonly" : "";
      ms_strbuild_printf(out, "%sptr%s", first ? "" : ", ", borrowed);
      first = false;
      continue;
    }
    MsSpan leaves = emit_leaves(cx, pty);
    if (def->c_abi && leaves.len == 1) {
      ms_strbuild_printf(out, "%s%s", first ? "" : ", ", emit_c_scalar_param_type(leaves.ptr[0]));
      first = false;
      continue;
    }
    for (uint32_t l = 0; l < leaves.len; l++) {
      ms_strbuild_printf(out, "%s%s", first ? "" : ", ", leaf_register_type(cx, def, leaves.ptr[l]));
      first = false;
    }
  }
  return first;
}

static void declare_extern(EmitCx *cx, const MirExtern *def) {
  if (def->indirect || emit_c_declare(cx, def)) return;
  MsStrBuild *out = cx->out;
  MsSpan result = emit_leaves(cx, def->ret);
  bool direct = emit_rt_direct(cx, def->ret);
  const bool option = emit_rt_scalar_option(cx, def->ret);
  const char *type = option ? "i8"
                            : (direct && result.len == 1
                                   ? (def->c_abi ? emit_leaf_kind(result.ptr[0])->mem : leaf_register_type(cx, def, result.ptr[0]))
                                   : "void");
  ms_strbuild_printf(out, "declare %s ", type);
  emit_symbol(out, ms_names_span(&cx->module->names, def->name));
  ms_strbuild_append_byte(out, '(');
  bool first = emit_extern_param_types(cx, def, def->variadic ? def->nfixed : def->nparams, out);
  if (!direct || option) ms_strbuild_printf(out, "%sptr", first ? "" : ", ");
  if (def->variadic) ms_strbuild_printf(out, "%s...", first ? "" : ", ");
  ms_strbuild_printf(out, ")%s%s\n", def->role == MR_POSTS_FAULT ? " cold nounwind" : "",
                     def->noreturn ? " noreturn" : "");
}

static const char INTRINSICS[] =
    "declare i64 @llvm.fptosi.sat.i64.f64(double)\n"
    "declare ptr @llvm.frameaddress.p0(i32)\n"
    "declare void @llvm.assume(i1)\n"
    "declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)\n"
    "declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1)\n"
    "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)\n"
    "declare void @llvm.dbg.value(metadata, metadata, metadata)\n"
    "declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture)\n"
    "declare void @llvm.lifetime.end.p0(i64 immarg, ptr nocapture)\n"
    "declare { i64, i1 } @llvm.sadd.with.overflow.i64(i64, i64)\n"
    "declare { i64, i1 } @llvm.ssub.with.overflow.i64(i64, i64)\n"
    "declare { i64, i1 } @llvm.smul.with.overflow.i64(i64, i64)\n"
    "declare { i64, i1 } @llvm.uadd.with.overflow.i64(i64, i64)\n"
    "declare { i64, i1 } @llvm.usub.with.overflow.i64(i64, i64)\n"
    "declare { i64, i1 } @llvm.umul.with.overflow.i64(i64, i64)\n"
    "declare i64 @llvm.fshl.i64(i64, i64, i64)\n"
    "declare i64 @llvm.fshr.i64(i64, i64, i64)\n"
    "declare i64 @llvm.ctlz.i64(i64, i1)\n"
    "declare i64 @llvm.cttz.i64(i64, i1)\n"
    "declare i64 @llvm.ctpop.i64(i64)\n"
    "declare double @llvm.sqrt.f64(double)\n"
    "declare double @llvm.fabs.f64(double)\n"
    "declare double @llvm.floor.f64(double)\n"
    "declare double @llvm.ceil.f64(double)\n"
    "declare double @llvm.trunc.f64(double)\n";

static void emit_declarations(EmitCx *cx) {
  const MirModule *m = cx->module;
  const uint32_t n = cx->cgu != NULL ? cx->cgu->nref_externs : (uint32_t)m->externs.len;
  for (uint32_t i = 0; i < n; i++) {
    const uint32_t idx = cx->cgu != NULL ? cx->cgu->ref_externs[i] : i;
    const MirExtern *def = &m->externs.ptr[idx];
    bool listed = false;
    for (uint32_t j = 0; j < i && !listed; j++) {
      listed = m->externs.ptr[cx->cgu != NULL ? cx->cgu->ref_externs[j] : j].name == def->name;
    }
    if (!listed) declare_extern(cx, def);
  }
  static const struct { const char *name, *decl; } BUILTINS[] = {
      {"msrt_alloc", "declare ptr @msrt_alloc(i64)\n"},
      {"msrt_realloc", "declare i64 @msrt_realloc(i64, i64)\n"},
      {"msrt_free", "declare void @msrt_free(ptr)\n"},
      {"msrt_string_free", "declare void @msrt_string_free(ptr)\n"},
      {"msrt_post_int_overflow", "declare void @msrt_post_int_overflow() cold nounwind\n"},
      {"msrt_post_int_range", "declare void @msrt_post_int_range() cold nounwind\n"},
      {"msrt_post_div_zero", "declare void @msrt_post_div_zero() cold nounwind\n"},
      {"msrt_post_rem_zero", "declare void @msrt_post_rem_zero() cold nounwind\n"},
      {"msrt_post_div_overflow", "declare void @msrt_post_div_overflow(i64, i64) cold nounwind\n"},
      {"msrt_post_index", "declare void @msrt_post_index(i64, i64) cold nounwind\n"},
      {"msrt_fault_posted", "declare void @msrt_fault_posted() cold noreturn nounwind\n"},
  };
  for (size_t i = 0; i < MS_COUNT_OF(BUILTINS); i++) {
    if (!has_extern(cx, BUILTINS[i].name)) ms_strbuild_append_text(cx->out, BUILTINS[i].decl);
  }
  ms_strbuild_append_text(cx->out, INTRINSICS);
}

/* ---- LLVM in-process object generation ---- */

static void wrap_assembly(MsSpan triple, MsSpan text, MsStrBuild *ir) {
  ms_strbuild_append_text(ir, "target triple = \"");
  ms_strbuild_append(ir, triple);
  ms_strbuild_append_text(ir, "\"\n");
  for (size_t start = 0; start < text.len;) {
    size_t end = start;
    while (end < text.len && text.ptr[end] != '\n') end++;
    ms_strbuild_append_text(ir, "module asm \"");
    emit_append_escaped(ir, ms_span_of(text.ptr + start, end - start));
    ms_strbuild_append_text(ir, "\"\n");
    start = end + 1;
  }
}

void link_discard(ObjectCode *code) {
  LlvmBuffer buffer = {.data = code->data, .size = code->size, .handle = code->handle,
                       .scopes = code->scopes, .nscopes = code->nscopes};
  llvm_buffer_free(&buffer);
  *code = (ObjectCode){0};
}

static bool write_object(MsSpan object, const LlvmBuffer *buffer, MsStrBuild *why) {
  return ms_file_write(object, ms_span_of((const uint8_t *)buffer->data, buffer->size)) ||
         (ms_strbuild_append_text(why, "cannot write the object"), false);
}

bool link_generate(const ObjectOptions *options, MsSpan ir, MsSpan object, ObjectCode *code, MsStrBuild *why) {
  *code = (ObjectCode){0};
  MsSpan triple = emit_host_triple();
  if (triple.len == 0) {
    ms_strbuild_append_text(why, "native builds are not supported on this host");
    return false;
  }
  LlvmSettings settings = {.library = options->llvm, .triple = triple, .cpu = options->cpu, .features = options->features,
                           .pipeline = !options->speed ? NULL : "default<O3>",
                           .vectorize = options->vectorize, .verify = options->verify,
                           .codegen_level = options->speed ? 3 : 0, .assembly = options->tables != NULL,
                           .scope_base = options->tables != NULL ? options->tables->nscopes : 0};
  LlvmBuffer first = {0};
  const bool ok = llvm_compile(&settings, ir, &first, why);
  *code = (ObjectCode){.data = first.data, .size = first.size, .handle = first.handle,
                       .scopes = first.scopes, .nscopes = first.nscopes};
  return ok && options->tables == NULL ? write_object(object, &first, why) : ok;
}

bool link_finish(const ObjectOptions *options, MsSpan object, ObjectCode *code, MsStrBuild *why) {
  bool ok = true;
  if (options->tables != NULL) {
    MsSpan triple = emit_host_triple();
    MsArena arena = ms_arena_new();
    MsStrBuild text = ms_strbuild_new(), wrapped = ms_strbuild_new();
    ok = link_asm_tables_cgu(&arena, options->module, options->cgu, options->tables,
                             code->scopes, code->nscopes, ms_span_of((const uint8_t *)code->data, code->size), &text, why);
    LlvmBuffer second = {0};
    if (ok) {
      wrap_assembly(triple, ms_strbuild_span(&text), &wrapped);
      LlvmSettings plain = {.library = options->llvm, .triple = triple, .cpu = options->cpu, .features = options->features,
                            .codegen_level = options->speed ? 3 : 0};
      ok = llvm_compile(&plain, ms_strbuild_span(&wrapped), &second, why) && write_object(object, &second, why);
    }
    llvm_buffer_free(&second);
    ms_strbuild_free(&wrapped);
    ms_strbuild_free(&text);
    ms_arena_free(&arena);
  }
  link_discard(code);
  return ok;
}

bool link_emit_tables_set(MsSpan llvm, const MsSpan *table_symbols, uint32_t count, MsSpan object, MsStrBuild *why) {
  const MsSpan triple = emit_host_triple();
  if (triple.len == 0) {
    ms_strbuild_append_text(why, "native builds are not supported on this host");
    return false;
  }
  MsStrBuild asm_text = ms_strbuild_new(), wrapped = ms_strbuild_new();
  link_asm_tables_set(table_symbols, count, &asm_text);
  wrap_assembly(triple, ms_strbuild_span(&asm_text), &wrapped);
  LlvmSettings plain = {.library = llvm, .triple = triple, .codegen_level = 0, .fast_codegen = true};
  LlvmBuffer buf = {0};
  const bool ok = llvm_compile(&plain, ms_strbuild_span(&wrapped), &buf, why) && write_object(object, &buf, why);
  llvm_buffer_free(&buf);
  ms_strbuild_free(&wrapped);
  ms_strbuild_free(&asm_text);
  return ok;
}

/* ---- module drivers ---- */

#if defined(__x86_64__) || defined(_M_X64)
#define EMIT_ARCH "x86_64"
#elif defined(__aarch64__) || defined(_M_ARM64)
#define EMIT_ARCH "aarch64"
#endif

#if defined(EMIT_ARCH) && defined(__linux__)
#define EMIT_TRIPLE EMIT_ARCH "-unknown-linux-gnu"
#elif defined(EMIT_ARCH) && defined(__APPLE__)
#define EMIT_TRIPLE EMIT_ARCH "-apple-darwin"
#elif defined(EMIT_ARCH) && defined(_WIN32)
#define EMIT_TRIPLE EMIT_ARCH "-w64-windows-gnu"
#endif

#define EMIT_TBAA_ROOT 900000
#define EMIT_TBAA_SCALAR 900001
#define EMIT_TBAA_SCALAR_TAG 900002
#define EMIT_TBAA_HEADER 900003
#define EMIT_TBAA_HEADER_TAG 900004
#define EMIT_TBAA_MEMORY 900008
#define EMIT_TBAA_FLAG 900010

static void write_tbaa(MsStrBuild *out) {
  ms_strbuild_printf(out,
                     "!%d = !{!\"ms.tbaa\"}\n!%d = !{!\"ms.scalar-elem\", !%d, i64 0}\n!%d = !{!%d, !%d, i64 0}\n"
                     "!%d = !{!\"ms.list-header\", !%d, i64 0}\n!%d = !{!%d, !%d, i64 0}\n!%d = !{}\n"
                     "!%d = !{!\"branch_weights\", i32 1, i32 64}\n!%d = !{!\"branch_weights\", i32 64, i32 1}\n"
                     "!%d = !{!\"ms.memory\", !%d, i64 0}\n!%d = !{!%d, !%d, i64 0}\n"
                     "!%d = !{!\"ms.unwinding\", !%d, i64 0}\n!%d = !{!%d, !%d, i64 0}\n",
                     EMIT_TBAA_ROOT, EMIT_TBAA_SCALAR, EMIT_TBAA_MEMORY, EMIT_TBAA_SCALAR_TAG, EMIT_TBAA_SCALAR,
                     EMIT_TBAA_SCALAR, EMIT_TBAA_HEADER, EMIT_TBAA_MEMORY, EMIT_TBAA_HEADER_TAG, EMIT_TBAA_HEADER,
                     EMIT_TBAA_HEADER, EMIT_METADATA_EMPTY, EMIT_PROF_FIRST_COLD, EMIT_PROF_SECOND_COLD,
                     EMIT_TBAA_MEMORY, EMIT_TBAA_ROOT, EMIT_TBAA_MEMORY_TAG, EMIT_TBAA_MEMORY, EMIT_TBAA_MEMORY,
                     EMIT_TBAA_FLAG, EMIT_TBAA_ROOT, EMIT_TBAA_FLAG_TAG, EMIT_TBAA_FLAG, EMIT_TBAA_FLAG);
}

static MsSpan file_basename(MsSpan name) {
  for (size_t at = name.len; at > 0; at--) {
    if (name.ptr[at - 1] == '/' || name.ptr[at - 1] == '\\') return ms_span_of(name.ptr + at, name.len - at);
  }
  return name;
}

static MsSpan source_name(const MirModule *module) {
  for (uint32_t i = 0; i < module->funcs.len; i++) {
    uint32_t file = module->funcs.ptr[i].loc.file;
    if (file < module->files.len) return file_basename(module->files.ptr[file]);
  }
  return ms_span_of_text("ms");
}

bool emit_host_windows(void) {
#ifdef _WIN32
  return true;
#else
  return false;
#endif
}

MsSpan emit_host_triple(void) {
#ifdef EMIT_TRIPLE
  return ms_span_of_text(EMIT_TRIPLE);
#else
  return ms_span_of(NULL, 0);
#endif
}

static bool emit_unit(const MirModule *module, const MirData *data, const MirCgu *cgu, bool multi,
                      const EmitOptions *options, MsStrBuild *out, MsStrBuild *why) {
#ifdef EMIT_TRIPLE
  ms_strbuild_printf(out, "target triple = \"%s\"\n", EMIT_TRIPLE);
#endif
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  EmitCx cx = {.module = module, .out = out, .layouts = &layouts, .data = data, .cgu = multi ? cgu : NULL,
               .multi = multi, .wide_leaves = options->wide_leaves, .poison_slots = options->poison_slots};
  const uint32_t count = cgu != NULL ? cgu->nfuncs : (uint32_t)module->funcs.len;
  uint32_t total_scopes = 0, scope_base = 0;
  for (uint32_t i = 0; i < count; i++) {
    total_scopes += (uint32_t)module->funcs.ptr[cgu != NULL ? cgu->funcs[i] : i].scopes.len;
  }
  const uint32_t navail = cgu != NULL && multi ? cgu->navail_funcs : 0;
  for (uint32_t i = 0; i < navail; i++) total_scopes += (uint32_t)module->funcs.ptr[cgu->avail_funcs[i]].scopes.len;
  EmitDebug debug;
  if (options->places) {
    emit_debug_init(&debug);
    cx.debug = &debug;
  }
  EmitHints hints = {.arena = ms_arena_new()};
  hints.purity = MS_ARENA_NEW_ARRAY(&hints.arena, uint8_t, module->funcs.len);
  cx.parks = mir_parking_funcs(&hints.arena, module);
  bool ok = true;
  for (uint32_t i = 0; i < count; i++) {
    const uint32_t gfi = cgu != NULL ? cgu->funcs[i] : i;
    cx.func = &module->funcs.ptr[gfi];
    cx.why = NULL;
    cx.next = cx.body_line = 0;
    cx.scope_base = scope_base;
    cx.body_scope = total_scopes + i + 1;
    cx.pure = emit_hint_pure(&cx, &hints, gfi);
    scope_base += (uint32_t)cx.func->scopes.len;
    if (emit_function(&cx, gfi)) continue;
    ms_strbuild_append(why, ms_names_span(&module->names, cx.func->name));
    ms_strbuild_printf(why, ": %s\n", cx.why != NULL ? cx.why : "unsupported");
    ok = false;
  }
  cx.avail = true;
  for (uint32_t i = 0; ok && i < navail; i++) {
    const uint32_t gfi = cgu->avail_funcs[i];
    cx.func = &module->funcs.ptr[gfi];
    cx.why = NULL;
    cx.next = cx.body_line = 0;
    cx.scope_base = scope_base;
    cx.body_scope = total_scopes + cgu->nfuncs + i + 1;
    cx.pure = emit_hint_pure(&cx, &hints, gfi);
    scope_base += (uint32_t)cx.func->scopes.len;
    if (emit_function(&cx, gfi)) continue;
    ms_strbuild_append(why, ms_names_span(&module->names, cx.func->name));
    ms_strbuild_printf(why, ": %s\n", cx.why != NULL ? cx.why : "unsupported");
    ok = false;
  }
  cx.avail = false;
  cx.func = NULL;
  if (ok && cgu != NULL && multi) {
    for (uint32_t ri = 0; ri < cgu->nref_funcs; ri++) {
      const uint32_t gfi = cgu->ref_funcs[ri];
      cx.pure = emit_hint_pure(&cx, &hints, gfi);
      emit_function_decl(&cx, gfi);
    }
  }
  ms_arena_free(&hints.arena);
  if (cgu == NULL || ok) {
    emit_define_data(&cx, cgu == NULL || cgu->defines_data);
    emit_declarations(&cx);
    write_tbaa(cx.out);
    if (options->places) {
      MsSpan src = cgu != NULL && multi
                       ? (cgu->nfiles > 0 ? file_basename(cgu->files[0])
                                          : (cgu->tag.len > 0 ? cgu->tag : ms_span_of_text("ms")))
                       : source_name(module);
      emit_debug_finish(&cx, src);
    }
    if (cgu != NULL && cgu->defines_main) emit_entry_main(module, options->places, out);
  }
  mir_layouts_free(&layouts);
  if (options->places) emit_debug_free(&debug);
  return ok;
}

bool emit_module(const MirModule *module, const MirData *data, const EmitOptions *options, MsStrBuild *out, MsStrBuild *why) {
  return emit_unit(module, data, NULL, false, options, out, why);
}

bool emit_cgu(const MirModule *module, const MirData *data, const MirCgu *cgu, bool multi, const EmitOptions *options,
              MsStrBuild *out, MsStrBuild *why) {
  return emit_unit(module, data, cgu, multi, options, out, why);
}

enum { SPLIT_MIR_INST_THRESHOLD = 900 };

bool emit_should_split_llvm(const MirModule *module, const EmitOptions *options) {
  if (options->units == 1) return false;
  if (options->units >= 2 && options->unit_bytes == 0) return true;
  size_t insts = 0;
  for (size_t fi = 0; fi < module->funcs.len; fi++) {
    const MirFunc *fn = &module->funcs.ptr[fi];
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      insts += fn->blocks.ptr[bi].insts.len;
      if (insts >= SPLIT_MIR_INST_THRESHOLD) return true;
    }
  }
  return false;
}

void emit_compute_purity(const MirModule *module, uint32_t wide_leaves, uint8_t *out_pure) {
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  EmitCx cx = {.module = module, .layouts = &layouts, .wide_leaves = wide_leaves};
  EmitHints hints = {.arena = ms_arena_new()};
  hints.purity = MS_ARENA_NEW_ARRAY(&hints.arena, uint8_t, module->funcs.len);
  for (uint32_t fi = 0; fi < module->funcs.len; fi++) out_pure[fi] = emit_hint_pure(&cx, &hints, fi) ? 1 : 0;
  ms_arena_free(&hints.arena);
  mir_layouts_free(&layouts);
}

MsSpan emit_module_source_name(const MirModule *module) { return source_name(module); }
