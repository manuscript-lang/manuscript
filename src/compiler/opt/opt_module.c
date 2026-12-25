/* compiler/opt/opt_module.c: module-level passes — closure specialization, leaf inlining, depth stripping, dead-function elimination, string/bytes reuse. */
#include "compiler/opt/opt_internal.h"

/* ---- closure specialization ---- */

enum { CS_MAX_SPECS = 256, CS_MAX_INSTS = 2000, CS_MAX_ROUNDS = 6, CS_MAX_PARAMS = 4 };
typedef struct CsSpecInfo { uint32_t count, param[CS_MAX_PARAMS], closure[CS_MAX_PARAMS]; } CsSpecInfo;

static bool cs_safe_always_inline(const MirModule *m, uint32_t closure_id, uint32_t callee_id) {
  const MirFunc *f = &m->funcs.ptr[closure_id];
  if (f->inline_hint != MINL_AUTO || mir_inst_count(f) > 120) return false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (mir_call_ind(in) || mir_call_method(in)) return false;
      if (mir_call_fn(in) && (in->imm.a == closure_id || in->imm.a == callee_id)) return false;
    }
  }
  return true;
}

static bool cs_param_used_as_call(const MirFunc *f, uint32_t param_idx) {
  if (f->blocks.len == 0 || param_idx >= f->blocks.ptr[0].params.len) return false;
  const MirValue pv = f->blocks.ptr[0].params.ptr[param_idx].value;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (mir_call_ind(in) && in->nargs > 0 && in->args[0] == pv) return true;
      if (mir_call_fn(in) && opt_inst_uses(in, pv)) return true;
    }
  }
  return false;
}

static uint32_t cs_specialize(MirModule *m, uint32_t callee_id, uint32_t param_idx, uint32_t closure_id) {
  MirFunc spec;
  opt_func_deep_clone(m, &m->funcs.ptr[callee_id], &spec);
  spec.linkage = ML_INTERNAL;
  if (cs_safe_always_inline(m, closure_id, callee_id)) m->funcs.ptr[closure_id].inline_hint = MINL_ALWAYS;
  MsStrBuild full = ms_strbuild_new();
  ms_strbuild_append(&full, ms_names_span(&m->names, m->funcs.ptr[callee_id].name));
  ms_strbuild_printf(&full, ".cs%u.", param_idx);
  ms_strbuild_append(&full, ms_names_span(&m->names, m->funcs.ptr[closure_id].name));
  spec.name = mir_name(m, ms_strbuild_span(&full));
  ms_strbuild_free(&full);
  const MirValue pv = spec.blocks.ptr[0].params.ptr[param_idx].value;
  for (uint32_t b = 0; b < spec.blocks.len; b++) {
    MirBlockData *blk = &spec.blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      MirInst *in = &blk->insts.ptr[i];
      if (mir_call_ind(in) && in->nargs > 0 && in->args[0] == pv) in->imm = (MirImm){.tag = MI_FUNC, .a = closure_id};
    }
  }
  return mir_add_func(m, &spec);
}

bool opt_closure_spec(MirModule *m) {
  MsArena arena = ms_arena_new();
  OptCache made = {0};
  bool changed = false;
  uint32_t spec_count = 0;
  const size_t info_cap = m->funcs.len + CS_MAX_SPECS + 16;
  CsSpecInfo *info = MS_ARENA_NEW_ARRAY(&arena, CsSpecInfo, info_cap);
  for (uint32_t round = 0; round < CS_MAX_ROUNDS && spec_count < CS_MAX_SPECS; round++) {
    bool round_changed = false;
    const uint32_t nfuncs = (uint32_t)m->funcs.len;
    for (uint32_t fi = 0; fi < nfuncs && spec_count < CS_MAX_SPECS; fi++) {
      const uint32_t nblocks = (uint32_t)m->funcs.ptr[fi].blocks.len, nvals = (uint32_t)m->funcs.ptr[fi].values.len;
      if (nblocks == 0 || nvals == 0) continue;
      uint32_t *known = opt_new_u32_none(&arena, nvals);
      bool any = false;
      for (uint32_t k = 0; fi < info_cap && k < info[fi].count; k++) {
        const uint32_t p = info[fi].param[k];
        if (p < m->funcs.ptr[fi].blocks.ptr[0].params.len) { known[m->funcs.ptr[fi].blocks.ptr[0].params.ptr[p].value] = info[fi].closure[k]; any = true; }
      }
      for (uint32_t b = 0; b < nblocks; b++) {
        const MirBlockData *blk = &m->funcs.ptr[fi].blocks.ptr[b];
        for (uint32_t i = 0; i < blk->insts.len; i++) {
          const MirInst *in = &blk->insts.ptr[i];
          if (in->op == MOP_ClosureNew && in->res != MIR_NONE && in->imm.tag == MI_FUNC &&
              m->funcs.ptr[in->imm.a].kind == MFK_CLOSURE && m->funcs.ptr[in->imm.a].inline_hint != MINL_NEVER) {
            known[in->res] = in->imm.a; any = true;
          }
        }
      }
      if (!any) continue;
      for (uint32_t b = 0; b < nblocks && spec_count < CS_MAX_SPECS; b++) {
        const uint32_t ninsts = (uint32_t)m->funcs.ptr[fi].blocks.ptr[b].insts.len;
        for (uint32_t i = 0; i < ninsts && spec_count < CS_MAX_SPECS; i++) {
          const MirInst *in = &m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i];
          if (!mir_call_fn(in) || in->imm.a >= m->funcs.len) continue;
          const uint32_t callee_id = in->imm.a;
          const MirFunc *callee = &m->funcs.ptr[callee_id];
          if (callee->blocks.len == 0 || callee->inline_hint == MINL_NEVER || callee_id == fi || mir_inst_count(callee) > CS_MAX_INSTS) continue;
          for (uint32_t a = 0; a < in->nargs && a < callee->nparams; a++) {
            const uint32_t g = known[in->args[a]];
            if (g == MIR_NONE) continue;
            bool dup = false;
            for (uint32_t k = 0; callee_id < info_cap && k < info[callee_id].count; k++) dup |= info[callee_id].param[k] == a && info[callee_id].closure[k] == g;
            if (dup || mir_ty_data(m, callee->params[a].ty)->kind != MK_FN || callee->params[a].mode != MM_BORROW || !cs_param_used_as_call(callee, a)) continue;
            const uint64_t key[3] = {callee_id, a, g};
            uint32_t spec = opt_cache_get(&made, key, 3);
            if (spec == MIR_NONE) {
              spec = cs_specialize(m, callee_id, a, g);
              if (spec < info_cap) {
                if (callee_id < info_cap) info[spec] = info[callee_id];
                if (info[spec].count < CS_MAX_PARAMS) { info[spec].param[info[spec].count] = a; info[spec].closure[info[spec].count++] = g; }
              }
              opt_cache_put(&arena, &made, key, 3, spec);
              spec_count++;
            }
            m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i].imm.a = spec;
            round_changed = changed = true;
            break;
          }
        }
      }
    }
    if (!round_changed) break;
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- leaf inlining (Debug Cranelift fast path) ---- */

enum { LEAF_MAX_INSTS = 24 };
typedef struct LeafMap { const MirValue *value; const MirBlock *block; uint32_t scope_base; bool hidden; } LeafMap;

static MirTarget leaf_map_target(MirModule *m, const LeafMap *map, const MirTarget *t) {
  MirTarget out = {.block = map->block[t->block], .nargs = t->nargs, .args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)t->nargs + 1)};
  for (uint32_t i = 0; i < t->nargs; i++) out.args[i] = map->value[t->args[i]];
  return out;
}

static MirLoc leaf_map_loc(const LeafMap *map, MirLoc l, MirLoc call) {
  if (l.scope == 0 && (map->hidden || l.line == 0)) return call;
  l.scope += map->scope_base + (map->hidden ? 0 : 1);
  return l;
}

static void leaf_copy_block(MirModule *m, MirFunc *f, const LeafMap *map, const MirBlockData *cb, MirBlock at, MirBlock cont, const MirInst *call) {
  MirBlockData blk = mir_block_empty();
  blk.cold = cb->cold;
  for (uint32_t i = 0; i < cb->params.len; i++) mir_block_param_list_push(&blk.params, (MirBlockParam){map->value[cb->params.ptr[i].value], cb->params.ptr[i].mode});
  for (uint32_t i = 0; i < cb->insts.len; i++) {
    MirInst in = cb->insts.ptr[i];
    MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)in.nargs + 1);
    for (uint32_t a = 0; a < in.nargs; a++) args[a] = map->value[in.args[a]];
    in.args = args; in.res = in.res == MIR_NONE ? MIR_NONE : map->value[in.res]; in.loc = leaf_map_loc(map, in.loc, call->loc);
    mir_inst_list_push(&blk.insts, in);
  }
  MirTerm t = cb->term;
  if (t.kind == MT_BR) t.a = leaf_map_target(m, map, &cb->term.a);
  else if (t.kind == MT_CONDBR) { t.value = map->value[t.value]; t.a = leaf_map_target(m, map, &cb->term.a); t.b = leaf_map_target(m, map, &cb->term.b); }
  else if (t.kind == MT_SWITCH) {
    t.value = map->value[t.value]; t.b = leaf_map_target(m, map, &cb->term.b);
    t.cases = MS_ARENA_NEW_ARRAY(&m->arena, MirCase, (size_t)t.ncases + 1);
    for (uint32_t c = 0; c < t.ncases; c++) t.cases[c] = (MirCase){cb->term.cases[c].value, leaf_map_target(m, map, &cb->term.cases[c].target)};
  } else if (t.kind == MT_RET) {
    if (call->res == MIR_NONE) {
      opt_term_set_br(&t, (MirTarget){.block = cont, .args = NULL, .nargs = 0});
    } else {
      MirValue arg = t.value == MIR_NONE ? MIR_NONE : map->value[t.value];
      if (arg == MIR_NONE) { arg = mir_new_value(f, MIR_VOID); mir_inst_list_push(&blk.insts, opt_inst_make(m, MOP_Const, NULL, 0, (MirImm){0}, arg, leaf_map_loc(map, cb->term_loc, call->loc))); }
      opt_term_set_br(&t, (MirTarget){.block = cont, .args = mir_args_copy(m, &arg, 1), .nargs = 1});
    }
  }
  blk.term = t; blk.term_loc = leaf_map_loc(map, cb->term_loc, call->loc);
  f->blocks.ptr[at] = blk;
}

static bool leaf_is_hidden(const MirFunc *f) { return f->glue || f->loc.file == MIR_NONE; }

static void leaf_inline_at(MirModule *m, MirFunc *f, uint32_t bi, uint32_t ii, const MirFunc *callee) {
  const MirInst call = f->blocks.ptr[bi].insts.ptr[ii];
  MirBlockData *head = &f->blocks.ptr[bi], rest = mir_block_empty();
  if (call.res != MIR_NONE) mir_block_param_list_push(&rest.params, (MirBlockParam){call.res, callee->ret_borrowed ? MM_BORROW : MM_MOVE});
  for (size_t k = ii + 1; k < head->insts.len; k++) mir_inst_list_push(&rest.insts, head->insts.ptr[k]);
  rest.term = head->term; rest.term_loc = head->term_loc; rest.cold = head->cold; head->insts.len = ii;
  const MirBlock cont = mir_new_block(f); f->blocks.ptr[cont] = rest;
  MsArena scratch = ms_arena_new();
  const uint32_t scope_base = (uint32_t)f->scopes.len;
  const bool hidden = leaf_is_hidden(callee);
  if (!hidden) mir_scope_list_push(&f->scopes, (MirScope){callee->display != MS_NAME_EMPTY ? callee->display : callee->name, callee->loc.file, call.loc.scope, call.loc.line});
  for (uint32_t k = 0; k < callee->scopes.len; k++) {
    MirScope s = callee->scopes.ptr[k];
    if (!hidden) s.parent += scope_base + 1;
    else if (s.parent != 0) s.parent += scope_base;
    else { s.parent = call.loc.scope; s.call_line = call.loc.line; }
    mir_scope_list_push(&f->scopes, s);
  }
  MirValue *values = MS_ARENA_NEW_ARRAY(&scratch, MirValue, (size_t)callee->values.len + 1);
  for (uint32_t v = 0; v < callee->values.len; v++) values[v] = mir_new_value(f, callee->values.ptr[v]);
  MirBlock *blocks = MS_ARENA_NEW_ARRAY(&scratch, MirBlock, (size_t)callee->blocks.len + 1);
  for (uint32_t k = 0; k < callee->blocks.len; k++) blocks[k] = mir_new_block(f);
  const LeafMap map = {values, blocks, scope_base, hidden};
  for (uint32_t k = 0; k < callee->blocks.len; k++) leaf_copy_block(m, f, &map, &callee->blocks.ptr[k], blocks[k], cont, &call);
  head = &f->blocks.ptr[bi];
  opt_term_set_br(&head->term, (MirTarget){.block = blocks[0], .args = call.args, .nargs = call.nargs});
  head->term_loc = call.loc;
  ms_arena_free(&scratch);
}

static bool leaf_fits(const MirFunc *f, bool allow_calls) {
  if (f->blocks.len == 0 || f->linkage == ML_IMPORT || f->inline_hint == MINL_NEVER || f->kind == MFK_CLOSURE || f->keeps_scoped) return false;
  size_t count = 1;
  for (size_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    count += blk->insts.len;
    if (count > LEAF_MAX_INSTS + 1) return false;
    for (size_t i = 0; i < blk->insts.len; i++) {
      if (blk->insts.ptr[i].op == MOP_Slot || (!allow_calls && blk->insts.ptr[i].op == MOP_Call && !mir_call_ext(&blk->insts.ptr[i]))) return false;
    }
    for (uint32_t k = 0; k < mir_term_ntargets(&blk->term); k++) if (mir_term_target_const(&blk->term, k)->block <= b) return false;
  }
  return true;
}

static bool leaf_calls_marked(const MirFunc *f, const bool *marked, uint32_t nfuncs) {
  for (size_t b = 0; b < f->blocks.len; b++)
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++)
      if (mir_call_fn(&f->blocks.ptr[b].insts.ptr[i]) && f->blocks.ptr[b].insts.ptr[i].imm.a < nfuncs && marked[f->blocks.ptr[b].insts.ptr[i].imm.a]) return true;
  return false;
}

static bool leaf_call_matches(const MirFunc *f, const MirInst *call, const MirFunc *callee) {
  if (call->nargs != callee->nparams) return false;
  for (uint32_t i = 0; i < call->nargs; i++)
    if (f->values.ptr[call->args[i]] != callee->params[i].ty) return false;
  const MirTy want_ret = call->res == MIR_NONE ? (MirTy)MIR_VOID : f->values.ptr[call->res];
  return want_ret == callee->ret;
}

static bool leaf_inline_into(MirModule *m, MirFunc *f, const bool *leaf, uint32_t nfuncs) {
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
      if (!mir_call_fn(inst) || inst->imm.a >= nfuncs || !leaf[inst->imm.a]) continue;
      if (!leaf_call_matches(f, inst, &m->funcs.ptr[inst->imm.a])) continue;
      leaf_inline_at(m, f, bi, ii, &m->funcs.ptr[inst->imm.a]);
      changed = true;
      break;
    }
  }
  return changed;
}

bool opt_leafinline(MirModule *m) {
  if (!m->inline_leaves) return false;
  const uint32_t nfuncs = (uint32_t)m->funcs.len;
  bool *leaf = MS_ARENA_NEW_ARRAY(&m->arena, bool, (size_t)nfuncs + 1);
  bool *adapter = MS_ARENA_NEW_ARRAY(&m->arena, bool, (size_t)nfuncs + 1);
  bool *expanded = MS_ARENA_NEW_ARRAY(&m->arena, bool, (size_t)nfuncs + 1);
  for (uint32_t fi = 0; fi < nfuncs; fi++) leaf[fi] = leaf_fits(&m->funcs.ptr[fi], false);
  bool changed = false;
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    if (leaf[fi] || !leaf_is_hidden(f) || !leaf_fits(f, true)) continue;
    adapter[fi] = expanded[fi] = true;
    if (leaf_inline_into(m, f, leaf, nfuncs)) { (void)opt_simplify_func(m, f); changed = true; }
  }
  for (uint32_t fi = 0; fi < nfuncs; fi++) adapter[fi] = adapter[fi] && leaf_fits(&m->funcs.ptr[fi], true);
  for (uint32_t fi = 0; fi < nfuncs; fi++) leaf[fi] |= adapter[fi] && !leaf_calls_marked(&m->funcs.ptr[fi], adapter, nfuncs);
  for (uint32_t fi = 0; fi < nfuncs; fi++) if (!expanded[fi]) changed |= leaf_inline_into(m, &m->funcs.ptr[fi], leaf, nfuncs);
  return changed;
}

/* ---- recursion depth stripping & dead-function elimination ---- */

bool opt_strip_depth(MirModule *m) {
  MsArena arena = ms_arena_new();
  const bool *checked = mir_depth_breakers(&arena, m);
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    if (checked[fi]) continue;
    MirFunc *f = &m->funcs.ptr[fi];
    if (f->depth_check) { f->depth_check = false; changed = true; }
  }
  ms_arena_free(&arena);
  return changed;
}

#define VISIT_MODULE_REFS(M, VISIT, VISIT1)                                                                  \
  do {                                                                                                       \
    if ((M)->entry != MIR_NONE) VISIT((M)->entry);                                                           \
    for (uint32_t v = 0; v < (M)->vtables.len; v++) {                                                        \
      for (uint32_t k = 0; k < (M)->vtables.ptr[v].nmethods; k++) VISIT((M)->vtables.ptr[v].methods[k]);     \
      VISIT1((M)->vtables.ptr[v].close_drop);                                                                \
    }                                                                                                        \
    for (uint32_t g = 0; g < (M)->desc_glue.len; g++) {                                                      \
      VISIT((M)->desc_glue.ptr[g].eq);                                                                       \
      VISIT((M)->desc_glue.ptr[g].hash);                                                                     \
    }                                                                                                        \
    for (uint32_t t = 0; t < (M)->type_defs.len; t++) {                                                      \
      MirTypeDef *td = &(M)->type_defs.ptr[t];                                                               \
      for (uint32_t f = 0; f < td->nfields; f++) VISIT1(td->fields[f].default_fn1);                          \
      VISIT1(td->text_fn1); VISIT1(td->json_fn1); VISIT1(td->drop_fn1); VISIT1(td->clone_fn1);               \
    }                                                                                                        \
    for (uint32_t a = 0; a < (M)->alts.len; a++) {                                                           \
      MirAltDef *ad = &(M)->alts.ptr[a];                                                                     \
      VISIT1(ad->text_fn1); VISIT1(ad->tree_fn1); VISIT1(ad->json_fn1); VISIT1(ad->clone_fn1);               \
    }                                                                                                        \
    for (uint32_t o = 0; o < (M)->obj_hooks.len; o++) {                                                      \
      VISIT1((M)->obj_hooks.ptr[o].text_fn1); VISIT1((M)->obj_hooks.ptr[o].json_fn1);                        \
    }                                                                                                        \
  } while (0)

void opt_external_roots(const MirModule *m, bool *out) {
  for (uint32_t i = 0; i < m->funcs.len; i++) if (m->funcs.ptr[i].linkage == ML_EXPORT) out[i] = true;
#define MARK(id) do { out[(id)] = true; } while (0)
#define MARK1(id1) do { if ((id1) != 0) out[(id1) - 1] = true; } while (0)
  VISIT_MODULE_REFS(m, MARK, MARK1);
#undef MARK
#undef MARK1
}

bool opt_remove_dead(MirModule *m) {
  MsArena arena = ms_arena_new();
  const uint32_t nf = (uint32_t)m->funcs.len;
  bool *live = MS_ARENA_NEW_ARRAY(&arena, bool, nf + 1);
  uint32_t *stack = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint32_t, nf + 1), n = 0;
  opt_external_roots(m, live);
  for (uint32_t i = 0; i < nf; i++) if (live[i]) stack[n++] = i;
  const bool rooted = n > 0;
  while (n > 0) {
    const MirFunc *f = &m->funcs.ptr[stack[--n]];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t k = 0; k < f->blocks.ptr[b].insts.len; k++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[k];
        if (in->imm.tag == MI_FUNC && !live[in->imm.a]) { live[in->imm.a] = true; stack[n++] = in->imm.a; }
      }
    }
    for (uint32_t k = 0; k < f->ncapture_closers; k++) {
      const uint32_t fn = f->capture_closers[k].func;
      if (!live[fn]) { live[fn] = true; stack[n++] = fn; }
    }
  }
  bool all = true;
  for (uint32_t i = 0; i < nf; i++) all &= live[i];
  if (!rooted || all) { ms_arena_free(&arena); return false; }
  uint32_t *map = opt_new_u32_none(&arena, nf + 1), next = 0;
  for (uint32_t i = 0; i < nf; i++) {
    if (live[i]) { map[i] = next; m->funcs.ptr[next++] = m->funcs.ptr[i]; }
    else mir_func_release(&m->funcs.ptr[i]);
  }
  m->funcs.len = next;
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    MirFunc *f = &m->funcs.ptr[i];
    for (uint32_t b = 0; b < f->blocks.len; b++)
      for (uint32_t k = 0; k < f->blocks.ptr[b].insts.len; k++)
        if (f->blocks.ptr[b].insts.ptr[k].imm.tag == MI_FUNC) f->blocks.ptr[b].insts.ptr[k].imm.a = map[f->blocks.ptr[b].insts.ptr[k].imm.a];
    for (uint32_t k = 0; k < f->ncapture_closers; k++) f->capture_closers[k].func = map[f->capture_closers[k].func];
  }
#define REMAP(id) do { (id) = map[(id)]; } while (0)
#define REMAP1(id1) do { if ((id1) != 0) (id1) = map[(id1) - 1] + 1; } while (0)
  VISIT_MODULE_REFS(m, REMAP, REMAP1);
#undef REMAP
#undef REMAP1
  mir_funcs_reindex(m);
  ms_arena_free(&arena);
  return true;
}

/* ---- string/bytes grow-in-place and derived-result reuse ---- */

/* ---- opt_strfuse ---- */

typedef struct FuseSite { MirBlock block; uint32_t call, drop; bool join, bytes; } FuseSite;

static bool twin_position(const MirModule *m, const MirFunc *f, const MirInst *inst, bool *join, bool *bytes) {
  const MirRole role = opt_ext_role(m, inst);
  if (role == MR_NONE || inst->nargs == 0) return false;
  const MirTy first = mir_value_ty(f, inst->args[0]);
  const MirTyData *fd = mir_ty_data(m, first);
  *bytes = fd->kind == MK_TYPE && m->type_defs.ptr[fd->id].bytes && role == MR_BYTES_CONCAT;
  if (*bytes) return true;
  *join = first == MIR_STR && role == MR_STRING_JOIN;
  return first == MIR_STR && (role == MR_STRING_CONCAT || *join);
}

static bool blocks_disturb(const MirBlockData *blk, uint32_t from, uint32_t to, MirValue s) {
  for (uint32_t i = from; i < to && i < blk->insts.len; i++)
    if (!(blk->insts.ptr[i].op == MOP_Load && !mir_load_is_take(&blk->insts.ptr[i])) && opt_inst_uses(&blk->insts.ptr[i], s)) return true;
  return false;
}

static bool may_write_field(const MirModule *m, const MirFunc *f, const MirInst *inst) {
  if (inst->op == MOP_Store || mir_load_is_take(inst)) return true;
  if (inst->op != MOP_Call) return false;
  if (!mir_call_ext(inst) || !m->externs.ptr[inst->imm.a].leaf) return true;
  for (uint32_t i = 0; i < inst->nargs; i++) if (mir_value_ty(f, inst->args[i]) == MIR_PTR) return true;
  return false;
}

static bool is_flag_noise(const MirFunc *f, const MirInst *const *def_inst, const MirInst *in, MirValue slot) {
  if (in->op == MOP_Const && in->res != MIR_NONE && mir_value_ty(f, in->res) == MIR_BOOL) return true;
  if (in->op == MOP_Store && !mir_store_is_put(in) && in->nargs == 2 && in->args[0] != slot && mir_value_ty(f, in->args[1]) == MIR_BOOL) {
    const MirInst *sd = def_inst[in->args[0]];
    return sd != NULL && sd->op == MOP_Slot && sd->imm.tag == MI_TYPE && sd->imm.a == MIR_BOOL;
  }
  return false;
}

static bool lift_slot_take(MirModule *m, MirFunc *f, const MirPreds *preds, MirBlock b, const uint32_t *uses, MsArena *arena) {
  MirBlockData *blk = &f->blocks.ptr[b];
  const MirInst **def_inst = NULL; MirBlock *def_blk = NULL;
  for (uint32_t j = 0; j < blk->insts.len; j++) {
    bool join = false, bytes = false;
    if (!twin_position(m, f, &blk->insts.ptr[j], &join, &bytes) || bytes) continue;
    const MirValue a = blk->insts.ptr[j].args[0];
    if (uses[a] != 1) continue;
    if (def_inst == NULL) opt_defs(arena, f, &def_inst, &def_blk);
    const MirInst *def = def_inst[a]; const uint32_t lb = def != NULL && def->op == MOP_Load && !mir_load_is_take(def) && def->nargs == 1 && mir_value_ty(f, a) == MIR_STR ? def_blk[a] : MIR_NONE;
    if (lb == MIR_NONE) continue;
    const uint32_t li = (uint32_t)(def - f->blocks.ptr[lb].insts.ptr);
    if (lb == b && li >= j) continue;
    const MirValue slot = def->args[0];
    if (opt_inst_uses(&blk->insts.ptr[j], slot)) continue;
    uint32_t k = j + 1;
    while (k < blk->insts.len && (blk->insts.ptr[k].op == MOP_Drop || is_flag_noise(f, def_inst, &blk->insts.ptr[k], slot))) k++;
    const bool slot_take = k + 1 < blk->insts.len && mir_load_is_take(&blk->insts.ptr[k]) && blk->insts.ptr[k].nargs == 1 &&
                           blk->insts.ptr[k].args[0] == slot && blk->insts.ptr[k + 1].op == MOP_Drop && blk->insts.ptr[k + 1].args[0] == blk->insts.ptr[k].res;
    uint32_t dp = k + 2;
    while (dp < blk->insts.len && is_flag_noise(f, def_inst, &blk->insts.ptr[dp], slot)) dp++;
    const bool direct_take = !slot_take && lb == b && dp < blk->insts.len && blk->insts.ptr[k].op == MOP_Load && !mir_load_is_take(&blk->insts.ptr[k]) && blk->insts.ptr[k].nargs == 1 &&
                             blk->insts.ptr[k].args[0] == slot && mir_value_ty(f, blk->insts.ptr[k].res) == MIR_STR && uses[blk->insts.ptr[k].res] == 1 &&
                             blk->insts.ptr[k + 1].op == MOP_Drop && blk->insts.ptr[k + 1].args[0] == blk->insts.ptr[k].res &&
                             mir_store_is_put(&blk->insts.ptr[dp]) && blk->insts.ptr[dp].nargs == 2 && blk->insts.ptr[dp].args[0] == slot && blk->insts.ptr[dp].args[1] == blk->insts.ptr[j].res;
    uint32_t fp = k + 3;
    while (fp < blk->insts.len && is_flag_noise(f, def_inst, &blk->insts.ptr[fp], slot)) fp++;
    const bool field_take = !slot_take && !direct_take && lb == b && fp < blk->insts.len && blk->insts.ptr[k].op == MOP_Load && !mir_load_is_take(&blk->insts.ptr[k]) && blk->insts.ptr[k].nargs == 1 &&
                            blk->insts.ptr[k].args[0] == slot && mir_value_ty(f, blk->insts.ptr[k].res) == MIR_STR && uses[blk->insts.ptr[k].res] == 1 &&
                            blk->insts.ptr[k + 1].op == MOP_MoveOut && blk->insts.ptr[k + 1].nargs == 1 && blk->insts.ptr[k + 1].args[0] == blk->insts.ptr[k].res &&
                            uses[blk->insts.ptr[k + 1].res] == 1 && blk->insts.ptr[k + 2].op == MOP_Drop && blk->insts.ptr[k + 2].args[0] == blk->insts.ptr[k + 1].res &&
                            mir_store_is_put(&blk->insts.ptr[fp]) && blk->insts.ptr[fp].nargs == 2 && blk->insts.ptr[fp].args[0] == slot && blk->insts.ptr[fp].args[1] == blk->insts.ptr[j].res;
    if (!slot_take && !direct_take && !field_take) continue;
    if (lb == b) {
      bool clear = true;
      for (uint32_t x = li + 1; x < j && clear; x++) clear = !opt_inst_uses(&blk->insts.ptr[x], a) && !opt_inst_uses(&blk->insts.ptr[x], slot) && (!(field_take || direct_take) || !may_write_field(m, f, &blk->insts.ptr[x]));
      if (!clear) continue;
    } else {
      const bool *between = opt_blocks_between(arena, f, preds, lb, b);
      bool ok = !blocks_disturb(&f->blocks.ptr[lb], li + 1, (uint32_t)f->blocks.ptr[lb].insts.len, slot) && !blocks_disturb(blk, 0, j, slot);
      for (uint32_t x = 0; ok && x < f->blocks.len; x++) if (x != lb && x != b && between[x] && blocks_disturb(&f->blocks.ptr[x], 0, (uint32_t)f->blocks.ptr[x].insts.len, slot)) ok = false;
      for (uint32_t t = 0; ok && t < mir_term_ntargets(&blk->term); t++) { const uint32_t nxt = mir_term_target_const(&blk->term, t)->block; if (nxt != lb && between[nxt]) ok = false; }
      if (!ok) continue;
    }
    const MirInst first = blk->insts.ptr[k], second = field_take ? blk->insts.ptr[k + 1] : (MirInst){0};
    const MirValue owned = field_take ? second.res : first.res;
    MirInst *out = MS_ARENA_NEW_ARRAY(arena, MirInst, (size_t)blk->insts.len + 1); uint32_t n = 0;
    for (uint32_t x = 0; x < blk->insts.len; x++) {
      if (x == k || (field_take && x == k + 1) || (lb == b && x == li)) continue;
      if (x == j) { out[n++] = first; if (field_take) out[n++] = second; out[n] = blk->insts.ptr[x]; out[n++].args[0] = owned; }
      else out[n++] = blk->insts.ptr[x];
    }
    opt_block_set_insts(blk, out, n);
    if (lb != b) mir_block_remove(&f->blocks.ptr[lb], &li, 1);
    return true;
  }
  return false;
}

static bool *strfuse_stable_values(MsArena *arena, const MirFunc *f) {
  bool *stable = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)f->values.len + 1);
  for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) {
    const MirBlockParam bp = f->blocks.ptr[0].params.ptr[p];
    if (bp.mode == MM_BORROW && mir_value_ty(f, bp.value) != MIR_PTR) stable[bp.value] = true;
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (in->op == MOP_Const && in->res != MIR_NONE) stable[in->res] = true;
    }
  }
  return stable;
}

static bool strfuse_arg_in(const MirInst *src, MirValue v) {
  for (uint32_t k = 0; k < src->nargs; k++) if (src->args[k] == v) return true;
  return false;
}

static bool strfuse_can_fold(const MirModule *m, const MirFunc *f, const MirBlockData *blk, uint32_t def_i, uint32_t i,
                             const MirInst *src, const MirInst *app, const MirBits *owned, const bool *stable,
                             MirMode *modes, bool *has_intervening_drop) {
  *has_intervening_drop = false;
  if (strfuse_arg_in(src, app->args[0])) return false;
  bool has_unstable_borrow = false;
  for (uint32_t k = 0; k < src->nargs; k++) {
    const MirValue v = src->args[k];
    if (!mir_bits_test(owned, v) && !stable[v]) { has_unstable_borrow = true; break; }
  }
  for (uint32_t m_i = def_i + 1; m_i < i; m_i++) {
    const MirInst *mid = &blk->insts.ptr[m_i];
    if (mid->op == MOP_Drop && mid->nargs == 1 && strfuse_arg_in(src, mid->args[0])) {
      if (has_unstable_borrow) return false;
      *has_intervening_drop = true;
      continue;
    }
    if (has_unstable_borrow &&
        (may_write_field(m, f, mid) || mid->op == MOP_Drop || mir_release_is_mask(mid) || mid->op == MOP_MemCopy)) {
      return false;
    }
    if (mid->nargs > 0) {
      mir_arg_modes(m, f, mid, modes);
      const bool consumes = mir_drop_cond(mid) || mir_release_is_mask(mid) || mid->op == MOP_MoveOut;
      for (uint32_t p = 0; p < mid->nargs; p++) {
        if ((consumes || modes[p] != MM_BORROW) && (has_unstable_borrow || strfuse_arg_in(src, mid->args[p]))) {
          return false;
        }
      }
    }
    if (*has_intervening_drop && (mir_inst_effects(mid) & MIR_E_FAULTS) != 0 &&
        !(mir_call_ext(mid) && m->externs.ptr[mid->imm.a].leaf)) {
      return false;
    }
  }
  return true;
}

bool opt_strfuse(MirModule *m) {
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi]; bool has_twin = false, join = false, bytes = false;
    for (uint32_t b = 0; b < f->blocks.len && !has_twin; b++)
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len && !has_twin; i++)
        has_twin = twin_position(m, f, &f->blocks.ptr[b].insts.ptr[i], &join, &bytes) ||
                   opt_ext_role(m, &f->blocks.ptr[b].insts.ptr[i]) == MR_STRING_APPEND;
    if (!has_twin) continue;
    MsArena arena = ms_arena_new();
    const MirPreds preds = mir_preds(&arena, f); const uint32_t *uses = mir_use_counts(&arena, f);
    for (uint32_t b = 0; b < f->blocks.len; b++) while (lift_slot_take(m, f, &preds, b, uses, &arena)) { changed = true; uses = mir_use_counts(&arena, f); }
    const MirBits owned = mir_owned_values(&arena, m, f, false);
    const OptBorrows borrows = opt_borrows_of(&arena, m, f);
    const size_t nv = (size_t)f->values.len + 1;
    bool *held = MS_ARENA_NEW_ARRAY(&arena, bool, nv);
    MirValue *bstack = MS_ARENA_NEW_ARRAY(&arena, MirValue, nv + borrows.start[f->values.len + 1] + 1);
    uint32_t *next_b = opt_new_u32_none(&arena, f->values.len + 1), *next_i = MS_ARENA_NEW_ARRAY(&arena, uint32_t, f->values.len + 1), count = 0;
    FuseSite *sites = MS_ARENA_NEW_ARRAY(&arena, FuseSite, opt_total_insts(f) + 1);
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirBlockData *blk = &f->blocks.ptr[b];
      for (uint32_t i = (uint32_t)blk->insts.len; i-- > 0;) {
        const MirInst *in = &blk->insts.ptr[i];
        if (twin_position(m, f, in, &join, &bytes)) {
          const MirValue a = in->args[0]; const uint32_t j = next_i[a]; uint32_t cu = 0;
          for (uint32_t k = 0; k < in->nargs; k++) cu += in->args[k] == a;
          if (cu == 1 && next_b[a] == b && mir_drop_plain(&blk->insts.ptr[j]) && blk->insts.ptr[j].args[0] == a &&
              (mir_bits_test(&owned, a) || mir_value_ty(f, a) == MIR_STR)) {
            opt_borrow_hold(&borrows, a, (uint32_t)f->values.len, held, bstack);
            bool safe = true;
            for (uint32_t k = 1; k < in->nargs && safe; k++) if (held[in->args[k]]) safe = false;
            for (uint32_t k = i + 1; k < j && safe; k++) {
              const MirInst *mid = &blk->insts.ptr[k];
              if ((mir_inst_effects(mid) & MIR_E_FAULTS) != 0 && !(mir_call_ext(mid) && m->externs.ptr[mid->imm.a].leaf)) {
                safe = false;
                break;
              }
              for (uint32_t p = 0; p < mid->nargs; p++) if (held[mid->args[p]]) { safe = false; break; }
            }
            if (safe) sites[count++] = (FuseSite){b, i, j, join, bytes};
          }
        }
        for (uint32_t k = 0; k < in->nargs; k++) { next_b[in->args[k]] = b; next_i[in->args[k]] = i; }
      }
    }
    if (count > 0) {
      bool **dead = opt_dead_flags(&arena, f);
      for (uint32_t s = 0; s < count; s++) {
        MirInst *call = &f->blocks.ptr[sites[s].block].insts.ptr[sites[s].call];
        MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, call->nargs);
        for (uint32_t k = 0; k < call->nargs; k++) params[k] = (MirParam){mir_value_ty(f, call->args[k]), k == 0 ? MM_MOVE : MM_BORROW};
        const MirExtern def = {.name = mir_name(m, ms_span_of_text(sites[s].bytes ? "msrt_bytes_concat_grow" : sites[s].join ? "msrt_string_join_grow" : "msrt_string_append")),
                               .params = params, .nparams = call->nargs, .ret = sites[s].bytes ? params[0].ty : MIR_STR, .fresh = true, .leaf = true,
                               .role = sites[s].bytes ? MR_BYTES_CONCAT_GROW : sites[s].join ? MR_STRING_JOIN_GROW : MR_STRING_APPEND};
        call->imm.a = mir_extern_intern(m, &def); dead[sites[s].block][sites[s].drop] = true;
      }
      opt_sweep_dead(f, dead); changed = true;
    }
    /* Fold msrt_string_append(a, tmp) + drop tmp where tmp = msrt_string_join/concat(x...) into msrt_string_join_grow(a, x...). */
    const uint32_t *uses2 = mir_use_counts(&arena, f);
    const bool *stable = strfuse_stable_values(&arena, f);
    MirMode *modes = MS_ARENA_NEW_ARRAY(&arena, MirMode, (size_t)opt_max_nargs(f) + 1);
    bool **dead2 = opt_dead_flags(&arena, f);
    bool folded = false;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      MirBlockData *blk = &f->blocks.ptr[b];
      for (uint32_t i = 0; i < blk->insts.len; i++) {
        MirInst *app = &blk->insts.ptr[i];
        if (app->nargs != 2 || opt_ext_role(m, app) != MR_STRING_APPEND) continue;
        const MirValue tmp = app->args[1];
        if (uses2[tmp] != 2) continue;
        uint32_t drop_i = UINT32_MAX;
        for (uint32_t k = i + 1; k < blk->insts.len; k++) {
          if (mir_drop_plain(&blk->insts.ptr[k]) && blk->insts.ptr[k].args[0] == tmp) { drop_i = k; break; }
        }
        if (drop_i == UINT32_MAX) continue;
        uint32_t def_i = UINT32_MAX;
        for (uint32_t k = i; k-- > 0;) {
          if (blk->insts.ptr[k].res == tmp) { def_i = k; break; }
        }
        if (def_i == UINT32_MAX) continue;
        const MirInst *src = &blk->insts.ptr[def_i];
        const MirRole srole = opt_ext_role(m, src);
        if ((srole != MR_STRING_JOIN && srole != MR_STRING_CONCAT) || src->nargs == 0) continue;
        bool has_intervening_drop = false;
        if (!strfuse_can_fold(m, f, blk, def_i, i, src, app, &owned, stable, modes, &has_intervening_drop)) continue;
        const uint32_t nnew = 1u + src->nargs;
        MirValue *nargs = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, nnew);
        MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, nnew);
        nargs[0] = app->args[0];
        params[0] = (MirParam){mir_value_ty(f, nargs[0]), (uint8_t)MM_MOVE};
        for (uint32_t k = 0; k < src->nargs; k++) {
          nargs[k + 1] = src->args[k];
          params[k + 1] = (MirParam){mir_value_ty(f, src->args[k]), (uint8_t)MM_BORROW};
        }
        const MirExtern def = {.name = mir_name(m, ms_span_of_text("msrt_string_join_grow")),
                               .params = params, .nparams = nnew, .ret = MIR_STR, .fresh = true, .leaf = true,
                               .role = (uint8_t)MR_STRING_JOIN_GROW};
        app->args = nargs;
        app->nargs = nnew;
        app->imm.a = mir_extern_intern(m, &def);
        dead2[b][def_i] = true;
        dead2[b][drop_i] = true;
        if (has_intervening_drop) {
          const uint32_t orig_len = (uint32_t)blk->insts.len;
          MirInst *reord = MS_ARENA_NEW_ARRAY(&arena, MirInst, (size_t)orig_len);
          uint32_t rn = 0;
          for (uint32_t m_i = 0; m_i <= i; m_i++) {
            bool sink = false;
            if (m_i > def_i && m_i < i && mir_drop_plain(&blk->insts.ptr[m_i])) {
              for (uint32_t k = 0; k < src->nargs; k++) {
                if (blk->insts.ptr[m_i].args[0] == src->args[k]) { sink = true; break; }
              }
            }
            if (!sink && !dead2[b][m_i]) reord[rn++] = blk->insts.ptr[m_i];
          }
          for (uint32_t m_i = def_i + 1; m_i < i; m_i++) {
            if (mir_drop_plain(&blk->insts.ptr[m_i])) {
              for (uint32_t k = 0; k < src->nargs; k++) {
                if (blk->insts.ptr[m_i].args[0] == src->args[k]) { reord[rn++] = blk->insts.ptr[m_i]; break; }
              }
            }
          }
          for (uint32_t m_i = i + 1; m_i < orig_len; m_i++) {
            if (!dead2[b][m_i]) reord[rn++] = blk->insts.ptr[m_i];
          }
          for (uint32_t m_i = 0; m_i < orig_len; m_i++) dead2[b][m_i] = false;
          opt_block_set_insts(blk, reord, rn);
          changed = true;
          break;
        }
        folded = true;
      }
    }
    if (folded) { opt_sweep_dead(f, dead2); changed = true; }
    ms_arena_free(&arena);
  }
  return changed;
}

/* ---- opt_bytetake ---- */

typedef struct TakeSite { MirBlock block; uint32_t call, ext, first_drop, ndrops; } TakeSite;
typedef struct DropAt { MirBlock block; uint32_t index; } DropAt;

bool opt_bytetake(MirModule *m) {
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi]; bool has = false;
    for (uint32_t b = 0; b < f->blocks.len && !has; b++)
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len && !has; i++) has = f->blocks.ptr[b].insts.ptr[i].nargs != 0 && opt_ext_role(m, &f->blocks.ptr[b].insts.ptr[i]) == MR_TAKES_DYING;
    if (!has) continue;
    MsArena arena = ms_arena_new();
    const MirBits owned = mir_owned_values(&arena, m, f, true);
    const MirPreds preds = mir_preds(&arena, f);
    MirBlock *order = NULL;
    const uint32_t reachable = mir_rpo(&arena, f, &order);
    const MirDomTree tree = mir_dom_tree(&arena, f, order, reachable, mir_dominators(&arena, f, order, reachable, &preds));
    const uint32_t tot = opt_total_insts(f);
    TakeSite *sites = MS_ARENA_NEW_ARRAY(&arena, TakeSite, tot + 1);
    DropAt *drops = MS_ARENA_NEW_ARRAY(&arena, DropAt, tot + 1);
    bool *reached = MS_ARENA_NEW_ARRAY(&arena, bool, f->blocks.len + 1);
    MirBlock *stack = MS_ARENA_NEW_ARRAY(&arena, MirBlock, f->blocks.len + 1);
    const uint32_t nv = (uint32_t)f->values.len;
    uint32_t *uoff = MS_ARENA_NEW_ARRAY(&arena, uint32_t, (size_t)nv + 2);
    bool *uterm = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)nv + 1);
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirBlockData *blk = &f->blocks.ptr[b];
      opt_mark_term_values(&blk->term, uterm);
      for (uint32_t i = 0; i < blk->insts.len; i++) {
        const MirInst *in = &blk->insts.ptr[i];
        for (uint32_t k = 0; k < in->nargs; k++) {
          const MirValue v = in->args[k];
          if (v >= nv) continue;
          bool dup = false;
          for (uint32_t j = 0; j < k; j++) if (in->args[j] == v) { dup = true; break; }
          if (!dup) uoff[v + 1]++;
        }
      }
    }
    for (uint32_t v = 0; v < nv; v++) uoff[v + 1] += uoff[v];
    DropAt *uses = MS_ARENA_NEW_ARRAY(&arena, DropAt, (size_t)uoff[nv] + 1);
    uint32_t *ucur = MS_ARENA_NEW_ARRAY(&arena, uint32_t, (size_t)nv + 1);
    __builtin_memcpy(ucur, uoff, sizeof(uint32_t) * nv);
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirBlockData *blk = &f->blocks.ptr[b];
      for (uint32_t i = 0; i < blk->insts.len; i++) {
        const MirInst *in = &blk->insts.ptr[i];
        for (uint32_t k = 0; k < in->nargs; k++) {
          const MirValue v = in->args[k];
          if (v >= nv) continue;
          bool dup = false;
          for (uint32_t j = 0; j < k; j++) if (in->args[j] == v) { dup = true; break; }
          if (!dup) uses[ucur[v]++] = (DropAt){b, i};
        }
      }
    }
    uint32_t count = 0, ndrops = 0;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *call = &f->blocks.ptr[b].insts.ptr[i];
        if (call->nargs == 0 || opt_ext_role(m, call) != MR_TAKES_DYING || !mir_bits_test(&owned, call->args[0]) || tree.idom[b] == MIR_NONE) continue;
        const MirValue v = call->args[0]; bool ok = v < nv && !uterm[v];
        for (uint32_t k = 1; k < call->nargs && ok; k++) ok = call->args[k] != v;
        if (!ok) continue;
        __builtin_memset(reached, 0, f->blocks.len);
        size_t top = 1; stack[0] = b;
        while (top > 0) {
          const MirTerm *tm = &f->blocks.ptr[stack[--top]].term;
          for (uint32_t k = 0; k < mir_term_ntargets(tm); k++) { const MirBlock to = mir_term_target_const(tm, k)->block; if (!reached[to]) { reached[to] = true; stack[top++] = to; } }
        }
        if (reached[b]) ok = false;
        const uint32_t first = ndrops;
        for (uint32_t ui = uoff[v]; ui < uoff[v + 1] && ok; ui++) {
          const uint32_t pb = uses[ui].block, pi = uses[ui].index;
          if (pb == b && pi == i) continue;
          const MirInst *use = &f->blocks.ptr[pb].insts.ptr[pi];
          const bool later = reached[pb] || (pb == b && pi > i);
          if (mir_drop_plain(use)) {
            if (later) { ok = pb == b ? pi > i : mir_tree_dominates(&tree, b, pb); drops[ndrops++] = (DropAt){pb, pi}; }
          } else {
            ok = !later && use->res != MIR_NONE && mir_is_scalar(m, f->values.ptr[use->res]) &&
                 use->op != MOP_PtrOf && use->op != MOP_PtrField && use->op != MOP_PtrAdd;
            if (ok && mir_op_is_call(use->op) && !(use->imm.tag == MI_EXT && m->externs.ptr[use->imm.a].fresh)) {
              for (uint32_t a = 0; a < use->nargs && ok; a++) {
                const MirTy aty = f->values.ptr[use->args[a]];
                const MirTyKind ak = mir_ty_data(m, aty)->kind;
                if (aty == MIR_PTR || ak == MK_REF || ak == MK_FN || ak == MK_IFACE || !mir_is_plain_memory(m, aty, false)) ok = false;
              }
            }
          }
        }
        if (!ok || ndrops == first) { ndrops = first; continue; }
        sites[count++] = (TakeSite){b, i, call->imm.a, first, ndrops - first};
      }
    }
    if (count > 0) {
      bool **dead = opt_dead_flags(&arena, f);
      for (uint32_t s = 0; s < count; s++) {
        MirExtern def = m->externs.ptr[sites[s].ext];
        def.name = mir_name_suffixed(m, def.name, ms_span_of_text("_take"));
        MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, def.nparams);
        __builtin_memcpy(params, def.params, sizeof(MirParam) * def.nparams);
        params[0].mode = MM_MOVE; def.params = params; def.role = MR_NONE;
        f->blocks.ptr[sites[s].block].insts.ptr[sites[s].call].imm.a = mir_extern_intern(m, &def);
        for (uint32_t d = sites[s].first_drop; d < sites[s].first_drop + sites[s].ndrops; d++) dead[drops[d].block][drops[d].index] = true;
      }
      opt_sweep_dead(f, dead); changed = true;
    }
    ms_arena_free(&arena);
  }
  return changed;
}
