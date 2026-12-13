/* compiler/emit/emit_cx.h: state and helpers shared across emit/ when writing LLVM IR text. */
#ifndef MS_COMPILER_EMIT_EMIT_CX_H
#define MS_COMPILER_EMIT_EMIT_CX_H

#include "base/arena.h"
#include "compiler/emit/emit.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/mirdata/mir_data.h"

#define EMIT_DIRECT_BYTES 16
#define STR_DATA_BYTES 16u
#define EMIT_METADATA_EMPTY 900005
#define EMIT_PROF_FIRST_COLD 900006
#define EMIT_PROF_SECOND_COLD 900007
#define EMIT_TBAA_MEMORY_TAG 900009
#define EMIT_TBAA_FLAG_TAG 900011

typedef struct EmitWide EmitWide;
typedef struct EmitDebug EmitDebug;
typedef enum EmitWiden { EMIT_SAME, EMIT_SEXT, EMIT_ZEXT, EMIT_BOOL, EMIT_FPEXT, EMIT_VBOOL } EmitWiden;
typedef struct EmitLeafKind { const char *reg, *mem; EmitWiden widen; } EmitLeafKind;
typedef struct EmitAddr { char text[40]; } EmitAddr;

typedef struct EmitCx {
  const MirModule *module;
  const MirFunc *func;
  MsStrBuild *out;
  MirLayouts *layouts;
  MsArena *arena;
  const MirData *data;
  const MirCgu *cgu;
  bool multi, unwind_byte, unaligned, pure, avail;
  uint32_t next, cur_block, cur_index, cur_part, wide_leaves, ncells, scope_base, body_scope, body_line;
  const char *why, *tbaa;
  const uint32_t *pool, *into_start, *into_from, *into_edge, *cell_bytes;
  const bool *borrowed, *is_iconst, *is_opt_none, *parks, *unwind_entry, *flag_tested;
  const MirBlock *forward;
  const int64_t *iconst;
  EmitWide *wide;
  EmitDebug *debug;
} EmitCx;

struct EmitDebug {
  MsStrBuild nodes;
  uint32_t next, subprogram, cached, cached_line, cached_column, cached_scope, nfiles, func_file;
  uint32_t *file_nodes, *block_nodes, basic_types[16];
};

static inline MsSpan emit_leaves(EmitCx *cx, MirTy type) { return mir_leaves(cx->layouts, type); }
static inline MirTy emit_value_type(const EmitCx *cx, MirValue value) { return mir_value_ty(cx->func, value); }
static inline MsSpan emit_value_leaves(EmitCx *cx, MirValue value) { return emit_leaves(cx, emit_value_type(cx, value)); }
static inline bool emit_is_indirect(EmitCx *cx, MirTy type) { return mir_type_mem(cx->layouts, type).size > EMIT_DIRECT_BYTES; }
static inline bool emit_rt_direct(EmitCx *cx, MirTy type) { return mir_rt_direct(cx->module, cx->layouts, type); }
static inline bool emit_rt_scalar_option(EmitCx *cx, MirTy type) { return mir_rt_scalar_option(cx->layouts, type); }
static inline bool emit_extern_is_c(const EmitCx *cx, const MirExtern *def) { return mir_extern_is_c(cx->module, def); }
static inline void emit_memxfer(EmitCx *cx, const char *dst, const char *src, uint32_t bytes, bool move) {
  ms_strbuild_printf(cx->out, "  call void @llvm.%s.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n",
                     move ? "memmove" : "memcpy", dst, src, bytes);
}
static inline void emit_memset0(EmitCx *cx, const char *dst, uint32_t bytes) {
  ms_strbuild_printf(cx->out, "  call void @llvm.memset.p0.i64(ptr %s, i8 0, i64 %u, i1 false)\n", dst, bytes);
}

/* ---- emit.c ---- */
const EmitLeafKind *emit_leaf_kind(MirLeaf leaf);
const char *emit_leaf_type(MirLeaf leaf);
const char *emit_value_register_type(EmitCx *cx, MirValue value);
void emit_name(const EmitCx *cx, MsStrBuild *out, MirValue value, uint32_t leaf);
void emit_scalar_name(EmitCx *cx, MsStrBuild *out, MirValue value);
void emit_append_escaped(MsStrBuild *out, MsSpan text);
void emit_symbol(MsStrBuild *out, MsSpan name);
void emit_label(MsStrBuild *out, uint32_t block, uint32_t part);
void emit_function_symbol(const EmitCx *cx, uint32_t id);
void emit_register_name(char *out, size_t capacity, const char *prefix, uint32_t number);
void emit_text_name(char *out, size_t capacity, const char *prefix, uint32_t number, const char *suffix, uint32_t second);
bool emit_extern_param_types(EmitCx *cx, const MirExtern *def, uint32_t count, MsStrBuild *out);
bool emit_data_op(EmitCx *cx, const MirInst *inst, bool *handled);
void emit_define_data(EmitCx *cx, bool define);

/* ---- emit_ops.c ---- */
EmitAddr emit_address(EmitCx *cx, const char *base, uint32_t offset);
void emit_load_leaf(EmitCx *cx, MirLeaf leaf, MirValue dst, uint32_t index, EmitAddr address);
void emit_store_leaf(EmitCx *cx, MirLeaf leaf, MirValue src, uint32_t index, EmitAddr address);
uint32_t *emit_leaf_offsets(EmitCx *cx, MirValue value);
void emit_leaves_at(EmitCx *cx, MirValue value, const char *base, bool load);
void emit_store_value(EmitCx *cx, MirValue value, const char *base);
void emit_load_value(EmitCx *cx, MirValue value, const char *base);
void emit_leaf_as(EmitCx *cx, MirLeaf want, MirValue value, uint32_t leaf, char *name, size_t capacity);
void emit_define_leaf(EmitCx *cx, MirValue res, uint32_t leaf, MirLeaf have, MsSpan source);
void emit_define_offset(EmitCx *cx, MirValue res, MirValue base, const char *offset);
void emit_alloc(EmitCx *cx, MirValue res, const char *bytes, char *name, size_t capacity);
void emit_pointer(EmitCx *cx, MirValue value, char *name, size_t capacity);
void emit_copy_leaf(EmitCx *cx, MirValue dst, uint32_t out_index, MirValue src, uint32_t src_index);
void emit_zero_leaf(EmitCx *cx, MirValue dst, uint32_t index, MirLeaf leaf);
void emit_fault_if(EmitCx *cx, const char *condition, const char *fault, const MirValue *args, uint32_t arg_count);
bool emit_memory_inst(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_scalar_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_vector_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_checked_op(EmitCx *cx, const MirInst *inst, bool *handled);

/* ---- emit_call.c ---- */
const char *emit_c_scalar_param_type(MirLeaf leaf);
bool emit_c_declare(EmitCx *cx, const MirExtern *def);
const uint32_t *emit_slot_pool(MsArena *arena, EmitCx *cx, const bool *held);
void emit_frame_slots(EmitCx *cx);
void emit_unwinding_address(EmitCx *cx);
void emit_call_to(EmitCx *cx, const MirInst *inst, const char *callee, const char *lead);
bool emit_call_op(EmitCx *cx, const MirInst *inst, bool *handled);

/* ---- emit_values.c ---- */
void emit_alt_payload_run(EmitCx *cx, const MirInst *inst, uint32_t *first, uint32_t *end, uint32_t *operand, uint32_t *source);
bool emit_record_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_alt_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_list_op(EmitCx *cx, const MirInst *inst, bool *handled);

/* ---- emit_wide.c ---- */
const bool *emit_wide_plan(EmitCx *cx, MsArena *arena);
void emit_wide_end(EmitCx *cx);
bool emit_wide_held(const EmitCx *cx, MirValue value);
bool emit_wide_name(EmitWide *plan, MsStrBuild *out, MirValue value, uint32_t leaf);
void emit_wide_start(EmitCx *cx, MirValue defining);
void emit_wide_store(EmitCx *cx, MirValue value);
bool emit_wide_zero(EmitCx *cx, MirValue value);
bool emit_wide_alt_inline(EmitCx *cx, const MirInst *inst, const MirAltFields *fields);
bool emit_wide_fill(EmitCx *cx, MirValue value, const char *from, const uint32_t *at);
bool emit_wide_move_leaves(EmitCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from, uint32_t count);
void emit_wide_loads(EmitCx *cx);
void emit_wide_alias(EmitCx *cx);
bool emit_wide_is_ret_cell(const EmitCx *cx, uint32_t cell);
bool emit_wide_edge_copies(const EmitCx *cx, const MirTerm *term, uint32_t index);
void emit_wide_copy_edge(EmitCx *cx, const MirTerm *term, uint32_t index);
bool emit_wide_return(EmitCx *cx, MirValue value);
bool emit_wide_address(const EmitCx *cx, MirValue value, char *out, size_t capacity);
bool emit_wide_same_cell(const EmitCx *cx, MirValue first, MirValue second);
bool emit_wide_result(EmitCx *cx, MirValue value, char *out, size_t capacity);
bool emit_closure_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_iface_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_string_op(EmitCx *cx, const MirInst *inst, bool *handled);

/* ---- emit_func.c / emit_debug.c ---- */
uint32_t emit_block_target(const EmitCx *cx, uint32_t block);
bool emit_function(EmitCx *cx, uint32_t index);
void emit_function_decl(EmitCx *cx, uint32_t index);
void emit_debug_init(EmitDebug *debug);
void emit_debug_free(EmitDebug *debug);
uint32_t emit_debug_subprogram(EmitCx *cx, uint32_t index);
void emit_debug_place(EmitCx *cx, size_t from, MirLoc loc);
void emit_debug_params(EmitCx *cx);
void emit_debug_finish(const EmitCx *cx, MsSpan source);
bool link_asm_tables_cgu(MsArena *arena, const MirModule *module, const MirCgu *cgu, const MirTableInfo *info,
                         const LlvmInlinedScope *llvm_scopes, uint32_t nllvm_scopes, MsSpan assembly, MsStrBuild *out, MsStrBuild *why);
void link_asm_tables_set(const MsSpan *table_symbols, uint32_t count, MsStrBuild *out);

#endif
