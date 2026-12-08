/* compiler/emit/emit_cx.h: the state of writing one function as LLVM IR text, and the helpers every part of
 * the emitter shares.
 *
 * A MIR value is a run of SSA registers, one per leaf (`%v7`, `%v7.1`, ...). Registers hold i64, double and
 * i1; sized integers and Float32 are widened in registers and narrowed only in memory. A value of at most
 * EMIT_DIRECT_BYTES travels as its leaves; a larger one travels as the address of a copy. A result of more
 * than one leaf is written through a hidden first parameter. Checked arithmetic splits a block into pieces
 * (`b3`, `b3.1`, ...): the last piece is the predecessor the successors' phis name. */
#ifndef MS_COMPILER_EMIT_EMIT_CX_H
#define MS_COMPILER_EMIT_EMIT_CX_H

#include "base/arena.h"
#include "compiler/emit/emit.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_data.h"
#include "compiler/mir/mir_layout.h"

#define EMIT_DIRECT_BYTES 16
/* The frame slot an inline string's two words are written to so its bytes have an address. */
#define STR_DATA_BYTES 16u

typedef struct EmitTemps EmitTemps;
typedef struct EmitWide EmitWide;
typedef struct EmitDebug EmitDebug;

/* A fill: `bytes` of `cell` after instruction `index` of `block`. */
typedef struct EmitPoison {
  uint32_t block, index, cell, bytes;
} EmitPoison;

/* The empty metadata node `!invariant.load` points to: a load marked so never changes while its function runs. */
#define EMIT_METADATA_EMPTY 900005
/* Branch weights: the first target of a conditional branch is unlikely, or the second is. */
#define EMIT_PROF_FIRST_COLD 900006
#define EMIT_PROF_SECOND_COLD 900007


typedef struct EmitCx {
  const MirModule *module;
  const MirFunc *func;     /* the function being written; NULL for module-level text */
  MsStrBuild *out;         /* borrowed */
  MirLayouts *layouts;     /* borrowed */
  const MirData *data;     /* borrowed: the static data; NULL when the module has none */
  const MirCgu *cgu;       /* optional: non-NULL when emitting a single self-contained CGU */
  bool multi;              /* non-exported functions use `hidden` linkage so other CGUs can call them */
  uint32_t next;           /* counter for generated register names */
  uint32_t cur_block, cur_index, cur_part; /* active emission cursor and block piece */
  const char *why;         /* the reason an instruction cannot be written; static text */
  const uint32_t *pool;    /* per value: the shared cell a one-block `slot` lives in, UINT32_MAX for any other value; NULL when none */
  const bool *borrowed;    /* per value: an `iface.borrow` kept in the frame; NULL when none */
  /* The edges into each block, in the order of the blocks and their edges: block `b` is entered by `into_from[k]`'s
   * edge `into_edge[k]` for `k` from `into_start[b]` to `into_start[b + 1]`. Built once per function. */
  const uint32_t *into_start, *into_from, *into_edge;
  const bool *is_iconst;   /* per value: defined by an `iconst`; NULL outside a function */
  const bool *is_opt_none; /* per value: flagged `opt.none` (only byte 0 is read); NULL outside a function */
  const MirBlock *forward; /* per block: where a block that emits nothing leads (MIR_NONE for the others); NULL outside a function */
  bool unwind_byte;        /* the function tests the `unwinding` byte: its address is `%ubp`, made once in the entry block */
  const int64_t *iconst;   /* per value: that constant */
  const bool *narrow;      /* per value: a block parameter carried in 32 bits (emit_narrow.c); NULL outside a function */
  const bool *low;         /* per value: a result computed on 32 bits (emit_narrow.c); NULL when none */
  uint32_t wide_leaves;    /* a value of more leaves than this lives in a stack cell (emit_wide.c); 0 for never */
  EmitWide *wide;          /* the values of `func` that do; NULL when none */
  const uint32_t *cell_bytes; /* the shared cells of `func`: bytes of each */
  uint32_t ncells;
  bool poison_slots;          /* MS_POISON_SLOTS: write 0xDD over a cell where its occupant is last read */
  const EmitPoison *poison;   /* the fills of `func`, from emit_slot_pool; NULL when none */
  uint32_t npoison;
  bool unaligned;          /* emit `, align 1` on loads and stores (C pointer get/set) */
  const char *tbaa;        /* `, !tbaa !N` for the list element access being written, or NULL */
  EmitDebug *debug;        /* source places for the fault tables, or NULL */
  const EmitTemps *temps;  /* the stack slots of `func` that live in one block; NULL when none */
  uint32_t scope_base;     /* module-wide index of the first scope of `func` */
  uint32_t body_scope;     /* the scope number of `func`'s own body */
  uint32_t body_line;      /* the line of the first instruction with one; 0 until looked up */
  bool pure;               /* `func` reads and writes no memory, cannot fault and always returns */
  bool slot_scopes;        /* mark where each one-block slot starts and stops living */
} EmitCx;

/* ---- leaves and names (emit_leaf.c) ---- */

/* How LLVM sees one kind of leaf: the register type, the type in memory, and how a loaded value widens. */
typedef enum EmitWiden { EMIT_SAME, EMIT_SEXT, EMIT_ZEXT, EMIT_BOOL, EMIT_FPEXT } EmitWiden;

typedef struct EmitLeafKind {
  const char *reg;
  const char *mem;
  EmitWiden widen;
} EmitLeafKind;

const EmitLeafKind *emit_leaf_kind(MirLeaf leaf);
const char *emit_leaf_type(MirLeaf leaf);
MsSpan emit_leaves(EmitCx *cx, MirTy type);
/* The leaves of value `value` of the function being written. */
MsSpan emit_value_leaves(EmitCx *cx, MirValue value);
MirTy emit_value_type(const EmitCx *cx, MirValue value);
/* The register type of a one-leaf value; i64 for anything else. */
const char *emit_value_register_type(EmitCx *cx, MirValue value);
/* Appends the name of leaf `leaf` of `value`: `%v7` for the first, `%v7.1` for the next. */
void emit_name(const EmitCx *cx, MsStrBuild *out, MirValue value, uint32_t leaf);
/* Appends `@"name"`, escaping what LLVM cannot read raw. */
void emit_symbol(MsStrBuild *out, MsSpan name);
void emit_label(MsStrBuild *out, uint32_t block, uint32_t part);
bool emit_is_indirect(EmitCx *cx, MirTy type);
uint32_t emit_slot_bytes(EmitCx *cx, MirTy type);
/* Appends the name of function `id`'s symbol. */
void emit_function_symbol(const EmitCx *cx, uint32_t id);

/* ---- memory (emit_memory.c) ---- */

/* A pointer operand: its text, with the `%`. */
typedef struct EmitAddr {
  char text[40];
} EmitAddr;

/* The address `base + offset`: `base` itself for offset 0, else a new `getelementptr` register. */
EmitAddr emit_address(EmitCx *cx, const char *base, uint32_t offset);
void emit_load_leaf(EmitCx *cx, MirLeaf leaf, MirValue dst, uint32_t index, EmitAddr address);
void emit_store_leaf(EmitCx *cx, MirLeaf leaf, MirValue src, uint32_t index, EmitAddr address);
/* Reads (`load`) or writes the leaves of `value` at the address in `base`. */
/* The memory offsets of the leaves of `value`; free with ms_free. */
uint32_t *emit_leaf_offsets(EmitCx *cx, MirValue value);
void emit_leaves_at(EmitCx *cx, MirValue value, const char *base, bool load);
/* Converts the word `value` to a pointer register; writes its name to `name`. */
void emit_pointer(EmitCx *cx, MirValue value, char *name, size_t capacity);
/* `dst` leaf `out_index` takes leaf `src_index` of `src` (LLVM has no copy: an identity `or`). */
void emit_copy_leaf(EmitCx *cx, MirValue dst, uint32_t out_index, MirValue src, uint32_t src_index);
void emit_zero_leaf(EmitCx *cx, MirValue dst, uint32_t index, MirLeaf leaf);
/* Formats `%name<number>` into `out`. */
void emit_register_name(char *out, size_t capacity, const char *prefix, uint32_t number);
/* `%<prefix><number><suffix><second>`: `%w3_5`, `%u4b`, `%v7.1` (suffix NULL and second MIR_NONE for none). */
void emit_text_name(char *out, size_t capacity, const char *prefix, uint32_t number, const char *suffix,
                    uint32_t second);

/* ---- operations by family; each sets `*handled` and returns false only when `cx->why` is set ---- */

bool emit_memory_inst(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_scalar_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_checked_op(EmitCx *cx, const MirInst *inst, bool *handled);
/* Whether the runtime takes a value of `type` as its scalar leaves; anything else crosses by address. */
bool emit_rt_direct(EmitCx *cx, MirTy type);
/* Whether the runtime returns `type` (an `opt<scalar>`) as a `u8` flag, the payload through a trailing out pointer. */
bool emit_rt_scalar_option(EmitCx *cx, MirTy type);
/* Whether extern `def` is a function of a C library (not the runtime's own, which takes a Float32 as a double). */
bool emit_extern_is_c(const EmitCx *cx, const MirExtern *def);
/* The name of the frame slot of argument `arg` of a call (`%p…` copies, `%x…` addresses), shared when calls share. */
void emit_arg_slot_name(const EmitCx *cx, const MirInst *inst, char out[static 48], char prefix, uint32_t block,
                        uint32_t index, uint32_t arg);
/* Appends the LLVM types of the first `count` parameters of `def`; true when there are none. */
bool emit_extern_param_types(EmitCx *cx, const MirExtern *def, uint32_t count, MsStrBuild *out);
/* Appends one argument of a runtime call: the leaves of `value` when `type` passes directly, else the address of the
 * copy written to `area`. `c_float` passes a Float32 as a C `float`. */
void emit_rt_argument(EmitCx *cx, MsStrBuild *args, MirTy type, MirValue value, const char *area, bool c_float);
/* Widens the narrow result `%v<res>r` of a runtime call into `%v<res>`. */
void emit_widen_rt_result(EmitCx *cx, MirValue res, const EmitLeafKind *kind);

/* ---- calls of C functions that pass structs by value (emit_c_call.c) ---- */

/* The bytes a C struct argument (or result) of extern `def` needs for its copy in C layout, 0 for none. `param` is the
 * argument's index, or UINT32_MAX for the result. */
uint32_t emit_c_slot_bytes(EmitCx *cx, const MirExtern *def, uint32_t param);
/* The LLVM parameter type (and signext/zeroext attribute) a C function takes for scalar leaf `leaf`. */
const char *emit_c_scalar_param_type(MirLeaf leaf);
/* Appends scalar leaf `leaf` of `value` as a C argument at its own C width with signext/zeroext. */
void emit_c_scalar_argument(EmitCx *cx, MsStrBuild *args, MirLeaf leaf, MirValue value, uint32_t leaf_idx);
/* `declare` for C function `def` when it passes a struct (true), else false. */
bool emit_c_declare(EmitCx *cx, const MirExtern *def);
/* A call of C function `inst` names when it passes a struct; `*done` is false (nothing written) otherwise. */
bool emit_c_call(EmitCx *cx, const MirInst *inst, uint32_t block, uint32_t index, bool *done);
/* `typedesc`, `str`, `global.get`, `global.set`: the operations that name static data. */
bool emit_data_op(EmitCx *cx, const MirInst *inst, bool *handled);
/* One definition per data symbol (`define`), or a declaration of it where another module defines it, preceded by a
 * declaration of each runtime symbol it names. */
void emit_define_data(EmitCx *cx, bool define);
/* A call of the code at register `callee` (NULL: the MIR function `inst` names), `lead` first when given. */
void emit_call_to(EmitCx *cx, const MirInst *inst, const char *callee, const char *lead);
/* Writes `%q<n> = getelementptr i8, ptr <base>, i64 offset` and names it in `out`. */
/* Closures, function addresses, interfaces, records, options, lists, strings, calls. */
bool emit_closure_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_iface_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_call_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_record_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_option_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_list_op(EmitCx *cx, const MirInst *inst, bool *handled);
bool emit_string_op(EmitCx *cx, const MirInst *inst, bool *handled);
/* Ends the current piece with a check: when `condition` holds the program calls `fault` (with the `i64`
 * values `args`) and does not return; otherwise it continues in a new piece. */
void emit_fault_if(EmitCx *cx, const char *condition, const char *fault, const MirValue *args, uint32_t arg_count);
void emit_frame_slots(EmitCx *cx);
void emit_unwinding_address(EmitCx *cx);
/* Gives each slot confined to its own block the cell of its rank among that block's confined slots, so blocks share
 * storage; per value, UINT32_MAX for the rest. NULL when no slot is confined. */
const uint32_t *emit_slot_pool(MsArena *arena, EmitCx *cx, const bool *held);

/* ---- values held in stack cells (emit_wide.c) ---- */

/* Decides which values of the function are held; the result flags those that need a cell (NULL for none). */
const bool *emit_wide_plan(EmitCx *cx, MsArena *arena);
void emit_wide_end(EmitCx *cx);
/* Writes the leaf name of a held value read outside the block that makes it; false for any other value. */
bool emit_wide_name(EmitWide *plan, MsStrBuild *out, MirValue value, uint32_t leaf);
void emit_wide_start(EmitCx *cx, MirValue defining);
/* After a value is made: writes it to its cell. */
void emit_wide_store(EmitCx *cx, MirValue value);
void emit_store_value(EmitCx *cx, MirValue value, const char *base);
bool emit_wide_zero(EmitCx *cx, MirValue value);
bool emit_wide_fill(EmitCx *cx, MirValue value, const char *from, const uint32_t *at);
/* A held inline alternative (`alt.new`/`alt.view`): stores only the tag and active-case leaves. */
bool emit_wide_alt_inline(EmitCx *cx, const MirInst *inst, const MirAltFields *fields);
/* A held flagged `opt.none`: stores only the zero presence byte, leaving payload bytes untouched. */
bool emit_wide_opt_none(EmitCx *cx, MirValue value);
void emit_load_value(EmitCx *cx, MirValue value, const char *base);
/* Tells LLVM the integer `value` of slot `slot` (a parameter, then a capture) lies in the interval the entry-ranges step recorded. */
void emit_entry_assume(EmitCx *cx, MirValue value, uint32_t slot);
void emit_alt_payload_run(EmitCx *cx, const MirInst *inst, uint32_t *first, uint32_t *end, uint32_t *operand,
                          uint32_t *source);
/* After the cells are pooled: a held value that only becomes the payload of the `alt.new` after it is built where the
 * payload goes, so the move into the result is not written. */
void emit_wide_alias(EmitCx *cx);
/* The `getelementptr` of each such value's place in its cell, at the top of the function. */
void emit_wide_alias_cells(EmitCx *cx);
bool emit_wide_is_ret_cell(const EmitCx *cx, uint32_t cell);
bool emit_wide_move_leaves(EmitCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from, uint32_t count);
/* After an instruction is written: the loads of the leaves it read from cells, to go before it. */
void emit_wide_loads(EmitCx *cx);
bool emit_wide_edge_copies(const EmitCx *cx, const MirTerm *term, uint32_t index);
/* The block an edge to `block` reaches in the text: a block holding only `forget`s and a branch is not written. */
uint32_t emit_block_target(const EmitCx *cx, uint32_t block);
/* Fills `cx->forward` for the function being written. */
void emit_wide_copy_edge(EmitCx *cx, const MirTerm *term, uint32_t index);
bool emit_wide_return(EmitCx *cx, MirValue value);
bool emit_wide_held(const EmitCx *cx, MirValue value);
/* Writes `inst` on 32 bits when emit_narrow.c planned it that way; false for any other instruction. */
bool emit_narrow_inst(EmitCx *cx, const MirInst *inst);
bool emit_wide_result(EmitCx *cx, MirValue value, char *out, size_t capacity);
bool emit_wide_address(const EmitCx *cx, MirValue value, char *out, size_t capacity);
/* Whether two held values lie in one pooled cell, wherever in it: writing one can overwrite the other. */
bool emit_wide_shares_cell(const EmitCx *cx, MirValue first, MirValue second);
bool emit_wide_same_cell(const EmitCx *cx, MirValue first, MirValue second);

/* The one-block shape: a branch on `condition`, the code of its side, a join. */


/* Functions, declarations, passes, debug metadata, and assembly tables. */
/* Writes the terminator of block `from`; false with `cx->why` set when it cannot. */
/* The small blocks that carry the repeated edges of `term`. */
/* The phis of block `block`; `last` is the final piece number of every block. */

/* Plans what the current function carries in 32 bits (`cx->narrow`, `cx->low`; emit_narrow.c). Needs the edge
 * tables and the constants. */
void emit_plan_narrow(EmitCx *cx, MsArena *arena);
/* The `trunc` of what each edge of `term` hands a narrowed parameter. */
void emit_narrow_edges(EmitCx *cx, const MirTerm *term, uint32_t from);


/* Fills the edges-into-each-block tables of `cx` for the current function, in `arena`. */

/* Replaces every use of a value that only copies another register by the register, and drops the copy. */
void emit_forward_copies(MsStrBuild *body);

/* Drops the lines that define a register by a pure operation when nothing names the register. */
void emit_drop_dead_definitions(MsStrBuild *body);

/* Writes function `index` of the module; false with `cx->why` set when it cannot. */
bool emit_function(EmitCx *cx, uint32_t index);

/* Writes an external `declare` for function `index` (used by per-file CGUs for cross-CGU calls). */
void emit_function_decl(EmitCx *cx, uint32_t index);

bool emit_extern_param_types(EmitCx *cx, const MirExtern *def, uint32_t count, MsStrBuild *out);

/* Source places for fault tables: marks instructions with `!dbg !DILocation(line: <line>, column: <scope>)`
 * so LLVM writes `.loc file line scope` for each instruction, and `link_asm_tables_cgu` turns them into
 * line ranges. The column carries the module-wide scope number. */
struct EmitDebug {
  MsStrBuild nodes; /* the numbered metadata lines of the subprograms and locations */
  uint32_t next;    /* the next free metadata number */
  uint32_t subprogram; /* the subprogram of the function being written */
  uint32_t cached;  /* the DILocation node of `cached_line`/`cached_column`, 0 when none */
  uint32_t cached_line, cached_column, cached_scope;
  uint32_t *file_nodes;  /* per module file: its DIFile node, 0 until first used */
  uint32_t *block_nodes; /* per module file: the scope of the current function's lines from it, 0 until used */
  uint32_t nfiles;
  uint32_t basic_types[16]; /* per scalar MirTyKind: its DIBasicType node, 0 until used */
  uint32_t func_file;    /* the module file of the function being written, MIR_NONE when unknown */
};

void emit_debug_init(EmitDebug *debug);
void emit_debug_free(EmitDebug *debug);
/* Starts the subprogram of function `index` and returns its metadata number. */
uint32_t emit_debug_subprogram(EmitCx *cx, uint32_t index);
/* Puts the source place `loc` on the text written to `cx->out` since byte `from`. */
void emit_debug_place(EmitCx *cx, size_t from, MirLoc loc);
/* At the start of the entry block: a `llvm.dbg.value` for each by-value scalar parameter that has a source name. */
void emit_debug_params(EmitCx *cx);
/* The metadata that closes the module. */
void emit_debug_finish(const EmitCx *cx, MsSpan source);

/* Fault tables as assembly: scans `llc` assembly to place function/source labels and appends `MsTables` data. */


/* Rewrites `assembly` into `out` and appends the tables for one self-contained CGU `cgu` (its table symbol is
 * `cgu->table_symbol`; does not emit `MsTableSet`). `module` is renamed (mir_name_symbols) and `info` was made
 * before that. A function LLVM removed, or one that is not in this assembly, is left out of the tables. */
bool link_asm_tables_cgu(MsArena *arena, const MirModule *module, const MirCgu *cgu, const MirTableInfo *info,
                         MsSpan assembly, MsStrBuild *out, MsStrBuild *why);

/* Appends assembly defining `ms_tables` (`MsTableSet` ABI 4) referencing every symbol in `table_symbols[0..count-1]`. */
void link_asm_tables_set(const MsSpan *table_symbols, uint32_t count, MsStrBuild *out);

#endif
