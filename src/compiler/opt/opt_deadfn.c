/* opt_deadfn.c: non-recursive `depth.enter` stripping and dead-function elimination. */
#include "compiler/opt/opt_internal.h"

/* ---- recursion check stripping ---- */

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

bool opt_strip_depth(MirModule *m) {
  MsArena arena = ms_arena_new();
  const bool *checked = mir_depth_breakers(&arena, m);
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
