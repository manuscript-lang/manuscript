/* opt_deadfn.c: non-recursive `depth.enter` stripping and dead-function elimination. */
#include "compiler/opt/opt_internal.h"

/* ---- call graph and recursion check stripping ---- */

typedef struct CallGraph {
  uint32_t n;
  uint32_t *off, *to;
  const bool *indirect;
  const uint32_t *itargets;
  uint32_t nit;
} CallGraph;

static uint32_t cg_nodes(const CallGraph *g) {
  return g->n + (g->indirect != NULL && g->nit > 0 ? 1u : 0u);
}

static uint32_t cg_degree(const CallGraph *g, uint32_t v) {
  if (v == g->n) {
    return g->nit;
  }
  const uint32_t direct = g->off[v + 1] - g->off[v];
  return direct + (g->indirect != NULL && g->indirect[v] && g->nit > 0 ? 1u : 0u);
}

static uint32_t cg_edge(const CallGraph *g, uint32_t v, uint32_t k) {
  if (v == g->n) {
    return g->itargets[k];
  }
  const uint32_t direct = g->off[v + 1] - g->off[v];
  return k < direct ? g->to[g->off[v] + k] : g->n;
}

static CallGraph cg_direct(MsArena *arena, const MirModule *m) {
  CallGraph g = {.n = (uint32_t)m->funcs.len};
  g.off = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)g.n + 1);
  uint32_t total = 0, cap = 0;
  for (uint32_t fi = 0; fi < g.n; fi++) {
    g.off[fi] = total;
    const MirFunc *f = &m->funcs.ptr[fi];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if (in->op == MOP_Call && in->imm.tag == MI_FUNC) {
          OPT_PUSH(arena, g.to, total, cap, uint32_t, in->imm.a);
        }
      }
    }
  }
  g.off[g.n] = total;
  return g;
}

static bool *cg_cycle_breakers(MsArena *arena, const CallGraph *g, uint32_t entry) {
  const uint32_t n = cg_nodes(g);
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
      if (sk[depth - 1] >= cg_degree(g, v)) {
        state[v] = 2;
        depth--;
        continue;
      }
      const uint32_t w = cg_edge(g, v, sk[depth - 1]++);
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

static bool strip_checks(MirFunc *f) {
  bool changed = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b];
    uint32_t kept = 0;
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      if (blk->insts.ptr[i].op != MOP_DepthEnter) {
        blk->insts.ptr[kept++] = blk->insts.ptr[i];
      }
    }
    changed |= kept != blk->insts.len;
    blk->insts.len = kept;
  }
  return changed;
}

static bool has_indirect_call(const MirModule *m, const MirFunc *f) {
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

bool opt_strip_depth(MirModule *m) {
  MsArena arena = ms_arena_new();
  CallGraph g = cg_direct(&arena, m);
  uint32_t *itargets = MS_ARENA_NEW_ARRAY(&arena, uint32_t, m->funcs.len + 2 * m->desc_glue.len);
  bool *indirect = MS_ARENA_NEW_ARRAY(&arena, bool, m->funcs.len);
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    indirect[i] = has_indirect_call(m, &m->funcs.ptr[i]);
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
  const bool *checked = cg_cycle_breakers(&arena, &g, m->entry);
  bool changed = false;
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    if (!checked[i]) {
      changed |= strip_checks(&m->funcs.ptr[i]);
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
    if (td->drop_fn1 != 0) { out[td->drop_fn1 - 1] = true; }
    if (td->clone_fn1 != 0) { out[td->clone_fn1 - 1] = true; }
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

static bool mark_live(MsArena *arena, const MirModule *m, bool *live) {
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

static void renumber(MirModule *m, const uint32_t *map) {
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
    def->drop_fn1 = def->drop_fn1 != 0 ? map[def->drop_fn1 - 1] + 1 : 0;
    def->clone_fn1 = def->clone_fn1 != 0 ? map[def->clone_fn1 - 1] + 1 : 0;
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

static void compact_funcs(MirModule *m, const bool *live, uint32_t *map) {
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

bool opt_remove_dead(MirModule *m) {
  MsArena arena = ms_arena_new();
  bool *live = MS_ARENA_NEW_ARRAY(&arena, bool, m->funcs.len);
  const bool rooted = mark_live(&arena, m, live);
  bool all = true;
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    all = all && live[i];
  }
  if (!rooted || all) {
    ms_arena_free(&arena);
    return false;
  }
  uint32_t *map = MS_ARENA_NEW_ARRAY(&arena, uint32_t, m->funcs.len);
  compact_funcs(m, live, map);
  renumber(m, map);
  mir_funcs_reindex(m);
  ms_arena_free(&arena);
  return true;
}
