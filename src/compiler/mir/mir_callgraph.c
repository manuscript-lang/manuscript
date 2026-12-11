/* compiler/mir/mir_callgraph.c: the call graph and the functions that must keep a depth check (one per cycle). */
#include "compiler/mir/mir_internal.h"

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
  return mir_call_fn(inst) ? inst->imm.a : UINT32_MAX;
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
      if (mir_call_ind(inst) || mir_call_method(inst)) {
        return true;
      }
      if (mir_call_fn(inst) && inst->imm.a < m->funcs.len &&
          m->funcs.ptr[inst->imm.a].linkage == ML_IMPORT) {
        return true;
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
    /* The entry is called once, by the runtime: no indirect call reaches it again. */
    if (i != m->entry && (m->funcs.ptr[i].kind != MFK_NORMAL || m->funcs.ptr[i].linkage == ML_EXPORT)) {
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
