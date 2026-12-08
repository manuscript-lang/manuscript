#include "compiler/emit/emit_cx.h"

#include "compiler/mir/mir_analysis.h"
#include "base/file.h"
#include "compiler/llvm/llvm_inproc.h"

typedef struct EmitHints {
  MsArena arena;
  uint8_t *purity; /* per function: 0 unvisited, 1 on the path (recursion: not pure), 2 pure, 3 not */
} EmitHints;

static bool emit_hint_pure(EmitCx *cx, EmitHints *hints, uint32_t index);


/* Whether function `index` is a scalar function whose result depends on its arguments alone: no memory, no
 * fault, no loop, and only such callees, so it always returns. LLVM cannot see that across a unit boundary,
 * and a call of it may then be merged or dropped. */

/* Owns the program's C `main`. */


void emit_entry_main(const MirModule *module, bool tables, MsStrBuild *out) {
  if (module->entry == MIR_NONE) {
    return;
  }
  ms_strbuild_printf(out,
                     "%sdeclare i32 @msrt_start(ptr, ptr, i32, ptr)\n\n"
                     "define i32 @main(i32 %%argc, ptr %%argv) {\n"
                     "  %%r = call i32 @msrt_start(ptr @\"" MIR_ENTRY_SYMBOL "\", ptr %s, i32 %%argc, ptr %%argv)\n"
                     "  ret i32 %%r\n}\n",
                     tables ? "@ms_tables = external global i8\n" : "", tables ? "@ms_tables" : "null");
}

/* Owns the purity hint. */


static void emit_hints_init(EmitHints *hints, const MirModule *module) {
  size_t count = module->funcs.len;
  hints->arena = ms_arena_new();
  hints->purity = MS_ARENA_NEW_ARRAY(&hints->arena, uint8_t, count);
}

static void emit_hints_free(EmitHints *hints) {
  ms_arena_free(&hints->arena);
}

/* Whether every block reachable from `block` leads on without a cycle. `color`: 0 new, 1 on the path, 2 done. */
static bool acyclic_from(const MirFunc *func, uint8_t *color, MirBlock block) {
  if (color[block] != 0) {
    return color[block] == 2;
  }
  color[block] = 1;
  const MirTerm *term = &func->blocks.ptr[block].term;
  for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
    if (!acyclic_from(func, color, mir_term_target_const(term, k)->block)) {
      return false;
    }
  }
  color[block] = 2;
  return true;
}

static bool pure_block(EmitCx *cx, EmitHints *hints, const MirBlockData *block) {
  if (block->term.kind != MT_BR && block->term.kind != MT_CONDBR && block->term.kind != MT_SWITCH &&
      block->term.kind != MT_RET) {
    return false;
  }
  for (uint32_t index = 0; index < block->insts.len; index++) {
    const MirInst *inst = &block->insts.ptr[index];
    bool pure = inst->op == MOP_Call ? emit_hint_pure(cx, hints, inst->imm.a)
                                     : mir_op_info[inst->op].effects == 0 && !mir_op_is_call((MirOp)inst->op);
    if (!pure) {
      return false;
    }
  }
  return true;
}

static bool emit_hint_pure(EmitCx *cx, EmitHints *hints, uint32_t index) {
  if (hints->purity[index] != 0) {
    return hints->purity[index] == 2;
  }
  hints->purity[index] = 1;
  const MirFunc *func = &cx->module->funcs.ptr[index];
  if (func->blocks.len == 0) {
    hints->purity[index] = 3;
    return false;
  }
  bool pure = emit_leaves(cx, func->ret).len <= 1;
  for (uint32_t param = 0; pure && param < func->nparams; param++) {
    pure = !emit_is_indirect(cx, func->params[param].ty);
  }
  for (uint32_t block = 0; pure && block < func->blocks.len; block++) {
    pure = pure_block(cx, hints, &func->blocks.ptr[block]);
  }
  if (pure) {
    uint8_t *color = MS_ARENA_NEW_ARRAY(&hints->arena, uint8_t, func->blocks.len ? func->blocks.len : 1);
    pure = acyclic_from(func, color, 0);
  }
  hints->purity[index] = pure ? 2 : 3;
  return pure;
}

/* Owns the declarations at the end of a module: the runtime functions it lists, the allocator and fault
 * functions the emitter calls itself, and the LLVM intrinsics. */

/* The extern the module (or active CGU) declares as `name`, or MIR_NONE. */
static uint32_t extern_named(const EmitCx *cx, const char *name) {
  MsSpan wanted = ms_span_of_text(name);
  if (cx->cgu != NULL) {
    for (uint32_t i = 0; i < cx->cgu->nref_externs; i++) {
      const uint32_t index = cx->cgu->ref_externs[i];
      if (ms_span_equal(ms_names_span(&cx->module->names, cx->module->externs.ptr[index].name), wanted)) {
        return index;
      }
    }
    return MIR_NONE;
  }
  for (uint32_t index = 0; index < cx->module->externs.len; index++) {
    if (ms_span_equal(ms_names_span(&cx->module->names, cx->module->externs.ptr[index].name), wanted)) {
      return index;
    }
  }
  return MIR_NONE;
}

/* The allocator functions the emitter calls itself (closure objects, `free`), declared with the same
 * word-sized signatures as every runtime function unless the module lists them. */
static void declare_heap(const EmitCx *cx) {
  static const struct {
    const char *name;
    const char *declaration;
  } heap[] = {
      {"msrt_alloc", "declare i64 @msrt_alloc(i64)\n"},
      {"msrt_realloc", "declare i64 @msrt_realloc(i64, i64)\n"},
      {"msrt_free", "declare void @msrt_free(ptr)\n"},
      {"msrt_string_free", "declare void @msrt_string_free(ptr)\n"},
  };
  for (size_t index = 0; index < MS_COUNT_OF(heap); index++) {
    if (extern_named(cx, heap[index].name) == MIR_NONE) {
      ms_strbuild_append_text(cx->out, heap[index].declaration);
    }
  }
}

static const char *leaf_register_type(EmitCx *cx, const MirExtern *def, MirLeaf leaf) {
  return leaf == MIR_LEAF_F32 && emit_extern_is_c(cx, def) ? "float" : emit_leaf_type(leaf);
}

/* Appends the LLVM types of the first `count` parameters of runtime function `def`, comma separated; true when none. */
bool emit_extern_param_types(EmitCx *cx, const MirExtern *def, uint32_t count, MsStrBuild *out) {
  bool first = true;
  for (uint32_t param = 0; param < count; param++) {
    MirTy param_type = def->params[param].ty;
    if (param_type == MIR_PTR || !emit_rt_direct(cx, param_type)) {
      ms_strbuild_printf(out, "%sptr", first ? "" : ", ");
      first = false;
      continue;
    }
    MsSpan leaves = emit_leaves(cx, param_type);
    if (def->c_abi && leaves.len == 1) {
      ms_strbuild_printf(out, "%s%s", first ? "" : ", ", emit_c_scalar_param_type(leaves.ptr[0]));
      first = false;
      continue;
    }
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      ms_strbuild_printf(out, "%s%s", first ? "" : ", ", leaf_register_type(cx, def, leaves.ptr[leaf]));
      first = false;
    }
  }
  return first;
}

/* One `declare` for the runtime function `def`, in the signature `call_runtime` calls it with. A function that
 * never returns says so, so the code after a call of it is unreachable. */
static void declare_extern(EmitCx *cx, const MirExtern *def) {
  if (def->indirect) { /* a call through a `CFn` has no symbol: it calls an address */
    return;
  }
  if (emit_c_declare(cx, def)) {
    return;
  }
  MsStrBuild *out = cx->out;
  MsSpan result = emit_leaves(cx, def->ret);
  bool direct = emit_rt_direct(cx, def->ret);
  const bool option = emit_rt_scalar_option(cx, def->ret);
  const char *type = option ? "i8"
                            : (direct && result.len == 1
                                   ? (def->c_abi ? emit_leaf_kind(result.ptr[0])->mem
                                                 : leaf_register_type(cx, def, result.ptr[0]))
                                   : "void");
  ms_strbuild_printf(out, "declare %s ", type);
  emit_symbol(out, ms_names_span(&cx->module->names, def->name));
  ms_strbuild_append_byte(out, '(');
  const uint32_t declared = def->variadic ? def->nfixed : def->nparams;
  bool first = emit_extern_param_types(cx, def, declared, out);
  if (!direct || option) {
    ms_strbuild_printf(out, "%sptr", first ? "" : ", ");
  }
  if (def->variadic) {
    ms_strbuild_printf(out, "%s...", first ? "" : ", ");
  }
  ms_strbuild_printf(out, ")%s%s\n", def->role == MR_POSTS_FAULT ? " cold nounwind" : "",
                     def->noreturn ? " noreturn" : "");
}

static void declare_externs(EmitCx *cx) {
  const MirModule *module = cx->module;
  if (cx->cgu != NULL) {
    for (uint32_t i = 0; i < cx->cgu->nref_externs; i++) {
      const uint32_t index = cx->cgu->ref_externs[i];
      const MirExtern *def = &module->externs.ptr[index];
      bool listed = false;
      for (uint32_t earlier = 0; earlier < i && !listed; earlier++) {
        listed = module->externs.ptr[cx->cgu->ref_externs[earlier]].name == def->name;
      }
      if (!listed) {
        declare_extern(cx, def);
      }
    }
    return;
  }
  for (uint32_t index = 0; index < module->externs.len; index++) {
    const MirExtern *def = &module->externs.ptr[index];
    bool listed = false; /* the module keeps one entry per signature, so a name may be listed twice */
    for (uint32_t earlier = 0; earlier < index && !listed; earlier++) {
      listed = module->externs.ptr[earlier].name == def->name;
    }
    if (!listed) {
      declare_extern(cx, def);
    }
  }
}

/* The fault functions the emitter calls itself, unless the module lists one (then `declare_externs` did). */
static void declare_faults(const EmitCx *cx) {
  static const struct {
    const char *name;
    const char *params;
  } faults[] = {
      {"msrt_fault_posted", ""},
  };
  static const struct {
    const char *name;
    const char *params;
  } posts[] = {
      {"msrt_post_int_overflow", ""}, {"msrt_post_int_range", ""},          {"msrt_post_div_zero", ""},
      {"msrt_post_rem_zero", ""},     {"msrt_post_div_overflow", "i64, i64"}, {"msrt_post_index", "i64, i64"},
  };
  for (size_t index = 0; index < MS_COUNT_OF(posts); index++) {
    if (extern_named(cx, posts[index].name) != MIR_NONE) {
      continue;
    }
    ms_strbuild_printf(cx->out, "declare void @%s(%s) cold nounwind\n", posts[index].name, posts[index].params);
  }
  for (size_t index = 0; index < MS_COUNT_OF(faults); index++) {
    if (extern_named(cx, faults[index].name) == MIR_NONE) {
      ms_strbuild_printf(cx->out, "declare void @%s(%s) cold noreturn nounwind\n", faults[index].name,
                         faults[index].params);
    }
  }
}

static const char intrinsics[] =
    "declare i64 @llvm.fptosi.sat.i64.f64(double)\n"
    "declare ptr @llvm.frameaddress.p0(i32)\n"
    "declare void @llvm.assume(i1)\n"
    "declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)\n"
    "declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1)\n"
    "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)\n"
    "declare void @llvm.dbg.value(metadata, metadata, metadata)\n"
    /* The sized form: LLVM 18 to 21 need it and the pinned LLVM upgrades it to the unsized one. */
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
  declare_externs(cx);
  declare_heap(cx);
  declare_faults(cx);
  ms_strbuild_append_text(cx->out, intrinsics);
}

/* Owns the object step: optimize the IR and generate the object through the loaded LLVM library. */


/* The assembly `text` as an IR module of `module asm` lines, which the code generator assembles into the object. */
static void wrap_assembly(MsSpan triple, MsSpan text, MsStrBuild *ir) {
  ms_strbuild_append_text(ir, "target triple = \"");
  ms_strbuild_append(ir, triple);
  ms_strbuild_append_text(ir, "\"\n");
  size_t start = 0;
  while (start < text.len) {
    size_t end = start;
    while (end < text.len && text.ptr[end] != '\n') {
      end++;
    }
    ms_strbuild_append_text(ir, "module asm \"");
    for (size_t at = start; at < end; at++) {
      uint8_t byte = text.ptr[at];
      if (byte >= 0x20 && byte < 0x7f && byte != '"' && byte != '\\') {
        const size_t run = at;
        while (at + 1 < end && text.ptr[at + 1] >= 0x20 && text.ptr[at + 1] < 0x7f && text.ptr[at + 1] != '"' &&
               text.ptr[at + 1] != '\\') {
          at++;
        }
        ms_strbuild_append(ir, ms_span_of(text.ptr + run, at + 1 - run));
        continue;
      }
      ms_strbuild_append_byte(ir, '\\');
      if (byte < 16) {
        ms_strbuild_append_byte(ir, '0');
      }
      ms_strbuild_append_u64_radix(ir, byte, 16);
    }
    ms_strbuild_append_text(ir, "\"\n");
    start = end + 1;
  }
}

static LlvmBuffer buffer_of(const ObjectCode *code) {
  return (LlvmBuffer){.data = code->data, .size = code->size, .handle = code->handle};
}

void link_discard(ObjectCode *code) {
  LlvmBuffer buffer = buffer_of(code);
  llvm_buffer_free(&buffer);
  *code = (ObjectCode){0};
}

static bool write_object(MsSpan object, const LlvmBuffer *buffer, MsStrBuild *why) {
  return ms_file_write(object, ms_span_of((const uint8_t *)buffer->data, buffer->size)) ||
         (ms_strbuild_append_text(why, "cannot write the object"), false);
}

/* The in-process path: the same steps as the child processes, through the loaded libLLVM. Phase one. */
static bool inproc_generate(const ObjectOptions *options, MsSpan triple, MsSpan ir, MsSpan object, ObjectCode *code,
                            MsStrBuild *why) {
  LlvmSettings settings = {.library = options->llvm, .triple = triple,
                           .pipeline = !options->speed ? NULL : "default<O3>",
                           .vectorize = options->vectorize, .verify = options->verify,
                           .codegen_level = options->speed ? 3 : 0,
                           .assembly = options->tables != NULL};
  LlvmBuffer first = {0};
  const bool ok = llvm_compile(&settings, ir, &first, why);
  *code = (ObjectCode){.data = first.data, .size = first.size, .handle = first.handle};
  if (ok && options->tables == NULL) {
    return write_object(object, &first, why);
  }
  return ok;
}

/* Phase two in-process: the tables are added to the assembly and the result is assembled. */
static bool inproc_finish(const ObjectOptions *options, MsSpan triple, MsSpan object, ObjectCode *code, MsStrBuild *why) {
  MsArena arena = ms_arena_new();
  MsStrBuild text = ms_strbuild_new();
  MsStrBuild wrapped = ms_strbuild_new();
  const MsSpan asm_span = ms_span_of((const uint8_t *)code->data, code->size);
  bool ok = link_asm_tables_cgu(&arena, options->module, options->cgu, options->tables, asm_span, &text, why);
  LlvmBuffer second = {0};
  if (ok) {
    wrap_assembly(triple, ms_strbuild_span(&text), &wrapped);
    LlvmSettings plain = {.library = options->llvm, .triple = triple,
                          .codegen_level = options->speed ? 3 : 0};
    ok = llvm_compile(&plain, ms_strbuild_span(&wrapped), &second, why) && write_object(object, &second, why);
  }
  llvm_buffer_free(&second);
  ms_strbuild_free(&wrapped);
  ms_strbuild_free(&text);
  ms_arena_free(&arena);
  return ok;
}

bool link_generate(const ObjectOptions *options, MsSpan ir, MsSpan object, ObjectCode *code, MsStrBuild *why) {
  *code = (ObjectCode){0};
  MsSpan triple = emit_host_triple();
  if (triple.len == 0) {
    ms_strbuild_append_text(why, "native builds are not supported on this host");
    return false;
  }
  return inproc_generate(options, triple, ir, object, code, why);
}

bool link_finish(const ObjectOptions *options, MsSpan object, ObjectCode *code, MsStrBuild *why) {
  const bool ok = options->tables == NULL || inproc_finish(options, emit_host_triple(), object, code, why);
  link_discard(code);
  return ok;
}

bool link_emit_tables_set(MsSpan llvm, const MsSpan *table_symbols, uint32_t count, MsSpan object, MsStrBuild *why) {
  const MsSpan triple = emit_host_triple();
  if (triple.len == 0) {
    ms_strbuild_append_text(why, "native builds are not supported on this host");
    return false;
  }
  MsStrBuild asm_text = ms_strbuild_new();
  MsStrBuild wrapped = ms_strbuild_new();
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

/* Owns the module driver: one LLVM module from one MirModule. */


/* The LLVM target triple of the machine the emitter runs on, which is the one the program is built for.
 * Without it a tool that reads the IR alone (`opt`) assumes a generic layout and sizes loops differently from
 * the compiler. Windows executables link over the mingw-w64 CRT. */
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

/* The metadata the list element accesses refer to: a root, the scalar element type and its access tag. */
#define EMIT_TBAA_ROOT 900000
#define EMIT_TBAA_SCALAR 900001
#define EMIT_TBAA_SCALAR_TAG 900002
#define EMIT_TBAA_HEADER 900003
#define EMIT_TBAA_HEADER_TAG 900004

static void write_tbaa(MsStrBuild *out) {
  ms_strbuild_printf(out,
                     "!%d = !{!\"ms.tbaa\"}\n!%d = !{!\"ms.scalar-elem\", !%d, i64 0}\n!%d = !{!%d, !%d, i64 0}\n"
                     "!%d = !{!\"ms.list-header\", !%d, i64 0}\n!%d = !{!%d, !%d, i64 0}\n!%d = !{}\n",
                     EMIT_TBAA_ROOT, EMIT_TBAA_SCALAR, EMIT_TBAA_ROOT, EMIT_TBAA_SCALAR_TAG, EMIT_TBAA_SCALAR,
                     EMIT_TBAA_SCALAR, EMIT_TBAA_HEADER, EMIT_TBAA_ROOT, EMIT_TBAA_HEADER_TAG, EMIT_TBAA_HEADER,
                     EMIT_TBAA_HEADER, EMIT_METADATA_EMPTY);
  ms_strbuild_printf(out, "!%d = !{!\"branch_weights\", i32 1, i32 64}\n!%d = !{!\"branch_weights\", i32 64, i32 1}\n",
                     EMIT_PROF_FIRST_COLD, EMIT_PROF_SECOND_COLD);
}

/* The file name the compile unit shows: the base name of the first function's file. */
static MsSpan source_name(const MirModule *module) {
  for (uint32_t index = 0; index < module->funcs.len; index++) {
    uint32_t file = module->funcs.ptr[index].loc.file;
    if (file >= module->files.len) {
      continue;
    }
    MsSpan name = module->files.ptr[file];
    for (size_t at = name.len; at > 0; at--) {
      if (name.ptr[at - 1] == '/' || name.ptr[at - 1] == '\\') {
        return ms_span_of(name.ptr + at, name.len - at);
      }
    }
    return name;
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

/* The data, declarations and metadata every module ends with. */
static void write_tail(EmitCx *cx, const EmitOptions *options) {
  emit_define_data(cx, true);
  emit_declarations(cx);
  write_tbaa(cx->out);
  if (options->places) {
    emit_debug_finish(cx, source_name(cx->module));
  }
}

bool emit_module(const MirModule *module, const MirData *data, const EmitOptions *options, MsStrBuild *out,
                 MsStrBuild *why) {
#ifdef EMIT_TRIPLE
  ms_strbuild_printf(out, "target triple = \"%s\"\n", EMIT_TRIPLE);
#endif
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  EmitCx cx = {0};
  cx.module = module;
  cx.out = out;
  cx.layouts = &layouts;
  cx.data = data;
  cx.wide_leaves = options->wide_leaves;
  cx.poison_slots = options->poison_slots;
  EmitDebug debug;
  uint32_t total_scopes = 0;
  for (uint32_t index = 0; index < module->funcs.len; index++) {
    total_scopes += (uint32_t)module->funcs.ptr[index].scopes.len;
  }
  if (options->places) {
    emit_debug_init(&debug);
    cx.debug = &debug;
  }
  EmitHints hints;
  emit_hints_init(&hints, module);
  uint32_t scope_base = 0;
  bool ok = true;
  for (uint32_t index = 0; index < module->funcs.len; index++) {
    cx.func = &module->funcs.ptr[index];
    cx.why = NULL;
    cx.next = 0;
    cx.body_line = 0;
    cx.scope_base = scope_base;
    cx.body_scope = total_scopes + index + 1;
    cx.pure = emit_hint_pure(&cx, &hints, index);
    scope_base += (uint32_t)cx.func->scopes.len;
    if (emit_function(&cx, index)) {
      continue;
    }
    ms_strbuild_append(why, ms_names_span(&module->names, cx.func->name));
    ms_strbuild_printf(why, ": %s\n", cx.why != NULL ? cx.why : "unsupported");
    ok = false;
  }
  emit_hints_free(&hints);
  cx.func = NULL;
  write_tail(&cx, options);
  mir_layouts_free(&layouts);
  if (options->places) {
    emit_debug_free(&debug);
  }
  return ok;
}

/* ~128 KiB of LLVM function IR corresponds to roughly 900 MIR instructions. */
enum { SPLIT_MIR_INST_THRESHOLD = 900 };

bool emit_should_split_llvm(const MirModule *module, const EmitOptions *options) {
  if (options->units == 1) {
    return false;
  }
  if (options->units >= 2 && options->unit_bytes == 0) {
    return true;
  }
  size_t insts = 0;
  for (size_t fi = 0; fi < module->funcs.len; fi++) {
    const MirFunc *fn = &module->funcs.ptr[fi];
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      insts += fn->blocks.ptr[bi].insts.len;
      if (insts >= SPLIT_MIR_INST_THRESHOLD) {
        return true;
      }
    }
  }
  return false;
}

static MsSpan cgu_source_name(const MirCgu *cgu) {
  if (cgu->nfiles > 0) {
    const MsSpan name = cgu->files[0];
    for (size_t at = name.len; at > 0; at--) {
      if (name.ptr[at - 1] == '/' || name.ptr[at - 1] == '\\') {
        return ms_span_of(name.ptr + at, name.len - at);
      }
    }
    return name;
  }
  return cgu->tag.len > 0 ? cgu->tag : ms_span_of_text("ms");
}

bool emit_cgu(const MirModule *module, const MirData *data, const MirCgu *cgu, bool multi, const EmitOptions *options,
              MsStrBuild *out, MsStrBuild *why) {
#ifdef EMIT_TRIPLE
  ms_strbuild_printf(out, "target triple = \"%s\"\n", EMIT_TRIPLE);
#endif
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  EmitCx cx = {0};
  cx.module = module;
  cx.out = out;
  cx.layouts = &layouts;
  cx.data = data;
  cx.cgu = multi ? cgu : NULL;
  cx.multi = multi;
  cx.wide_leaves = options->wide_leaves;
  cx.poison_slots = options->poison_slots;

  EmitDebug debug;
  uint32_t total_scopes = 0;
  for (uint32_t li = 0; li < cgu->nfuncs; li++) {
    total_scopes += (uint32_t)module->funcs.ptr[cgu->funcs[li]].scopes.len;
  }
  if (options->places) {
    emit_debug_init(&debug);
    cx.debug = &debug;
  }
  EmitHints hints;
  emit_hints_init(&hints, module);
  uint32_t scope_base = 0;
  bool ok = true;
  for (uint32_t li = 0; li < cgu->nfuncs; li++) {
    const uint32_t gfi = cgu->funcs[li];
    cx.func = &module->funcs.ptr[gfi];
    cx.why = NULL;
    cx.next = 0;
    cx.body_line = 0;
    cx.scope_base = scope_base;
    cx.body_scope = total_scopes + li + 1;
    cx.pure = emit_hint_pure(&cx, &hints, gfi);
    scope_base += (uint32_t)cx.func->scopes.len;
    if (emit_function(&cx, gfi)) {
      continue;
    }
    ms_strbuild_append(why, ms_names_span(&module->names, cx.func->name));
    ms_strbuild_printf(why, ": %s\n", cx.why != NULL ? cx.why : "unsupported");
    ok = false;
  }
  cx.func = NULL;
  if (ok && multi) {
    for (uint32_t ri = 0; ri < cgu->nref_funcs; ri++) {
      const uint32_t gfi = cgu->ref_funcs[ri];
      cx.pure = emit_hint_pure(&cx, &hints, gfi);
      emit_function_decl(&cx, gfi);
    }
  }
  emit_hints_free(&hints);
  if (ok) {
    emit_define_data(&cx, cgu->defines_data);
    emit_declarations(&cx);
    write_tbaa(cx.out);
    if (options->places) {
      emit_debug_finish(&cx, multi ? cgu_source_name(cgu) : source_name(module));
    }
    if (cgu->defines_main) {
      emit_entry_main(module, options->places, out);
    }
  }
  mir_layouts_free(&layouts);
  if (options->places) {
    emit_debug_free(&debug);
  }
  return ok;
}

void emit_compute_purity(const MirModule *module, uint32_t wide_leaves, uint8_t *out_pure) {
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  EmitCx cx = {.module = module, .layouts = &layouts, .wide_leaves = wide_leaves};
  EmitHints hints;
  emit_hints_init(&hints, module);
  for (uint32_t fi = 0; fi < module->funcs.len; fi++) {
    out_pure[fi] = emit_hint_pure(&cx, &hints, fi) ? 1 : 0;
  }
  emit_hints_free(&hints);
  mir_layouts_free(&layouts);
}

MsSpan emit_module_source_name(const MirModule *module) {
  return source_name(module);
}
