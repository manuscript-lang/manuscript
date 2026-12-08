/* The interface half of the `inline` pass:
 * 1. Value-origin tracing (`opt_inline_origin`): traces SSA values through non-mutated local slots,
 *    `iface.data` of non-escaping interface boxes, never-written `ptr.field` projections, `type.get`,
 *    copies, and single-origin block parameters back to their constructing `type.new`, `iface.new`,
 *    `iface.borrow`, or `closure.new`. Shared with `opt_inline_closure.c`.
 * 2. Interface devirtualisation (`opt_inline_ifaces`): rewrites `call.method` on known-vtable
 *    receivers into `iface.data` (+ `forget` when the method consumes the receiver) + direct `call`
 *    to the vtable's method thunk, which `opt_inline` then inlines.
 * 3. Interface-argument specialisation (`opt_inline_specialize_iface_args`): specialises callees
 *    that dispatch on a known-vtable interface argument, whether passed directly (`dyn Iface`) or
 *    inside a wrapper struct (`type.new T { iface_field }`). */

#include "compiler/opt/opt_internal.h"

/* ---- whole-module constant interface fields ---- */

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

/* The instructions that note a field in `ii_fields_scan`: a store or fill of a field, the address of one, and a
 * constructor, which notes one field per argument. */
static bool ii_notes_fields(const MirInst *in) {
  return in->op == MOP_TypeSet || in->op == MOP_TypeFill || in->op == MOP_PtrField || in->op == MOP_TypeNew;
}

/* An upper bound on the fields noted, so the table is sized by the instructions that note them and not by the module. */
static uint32_t ii_fields_bound(const MirModule *m) {
  uint32_t n = 0;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    const MirFunc *f = &m->funcs.ptr[fi];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if (ii_notes_fields(in)) {
          n += in->nargs + 1;
        }
      }
    }
  }
  return n;
}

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

static void ii_mark_term_use(void *ctx, MirValue v) {
  bool *flags = ctx;
  flags[v] = true;
}

static bool *ii_non_load_uses(MsArena *arena, const MirFunc *f) {
  bool *non_load = MS_ARENA_NEW_ARRAY(arena, bool, f->values.len + 1);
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
    mir_term_each_value(&blk->term, ii_mark_term_use, non_load);
  }
  return non_load;
}

static void ii_fields_scan(IiFields *t, MsArena *arena, const MirModule *m, const MirFunc *f) {
  bool notes = false;
  for (uint32_t b = 0; b < f->blocks.len && !notes; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len && !notes; i++) {
      notes = ii_notes_fields(&f->blocks.ptr[b].insts.ptr[i]);
    }
  }
  if (!notes) {
    return;
  }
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

/* ---- incoming block-parameter arguments ---- */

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

/* ---- per-function SSA value origin tracing ---- */

/* Marks non-branch terminator values (e.g. `ret` / `cond_br` / `switch` condition) as escaping. */
static void ii_mark_non_edge_term(const MirTerm *t, bool *flags) {
  if (t->kind == MT_RET && t->value != MIR_NONE) {
    flags[t->value] = true;
  } else if ((t->kind == MT_CONDBR || t->kind == MT_SWITCH) && t->value != MIR_NONE) {
    flags[t->value] = true;
  }
}

/* Computes canonical SSA origin `origin[v]` for every value `v` in `f`.
 * Traces through copies, single-origin block params, `type.get`, non-mutated `slot`s,
 * `iface.data` of non-escaping interface boxes, and never-written `ptr.field` projections. */
MirValue *opt_inline_origin(MsArena *arena, const MirModule *m, const MirFunc *f) {
  (void)m;
  const uint32_t nv = (uint32_t)f->values.len;
  MirValue *origin = MS_ARENA_NEW_ARRAY(arena, MirValue, nv + 1);
  for (uint32_t v = 0; v < nv; v++) {
    origin[v] = v;
  }
  const MirInst **defs = MS_ARENA_NEW_ARRAY(arena, const MirInst *, nv + 1);
  bool *ptr_mutated = MS_ARENA_NEW_ARRAY(arena, bool, nv + 1);
  bool *box_escaped = MS_ARENA_NEW_ARRAY(arena, bool, nv + 1);

  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (in->res != MIR_NONE) {
        defs[in->res] = in;
      }
    }
  }

  /* 1. Mark pointers that are directly written or escape to calls/non-projection ops.
   *    For a `MOP_Slot`, `put`/`store`/`take` on args[0] are tracked separately. */
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      const bool read_or_proj = in->op == MOP_Load || in->op == MOP_PtrField;
      const bool slot_op = in->op == MOP_Put || in->op == MOP_Store || in->op == MOP_Take;
      for (uint32_t a = 0; a < in->nargs; a++) {
        const MirValue v = in->args[a];
        if (a == 0 && read_or_proj) {
          continue;
        }
        if (a == 0 && slot_op && defs[v] != NULL && defs[v]->op == MOP_Slot) {
          continue;
        }
        ptr_mutated[v] = true;
      }
      /* Mark values that escape to a call or `type.set`/`type.fill`. */
      const bool escapes_call = in->op == MOP_Call || in->op == MOP_CallRt || in->op == MOP_CallInd ||
                                in->op == MOP_CallMethod || in->op == MOP_TypeSet || in->op == MOP_TypeFill;
      if (escapes_call) {
        for (uint32_t a = 0; a < in->nargs; a++) {
          box_escaped[in->args[a]] = true;
        }
      }
    }
    ii_mark_non_edge_term(&blk->term, ptr_mutated);
    ii_mark_non_edge_term(&blk->term, box_escaped);
  }

  /* Propagate `ptr_mutated` backwards along block-parameter edges so a pointer passed into an
   * inlined block (`br b29(%data)`) stays unmutated iff the block parameter stays unmutated. */
  const IiIncoming incoming = ii_incoming(arena, f);
  bool prop = true;
  while (prop) {
    prop = false;
    for (uint32_t b = 1; b < f->blocks.len; b++) {
      for (uint32_t j = 0; j < f->blocks.ptr[b].params.len; j++) {
        const MirValue p = f->blocks.ptr[b].params.ptr[j].value;
        const uint32_t row = incoming.base[b] + j;
        for (uint32_t a = incoming.off[row]; a < incoming.off[row + 1]; a++) {
          const MirValue arg = incoming.args[a];
          if (ptr_mutated[p] && !ptr_mutated[arg]) {
            ptr_mutated[arg] = true;
            prop = true;
          }
          if (box_escaped[p] && !box_escaped[arg]) {
            box_escaped[arg] = true;
            prop = true;
          }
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
            if (!box_escaped[in->args[a]]) {
              box_escaped[in->args[a]] = true;
              prop = true;
            }
          }
        }
      }
    }
  }

  /* 2. Check for every `(base_ptr, field_idx)` whether ANY `ptr.field` on `base_ptr` with
   *    `field_idx` is mutated. Stored compactly: we scan `ptr.field`s only when resolving one. */
  MirValue *slot_val = MS_ARENA_NEW_ARRAY(arena, MirValue, nv + 1);
  uint8_t *slot_state = MS_ARENA_NEW_ARRAY(arena, uint8_t, nv + 1);

  /* 3. Fixed-point origin propagation. */
  bool grew = true;
  uint32_t nmut_fields = 0;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *w = &f->blocks.ptr[b].insts.ptr[i];
      if (w->op == MOP_PtrField && w->imm.tag == MI_FIELD && w->res != MIR_NONE && ptr_mutated[w->res]) {
        nmut_fields++;
      }
    }
  }
  const MirInst **mut_fields =
      nmut_fields != 0 ? MS_ARENA_NEW_ARRAY(arena, const MirInst *, nmut_fields) : NULL;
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

  while (grew) {
    grew = false;

    /* Single-origin slots: all `put`/`store` into `s` write the same origin. */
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

    /* Instructions: copies, `type.get`, `load`/`take`, `iface.data`, `ptr.field`. */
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
              (defs[box]->op == MOP_IfaceNew || defs[box]->op == MOP_IfaceBorrow) &&
              defs[box]->nargs == 1) {
            next = origin[defs[box]->args[0]];
          }
        } else if (in->op == MOP_PtrField && in->imm.tag == MI_FIELD && in->imm.c == 0 && in->nargs == 1) {
          const MirValue base = in->args[0];
          if (!ptr_mutated[base] && !ptr_mutated[in->res] && origin[base] != base) {
            const MirInst *src = defs[origin[base]];
            if (src != NULL && src->op == MOP_TypeNew && in->imm.b < src->nargs) {
              /* Verify no other `ptr.field` of the same field on the same base is mutated. */
              bool field_written = false;
              for (uint32_t mi = 0; mi < nmut_fields; mi++) {
                const MirInst *w = mut_fields[mi];
                if (w->imm.b == in->imm.b && (w->args[0] == base || origin[w->args[0]] == origin[base])) {
                  field_written = true;
                  break;
                }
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

    /* Block parameters: single incoming origin (ignoring self-loops). */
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

/* Computes known vtable for each SSA value in `f` (MIR_NONE if unknown).
 * When `seed_vt != MIR_NONE`:
 * - `seed_field == MIR_NONE`: entry param `seed_param_idx` has vtable `seed_vt`.
 * - `seed_field != MIR_NONE`: field `seed_field` of struct entry param `seed_param_idx` has `seed_vt`. */
static uint32_t *ii_known_vtables(MsArena *arena, const MirModule *m, const MirFunc *f,
                                  const IiFields *fields, uint32_t seed_param_idx,
                                  uint32_t seed_field, uint32_t seed_vt) {
  const uint32_t nv = (uint32_t)f->values.len;
  uint32_t *vt = MS_ARENA_NEW_ARRAY(arena, uint32_t, nv + 1);
  __builtin_memset(vt, 0xff, sizeof(uint32_t) * (nv + 1));

  const MirValue *origin = opt_inline_origin(arena, m, f);
  const MirInst **defs = MS_ARENA_NEW_ARRAY(arena, const MirInst *, nv + 1);
  const bool *non_load = ii_non_load_uses(arena, f);

  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->res != MIR_NONE) {
        defs[in->res] = in;
      }
    }
  }

  MirValue seed_param_val = MIR_NONE;
  if (seed_vt != MIR_NONE && f->blocks.len > 0 && seed_param_idx < f->blocks.ptr[0].params.len) {
    seed_param_val = f->blocks.ptr[0].params.ptr[seed_param_idx].value;
    if (seed_field == MIR_NONE) {
      vt[seed_param_val] = seed_vt;
    }
  }

  /* Seed from `origin`: any value whose origin is `iface.new`/`iface.borrow` or `seed_param_val`. */
  for (uint32_t v = 0; v < nv; v++) {
    const MirValue o = origin[v];
    if (seed_param_val != MIR_NONE && seed_field == MIR_NONE && o == seed_param_val) {
      vt[v] = seed_vt;
    } else if (defs[o] != NULL && (defs[o]->op == MOP_IfaceNew || defs[o]->op == MOP_IfaceBorrow) &&
               defs[o]->imm.tag == MI_VTABLE) {
      vt[v] = defs[o]->imm.a;
    }
  }

  /* Seed from wrapper-struct parameter (`seed_param_val`, `seed_field`) and module-constant fields. */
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
          vt[in->res] = ii_fields_get(fields, in->imm.a, in->imm.b);
        }
      } else if (in->op == MOP_Load && in->nargs == 1) {
        const MirInst *p = defs[in->args[0]];
        if (p != NULL && p->op == MOP_PtrField && p->imm.tag == MI_FIELD && p->imm.c == 0) {
          if (seed_param_val != MIR_NONE && seed_field != MIR_NONE && p->imm.b == seed_field &&
              !non_load[p->res] && origin[p->args[0]] == seed_param_val) {
            vt[in->res] = seed_vt;
          } else if (fields != NULL) {
            vt[in->res] = ii_fields_get(fields, p->imm.a, p->imm.b);
          }
        }
      }
    }
  }

  /* Propagate through copies, block params, and origin aliases. */
  const IiIncoming incoming = ii_incoming(arena, f);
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
        if (vt[p] == MIR_NONE && ii_param_vt(&incoming, incoming.base[b] + j, p, vt, &v)) {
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
                           uint32_t seed_field, uint32_t seed_vt) {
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
  const uint32_t *vt = ii_known_vtables(&arena, m, f, fields, seed_param, seed_field, seed_vt);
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
    changed |= ii_devirt_func(m, fi, &fields, MIR_NONE, MIR_NONE, MIR_NONE);
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- specialising callees taking known-vtable interface arguments (direct or wrapped) ---- */

typedef struct IiMade {
  uint32_t *callee, *vt, *param, *field, *copy;
  uint32_t n, cap;
} IiMade;

static uint32_t ii_made_find(const IiMade *t, uint32_t callee, uint32_t vt, uint32_t param,
                             uint32_t field) {
  for (uint32_t i = 0; i < t->n; i++) {
    if (t->callee[i] == callee && t->vt[i] == vt && t->param[i] == param && t->field[i] == field) {
      return t->copy[i];
    }
  }
  return MIR_NONE;
}

static void ii_made_add(MsArena *arena, IiMade *t, uint32_t callee, uint32_t vt, uint32_t param,
                        uint32_t field, uint32_t copy) {
  if (t->n == t->cap) {
    const uint32_t cap = t->cap == 0 ? 16 : t->cap * 2;
    uint32_t **cols[5] = {&t->callee, &t->vt, &t->param, &t->field, &t->copy};
    for (uint32_t k = 0; k < 5; k++) {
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
  t->field[t->n] = field;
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

/* Whether `f` (function `fi`) calls one of the `candidate` callees directly. */
static bool ii_calls_candidate(const MirFunc *f, uint32_t fi, const bool *candidate, uint32_t count) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *call = &f->blocks.ptr[b].insts.ptr[i];
      if (call->op == MOP_Call && call->imm.tag == MI_FUNC && call->imm.a != fi && call->imm.a < count &&
          candidate[call->imm.a]) {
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
  /* The callees a copy could be made of, so a caller that calls none skips the value analysis below. */
  bool *candidate = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)orig_count + 1);
  for (uint32_t ci = 0; ci < orig_count; ci++) {
    const MirFunc *callee = &m->funcs.ptr[ci];
    candidate[ci] = !cyc[ci] && callee->kind == MFK_NORMAL && callee->blocks.len != 0 &&
                    callee->inline_hint != MINL_NEVER && ii_has_call_method(callee) &&
                    mir_inst_count(callee) <= OPT_INLINE_SPECIALIZE_MAX_SIZE;
  }

  for (uint32_t fi = 0; fi < orig_count; fi++) {
    if (!ii_calls_candidate(&m->funcs.ptr[fi], fi, candidate, orig_count)) {
      continue;
    }
    const MirFunc *caller = &m->funcs.ptr[fi];
    const uint32_t *vt = ii_known_vtables(&arena, m, caller, &fields, MIR_NONE, MIR_NONE, MIR_NONE);
    const MirValue *origin = opt_inline_origin(&arena, m, caller);
    const MirInst **defs = MS_ARENA_NEW_ARRAY(&arena, const MirInst *, caller->values.len + 1);
    for (uint32_t b = 0; b < caller->blocks.len; b++) {
      for (uint32_t i = 0; i < caller->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &caller->blocks.ptr[b].insts.ptr[i];
        if (in->res != MIR_NONE) {
          defs[in->res] = in;
        }
      }
    }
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
            picked_field = MIR_NONE;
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
            ii_made_add(&arena, &made, ci, picked_vt, picked_param, picked_field, ci);
            continue;
          }
          spent += size;
          ii_made_add(&arena, &made, ci, picked_vt, picked_param, picked_field, copy_id);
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
