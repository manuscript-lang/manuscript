/* mir_depth.c: stack-depth guards for recursive/large-frame functions and stack cell/slot liveness & conflicts. */

#include "compiler/mir/mir_internal.h"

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
  return dp_op(e, MOP_IConst, NULL, 0, mir_imm_int(n), MIR_INT);
}

static MirValue dp_at(DpEmit *e, MirValue base, int64_t off) {
  if (off == 0) {
    return base;
  }
  const MirValue pair[2] = {base, dp_int(e, off)};
  return dp_op(e, MOP_PtrAdd, pair, 2, mir_imm_none(), MIR_PTR);
}

static MirValue dp_call(DpEmit *e, uint32_t ext, const MirValue *args, uint32_t nargs, MirTy ret) {
  return dp_op(e, MOP_CallRt, args, nargs, mir_imm_ext(ext), ret);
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
  const MirValue done = dp_op(&e, MOP_VoidConst, NULL, 0, mir_imm_none(), MIR_VOID);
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
    out = dp_op(e, MOP_VoidConst, NULL, 0, mir_imm_none(), MIR_VOID);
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
    result = dp_op(&e, MOP_VoidConst, NULL, 0, mir_imm_none(), MIR_VOID);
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

typedef struct DpCallGraph {
  uint32_t n;
  uint32_t *off, *to;
  const bool *indirect;
  const uint32_t *itargets;
  uint32_t nit;
} DpCallGraph;

static uint32_t dp_cg_nodes(const DpCallGraph *g) {
  return g->n + (g->indirect != NULL && g->nit > 0 ? 1u : 0u);
}

static uint32_t dp_cg_degree(const DpCallGraph *g, uint32_t v) {
  if (v == g->n) {
    return g->nit;
  }
  const uint32_t direct = g->off[v + 1] - g->off[v];
  return direct + (g->indirect != NULL && g->indirect[v] && g->nit > 0 ? 1u : 0u);
}

static uint32_t dp_cg_edge(const DpCallGraph *g, uint32_t v, uint32_t k) {
  if (v == g->n) {
    return g->itargets[k];
  }
  const uint32_t direct = g->off[v + 1] - g->off[v];
  return k < direct ? g->to[g->off[v] + k] : g->n;
}

static uint32_t dp_direct_callee(const MirInst *inst) {
  return inst->op == MOP_Call && inst->imm.tag == MI_FUNC ? inst->imm.a : UINT32_MAX;
}

static DpCallGraph dp_cg_direct(MsArena *arena, const MirModule *m) {
  DpCallGraph g = {.n = (uint32_t)m->funcs.len};
  g.off = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)g.n + 1);
  for (int pass = 0; pass < 2; pass++) {
    uint32_t total = 0;
    for (uint32_t fi = 0; fi < g.n; fi++) {
      g.off[fi] = total;
      const MirFunc *f = &m->funcs.ptr[fi];
      for (uint32_t b = 0; b < f->blocks.len; b++) {
        for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
          const uint32_t callee = dp_direct_callee(&f->blocks.ptr[b].insts.ptr[i]);
          if (callee != UINT32_MAX && pass == 1) g.to[total] = callee;
          total += callee != UINT32_MAX;
        }
      }
    }
    g.off[g.n] = total;
    if (pass == 0) g.to = MS_ARENA_NEW_ARRAY(arena, uint32_t, total ? total : 1);
  }
  return g;
}

static bool *dp_cg_cycle_breakers(MsArena *arena, const DpCallGraph *g, uint32_t entry) {
  const uint32_t n = dp_cg_nodes(g);
  uint8_t *state = MS_ARENA_NEW_ARRAY(arena, uint8_t, n);
  bool *out = MS_ARENA_NEW_ARRAY(arena, bool, n);
  uint32_t *sv = MS_ARENA_NEW_ARRAY(arena, uint32_t, n);
  uint32_t *sk = MS_ARENA_NEW_ARRAY(arena, uint32_t, n);
  const uint32_t first = entry == MIR_NONE ? 0u : 1u;
  for (uint32_t r = 0; r < g->n + first; r++) {
    const uint32_t root = first == 1 ? (r == 0 ? entry : r - 1) : r;
    if (state[root] != 0) {
      continue;
    }
    state[root] = 1;
    sv[0] = root;
    sk[0] = 0;
    uint32_t depth = 1;
    while (depth > 0) {
      const uint32_t v = sv[depth - 1];
      if (sk[depth - 1] >= dp_cg_degree(g, v)) {
        state[v] = 2;
        depth--;
        continue;
      }
      const uint32_t w = dp_cg_edge(g, v, sk[depth - 1]++);
      if (state[w] == 0) {
        state[w] = 1;
        sv[depth] = w;
        sk[depth++] = 0;
      } else if (state[w] == 1) {
        out[w == g->n ? v : w] = true;
      }
    }
  }
  return out;
}

static bool dp_has_indirect_call(const MirModule *m, const MirFunc *f) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      if (inst->op == MOP_CallInd || inst->op == MOP_CallMethod) {
        return true;
      }
      if (inst->op == MOP_Call && inst->imm.tag == MI_FUNC && inst->imm.a < m->funcs.len &&
          m->funcs.ptr[inst->imm.a].linkage == ML_IMPORT) {
        return true;
      }
      if (inst->op == MOP_CallRt && inst->imm.tag == MI_EXT) {
        const MirExtern *ext = &m->externs.ptr[inst->imm.a];
        if (!ext->leaf && !ext->pure && ext->role != MR_UNWINDING) {
          return true;
        }
      }
    }
  }
  return false;
}

/* The functions that keep a `depth.enter`: one per cycle of the call graph, where indirect calls reach every function
 * whose address is taken. A cycle then always crosses a check, so the stack stays bounded. */
bool *mir_depth_breakers(MsArena *arena, const MirModule *m) {
  DpCallGraph g = dp_cg_direct(arena, m);
  uint32_t *itargets = MS_ARENA_NEW_ARRAY(arena, uint32_t, m->funcs.len + 2 * m->desc_glue.len);
  bool *indirect = MS_ARENA_NEW_ARRAY(arena, bool, m->funcs.len);
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    indirect[i] = dp_has_indirect_call(m, &m->funcs.ptr[i]);
    if (m->funcs.ptr[i].kind != MFK_NORMAL || m->funcs.ptr[i].linkage == ML_EXPORT) {
      itargets[g.nit++] = i;
    }
  }
  for (size_t k = 0; k < m->desc_glue.len; k++) {
    itargets[g.nit++] = m->desc_glue.ptr[k].eq;
    itargets[g.nit++] = m->desc_glue.ptr[k].hash;
  }
  g.indirect = indirect;
  g.itargets = itargets;
  return dp_cg_cycle_breakers(arena, &g, m->entry);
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

/* ---- stack slot & held-cell liveness and interference ---- */

typedef enum Access { ACCESS_READ, ACCESS_WRITE, ACCESS_DERIVE, ACCESS_ESCAPE } Access;

bool mir_extern_pins_argument(const MirExtern *external) {
  return external->role == MR_BORROWS_ARGUMENT || external->role == MR_VIEW_RESULT;
}

static Access access_of(const MirModule *module, const MirInst *inst, uint32_t arg) {
  switch ((MirOp)inst->op) {
  case MOP_Load: case MOP_Take: case MOP_PtrLoadU: return arg == 0 ? ACCESS_READ : ACCESS_ESCAPE;
  case MOP_Store: case MOP_Put: case MOP_PtrStoreU: return arg == 0 ? ACCESS_WRITE : ACCESS_ESCAPE;
  case MOP_PtrField: case MOP_PtrAdd: return arg == 0 ? ACCESS_DERIVE : ACCESS_ESCAPE;
  case MOP_MemCopy: return arg == 0 ? ACCESS_WRITE : ACCESS_READ;
  case MOP_Call: case MOP_CallInd: case MOP_CallMethod: return ACCESS_WRITE;
  case MOP_CallRt:
    return inst->imm.tag == MI_EXT && !mir_extern_pins_argument(&module->externs.ptr[inst->imm.a])
               ? ACCESS_WRITE : ACCESS_ESCAPE;
  default: return ACCESS_ESCAPE;
  }
}

typedef struct Scan {
  uint32_t *owner;
  bool *bad, *wide;
  const bool *values, *fixed;
} Scan;

static bool is_cell_value(const Scan *scan, uint32_t object) {
  return scan->values != NULL && scan->values[object];
}

static bool find_slots(const MirFunc *func, const bool *values, uint32_t *owner) {
  bool any = false;
  for (size_t value = 0; value < func->values.len; value++) {
    owner[value] = values != NULL && values[value] ? (uint32_t)value : MIR_NONE;
    any = any || owner[value] != MIR_NONE;
  }
  for (size_t block = 0; block < func->blocks.len; block++) {
    const MirInstList *insts = &func->blocks.ptr[block].insts;
    for (size_t index = 0; index < insts->len; index++) {
      const MirInst *inst = &insts->ptr[index];
      if (((inst->op == MOP_Slot && inst->imm.tag == MI_TY) || inst->op == MOP_StrData) &&
          inst->res != MIR_NONE) {
        owner[inst->res] = inst->res;
        any = true;
      }
    }
  }
  return any;
}

static void derive_owners(const MirModule *module, const MirFunc *func, Scan *scan) {
  uint32_t *owner = scan->owner;
  for (bool grew = true; grew;) {
    grew = false;
    for (size_t block = 0; block < func->blocks.len; block++) {
      const MirInstList *insts = &func->blocks.ptr[block].insts;
      for (size_t index = 0; index < insts->len; index++) {
        const MirInst *inst = &insts->ptr[index];
        if (inst->res == MIR_NONE || inst->nargs == 0 || owner[inst->res] != MIR_NONE) {
          continue;
        }
        if ((MirOp)inst->op == MOP_Select && inst->nargs == 3) {
          const uint32_t first = owner[inst->args[1]], second = owner[inst->args[2]];
          if (first == MIR_NONE && second == MIR_NONE) {
            continue;
          }
          if (first != MIR_NONE && second != MIR_NONE && first != second) {
            scan->bad[first] = scan->bad[second] = true;
          }
          owner[inst->res] = first != MIR_NONE ? first : second;
          grew = true;
        } else if (owner[inst->args[0]] != MIR_NONE && access_of(module, inst, 0) == ACCESS_DERIVE) {
          owner[inst->res] = owner[inst->args[0]];
          grew = true;
        }
      }
    }
  }
}

static void scan_inst(const MirModule *module, const Scan *scan, const MirInst *inst) {
  const bool select = (MirOp)inst->op == MOP_Select && inst->nargs == 3;
  for (uint32_t index = 0; index < inst->nargs; index++) {
    const uint32_t slot = scan->owner[inst->args[index]];
    if (slot == MIR_NONE || is_cell_value(scan, slot)) {
      continue;
    }
    if (select && index > 0) {
      scan->wide[slot] = true;
      continue;
    }
    const Access how = access_of(module, inst, index);
    switch ((MirOp)inst->op) {
    case MOP_Load: case MOP_Take: case MOP_Store: case MOP_Put: case MOP_PtrField: case MOP_MemCopy: break;
    case MOP_PtrAdd:
      if (index == 0 && inst->nargs == 2 && scan->fixed[inst->args[1]]) {
        break;
      }
      scan->wide[slot] = true;
      break;
    default: scan->wide[slot] = true;
    }
    if ((how == ACCESS_DERIVE && index > 0) || how == ACCESS_ESCAPE) {
      scan->bad[slot] = true;
    }
  }
}

typedef struct Live {
  uint32_t words;
  uint64_t *in, *out, *gen, *kill;
} Live;

static uint64_t *row(uint64_t *rows, const Live *live, size_t block) { return rows + block * live->words; }
static void set_bit(uint64_t *bits, uint32_t number) { bits[number / 64] |= (uint64_t)1 << (number % 64); }
static bool has_bit(const uint64_t *bits, uint32_t number) { return (bits[number / 64] >> (number % 64) & 1) != 0; }

#define MAX_LIVE_WORDS ((size_t)1 << 22)

typedef struct Walk {
  const MirFunc *func;
  const uint32_t *owner, *ordinal;
  const Live *live;
  uint32_t words;
  uint64_t *conflict;
  MirCellDeath *deaths;
  uint32_t ndeaths;
} Walk;

static void add_conflict(const Walk *walk, uint32_t a, uint32_t b) {
  if (a != b) {
    set_bit(walk->conflict + (size_t)a * walk->words, b);
    set_bit(walk->conflict + (size_t)b * walk->words, a);
  }
}

static void conflict_with(const Walk *walk, uint32_t object, const uint64_t *set) {
  for (uint32_t word = 0; word < walk->words; word++) {
    for (uint64_t bits = set[word]; bits != 0; bits &= bits - 1) {
      add_conflict(walk, object, word * 64 + (uint32_t)__builtin_ctzll(bits));
    }
  }
}

static void visit_term_val(const uint32_t *owner, const uint32_t *ordinal, uint64_t *set, const Scan *scan,
                           MirValue val) {
  const uint32_t o = owner[val];
  if (o == MIR_NONE) {
    return;
  }
  if (set != NULL) {
    set_bit(set, ordinal[o]);
  }
  if (scan != NULL && !is_cell_value(scan, o)) {
    scan->bad[o] = true;
  }
}

static void visit_term_values(const uint32_t *owner, const uint32_t *ordinal, uint64_t *set, const Scan *scan,
                              const MirTerm *term) {
  if ((term->kind == MT_CONDBR || term->kind == MT_SWITCH || term->kind == MT_RET) && term->value != MIR_NONE) {
    visit_term_val(owner, ordinal, set, scan, term->value);
  }
  const uint32_t ntargets = mir_term_ntargets(term);
  for (uint32_t i = 0; i < ntargets; i++) {
    const MirTarget *target = mir_term_target_const(term, i);
    for (uint32_t a = 0; a < target->nargs; a++) {
      visit_term_val(owner, ordinal, set, scan, target->args[a]);
    }
  }
}

static void walk_edges(const Walk *walk, uint32_t block, uint64_t *scratch) {
  const MirBlockData *data = &walk->func->blocks.ptr[block];
  for (uint32_t target = 0; target < mir_term_ntargets(&data->term); target++) {
    const MirTarget *edge = mir_term_target_const(&data->term, target);
    const MirBlockData *next = &walk->func->blocks.ptr[edge->block];
    for (uint32_t word = 0; word < walk->words; word++) {
      scratch[word] = row(walk->live->in, walk->live, edge->block)[word];
    }
    for (uint32_t param = 0; param < next->params.len; param++) {
      const MirValue value = next->params.ptr[param].value;
      if (walk->owner[value] == value) {
        set_bit(scratch, walk->ordinal[value]);
      }
    }
    for (uint32_t param = 0; param < next->params.len; param++) {
      const MirValue value = next->params.ptr[param].value;
      if (walk->owner[value] != value) {
        continue;
      }
      const uint32_t object = walk->ordinal[value];
      conflict_with(walk, object, scratch);
      for (uint32_t arg = 0; arg < edge->nargs; arg++) {
        const uint32_t owner = walk->owner[edge->args[arg]];
        if (owner != MIR_NONE && arg != param) {
          add_conflict(walk, object, walk->ordinal[owner]);
        }
      }
    }
  }
}

static void walk_block(Walk *walk, uint32_t block, uint64_t *set) {
  const MirBlockData *data = &walk->func->blocks.ptr[block];
  for (uint32_t word = 0; word < walk->words; word++) {
    set[word] = row(walk->live->out, walk->live, block)[word];
  }
  visit_term_values(walk->owner, walk->ordinal, set, NULL, &data->term);
  for (size_t index = data->insts.len; index-- > 0;) {
    const MirInst *inst = &data->insts.ptr[index];
    if (inst->res != MIR_NONE && walk->owner[inst->res] == inst->res) {
      const uint32_t object = walk->ordinal[inst->res];
      conflict_with(walk, object, set);
      const bool call = mir_op_is_call((MirOp)inst->op);
      for (uint32_t arg = 0; call && arg < inst->nargs; arg++) {
        const uint32_t owner = walk->owner[inst->args[arg]];
        if (owner != MIR_NONE) {
          add_conflict(walk, object, walk->ordinal[owner]);
        }
      }
      set[object / 64] &= ~((uint64_t)1 << (object % 64));
    }
    for (uint32_t arg = 0; arg < inst->nargs; arg++) {
      const uint32_t owner = walk->owner[inst->args[arg]];
      if (owner != MIR_NONE) {
        if (walk->deaths != NULL && !has_bit(set, walk->ordinal[owner])) {
          walk->deaths[walk->ndeaths++] = (MirCellDeath){block, (uint32_t)index, walk->ordinal[owner]};
        }
        set_bit(set, walk->ordinal[owner]);
      }
    }
  }
  for (uint32_t param = 0; param < data->params.len; param++) {
    const MirValue value = data->params.ptr[param].value;
    if (walk->owner[value] == value) {
      conflict_with(walk, walk->ordinal[value], set);
    }
  }
}

bool mir_cell_conflicts(MsArena *arena, const MirModule *module, const MirFunc *func, const bool *values,
                        bool want_deaths, MirCellMap *map) {
  const size_t count = func->values.len + 1;
  uint32_t *owner = MS_ARENA_NEW_ARRAY(arena, uint32_t, count);
  if (!find_slots(func, values, owner)) {
    return false;
  }
  bool *bad = MS_ARENA_NEW_ARRAY(arena, bool, count);
  bool *wide = MS_ARENA_NEW_ARRAY(arena, bool, count);
  bool *fixed = MS_ARENA_NEW_ARRAY(arena, bool, count);
  for (size_t block = 0; block < func->blocks.len; block++) {
    const MirInstList *insts = &func->blocks.ptr[block].insts;
    for (size_t index = 0; index < insts->len; index++) {
      if (insts->ptr[index].op == MOP_IConst && insts->ptr[index].res != MIR_NONE) {
        fixed[insts->ptr[index].res] = true;
      }
    }
  }
  Scan scan = {owner, bad, wide, values, fixed};
  derive_owners(module, func, &scan);
  uint32_t *ordinal = MS_ARENA_NEW_ARRAY(arena, uint32_t, count);
  uint32_t *object_value = MS_ARENA_NEW_ARRAY(arena, uint32_t, count);
  uint32_t nobjects = 0;
  for (size_t value = 0; value < func->values.len; value++) {
    ordinal[value] = MIR_NONE;
    if (owner[value] == value) {
      ordinal[value] = nobjects;
      object_value[nobjects++] = (uint32_t)value;
    }
  }
  for (size_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (size_t index = 0; index < data->insts.len; index++) {
      scan_inst(module, &scan, &data->insts.ptr[index]);
    }
    visit_term_values(scan.owner, NULL, NULL, &scan, &data->term);
  }
  Live live = {.words = (nobjects + 63) / 64};
  if ((live.words + 1) * (func->blocks.len + nobjects + 1) > MAX_LIVE_WORDS) {
    return false;
  }
  const size_t cells = live.words * func->blocks.len + 1;
  live.in = MS_ARENA_NEW_ARRAY(arena, uint64_t, cells);
  live.out = MS_ARENA_NEW_ARRAY(arena, uint64_t, cells);
  live.gen = MS_ARENA_NEW_ARRAY(arena, uint64_t, cells);
  live.kill = MS_ARENA_NEW_ARRAY(arena, uint64_t, cells);
  uint64_t *term_set = MS_ARENA_NEW_ARRAY(arena, uint64_t, live.words + 1);
  for (size_t block = 0; block < func->blocks.len; block++) {
    uint64_t *gen = row(live.gen, &live, block), *kill = row(live.kill, &live, block);
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t param = 0; param < data->params.len; param++) {
      const MirValue value = data->params.ptr[param].value;
      if (owner[value] == value) {
        set_bit(kill, ordinal[value]);
      }
    }
    for (size_t index = 0; index < data->insts.len; index++) {
      const MirInst *inst = &data->insts.ptr[index];
      for (uint32_t arg = 0; arg < inst->nargs; arg++) {
        const uint32_t object = owner[inst->args[arg]];
        if (object != MIR_NONE && !has_bit(kill, ordinal[object])) {
          set_bit(gen, ordinal[object]);
        }
      }
      if (inst->res != MIR_NONE && owner[inst->res] == inst->res) {
        set_bit(kill, ordinal[inst->res]);
      }
    }
    __builtin_memset(term_set, 0, sizeof(uint64_t) * live.words);
    visit_term_values(owner, ordinal, term_set, NULL, &data->term);
    for (uint32_t word = 0; word < live.words; word++) {
      gen[word] |= term_set[word] & ~kill[word];
    }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t block = func->blocks.len; block-- > 0;) {
      const MirTerm *term = &func->blocks.ptr[block].term;
      uint64_t *out = row(live.out, &live, block);
      for (uint32_t target = 0; target < mir_term_ntargets(term); target++) {
        const uint64_t *next = row(live.in, &live, mir_term_target_const(term, target)->block);
        for (uint32_t word = 0; word < live.words; word++) {
          out[word] |= next[word];
        }
      }
      uint64_t *in = row(live.in, &live, block);
      const uint64_t *gen = row(live.gen, &live, block), *kill = row(live.kill, &live, block);
      for (uint32_t word = 0; word < live.words; word++) {
        const uint64_t updated = gen[word] | (out[word] & ~kill[word]);
        changed = changed || updated != in[word];
        in[word] = updated;
      }
    }
  }
  uint64_t *rows = MS_ARENA_NEW_ARRAY(arena, uint64_t, (size_t)nobjects * live.words + 1);
  uint32_t operands = 0;
  for (uint32_t block = 0; want_deaths && block < func->blocks.len; block++) {
    for (size_t index = 0; index < func->blocks.ptr[block].insts.len; index++) {
      operands += func->blocks.ptr[block].insts.ptr[index].nargs;
    }
  }
  MirCellDeath *deaths = want_deaths ? MS_ARENA_NEW_ARRAY(arena, MirCellDeath, (size_t)operands + 1) : NULL;
  Walk walk = {func, owner, ordinal, &live, live.words, rows, deaths, 0};
  uint64_t *set = MS_ARENA_NEW_ARRAY(arena, uint64_t, live.words + 1);
  uint64_t *scratch = MS_ARENA_NEW_ARRAY(arena, uint64_t, live.words + 1);
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    walk_block(&walk, block, set);
    walk_edges(&walk, block, scratch);
  }
  bool *keep = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)nobjects + 1);
  bool *promotable = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)nobjects + 1);
  for (uint32_t object = 0; object < nobjects; object++) {
    const uint32_t value = object_value[object];
    keep[object] = !bad[value];
    promotable[object] = !wide[value] && !bad[value] && !is_cell_value(&scan, value);
  }
  *map = (MirCellMap){.nobjects = nobjects, .words = live.words, .value = object_value, .ordinal = ordinal,
                      .conflict = rows, .shareable = keep, .promotable = promotable, .deaths = deaths,
                      .ndeaths = walk.ndeaths};
  return true;
}
