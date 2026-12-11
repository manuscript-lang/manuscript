/* mir_depth.c: stack-depth guards for recursive/large-frame functions and stack cell/slot liveness & conflicts. */

#include "compiler/mirpass/pass_internal.h"

typedef struct DpRuntime { uint32_t alloc, free, grow; } DpRuntime;

typedef struct DpCells {
  int64_t *params;
  int64_t result, size;
} DpCells;

typedef struct DpEmit {
  MirModule *m;
  MirFunc *f;
  MirBlock block;
} DpEmit;

static MirValue dp_op(DpEmit *e, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty) {
  return mir_block_emit(e->m, e->f, &e->f->blocks.ptr[e->block], op, args, nargs, imm, ty, MIR_LOC_NONE);
}

static MirValue dp_int(DpEmit *e, int64_t n) {
  return dp_op(e, MOP_Const, NULL, 0, mir_imm_int(n), MIR_INT);
}

static MirValue dp_at(DpEmit *e, MirValue base, int64_t off) {
  if (off == 0) {
    return base;
  }
  const MirValue pair[2] = {base, dp_int(e, off)};
  return dp_op(e, MOP_PtrAdd, pair, 2, mir_imm_none(), MIR_PTR);
}

static MirValue dp_call(DpEmit *e, uint32_t ext, const MirValue *args, uint32_t nargs, MirTy ret) {
  return dp_op(e, MOP_Call, args, nargs, mir_imm_ext(ext), ret);
}

static uint32_t dp_rt_extern(MirModule *m, const char *name, const MirTy *params, uint32_t nparams, MirTy ret,
                             bool fresh) {
  const uint32_t ext = mir_extern_get(m, ms_span_of_text(name), params, nparams, ret, false, MR_NONE);
  if (fresh) {
    m->externs.ptr[ext].fresh = true;
  }
  return ext;
}

static DpCells dp_cells(MirModule *m, MirLayouts *lay, const MirFunc *f) {
  DpCells c = {.params = MS_ARENA_NEW_ARRAY(&m->arena, int64_t, f->nparams ? f->nparams : 1)};
  int64_t off = 0;
  for (uint32_t i = 0; i <= f->nparams; i++) {
    const MirTy ty = i < f->nparams ? f->params[i].ty : f->ret;
    const MirMemLayout mem = mir_type_mem(lay, ty);
    off = (off + mem.align - 1) / mem.align * mem.align;
    if (i < f->nparams) {
      c.params[i] = off;
    } else {
      c.result = off;
    }
    off += mem.size;
  }
  c.size = (off + 7) / 8 * 8;
  return c;
}

static uint32_t dp_shim(MirModule *m, uint32_t fi, const DpCells *cells) {
  const MirFunc *f = &m->funcs.ptr[fi];
  const MirParam ptr = {MIR_PTR, MM_BORROW};
  MirFunc shim;
  mir_func_init(m, &shim, mir_name_suffixed(m, f->name, ms_span_of_text(".grow")), &ptr, 1, MIR_VOID);
  shim.loc = f->loc;
  DpEmit e = {.m = m, .f = &shim, .block = 0};
  const MirValue block = shim.blocks.ptr[0].params.ptr[0].value;
  MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, f->nparams ? f->nparams : 1);
  for (uint32_t i = 0; i < f->nparams; i++) {
    const MirValue at = dp_at(&e, block, cells->params[i]);
    const MirOp op = f->params[i].mode == MM_BORROW ? MOP_Load : MOP_Take;
    args[i] = dp_op(&e, op, &at, 1, mir_imm_ty(f->params[i].ty), f->params[i].ty);
  }
  const MirValue result = dp_op(&e, MOP_Call, args, f->nparams, mir_imm_func(fi), f->ret);
  if (f->ret != MIR_VOID) {
    const MirValue put[2] = {dp_at(&e, block, cells->result), result};
    dp_op(&e, f->ret_borrowed ? MOP_Store : MOP_Put, put, 2, mir_imm_none(), MIR_NONE);
  }
  const MirValue done = dp_op(&e, MOP_Const, NULL, 0, mir_imm_none(), MIR_VOID);
  shim.blocks.ptr[0].term = (MirTerm){.kind = MT_RET, .value = done};
  shim.blocks.ptr[0].term_loc = MIR_LOC_NONE;
  return mir_add_func(m, &shim);
}

static void dp_grow_path(DpEmit *e, const DpRuntime *rt, uint32_t shim_id, const DpCells *cells,
                         const MirBlockParam *entry_params, MirBlock grow) {
  const MirFunc *f = e->f;
  const bool ret_borrowed = f->ret_borrowed;
  const MirTy ret = f->ret;
  const uint32_t nparams = f->nparams;
  e->block = grow;
  MirValue size = dp_int(e, cells->size > 8 ? cells->size : 8);
  const MirValue blk = dp_call(e, rt->alloc, &size, 1, MIR_PTR);
  for (uint32_t i = 0; i < nparams; i++) {
    const MirValue put[2] = {dp_at(e, blk, cells->params[i]), entry_params[i].value};
    dp_op(e, e->f->params[i].mode == MM_BORROW ? MOP_Store : MOP_Put, put, 2, mir_imm_none(), MIR_NONE);
  }
  const MirValue shim_addr = dp_op(e, MOP_FuncAddr, NULL, 0, mir_imm_func(shim_id), MIR_PTR);
  const MirValue call[2] = {shim_addr, blk};
  (void)dp_call(e, rt->grow, call, 2, MIR_VOID);
  MirValue out;
  if (ret == MIR_VOID) {
    out = dp_op(e, MOP_Const, NULL, 0, mir_imm_none(), MIR_VOID);
  } else {
    const MirValue at = dp_at(e, blk, cells->result);
    out = dp_op(e, ret_borrowed ? MOP_Load : MOP_Take, &at, 1, mir_imm_ty(ret), ret);
  }
  (void)dp_call(e, rt->free, &blk, 1, MIR_VOID);
  e->f->blocks.ptr[grow].term = (MirTerm){.kind = MT_RET, .value = out};
  e->f->blocks.ptr[grow].term_loc = MIR_LOC_NONE;
}

static bool dp_insert_enter(MirFunc *func) {
  MirBlockData *entry = &func->blocks.ptr[0];
  if (entry->insts.len > 0 && entry->insts.ptr[0].op == MOP_DepthEnter) {
    return false;
  }
  const MirInst enter = mir_inst(MOP_DepthEnter, mir_imm_none(), MIR_NONE, MIR_LOC_NONE, NULL, 0);
  mir_block_insert(entry, 0, &enter);
  return true;
}

#define DP_LARGE_FRAME 8192
#define DP_STUB_FRAME 16384

static int64_t dp_by_address(MirLayouts *lay, MirTy ty) {
  const uint32_t size = mir_type_mem(lay, ty).size;
  return size > 16 ? (int64_t)size : 0;
}

/* Bound on compiled frame size: slots, spilled values across blocks, and >2-word call args/results. */
static int64_t dp_frame_bound(MirLayouts *lay, const MirFunc *f) {
  int64_t bytes = 8 * (int64_t)f->values.len;
  for (size_t block = 0; block < f->blocks.len; block++) {
    const MirInstList *insts = &f->blocks.ptr[block].insts;
    for (size_t index = 0; index < insts->len; index++) {
      const MirInst *inst = &insts->ptr[index];
      if (inst->op == MOP_Slot) {
        bytes += inst->imm.tag == MI_INT ? inst->imm.i : (int64_t)mir_type_mem(lay, inst->imm.a).size;
      } else if (mir_op_is_call((MirOp)inst->op)) {
        for (uint32_t arg = 0; arg < inst->nargs; arg++) {
          bytes += dp_by_address(lay, mir_value_ty(f, inst->args[arg]));
        }
        bytes += inst->res != MIR_NONE ? dp_by_address(lay, mir_value_ty(f, inst->res)) : 0;
      }
    }
  }
  return bytes;
}

static void dp_attach_check(MirModule *m, MirFunc *f, int64_t bound, MirLoc loc, MirBlock grow, MirBlock cont,
                            const DpRuntime *rt, uint32_t shim_id, const DpCells *cells,
                            const MirBlockParam *params) {
  DpEmit e = {.m = m, .f = f, .block = 0};
  const MirValue low = dp_op(&e, MOP_StackNear, NULL, 0, mir_imm_int(bound), MIR_BOOL);
  f->blocks.ptr[0].insts.ptr[0].loc = loc;
  f->blocks.ptr[0].term = (MirTerm){.kind = MT_CONDBR, .value = low, .a = {.block = grow}, .b = {.block = cont}};
  f->blocks.ptr[0].term_loc = MIR_LOC_NONE;
  f->blocks.ptr[grow].cold = true;
  dp_grow_path(&e, rt, shim_id, cells, params, grow);
}

static void dp_expand(MirModule *m, MirLayouts *lay, uint32_t fi, int64_t bound, const DpRuntime *rt) {
  const DpCells cells = dp_cells(m, lay, &m->funcs.ptr[fi]);
  const uint32_t shim_id = dp_shim(m, fi, &cells);
  MirFunc *f = &m->funcs.ptr[fi];
  MirBlockData entry = f->blocks.ptr[0];
  f->blocks.ptr[0] = mir_block_empty();
  const MirBlock grow = mir_new_block(f);
  const MirBlock cont = mir_new_block(f);
  MirBlockData *cb = &f->blocks.ptr[cont];
  MirLoc entry_loc = MIR_LOC_NONE;
  for (uint32_t i = 1; i < entry.insts.len; i++) {
    if (mir_loc_none(entry_loc) && !mir_loc_none(entry.insts.ptr[i].loc) &&
        entry.insts.ptr[i].loc.line != 0) {
      entry_loc = entry.insts.ptr[i].loc;
    }
    mir_inst_list_push(&cb->insts, entry.insts.ptr[i]);
  }
  cb->term = entry.term;
  cb->term_loc = entry.term_loc;
  mir_inst_list_free(&entry.insts);
  f->blocks.ptr[0].params = entry.params;
  dp_attach_check(m, f, bound, entry_loc, grow, cont, rt, shim_id, &cells, entry.params.ptr);
}

static void dp_split(MirModule *m, MirLayouts *lay, uint32_t fi, int64_t bound, const DpRuntime *rt) {
  const DpCells cells = dp_cells(m, lay, &m->funcs.ptr[fi]);
  const uint32_t shim_id = dp_shim(m, fi, &cells);
  MirFunc body = m->funcs.ptr[fi];
  MirInstList *insts = &body.blocks.ptr[0].insts;
  for (uint32_t i = 1; i < insts->len; i++) {
    insts->ptr[i - 1] = insts->ptr[i];
  }
  insts->len--;
  body.name = mir_name_suffixed(m, body.name, ms_span_of_text(".body"));
  body.linkage = ML_INTERNAL;
  body.inline_hint = MINL_NEVER;
  const uint32_t body_id = mir_add_func(m, &body);
  MirFunc *f = &m->funcs.ptr[fi];
  MirFunc fresh;
  mir_func_init(m, &fresh, f->name, f->params, f->nparams, f->ret);
  f->blocks = fresh.blocks;
  f->values = fresh.values;
  f->names = fresh.names;
  f->scopes = fresh.scopes;
  f->exact = NULL;
  f->nexact = 0;
  f->facts = NULL;
  f->nfacts = 0;
  f->has_slot_result = f->has_close_exit = f->has_slot_close = false;
  f->raw_scratch = false;
  const MirBlock grow = mir_new_block(f);
  const MirBlock run = mir_new_block(f);
  const MirBlockParam *params = f->blocks.ptr[0].params.ptr;
  dp_attach_check(m, f, bound, MIR_LOC_NONE, grow, run, rt, shim_id, &cells, params);
  DpEmit e = {.m = m, .f = f, .block = run};
  MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, f->nparams ? f->nparams : 1);
  for (uint32_t i = 0; i < f->nparams; i++) {
    args[i] = params[i].value;
  }
  MirValue result = dp_op(&e, MOP_Call, args, f->nparams, mir_imm_func(body_id), f->ret);
  if (f->ret == MIR_VOID) {
    result = dp_op(&e, MOP_Const, NULL, 0, mir_imm_none(), MIR_VOID);
  }
  f->blocks.ptr[run].term = (MirTerm){.kind = MT_RET, .value = result};
  f->blocks.ptr[run].term_loc = MIR_LOC_NONE;
}

bool mir_depth_lower(MirModule *m) {
  MirLayouts lay;
  mir_layouts_init(&lay, m);
  MsArena scratch = ms_arena_new();
  uint32_t ntodo = 0;
  uint32_t *todo = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, m->funcs.len ? m->funcs.len : 1);
  int64_t *bounds = MS_ARENA_NEW_ARRAY(&scratch, int64_t, m->funcs.len ? m->funcs.len : 1);
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    const int64_t bound = f->blocks.len > 0 ? dp_frame_bound(&lay, f) : 0;
    if (f->blocks.len > 0 && bound > DP_LARGE_FRAME) {
      (void)dp_insert_enter(f);
    }
    if (f->blocks.len > 0 && f->blocks.ptr[0].insts.len > 0 && f->blocks.ptr[0].insts.ptr[0].op == MOP_DepthEnter) {
      todo[ntodo] = fi;
      bounds[ntodo++] = bound;
    }
  }
  if (ntodo == 0) {
    ms_arena_free(&scratch);
    mir_layouts_free(&lay);
    return false;
  }
  const MirTy int_param = MIR_INT, ptr_param = MIR_PTR, two_ptrs[2] = {MIR_PTR, MIR_PTR};
  const DpRuntime rt = {
    .alloc = dp_rt_extern(m, "msrt_alloc", &int_param, 1, MIR_PTR, true),
    .free = dp_rt_extern(m, "msrt_free", &ptr_param, 1, MIR_VOID, false),
    .grow = dp_rt_extern(m, "msrt_task_grow", two_ptrs, 2, MIR_VOID, false),
  };
  for (uint32_t k = 0; k < ntodo; k++) {
    if (m->funcs.ptr[todo[k]].kind == MFK_NORMAL && bounds[k] > DP_STUB_FRAME) {
      dp_split(m, &lay, todo[k], bounds[k], &rt);
    } else {
      dp_expand(m, &lay, todo[k], bounds[k], &rt);
    }
  }
  ms_arena_free(&scratch);
  mir_layouts_free(&lay);
  return true;
}

bool mir_depth_mark(MirModule *m) {
  if (m->funcs.len == 0) {
    return false;
  }
  MsArena scratch = ms_arena_new();
  bool *checked = mir_depth_breakers(&scratch, m);
  for (size_t k = 0; k < m->desc_glue.len; k++) {
    checked[m->desc_glue.ptr[k].eq] = true;
    checked[m->desc_glue.ptr[k].hash] = true;
  }
  bool changed = false;
  for (uint32_t f = 0; f < m->funcs.len; f++) {
    MirFunc *func = &m->funcs.ptr[f];
    if (func->blocks.len > 0 && checked[f]) {
      changed = dp_insert_enter(func) || changed;
    }
  }
  ms_arena_free(&scratch);
  return changed;
}
