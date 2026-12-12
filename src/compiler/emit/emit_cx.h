/* compiler/emit/emit_cx.h: the state of writing one function as LLVM IR text, and the helpers shared across emit/.
 *
 * A MIR value is a run of SSA registers, one per leaf (`%v7`, `%v7.1`, ...). Registers hold i64, double, i1 and
 * ptr (a MIR `ptr`: slots, field addresses, `var` parameters); sized integers and Float32 are widened in registers
 * and narrowed only in memory. A handle the runtime owns (a list buffer, a boxed block) stays an i64. A value of at most
 * EMIT_DIRECT_BYTES travels as its leaves; a larger one travels as the address of a copy. A result of more
 * than one leaf is written through a hidden first parameter. Checked arithmetic splits a block into pieces
 * (`b3`, `b3.1`, ...): the last piece is the predecessor the successors' phis name. */
#ifndef MS_COMPILER_EMIT_EMIT_CX_H
#define MS_COMPILER_EMIT_EMIT_CX_H

#include "base/arena.h"
#include "compiler/emit/emit.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mirdata/mir_data.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"

#define EMIT_DIRECT_BYTES 16
#define STR_DATA_BYTES 16u

typedef struct EmitWide EmitWide;
typedef struct EmitDebug EmitDebug;

/* A fill: `bytes` of `cell` after instruction `index` of `block`. */
typedef struct EmitPoison {
  uint32_t block, index, cell, bytes;
} EmitPoison;

#define EMIT_METADATA_EMPTY 900005
#define EMIT_PROF_FIRST_COLD 900006
#define EMIT_PROF_SECOND_COLD 900007
/* TBAA tags: any memory the program can name (what a C pointer may point at), and the task's unwinding flag,
 * which no pointer of the program reaches. */
#define EMIT_TBAA_MEMORY_TAG 900009
#define EMIT_TBAA_FLAG_TAG 900011

typedef struct EmitCx {
  const MirModule *module;
  const MirFunc *func;     /* the function being written; NULL for module-level text */
  MsStrBuild *out;         /* borrowed */
  MirLayouts *layouts;     /* borrowed */
  MsArena *arena;          /* per-function scratch arena, NULL outside a function */
  const MirData *data;     /* borrowed: the static data; NULL when the module has none */
  const MirCgu *cgu;       /* optional: non-NULL when emitting a single self-contained CGU */
  bool multi;              /* non-exported functions use `hidden` linkage so other CGUs can call them */
  uint32_t next;           /* counter for generated register names */
  uint32_t cur_block, cur_index, cur_part;
  const char *why;
  const uint32_t *pool;    /* per value: shared cell for a one-block slot/held value, UINT32_MAX otherwise */
  const bool *borrowed;    /* per value: an `iface.borrow` kept in the frame; NULL when none */
  const uint32_t *into_start, *into_from, *into_edge;
  const bool *is_iconst;
  const bool *is_opt_none;
  const MirBlock *forward;
  bool unwind_byte;
  const bool *parks;        /* mir_parking_funcs of the module */
  const bool *unwind_entry; /* mir_unwind_entries of the function; NULL when it does not read the flag or may run while unwinding */
  const bool *flag_tested; /* blocks entered only by the clear edge of a flag test */
  const int64_t *iconst;
  const bool *narrow;
  const bool *low;
  uint32_t wide_leaves;
  EmitWide *wide;
  const uint32_t *cell_bytes;
  uint32_t ncells;
  bool poison_slots;
  const EmitPoison *poison;
  uint32_t npoison;
  bool unaligned;
  const char *tbaa;
  EmitDebug *debug;
  uint32_t scope_base;
  uint32_t body_scope;
  uint32_t body_line;
  bool pure;
  bool avail;              /* emitting an `available_externally` copy of a cross-CGU callee */
} EmitCx;

typedef enum EmitWiden { EMIT_SAME, EMIT_SEXT, EMIT_ZEXT, EMIT_BOOL, EMIT_FPEXT, EMIT_VBOOL } EmitWiden;

typedef struct EmitLeafKind {
  const char *reg;
  const char *mem;
  EmitWiden widen;
} EmitLeafKind;

typedef struct EmitAddr {
  char text[40];
} EmitAddr;

struct EmitDebug {
  MsStrBuild nodes;
  uint32_t next;
  uint32_t subprogram;
  uint32_t cached, cached_line, cached_column, cached_scope;
  uint32_t *file_nodes;
  uint32_t *block_nodes;
  uint32_t nfiles;
  uint32_t basic_types[16];
  uint32_t func_file;
};

static inline MsSpan emit_leaves(EmitCx *cx, MirTy type) { return mir_leaves(cx->layouts, type); }
static inline MirTy emit_value_type(const EmitCx *cx, MirValue value) { return mir_value_ty(cx->func, value); }
static inline MsSpan emit_value_leaves(EmitCx *cx, MirValue value) { return emit_leaves(cx, emit_value_type(cx, value)); }
static inline bool emit_is_indirect(EmitCx *cx, MirTy type) { return mir_type_mem(cx->layouts, type).size > EMIT_DIRECT_BYTES; }
static inline bool emit_rt_direct(EmitCx *cx, MirTy type) { return mir_rt_direct(cx->module, cx->layouts, type); }
static inline bool emit_rt_scalar_option(EmitCx *cx, MirTy type) { return mir_rt_scalar_option(cx->layouts, type); }
static inline bool emit_extern_is_c(const EmitCx *cx, const MirExtern *def) { return mir_extern_is_c(cx->module, def); }

/* ---- module, names, declarations, static data (emit.c) ---- */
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

/* ---- memory, arithmetic and checked operations (emit_ops.c) ---- */
EmitAddr emit_address(EmitCx *cx, const char *base, uint32_t offset);
void emit_load_leaf(EmitCx *cx, MirLeaf leaf, MirValue dst, uint32_t index, EmitAddr address);
void emit_store_leaf(EmitCx *cx, MirLeaf leaf, MirValue src, uint32_t index, EmitAddr address);
uint32_t *emit_leaf_offsets(EmitCx *cx, MirValue value);
void emit_leaves_at(EmitCx *cx, MirValue value, const char *base, bool load);
void emit_store_value(EmitCx *cx, MirValue value, const char *base);
void emit_load_value(EmitCx *cx, MirValue value, const char *base);
/* Names leaf `leaf` of `value` as a `want` register: an address read as a word, or a word used as an address, is
 * converted first. */
void emit_leaf_as(EmitCx *cx, MirLeaf want, MirValue value, uint32_t leaf, char *name, size_t capacity);
/* Defines leaf `leaf` of `res` from `source`, a register or constant of kind `have` (an address or a word). */
void emit_define_leaf(EmitCx *cx, MirValue res, uint32_t leaf, MirLeaf have, MsSpan source);
/* Defines `res` as `base` moved by `offset` (a word register or constant) bytes. */
void emit_define_offset(EmitCx *cx, MirValue res, MirValue base, const char *offset);
/* Calls `msrt_alloc(bytes)`: `name` receives the block's address, and `res`, when not MIR_NONE, is defined from it. */
void emit_alloc(EmitCx *cx, MirValue res, const char *bytes, char *name, size_t capacity);
void emit_pointer(EmitCx *cx, MirValue value, char *name, size_t capacity);
void emit_copy_leaf(EmitCx *cx, MirValue dst, uint32_t out_index, MirValue src, uint32_t src_index);
void emit_zero_leaf(EmitCx *cx, MirValue dst, uint32_t index, MirLeaf leaf);
void emit_fault_if(EmitCx *cx, const char *condition, const char *fault, const MirValue *args, uint32_t arg_count);
bool emit_memory_inst(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_scalar_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_vector_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_checked_op(EmitCx *cx, const MirInst *inst, bool *handled);

/* ---- calls and slots (emit_call.c) ---- */
const char *emit_c_scalar_param_type(MirLeaf leaf);
bool emit_c_declare(EmitCx *cx, const MirExtern *def);
const uint32_t *emit_slot_pool(MsArena *arena, EmitCx *cx, const bool *held);
void emit_frame_slots(EmitCx *cx);
void emit_unwinding_address(EmitCx *cx);
void emit_call_to(EmitCx *cx, const MirInst *inst, const char *callee, const char *lead);
bool emit_call_op(EmitCx *cx, const MirInst *inst, bool *handled);

/* ---- records, options, alternatives, lists (emit_values.c) ---- */
void emit_alt_payload_run(EmitCx *cx, const MirInst *inst, uint32_t *first, uint32_t *end, uint32_t *operand, uint32_t *source);
bool emit_record_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_alt_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_list_op(EmitCx *cx, const MirInst *inst, bool *handled);

/* ---- held wide values, closures, interfaces, strings (emit_wide.c) ---- */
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
void emit_wide_alias_cells(EmitCx *cx);
bool emit_wide_edge_copies(const EmitCx *cx, const MirTerm *term, uint32_t index);
void emit_wide_copy_edge(EmitCx *cx, const MirTerm *term, uint32_t index);
bool emit_wide_return(EmitCx *cx, MirValue value);
bool emit_wide_address(const EmitCx *cx, MirValue value, char *out, size_t capacity);
bool emit_wide_same_cell(const EmitCx *cx, MirValue first, MirValue second);
bool emit_wide_shares_cell(const EmitCx *cx, MirValue first, MirValue second);
bool emit_wide_result(EmitCx *cx, MirValue value, char *out, size_t capacity);
bool emit_closure_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_iface_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_string_op(EmitCx *cx, const MirInst *inst, bool *handled);

/* ---- passes, function driver, debug tables ---- */
void emit_plan_narrow(EmitCx *cx, MsArena *arena);
void emit_narrow_edges(EmitCx *cx, const MirTerm *term, uint32_t from);
bool emit_narrow_inst(EmitCx *cx, const MirInst *inst);
/* The LLVM mnemonic of an `ibin` (add, sub, ..., srem); NULL for any other op and for `umulhi`, which has no one instruction. */
const char *emit_ibin_mnemonic(const MirInst *inst);

uint32_t emit_block_target(const EmitCx *cx, uint32_t block);
void emit_entry_assume(EmitCx *cx, MirValue value, uint32_t slot);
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
