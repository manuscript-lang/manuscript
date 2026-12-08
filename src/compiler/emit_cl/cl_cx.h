/* compiler/emit_cl/cl_cx.h: state and shared helpers for lowering MIR to Cranelift IR. */
#ifndef MS_COMPILER_EMIT_CL_CL_CX_H
#define MS_COMPILER_EMIT_CL_CL_CX_H

#include "base/arena.h"
#include "compiler/emit_cl/cranelift_inproc.h"
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_cgu.h"
#include "compiler/mir/mir_data.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"

#define CLX_DIRECT_BYTES 16
#define CLX_SHARED_ARGS 32u

typedef struct ClModule {
  const MirModule *module;
  const MirData *data;
  const MirCgu *cgu;
  bool multi, per_file;
  MirLayouts *layouts;
  cl *cl;
  cl_func *funcs;
  cl_func *externs;
  bool *extern_made;
  struct ClNamed {
    const char *name;
    cl_func func;
  } *named;
  uint32_t nnamed, cap_named;
  cl_data *syms;
  struct ClRuntimeData {
    MsSpan name;
    cl_data data;
  } *runtime;
  uint32_t nruntime, cap_runtime;
} ClModule;

typedef enum ClPost {
  CLX_POST_INT_OVERFLOW, CLX_POST_INT_RANGE, CLX_POST_DIV_ZERO, CLX_POST_REM_ZERO,
  CLX_POST_INDEX, CLX_POST_FAULT_POSTED, CLX_POST_COUNT
} ClPost;

typedef struct ClCell {
  bool wide, made, is_slot, has_incoming, local;
  cl_slot slot;
  cl_val addr, incoming;
  uint32_t *offsets;
  uint32_t bytes, def_block, last_use;
} ClCell;

typedef struct ClCx {
  ClModule *mod;
  const MirModule *module;
  const MirFunc *func;
  uint32_t index;
  MirLayouts *layouts;
  MsArena *arena;
  cl_fn *fb;
  const char *why;
  uint32_t wide_leaves;
  ClCell *cells;
  struct ClTemp { cl_slot slot; uint32_t bytes; } *temps;
  uint32_t ntemps, cap_temps, temps_used;
  struct ClPooled { cl_slot slot; uint32_t bytes; bool busy; } *pool;
  uint32_t npool, cap_pool;
  cl_val *regs;
  uint32_t *first;
  cl_block *blocks;
  cl_block cur;
  cl_val result_area;
  bool has_result_area, places;
  uint32_t scope_base, body_scope;
  cl_slot shared[CLX_SHARED_ARGS], area;
  uint32_t shared_bytes[CLX_SHARED_ARGS], area_bytes;
  bool shared_made[CLX_SHARED_ARGS], area_made;
  const bool *borrowed;
  uint32_t cur_block, cur_index;
} ClCx;

static inline MsSpan clx_leaves(ClCx *cx, MirTy type) { return mir_leaves(cx->layouts, type); }
static inline MirTy clx_value_type(const ClCx *cx, MirValue value) { return mir_value_ty(cx->func, value); }
static inline MsSpan clx_value_leaves(ClCx *cx, MirValue value) { return clx_leaves(cx, clx_value_type(cx, value)); }
static inline bool clx_is_indirect(ClCx *cx, MirTy type) { return mir_type_mem(cx->layouts, type).size > CLX_DIRECT_BYTES; }
static inline uint32_t clx_slot_bytes(ClCx *cx, MirTy type) { return mir_slot_bytes(cx->layouts, type); }
static inline cl_val clx_const(ClCx *cx, int64_t k) { return cl_i64const(cx->fb, k); }
static inline bool clx_is_wide(const ClCx *cx, MirValue value) { return cx->cells != NULL && cx->cells[value].wide; }

static inline cl_type clx_reg_type(MirLeaf leaf) {
  return leaf == MIR_LEAF_F64 || leaf == MIR_LEAF_F32 ? CL_F64 : (leaf == MIR_LEAF_I8 ? CL_I8 : CL_I64);
}

static inline cl_type clx_value_reg_type(ClCx *cx, MirValue value) {
  MsSpan leaves = clx_value_leaves(cx, value);
  return leaves.len == 1 ? clx_reg_type(leaves.ptr[0]) : CL_I64;
}

/* ---- leaves, memory, arithmetic, checked ops, strings (cl_ops.c) ---- */
cl_val clx_get(ClCx *cx, MirValue value, uint32_t leaf);
void clx_set(ClCx *cx, MirValue value, uint32_t leaf, cl_val reg);
static inline cl_val clx_arg(ClCx *cx, const MirInst *inst, uint32_t arg) { return clx_get(cx, inst->args[arg], 0); }
void clx_load_leaf(ClCx *cx, MirLeaf leaf, MirValue dst, uint32_t index, cl_val base, int32_t offset);
void clx_store_leaf(ClCx *cx, MirLeaf leaf, MirValue src, uint32_t index, cl_val base, int32_t offset);
void clx_leaves_at(ClCx *cx, MirValue value, cl_val base, bool load);
void clx_copy_leaf(ClCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from);
void clx_zero_leaf(ClCx *cx, MirValue dst, uint32_t index, MirLeaf leaf);
void clx_fault_if(ClCx *cx, cl_val condition, ClPost post, const cl_val *args, uint32_t nargs);
bool clx_scalar_op(ClCx *cx, const MirInst *inst, bool *handled);
bool clx_checked_op(ClCx *cx, const MirInst *inst, bool *handled);
bool clx_memory_op(ClCx *cx, const MirInst *inst, bool *handled);
bool clx_string_op(ClCx *cx, const MirInst *inst, bool *handled);

/* ---- calls, C ABI, closures, interfaces (cl_call.c) ---- */
void clx_frame_areas(ClCx *cx);
cl_type clx_rt_leaf_type(MirLeaf leaf, bool is_c);
void clx_c_scalar_param(cl *cl, cl_sig sig, MirLeaf leaf);
bool clx_c_sig(ClCx *cx, const MirExtern *def, cl_sig *out);
bool clx_call_op(ClCx *cx, const MirInst *inst, bool *handled);
bool clx_closure_op(ClCx *cx, const MirInst *inst, bool *handled);
bool clx_iface_op(ClCx *cx, const MirInst *inst, bool *handled);

/* ---- cells, branches, options, and function lowering (cl_func.c) ---- */
#define CLX_IF_WORDS 8u
typedef struct ClIf { cl_block then, join; uint32_t words; } ClIf;
ClIf clx_if_begin(ClCx *cx, cl_val condition, uint32_t words);
void clx_if_end(ClCx *cx, const ClIf *branch, const cl_val *values, cl_val *joined);
cl_val clx_cell(ClCx *cx, MirValue value);
void clx_copy_cell_bytes(ClCx *cx, MirValue value, cl_val base, bool load);
void clx_copy_run(ClCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from, uint32_t count);
void clx_zero_run(ClCx *cx, MirValue dst, uint32_t from, uint32_t count);
bool clx_option_op(ClCx *cx, const MirInst *inst, bool *handled);
bool clx_lower_function(ClCx *cx);

/* ---- module, static data, records, lists (cl_module.c) ---- */
cl_val clx_alloc(ClCx *cx, uint32_t bytes);
cl_func clx_extern_func(ClModule *mod, uint32_t external);
cl_sig clx_extern_signature(ClCx *cx, const MirExtern *def);
cl_func clx_runtime_func(ClModule *mod, const char *name, uint32_t nargs, bool has_result);
cl_func clx_post_func(ClModule *mod, ClPost post);
bool clx_data_op(ClCx *cx, const MirInst *inst, bool *handled);
bool clx_record_op(ClCx *cx, const MirInst *inst, bool *handled);
bool clx_list_op(ClCx *cx, const MirInst *inst, bool *handled);

#endif
