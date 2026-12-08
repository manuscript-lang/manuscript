/* The `inline` pass, closure/sort specialisation and dead-function removal (`opt_inline_dead`). */
#include "compiler/opt/opt_internal.h"

/* ---- closure arguments ---- */

typedef struct IcMadeEntry {
  uint32_t callee, code, param, copy;
} IcMadeEntry;

typedef struct IcMade {
  IcMadeEntry *v;
  uint32_t n, cap;
} IcMade;

typedef struct IcSpecialize {
  MirModule *m;
  MsArena *arena;
  IcMade made;
  uint32_t spent, ncyc;
  const bool *cyc;
  OptInlineGraph graph;
} IcSpecialize;

enum { IC_SPECIALIZE_ROUNDS = 4 };

typedef struct IcSortEdit {
  MirValue addr;
  uint32_t thunk, code;
} IcSortEdit;

static uint32_t ic_made_find(const IcMade *t, uint32_t a, uint32_t b, uint32_t c) {
  for (uint32_t i = 0; i < t->n; i++) {
    if (t->v[i].callee == a && t->v[i].code == b && t->v[i].param == c) {
      return t->v[i].copy;
    }
  }
  return MIR_NONE;
}

static void ic_made_add(MsArena *arena, IcMade *t, uint32_t a, uint32_t b, uint32_t c, uint32_t copy) {
  const IcMadeEntry e = {a, b, c, copy};
  OPT_PUSH(arena, t->v, t->n, t->cap, IcMadeEntry, e);
}

static MirValue *ic_split_param(MirModule *m, MirFunc *f, const MirFunc *g, uint32_t i) {
  const uint32_t nc = g->ncaptures;
  MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, (size_t)f->nparams + nc);
  MirBlockData *entry = &f->blocks.ptr[0];
  MirBlockParam *bparams = MS_ARENA_NEW_ARRAY(&m->arena, MirBlockParam, (size_t)entry->params.len + nc);
  MirValue *caps = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)nc + 1);
  for (uint32_t k = 0; k < nc; k++) {
    caps[k] = mir_new_value(f, g->captures[k]);
  }
  uint32_t n = 0;
  for (uint32_t j = 0; j < f->nparams; j++) {
    if (j == i) {
      for (uint32_t k = 0; k < nc; k++) {
        params[n] = (MirParam){g->captures[k], MM_BORROW};
        bparams[n++] = (MirBlockParam){caps[k], MM_BORROW};
      }
      continue;
    }
    params[n] = f->params[j];
    bparams[n++] = entry->params.ptr[j];
  }
  f->params = params;
  f->nparams = n;
  opt_block_set_params(entry, bparams, n);
  return caps;
}

static void ic_specialized_callee(MirModule *m, uint32_t callee, uint32_t g, uint32_t i, MirFunc *f) {
  opt_func_deep_clone(m, &m->funcs.ptr[callee], f);
  const MirFunc *code = &m->funcs.ptr[g];
  const MirValue old = f->blocks.ptr[0].params.ptr[i].value;
  const MirTy ty = mir_value_ty(f, old);
  const MirLoc loc = f->loc;
  MirValue *caps = ic_split_param(m, f, code, i);
  const MirValue k = mir_new_value(f, ty);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    opt_block_replace_val(&f->blocks.ptr[b], old, k);
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    if (f->blocks.ptr[b].term.kind == MT_RET) {
      const MirInst drop = opt_inst_make(m, MOP_Drop, &k, 1, (MirImm){0}, MIR_NONE, f->blocks.ptr[b].term_loc);
      mir_block_insert(&f->blocks.ptr[b], (uint32_t)f->blocks.ptr[b].insts.len, &drop);
    }
  }
  const MirInst make =
    opt_inst_make(m, MOP_ClosureNew, caps, code->ncaptures, (MirImm){.tag = MI_FUNC, .a = g}, k, loc);
  mir_block_insert(&f->blocks.ptr[0], mir_entry_insert_at(f), &make);
}

static bool ic_pick_arg(const MirModule *m, const IcKnown *known, const MirInst *call,
                        const MirFunc *callee, uint32_t *index) {
  for (uint32_t i = 0; i < call->nargs; i++) {
    if (!ic_known_has(known, call->args[i])) {
      continue;
    }
    const MirFunc *code = &m->funcs.ptr[known->code[call->args[i]]];
    if (callee->params[i].mode == MM_BORROW && code->inline_hint != MINL_NEVER &&
        mir_inst_count(code) <= OPT_INLINE_SPECIALIZE_MAX_SIZE && ic_closure_usable(code)) {
      *index = i;
      return true;
    }
  }
  return false;
}

static bool ic_has_call_ind(const MirModule *m, const MirFunc *f) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->op == MOP_CallInd) {
        return true;
      }
      if (in->op != MOP_Call) {
        continue;
      }
      for (uint32_t a = 0; a < in->nargs; a++) {
        for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) {
          if (in->args[a] == f->blocks.ptr[0].params.ptr[p].value &&
              mir_ty_data(m, mir_value_ty(f, in->args[a]))->kind == MK_FN) {
            return true;
          }
        }
      }
    }
  }
  return false;
}

static bool ic_only_self_recursive(const IcSpecialize *s, uint32_t ci) {
  for (uint32_t k = 0; k < opt_inline_degree(&s->graph, ci); k++) {
    const uint32_t to = opt_inline_edge(&s->graph, ci, k);
    if (to != ci && to < s->ncyc && s->cyc[to]) {
      return false;
    }
  }
  return true;
}

static bool ic_specializable(const IcSpecialize *s, uint32_t fi, uint32_t ci) {
  const MirFunc *callee = &s->m->funcs.ptr[ci];
  const bool cyclic = ci < s->ncyc && s->cyc[ci] && !ic_only_self_recursive(s, ci);
  return ci != fi && !cyclic && callee->kind == MFK_NORMAL && callee->inline_hint != MINL_NEVER &&
         mir_inst_count(callee) <= OPT_INLINE_SPECIALIZE_MAX_SIZE && ic_has_call_ind(s->m, callee);
}

static uint32_t ic_specialized(IcSpecialize *s, uint32_t c, uint32_t g, uint32_t i) {
  const uint32_t have = ic_made_find(&s->made, c, g, i);
  if (have != MIR_NONE) {
    return have;
  }
  MirFunc copy;
  ic_specialized_callee(s->m, c, g, i, &copy);
  const uint32_t size = mir_inst_count(&copy);
  if (s->spent + size > OPT_INLINE_SPECIALIZE_BUDGET) {
    mir_func_release(&copy);
    return MIR_NONE;
  }
  s->spent += size;
  const uint32_t id = mir_add_func(s->m, &copy);
  ic_made_add(s->arena, &s->made, c, g, i, id);
  return id;
}

static void ic_redirect(MirModule *m, MirInst *call, uint32_t spec, uint32_t i, const MirValue *caps,
                        uint32_t ncaps) {
  MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)call->nargs + ncaps);
  __builtin_memcpy(args, call->args, sizeof(MirValue) * i);
  if (ncaps > 0) {
    __builtin_memcpy(args + i, caps, sizeof(MirValue) * ncaps);
  }
  __builtin_memcpy(args + i + ncaps, call->args + i + 1, sizeof(MirValue) * (call->nargs - i - 1));
  call->imm.a = spec;
  call->nargs = call->nargs - 1 + ncaps;
  call->args = args;
}

static bool ic_specialize_in(IcSpecialize *s, uint32_t fi) {
  MirModule *m = s->m;
  MsArena arena = ms_arena_new();
  const IcKnown known = ic_known_aliased(&arena, m, &m->funcs.ptr[fi]);
  bool changed = false;
  for (uint32_t bi = 0; known.count > 0 && bi < m->funcs.ptr[fi].blocks.len; bi++) {
    for (uint32_t ii = 0; ii < m->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
      uint32_t i = 0;
      if (inst->op != MOP_Call || inst->imm.tag != MI_FUNC || !ic_specializable(s, fi, inst->imm.a) ||
          !ic_pick_arg(m, &known, inst, &m->funcs.ptr[inst->imm.a], &i)) {
        continue;
      }
      const MirValue arg = inst->args[i];
      const uint32_t spec = ic_specialized(s, inst->imm.a, known.code[arg], i);
      if (spec == MIR_NONE) {
        continue;
      }
      ic_redirect(m, &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii], spec, i, known.caps[arg], known.ncaps[arg]);
      changed = true;
    }
  }
  if (changed) {
    (void)ic_delete_unused(m, fi);
  }
  ms_arena_free(&arena);
  return changed;
}

bool opt_inline_specialize_closure_args(MirModule *m) {
  MsArena arena = ms_arena_new();
  IcSpecialize s = {.m = m, .arena = &arena};
  bool changed = false;
  for (uint32_t round = 0; round < IC_SPECIALIZE_ROUNDS; round++) {
    const OptInlineGraph g = opt_inline_direct_graph(&arena, m);
    s.cyc = opt_inline_cyclic(&arena, &g);
    s.ncyc = g.n;
    s.graph = g;
    bool any = false;
    const uint32_t nfuncs = (uint32_t)m->funcs.len;
    for (uint32_t fi = 0; fi < nfuncs; fi++) {
      any |= ic_specialize_in(&s, fi);
    }
    changed |= any;
    if (!any) {
      break;
    }
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- runtime sort comparators ---- */

static bool ic_specialized_thunk(MirModule *m, uint32_t thunk, uint32_t g, MirFunc *t) {
  const MirFunc *code = &m->funcs.ptr[g];
  if (code->kind != MFK_CLOSURE || code->inline_hint == MINL_NEVER) {
    return false;
  }
  opt_func_deep_clone(m, &m->funcs.ptr[thunk], t);
  const MsSpan name = ms_names_span(&m->names, code->name);
  MsStrBuild full = ms_strbuild_new();
  ms_strbuild_append_text(&full, "sort.cmp.");
  ms_strbuild_append(&full, name);
  t->name = mir_name(m, ms_strbuild_span(&full));
  ms_strbuild_free(&full);
  t->sort = MSORT_SPECIALIZED;
  MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, (size_t)t->nparams + 1);
  __builtin_memcpy(params, t->params, sizeof(MirParam) * t->nparams);
  params[0].ty = MIR_PTR;
  t->params = params;
  const MirValue env = t->blocks.ptr[0].params.ptr[0].value;
  t->values.ptr[env] = MIR_PTR;
  for (uint32_t bi = 0; bi < t->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < t->blocks.ptr[bi].insts.len; ii++) {
      MirInst *call = &t->blocks.ptr[bi].insts.ptr[ii];
      if (call->op != MOP_CallInd || call->args[0] != env) {
        continue;
      }
      call->op = MOP_Call;
      call->imm = (MirImm){.tag = MI_FUNC, .a = g};
      if (mir_inst_count(code) <= OPT_INLINE_BASE_THRESHOLD && code->ncaptures == 0) {
        (void)opt_inline_at(m, t, bi, ii, code, mir_needs_drop(m, code->ret) && !code->ret_borrowed);
      }
      return true;
    }
  }
  return false;
}

static bool ic_sort_scan(MsArena *arena, const MirModule *m, const MirFunc *f, uint32_t **thunks,
                         uint32_t **codes) {
  *thunks = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->values.len);
  *codes = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->values.len);
  __builtin_memset(*thunks, 0xff, sizeof(uint32_t) * f->values.len);
  __builtin_memset(*codes, 0xff, sizeof(uint32_t) * f->values.len);
  bool any_thunk = false, any_code = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->res == MIR_NONE || in->imm.tag != MI_FUNC) {
        continue;
      }
      if (in->op == MOP_ClosureNew) {
        (*codes)[in->res] = in->imm.a;
        any_code = true;
      } else if (in->op == MOP_FuncAddr && m->funcs.ptr[in->imm.a].sort == MSORT_GENERIC) {
        (*thunks)[in->res] = in->imm.a;
        any_thunk = true;
      }
    }
  }
  return any_thunk && any_code;
}

static uint32_t ic_sort_edits(MsArena *arena, const MirFunc *f, const uint32_t *thunks,
                              const uint32_t *codes, IcSortEdit **out) {
  uint32_t n = 0, bound = 0;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      bound += f->blocks.ptr[b].insts.ptr[i].nargs;
    }
  }
  *out = MS_ARENA_NEW_ARRAY(arena, IcSortEdit, (size_t)bound + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      for (uint32_t w = 0; in->op == MOP_CallRt && w + 1 < in->nargs; w++) {
        if (thunks[in->args[w]] != MIR_NONE && codes[in->args[w + 1]] != MIR_NONE) {
          (*out)[n++] = (IcSortEdit){in->args[w], thunks[in->args[w]], codes[in->args[w + 1]]};
        }
      }
    }
  }
  return n;
}

static bool ic_sort_retarget(MirFunc *f, MirValue addr, uint32_t spec) {
  bool changed = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->res == addr) {
        in->imm.a = spec;
        changed = true;
      }
    }
  }
  return changed;
}

bool opt_inline_specialize_sort_thunks(MirModule *m) {
  MsArena arena = ms_arena_new();
  IcMade made = {0};
  bool changed = false;
  const uint32_t nfuncs = (uint32_t)m->funcs.len;
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    uint32_t *thunks = NULL, *codes = NULL;
    if (!ic_sort_scan(&arena, m, &m->funcs.ptr[fi], &thunks, &codes)) {
      continue;
    }
    IcSortEdit *edits = NULL;
    const uint32_t n = ic_sort_edits(&arena, &m->funcs.ptr[fi], thunks, codes, &edits);
    for (uint32_t e = 0; e < n; e++) {
      uint32_t spec = ic_made_find(&made, edits[e].thunk, edits[e].code, 0);
      MirFunc thunk;
      if (spec == MIR_NONE && !ic_specialized_thunk(m, edits[e].thunk, edits[e].code, &thunk)) {
        continue;
      }
      if (spec == MIR_NONE) {
        spec = mir_add_func(m, &thunk);
        ic_made_add(&arena, &made, edits[e].thunk, edits[e].code, 0, spec);
      }
      changed |= ic_sort_retarget(&m->funcs.ptr[fi], edits[e].addr, spec);
    }
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- dead functions ---- */

void opt_external_roots(const MirModule *m, bool *out) {
  if (m->entry != MIR_NONE) {
    out[m->entry] = true;
  }
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    if (m->funcs.ptr[i].linkage == ML_EXPORT) {
      out[i] = true;
    }
  }
  for (uint32_t v = 0; v < m->vtables.len; v++) {
    for (uint32_t k = 0; k < m->vtables.ptr[v].nmethods; k++) {
      out[m->vtables.ptr[v].methods[k]] = true;
    }
    if (m->vtables.ptr[v].close_drop != 0) {
      out[m->vtables.ptr[v].close_drop - 1] = true;
    }
  }
  for (uint32_t g = 0; g < m->desc_glue.len; g++) {
    out[m->desc_glue.ptr[g].eq] = true;
    out[m->desc_glue.ptr[g].hash] = true;
  }
  for (uint32_t t = 0; t < m->type_defs.len; t++) {
    const MirTypeDef *td = &m->type_defs.ptr[t];
    for (uint32_t f = 0; f < td->nfields; f++) {
      if (td->fields[f].default_fn1 != 0) {
        out[td->fields[f].default_fn1 - 1] = true;
      }
    }
    if (td->text_fn1 != 0) { out[td->text_fn1 - 1] = true; }
    if (td->json_fn1 != 0) { out[td->json_fn1 - 1] = true; }
  }
  for (uint32_t a = 0; a < m->alts.len; a++) {
    const MirAltDef *ad = &m->alts.ptr[a];
    if (ad->text_fn1 != 0) { out[ad->text_fn1 - 1] = true; }
    if (ad->tree_fn1 != 0) { out[ad->tree_fn1 - 1] = true; }
    if (ad->json_fn1 != 0) { out[ad->json_fn1 - 1] = true; }
  }
  for (uint32_t o = 0; o < m->obj_hooks.len; o++) {
    const MirObjHook *oh = &m->obj_hooks.ptr[o];
    if (oh->text_fn1 != 0) { out[oh->text_fn1 - 1] = true; }
    if (oh->json_fn1 != 0) { out[oh->json_fn1 - 1] = true; }
  }
}

static bool il_mark_live(MsArena *arena, const MirModule *m, bool *live) {
  size_t cap = (size_t)m->funcs.len + 1 + 2 * (size_t)m->desc_glue.len;
  for (uint32_t v = 0; v < m->vtables.len; v++) {
    cap += (size_t)m->vtables.ptr[v].nmethods + 1;
  }
  for (uint32_t t = 0; t < m->type_defs.len; t++) {
    cap += m->type_defs.ptr[t].nfields;
  }
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    cap += m->funcs.ptr[i].ncapture_closers;
    for (uint32_t b = 0; b < m->funcs.ptr[i].blocks.len; b++) {
      cap += m->funcs.ptr[i].blocks.ptr[b].insts.len;
    }
  }
  uint32_t *stack = MS_ARENA_NEW_ARRAY(arena, uint32_t, cap + 1);
  uint32_t n = 0;
  bool *roots = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)m->funcs.len + 1);
  opt_external_roots(m, roots);
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    if (roots[i]) {
      stack[n++] = i;
    }
  }
  const bool any = n > 0;
  while (n > 0) {
    const uint32_t i = stack[--n];
    if (live[i]) {
      continue;
    }
    live[i] = true;
    const MirFunc *f = &m->funcs.ptr[i];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t k = 0; k < f->blocks.ptr[b].insts.len; k++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[k];
        if (in->imm.tag == MI_FUNC) {
          stack[n++] = in->imm.a;
        }
      }
    }
    for (uint32_t k = 0; k < f->ncapture_closers; k++) {
      stack[n++] = f->capture_closers[k].func;
    }
  }
  return any;
}

static void il_renumber(MirModule *m, const uint32_t *map) {
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    MirFunc *f = &m->funcs.ptr[i];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t k = 0; k < f->blocks.ptr[b].insts.len; k++) {
        MirInst *in = &f->blocks.ptr[b].insts.ptr[k];
        if (in->imm.tag == MI_FUNC) {
          in->imm.a = map[in->imm.a];
        }
      }
    }
    for (uint32_t k = 0; k < f->ncapture_closers; k++) {
      f->capture_closers[k].func = map[f->capture_closers[k].func];
    }
  }
  for (uint32_t v = 0; v < m->vtables.len; v++) {
    for (uint32_t k = 0; k < m->vtables.ptr[v].nmethods; k++) {
      m->vtables.ptr[v].methods[k] = map[m->vtables.ptr[v].methods[k]];
    }
    if (m->vtables.ptr[v].close_drop != 0) {
      m->vtables.ptr[v].close_drop = map[m->vtables.ptr[v].close_drop - 1] + 1;
    }
  }
  for (uint32_t g = 0; g < m->desc_glue.len; g++) {
    m->desc_glue.ptr[g].eq = map[m->desc_glue.ptr[g].eq];
    m->desc_glue.ptr[g].hash = map[m->desc_glue.ptr[g].hash];
  }
  for (uint32_t t = 0; t < m->type_defs.len; t++) {
    MirTypeDef *def = &m->type_defs.ptr[t];
    for (uint32_t f = 0; f < def->nfields; f++) {
      MirField *field = &def->fields[f];
      field->default_fn1 = field->default_fn1 != 0 ? map[field->default_fn1 - 1] + 1 : 0;
    }
    def->text_fn1 = def->text_fn1 != 0 ? map[def->text_fn1 - 1] + 1 : 0;
    def->json_fn1 = def->json_fn1 != 0 ? map[def->json_fn1 - 1] + 1 : 0;
  }
  for (uint32_t a = 0; a < m->alts.len; a++) {
    MirAltDef *def = &m->alts.ptr[a];
    def->tree_fn1 = def->tree_fn1 != 0 ? map[def->tree_fn1 - 1] + 1 : 0;
    def->text_fn1 = def->text_fn1 != 0 ? map[def->text_fn1 - 1] + 1 : 0;
    def->json_fn1 = def->json_fn1 != 0 ? map[def->json_fn1 - 1] + 1 : 0;
  }
  for (uint32_t o = 0; o < m->obj_hooks.len; o++) {
    MirObjHook *hook = &m->obj_hooks.ptr[o];
    hook->text_fn1 = hook->text_fn1 != 0 ? map[hook->text_fn1 - 1] + 1 : 0;
    hook->json_fn1 = hook->json_fn1 != 0 ? map[hook->json_fn1 - 1] + 1 : 0;
  }
  m->entry = m->entry == MIR_NONE ? MIR_NONE : map[m->entry];
}

static void il_compact_funcs(MirModule *m, const bool *live, uint32_t *map) {
  uint32_t next = 0;
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    map[i] = MIR_NONE;
    if (live[i]) {
      map[i] = next;
      m->funcs.ptr[next++] = m->funcs.ptr[i];
    } else {
      mir_func_release(&m->funcs.ptr[i]);
    }
  }
  m->funcs.len = next;
}

bool opt_inline_remove_dead(MirModule *m) {
  MsArena arena = ms_arena_new();
  bool *live = MS_ARENA_NEW_ARRAY(&arena, bool, m->funcs.len);
  const bool rooted = il_mark_live(&arena, m, live);
  bool all = true;
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    all = all && live[i];
  }
  if (!rooted || all) {
    ms_arena_free(&arena);
    return false;
  }
  uint32_t *map = MS_ARENA_NEW_ARRAY(&arena, uint32_t, m->funcs.len);
  il_compact_funcs(m, live, map);
  il_renumber(m, map);
  mir_funcs_reindex(m);
  ms_arena_free(&arena);
  return true;
}
