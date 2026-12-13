/* compiler/opt/opt_module.c: module-level passes — closure specialization, leaf inlining, depth stripping, and dead-function elimination. */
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
    if (in.op == MOP_DepthEnter) continue;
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
    MirValue arg = t.value == MIR_NONE ? MIR_NONE : map->value[t.value];
    if (arg == MIR_NONE) { arg = mir_new_value(f, MIR_VOID); mir_inst_list_push(&blk.insts, opt_inst_make(m, MOP_Const, NULL, 0, (MirImm){0}, arg, leaf_map_loc(map, cb->term_loc, call->loc))); }
    opt_term_set_br(&t, (MirTarget){.block = cont, .args = mir_args_copy(m, &arg, 1), .nargs = 1});
  }
  blk.term = t; blk.term_loc = leaf_map_loc(map, cb->term_loc, call->loc);
  f->blocks.ptr[at] = blk;
}

static bool leaf_is_hidden(const MirFunc *f) { return f->glue || f->loc.file == MIR_NONE; }

static void leaf_inline_at(MirModule *m, MirFunc *f, uint32_t bi, uint32_t ii, const MirFunc *callee) {
  const MirInst call = f->blocks.ptr[bi].insts.ptr[ii];
  MirBlockData *head = &f->blocks.ptr[bi], rest = mir_block_empty();
  mir_block_param_list_push(&rest.params, (MirBlockParam){call.res, callee->ret_borrowed ? MM_BORROW : MM_MOVE});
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

static bool leaf_inline_into(MirModule *m, MirFunc *f, const bool *leaf, uint32_t nfuncs) {
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
      if (!mir_call_fn(inst) || inst->imm.a >= nfuncs || !leaf[inst->imm.a]) continue;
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
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      MirBlockData *blk = &f->blocks.ptr[b];
      uint32_t kept = 0;
      for (uint32_t i = 0; i < blk->insts.len; i++) if (blk->insts.ptr[i].op != MOP_DepthEnter) blk->insts.ptr[kept++] = blk->insts.ptr[i];
      changed |= kept != blk->insts.len;
      blk->insts.len = kept;
    }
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
      VISIT1(ad->text_fn1); VISIT1(ad->tree_fn1); VISIT1(ad->json_fn1);                                      \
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
