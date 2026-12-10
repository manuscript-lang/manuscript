/* compiler/mir/mir_builder.c: MIR function builder with Braun-et-al SSA construction for mutable variables. */
#include "base/alloc.h"
#include "base/strbuild.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_pass.h"

enum { MAX_READ_DEPTH = 100000 };

static MirBlockLinks *links_of(MirBuilder *builder, MirBlock block) {
  while (builder->links.len <= block) mir_block_links_list_push(&builder->links, (MirBlockLinks){0});
  return &builder->links.ptr[block];
}

static void set_forward(MirBuilder *builder, MirValue from, MirValue to) {
  while (builder->forward.len <= from) mir_idlist_push(&builder->forward, MIR_NONE);
  builder->forward.ptr[from] = to;
}

static MirValue resolve(MirBuilder *builder, MirValue value) {
  MirValue end = value;
  while (end < builder->forward.len && builder->forward.ptr[end] != MIR_NONE) end = builder->forward.ptr[end];
  if (end != value) builder->forward.ptr[value] = end;
  return end;
}

void mir_b_init(MirBuilder *builder, MirModule *module, MsName name, const MirParam *params, uint32_t count,
                MirTy ret) {
  *builder = (MirBuilder){.module = module, .loc = MIR_LOC_NONE};
  mir_func_init(module, &builder->func, name, params, count, ret);
  links_of(builder, 0)->sealed = true;
}

void mir_b_init_fast_path(MirBuilder *builder, MirModule *module, MsName name, const MirParam *params,
                          uint32_t count, MirTy ret) {
  MsStrBuild unique = ms_strbuild_new();
  ms_strbuild_append_text(&unique, "__ms_fast_");
  ms_strbuild_append(&unique, ms_names_span(&module->names, name));
  ms_strbuild_printf(&unique, ".%u", (unsigned)module->funcs.len);
  const MsName unique_name = mir_name(module, ms_strbuild_span(&unique));
  ms_strbuild_free(&unique);
  mir_b_init(builder, module, unique_name, params, count, ret);
  builder->func.linkage = ML_INTERNAL;
  builder->func.inline_hint = MINL_ALWAYS;
}

void mir_b_params(const MirBuilder *builder, MirValue *out, uint32_t count) {
  const MirBlockParamList *entry = &builder->func.blocks.ptr[0].params;
  for (uint32_t i = 0; i < count; i++) out[i] = i < entry->len ? entry->ptr[i].value : MIR_NONE;
}

MirBlock mir_b_new_block(MirBuilder *builder) {
  const MirBlock block = mir_new_block(&builder->func);
  links_of(builder, block)->sealed = false;
  return block;
}

MirValue mir_b_add_block_param(MirBuilder *builder, MirBlock block, MirTy ty, MirMode mode) {
  const MirValue value = mir_new_value(&builder->func, ty);
  mir_block_param_list_push(&builder->func.blocks.ptr[block].params, (MirBlockParam){value, (uint8_t)mode});
  return value;
}

MirValue mir_b_emit(MirBuilder *builder, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy res_ty) {
  const MirValue res = res_ty == MIR_NONE ? MIR_NONE : mir_new_value(&builder->func, res_ty);
  const MirInst inst = mir_inst(op, imm, res, builder->loc, mir_args_copy(builder->module, args, nargs), nargs);
  MirInstList *insts = &builder->func.blocks.ptr[builder->cur].insts;
  const uint32_t inst_idx = (uint32_t)insts->len;
  mir_inst_list_push(insts, inst);
  if (inst.res != MIR_NONE) {
    while (builder->def_block.len <= inst.res) {
      mir_idlist_push(&builder->def_block, MIR_NONE);
      mir_idlist_push(&builder->def_inst, MIR_NONE);
    }
    builder->def_block.ptr[inst.res] = builder->cur;
    builder->def_inst.ptr[inst.res] = inst_idx;
  }
  if (mir_is_scope_op(&inst, MSO_OWN) && nargs == 1) {
    const MirValue owned = args[0];
    while (builder->own_block.len <= owned) mir_idlist_push(&builder->own_block, MIR_NONE);
    const MirBlock prev = builder->own_block.ptr[owned];
    if (prev == MIR_NONE || builder->func.blocks.ptr[prev].term.kind == MT_RET) builder->own_block.ptr[owned] = builder->cur;
  }
  return inst.res;
}

MirValue mir_b_iconst(MirBuilder *builder, int64_t v) { return mir_b_emit(builder, MOP_Const, NULL, 0, (MirImm){.tag = MI_INT, .i = v}, MIR_INT); }
MirValue mir_b_bconst(MirBuilder *builder, bool v) { return mir_b_emit(builder, MOP_Const, NULL, 0, (MirImm){.tag = MI_BOOL, .a = v ? 1u : 0u}, MIR_BOOL); }
MirValue mir_b_unit(MirBuilder *builder) { return mir_b_emit(builder, MOP_Const, NULL, 0, (MirImm){0}, MIR_VOID); }
MirValue mir_b_shift(MirBuilder *b, MirShift kind, MirValue l, MirValue r) { const MirValue args[2] = {l, r}; return mir_b_emit(b, MOP_Shift, args, 2, mir_imm_kind(kind), mir_b_ty(b, l)); }
MirValue mir_b_binop(MirBuilder *b, MirOp op, MirValue l, MirValue r) { const MirValue args[2] = {l, r}; return mir_b_emit(b, op, args, 2, (MirImm){0}, mir_b_ty(b, l)); }
MirValue mir_b_icmp(MirBuilder *b, MirCc cc, MirValue l, MirValue r) {
  const MirValue args[2] = {l, r};
  return mir_b_emit(b, MOP_ICmp, args, 2, mir_imm_cc(mir_b_ty(b, l) == MIR_UINT64 ? mir_cc_unsigned(cc) : cc), MIR_BOOL);
}
MirValue mir_b_select(MirBuilder *b, MirValue c, MirValue y, MirValue n) { const MirValue args[3] = {c, y, n}; return mir_b_emit(b, MOP_Select, args, 3, (MirImm){0}, mir_b_ty(b, y)); }
MirValue mir_b_list_new(MirBuilder *b, MirTy elem, MirValue cap) { return mir_b_emit(b, MOP_ListNew, &cap, 1, (MirImm){0}, mir_ty_list(b->module, elem)); }
MirValue mir_b_call_rt(MirBuilder *b, uint32_t ext, const MirValue *args, uint32_t nargs) {
  return mir_b_emit(b, MOP_Call, args, nargs, (MirImm){.tag = MI_EXT, .a = ext}, b->module->externs.ptr[ext].ret);
}

static bool is_variant_of(const MirModule *module, MirTy have, MirTy want) {
  const MirTyData *hd = mir_ty_data(module, have), *wd = mir_ty_data(module, want);
  if (hd->kind != MK_ALT || wd->kind != MK_ALT) return false;
  const MirAltDef *ha = &module->alts.ptr[hd->id], *wa = &module->alts.ptr[wd->id];
  if (ha->borrowed == 0 || wa->borrowed != 0 || ha->name != wa->name || ha->ncases < wa->ncases) return false;
  for (uint32_t i = 0; i < wa->ncases; i++) {
    const MirCaseDef *l = &ha->cases[i], *r = &wa->cases[i];
    if (l->name != r->name || l->nfields != r->nfields) return false;
    for (uint32_t f = 0; f < l->nfields; f++) if (l->fields[f].name != r->fields[f].name || l->fields[f].ty != r->fields[f].ty) return false;
  }
  return true;
}

MirValue mir_b_call(MirBuilder *builder, uint32_t func, const MirValue *args, uint32_t nargs) {
  const MirFunc *callee = &builder->module->funcs.ptr[func];
  MirValue stack_args[16], *plain = NULL;
  for (uint32_t i = 0; i < nargs; i++) {
    if (i < callee->nparams && callee->params[i].mode == MM_BORROW &&
        is_variant_of(builder->module, mir_b_ty(builder, args[i]), callee->params[i].ty)) {
      if (plain == NULL) {
        plain = nargs <= 16 ? stack_args : ms_alloc_zeroed(nargs * sizeof *plain);
        __builtin_memcpy(plain, args, nargs * sizeof *plain);
      }
      plain[i] = mir_b_emit(builder, MOP_AltPlain, &args[i], 1, (MirImm){0}, callee->params[i].ty);
    }
  }
  const MirValue result = mir_b_emit(builder, MOP_Call, plain != NULL ? plain : args, nargs,
                                     (MirImm){.tag = MI_FUNC, .a = func}, callee->ret);
  if (plain != NULL && plain != stack_args) ms_free(plain);
  return result;
}

/* ---- terminators ---- */

static MirTerm *end_term(MirBuilder *builder, MirTermKind kind) {
  MirTerm *term = &builder->func.blocks.ptr[builder->cur].term;
  *term = (MirTerm){.kind = (uint8_t)kind, .value = MIR_NONE};
  return term;
}

static void record_term_edges(MirBuilder *builder) {
  MirBlockData *block = &builder->func.blocks.ptr[builder->cur];
  block->term_loc = builder->loc;
  for (uint32_t i = 0; i < mir_term_ntargets(&block->term); i++) {
    mir_idlist_push(&links_of(builder, mir_term_target(&block->term, i)->block)->preds, builder->cur);
  }
}

void mir_b_br(MirBuilder *b, MirBlock to, const MirValue *args, uint32_t nargs) {
  end_term(b, MT_BR)->a = (MirTarget){to, mir_args_copy(b->module, args, nargs), nargs};
  record_term_edges(b);
}
void mir_b_br_if(MirBuilder *b, MirValue cond, MirBlock then, const MirValue *ta, uint32_t nthen,
                 MirBlock otherwise, const MirValue *ea, uint32_t nelse) {
  MirTerm *t = end_term(b, MT_CONDBR);
  t->value = cond;
  t->a = (MirTarget){then, mir_args_copy(b->module, ta, nthen), nthen};
  t->b = (MirTarget){otherwise, mir_args_copy(b->module, ea, nelse), nelse};
  record_term_edges(b);
}
void mir_b_switch(MirBuilder *b, MirValue value, const MirCase *cases, uint32_t ncases, MirBlock fallback) {
  MirTerm *t = end_term(b, MT_SWITCH);
  t->value = value;
  t->cases = MS_ARENA_NEW_ARRAY(&b->module->arena, MirCase, (size_t)ncases + 1);
  for (uint32_t i = 0; i < ncases; i++) t->cases[i] = (MirCase){cases[i].value, {cases[i].target.block, NULL, 0}};
  t->ncases = ncases;
  t->b = (MirTarget){fallback, NULL, 0};
  record_term_edges(b);
}
void mir_b_ret(MirBuilder *b, MirValue value) { end_term(b, MT_RET)->value = value; record_term_edges(b); }
void mir_b_fault(MirBuilder *b, MirFault kind) { end_term(b, MT_FAULT)->fault = (uint8_t)kind; record_term_edges(b); }
void mir_b_unreachable(MirBuilder *b) { (void)end_term(b, MT_UNREACHABLE); record_term_edges(b); }

/* ---- variables ---- */

static MirVar declare(MirBuilder *b, MirTy ty, MirMode mode, bool single) {
  mir_var_info_list_push(&b->vars, (MirVarInfo){ty, (uint8_t)mode, single, MIR_NONE});
  return (MirVar)(b->vars.len - 1);
}
MirVar mir_b_declare_var(MirBuilder *b, MirTy ty, MirMode mode) { return declare(b, ty, mode, false); }
MirVar mir_b_declare_single(MirBuilder *b, MirTy ty, MirMode mode) { return declare(b, ty, mode, true); }

static void set_def(MirBuilder *b, MirVar var, MirBlock block, MirValue value) {
  mir_def_map_put(&b->defs, (MirVarBlock){var, block}, value);
}
void mir_b_def_var(MirBuilder *b, MirVar var, MirValue value) {
  MirVarInfo *info = &b->vars.ptr[var];
  if (info->single) info->only_def = value;
  else set_def(b, var, b->cur, value);
}

static uint32_t param_index(const MirBuilder *b, MirBlock block, MirValue param) {
  const MirBlockParamList *p = &b->func.blocks.ptr[block].params;
  for (uint32_t i = 0; i < p->len; i++) if (p->ptr[i].value == param) return i;
  return (uint32_t)p->len;
}

static MirValue read_var(MirBuilder *builder, MirVar var, MirBlock block);

static void add_phi_operands(MirBuilder *b, MirVar var, MirBlock block, MirValue param) {
  const uint32_t index = param_index(b, block, param);
  const size_t npreds = links_of(b, block)->preds.len;
  for (size_t k = 0; k < npreds; k++) {
    bool seen = false;
    for (size_t j = 0; j < k && !seen; j++) seen = links_of(b, block)->preds.ptr[j] == links_of(b, block)->preds.ptr[k];
    if (seen) continue;
    const MirBlock pred = links_of(b, block)->preds.ptr[k];
    const MirValue value = read_var(b, var, pred);
    MirTerm *term = &b->func.blocks.ptr[pred].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      MirTarget *target = mir_term_target(term, t);
      if (target->block == block && target->nargs <= index) {
        const uint32_t next = index + 1;
        MirValue *grown = MS_ARENA_NEW_ARRAY(&b->module->arena, MirValue, next);
        if (target->nargs != 0) __builtin_memcpy(grown, target->args, sizeof(MirValue) * target->nargs);
        for (uint32_t i = target->nargs; i < next; i++) grown[i] = value;
        target->args = grown; target->nargs = next;
      }
    }
  }
}

static bool uniform_operand(MirBuilder *b, MirBlock block, uint32_t index, MirValue param, MirValue *same) {
  uint32_t edges = 0;
  *same = MIR_NONE;
  const size_t npreds = links_of(b, block)->preds.len;
  for (size_t k = 0; k < npreds; k++) {
    MirTerm *term = &b->func.blocks.ptr[links_of(b, block)->preds.ptr[k]].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirTarget *target = mir_term_target(term, t);
      if (target->block != block) continue;
      edges++;
      if (index >= target->nargs) return false;
      const MirValue operand = resolve(b, target->args[index]);
      if (operand == param) continue;
      if (*same != MIR_NONE && *same != operand) return false;
      *same = operand;
    }
  }
  return edges > 0 && *same != MIR_NONE;
}

static MirValue without_trivial_param(MirBuilder *b, MirVar var, MirBlock block, MirValue param) {
  const uint32_t index = param_index(b, block, param);
  MirValue same = MIR_NONE;
  if (!uniform_operand(b, block, index, param, &same)) return param;
  const size_t npreds = links_of(b, block)->preds.len;
  for (size_t k = 0; k < npreds; k++) {
    MirTerm *term = &b->func.blocks.ptr[links_of(b, block)->preds.ptr[k]].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      MirTarget *target = mir_term_target(term, t);
      if (target->block == block && target->nargs > index) {
        for (uint32_t a = index + 1; a < target->nargs; a++) target->args[a - 1] = target->args[a];
        target->nargs--;
      }
    }
  }
  MirBlockParamList *params = &b->func.blocks.ptr[block].params;
  for (size_t at = (size_t)index + 1; at < params->len; at++) params->ptr[at - 1] = params->ptr[at];
  params->len--;
  set_def(b, var, block, same);
  set_forward(b, param, same);
  return same;
}

static MirValue read_var_slow(MirBuilder *b, MirVar var, MirBlock block) {
  const MirVarInfo info = b->vars.ptr[var];
  const MirBlockLinks *links = links_of(b, block);
  if (!links->sealed) {
    const MirValue value = mir_b_add_block_param(b, block, info.ty, (MirMode)info.mode);
    MirBlockLinks *w = links_of(b, block);
    mir_var_list_push(&w->waiting_var, var);
    mir_idlist_push(&w->waiting_param, value);
    return value;
  }
  if (links->preds.len == 1) return read_var(b, var, links->preds.ptr[0]);
  if (links->preds.len == 0) { b->failed = true; return mir_b_iconst(b, 0); }
  const MirValue param = mir_b_add_block_param(b, block, info.ty, (MirMode)info.mode);
  set_def(b, var, block, param);
  add_phi_operands(b, var, block, param);
  return without_trivial_param(b, var, block, param);
}

static MirValue read_var(MirBuilder *b, MirVar var, MirBlock block) {
  const MirVarInfo info = b->vars.ptr[var];
  if (info.single) return resolve(b, info.only_def);
  const MirValue *known = mir_def_map_get(&b->defs, (MirVarBlock){var, block});
  if (known != NULL) return resolve(b, *known);
  if (++b->depth > MAX_READ_DEPTH) { b->failed = true; b->depth--; return info.only_def; }
  const MirValue value = read_var_slow(b, var, block);
  set_def(b, var, block, value);
  b->depth--;
  return value;
}

MirValue mir_b_use_var(MirBuilder *b, MirVar var) { return read_var(b, var, b->cur); }

void mir_b_seal_block(MirBuilder *b, MirBlock block) {
  if (links_of(b, block)->sealed) return;
  links_of(b, block)->sealed = true;
  const size_t count = links_of(b, block)->waiting_var.len;
  for (size_t i = 0; i < count; i++) {
    const MirBlockLinks *links = links_of(b, block);
    const MirVar var = links->waiting_var.ptr[i];
    const MirValue param = links->waiting_param.ptr[i];
    add_phi_operands(b, var, block, param);
    (void)without_trivial_param(b, var, block, param);
  }
}

/* ---- finishing ---- */

bool mir_b_into_func(MirBuilder *b, MirFunc *out) {
  if (b->forward.len != 0) {
    for (size_t blk = 0; blk < b->func.blocks.len; blk++) {
      MirInstList *insts = &b->func.blocks.ptr[blk].insts;
      for (size_t at = 0; at < insts->len; at++) {
        for (uint32_t a = 0; a < insts->ptr[at].nargs; a++) insts->ptr[at].args[a] = resolve(b, insts->ptr[at].args[a]);
      }
      MirTerm *term = &b->func.blocks.ptr[blk].term;
      if ((term->kind == MT_CONDBR || term->kind == MT_SWITCH || term->kind == MT_RET) && term->value != MIR_NONE) {
        term->value = resolve(b, term->value);
      }
      for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
        MirTarget *target = mir_term_target(term, t);
        for (uint32_t a = 0; a < target->nargs; a++) target->args[a] = resolve(b, target->args[a]);
      }
    }
  }
  for (size_t i = 0; i < b->func.names.len; i++) b->func.names.ptr[i].value = resolve(b, b->func.names.ptr[i].value);
  const bool ok = !b->failed;
  *out = b->func;
  for (size_t i = 0; i < b->links.len; i++) {
    mir_idlist_free(&b->links.ptr[i].preds);
    mir_var_list_free(&b->links.ptr[i].waiting_var);
    mir_idlist_free(&b->links.ptr[i].waiting_param);
  }
  mir_block_links_list_free(&b->links); mir_var_info_list_free(&b->vars); mir_def_map_free(&b->defs);
  mir_idlist_free(&b->forward); mir_idlist_free(&b->def_block); mir_idlist_free(&b->def_inst); mir_idlist_free(&b->own_block);
  return ok;
}

bool mir_b_finish(MirBuilder *builder, uint32_t *id) {
  MirFunc func = {0};
  MirModule *module = builder->module;
  if (!mir_b_into_func(builder, &func)) return false;
  *id = mir_add_func(module, &func);
  return true;
}

uint32_t mir_b_open_scope(MirBuilder *builder, MsName name, uint32_t file, uint32_t call_line) {
  const uint32_t outer = builder->loc.scope;
  mir_scope_list_push(&builder->func.scopes,
                      (MirScope){.name = name, .file = file, .parent = outer, .call_line = call_line});
  builder->loc.scope = (uint32_t)builder->func.scopes.len;
  return outer;
}

void mir_b_close_scope(MirBuilder *builder, uint32_t outer) { builder->loc.scope = outer; }
