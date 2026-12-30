/* compiler/mir/mir_pipeline.c: MIR pipeline driver (prepare, finish) and clone/drop/container lowering. */
#include "compiler/mir/mir_internal.h"
#include "compiler/mir/mir_pipeline.h"
#include "base/strbuild.h"

/* ---- pipeline driver and clone/drop/container lowering (formerly mir_lower_ops.c) ---- */

typedef enum LowerKind { LK_PLAIN, LK_STR, LK_OBJ, LK_GLUE } LowerKind;
typedef struct LowerCx {
  MirModule *module; const MirGlue *glue; MirLayouts layouts;
  uint32_t string_clone, string_free, obj_clone, obj_drop, alloc, prof_clone;
  const bool *str_literal;
  bool profile;
} LowerCx;

static uint32_t rt_extern(LowerCx *cx, uint32_t *cache, const char *name, const MirTy *params, uint32_t count, MirTy ret) {
  return mir_pass_extern(cx->module, cache, name, params, count, ret, ret != MIR_VOID, true, MR_NONE);
}
static void emit_prof_clone(LowerCx *cx, MirFunc *func, MirInstList *out, MirLoc loc) {
  const uint32_t rt = mir_pass_extern(cx->module, &cx->prof_clone, "msrt_prof_clone", NULL, 0, MIR_VOID, false, true, MR_NONE);
  const MirValue done = mir_new_value(func, MIR_VOID);
  mir_inst_list_push(out, mir_inst(MOP_Call, mir_imm_ext(rt), done, loc, mir_args_copy(cx->module, NULL, 0), 0));
}
static void to_call_rt(MirInst *inst, uint32_t ext) { inst->op = MOP_Call; inst->imm = mir_imm_ext(ext); }
static void to_call(MirInst *inst, uint32_t func) { inst->op = MOP_Call; inst->imm = mir_imm_func(func); }
static void commit_block(MirBlockData *block, MirInstList *out, bool changed) { if (changed) mir_block_set_insts(block, out); else mir_inst_list_free(out); }
static uint32_t array_bytes(MirLayouts *layouts, MirTy array) { const MirTyData *d = mir_ty_data(layouts->module, array); return mir_type_mem(layouts, d->elem).size * d->id; }

static void lower_containers(LowerCx *cx, MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList out = {0}; bool changed = false;
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      MirInst inst = func->blocks.ptr[bi].insts.ptr[ii]; MirEmit e = {cx->module, func, &out, inst.loc};
      if (inst.op == MOP_Clone && inst.nargs > 0) {
        const MirTy ty = mir_value_ty(func, inst.args[0]); const MirTyData *d = mir_ty_data(cx->module, ty);
        if (d->kind == MK_ARRAY) {
          if (cx->profile && !func->glue) emit_prof_clone(cx, func, &out, inst.loc);
          const uint32_t bytes = array_bytes(&cx->layouts, ty);
          const MirValue size = me_int(&e, bytes > 0 ? (int64_t)bytes : 1);
          const MirTy int_p = MIR_INT;
          const uint32_t alloc = rt_extern(cx, &cx->alloc, "msrt_alloc", &int_p, 1, MIR_PTR);
          mir_inst_list_push(&out, mir_inst(MOP_Call, mir_imm_ext(alloc), inst.res, inst.loc, mir_args_copy(cx->module, &size, 1), 1));
          if (mir_needs_clone(cx->module, d->elem)) (void)me_op2(&e, MOP_Call, inst.args[0], inst.res, mir_imm_func(mir_glue_find(cx->glue, MG_CLONE, ty, 0)), MIR_NONE);
          else if (bytes > 0) { const MirValue args[3] = {inst.res, inst.args[0], me_int(&e, bytes)}; (void)me_op(&e, MOP_MemCopy, args, 3, mir_imm_none(), MIR_NONE); }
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

static LowerKind kind_of(LowerCx *cx, MirTy ty, bool is_clone) {
  if (is_clone ? !mir_needs_clone(cx->module, ty) : !mir_needs_drop(cx->module, ty)) return LK_PLAIN;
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
    const MirValue src = resolve_remap(remap, inst->args[0]); const MirTy ty = mir_value_ty(func, src);
    const MirTyData *d = mir_ty_data(cx->module, mir_ty_unscoped(ty));
    if (d->kind == MK_TYPE && cx->module->type_defs.ptr[d->id].clone_fn1 != 0) {
      to_call(inst, cx->module->type_defs.ptr[d->id].clone_fn1 - 1); return false;
    }
    if (d->kind == MK_ALTERNATIVE && !d->is_opt && cx->module->alts.ptr[d->id].clone_fn1 != 0) {
      to_call(inst, cx->module->alts.ptr[d->id].clone_fn1 - 1); return false;
    }
    const LowerKind k = kind_of(cx, ty, true);
    if (k == LK_PLAIN || (k == LK_STR && cx->str_literal[src])) { remap[inst->res] = src; *any_remap = true; return true; }
    lower_rc_op(cx, inst, k, ty, true); return false;
  }
  if (inst->op == MOP_Drop) {
    const MirTy ty = mir_value_ty(func, inst->args[0]); const LowerKind k = kind_of(cx, ty, false);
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
        bool owns = false;
        for (uint32_t a = 0; a < inst->nargs; a++) owns = owns || mir_needs_drop(cx->module, mir_value_ty(func, inst->args[a]));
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
      const MirClosureLayout layout = mir_closure_layout(&cx->layouts, &cx->module->funcs.ptr[code]);
      const uint32_t header[3] = {mir_glue_find(cx->glue, MG_CLOSURE_CLONE, MIR_VOID, code),
                                  mir_glue_find(cx->glue, is_framed ? MG_CLOSURE_DROP_FRAMED : MG_CLOSURE_DROP, MIR_VOID, code), code};
      MirEmit e = {cx->module, func, &out, loc}; const MirTy int_p = MIR_INT; const MirValue sz = is_framed ? MIR_NONE : me_int(&e, (int64_t)layout.size);
      const MirValue obj = is_framed ? me_op(&e, MOP_Slot, NULL, 0, mir_imm_int((int64_t)layout.size), MIR_PTR)
                                     : me_call_ext(&e, rt_extern(cx, &cx->alloc, "msrt_alloc", &int_p, 1, MIR_PTR), &sz, 1, MIR_PTR);
      for (uint32_t h = 0; h < 3; h++) (void)me_op2(&e, MOP_Store, me_ptr_add(&e, obj, (int64_t)(h * 8)), me_op(&e, MOP_StaticAddr, NULL, 0, mir_imm_func(header[h]), MIR_PTR), (MirImm){.tag = MI_NONE, .c = 1}, MIR_NONE);
      for (uint32_t c = 0; c < layout.ncaptures && c < inst->nargs; c++) {
        if (layout.captures[c].leaves.len == 0) continue;
        (void)me_op2(&e, MOP_Store, me_ptr_add(&e, obj, layout.captures[c].offset), inst->args[c], (MirImm){.tag = MI_NONE, .c = 1}, MIR_NONE);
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
  const bool track_clones = cx->profile && !func->glue;
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList *insts = &func->blocks.ptr[bi].insts;
    if (track_clones) {
      MirInstList out = {0};
      for (size_t ii = 0; ii < insts->len; ii++) {
        MirInst inst = insts->ptr[ii];
        const bool was_clone = inst.op == MOP_Clone;
        if (!lower_inst(cx, func, &inst, remap, &any_remap)) {
          if (was_clone) emit_prof_clone(cx, func, &out, inst.loc);
          mir_inst_list_push(&out, inst);
        }
      }
      mir_block_set_insts(&func->blocks.ptr[bi], &out);
    } else {
      size_t kept = 0;
      for (size_t ii = 0; ii < insts->len; ii++) if (!lower_inst(cx, func, &insts->ptr[ii], remap, &any_remap)) insts->ptr[kept++] = insts->ptr[ii];
      insts->len = kept;
    }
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

static void mir_lower_ops_ex(MirModule *module, const MirGlue *glue, bool profile) {
  LowerCx cx = {.module = module, .glue = glue, .string_clone = MIR_NONE, .string_free = MIR_NONE,
                .obj_clone = MIR_NONE, .obj_drop = MIR_NONE, .alloc = MIR_NONE, .prof_clone = MIR_NONE, .profile = profile};
  const size_t nfuncs = module->funcs.len;
  mir_layouts_init(&cx.layouts, module);
  for (size_t i = 0; i < nfuncs; i++) lower_function(&cx, &module->funcs.ptr[i]);
  mir_layouts_free(&cx.layouts);
}

void mir_lower_ops(MirModule *module, const MirGlue *glue) { mir_lower_ops_ex(module, glue, false); }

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
  module->drops_cached = true;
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

static void insert_prof_ops(MirModule *module, const uint32_t *fn_ids, uint32_t orig_nfuncs) {
  const MirTy params[2] = {MIR_INT, MIR_INT};
  const uint32_t ops_rt = mir_extern_get(module, ms_span_of_text("msrt_prof_ops"), params, 2, MIR_VOID, true, MR_NONE);
  for (uint32_t i = 0; i < orig_nfuncs; i++) {
    const uint32_t fn_id = fn_ids[i];
    if (fn_id == 0) continue;
    MirFunc *func = &module->funcs.ptr[i];
    for (uint32_t block = 0; block < func->blocks.len; block++) {
      MirBlockData *b = &func->blocks.ptr[block];
      const MirLoc loc = b->insts.len > 0 ? b->insts.ptr[0].loc : b->term_loc;
      const MirValue id_v = mir_new_value(func, MIR_INT), cnt_v = mir_new_value(func, MIR_INT);
      const MirValue done = mir_new_value(func, MIR_VOID);
      const MirValue args[2] = {id_v, cnt_v};
      const MirInst ci = mir_inst(MOP_Const, mir_imm_int((int64_t)fn_id), id_v, loc, mir_args_copy(module, NULL, 0), 0);
      const MirInst cc = mir_inst(MOP_Const, mir_imm_int((int64_t)b->insts.len + 1), cnt_v, loc, mir_args_copy(module, NULL, 0), 0);
      const MirInst call = mir_inst(MOP_Call, mir_imm_ext(ops_rt), done, loc, mir_args_copy(module, args, 2), 2);
      const uint32_t at = block == 0 ? mir_entry_insert_at(func) : 0;
      mir_block_insert(b, at, &call); mir_block_insert(b, at, &cc); mir_block_insert(b, at, &ci);
    }
  }
}

static void insert_prof_scopes(MirModule *module, const uint32_t *fn_ids, uint32_t orig_nfuncs) {
  const MirTy enter_params[2] = {MIR_INT, MIR_STR}, int_param = MIR_INT;
  const uint32_t enter_rt = mir_extern_get(module, ms_span_of_text("msrt_prof_enter"), enter_params, 2, MIR_INT, true, MR_NONE);
  const uint32_t leave_rt = mir_extern_get(module, ms_span_of_text("msrt_prof_leave"), &int_param, 1, MIR_VOID, true, MR_NONE);
  for (uint32_t i = 0; i < orig_nfuncs; i++) {
    const uint32_t fn_id = fn_ids[i];
    if (fn_id == 0) continue;
    MirFunc *func = &module->funcs.ptr[i];
    if (func->blocks.len == 0) continue;
    const MsName shown = func->display != MS_NAME_EMPTY ? func->display : func->name;
    const uint32_t str_id = mir_add_string(module, ms_names_span(&module->names, shown));
    MirBlockData *entry = &func->blocks.ptr[0];
    const MirLoc eloc = entry->insts.len > 0 ? entry->insts.ptr[0].loc : func->loc;
    const MirValue id_v = mir_new_value(func, MIR_INT), nm_v = mir_new_value(func, MIR_STR);
    const MirValue prev = mir_new_value(func, MIR_INT);
    const MirValue eargs[2] = {id_v, nm_v};
    const MirInst ci = mir_inst(MOP_Const, mir_imm_int((int64_t)fn_id), id_v, eloc, mir_args_copy(module, NULL, 0), 0);
    const MirInst cn = mir_inst(MOP_Const, mir_imm_str(str_id), nm_v, eloc, mir_args_copy(module, NULL, 0), 0);
    const MirInst ec = mir_inst(MOP_Call, mir_imm_ext(enter_rt), prev, eloc, mir_args_copy(module, eargs, 2), 2);
    const uint32_t at = mir_entry_insert_at(func);
    mir_block_insert(entry, at, &ec); mir_block_insert(entry, at, &cn); mir_block_insert(entry, at, &ci);
    for (uint32_t bi = 0; bi < func->blocks.len; bi++) {
      MirBlockData *b = &func->blocks.ptr[bi];
      if (b->term.kind != MT_RET && b->term.kind != MT_FAULT) continue;
      const MirValue done = mir_new_value(func, MIR_VOID);
      const MirInst lc = mir_inst(MOP_Call, mir_imm_ext(leave_rt), done, b->term_loc, mir_args_copy(module, &prev, 1), 1);
      mir_inst_list_push(&b->insts, lc);
    }
  }
}

bool mir_pipeline_finish(MirModule *module, const MirPipelineOptions *options, MirData *data, MsStrBuild *error) {
  MsArena prof_scratch = ms_arena_new();
  const uint32_t orig_nfuncs = (uint32_t)module->funcs.len;
  uint32_t *fn_ids = NULL;
  if (options->profile) {
    fn_ids = MS_ARENA_NEW_ARRAY(&prof_scratch, uint32_t, orig_nfuncs + 1);
    uint32_t next_id = 1;
    for (uint32_t i = 0; i < orig_nfuncs; i++) {
      const MirFunc *f = &module->funcs.ptr[i];
      if (!f->glue && !f->c_abi && f->blocks.len > 0) fn_ids[i] = next_id++;
    }
    insert_prof_ops(module, fn_ids, orig_nfuncs);
  } else if (options->count_ops) {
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
  if ((options->verify || options->verify_final) && !verified(module, "expand", error)) { ms_arena_free(&prof_scratch); return false; }
  MirGlue glue = {0}; mir_glue_run_and_expand(module, &glue); (void)mir_depth_lower(module);
  mir_lower_ops_ex(module, &glue, options->profile);
  if (options->profile) insert_prof_scopes(module, fn_ids, orig_nfuncs);
  ms_arena_free(&prof_scratch);
  mir_data_build(module, &glue, data); mir_glue_free(&glue); return true;
}
