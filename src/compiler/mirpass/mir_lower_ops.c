/* compiler/mirpass/mir_lower_ops.c: MIR pipeline driver and lowering of clone, drop, and container ops. */
#include "compiler/mirpass/mir_pipeline.h"

#include "base/strbuild.h"
#include "compiler/mirpass/pass_internal.h"

typedef enum LowerKind { LK_PLAIN, LK_STR, LK_OBJ, LK_GLUE } LowerKind;

typedef struct LowerCx {
  MirModule *module;
  const MirGlue *glue;
  MirLayouts layouts;
  uint32_t string_clone, string_free, obj_clone, obj_drop, alloc;
  MirTyList release_tys;
  MirIdList release_fns;
  const bool *str_literal;
} LowerCx;

static uint32_t rt_extern(LowerCx *cx, uint32_t *cache, const char *name, const MirTy *params, uint32_t count,
                          MirTy ret) {
  if (cache != NULL && *cache != MIR_NONE) return *cache;
  MirParam buf[2];
  for (uint32_t i = 0; i < count && i < 2; i++) buf[i] = (MirParam){params[i], MM_BORROW};
  const MirExtern def = {.name = mir_name(cx->module, ms_span_of_text(name)), .params = buf, .nparams = count,
                         .ret = ret, .fresh = ret != MIR_VOID, .leaf = true, .role = MR_NONE};
  const uint32_t id = mir_extern_intern(cx->module, &def);
  if (cache != NULL) *cache = id;
  return id;
}

static MirValue add(LowerCx *cx, MirFunc *func, MirInstList *out, MirOp op, const MirValue *args, uint32_t count,
                    MirImm imm, MirTy ty, MirLoc loc) {
  const MirValue result = ty == MIR_NONE ? MIR_NONE : mir_new_value(func, ty);
  mir_inst_list_push(out, mir_inst(op, imm, result, loc, mir_args_copy(cx->module, args, count), count));
  return result;
}
static MirValue add_bin(LowerCx *cx, MirFunc *func, MirInstList *out, MirOp op, MirValue a, MirValue b, MirImm imm,
                        MirTy ty, MirLoc loc) {
  const MirValue args[2] = {a, b};
  return add(cx, func, out, op, args, 2, imm, ty, loc);
}
static MirValue add_ptr_add(LowerCx *cx, MirFunc *func, MirInstList *out, MirValue base, int64_t off, MirLoc loc) {
  return add_bin(cx, func, out, MOP_PtrAdd, base, add(cx, func, out, MOP_Const, NULL, 0, mir_imm_int(off), MIR_INT, loc),
                 mir_imm_none(), MIR_PTR, loc);
}
static void to_call_rt(MirInst *inst, uint32_t ext) { inst->op = MOP_Call; inst->imm = mir_imm_ext(ext); }
static void to_call(MirInst *inst, uint32_t func) { inst->op = MOP_Call; inst->imm = mir_imm_func(func); }
static void commit_block(MirBlockData *block, MirInstList *out, bool changed) {
  if (changed) mir_block_set_insts(block, out); else mir_inst_list_free(out);
}

static void lower_list_drops(LowerCx *cx, MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList out = {0};
    bool changed = false;
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      MirInst inst = func->blocks.ptr[bi].insts.ptr[ii];
      const bool set = inst.op == MOP_ListSetU;
      const bool last = inst.op == MOP_ListDropLast && !(inst.imm.tag == MI_INT && inst.imm.i == 1);
      const MirTy elem = (set || last) ? mir_ty_data(cx->module, mir_value_ty(func, inst.args[0]))->elem : MIR_NONE;
      if ((set || last) && mir_needs_drop(cx->module, elem)) {
        MirValue at = inst.args[1];
        if (!set) {
          const MirValue len = add(cx, func, &out, MOP_Leaf, inst.args, 1, mir_imm_kind(MWD_LEN), MIR_INT, inst.loc);
          const MirValue one = add(cx, func, &out, MOP_Const, NULL, 0, mir_imm_int(1), MIR_INT, inst.loc);
          at = add_bin(cx, func, &out, MOP_ISub, len, one, mir_imm_none(), MIR_INT, inst.loc);
        }
        const MirValue old = add_bin(cx, func, &out, MOP_ListGetU, inst.args[0], at, mir_imm_none(), elem, inst.loc);
        (void)add(cx, func, &out, MOP_Drop, &old, 1, mir_imm_none(), MIR_NONE, inst.loc);
        if (!set) inst.imm = mir_imm_int(1);
        changed = true;
      }
      mir_inst_list_push(&out, inst);
    }
    commit_block(&func->blocks.ptr[bi], &out, changed);
  }
}

/* A record owns the storage of its array fields: a block `TypeNew` allocates and moves the array into, and `TypeSet`
 * overwrites in place (the old elements are already released). The record keeps the block's address, so reading
 * `record.cells[i]` is the frame array's address arithmetic. */
static bool hold_array_fields(LowerCx *cx, MirFunc *func, MirInstList *out, MirInst *inst) {
  const bool set = inst->op == MOP_TypeSet;
  const MirTy record = set ? mir_value_ty(func, inst->args[0]) : MIR_NONE;
  const MirTypeDef *def = set ? &cx->module->type_defs.ptr[mir_ty_data(cx->module, record)->id] : &cx->module->type_defs.ptr[inst->imm.a];
  MirValue *args = NULL;
  for (uint32_t a = set ? 1 : 0; a < inst->nargs; a++) {
    const MirTy array = mir_value_ty(func, inst->args[a]);
    if (mir_ty_data(cx->module, array)->kind != MK_ARRAY) continue;
    const uint32_t field = set ? inst->imm.b : a;
    if (field >= def->nfields || def->fields[field].ty != array || def->fields[field].borrowed) continue;
    if (args == NULL) args = mir_args_copy(cx->module, inst->args, inst->nargs);
    const uint32_t bytes = mir_type_mem(&cx->layouts, mir_ty_data(cx->module, array)->elem).size * mir_ty_data(cx->module, array)->id;
    const MirValue size = add(cx, func, out, MOP_Const, NULL, 0, mir_imm_int(bytes), MIR_INT, inst->loc);
    MirValue block;
    if (set) {
      block = add(cx, func, out, MOP_TypeGet, inst->args, 1, inst->imm, array, inst->loc);
    } else {
      const MirTy int_p = MIR_INT;
      block = add(cx, func, out, MOP_Call, &size, 1, mir_imm_ext(rt_extern(cx, &cx->alloc, "msrt_alloc", &int_p, 1, MIR_PTR)), array, inst->loc);
    }
    const MirValue copy[3] = {block, inst->args[a], size};
    (void)add(cx, func, out, MOP_MemCopy, copy, 3, mir_imm_none(), MIR_NONE, inst->loc);
    (void)add(cx, func, out, MOP_Forget, &inst->args[a], 1, mir_imm_none(), MIR_NONE, inst->loc);
    args[a] = block;
  }
  if (args != NULL) inst->args = args;
  return args != NULL;
}

/* An array is the address of its inline storage: an element is at `index * stride`, and a set drops the old one. */
static void lower_array_ops(LowerCx *cx, MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList out = {0};
    bool changed = false;
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      const MirInst inst = func->blocks.ptr[bi].insts.ptr[ii];
      const bool clone = inst.op == MOP_Clone && mir_ty_data(cx->module, mir_value_ty(func, inst.args[0]))->kind == MK_ARRAY;
      if (inst.op == MOP_TypeNew || inst.op == MOP_TypeSet) {
        MirInst held = inst;
        if (hold_array_fields(cx, func, &out, &held)) changed = true;
        mir_inst_list_push(&out, held);
        continue;
      }
      if (inst.op != MOP_ArrayGet && inst.op != MOP_ArraySet && !clone) { mir_inst_list_push(&out, inst); continue; }
      const MirTy array = mir_value_ty(func, inst.args[0]);
      const MirTy elem = mir_ty_data(cx->module, array)->elem;
      if (clone) {
        const uint32_t bytes = mir_type_mem(&cx->layouts, elem).size * mir_ty_data(cx->module, array)->id;
        mir_inst_list_push(&out, mir_inst(MOP_Slot, mir_imm_int(bytes), inst.res, inst.loc, mir_args_copy(cx->module, NULL, 0), 0));
        const MirValue pair[2] = {inst.args[0], inst.res};
        if (mir_needs_drop(cx->module, elem)) {
          const uint32_t glue = mir_glue_find(cx->glue, MG_CLONE, array, 0);
          mir_inst_list_push(&out, mir_inst(MOP_Call, mir_imm_func(glue), MIR_NONE, inst.loc, mir_args_copy(cx->module, pair, 2), 2));
        } else {
          const MirValue size = add(cx, func, &out, MOP_Const, NULL, 0, mir_imm_int(bytes), MIR_INT, inst.loc);
          const MirValue args[3] = {inst.res, inst.args[0], size};
          (void)add(cx, func, &out, MOP_MemCopy, args, 3, mir_imm_none(), MIR_NONE, inst.loc);
        }
        changed = true;
        continue;
      }
      const MirValue stride = add(cx, func, &out, MOP_Const, NULL, 0, mir_imm_int(mir_type_mem(&cx->layouts, elem).size), MIR_INT, inst.loc);
      const MirValue offset = add_bin(cx, func, &out, MOP_IMul, inst.args[1], stride, mir_imm_none(), MIR_INT, inst.loc);
      const MirValue at = add_bin(cx, func, &out, MOP_PtrAdd, inst.args[0], offset, mir_imm_none(), MIR_PTR, inst.loc);
      changed = true;
      if (inst.op == MOP_ArrayGet) {
        mir_inst_list_push(&out, mir_inst(MOP_Load, mir_imm_ty(elem), inst.res, inst.loc, mir_args_copy(cx->module, &at, 1), 1));
        continue;
      }
      const bool owns = mir_needs_drop(cx->module, elem);
      if (owns) {
        const MirValue old = add(cx, func, &out, MOP_Take, &at, 1, mir_imm_ty(elem), elem, inst.loc);
        (void)add(cx, func, &out, MOP_Drop, &old, 1, mir_imm_none(), MIR_NONE, inst.loc);
      }
      const MirValue stored[2] = {at, inst.args[2]};
      (void)add(cx, func, &out, owns ? MOP_Put : MOP_Store, stored, 2, mir_imm_none(), MIR_NONE, inst.loc);
    }
    commit_block(&func->blocks.ptr[bi], &out, changed);
  }
}

static void lower_str_drops(LowerCx *cx, MirFunc *func) {
  MirValue slot = MIR_NONE;
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList out = {0};
    bool changed = false;
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      const MirInst held = func->blocks.ptr[bi].insts.ptr[ii];
      if (held.op != MOP_Drop || mir_value_ty(func, held.args[0]) != MIR_STR) { mir_inst_list_push(&out, held); continue; }
      changed = true;
      if (slot == MIR_NONE) slot = mir_new_value(func, MIR_PTR);
      const MirValue value = held.args[0];
      (void)add_bin(cx, func, &out, MOP_Store, slot, value, mir_imm_none(), MIR_NONE, held.loc);
      const MirValue tag_at = add_ptr_add(cx, func, &out, slot, 8, held.loc);
      const MirValue word = add(cx, func, &out, MOP_Load, &tag_at, 1, mir_imm_ty(MIR_INT), MIR_INT, held.loc);
      const MirValue tag = add_bin(cx, func, &out, MOP_Shift, word,
                                   add(cx, func, &out, MOP_Const, NULL, 0, mir_imm_int(62), MIR_INT, held.loc),
                                   mir_imm_kind(MSH_USHR), MIR_INT, held.loc);
      const MirValue owns = add_bin(cx, func, &out, MOP_ICmp, tag,
                                    add(cx, func, &out, MOP_Const, NULL, 0, mir_imm_int(0), MIR_INT, held.loc),
                                    mir_imm_cc(MCC_EQ), MIR_BOOL, held.loc);
      (void)add_bin(cx, func, &out, MOP_DropIf, owns, value, mir_imm_none(), MIR_NONE, held.loc);
    }
    commit_block(&func->blocks.ptr[bi], &out, changed);
  }
  if (slot != MIR_NONE) {
    const MirInst made = mir_inst(MOP_Slot, mir_imm_ty(MIR_STR), slot, func->loc, mir_args_copy(cx->module, NULL, 0), 0);
    mir_block_insert(&func->blocks.ptr[0], mir_entry_insert_at(func), &made);
  }
}

static bool is_block_clone(const LowerCx *cx, const MirFunc *func, const MirInst *inst) {
  if (inst->op != MOP_Clone || inst->nargs == 0) return false;
  const MirTyData *data = mir_ty_data(cx->module, mir_value_ty(func, inst->args[0]));
  return data->kind == MK_BYTES || (data->kind == MK_LIST && !mir_needs_drop(cx->module, data->elem));
}

static bool is_dropping_set(const LowerCx *cx, const MirFunc *func, const MirInst *inst) {
  if (inst->op != MOP_TypeSet) return false;
  const MirTyData *data = mir_ty_data(cx->module, mir_value_ty(func, inst->args[0]));
  if (data->kind != MK_TYPE) return false;
  const MirTypeDef *def = &cx->module->type_defs.ptr[data->id];
  return def->indirect && mir_needs_drop(cx->module, def->fields[inst->imm.b].ty);
}

static void expand_clones_and_sets(LowerCx *cx, MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList out = {0};
    bool changed = false;
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      MirInst inst = func->blocks.ptr[bi].insts.ptr[ii];
      if (is_block_clone(cx, func, &inst)) {
        const MirTy list = mir_value_ty(func, inst.args[0]);
        const MirTyData *data = mir_ty_data(cx->module, list);
        const bool bytes = data->kind == MK_BYTES;
        MirValue args[2] = {inst.args[0], MIR_NONE};
        uint32_t nargs = 1;
        if (!bytes) { args[1] = add(cx, func, &out, MOP_TypeDesc, NULL, 0, mir_imm_ty(data->elem), MIR_PTR, inst.loc); nargs = 2; }
        const MirTy params[2] = {list, MIR_PTR};
        to_call_rt(&inst, rt_extern(cx, NULL, bytes ? "msrt_bytes_copy" : "msrt_list_clone", params, nargs, list));
        inst.args = mir_args_copy(cx->module, args, nargs);
        inst.nargs = nargs;
        changed = true;
      } else if (is_dropping_set(cx, func, &inst)) {
        const MirTyData *data = mir_ty_data(cx->module, mir_value_ty(func, inst.args[0]));
        const MirTy field_ty = cx->module->type_defs.ptr[data->id].fields[inst.imm.b].ty;
        const MirValue old = add(cx, func, &out, MOP_TypeGet, inst.args, 1, inst.imm, field_ty, inst.loc);
        (void)add(cx, func, &out, MOP_Drop, &old, 1, mir_imm_none(), MIR_NONE, inst.loc);
        changed = true;
      }
      mir_inst_list_push(&out, inst);
    }
    commit_block(&func->blocks.ptr[bi], &out, changed);
  }
}

static void split_drop_ifs(MirModule *module, MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      if (func->blocks.ptr[bi].insts.ptr[ii].op != MOP_DropIf) continue;
      const MirInst held = func->blocks.ptr[bi].insts.ptr[ii];
      const MirTerm term = func->blocks.ptr[bi].term;
      const MirLoc term_loc = func->blocks.ptr[bi].term_loc;
      MirInstList rest = {0};
      for (size_t idx = ii + 1; idx < func->blocks.ptr[bi].insts.len; idx++) mir_inst_list_push(&rest, func->blocks.ptr[bi].insts.ptr[idx]);
      func->blocks.ptr[bi].insts.len = ii;
      const MirBlock drop = mir_new_block(func), next = mir_new_block(func);
      const MirValue victim = held.args[1];
      mir_inst_list_push(&func->blocks.ptr[drop].insts,
                         mir_inst(MOP_Drop, mir_imm_none(), MIR_NONE, held.loc, mir_args_copy(module, &victim, 1), 1));
      func->blocks.ptr[drop].term = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = {.block = next}};
      func->blocks.ptr[drop].term_loc = held.loc;
      func->blocks.ptr[next].insts = rest;
      func->blocks.ptr[next].term = term;
      func->blocks.ptr[next].term_loc = term_loc;
      func->blocks.ptr[bi].term = (MirTerm){.kind = MT_CONDBR, .value = held.args[0], .a = {.block = drop}, .b = {.block = next}};
      func->blocks.ptr[bi].term_loc = held.loc;
      break;
    }
  }
}

static LowerKind kind_of(LowerCx *cx, MirTy ty) {
  if (!mir_needs_drop(cx->module, ty)) return LK_PLAIN;
  if (mir_is_str_like(&cx->layouts, ty)) return LK_STR;
  const MirTyData *data = mir_ty_data(cx->module, ty);
  const bool obj = data->kind == MK_FN || (data->kind == MK_OBJ && data->obj_class != MIR_OBJ_COLLECTION) ||
                   (data->is_opt && mir_opt_is_nullable(&cx->layouts, mir_opt_elem(cx->module, ty)) &&
                    !mir_layouts_opt_boxed(&cx->layouts, mir_opt_elem(cx->module, ty)));
  return obj ? LK_OBJ : LK_GLUE;
}

static MirValue resolve_remap(const MirValue *remap, MirValue v) {
  while (remap[v] != v) v = remap[v];
  return v;
}

static void lower_rc_op(LowerCx *cx, MirInst *inst, LowerKind kind, MirTy ty, bool is_clone) {
  const MirTy param = kind == LK_STR ? MIR_STR : MIR_PTR;
  const MirTy ret = is_clone ? param : MIR_VOID;
  if (kind == LK_STR) {
    to_call_rt(inst, rt_extern(cx, is_clone ? &cx->string_clone : &cx->string_free,
                               is_clone ? "msrt_string_clone" : "msrt_string_free", &param, 1, ret));
  } else if (kind == LK_OBJ) {
    to_call_rt(inst, rt_extern(cx, is_clone ? &cx->obj_clone : &cx->obj_drop,
                               is_clone ? "msrt_obj_clone" : "msrt_obj_drop", &param, 1, ret));
  } else {
    const uint32_t glue = mir_glue_find(cx->glue, is_clone ? MG_CLONE : MG_DROP, ty, 0);
    if (glue != MIR_NONE) to_call(inst, glue);
  }
}

static bool lower_inst(LowerCx *cx, MirFunc *func, MirInst *inst, MirValue *remap, bool *any_remap) {
  switch ((MirOp)inst->op) {
  case MOP_MoveOut: remap[inst->res] = resolve_remap(remap, inst->args[0]); *any_remap = true; return true;
  case MOP_Forget: return true;
  case MOP_Clone: {
    const MirValue src = resolve_remap(remap, inst->args[0]);
    const MirTy ty = mir_value_ty(func, src);
    const LowerKind kind = kind_of(cx, ty);
    if (kind == LK_PLAIN || (kind == LK_STR && cx->str_literal[src])) { remap[inst->res] = src; *any_remap = true; return true; }
    lower_rc_op(cx, inst, kind, ty, true);
    return false;
  }
  case MOP_Drop: {
    const MirTy ty = mir_value_ty(func, inst->args[0]);
    const LowerKind kind = kind_of(cx, ty);
    if (kind == LK_PLAIN) return true;
    lower_rc_op(cx, inst, kind, ty, false);
    return false;
  }
  case MOP_ListRelease: {
    const MirTy ty = mir_value_ty(func, inst->args[0]);
    for (size_t i = 0; i < cx->release_tys.len; i++) if (cx->release_tys.ptr[i] == ty) { to_call(inst, cx->release_fns.ptr[i]); return false; }
    return false;
  }
  default: return false;
  }
}

static void lower_closures(LowerCx *cx, MirFunc *func) {
  bool any = false;
  for (size_t bi = 0; bi < func->blocks.len && !any; bi++) {
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len && !any; ii++) any = func->blocks.ptr[bi].insts.ptr[ii].op == MOP_ClosureNew;
  }
  if (!any) return;
  MsArena scratch = ms_arena_new();
  const bool *framed = mir_framed_closures(&scratch, cx->module, func);
  bool *empty = NULL;
  if (framed != NULL) {
    empty = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      const MirInstList *insts = &func->blocks.ptr[bi].insts;
      for (size_t ii = 0; ii < insts->len; ii++) {
        const MirInst *inst = &insts->ptr[ii];
        if (inst->op != MOP_ClosureNew || inst->res == MIR_NONE || !framed[inst->res]) continue;
        bool owns = false;
        for (uint32_t a = 0; a < inst->nargs; a++) owns = owns || mir_needs_drop(cx->module, mir_value_ty(func, inst->args[a]));
        empty[inst->res] = !owns;
      }
    }
  }
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirBlockData *block = &func->blocks.ptr[bi];
    MirInstList out = {0};
    for (size_t ii = 0; ii < block->insts.len; ii++) {
      const MirInst *inst = &block->insts.ptr[ii];
      if (empty != NULL && inst->op == MOP_Drop && empty[inst->args[0]]) continue;
      if (inst->op != MOP_ClosureNew) { mir_inst_list_push(&out, *inst); continue; }
      const MirLoc loc = inst->loc;
      const uint32_t code = inst->imm.a;
      const bool is_framed = framed != NULL && framed[inst->res];
      const MirClosureLayout layout = mir_closure_layout(&cx->layouts, &cx->module->funcs.ptr[code]);
      const uint32_t header[3] = {
          mir_glue_find(cx->glue, MG_CLOSURE_CLONE, MIR_VOID, code),
          mir_glue_find(cx->glue, is_framed ? MG_CLOSURE_DROP_FRAMED : MG_CLOSURE_DROP, MIR_VOID, code), code};
      MirValue obj;
      if (is_framed) {
        obj = add(cx, func, &out, MOP_Slot, NULL, 0, mir_imm_int((int64_t)layout.size), MIR_PTR, loc);
      } else {
        const MirValue sz = add(cx, func, &out, MOP_Const, NULL, 0, mir_imm_int((int64_t)layout.size), MIR_INT, loc);
        const MirTy int_p = MIR_INT;
        const uint32_t alloc_id = rt_extern(cx, &cx->alloc, "msrt_alloc", &int_p, 1, MIR_PTR);
        obj = add(cx, func, &out, MOP_Call, &sz, 1, mir_imm_ext(alloc_id), MIR_PTR, loc);
      }
      for (uint32_t h = 0; h < 3; h++) {
        const MirValue fn_addr = add(cx, func, &out, MOP_FuncAddr, NULL, 0, mir_imm_func(header[h]), MIR_PTR, loc);
        const MirValue dst = h > 0 ? add_ptr_add(cx, func, &out, obj, (int64_t)(h * 8), loc) : obj;
        (void)add_bin(cx, func, &out, MOP_Put, dst, fn_addr, mir_imm_none(), MIR_NONE, loc);
      }
      for (uint32_t c = 0; c < layout.ncaptures && c < inst->nargs; c++) {
        if (layout.captures[c].leaves.len == 0) continue;
        (void)add_bin(cx, func, &out, MOP_Put, add_ptr_add(cx, func, &out, obj, layout.captures[c].offset, loc),
                      inst->args[c], mir_imm_none(), MIR_NONE, loc);
      }
      mir_inst_list_push(&out, mir_inst(MOP_Conv, mir_imm_none(), inst->res, loc, mir_args_copy(cx->module, &obj, 1), 1));
    }
    mir_block_set_insts(block, &out);
  }
  ms_arena_free(&scratch);
}

static void lower_function(LowerCx *cx, MirFunc *func) {
  lower_array_ops(cx, func);
  lower_list_drops(cx, func);
  lower_str_drops(cx, func);
  expand_clones_and_sets(cx, func);
  split_drop_ifs(cx->module, func);
  lower_closures(cx, func);
  MsArena scratch = ms_arena_new();
  bool *literal = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
  MirValue *remap = MS_ARENA_NEW_ARRAY(&scratch, MirValue, func->values.len + 1);
  for (size_t v = 0; v <= func->values.len; v++) remap[v] = (MirValue)v;
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &func->blocks.ptr[bi].insts.ptr[ii];
      if (mir_lit_str(inst) && inst->res != MIR_NONE) literal[inst->res] = true;
    }
  }
  bool any_remap = false;
  cx->str_literal = literal;
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList *insts = &func->blocks.ptr[bi].insts;
    size_t kept = 0;
    for (size_t ii = 0; ii < insts->len; ii++) if (!lower_inst(cx, func, &insts->ptr[ii], remap, &any_remap)) insts->ptr[kept++] = insts->ptr[ii];
    insts->len = kept;
  }
  if (any_remap) {
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      MirBlockData *block = &func->blocks.ptr[bi];
      for (size_t ii = 0; ii < block->insts.len; ii++) {
        for (uint32_t a = 0; a < block->insts.ptr[ii].nargs; a++) block->insts.ptr[ii].args[a] = resolve_remap(remap, block->insts.ptr[ii].args[a]);
      }
      MirTerm *term = &block->term;
      if (term->value != MIR_NONE) term->value = resolve_remap(remap, term->value);
      for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
        MirTarget *target = mir_term_target(term, t);
        for (uint32_t a = 0; a < target->nargs; a++) target->args[a] = resolve_remap(remap, target->args[a]);
      }
    }
  }
  cx->str_literal = NULL;
  ms_arena_free(&scratch);
}

void mir_lower_ops(MirModule *module, const MirGlue *glue) {
  LowerCx cx = {.module = module, .glue = glue, .string_clone = MIR_NONE, .string_free = MIR_NONE,
                .obj_clone = MIR_NONE, .obj_drop = MIR_NONE, .alloc = MIR_NONE};
  const size_t nfuncs = module->funcs.len;
  for (size_t fi = 0; fi < nfuncs; fi++) {
    const MirFunc *func = &cx.module->funcs.ptr[fi];
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &func->blocks.ptr[bi].insts.ptr[ii];
        const MirTy ty = inst->op == MOP_ListRelease ? mir_value_ty(func, inst->args[0]) : MIR_NONE;
        if (ty == MIR_NONE) continue;
        bool known = false;
        for (size_t k = 0; k < cx.release_tys.len && !known; k++) known = cx.release_tys.ptr[k] == ty;
        if (known) continue;
        const uint32_t rel = mir_glue_list_release(cx.module, ty);
        func = &cx.module->funcs.ptr[fi];
        mir_tylist_push(&cx.release_tys, ty);
        mir_idlist_push(&cx.release_fns, rel);
      }
    }
  }
  mir_layouts_init(&cx.layouts, module);
  for (size_t i = 0; i < nfuncs; i++) lower_function(&cx, &module->funcs.ptr[i]);
  for (size_t i = 0; i < cx.release_fns.len; i++) lower_function(&cx, &module->funcs.ptr[cx.release_fns.ptr[i]]);
  mir_layouts_free(&cx.layouts); mir_tylist_free(&cx.release_tys); mir_idlist_free(&cx.release_fns);
}

/* ---- pipeline driver ---- */

static bool verified(const MirModule *module, const char *pass, MsStrBuild *error) {
  MirVerifyErrors errors = {0};
  const bool ok = mir_verify_module(module, false, &errors);
  if (!ok) {
    ms_strbuild_printf(error, "module does not verify after %s:", pass);
    for (size_t i = 0; i < errors.errors.len; i++) {
      ms_strbuild_append_byte(error, '\n');
      mir_verify_error_text(&errors.errors.ptr[i], error);
    }
  }
  mir_verify_errors_free(&errors);
  return ok;
}

bool mir_pipeline_prepare(MirModule *module, const MirPipelineOptions *options, MsStrBuild *error) {
  module->drops_cached = true;
  mir_array_results(module);
  bool changed;
  do {
    changed = false;
    for (size_t fi = 0; fi < module->funcs.len; fi++) {
      MirFunc *f = &module->funcs.ptr[fi];
      if (f->ret_view || f->blocks.len == 0) continue;
      for (size_t bi = 0; bi < f->blocks.len && !f->ret_view; bi++) {
        const MirBlockData *blk = &f->blocks.ptr[bi];
        if (blk->term.kind != MT_RET || blk->term.value == MIR_NONE) continue;
        const MirValue rv = blk->term.value;
        for (size_t b2 = 0; b2 < f->blocks.len && !f->ret_view; b2++) {
          const MirBlockData *d = &f->blocks.ptr[b2];
          for (size_t ii = 0; ii < d->insts.len; ii++) {
            if (d->insts.ptr[ii].res == rv) {
              if (mir_result_views(module, f, &d->insts.ptr[ii])) { f->ret_view = true; changed = true; }
              break;
            }
          }
        }
      }
    }
  } while (changed);
  if (!mir_elaborate(module, error)) return false;
  (void)mir_depth_mark(module);
  return !options->verify || verified(module, "elaborate", error);
}

bool mir_pipeline_finish(MirModule *module, const MirPipelineOptions *options, MirData *data, MsStrBuild *error) {
  if (options->count_ops) {
    const MirTy int_param = MIR_INT;
    const uint32_t add_rt = mir_extern_get(module, ms_span_of_text("msrt_ops_add"), &int_param, 1, MIR_VOID, true, MR_NONE);
    for (uint32_t i = 0; i < module->funcs.len; i++) {
      MirFunc *func = &module->funcs.ptr[i];
      for (uint32_t block = 0; block < func->blocks.len; block++) {
        MirBlockData *b = &func->blocks.ptr[block];
        const MirLoc loc = b->insts.len > 0 ? b->insts.ptr[0].loc : b->term_loc;
        const MirValue count = mir_new_value(func, MIR_INT), done = mir_new_value(func, MIR_VOID);
        const MirInst c = mir_inst(MOP_Const, mir_imm_int((int64_t)b->insts.len + 1), count, loc, mir_args_copy(module, NULL, 0), 0);
        const MirInst call = mir_inst(MOP_Call, mir_imm_ext(add_rt), done, loc, mir_args_copy(module, &count, 1), 1);
        const uint32_t at = block == 0 ? mir_entry_insert_at(func) : 0;
        mir_block_insert(b, at, &call);
        mir_block_insert(b, at, &c);
      }
    }
  }
  (void)mir_expand(module, options->checks);
  if ((options->verify || options->verify_final) && !verified(module, "expand", error)) return false;
  MirGlue glue = {0};
  mir_glue_run_and_expand(module, &glue);
  (void)mir_depth_lower(module);
  mir_lower_ops(module, &glue);
  mir_data_build(module, &glue, data);
  mir_glue_free(&glue);
  return true;
}

/* ---- array return lowering (formerly mir_array_ret.c) ---- */

static MirValue mir_array_emit(MirFunc *func, MirInstList *out, MirOp op, const MirValue *args, uint32_t count,
                               MirImm imm, MirTy ty, MirLoc loc, MirModule *module) {
  const MirValue res = ty == MIR_NONE ? MIR_NONE : mir_new_value(func, ty);
  mir_inst_list_push(out, mir_inst(op, imm, res, loc, mir_args_copy(module, args, count), count));
  return res;
}

static uint32_t array_bytes(MirLayouts *layouts, MirTy array) {
  const MirTyData *data = mir_ty_data(layouts->module, array);
  return mir_type_mem(layouts, data->elem).size * data->id;
}

void mir_array_results(MirModule *module) {
  const size_t nfuncs = module->funcs.len;
  bool *rewrite = MS_ARENA_NEW_ARRAY(&module->arena, bool, nfuncs + 1);
  bool any = false;
  for (size_t i = 0; i < nfuncs; i++) {
    const MirFunc *f = &module->funcs.ptr[i];
    rewrite[i] = f->kind == MFK_NORMAL && (f->linkage != ML_INTERNAL || f->blocks.len != 0) && mir_ty_data(module, f->ret)->kind == MK_ARRAY;
    any = any || rewrite[i];
  }
  if (!any) return;
  for (size_t i = 0; i < nfuncs; i++) {
    const MirFunc *f = &module->funcs.ptr[i];
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      for (size_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
        if (inst->imm.tag == MI_FUNC && !mir_call_fn(inst) && inst->imm.a < nfuncs && module->funcs.ptr[inst->imm.a].linkage == ML_INTERNAL) rewrite[inst->imm.a] = false;
      }
    }
  }
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  MirTy *arrays = MS_ARENA_NEW_ARRAY(&module->arena, MirTy, nfuncs + 1);
  for (size_t i = 0; i < nfuncs; i++) {
    MirFunc *f = &module->funcs.ptr[i];
    if (!rewrite[i]) continue;
    arrays[i] = f->ret;
    MirParam *params = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, (size_t)f->nparams + 1);
    params[0] = (MirParam){arrays[i], (uint8_t)MM_BORROW};
    for (uint32_t p = 0; p < f->nparams; p++) params[p + 1] = f->params[p];
    f->params = params; f->nparams++; f->ret = MIR_VOID;
    if (f->blocks.len == 0) continue;
    MirBlockParamList entry = {0};
    const MirValue ret_ptr = mir_new_value(f, arrays[i]);
    mir_block_param_list_push(&entry, (MirBlockParam){ret_ptr, (uint8_t)MM_BORROW});
    for (size_t p = 0; p < f->blocks.ptr[0].params.len; p++) mir_block_param_list_push(&entry, f->blocks.ptr[0].params.ptr[p]);
    f->blocks.ptr[0].params = entry;
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirBlockData *block = &f->blocks.ptr[bi];
      if (block->term.kind != MT_RET || block->term.value == MIR_NONE) continue;
      const MirValue value = block->term.value;
      const MirValue size = mir_array_emit(f, &block->insts, MOP_Const, NULL, 0, mir_imm_int(array_bytes(&layouts, arrays[i])), MIR_INT, block->term_loc, module);
      const MirValue copy[3] = {ret_ptr, value, size};
      (void)mir_array_emit(f, &block->insts, MOP_MemCopy, copy, 3, mir_imm_none(), MIR_NONE, block->term_loc, module);
      (void)mir_array_emit(f, &block->insts, MOP_Forget, &value, 1, mir_imm_none(), MIR_NONE, block->term_loc, module);
      block->term.value = MIR_NONE;
    }
  }
  for (size_t i = 0; i < nfuncs; i++) {
    MirFunc *f = &module->funcs.ptr[i];
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirInstList out = {0};
      bool changed = false;
      for (size_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        MirInst inst = f->blocks.ptr[bi].insts.ptr[ii];
        if (!mir_call_fn(&inst) || inst.imm.a >= nfuncs || !rewrite[inst.imm.a] || inst.res == MIR_NONE) { mir_inst_list_push(&out, inst); continue; }
        mir_inst_list_push(&out, mir_inst(MOP_Slot, mir_imm_int(array_bytes(&layouts, arrays[inst.imm.a])), inst.res, inst.loc, mir_args_copy(module, NULL, 0), 0));
        MirValue *args = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, (size_t)inst.nargs + 1);
        args[0] = inst.res;
        for (uint32_t a = 0; a < inst.nargs; a++) args[a + 1] = inst.args[a];
        mir_inst_list_push(&out, mir_inst(MOP_Call, inst.imm, mir_new_value(f, MIR_VOID), inst.loc, args, inst.nargs + 1));
        changed = true;
      }
      if (changed) mir_block_set_insts(&f->blocks.ptr[bi], &out); else mir_inst_list_free(&out);
    }
  }
  mir_layouts_free(&layouts);
}
