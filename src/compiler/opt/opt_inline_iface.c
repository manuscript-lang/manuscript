/* The interface half of `inline`: value-origin tracing (`opt_inline_origin`), interface
 * devirtualisation (`opt_inline_ifaces`), and interface-argument specialisation
 * (`opt_inline_specialize_iface_args`). */
#include "compiler/opt/opt_internal.h"

/* ---- whole-module constant interface fields ---- */

static bool ii_notes_fields(const MirInst *in) {
  return in->op == MOP_TypeSet || in->op == MOP_TypeFill || in->op == MOP_PtrField || in->op == MOP_TypeNew;
}

static uint32_t ii_def_vtable(const MirInst *const *defs, MirValue v) {
  while (defs[v] != NULL &&
         (defs[v]->op == MOP_Clone || defs[v]->op == MOP_MoveOut || defs[v]->op == MOP_IfaceOwn)) {
    v = defs[v]->args[0];
  }
  const MirInst *d = defs[v];
  return d != NULL && (d->op == MOP_IfaceNew || d->op == MOP_IfaceBorrow) && d->imm.tag == MI_VTABLE
           ? d->imm.a
           : MIR_NONE;
}

static void ii_fields_scan(OptFieldTab *t, MsArena *arena, const MirModule *m, const MirFunc *f) {
  bool notes = false;
  for (uint32_t b = 0; b < f->blocks.len && !notes; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len && !notes; i++) {
      notes = ii_notes_fields(&f->blocks.ptr[b].insts.ptr[i]);
    }
  }
  if (!notes) {
    return;
  }
  const MirInst **defs = NULL;
  opt_defs(arena, f, &defs, NULL);
  const bool *non_load = opt_non_load_uses(arena, f);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if ((in->op == MOP_TypeSet || in->op == MOP_TypeFill) && in->imm.tag == MI_FIELD) {
        opt_field_tab_note(t, in->imm.a, in->imm.b, MIR_NONE, true);
      } else if (in->op == MOP_PtrField && in->imm.tag == MI_FIELD && in->res != MIR_NONE &&
                 non_load[in->res]) {
        opt_field_tab_note(t, in->imm.a, in->imm.b, MIR_NONE, true);
      } else if (in->op == MOP_TypeNew && in->imm.tag == MI_TYPE) {
        for (uint32_t k = 0; k < in->nargs; k++) {
          if (mir_ty_data(m, mir_value_ty(f, in->args[k]))->kind == MK_IFACE) {
            opt_field_tab_note(t, in->imm.a, k, ii_def_vtable(defs, in->args[k]), false);
          }
        }
      }
    }
  }
}

/* ---- per-function SSA value origin tracing ---- */

static void ii_mark_non_edge_term(const MirTerm *t, bool *flags) {
  if ((t->kind == MT_RET || t->kind == MT_CONDBR || t->kind == MT_SWITCH) && t->value != MIR_NONE) {
    flags[t->value] = true;
  }
}

MirValue *opt_inline_origin(MsArena *arena, const MirModule *m, const MirFunc *f) {
  (void)m;
  const uint32_t nv = (uint32_t)f->values.len;
  MirValue *origin = MS_ARENA_NEW_ARRAY(arena, MirValue, nv + 1);
  for (uint32_t v = 0; v < nv; v++) {
    origin[v] = v;
  }
  const MirInst **defs = NULL;
  opt_defs(arena, f, &defs, NULL);
  bool *ptr_mutated = MS_ARENA_NEW_ARRAY(arena, bool, nv + 1);
  bool *box_escaped = MS_ARENA_NEW_ARRAY(arena, bool, nv + 1);

  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      const bool read_or_proj = in->op == MOP_Load || in->op == MOP_PtrField;
      const bool slot_op = in->op == MOP_Put || in->op == MOP_Store || in->op == MOP_Take;
      for (uint32_t a = 0; a < in->nargs; a++) {
        const MirValue v = in->args[a];
        if ((a == 0 && read_or_proj) || (a == 0 && slot_op && defs[v] != NULL && defs[v]->op == MOP_Slot)) {
          continue;
        }
        ptr_mutated[v] = true;
      }
      if (in->op == MOP_Call || in->op == MOP_CallRt || in->op == MOP_CallInd ||
          in->op == MOP_CallMethod || in->op == MOP_TypeSet || in->op == MOP_TypeFill) {
        for (uint32_t a = 0; a < in->nargs; a++) {
          box_escaped[in->args[a]] = true;
        }
      }
    }
    ii_mark_non_edge_term(&blk->term, ptr_mutated);
    ii_mark_non_edge_term(&blk->term, box_escaped);
  }

  const OptIncoming incoming = opt_incoming_args(arena, f);
  bool prop = true;
  while (prop) {
    prop = false;
    for (uint32_t b = 1; b < f->blocks.len; b++) {
      for (uint32_t j = 0; j < f->blocks.ptr[b].params.len; j++) {
        const MirValue p = f->blocks.ptr[b].params.ptr[j].value;
        const uint32_t row = incoming.base[b] + j;
        for (uint32_t a = incoming.off[row]; a < incoming.off[row + 1]; a++) {
          const MirValue arg = incoming.args[a];
          if (ptr_mutated[p] && !ptr_mutated[arg]) { ptr_mutated[arg] = true; prop = true; }
          if (box_escaped[p] && !box_escaped[arg]) { box_escaped[arg] = true; prop = true; }
        }
      }
    }
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if (in->op == MOP_IfaceData && in->nargs == 1 && in->res != MIR_NONE && ptr_mutated[in->res] &&
            !box_escaped[in->args[0]]) {
          box_escaped[in->args[0]] = true;
          prop = true;
        }
        if ((in->op == MOP_Clone || in->op == MOP_MoveOut || in->op == MOP_IfaceOwn) &&
            in->res != MIR_NONE && box_escaped[in->res] && !box_escaped[in->args[0]]) {
          box_escaped[in->args[0]] = true;
          prop = true;
        }
        if (in->op == MOP_TypeNew && in->res != MIR_NONE && box_escaped[in->res]) {
          for (uint32_t a = 0; a < in->nargs; a++) {
            if (!box_escaped[in->args[a]]) { box_escaped[in->args[a]] = true; prop = true; }
          }
        }
      }
    }
  }

  MirValue *slot_val = MS_ARENA_NEW_ARRAY(arena, MirValue, nv + 1);
  uint8_t *slot_state = MS_ARENA_NEW_ARRAY(arena, uint8_t, nv + 1);
  uint32_t nmut_fields = 0;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *w = &f->blocks.ptr[b].insts.ptr[i];
      nmut_fields += (w->op == MOP_PtrField && w->imm.tag == MI_FIELD && w->res != MIR_NONE && ptr_mutated[w->res]);
    }
  }
  const MirInst **mut_fields = nmut_fields != 0 ? MS_ARENA_NEW_ARRAY(arena, const MirInst *, nmut_fields) : NULL;
  if (nmut_fields != 0) {
    uint32_t at = 0;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *w = &f->blocks.ptr[b].insts.ptr[i];
        if (w->op == MOP_PtrField && w->imm.tag == MI_FIELD && w->res != MIR_NONE && ptr_mutated[w->res]) {
          mut_fields[at++] = w;
        }
      }
    }
  }

  bool grew = true;
  while (grew) {
    grew = false;
    __builtin_memset(slot_state, 0, nv + 1);
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if ((in->op != MOP_Put && in->op != MOP_Store) || in->nargs < 2) {
          continue;
        }
        const MirValue s = in->args[0];
        if (ptr_mutated[s] || defs[s] == NULL || defs[s]->op != MOP_Slot) {
          continue;
        }
        const MirValue w = origin[in->args[1]];
        if (slot_state[s] == 0) {
          slot_state[s] = 1;
          slot_val[s] = w;
        } else if (slot_state[s] == 1 && slot_val[s] != w) {
          slot_state[s] = 2;
        }
      }
    }
    for (uint32_t v = 0; v < nv; v++) {
      if (slot_state[v] == 1 && origin[v] != slot_val[v]) {
        origin[v] = slot_val[v];
        grew = true;
      }
    }
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if (in->res == MIR_NONE) {
          continue;
        }
        MirValue next = origin[in->res];
        if (in->op == MOP_Clone || in->op == MOP_MoveOut || in->op == MOP_IfaceOwn) {
          next = origin[in->args[0]];
        } else if (in->op == MOP_TypeGet && in->imm.tag == MI_FIELD && in->nargs == 1) {
          const MirInst *src = defs[origin[in->args[0]]];
          if (src != NULL && src->op == MOP_TypeNew && in->imm.b < src->nargs) {
            next = origin[src->args[in->imm.b]];
          }
        } else if ((in->op == MOP_Load || in->op == MOP_Take) && in->nargs == 1) {
          const MirValue p = in->args[0];
          if (!ptr_mutated[p] && origin[p] != p) {
            next = origin[p];
          }
        } else if (in->op == MOP_IfaceData && in->nargs == 1) {
          const MirValue box = origin[in->args[0]];
          if (!ptr_mutated[in->res] && !box_escaped[box] && defs[box] != NULL &&
              (defs[box]->op == MOP_IfaceNew || defs[box]->op == MOP_IfaceBorrow) && defs[box]->nargs == 1) {
            next = origin[defs[box]->args[0]];
          }
        } else if (in->op == MOP_PtrField && in->imm.tag == MI_FIELD && in->imm.c == 0 && in->nargs == 1) {
          const MirValue base = in->args[0];
          if (!ptr_mutated[base] && !ptr_mutated[in->res] && origin[base] != base) {
            const MirInst *src = defs[origin[base]];
            if (src != NULL && src->op == MOP_TypeNew && in->imm.b < src->nargs) {
              bool field_written = false;
              for (uint32_t mi = 0; mi < nmut_fields && !field_written; mi++) {
                const MirInst *w = mut_fields[mi];
                field_written = w->imm.b == in->imm.b && (w->args[0] == base || origin[w->args[0]] == origin[base]);
              }
              if (!field_written) {
                next = origin[src->args[in->imm.b]];
              }
            }
          }
        }
        if (next != origin[in->res]) {
          origin[in->res] = next;
          grew = true;
        }
      }
    }
    for (uint32_t b = 1; b < f->blocks.len; b++) {
      for (uint32_t j = 0; j < f->blocks.ptr[b].params.len; j++) {
        const MirValue p = f->blocks.ptr[b].params.ptr[j].value;
        const uint32_t row = incoming.base[b] + j;
        if (incoming.off[row] == incoming.off[row + 1]) {
          continue;
        }
        MirValue common = MIR_NONE;
        bool ok = true;
        for (uint32_t a = incoming.off[row]; a < incoming.off[row + 1]; a++) {
          const MirValue arg = incoming.args[a];
          if (arg == p) {
            continue;
          }
          const MirValue o = origin[arg];
          if (common == MIR_NONE) {
            common = o;
          } else if (common != o) {
            ok = false;
            break;
          }
        }
        if (ok && common != MIR_NONE && origin[p] != common) {
          origin[p] = common;
          grew = true;
        }
      }
    }
  }
  return origin;
}

/* ---- per-function known vtables ---- */

static uint32_t *ii_known_vtables(MsArena *arena, const MirModule *m, const MirFunc *f,
                                  const OptFieldTab *fields, uint32_t seed_param_idx,
                                  uint32_t seed_field, uint32_t seed_vt) {
  const uint32_t nv = (uint32_t)f->values.len;
  uint32_t *vt = MS_ARENA_NEW_ARRAY(arena, uint32_t, nv + 1);
  __builtin_memset(vt, 0xff, sizeof(uint32_t) * (nv + 1));
  const MirValue *origin = opt_inline_origin(arena, m, f);
  const MirInst **defs = NULL;
  opt_defs(arena, f, &defs, NULL);
  const bool *non_load = opt_non_load_uses(arena, f);
  MirValue seed_param_val = MIR_NONE;
  if (seed_vt != MIR_NONE && f->blocks.len > 0 && seed_param_idx < f->blocks.ptr[0].params.len) {
    seed_param_val = f->blocks.ptr[0].params.ptr[seed_param_idx].value;
    if (seed_field == MIR_NONE) {
      vt[seed_param_val] = seed_vt;
    }
  }
  for (uint32_t v = 0; v < nv; v++) {
    const MirValue o = origin[v];
    if (seed_param_val != MIR_NONE && seed_field == MIR_NONE && o == seed_param_val) {
      vt[v] = seed_vt;
    } else if (defs[o] != NULL && (defs[o]->op == MOP_IfaceNew || defs[o]->op == MOP_IfaceBorrow) &&
               defs[o]->imm.tag == MI_VTABLE) {
      vt[v] = defs[o]->imm.a;
    }
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->res == MIR_NONE || vt[in->res] != MIR_NONE) {
        continue;
      }
      if (in->op == MOP_TypeGet && in->imm.tag == MI_FIELD) {
        if (seed_param_val != MIR_NONE && seed_field != MIR_NONE && in->imm.b == seed_field &&
            origin[in->args[0]] == seed_param_val) {
          vt[in->res] = seed_vt;
        } else if (fields != NULL) {
          vt[in->res] = opt_field_tab_get(fields, in->imm.a, in->imm.b);
        }
      } else if (in->op == MOP_Load && in->nargs == 1) {
        const MirInst *p = defs[in->args[0]];
        if (p != NULL && p->op == MOP_PtrField && p->imm.tag == MI_FIELD && p->imm.c == 0) {
          if (seed_param_val != MIR_NONE && seed_field != MIR_NONE && p->imm.b == seed_field &&
              !non_load[p->res] && origin[p->args[0]] == seed_param_val) {
            vt[in->res] = seed_vt;
          } else if (fields != NULL) {
            vt[in->res] = opt_field_tab_get(fields, p->imm.a, p->imm.b);
          }
        }
      }
    }
  }
  const OptIncoming incoming = opt_incoming_args(arena, f);
  bool grew = true;
  while (grew) {
    grew = false;
    for (uint32_t v = 0; v < nv; v++) {
      if (vt[v] == MIR_NONE && vt[origin[v]] != MIR_NONE) {
        vt[v] = vt[origin[v]];
        grew = true;
      }
    }
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if ((in->op == MOP_Clone || in->op == MOP_MoveOut || in->op == MOP_IfaceOwn) &&
            in->res != MIR_NONE && vt[in->res] == MIR_NONE && vt[in->args[0]] != MIR_NONE) {
          vt[in->res] = vt[in->args[0]];
          grew = true;
        }
      }
    }
    for (uint32_t b = 1; b < f->blocks.len; b++) {
      for (uint32_t j = 0; j < f->blocks.ptr[b].params.len; j++) {
        const MirValue p = f->blocks.ptr[b].params.ptr[j].value;
        uint32_t v = MIR_NONE;
        if (vt[p] == MIR_NONE && opt_param_single_val(&incoming, incoming.base[b] + j, p, vt, &v)) {
          vt[p] = v;
          grew = true;
        }
      }
    }
  }
  return vt;
}

/* ---- devirtualising `call.method` in one function ---- */

static bool ii_can_devirt(const MirModule *m, const MirFunc *f, const MirInst *inst, uint32_t vt,
                          uint32_t *callee_out, bool *consumes_out) {
  if (vt == MIR_NONE || vt >= m->vtables.len || inst->imm.tag != MI_METHOD) {
    return false;
  }
  const uint32_t iface_id = inst->imm.a, slot = inst->imm.b;
  if (iface_id >= m->ifaces.len || slot >= m->ifaces.ptr[iface_id].nmethods ||
      slot >= m->vtables.ptr[vt].nmethods) {
    return false;
  }
  const uint32_t callee_id = m->vtables.ptr[vt].methods[slot];
  if (callee_id >= m->funcs.len) {
    return false;
  }
  const MirMethodSig *sig = &m->ifaces.ptr[iface_id].methods[slot];
  const MirFunc *callee = &m->funcs.ptr[callee_id];
  if (callee->nparams != inst->nargs || callee->ret != sig->ret || callee->params[0].ty != MIR_PTR ||
      (mir_needs_drop(m, sig->ret) && sig->ret_borrowed != callee->ret_borrowed)) {
    return false;
  }
  for (uint32_t a = 1; a < inst->nargs; a++) {
    if (callee->params[a].ty != mir_value_ty(f, inst->args[a]) ||
        (callee->params[a].mode == MM_MOVE) != mir_owns(sig->owned, a - 1)) {
      return false;
    }
  }
  *callee_out = callee_id;
  *consumes_out = sig->consumes;
  return true;
}

static bool ii_devirt_func(MirModule *m, uint32_t fi, const OptFieldTab *fields, uint32_t seed_param,
                           uint32_t seed_field, uint32_t seed_vt) {
  MirFunc *f = &m->funcs.ptr[fi];
  if (!opt_func_has_op(f, MOP_CallMethod)) {
    return false;
  }
  MsArena arena = ms_arena_new();
  const uint32_t *vt = ii_known_vtables(&arena, m, f, fields, seed_param, seed_field, seed_vt);
  bool changed = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      uint32_t callee_id = 0;
      bool consumes = false;
      if (in->op != MOP_CallMethod || in->nargs == 0 ||
          !ii_can_devirt(m, f, in, vt[in->args[0]], &callee_id, &consumes)) {
        continue;
      }
      const MirValue recv = in->args[0];
      const MirLoc loc = in->loc;
      MirValue *new_args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)in->nargs + 1);
      const MirValue data = mir_new_value(f, MIR_PTR);
      new_args[0] = data;
      for (uint32_t a = 1; a < in->nargs; a++) {
        new_args[a] = in->args[a];
      }
      in->op = MOP_Call;
      in->imm = (MirImm){.tag = MI_FUNC, .a = callee_id};
      in->args = new_args;
      const MirInst get_data = opt_inst_make(m, MOP_IfaceData, &recv, 1, (MirImm){0}, data, loc);
      mir_block_insert(&f->blocks.ptr[b], i, &get_data);
      if (consumes) {
        const MirInst drop_recv = opt_inst_make(m, MOP_Forget, &recv, 1, (MirImm){0}, MIR_NONE, loc);
        mir_block_insert(&f->blocks.ptr[b], i + 1, &drop_recv);
        i += 2;
      } else {
        i += 1;
      }
      changed = true;
    }
  }
  ms_arena_free(&arena);
  return changed;
}

bool opt_inline_ifaces(MirModule *m) {
  if (m->vtables.len == 0) {
    return false;
  }
  MsArena arena = ms_arena_new();
  OptFieldTab fields = opt_field_tab_new(&arena, opt_fields_bound(m));
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    ii_fields_scan(&fields, &arena, m, &m->funcs.ptr[fi]);
  }
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    changed |= ii_devirt_func(m, fi, &fields, MIR_NONE, MIR_NONE, MIR_NONE);
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- specialising callees taking known-vtable interface arguments ---- */

typedef struct IiMadeEntry {
  uint32_t callee, vt, param, field, copy;
} IiMadeEntry;

typedef struct IiMade {
  IiMadeEntry *v;
  uint32_t n, cap;
} IiMade;

static uint32_t ii_made_find(const IiMade *t, uint32_t callee, uint32_t vt, uint32_t param,
                             uint32_t field) {
  for (uint32_t i = 0; i < t->n; i++) {
    const IiMadeEntry *e = &t->v[i];
    if (e->callee == callee && e->vt == vt && e->param == param && e->field == field) {
      return e->copy;
    }
  }
  return MIR_NONE;
}

static bool ii_calls_candidate(const MirFunc *f, uint32_t fi, const bool *candidate, uint32_t count) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *call = &f->blocks.ptr[b].insts.ptr[i];
      if (call->op == MOP_Call && call->imm.tag == MI_FUNC && call->imm.a != fi &&
          call->imm.a < count && candidate[call->imm.a]) {
        return true;
      }
    }
  }
  return false;
}

bool opt_inline_specialize_iface_args(MirModule *m) {
  if (m->vtables.len == 0) {
    return false;
  }
  MsArena arena = ms_arena_new();
  const OptInlineGraph g = opt_inline_direct_graph(&arena, m);
  const bool *cyc = opt_inline_cyclic(&arena, &g);
  const uint32_t orig_count = (uint32_t)m->funcs.len;
  OptFieldTab fields = opt_field_tab_new(&arena, opt_fields_bound(m));
  for (uint32_t fi = 0; fi < orig_count; fi++) {
    ii_fields_scan(&fields, &arena, m, &m->funcs.ptr[fi]);
  }
  IiMade made = {0};
  uint32_t spent = 0;
  bool changed = false;
  bool *candidate = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)orig_count + 1);
  for (uint32_t ci = 0; ci < orig_count; ci++) {
    const MirFunc *callee = &m->funcs.ptr[ci];
    candidate[ci] = !cyc[ci] && callee->kind == MFK_NORMAL && callee->blocks.len != 0 &&
                    callee->inline_hint != MINL_NEVER && opt_func_has_op(callee, MOP_CallMethod) &&
                    mir_inst_count(callee) <= OPT_INLINE_SPECIALIZE_MAX_SIZE;
  }
  for (uint32_t fi = 0; fi < orig_count; fi++) {
    if (!ii_calls_candidate(&m->funcs.ptr[fi], fi, candidate, orig_count)) {
      continue;
    }
    const MirFunc *caller = &m->funcs.ptr[fi];
    const uint32_t *vt = ii_known_vtables(&arena, m, caller, &fields, MIR_NONE, MIR_NONE, MIR_NONE);
    const MirValue *origin = opt_inline_origin(&arena, m, caller);
    const MirInst **defs = NULL;
    opt_defs(&arena, caller, &defs, NULL);
    for (uint32_t b = 0; b < m->funcs.ptr[fi].blocks.len; b++) {
      for (uint32_t i = 0; i < m->funcs.ptr[fi].blocks.ptr[b].insts.len; i++) {
        MirInst *call = &m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i];
        if (call->op != MOP_Call || call->imm.tag != MI_FUNC) {
          continue;
        }
        const uint32_t ci = call->imm.a;
        if (ci == fi || ci >= orig_count || !candidate[ci]) {
          continue;
        }
        const MirFunc *callee = &m->funcs.ptr[ci];
        const uint32_t size = mir_inst_count(callee);
        uint32_t picked_param = MIR_NONE, picked_field = MIR_NONE, picked_vt = MIR_NONE;
        for (uint32_t a = 0; a < call->nargs && a < callee->nparams; a++) {
          const MirTyKind kind = mir_ty_data(m, callee->params[a].ty)->kind;
          if (kind == MK_IFACE && vt[call->args[a]] != MIR_NONE) {
            picked_param = a;
            picked_vt = vt[call->args[a]];
            break;
          }
          if (kind == MK_TYPE) {
            const MirInst *src = defs[origin[call->args[a]]];
            if (src != NULL && src->op == MOP_TypeNew) {
              for (uint32_t k = 0; k < src->nargs; k++) {
                if (mir_ty_data(m, mir_value_ty(&m->funcs.ptr[fi], src->args[k]))->kind == MK_IFACE &&
                    vt[src->args[k]] != MIR_NONE) {
                  picked_param = a;
                  picked_field = k;
                  picked_vt = vt[src->args[k]];
                  break;
                }
              }
              if (picked_param != MIR_NONE) {
                break;
              }
            }
          }
        }
        if (picked_param == MIR_NONE) {
          continue;
        }
        uint32_t copy_id = ii_made_find(&made, ci, picked_vt, picked_param, picked_field);
        if (copy_id == MIR_NONE) {
          if (spent + size > OPT_INLINE_SPECIALIZE_BUDGET) {
            continue;
          }
          MirFunc copy;
          opt_func_deep_clone(m, callee, &copy);
          copy.linkage = ML_INTERNAL;
          copy_id = mir_add_func(m, &copy);
          call = &m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i];
          if (!ii_devirt_func(m, copy_id, &fields, picked_param, picked_field, picked_vt)) {
            const IiMadeEntry e = {ci, picked_vt, picked_param, picked_field, ci};
            OPT_PUSH(&arena, made.v, made.n, made.cap, IiMadeEntry, e);
            continue;
          }
          spent += size;
          const IiMadeEntry e = {ci, picked_vt, picked_param, picked_field, copy_id};
          OPT_PUSH(&arena, made.v, made.n, made.cap, IiMadeEntry, e);
        }
        if (copy_id != ci) {
          call->imm.a = copy_id;
          changed = true;
        }
      }
    }
  }
  ms_arena_free(&arena);
  return changed;
}
