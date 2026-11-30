/* compiler/mir/mir_lower_ops.c: the lower-ops pass: the driver and the per-instruction rewrites. */
#include "compiler/mir/mir_lower_ops_internal.h"

#include "base/strbuild.h"

typedef enum LowerKind { LK_PLAIN, LK_STR, LK_OBJ, LK_GLUE } LowerKind;

uint32_t mirlo_rt(LowerCx *cx, uint32_t *cache, const char *name, const MirTy *params, uint32_t count, MirTy ret) {
  if (*cache != MIR_NONE) {
    return *cache;
  }
  MirExtern def = {.name = mir_name(cx->module, ms_span_of_text(name)),
                   .params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, count),
                   .nparams = count,
                   .ret = ret,
                   .fresh = ret != MIR_VOID,
                   .leaf = true,
                   .role = MR_NONE};
  for (uint32_t index = 0; index < count; index++) {
    def.params[index] = (MirParam){params[index], MM_BORROW};
  }
  *cache = mir_extern_intern(cx->module, &def);
  return *cache;
}

void mirlo_to_call_rt(MirInst *inst, uint32_t external) {
  inst->op = MOP_CallRt;
  inst->imm = mir_imm_ext(external);
}

static void mirlo_to_call(MirInst *inst, uint32_t func) {
  inst->op = MOP_Call;
  inst->imm = (MirImm){.tag = MI_FUNC, .a = func};
}

/* A value that is one pointer to a runtime object: a function (closure), an object other than a map or set, or
 * an optional of one that is null when absent. */
static bool is_obj_like(LowerCx *cx, MirTy ty) {
  const MirTyData *data = mir_ty_data(cx->module, ty);
  switch ((MirTyKind)data->kind) {
  case MK_FN: return true;
  case MK_OBJ: return data->obj_class != MIR_OBJ_COLLECTION;
  case MK_OPT:
    return mir_opt_is_nullable(&cx->layouts, data->elem) && !mir_layouts_opt_boxed(&cx->layouts, data->elem);
  default: return false;
  }
}

static LowerKind kind_of(LowerCx *cx, MirTy ty) {
  if (!mir_needs_drop(cx->module, ty)) {
    return LK_PLAIN;
  }
  if (mir_is_str_like(&cx->layouts, ty)) {
    return LK_STR;
  }
  return is_obj_like(cx, ty) ? LK_OBJ : LK_GLUE;
}

static MirValue resolve_remap(const MirValue *remap, MirValue v) {
  while (remap[v] != v) {
    v = remap[v];
  }
  return v;
}

/* `clone v` of the type of `inst`'s operand: renamed away, a runtime call, or a call of the clone glue.
 * Returns true when the instruction is to be removed. */
static bool lower_clone(LowerCx *cx, MirFunc *func, MirInst *inst, MirValue *remap, bool *any_remap) {
  const MirValue src = resolve_remap(remap, inst->args[0]);
  const MirTy ty = mir_value_ty(func, src);
  const LowerKind kind = kind_of(cx, ty);
  if (kind == LK_PLAIN) {
    remap[inst->res] = src;
    *any_remap = true;
    return true;
  }
  if (kind == LK_STR && cx->str_literal[src]) {
    /* a literal's bytes live forever, so its clone is the same two words: nothing to copy, and its drop frees nothing */
    remap[inst->res] = src;
    *any_remap = true;
    return true;
  }
  if (kind == LK_STR) {
    const MirTy str = MIR_STR;
    mirlo_to_call_rt(inst, mirlo_rt(cx, &cx->string_clone, "msrt_string_clone", &str, 1, MIR_STR));
  } else if (kind == LK_OBJ) {
    const MirTy ptr = MIR_PTR;
    mirlo_to_call_rt(inst, mirlo_rt(cx, &cx->obj_clone, "msrt_obj_clone", &ptr, 1, MIR_PTR));
  } else {
    const uint32_t glue = mir_glue_find(cx->glue, MG_CLONE, ty, 0, 0);
    if (glue != MIR_NONE) {
      mirlo_to_call(inst, glue);
    }
  }
  return false;
}

static bool lower_drop(LowerCx *cx, MirFunc *func, MirInst *inst) {
  const MirTy ty = mir_value_ty(func, inst->args[0]);
  const LowerKind kind = kind_of(cx, ty);
  if (kind == LK_PLAIN) {
    return true;
  }
  if (kind == LK_STR) {
    const MirTy str = MIR_STR;
    mirlo_to_call_rt(inst, mirlo_rt(cx, &cx->string_free, "msrt_string_free", &str, 1, MIR_VOID));
  } else if (kind == LK_OBJ) {
    const MirTy ptr = MIR_PTR;
    mirlo_to_call_rt(inst, mirlo_rt(cx, &cx->obj_drop, "msrt_obj_drop", &ptr, 1, MIR_VOID));
  } else {
    const uint32_t glue = mir_glue_find(cx->glue, MG_DROP, ty, 0, 0);
    if (glue != MIR_NONE) {
      mirlo_to_call(inst, glue);
    }
  }
  return false;
}

/* `list.release l, from` calls the function made for the type of `l`. */
static void lower_list_release(const LowerCx *cx, const MirFunc *func, MirInst *inst) {
  const MirTy ty = mir_value_ty(func, inst->args[0]);
  for (size_t index = 0; index < cx->release_tys.len; index++) {
    if (cx->release_tys.ptr[index] == ty) {
      mirlo_to_call(inst, cx->release_fns.ptr[index]);
      return;
    }
  }
}

/* Rewrites `inst` in place, or returns true when it is to be removed. */
static bool lower_inst(LowerCx *cx, MirFunc *func, MirInst *inst, MirValue *remap, bool *any_remap) {
  switch ((MirOp)inst->op) {
  case MOP_MoveOut:
    remap[inst->res] = resolve_remap(remap, inst->args[0]);
    *any_remap = true;
    return true;
  case MOP_Forget: return true;
  case MOP_Clone: return lower_clone(cx, func, inst, remap, any_remap);
  case MOP_Drop: return lower_drop(cx, func, inst);
  case MOP_ListRelease: lower_list_release(cx, func, inst); return false;
  default: return false;
  }
}

/* ---- release functions, made before any function is rewritten ---- */

static bool release_known(const LowerCx *cx, MirTy ty) {
  for (size_t index = 0; index < cx->release_tys.len; index++) {
    if (cx->release_tys.ptr[index] == ty) {
      return true;
    }
  }
  return false;
}

/* The function behind `list.release` of every list type that has one. */
static void make_releases(LowerCx *cx, size_t nfuncs) {
  for (size_t fi = 0; fi < nfuncs; fi++) {
    const MirFunc *func = &cx->module->funcs.ptr[fi];
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &func->blocks.ptr[bi].insts.ptr[ii];
        const MirTy ty = inst->op == MOP_ListRelease ? mir_value_ty(func, inst->args[0]) : MIR_NONE;
        if (ty == MIR_NONE || release_known(cx, ty)) {
          continue;
        }
        const uint32_t release = mir_glue_list_release(cx->module, ty);
        func = &cx->module->funcs.ptr[fi];
        inst = &func->blocks.ptr[bi].insts.ptr[ii];
        mir_tylist_push(&cx->release_tys, ty);
        mir_idlist_push(&cx->release_fns, release);
      }
    }
  }
}

/* A closure kept in its maker's frame (mir_framed_closures) whose captures own nothing has nothing to release, so
 * its `drop` is removed rather than lowered to a call of the runtime. */
static void drop_empty_framed_closures(LowerCx *cx, MirFunc *func) {
  MsArena scratch = ms_arena_new();
  const bool *framed = mir_framed_closures(&scratch, cx->module, func);
  if (framed != NULL) {
    bool *empty = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      const MirInstList *insts = &func->blocks.ptr[bi].insts;
      for (size_t ii = 0; ii < insts->len; ii++) {
        const MirInst *inst = &insts->ptr[ii];
        if (inst->op != MOP_ClosureNew || inst->res == MIR_NONE || !framed[inst->res]) {
          continue;
        }
        bool owns = false;
        for (uint32_t arg = 0; arg < inst->nargs; arg++) {
          owns = owns || mir_needs_drop(cx->module, mir_value_ty(func, inst->args[arg]));
        }
        empty[inst->res] = !owns;
      }
    }
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      MirInstList *insts = &func->blocks.ptr[bi].insts;
      size_t kept = 0;
      for (size_t ii = 0; ii < insts->len; ii++) {
        const bool gone = insts->ptr[ii].op == MOP_Drop && empty[insts->ptr[ii].args[0]];
        if (!gone) {
          insts->ptr[kept++] = insts->ptr[ii];
        }
      }
      insts->len = kept;
    }
  }
  ms_arena_free(&scratch);
}

static void lower_function(LowerCx *cx, MirFunc *func) {
  mirlo_list_drops(cx, func);
  mirlo_str_drops(cx, func);
  mirlo_block_clones(cx, func);
  mirlo_expand_sets(cx, func);
  mirlo_split_drop_ifs(cx->module, func);
  drop_empty_framed_closures(cx, func);
  MsArena scratch = ms_arena_new();
  bool *literal = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
  __builtin_memset(literal, 0, func->values.len + 1);
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &func->blocks.ptr[bi].insts.ptr[ii];
      if (inst->op == MOP_StrLit && inst->res != MIR_NONE) {
        literal[inst->res] = true;
      }
    }
  }
  MirValue *remap = MS_ARENA_NEW_ARRAY(&scratch, MirValue, func->values.len + 1);
  for (size_t v = 0; v <= func->values.len; v++) {
    remap[v] = (MirValue)v;
  }
  bool any_remap = false;
  cx->str_literal = literal;
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList *insts = &func->blocks.ptr[bi].insts;
    size_t kept = 0;
    for (size_t ii = 0; ii < insts->len; ii++) {
      if (!lower_inst(cx, func, &insts->ptr[ii], remap, &any_remap)) {
        insts->ptr[kept++] = insts->ptr[ii];
      }
    }
    insts->len = kept;
  }
  if (any_remap) {
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      MirBlockData *block = &func->blocks.ptr[bi];
      for (size_t ii = 0; ii < block->insts.len; ii++) {
        MirInst *inst = &block->insts.ptr[ii];
        for (uint32_t a = 0; a < inst->nargs; a++) {
          inst->args[a] = resolve_remap(remap, inst->args[a]);
        }
      }
      MirTerm *term = &block->term;
      if (term->value != MIR_NONE) {
        term->value = resolve_remap(remap, term->value);
      }
      for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
        MirTarget *target = mir_term_target(term, t);
        for (uint32_t a = 0; a < target->nargs; a++) {
          target->args[a] = resolve_remap(remap, target->args[a]);
        }
      }
    }
  }
  cx->str_literal = NULL;
  ms_arena_free(&scratch);
}

void mir_lower_ops(MirModule *module, const MirGlue *glue) {
  LowerCx cx = {.module = module, .glue = glue, .string_clone = MIR_NONE, .string_free = MIR_NONE,
                .obj_clone = MIR_NONE, .obj_drop = MIR_NONE};
  const size_t nfuncs = module->funcs.len;
  make_releases(&cx, nfuncs);
  mir_layouts_init(&cx.layouts, module);
  for (size_t index = 0; index < nfuncs; index++) {
    lower_function(&cx, &module->funcs.ptr[index]);
  }
  for (size_t index = 0; index < cx.release_fns.len; index++) {
    lower_function(&cx, &module->funcs.ptr[cx.release_fns.ptr[index]]);
  }
  mir_layouts_free(&cx.layouts);
  mir_tylist_free(&cx.release_tys);
  mir_idlist_free(&cx.release_fns);
}
