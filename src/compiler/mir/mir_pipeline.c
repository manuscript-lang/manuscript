/* compiler/mir/mir_pipeline.c: MIR pipeline driver (prepare, finish) and clone/drop/container lowering. */
#include "compiler/mir/mir_internal.h"
#include "compiler/mir/mir_pipeline.h"
#include "base/strbuild.h"

/* ---- pipeline driver and clone/drop/container lowering (formerly mir_lower_ops.c) ---- */

typedef enum LowerKind { LK_PLAIN, LK_STR, LK_OBJ, LK_GLUE } LowerKind;
typedef struct LowerCx {
  MirModule *module; const MirGlue *glue; MirLayouts layouts;
  uint32_t string_clone, string_free, obj_clone, obj_drop, alloc;
  const bool *str_literal;
} LowerCx;

static uint32_t rt_extern(LowerCx *cx, uint32_t *cache, const char *name, const MirTy *params, uint32_t count, MirTy ret) {
  return mir_pass_extern(cx->module, cache, name, params, count, ret, ret != MIR_VOID, true, MR_NONE);
}
static void to_call_rt(MirInst *inst, uint32_t ext) { inst->op = MOP_Call; inst->imm = mir_imm_ext(ext); }
static void to_call(MirInst *inst, uint32_t func) { inst->op = MOP_Call; inst->imm = mir_imm_func(func); }
static void commit_block(MirBlockData *block, MirInstList *out, bool changed) { if (changed) mir_block_set_insts(block, out); else mir_inst_list_free(out); }
static uint32_t array_bytes(MirLayouts *layouts, MirTy array) { const MirTyData *d = mir_ty_data(layouts->module, array); return mir_type_mem(layouts, d->elem).size * d->id; }

static MirValue hold_array_value(LowerCx *cx, MirEmit *e, MirValue val, MirTy array) {
  const MirValue size = me_int(e, array_bytes(&cx->layouts, array)); const MirTy int_p = MIR_INT;
  const MirValue block = me_call_ext(e, rt_extern(cx, &cx->alloc, "msrt_alloc", &int_p, 1, MIR_PTR), &size, 1, array);
  const MirValue copy[3] = {block, val, size};
  (void)me_op(e, MOP_MemCopy, copy, 3, mir_imm_none(), MIR_NONE);
  (void)me_op1(e, MOP_Release, val, mir_imm_none(), MIR_NONE);
  return block;
}

static bool hold_array_fields(LowerCx *cx, MirEmit *e, MirInst *inst, const MirField *fields, uint32_t nfields) {
  MirValue *args = NULL;
  for (uint32_t a = 0; a < inst->nargs; a++) {
    const MirTy array = mir_value_ty(e->f, inst->args[a]); if (mir_ty_data(cx->module, array)->kind != MK_ARRAY) continue;
    if (a >= nfields || fields[a].ty != array || fields[a].borrowed) continue;
    if (args == NULL) args = mir_args_copy(cx->module, inst->args, inst->nargs);
    args[a] = hold_array_value(cx, e, inst->args[a], array);
  }
  if (args != NULL) inst->args = args;
  return args != NULL;
}

static void lower_containers(LowerCx *cx, MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList out = {0}; bool changed = false;
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      MirInst inst = func->blocks.ptr[bi].insts.ptr[ii]; MirEmit e = {cx->module, func, &out, inst.loc};
      if (inst.op == MOP_TypeNew) {
        const MirTypeDef *def = &cx->module->type_defs.ptr[inst.imm.a];
        if (hold_array_fields(cx, &e, &inst, def->fields, def->nfields)) changed = true;
        mir_inst_list_push(&out, inst); continue;
      }
      if (inst.op == MOP_AltNew && !mir_alt_is_view(&inst)) {
        const MirAltDef *alt = &cx->module->alts.ptr[inst.imm.a];
        const MirCaseDef *cdef = &alt->cases[inst.imm.b];
        if (!mir_owns(alt->borrowed, inst.imm.b) && hold_array_fields(cx, &e, &inst, cdef->fields, cdef->nfields)) changed = true;
        mir_inst_list_push(&out, inst); continue;
      }
      if (inst.op == MOP_Clone && inst.nargs > 0) {
        const MirTy ty = mir_value_ty(func, inst.args[0]); const MirTyData *d = mir_ty_data(cx->module, ty);
        if (d->kind == MK_ARRAY) {
          const uint32_t bytes = array_bytes(&cx->layouts, ty);
          mir_inst_list_push(&out, mir_inst(MOP_Slot, mir_imm_int(bytes), inst.res, inst.loc, mir_args_copy(cx->module, NULL, 0), 0));
          if (mir_needs_drop(cx->module, d->elem)) (void)me_op2(&e, MOP_Call, inst.args[0], inst.res, mir_imm_func(mir_glue_find(cx->glue, MG_CLONE, ty, 0)), MIR_NONE);
          else { const MirValue args[3] = {inst.res, inst.args[0], me_int(&e, bytes)}; (void)me_op(&e, MOP_MemCopy, args, 3, mir_imm_none(), MIR_NONE); }
          changed = true; continue;
        }
      }
      mir_inst_list_push(&out, inst);
    }
    commit_block(&func->blocks.ptr[bi], &out, changed);
  }
}

static void lower_str_drops(LowerCx *cx, MirFunc *func) {
  MirValue slot = MIR_NONE;
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList out = {0}; bool changed = false;
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      const MirInst held = func->blocks.ptr[bi].insts.ptr[ii];
      if (!mir_drop_plain(&held) || !mir_is_str_like(&cx->layouts, mir_value_ty(func, held.args[0]))) { mir_inst_list_push(&out, held); continue; }
      changed = true; if (slot == MIR_NONE) slot = mir_new_value(func, MIR_PTR);
      MirEmit e = {cx->module, func, &out, held.loc}; const MirValue value = held.args[0];
      (void)me_op2(&e, MOP_Store, slot, value, mir_imm_none(), MIR_NONE);
      const MirValue word = me_op1(&e, MOP_Load, me_ptr_add(&e, slot, 8), mir_imm_ty(MIR_INT), MIR_INT);
      const MirValue owns = me_op2(&e, MOP_Cmp, me_op2(&e, MOP_Bin, word, me_int(&e, 62), mir_imm_kind(MB_LSHR), MIR_INT), me_int(&e, 0), mir_imm_cc(MCC_EQ), MIR_BOOL);
      (void)me_op2(&e, MOP_Drop, owns, value, mir_imm_none(), MIR_NONE);
    }
    commit_block(&func->blocks.ptr[bi], &out, changed);
  }
  if (slot != MIR_NONE) {
    const MirInst made = mir_inst(MOP_Slot, mir_imm_ty(MIR_STR), slot, func->loc, mir_args_copy(cx->module, NULL, 0), 0);
    mir_block_insert(&func->blocks.ptr[0], mir_entry_insert_at(func), &made);
  }
}

static void split_drop_ifs(MirModule *module, MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++)
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      if (!mir_drop_cond(&func->blocks.ptr[bi].insts.ptr[ii])) continue;
      const MirInst held = func->blocks.ptr[bi].insts.ptr[ii]; const MirTerm term = func->blocks.ptr[bi].term; const MirLoc term_loc = func->blocks.ptr[bi].term_loc;
      MirInstList rest = {0};
      for (size_t idx = ii + 1; idx < func->blocks.ptr[bi].insts.len; idx++) mir_inst_list_push(&rest, func->blocks.ptr[bi].insts.ptr[idx]);
      func->blocks.ptr[bi].insts.len = ii;
      const MirBlock drop = mir_new_block(func), next = mir_new_block(func); const MirValue victim = held.args[1];
      mir_inst_list_push(&func->blocks.ptr[drop].insts, mir_inst(MOP_Drop, mir_imm_none(), MIR_NONE, held.loc, mir_args_copy(module, &victim, 1), 1));
      func->blocks.ptr[drop].term = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = {.block = next}}; func->blocks.ptr[drop].term_loc = held.loc;
      func->blocks.ptr[next].insts = rest; func->blocks.ptr[next].term = term; func->blocks.ptr[next].term_loc = term_loc;
      func->blocks.ptr[bi].term = (MirTerm){.kind = MT_CONDBR, .value = held.args[0], .a = {.block = drop}, .b = {.block = next}}; func->blocks.ptr[bi].term_loc = held.loc;
      break;
    }
}

static LowerKind kind_of(LowerCx *cx, MirTy ty) {
  if (!mir_needs_drop(cx->module, ty)) return LK_PLAIN;
  if (mir_is_str_like(&cx->layouts, ty)) return LK_STR;
  const MirTyData *d = mir_ty_data(cx->module, ty);
  const bool obj = d->kind == MK_FN || (d->kind == MK_OBJ && d->obj_class != MIR_OBJ_COLLECTION) ||
                   (d->is_opt && mir_opt_is_nullable(&cx->layouts, mir_opt_elem(cx->module, ty)) && !mir_layouts_opt_boxed(&cx->layouts, mir_opt_elem(cx->module, ty)));
  return obj ? LK_OBJ : LK_GLUE;
}

static MirValue resolve_remap(const MirValue *remap, MirValue v) { while (remap[v] != v) v = remap[v]; return v; }

static void lower_rc_op(LowerCx *cx, MirInst *inst, LowerKind kind, MirTy ty, bool is_clone) {
  const MirTy param = kind == LK_STR ? MIR_STR : MIR_PTR, ret = is_clone ? param : MIR_VOID;
  if (kind == LK_STR) to_call_rt(inst, rt_extern(cx, is_clone ? &cx->string_clone : &cx->string_free, is_clone ? "msrt_string_clone" : "msrt_string_free", &param, 1, ret));
  else if (kind == LK_OBJ) to_call_rt(inst, rt_extern(cx, is_clone ? &cx->obj_clone : &cx->obj_drop, is_clone ? "msrt_obj_clone" : "msrt_obj_drop", &param, 1, ret));
  else { const uint32_t glue = mir_glue_find(cx->glue, is_clone ? MG_CLONE : MG_DROP, ty, 0); if (glue != MIR_NONE) to_call(inst, glue); }
}

static bool lower_inst(LowerCx *cx, MirFunc *func, MirInst *inst, MirValue *remap, bool *any_remap) {
  if (inst->op == MOP_MoveOut) { remap[inst->res] = resolve_remap(remap, inst->args[0]); *any_remap = true; return true; }
  if (mir_release_is_forget(inst)) return true;
  if (inst->op == MOP_Clone) {
    const MirValue src = resolve_remap(remap, inst->args[0]); const MirTy ty = mir_value_ty(func, src); const LowerKind k = kind_of(cx, ty);
    if (k == LK_PLAIN || (k == LK_STR && cx->str_literal[src])) { remap[inst->res] = src; *any_remap = true; return true; }
    lower_rc_op(cx, inst, k, ty, true); return false;
  }
  if (inst->op == MOP_Drop) {
    const MirTy ty = mir_value_ty(func, inst->args[0]); const LowerKind k = kind_of(cx, ty);
    if (k == LK_PLAIN) return true;
    lower_rc_op(cx, inst, k, ty, false); return false;
  }
  return false;
}

static void lower_closures(LowerCx *cx, MirFunc *func) {
  bool any = false;
  for (size_t bi = 0; bi < func->blocks.len && !any; bi++)
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len && !any; ii++) any = func->blocks.ptr[bi].insts.ptr[ii].op == MOP_ClosureNew;
  if (!any) return;
  MsArena scratch = ms_arena_new(); const bool *framed = mir_framed_closures(&scratch, cx->module, func); bool *empty = NULL;
  if (framed != NULL) {
    empty = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
    for (size_t bi = 0; bi < func->blocks.len; bi++)
      for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &func->blocks.ptr[bi].insts.ptr[ii];
        if (inst->op != MOP_ClosureNew || inst->res == MIR_NONE || !framed[inst->res]) continue;
        const bool scoped = cx->module->funcs.ptr[inst->imm.a].scoped;
        bool owns = false;
        for (uint32_t a = 0; a < inst->nargs; a++) {
          const MirTy cty = mir_value_ty(func, inst->args[a]);
          owns = owns || mir_needs_drop(cx->module, cty) || (!scoped && mir_ty_data(cx->module, cty)->kind == MK_ARRAY);
        }
        empty[inst->res] = !owns;
      }
  }
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirBlockData *block = &func->blocks.ptr[bi]; MirInstList out = {0};
    for (size_t ii = 0; ii < block->insts.len; ii++) {
      const MirInst *inst = &block->insts.ptr[ii];
      if (empty != NULL && inst->op == MOP_Drop && empty[inst->args[0]]) continue;
      if (inst->op != MOP_ClosureNew) { mir_inst_list_push(&out, *inst); continue; }
      const MirLoc loc = inst->loc; const uint32_t code = inst->imm.a; const bool is_framed = framed != NULL && framed[inst->res];
      const bool scoped = cx->module->funcs.ptr[code].scoped;
      const MirClosureLayout layout = mir_closure_layout(&cx->layouts, &cx->module->funcs.ptr[code]);
      const uint32_t header[3] = {mir_glue_find(cx->glue, MG_CLOSURE_CLONE, MIR_VOID, code),
                                  mir_glue_find(cx->glue, is_framed ? MG_CLOSURE_DROP_FRAMED : MG_CLOSURE_DROP, MIR_VOID, code), code};
      MirEmit e = {cx->module, func, &out, loc}; const MirTy int_p = MIR_INT; const MirValue sz = is_framed ? MIR_NONE : me_int(&e, (int64_t)layout.size);
      const MirValue obj = is_framed ? me_op(&e, MOP_Slot, NULL, 0, mir_imm_int((int64_t)layout.size), MIR_PTR)
                                     : me_call_ext(&e, rt_extern(cx, &cx->alloc, "msrt_alloc", &int_p, 1, MIR_PTR), &sz, 1, MIR_PTR);
      for (uint32_t h = 0; h < 3; h++) (void)me_op2(&e, MOP_Store, me_ptr_add(&e, obj, (int64_t)(h * 8)), me_op(&e, MOP_StaticAddr, NULL, 0, mir_imm_func(header[h]), MIR_PTR), (MirImm){.tag = MI_NONE, .c = 1}, MIR_NONE);
      for (uint32_t c = 0; c < layout.ncaptures && c < inst->nargs; c++) {
        if (layout.captures[c].leaves.len == 0) continue;
        MirValue cap = inst->args[c];
        const MirTy cap_ty = mir_value_ty(func, cap);
        if (!scoped && mir_ty_data(cx->module, cap_ty)->kind == MK_ARRAY) cap = hold_array_value(cx, &e, cap, cap_ty);
        (void)me_op2(&e, MOP_Store, me_ptr_add(&e, obj, layout.captures[c].offset), cap, (MirImm){.tag = MI_NONE, .c = 1}, MIR_NONE);
      }
      mir_inst_list_push(&out, mir_inst(MOP_Conv, mir_imm_none(), inst->res, loc, mir_args_copy(cx->module, &obj, 1), 1));
    }
    mir_block_set_insts(block, &out);
  }
  ms_arena_free(&scratch);
}

static void lower_function(LowerCx *cx, MirFunc *func) {
  lower_containers(cx, func); lower_str_drops(cx, func); split_drop_ifs(cx->module, func); lower_closures(cx, func);
  MsArena scratch = ms_arena_new();
  bool *literal = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1), any_remap = false;
  MirValue *remap = MS_ARENA_NEW_ARRAY(&scratch, MirValue, func->values.len + 1);
  for (size_t v = 0; v <= func->values.len; v++) remap[v] = (MirValue)v;
  for (size_t bi = 0; bi < func->blocks.len; bi++)
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++)
      if (mir_lit_str(&func->blocks.ptr[bi].insts.ptr[ii]) && func->blocks.ptr[bi].insts.ptr[ii].res != MIR_NONE) literal[func->blocks.ptr[bi].insts.ptr[ii].res] = true;
  cx->str_literal = literal;
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList *insts = &func->blocks.ptr[bi].insts; size_t kept = 0;
    for (size_t ii = 0; ii < insts->len; ii++) if (!lower_inst(cx, func, &insts->ptr[ii], remap, &any_remap)) insts->ptr[kept++] = insts->ptr[ii];
    insts->len = kept;
  }
  if (any_remap) {
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      MirBlockData *block = &func->blocks.ptr[bi];
      for (size_t ii = 0; ii < block->insts.len; ii++) for (uint32_t a = 0; a < block->insts.ptr[ii].nargs; a++) block->insts.ptr[ii].args[a] = resolve_remap(remap, block->insts.ptr[ii].args[a]);
      MirTerm *term = &block->term; if (term->value != MIR_NONE) term->value = resolve_remap(remap, term->value);
      for (uint32_t t = 0; t < mir_term_ntargets(term); t++) { MirTarget *tg = mir_term_target(term, t); for (uint32_t a = 0; a < tg->nargs; a++) tg->args[a] = resolve_remap(remap, tg->args[a]); }
    }
  }
  cx->str_literal = NULL; ms_arena_free(&scratch);
}

void mir_lower_ops(MirModule *module, const MirGlue *glue) {
  LowerCx cx = {.module = module, .glue = glue, .string_clone = MIR_NONE, .string_free = MIR_NONE, .obj_clone = MIR_NONE, .obj_drop = MIR_NONE, .alloc = MIR_NONE};
  const size_t nfuncs = module->funcs.len;
  mir_layouts_init(&cx.layouts, module);
  for (size_t i = 0; i < nfuncs; i++) lower_function(&cx, &module->funcs.ptr[i]);
  mir_layouts_free(&cx.layouts);
}

/* ---- pipeline driver ---- */

static bool verified(const MirModule *module, const char *pass, MsStrBuild *error) {
  MirVerifyErrors errors = {0}; const bool ok = mir_verify_module(module, false, &errors);
  if (!ok) {
    ms_strbuild_printf(error, "module does not verify after %s:", pass);
    for (size_t i = 0; i < errors.errors.len; i++) { ms_strbuild_append_byte(error, '\n'); mir_verify_error_text(&errors.errors.ptr[i], error); }
  }
  mir_verify_errors_free(&errors); return ok;
}

typedef struct RetCallSite {
  uint32_t fi;
  const MirInst *inst;
} RetCallSite;
MS_LIST_DEFINE(RetCallList, ret_call_list, RetCallSite)

bool mir_pipeline_prepare(MirModule *module, const MirPipelineOptions *options, MsStrBuild *error) {
  module->drops_cached = true; mir_array_results(module);
  RetCallList ret_calls = {0};
  MsArena scratch = ms_arena_new();
  for (size_t fi = 0; fi < module->funcs.len; fi++) {
    MirFunc *f = &module->funcs.ptr[fi];
    if (f->ret_view || f->blocks.len == 0) continue;
    bool any_ret = false;
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      if (f->blocks.ptr[bi].term.kind == MT_RET && f->blocks.ptr[bi].term.value != MIR_NONE) { any_ret = true; break; }
    }
    if (!any_ret) continue;
    uint8_t *is_ret = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, f->values.len + 1);
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      const MirTerm t = f->blocks.ptr[bi].term;
      if (t.kind == MT_RET && t.value != MIR_NONE && t.value <= f->values.len) is_ret[t.value] = 1;
    }
    for (size_t bi = 0; bi < f->blocks.len && !f->ret_view; bi++) {
      const MirInstList insts = f->blocks.ptr[bi].insts;
      for (size_t ii = 0; ii < insts.len; ii++) {
        const MirInst *inst = &insts.ptr[ii];
        if (inst->res == MIR_NONE || inst->res > f->values.len || !is_ret[inst->res]) continue;
        if (mir_result_views(module, f, inst)) { f->ret_view = true; break; }
        if (inst->op == MOP_Call && inst->imm.tag == MI_FUNC) ret_call_list_push(&ret_calls, (RetCallSite){(uint32_t)fi, inst});
      }
    }
  }
  ms_arena_free(&scratch);
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t i = 0; i < ret_calls.len; i++) {
      MirFunc *f = &module->funcs.ptr[ret_calls.ptr[i].fi];
      if (!f->ret_view && mir_result_views(module, f, ret_calls.ptr[i].inst)) { f->ret_view = true; changed = true; }
    }
  }
  ret_call_list_free(&ret_calls);
  (void)mir_depth_mark(module);
  return !options->verify || verified(module, "prepare", error);
}

bool mir_pipeline_finish(MirModule *module, const MirPipelineOptions *options, MirData *data, MsStrBuild *error) {
  if (options->count_ops) {
    const MirTy int_param = MIR_INT; const uint32_t add_rt = mir_extern_get(module, ms_span_of_text("msrt_ops_add"), &int_param, 1, MIR_VOID, true, MR_NONE);
    for (uint32_t i = 0; i < module->funcs.len; i++) {
      MirFunc *func = &module->funcs.ptr[i];
      for (uint32_t block = 0; block < func->blocks.len; block++) {
        MirBlockData *b = &func->blocks.ptr[block]; const MirLoc loc = b->insts.len > 0 ? b->insts.ptr[0].loc : b->term_loc;
        const MirValue count = mir_new_value(func, MIR_INT), done = mir_new_value(func, MIR_VOID);
        const MirInst c = mir_inst(MOP_Const, mir_imm_int((int64_t)b->insts.len + 1), count, loc, mir_args_copy(module, NULL, 0), 0);
        const MirInst call = mir_inst(MOP_Call, mir_imm_ext(add_rt), done, loc, mir_args_copy(module, &count, 1), 1);
        const uint32_t at = block == 0 ? mir_entry_insert_at(func) : 0;
        mir_block_insert(b, at, &call); mir_block_insert(b, at, &c);
      }
    }
  }
  (void)mir_expand(module, options->checks);
  if ((options->verify || options->verify_final) && !verified(module, "expand", error)) return false;
  MirGlue glue = {0}; mir_glue_run_and_expand(module, &glue); (void)mir_depth_lower(module);
  mir_lower_ops(module, &glue); mir_data_build(module, &glue, data); mir_glue_free(&glue); return true;
}

/* ---- array return lowering ---- */

void mir_array_results(MirModule *module) {
  const size_t nfuncs = module->funcs.len;
  bool *rewrite = MS_ARENA_NEW_ARRAY(&module->arena, bool, nfuncs + 1), any = false;
  for (size_t i = 0; i < nfuncs; i++) {
    const MirFunc *f = &module->funcs.ptr[i];
    rewrite[i] = (f->linkage != ML_INTERNAL || f->blocks.len != 0) && mir_ty_data(module, f->ret)->kind == MK_ARRAY;
    any = any || rewrite[i];
  }
  for (size_t i = 0; i < module->ifaces.len && !any; i++)
    for (uint32_t m = 0; m < module->ifaces.ptr[i].nmethods && !any; m++)
      any = mir_ty_data(module, module->ifaces.ptr[i].methods[m].ret)->kind == MK_ARRAY;
  if (!any) {
    for (size_t i = 0; i < nfuncs && !any; i++)
      for (size_t bi = 0; bi < module->funcs.ptr[i].blocks.len && !any; bi++)
        for (size_t ii = 0; ii < module->funcs.ptr[i].blocks.ptr[bi].insts.len && !any; ii++) {
          const MirInst *in = &module->funcs.ptr[i].blocks.ptr[bi].insts.ptr[ii];
          if ((mir_call_ind(in) || mir_call_method(in)) && in->res != MIR_NONE &&
              mir_ty_data(module, mir_value_ty(&module->funcs.ptr[i], in->res))->kind == MK_ARRAY)
            any = true;
        }
  }
  if (!any) return;
  for (size_t i = 0; i < nfuncs; i++)
    for (size_t bi = 0; bi < module->funcs.ptr[i].blocks.len; bi++)
      for (size_t ii = 0; ii < module->funcs.ptr[i].blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &module->funcs.ptr[i].blocks.ptr[bi].insts.ptr[ii];
        if (inst->imm.tag == MI_FUNC && !mir_call_fn(inst) && inst->imm.a < nfuncs &&
            module->funcs.ptr[inst->imm.a].kind == MFK_NORMAL && module->funcs.ptr[inst->imm.a].linkage == ML_INTERNAL)
          rewrite[inst->imm.a] = false;
      }
  MirLayouts layouts; mir_layouts_init(&layouts, module);
  for (size_t i = 0; i < module->ifaces.len; i++) {
    for (uint32_t m = 0; m < module->ifaces.ptr[i].nmethods; m++) {
      MirMethodSig *sig = &module->ifaces.ptr[i].methods[m];
      if (mir_ty_data(module, sig->ret)->kind != MK_ARRAY) continue;
      MirTy *params = MS_ARENA_NEW_ARRAY(&module->arena, MirTy, (size_t)sig->nparams + 1);
      params[0] = sig->ret;
      for (uint32_t p = 0; p < sig->nparams; p++) params[p + 1] = sig->params[p];
      sig->params = params; sig->nparams++; sig->owned <<= 1; sig->ret = MIR_VOID;
    }
  }
  MirTy *arrays = MS_ARENA_NEW_ARRAY(&module->arena, MirTy, nfuncs + 1);
  for (size_t i = 0; i < nfuncs; i++) {
    MirFunc *f = &module->funcs.ptr[i]; if (!rewrite[i]) continue;
    const uint32_t at = f->kind == MFK_NORMAL ? 0u : 1u;
    arrays[i] = f->ret; MirParam *params = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, (size_t)f->nparams + 1);
    for (uint32_t p = 0; p < at && p < f->nparams; p++) params[p] = f->params[p];
    params[at] = (MirParam){arrays[i], (uint8_t)MM_BORROW};
    for (uint32_t p = at; p < f->nparams; p++) params[p + 1] = f->params[p];
    f->params = params; f->nparams++; f->ret = MIR_VOID;
    if (f->blocks.len == 0) continue;
    MirBlockParamList entry = {0}; const MirValue ret_ptr = mir_new_value(f, arrays[i]);
    for (size_t p = 0; p < at && p < f->blocks.ptr[0].params.len; p++) mir_block_param_list_push(&entry, f->blocks.ptr[0].params.ptr[p]);
    mir_block_param_list_push(&entry, (MirBlockParam){ret_ptr, (uint8_t)MM_BORROW});
    for (size_t p = at; p < f->blocks.ptr[0].params.len; p++) mir_block_param_list_push(&entry, f->blocks.ptr[0].params.ptr[p]);
    f->blocks.ptr[0].params = entry;
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirBlockData *block = &f->blocks.ptr[bi]; if (block->term.kind != MT_RET || block->term.value == MIR_NONE) continue;
      MirEmit e = {module, f, &block->insts, block->term_loc}; const MirValue value = block->term.value;
      const MirValue copy[3] = {ret_ptr, value, me_int(&e, array_bytes(&layouts, arrays[i]))};
      (void)me_op(&e, MOP_MemCopy, copy, 3, mir_imm_none(), MIR_NONE);
      (void)me_op1(&e, MOP_Release, value, mir_imm_none(), MIR_NONE); block->term.value = MIR_NONE;
    }
  }
  for (size_t i = 0; i < nfuncs; i++) {
    MirFunc *f = &module->funcs.ptr[i];
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirInstList out = {0}; bool changed = false;
      for (size_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        MirInst inst = f->blocks.ptr[bi].insts.ptr[ii];
        MirTy arr_ty = MIR_NONE; uint32_t at = 0;
        if (mir_call_fn(&inst) && inst.imm.a < nfuncs && rewrite[inst.imm.a] && inst.res != MIR_NONE) {
          arr_ty = arrays[inst.imm.a];
          at = module->funcs.ptr[inst.imm.a].kind == MFK_NORMAL ? 0u : 1u;
        } else if ((mir_call_ind(&inst) || mir_call_method(&inst)) && inst.res != MIR_NONE &&
                   mir_ty_data(module, mir_value_ty(f, inst.res))->kind == MK_ARRAY) {
          arr_ty = mir_value_ty(f, inst.res);
          at = 1u;
        }
        if (arr_ty == MIR_NONE) { mir_inst_list_push(&out, inst); continue; }
        mir_inst_list_push(&out, mir_inst(MOP_Slot, mir_imm_int(array_bytes(&layouts, arr_ty)), inst.res, inst.loc, mir_args_copy(module, NULL, 0), 0));
        MirValue *args = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, (size_t)inst.nargs + 1);
        for (uint32_t a = 0; a < at && a < inst.nargs; a++) args[a] = inst.args[a];
        args[at] = inst.res;
        for (uint32_t a = at; a < inst.nargs; a++) args[a + 1] = inst.args[a];
        mir_inst_list_push(&out, mir_inst(MOP_Call, inst.imm, mir_new_value(f, MIR_VOID), inst.loc, args, inst.nargs + 1)); changed = true;
      }
      commit_block(&f->blocks.ptr[bi], &out, changed);
    }
  }
  mir_layouts_free(&layouts);
}
