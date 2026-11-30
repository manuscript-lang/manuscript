/* The interface half of the `inline` pass: a `call.method` whose receiver's vtable is statically
 * known becomes `iface.data` (+ `forget` if the method consumes the receiver) and a direct `call`
 * to the vtable's method thunk, which the inliner then opens. A call that passes a known-vtable
 * interface value to a callee that dispatches on an interface gets a private specialised copy so
 * its method calls devirtualise too. */

#include "compiler/opt/opt_inline.h"

/* ---- whole-module constant interface fields ---- */

/* Open-addressed table of (type, field) -> vtable, MIR_NONE when two vtables or a write exist. */
typedef struct IiFields {
  uint32_t mask;
  bool *used;
  uint32_t *type, *field, *vt;
} IiFields;

static uint32_t ii_field_slot(const IiFields *t, uint32_t type, uint32_t field) {
  uint32_t h = (type * 0x9e3779b1u) ^ (field * 0x85ebca6bu);
  h ^= h >> 15;
  uint32_t s = h & t->mask;
  while (t->used[s] && (t->type[s] != type || t->field[s] != field)) {
    s = (s + 1) & t->mask;
  }
  return s;
}

static IiFields ii_fields_new(MsArena *arena, uint32_t bound) {
  uint32_t cap = 16;
  while (cap < bound * 2) {
    cap *= 2;
  }
  IiFields t = {.mask = cap - 1};
  t.used = MS_ARENA_NEW_ARRAY(arena, bool, cap);
  t.type = MS_ARENA_NEW_ARRAY(arena, uint32_t, cap);
  t.field = MS_ARENA_NEW_ARRAY(arena, uint32_t, cap);
  t.vt = MS_ARENA_NEW_ARRAY(arena, uint32_t, cap);
  return t;
}

static void ii_fields_note(IiFields *t, uint32_t type, uint32_t field, uint32_t vt, bool overwrite) {
  const uint32_t s = ii_field_slot(t, type, field);
  if (!t->used[s]) {
    t->used[s] = true;
    t->type[s] = type;
    t->field[s] = field;
    t->vt[s] = vt;
  } else if (overwrite || t->vt[s] != vt) {
    t->vt[s] = MIR_NONE;
  }
}

static uint32_t ii_fields_get(const IiFields *t, uint32_t type, uint32_t field) {
  const uint32_t s = ii_field_slot(t, type, field);
  return t->used[s] ? t->vt[s] : MIR_NONE;
}

static uint32_t ii_fields_bound(const MirModule *m) {
  uint32_t n = 0;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    const MirFunc *f = &m->funcs.ptr[fi];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        n += f->blocks.ptr[b].insts.ptr[i].nargs + 1;
      }
    }
  }
  return n;
}

/* Follows simple copies to an `iface.new` or `iface.borrow` in the same function. */
static uint32_t ii_def_vtable(const MirInst *const *defs, MirValue v) {
  while (defs[v] != NULL &&
         (defs[v]->op == MOP_Clone || defs[v]->op == MOP_MoveOut || defs[v]->op == MOP_IfaceOwn)) {
    v = defs[v]->args[0];
  }
  const MirInst *d = defs[v];
  if (d != NULL && (d->op == MOP_IfaceNew || d->op == MOP_IfaceBorrow) && d->imm.tag == MI_VTABLE) {
    return d->imm.a;
  }
  return MIR_NONE;
}

typedef struct IiPtrUse {
  bool *non_load;
} IiPtrUse;

static void ii_mark_term_use(void *ctx, MirValue v) {
  IiPtrUse *u = ctx;
  u->non_load[v] = true;
}

/* Marks values that appear anywhere other than as the pointer operand of a `MOP_Load`. */
static bool *ii_non_load_uses(MsArena *arena, const MirFunc *f) {
  bool *non_load = MS_ARENA_NEW_ARRAY(arena, bool, f->values.len + 1);
  IiPtrUse u = {non_load};
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (in->op == MOP_Load) {
        continue;
      }
      for (uint32_t a = 0; a < in->nargs; a++) {
        non_load[in->args[a]] = true;
      }
    }
    mir_term_each_value(&blk->term, ii_mark_term_use, &u);
  }
  return non_load;
}

static void ii_fields_scan(IiFields *t, MsArena *arena, const MirModule *m, const MirFunc *f) {
  const MirInst **defs = MS_ARENA_NEW_ARRAY(arena, const MirInst *, f->values.len + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->res != MIR_NONE) {
        defs[in->res] = in;
      }
    }
  }
  const bool *non_load = ii_non_load_uses(arena, f);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if ((in->op == MOP_TypeSet || in->op == MOP_TypeFill) && in->imm.tag == MI_FIELD) {
        ii_fields_note(t, in->imm.a, in->imm.b, MIR_NONE, true);
      } else if (in->op == MOP_PtrField && in->imm.tag == MI_FIELD && in->res != MIR_NONE &&
                 non_load[in->res]) {
        ii_fields_note(t, in->imm.a, in->imm.b, MIR_NONE, true);
      } else if (in->op == MOP_TypeNew && in->imm.tag == MI_TYPE) {
        for (uint32_t k = 0; k < in->nargs; k++) {
          if (mir_ty_data(m, mir_value_ty(f, in->args[k]))->kind == MK_IFACE) {
            ii_fields_note(t, in->imm.a, k, ii_def_vtable(defs, in->args[k]), false);
          }
        }
      }
    }
  }
}

/* ---- per-function known vtables ---- */

typedef struct IiIncoming {
  uint32_t *base;
  uint32_t *off;
  MirValue *args;
} IiIncoming;

static IiIncoming ii_incoming(MsArena *arena, const MirFunc *f) {
  IiIncoming in = {0};
  in.base = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->blocks.len + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    in.base[b + 1] = (uint32_t)(in.base[b] + f->blocks.ptr[b].params.len);
  }
  const uint32_t rows = in.base[f->blocks.len];
  in.off = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)rows + 2);
  for (uint32_t pass = 0; pass < 2; pass++) {
    uint32_t *cursor = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)rows + 1);
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t k = 0; k < mir_term_ntargets(&f->blocks.ptr[b].term); k++) {
        const MirTarget *t = mir_term_target_const(&f->blocks.ptr[b].term, k);
        for (uint32_t j = 0; j < t->nargs; j++) {
          const uint32_t row = in.base[t->block] + j;
          if (pass == 0) {
            in.off[row + 1]++;
          } else {
            in.args[in.off[row] + cursor[row]++] = t->args[j];
          }
        }
      }
    }
    if (pass == 0) {
      for (uint32_t r = 0; r < rows; r++) {
        in.off[r + 1] += in.off[r];
      }
      in.args = MS_ARENA_NEW_ARRAY(arena, MirValue, in.off[rows] + 1);
    }
  }
  return in;
}

static bool ii_param_vt(const IiIncoming *in, uint32_t row, MirValue p, const uint32_t *vt,
                        uint32_t *out) {
  if (in->off[row] == in->off[row + 1]) {
    return false;
  }
  *out = MIR_NONE;
  for (uint32_t a = in->off[row]; a < in->off[row + 1]; a++) {
    const MirValue v = in->args[a];
    if (v == p) {
      continue;
    }
    if (vt[v] == MIR_NONE || (*out != MIR_NONE && *out != vt[v])) {
      return false;
    }
    *out = vt[v];
  }
  return *out != MIR_NONE;
}

/* Marks values used by a terminator. */
static void ii_mark_escaped(void *ctx, MirValue v) {
  bool *escaped = ctx;
  escaped[v] = true;
}

/* Computes the known vtable for each SSA value in `f` (MIR_NONE if unknown).
 * `seed_param_idx` / `seed_vt` optionally seeds entry parameter `seed_param_idx` with `seed_vt`. */
static uint32_t *ii_known_vtables(MsArena *arena, const MirModule *m, const MirFunc *f,
                                  const IiFields *fields, uint32_t seed_param_idx,
                                  uint32_t seed_vt) {
  const uint32_t nv = (uint32_t)f->values.len;
  uint32_t *vt = MS_ARENA_NEW_ARRAY(arena, uint32_t, nv + 1);
  __builtin_memset(vt, 0xff, sizeof(uint32_t) * (nv + 1));

  if (seed_vt != MIR_NONE && f->blocks.len > 0 && seed_param_idx < f->blocks.ptr[0].params.len) {
    vt[f->blocks.ptr[0].params.ptr[seed_param_idx].value] = seed_vt;
  }

  const MirInst **defs = MS_ARENA_NEW_ARRAY(arena, const MirInst *, nv + 1);
  bool *slot_escaped = MS_ARENA_NEW_ARRAY(arena, bool, nv + 1);
  bool *ptr_written = ii_non_load_uses(arena, f);
  bool any_slot = false;

  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (in->res != MIR_NONE) {
        defs[in->res] = in;
      }
      if ((in->op == MOP_IfaceNew || in->op == MOP_IfaceBorrow) && in->imm.tag == MI_VTABLE &&
          in->res != MIR_NONE) {
        vt[in->res] = in->imm.a;
      } else if (in->op == MOP_TypeGet && in->imm.tag == MI_FIELD && in->res != MIR_NONE &&
                 fields != NULL) {
        vt[in->res] = ii_fields_get(fields, in->imm.a, in->imm.b);
      } else if (in->op == MOP_Slot && in->imm.tag == MI_TY && in->res != MIR_NONE) {
        const MirTyKind k = mir_ty_data(m, in->imm.a)->kind;
        any_slot = any_slot || k == MK_IFACE || k == MK_TYPE;
      }
    }
    mir_term_each_value(&blk->term, ii_mark_escaped, slot_escaped);
  }

  /* Check which slots only see safe put/store/load/take/ptr.field uses. */
  if (any_slot) {
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirBlockData *blk = &f->blocks.ptr[b];
      for (uint32_t i = 0; i < blk->insts.len; i++) {
        const MirInst *in = &blk->insts.ptr[i];
        const bool ok_arg0 = in->op == MOP_Put || in->op == MOP_Store || in->op == MOP_Load ||
                             in->op == MOP_Take || in->op == MOP_PtrField;
        for (uint32_t a = 0; a < in->nargs; a++) {
          if (!(a == 0 && ok_arg0)) {
            slot_escaped[in->args[a]] = true;
          }
        }
      }
    }
  }

  /* Seed `load` from a module-constant `ptr.field`. */
  if (fields != NULL) {
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if (in->op == MOP_Load && in->nargs == 1 && in->res != MIR_NONE && vt[in->res] == MIR_NONE) {
          const MirInst *p = defs[in->args[0]];
          if (p != NULL && p->op == MOP_PtrField && p->imm.tag == MI_FIELD) {
            vt[in->res] = ii_fields_get(fields, p->imm.a, p->imm.b);
          }
        }
      }
    }
  }

  const IiIncoming incoming = ii_incoming(arena, f);
  uint32_t *slot_vt = any_slot ? MS_ARENA_NEW_ARRAY(arena, uint32_t, nv + 1) : NULL;
  uint8_t *slot_state = any_slot ? MS_ARENA_NEW_ARRAY(arena, uint8_t, nv + 1) : NULL;

  bool grew = true;
  while (grew) {
    grew = false;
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
        if (vt[p] == MIR_NONE && ii_param_vt(&incoming, incoming.base[b] + j, p, vt, &v)) {
          vt[p] = v;
          grew = true;
        }
      }
    }
    if (!any_slot) {
      continue;
    }
    /* Direct interface slots: every put/store writes the same known vtable. */
    __builtin_memset(slot_state, 0, nv + 1);
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if ((in->op != MOP_Put && in->op != MOP_Store) || in->nargs < 2) {
          continue;
        }
        const MirValue s = in->args[0];
        if (slot_escaped[s] || defs[s] == NULL || defs[s]->op != MOP_Slot ||
            mir_ty_data(m, defs[s]->imm.a)->kind != MK_IFACE) {
          continue;
        }
        const uint32_t wvt = vt[in->args[1]];
        if (wvt == MIR_NONE) {
          slot_state[s] = 2;
        } else if (slot_state[s] == 0) {
          slot_state[s] = 1;
          slot_vt[s] = wvt;
        } else if (slot_state[s] == 1 && slot_vt[s] != wvt) {
          slot_state[s] = 2;
        }
      }
    }
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if ((in->op == MOP_Load || in->op == MOP_Take) && in->nargs == 1 && in->res != MIR_NONE &&
            vt[in->res] == MIR_NONE && slot_state[in->args[0]] == 1) {
          vt[in->res] = slot_vt[in->args[0]];
          grew = true;
        }
      }
    }
    /* Struct slots: `load` from a never-written `ptr.field T.k` of a local struct slot whose every
     * `put`/`store` writes a `type.new T` with the same known vtable in field `k`. */
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if (in->op != MOP_Load || in->nargs != 1 || in->res == MIR_NONE || vt[in->res] != MIR_NONE) {
          continue;
        }
        if (mir_ty_data(m, mir_value_ty(f, in->res))->kind != MK_IFACE) {
          continue;
        }
        const MirInst *pf = defs[in->args[0]];
        if (pf == NULL || pf->op != MOP_PtrField || pf->imm.tag != MI_FIELD || ptr_written[pf->res]) {
          continue;
        }
        const MirValue s = pf->args[0];
        if (slot_escaped[s] || defs[s] == NULL || defs[s]->op != MOP_Slot ||
            mir_ty_data(m, defs[s]->imm.a)->kind != MK_TYPE) {
          continue;
        }
        /* Check that no other `ptr.field` of the same field on `s` is written, and every put/store
         * into `s` provides the same known vtable for field `pf->imm.b`. */
        uint32_t found = MIR_NONE;
        bool ok = true;
        for (uint32_t wb = 0; ok && wb < f->blocks.len; wb++) {
          for (uint32_t wi = 0; ok && wi < f->blocks.ptr[wb].insts.len; wi++) {
            const MirInst *w = &f->blocks.ptr[wb].insts.ptr[wi];
            if (w->op == MOP_PtrField && w->args[0] == s && w->imm.b == pf->imm.b &&
                w->res != MIR_NONE && ptr_written[w->res]) {
              ok = false;
            } else if ((w->op == MOP_Put || w->op == MOP_Store) && w->nargs >= 2 && w->args[0] == s) {
              const MirInst *src = defs[w->args[1]];
              if (src == NULL || src->op != MOP_TypeNew || pf->imm.b >= src->nargs) {
                ok = false;
              } else {
                const uint32_t fvt = vt[src->args[pf->imm.b]];
                if (fvt == MIR_NONE || (found != MIR_NONE && found != fvt)) {
                  ok = false;
                } else {
                  found = fvt;
                }
              }
            }
          }
        }
        if (ok && found != MIR_NONE) {
          vt[in->res] = found;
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
  const uint32_t iface_id = inst->imm.a;
  const uint32_t slot = inst->imm.b;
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
  if (callee->nparams != inst->nargs || callee->ret != sig->ret || callee->params[0].ty != MIR_PTR) {
    return false;
  }
  if (mir_needs_drop(m, sig->ret) && sig->ret_borrowed != callee->ret_borrowed) {
    return false;
  }
  for (uint32_t a = 1; a < inst->nargs; a++) {
    if (callee->params[a].ty != mir_value_ty(f, inst->args[a])) {
      return false;
    }
    const bool want_move = mir_owns(sig->owned, a - 1);
    if ((callee->params[a].mode == MM_MOVE) != want_move) {
      return false;
    }
  }
  *callee_out = callee_id;
  *consumes_out = sig->consumes;
  return true;
}

static bool ii_devirt_func(MirModule *m, uint32_t fi, const IiFields *fields, uint32_t seed_param,
                           uint32_t seed_vt) {
  MirFunc *f = &m->funcs.ptr[fi];
  bool has_cm = false;
  for (uint32_t b = 0; !has_cm && b < f->blocks.len; b++) {
    for (uint32_t i = 0; !has_cm && i < f->blocks.ptr[b].insts.len; i++) {
      has_cm = f->blocks.ptr[b].insts.ptr[i].op == MOP_CallMethod;
    }
  }
  if (!has_cm) {
    return false;
  }
  MsArena arena = ms_arena_new();
  const uint32_t *vt = ii_known_vtables(&arena, m, f, fields, seed_param, seed_vt);
  bool changed = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->op != MOP_CallMethod || in->nargs == 0) {
        continue;
      }
      const MirValue recv = in->args[0];
      uint32_t callee_id = 0;
      bool consumes = false;
      if (!ii_can_devirt(m, f, in, vt[recv], &callee_id, &consumes)) {
        continue;
      }
      const MirLoc loc = in->loc;
      const uint32_t nargs = in->nargs;
      MirValue *new_args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)nargs + 1);
      const MirValue data = mir_new_value(f, MIR_PTR);
      new_args[0] = data;
      for (uint32_t a = 1; a < nargs; a++) {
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
  IiFields fields = ii_fields_new(&arena, ii_fields_bound(m));
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    ii_fields_scan(&fields, &arena, m, &m->funcs.ptr[fi]);
  }
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    changed |= ii_devirt_func(m, fi, &fields, MIR_NONE, MIR_NONE);
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- specialising callees taking known-vtable interface arguments ---- */

typedef struct IiMade {
  uint32_t *callee, *vt, *param, *copy;
  uint32_t n, cap;
} IiMade;

static uint32_t ii_made_find(const IiMade *t, uint32_t callee, uint32_t vt, uint32_t param) {
  for (uint32_t i = 0; i < t->n; i++) {
    if (t->callee[i] == callee && t->vt[i] == vt && t->param[i] == param) {
      return t->copy[i];
    }
  }
  return MIR_NONE;
}

static void ii_made_add(MsArena *arena, IiMade *t, uint32_t callee, uint32_t vt, uint32_t param,
                        uint32_t copy) {
  if (t->n == t->cap) {
    const uint32_t cap = t->cap == 0 ? 16 : t->cap * 2;
    uint32_t **cols[4] = {&t->callee, &t->vt, &t->param, &t->copy};
    for (uint32_t k = 0; k < 4; k++) {
      uint32_t *grown = MS_ARENA_NEW_ARRAY(arena, uint32_t, cap);
      if (t->n > 0) {
        __builtin_memcpy(grown, *cols[k], sizeof(uint32_t) * t->n);
      }
      *cols[k] = grown;
    }
    t->cap = cap;
  }
  t->callee[t->n] = callee;
  t->vt[t->n] = vt;
  t->param[t->n] = param;
  t->copy[t->n++] = copy;
}

static bool ii_has_call_method(const MirFunc *f) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      if (f->blocks.ptr[b].insts.ptr[i].op == MOP_CallMethod) {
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
  IiFields fields = ii_fields_new(&arena, ii_fields_bound(m));
  for (uint32_t fi = 0; fi < orig_count; fi++) {
    ii_fields_scan(&fields, &arena, m, &m->funcs.ptr[fi]);
  }
  IiMade made = {0};
  uint32_t spent = 0;
  bool changed = false;

  for (uint32_t fi = 0; fi < orig_count; fi++) {
    const uint32_t *vt = ii_known_vtables(&arena, m, &m->funcs.ptr[fi], &fields, MIR_NONE, MIR_NONE);
    for (uint32_t b = 0; b < m->funcs.ptr[fi].blocks.len; b++) {
      for (uint32_t i = 0; i < m->funcs.ptr[fi].blocks.ptr[b].insts.len; i++) {
        MirInst *call = &m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i];
        if (call->op != MOP_Call || call->imm.tag != MI_FUNC) {
          continue;
        }
        const uint32_t ci = call->imm.a;
        if (ci == fi || ci >= orig_count || cyc[ci]) {
          continue;
        }
        const MirFunc *callee = &m->funcs.ptr[ci];
        if (callee->kind != MFK_NORMAL || callee->blocks.len == 0 ||
            callee->inline_hint == MINL_NEVER || !ii_has_call_method(callee)) {
          continue;
        }
        const uint32_t size = mir_inst_count(callee);
        if (size > OPT_INLINE_SPECIALIZE_MAX_SIZE) {
          continue;
        }
        uint32_t picked_param = MIR_NONE;
        uint32_t picked_vt = MIR_NONE;
        for (uint32_t a = 0; a < call->nargs && a < callee->nparams; a++) {
          if (mir_ty_data(m, callee->params[a].ty)->kind == MK_IFACE && vt[call->args[a]] != MIR_NONE) {
            picked_param = a;
            picked_vt = vt[call->args[a]];
            break;
          }
        }
        if (picked_param == MIR_NONE) {
          continue;
        }
        uint32_t copy_id = ii_made_find(&made, ci, picked_vt, picked_param);
        if (copy_id == MIR_NONE) {
          if (spent + size > OPT_INLINE_SPECIALIZE_BUDGET) {
            continue;
          }
          MirFunc copy;
          opt_func_deep_clone(m, callee, &copy);
          copy.linkage = ML_INTERNAL;
          copy_id = mir_add_func(m, &copy);
          /* Re-fetch `call` after `mir_add_func` may reallocate `m->funcs.ptr`. */
          call = &m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i];
          if (!ii_devirt_func(m, copy_id, &fields, picked_param, picked_vt)) {
            /* Nothing devirtualised inside the copy; keep original call and let dead-func removal drop it. */
            ii_made_add(&arena, &made, ci, picked_vt, picked_param, ci);
            continue;
          }
          spent += size;
          ii_made_add(&arena, &made, ci, picked_vt, picked_param, copy_id);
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
