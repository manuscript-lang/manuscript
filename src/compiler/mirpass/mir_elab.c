/* compiler/mirpass/mir_elab.c: drop elaboration (move-state tracking, dataflow fixpoint, scope markers, and driver). */
#include "compiler/mirpass/pass_internal.h"
#include <stdio.h>

#include "base/alloc.h"
#include "base/env.h"
#include "base/fatal.h"
#include "base/parallel.h"
#include "base/sort.h"

/* ---- persistent dense maps (PosMap) ---- */

enum { PS_BRANCH_BITS = 4, PM_FAN = 16 };
struct PMapNode {
  bool leaf;
  uint16_t has;
  union { uint64_t val[PM_FAN]; const PMapNode *kids[PM_FAN]; } u;
};

static uint32_t pm_slot(uint32_t k, uint32_t height) { return (k >> (PS_BRANCH_BITS * height)) & (PM_FAN - 1); }
static uint64_t pm_capacity(uint32_t height) { return UINT64_C(1) << (PS_BRANCH_BITS * (height + 1)); }
static PMapNode *pm_new(MsArena *a, const PMapNode *like) {
  PMapNode *n = MS_ARENA_NEW(a, PMapNode);
  if (like != NULL) *n = *like;
  return n;
}

bool posmap_get(const PosMap *m, uint32_t k, uint64_t *out) {
  if ((uint64_t)k >= pm_capacity(m->height)) return false;
  const PMapNode *node = m->root;
  for (uint32_t height = m->height; node != NULL;) {
    if (node->leaf) {
      const uint32_t i = pm_slot(k, 0);
      if ((node->has & (1u << i)) == 0) return false;
      *out = node->u.val[i];
      return true;
    }
    node = node->u.kids[pm_slot(k, height--)];
  }
  return false;
}

static const PMapNode *pm_insert_in(MsArena *a, const PMapNode *node, uint32_t height, uint32_t k, uint64_t v, bool *grew) {
  PMapNode *out = pm_new(a, node);
  if (height == 0) {
    const uint32_t i = pm_slot(k, 0);
    const uint16_t bit = (uint16_t)(1u << i);
    out->leaf = true; *grew = (out->has & bit) == 0; out->has |= bit; out->u.val[i] = v;
    return out;
  }
  const uint32_t i = pm_slot(k, height);
  out->u.kids[i] = pm_insert_in(a, out->u.kids[i], height - 1, k, v, grew);
  return out;
}

void posmap_insert(MsArena *a, PosMap *m, uint32_t k, uint64_t v) {
  while ((uint64_t)k >= pm_capacity(m->height)) {
    if (m->root != NULL) { PMapNode *up = pm_new(a, NULL); up->u.kids[0] = m->root; m->root = up; }
    m->height++;
  }
  bool grew = false;
  m->root = pm_insert_in(a, m->root, m->height, k, v, &grew);
  m->len += grew ? 1u : 0u;
}

static const PMapNode *pm_remove_in(MsArena *a, const PMapNode *node, uint32_t height, uint32_t k, bool *gone) {
  if (node->leaf) {
    const uint32_t i = pm_slot(k, 0);
    const uint16_t bit = (uint16_t)(1u << i);
    if ((node->has & bit) == 0) return node;
    *gone = true;
    if (node->has == bit) return NULL;
    PMapNode *out = pm_new(a, node);
    out->has &= (uint16_t)~bit; out->u.val[i] = 0;
    return out;
  }
  const uint32_t i = pm_slot(k, height);
  const PMapNode *child = node->u.kids[i];
  if (child == NULL) return node;
  const PMapNode *next = pm_remove_in(a, child, height - 1, k, gone);
  if (!*gone) return node;
  PMapNode *out = pm_new(a, node);
  out->u.kids[i] = next;
  for (uint32_t p = 0; p < PM_FAN; p++) if (out->u.kids[p] != NULL) return out;
  return NULL;
}

bool posmap_remove(MsArena *a, PosMap *m, uint32_t k) {
  if (m->root == NULL || (uint64_t)k >= pm_capacity(m->height)) return false;
  bool gone = false;
  const PMapNode *next = pm_remove_in(a, m->root, m->height, k, &gone);
  if (gone) { m->root = next; m->len--; }
  return gone;
}

static void pm_walk(const PMapNode *node, uint64_t *out, uint32_t *n) {
  if (node->leaf) {
    for (uint16_t bits = node->has; bits != 0; bits &= (uint16_t)(bits - 1)) out[(*n)++] = node->u.val[(uint32_t)__builtin_ctz(bits)];
    return;
  }
  for (uint32_t i = 0; i < PM_FAN; i++) if (node->u.kids[i] != NULL) pm_walk(node->u.kids[i], out, n);
}

uint32_t posmap_values_into(const PosMap *m, uint64_t *out) {
  uint32_t n = 0;
  if (m->root != NULL) pm_walk(m->root, out, &n);
  return n;
}

uint64_t *posmap_values(MsArena *a, const PosMap *m) {
  uint64_t *out = MS_ARENA_NEW_ARRAY(a, uint64_t, (size_t)m->len + 1);
  (void)posmap_values_into(m, out);
  return out;
}

static bool pm_same(const PMapNode *x, const PMapNode *y) {
  if (x == y) return true;
  if (x == NULL || y == NULL || x->leaf != y->leaf) return false;
  if (x->leaf) {
    if (x->has != y->has) return false;
    for (uint16_t bits = x->has; bits != 0; bits &= (uint16_t)(bits - 1)) {
      const uint32_t i = (uint32_t)__builtin_ctz(bits);
      if (x->u.val[i] != y->u.val[i]) return false;
    }
    return true;
  }
  for (uint32_t i = 0; i < PM_FAN; i++) if (!pm_same(x->u.kids[i], y->u.kids[i])) return false;
  return true;
}

bool posmap_same_values(const PosMap *x, const PosMap *y) {
  if (x->len != y->len) return false;
  if (x->len == 0 || (x->root == NULL ? y->root == NULL : (y->root != NULL && x->height == y->height && pm_same(x->root, y->root)))) return true;
  uint64_t stack_a[64], stack_b[64];
  const bool heap = x->len > MS_COUNT_OF(stack_a);
  uint64_t *a = heap ? ms_alloc((size_t)x->len * sizeof *a) : stack_a;
  uint64_t *b = heap ? ms_alloc((size_t)y->len * sizeof *b) : stack_b;
  uint32_t na = 0, nb = 0;
  pm_walk(x->root, a, &na); pm_walk(y->root, b, &nb);
  bool same = na == nb;
  for (uint32_t i = 0; i < na && same; i++) same = a[i] == b[i];
  if (heap) { ms_free(a); ms_free(b); }
  return same;
}

/* ---- move states and transfer ---- */

bool el_is_part(ElSt state) { return state >= EL_PLAIN_KINDS; }
const ElPart *el_part_of(const ElCx *cx, ElSt state) { return &cx->parts[state - EL_PLAIN_KINDS]; }
bool el_tagged(const ElCx *cx, MirValue value) { return value < cx->nvalues0 && cx->tag_scope[value] >= 0; }
bool el_is_slot_owner(const ElCx *cx, MirValue value) {
  return mir_value_ty(cx->f, value) == MIR_PTR && el_tagged(cx, value) && cx->tag_kind[value] >= 2;
}
static uint64_t el_pack(MirValue value, ElSt kind) { return (uint64_t)value << 32 | kind; }

static ElSt el_part(ElCx *cx, uint32_t alt, uint32_t cs, uint32_t mask) {
  for (uint32_t i = 0; i < cx->nparts; i++) {
    const ElPart *p = &cx->parts[i];
    if (p->alt == alt && p->cs == cs && p->mask == mask) return EL_PLAIN_KINDS + i;
  }
  if (cx->nparts == cx->cparts) {
    const uint32_t cap = cx->cparts != 0 ? cx->cparts * 2 : 8;
    ElPart *grown = MS_ARENA_NEW_ARRAY(cx->ma, ElPart, cap);
    if (cx->nparts > 0) __builtin_memcpy(grown, cx->parts, sizeof(ElPart) * cx->nparts);
    cx->parts = grown;
    cx->cparts = cap;
  }
  cx->parts[cx->nparts] = (ElPart){alt, cs, mask};
  return EL_PLAIN_KINDS + cx->nparts++;
}

void el_push(ElCx *cx, ElState *state, MirValue value, ElSt kind) {
  if (kind == EL_LIVE && el_tagged(cx, value) && cx->tag_kind[value] == 0 && !state->tainted) {
    ElNode *node = MS_ARENA_NEW(cx->ma, ElNode);
    *node = (ElNode){.v = value, .scope = cx->tag_scope[value], .next = state->tip, .block = MIR_NONE};
    node->uniform = state->tip == NULL || (state->tip->uniform && state->tip->scope == node->scope);
    state->tip = node;
  } else {
    state->tainted = true;
  }
  posmap_insert(cx->ma, &state->at, value, state->next);
  posmap_insert(cx->ma, &state->seq, state->next, el_pack(value, kind));
  state->next++;
}

bool el_lookup(const ElState *state, MirValue value, uint32_t *position, ElSt *kind) {
  uint64_t pos = 0, entry = 0;
  if (!posmap_get(&state->at, value, &pos)) return false;
  if (kind != NULL) {
    if (!posmap_get(&state->seq, (uint32_t)pos, &entry)) return false;
    *kind = (ElSt)entry;
  }
  if (position != NULL) *position = (uint32_t)pos;
  return true;
}

static void el_set(ElCx *cx, ElState *state, MirValue value, ElSt kind) {
  uint32_t pos = 0;
  ElSt old = 0;
  if (!el_lookup(state, value, &pos, &old) || old == kind) return;
  state->tainted = true;
  posmap_insert(cx->ma, &state->seq, pos, el_pack(value, kind));
}

void el_remove(ElCx *cx, ElState *state, MirValue value) {
  uint32_t pos = 0;
  if (!el_lookup(state, value, &pos, NULL)) return;
  if (!state->tainted && state->tip != NULL && state->tip->v == value) {
    state->tip = (ElNode *)(uintptr_t)state->tip->next;
  } else {
    state->tainted = true;
  }
  (void)posmap_remove(cx->ma, &state->at, value);
  (void)posmap_remove(cx->ma, &state->seq, pos);
}

ElOwner *el_owners(ElCx *cx, const ElState *state, uint32_t *count) {
  const uint64_t *entries = posmap_values(cx->ma, &state->seq);
  ElOwner *out = MS_ARENA_NEW_ARRAY(cx->ma, ElOwner, (size_t)state->seq.len + 1);
  for (uint32_t i = 0; i < state->seq.len; i++) out[i] = (ElOwner){i, (MirValue)(entries[i] >> 32), (ElSt)entries[i]};
  *count = state->seq.len;
  return out;
}

int64_t el_owner_by_position(uint8_t *env, const uint8_t *x, const uint8_t *y) {
  ElOwner a, b;
  __builtin_memcpy(&a, x, sizeof a);
  __builtin_memcpy(&b, y, sizeof b);
  const int64_t diff = (int64_t)a.pos - (int64_t)b.pos;
  return env != NULL ? -diff : diff;
}

static void finish_owner(ElCx *cx, ElState *state, MirValue value) {
  if ((el_tagged(cx, value) && cx->tag_kind[value] >= 2) || el_vflag(cx, value, EL_F_DISOWN_MOVE | EL_F_REOWNED)) {
    el_set(cx, state, value, EL_MOVED);
  } else {
    el_remove(cx, state, value);
  }
}

static bool el_consume_value(ElCx *cx, ElState *state, MirValue value) {
  ElSt kind = 0;
  if (!el_get(state, value, &kind)) return true;
  if (kind == EL_LIVE) { finish_owner(cx, state, value); return true; }
  if (kind == EL_MOVED) return el_vflag(cx, value, EL_F_DISOWN_MOVE) || el_fail(cx, "%%%u is consumed after it was moved", value);
  if (kind == EL_MAYBE || kind == EL_CLOSED_OR_MOVED) return el_fail(cx, "%%%u is consumed but moved on some path", value);
  if (el_is_part(kind)) return el_fail(cx, "%%%u is consumed after a partial move", value);
  return el_fail(cx, "%%%u is consumed after the program closed it", value);
}

static const char *kind_name(ElSt kind) {
  static const char *const names[] = {"Live", "Moved", "Maybe", "Closed", "MaybeClosed", "ClosedOrMoved"};
  return kind < EL_PLAIN_KINDS ? names[kind] : "Part";
}

static bool apply_disown(ElCx *cx, ElState *state, MirValue value) {
  ElSt kind = 0;
  if (el_is_slot_owner(cx, value)) {
    if (!el_get(state, value, &kind) || kind == EL_MOVED) return true;
    if (kind == EL_LIVE || kind == EL_CLOSED) { el_set(cx, state, value, EL_MOVED); return true; }
    return el_fail(cx, "slot owner %%%u moved out of in an unsupported state %s", value, kind_name(kind));
  }
  if (el_vflag(cx, value, EL_F_DISOWN_MOVE) && el_get(state, value, &kind) && kind == EL_LIVE) el_set(cx, state, value, EL_MOVED);
  else el_remove(cx, state, value);
  return true;
}

static bool apply_unpin(ElCx *cx, ElState *state, MirValue value) {
  ElSt kind = 0;
  if (el_vflag(cx, value, EL_F_PARAM_OWNED | EL_F_UNPIN_LIVE) && el_get(state, value, &kind) && kind == EL_LIVE) return true;
  return apply_disown(cx, state, value);
}

static bool apply_mark(ElCx *cx, ElState *state, const MirInst *inst) {
  const MirValue value = inst->args[0];
  const bool refill = inst->imm.tag == MI_INT && (inst->imm.i == MSM_REFILL || inst->imm.i == MSM_LEND);
  const ElSt next = inst->imm.tag == MI_INT && inst->imm.i == MSM_CLOSE ? EL_CLOSED : EL_LIVE;
  ElSt kind = 0;
  if (!el_get(state, value, &kind)) return true;
  if (kind == EL_LIVE || kind == EL_CLOSED || kind == EL_MAYBE_CLOSED) { el_set(cx, state, value, next); return true; }
  if (refill && (kind == EL_MOVED || kind == EL_MAYBE || kind == EL_CLOSED_OR_MOVED)) { el_set(cx, state, value, EL_LIVE); return true; }
  return el_fail(cx, "slot owner %%%u closed by hand after a move", value);
}

static bool apply_take(ElCx *cx, ElState *state, const MirInst *inst) {
  ElSt current = 0;
  if (inst->op != MOP_AltTake) return true;
  const MirValue value = inst->args[0];
  if (!el_get(state, value, &current) || !el_tagged(cx, value)) return true;
  const uint32_t alt = inst->imm.a, cs = inst->imm.b, bit = 1u << inst->imm.c;
  ElSt next = EL_MOVED;
  if (current == EL_LIVE) next = el_part(cx, alt, cs, bit);
  else if (el_is_part(current) && el_part_of(cx, current)->alt == alt && el_part_of(cx, current)->cs == cs) {
    next = el_part(cx, alt, cs, el_part_of(cx, current)->mask | bit);
  } else if (!(current == EL_MOVED && el_vflag(cx, value, EL_F_DISOWN_MOVE))) {
    return el_fail(cx, "alt.take on %%%u in an unsupported state", value);
  }
  el_set(cx, state, value, next);
  return true;
}

static bool consume_args(ElCx *cx, ElState *state, const MirInst *inst) {
  if (inst->nargs == 0) return true;
  MirMode stack_modes[16];
  MirMode *modes = inst->nargs <= 16 ? stack_modes : MS_ARENA_NEW_ARRAY(cx->ma, MirMode, inst->nargs);
  mir_arg_modes(cx->m, cx->f, inst, modes);
  for (uint32_t i = 0; i < inst->nargs; i++) {
    const MirValue arg = inst->args[i];
    if (modes[i] == MM_MOVE && mir_needs_drop(cx->m, mir_value_ty(cx->f, arg)) && !el_consume_value(cx, state, arg)) return false;
  }
  return true;
}

static void apply_scope_end(ElCx *cx, ElState *state, const MirInst *inst) {
  const uint32_t scope = inst->imm.a;
  if (scope >= cx->nscopes || state->seq.len == 0) return;
  if (!state->tainted && state->tip != NULL && state->tip->uniform && state->tip->scope == (int64_t)scope) {
    *state = (ElState){.next = state->next};
    return;
  }
  if (state->seq.len < cx->owners[scope].len) {
    uint64_t stack[64], *entries = NULL;
    const uint32_t nentries = el_seq_entries(cx, state, stack, MS_COUNT_OF(stack), &entries);
    for (uint32_t i = nentries; i-- > 0;) {
      const MirValue v = (MirValue)(entries[i] >> 32);
      if (el_tagged(cx, v) && cx->tag_scope[v] == (int64_t)scope) el_remove(cx, state, v);
    }
    return;
  }
  for (size_t i = cx->owners[scope].len; i-- > 0;) el_remove(cx, state, cx->owners[scope].ptr[i]);
}

bool el_apply(ElCx *cx, ElState *state, const MirInst *inst) {
  ElSt kind = 0;
  switch ((MirOp)inst->op) {
  case MOP_ScopeMark:
    if (mir_is_scope_mark(inst, MSM_DISOWN)) return apply_disown(cx, state, inst->args[0]);
    if (mir_is_scope_mark(inst, MSM_UNPIN)) return apply_unpin(cx, state, inst->args[0]);
    return apply_mark(cx, state, inst);
  case MOP_Scope: {
    if (mir_is_scope_op(inst, MSO_END)) { apply_scope_end(cx, state, inst); return true; }
    if (!mir_is_scope_op(inst, MSO_OWN)) break;
    const MirValue value = inst->args[0];
    if (!el_get(state, value, &kind)) el_push(cx, state, value, EL_LIVE);
    else if (kind == EL_MOVED && (el_is_slot_owner(cx, value) || el_vflag(cx, value, EL_F_DISOWN_MOVE))) el_set(cx, state, value, EL_LIVE);
    return true;
  }
  default: break;
  }
  if (mir_release_alt(inst) && el_get(state, inst->args[0], &kind) && el_is_part(kind)) {
    finish_owner(cx, state, inst->args[0]);
    return true;
  }
  MirMode result = MM_BORROW;
  if (!consume_args(cx, state, inst) || !apply_take(cx, state, inst)) {
    (void)ms_strbuild_printf(cx->error, " (by op %u)", (unsigned)inst->op);
    return false;
  }
  if (mir_result_mode(cx->m, cx->f, inst, &result) && result == MM_MOVE && inst->res != MIR_NONE) el_push(cx, state, inst->res, EL_LIVE);
  return true;
}

MirValue *el_own_params(const ElCx *cx, uint32_t block, uint32_t *count) {
  const MirBlockData *data = &cx->f->blocks.ptr[block];
  MirValue *list = MS_ARENA_NEW_ARRAY(cx->ma, MirValue, data->params.len + 1);
  uint32_t found = 0;
  for (size_t i = 0; i < data->params.len; i++) {
    const MirBlockParam *p = &data->params.ptr[i];
    if (p->mode == MM_MOVE && mir_needs_drop(cx->m, mir_value_ty(cx->f, p->value))) list[found++] = p->value;
  }
  *count = found;
  return list;
}

static bool held_or_closed(ElSt k) { return k == EL_LIVE || k == EL_CLOSED || k == EL_MAYBE_CLOSED; }
static bool hand_closed(ElSt k) { return k == EL_CLOSED || k == EL_MAYBE_CLOSED || k == EL_CLOSED_OR_MOVED; }

static bool el_merge(ElCx *cx, const ElState *old, const ElState *next, ElState *out) {
  if (posmap_same_values(&old->seq, &next->seq)) { *out = *old; return true; }
  *out = (ElState){0};
  uint32_t count = 0;
  const ElOwner *mine = el_owners(cx, old, &count);
  for (uint32_t i = 0; i < count; i++) {
    ElSt other = EL_LIVE, joined = EL_LIVE;
    if (!el_get(next, mine[i].v, &other)) {
      if (mine[i].st == EL_LIVE || mine[i].st == EL_MAYBE) el_push(cx, out, mine[i].v, EL_MAYBE);
    } else {
      const ElSt a = mine[i].st, b = other;
      if (a == b) joined = a;
      else if (held_or_closed(a) && held_or_closed(b)) joined = EL_MAYBE_CLOSED;
      else if (el_is_part(a) || el_is_part(b)) return el_fail(cx, "%%%u is partially moved on only some paths", mine[i].v);
      else joined = (hand_closed(a) || hand_closed(b)) ? EL_CLOSED_OR_MOVED : EL_MAYBE;
      el_push(cx, out, mine[i].v, joined);
    }
  }
  const ElOwner *theirs = el_owners(cx, next, &count);
  for (uint32_t i = 0; i < count; i++) {
    ElSt seen = 0;
    if (!el_get(old, theirs[i].v, &seen) && (theirs[i].st == EL_LIVE || theirs[i].st == EL_MAYBE)) {
      el_push(cx, out, theirs[i].v, EL_MAYBE);
    }
  }
  return true;
}

static bool el_edge_state(ElCx *cx, const ElState *state, const MirTarget *target, ElState *out) {
  const MirBlockData *dest = &cx->f->blocks.ptr[target->block];
  *out = *state;
  const size_t count = target->nargs < dest->params.len ? target->nargs : dest->params.len;
  for (size_t i = 0; i < count; i++) {
    const MirValue arg = target->args[i];
    if (dest->params.ptr[i].mode != MM_MOVE || !mir_needs_drop(cx->m, mir_value_ty(cx->f, arg))) continue;
    ElSt kind = 0;
    if (el_get(out, arg, &kind) && kind == EL_MOVED && !el_vflag(cx, arg, EL_F_DISOWN_MOVE)) {
      el_set(cx, out, dest->params.ptr[i].value, EL_MOVED);
      continue;
    }
    if (!el_consume_value(cx, out, arg)) {
      (void)ms_strbuild_printf(cx->error, " (on the edge to b%u arg %zu)", (unsigned)target->block, i);
      return false;
    }
  }
  return true;
}

static bool walk_block(ElCx *cx, uint32_t block, ElState *state) {
  uint32_t nparams = 0;
  const MirValue *params = el_own_params(cx, block, &nparams);
  for (uint32_t i = 0; i < nparams; i++) {
    ElSt kind = 0;
    if (!el_get(state, params[i], &kind)) el_push(cx, state, params[i], EL_LIVE);
  }
  const MirBlockData *data = &cx->f->blocks.ptr[block];
  size_t last_end = data->insts.len;
  for (size_t i = data->insts.len; i-- > 0 && last_end == data->insts.len;) {
    last_end = mir_is_scope_op(&data->insts.ptr[i], MSO_END) ? i : last_end;
  }
  const bool leaves = data->term.kind == MT_RET &&
                      (data->term.value == MIR_NONE || !mir_needs_drop(cx->m, mir_value_ty(cx->f, data->term.value)));
  for (size_t i = 0; i < data->insts.len; i++) {
    if (!(leaves && i == last_end) && !el_apply(cx, state, &data->insts.ptr[i])) return false;
  }
  return data->term.kind != MT_RET || data->term.value == MIR_NONE || el_consume_value(cx, state, data->term.value);
}

static bool el_analyze(ElCx *cx, const MirBlock *order, uint32_t norder, ElState *entry, bool *has) {
  const size_t nblocks = cx->f->blocks.len;
  bool *dirty = MS_ARENA_NEW_ARRAY(cx->ma, bool, nblocks + 1);
  __builtin_memset(has, 0, nblocks + 1);
  entry[0] = (ElState){0};
  has[0] = dirty[0] = true;
  for (uint64_t round = 0; round <= 4 * (uint64_t)nblocks + 4; round++) {
    bool changed = false;
    for (uint32_t k = 0; k < norder; k++) {
      const MirBlock block = order[k];
      if (!dirty[block]) continue;
      dirty[block] = false;
      ElState state = entry[block];
      if (!has[block]) continue;
      if (!walk_block(cx, block, &state)) return false;
      const MirTerm *term = &cx->f->blocks.ptr[block].term;
      for (uint32_t i = 0; i < mir_term_ntargets(term); i++) {
        const MirTarget *target = mir_term_target_const(term, i);
        ElState next = {0}, merged = {0};
        if (!el_edge_state(cx, &state, target, &next)) return false;
        const bool seen = has[target->block];
        merged = next;
        if (seen && !el_merge(cx, &entry[target->block], &next, &merged)) return false;
        if (!seen || !posmap_same_values(&entry[target->block].seq, &merged.seq)) {
          entry[target->block] = merged;
          has[target->block] = dirty[target->block] = changed = true;
        }
      }
    }
    if (!changed) return true;
  }
  return el_fail(cx, "the move state did not reach a fixpoint");
}

/* ---- implicit owners & scope tags ---- */

static MirBits named_values(MsArena *ma, const MirFunc *func) {
  MirBits named = mir_bits_new(ma, (uint32_t)func->values.len + 1);
  uint32_t *here = MS_ARENA_NEW_ARRAY(ma, uint32_t, (size_t)func->values.len + 1);
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    const uint32_t stamp = (uint32_t)b + 1;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *inst = &insts->ptr[i];
      const bool marker = mir_is_scope_op(inst, MSO_OWN) || (inst->op == MOP_ScopeMark && !mir_is_scope_mark(inst, MSM_DISOWN)) ||
                          inst->op == MOP_AltView || inst->op == MOP_AltPlain;
      for (uint32_t a = 0; a < inst->nargs; a++) {
        if (mir_is_scope_mark(inst, MSM_DISOWN)) here[inst->args[a]] = stamp;
        if (marker || (inst->op == MOP_Put && here[inst->args[a]] != stamp)) mir_bits_set(&named, inst->args[a]);
      }
    }
    const MirTerm *term = &func->blocks.ptr[b].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirTarget *edge = mir_term_target_const(term, t);
      for (uint32_t a = 0; a < edge->nargs; a++) if (here[edge->args[a]] != stamp) mir_bits_set(&named, edge->args[a]);
    }
    if (term->value != MIR_NONE && term->kind == MT_RET && here[term->value] != stamp) mir_bits_set(&named, term->value);
  }
  return named;
}

static void own_implicit(const ElCx *cx, MirModule *module, MirFunc *func, const MirBlock *order, uint32_t norder,
                         const MirPreds *preds) {
  if (cx->nscopes == 0) return;
  MirBits named = named_values(cx->ma, func);
  int64_t *exit_scope = MS_ARENA_NEW_ARRAY(cx->ma, int64_t, func->blocks.len + 1);
  bool *seen = MS_ARENA_NEW_ARRAY(cx->ma, bool, func->blocks.len + 1);
  for (uint32_t k = 0; k < norder; k++) {
    const MirBlock b = order[k];
    int64_t current = -1;
    for (uint32_t p = 0; b != 0 && p < mir_preds_count(preds, b); p++) {
      const MirBlock from = mir_pred(preds, b, p);
      if (seen[from]) { current = exit_scope[from]; break; }
    }
    MirInstList old = func->blocks.ptr[b].insts, fresh = {0};
    for (size_t i = 0; i < old.len; i++) {
      const MirInst inst = old.ptr[i];
      mir_inst_list_push(&fresh, inst);
      if (mir_is_scope_op(&inst, MSO_BEGIN)) current = (int64_t)inst.imm.a;
      else if (mir_is_scope_op(&inst, MSO_END)) current = el_parent_scope(cx, (int64_t)inst.imm.a);
      MirMode mode = MM_BORROW;
      if (current < 0 || inst.res == MIR_NONE || mir_bits_test(&named, inst.res) ||
          !mir_needs_drop(module, mir_value_ty(func, inst.res)) || !mir_result_mode(module, func, &old.ptr[i], &mode) ||
          mode != MM_MOVE) continue;
      const MirValue arg = inst.res;
      mir_inst_list_push(&fresh, mir_inst(MOP_Scope, (MirImm){.tag = MI_SCOPE, .i = MSO_OWN, .a = (uint32_t)current, .b = 0},
                                          MIR_NONE, inst.loc, mir_args_copy(module, &arg, 1), 1));
    }
    mir_block_set_insts(&func->blocks.ptr[b], &fresh);
    exit_scope[b] = current;
    seen[b] = true;
  }
}

static void list_remove(MirIdList *list, MirValue value) {
  size_t kept = 0;
  for (size_t i = 0; i < list->len; i++) if (list->ptr[i] != value) list->ptr[kept++] = list->ptr[i];
  mir_idlist_truncate(list, kept);
}

static void read_scopes(ElCx *cx, const MirFunc *func) {
  uint32_t top = 0;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *in = &insts->ptr[i];
      if ((mir_is_scope_op(in, MSO_BEGIN) || mir_is_scope_op(in, MSO_OWN) || mir_is_scope_op(in, MSO_END)) && in->imm.a + 1 > top) {
        top = in->imm.a + 1;
      }
    }
  }
  cx->nscopes = top;
  cx->owners = MS_ARENA_NEW_ARRAY(cx->ma, MirIdList, (size_t)top + 1);
  cx->parent = MS_ARENA_NEW_ARRAY_UNINIT(cx->ma, int64_t, (size_t)top + 1);
  __builtin_memset(cx->parent, 0xFF, ((size_t)top + 1) * sizeof *cx->parent);
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      if (mir_is_scope_op(&insts->ptr[i], MSO_BEGIN)) cx->parent[insts->ptr[i].imm.a] = (int64_t)insts->ptr[i].imm.b - 1;
    }
  }
}

static bool is_ancestor(const ElCx *cx, int64_t outer, int64_t inner) {
  for (int64_t cur = el_parent_scope(cx, inner); cur >= 0; cur = el_parent_scope(cx, cur)) {
    if (cur == outer) return true;
  }
  return false;
}

static const MirBlock *ensure_def_blocks(ElCx *cx, const MirBlock **def_blocks) {
  if (*def_blocks != NULL) return *def_blocks;
  const MirFunc *func = cx->f;
  MirBlock *defs = MS_ARENA_NEW_ARRAY(cx->ma, MirBlock, func->values.len + 1);
  __builtin_memset(defs, 0xFF, (func->values.len + 1) * sizeof *defs);
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *block = &func->blocks.ptr[b];
    for (size_t i = 0; i < block->params.len; i++) defs[block->params.ptr[i].value] = (MirBlock)b;
    for (size_t i = 0; i < block->insts.len; i++) if (block->insts.ptr[i].res != MIR_NONE) defs[block->insts.ptr[i].res] = (MirBlock)b;
  }
  *def_blocks = defs;
  return defs;
}

static bool defined_before_every_end(ElCx *cx, const MirBlock *order, uint32_t norder, const MirPreds *preds,
                                     const MirBlock **idom, const MirBlock **def_blocks, MirValue value, int64_t scope) {
  const MirFunc *func = cx->f;
  const MirBlock *defs = ensure_def_blocks(cx, def_blocks);
  const MirBlock def = value < func->values.len ? defs[value] : MIR_NONE;
  if (def == MIR_NONE) return true;
  if (*idom == NULL) *idom = mir_dominators(cx->ma, cx->f, order, norder, preds);
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      if (mir_is_scope_op(&insts->ptr[i], MSO_END) && (int64_t)insts->ptr[i].imm.a == scope) {
        if (!mir_dominates(*idom, def, (MirBlock)b)) return false;
        break;
      }
    }
  }
  return true;
}

typedef struct DisownAt { MirBlock block; const struct DisownAt *next; } DisownAt;

static bool disowned_before(ElCx *cx, const MirBlock *order, uint32_t norder, const MirPreds *preds, MirBits *seen,
                            const MirBlock **idom, const DisownAt *const *disowns, MirBlock block, MirValue value) {
  if (disowns[value] == NULL) return false;
  __builtin_memset(seen->words, 0, sizeof(uint64_t) * (((size_t)seen->nbits + 63) / 64));
  MirBlock current = block;
  while (!mir_bits_test(seen, current)) {
    mir_bits_set(seen, current);
    const MirInstList *insts = &cx->f->blocks.ptr[current].insts;
    for (size_t i = 0; i < insts->len; i++) {
      if (mir_is_scope_release(&insts->ptr[i]) &&
          insts->ptr[i].args[0] == value) return true;
    }
    if (mir_preds_count(preds, current) != 1) break;
    current = mir_pred(preds, current, 0);
  }
  if (*idom == NULL) *idom = mir_dominators(cx->ma, cx->f, order, norder, preds);
  for (const DisownAt *at = disowns[value]; at != NULL; at = at->next) {
    if (mir_dominates(*idom, at->block, block)) return true;
  }
  return false;
}

static void el_tags(ElCx *cx, const MirBlock *order, uint32_t norder, const MirPreds *preds) {
  const MirFunc *func = cx->f;
  const size_t nvalues = func->values.len;
  cx->tag_scope = MS_ARENA_NEW_ARRAY(cx->ma, int64_t, nvalues + 1);
  cx->tag_kind = MS_ARENA_NEW_ARRAY(cx->ma, int64_t, nvalues + 1);
  const DisownAt **disowns = MS_ARENA_NEW_ARRAY(cx->ma, const DisownAt *, nvalues + 1);
  __builtin_memset(cx->tag_scope, 0xFF, (nvalues + 1) * sizeof *cx->tag_scope);
  __builtin_memset(cx->tag_kind, 0xFF, (nvalues + 1) * sizeof *cx->tag_kind);
  cx->nvalues0 = (uint32_t)nvalues;
  MirBits disowned = mir_bits_new(cx->ma, (uint32_t)nvalues);
  const MirBlock *idom = NULL, *def_blocks = NULL;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *inst = &insts->ptr[i];
      if (mir_is_scope_release(inst)) {
        mir_bits_set(&disowned, inst->args[0]);
        if (disowns[inst->args[0]] == NULL || disowns[inst->args[0]]->block != (MirBlock)b) {
          DisownAt *entry = MS_ARENA_NEW(cx->ma, DisownAt);
          *entry = (DisownAt){.block = (MirBlock)b, .next = disowns[inst->args[0]]};
          disowns[inst->args[0]] = entry;
        }
      } else if (mir_is_scope_op(inst, MSO_OWN)) {
        const MirValue value = inst->args[0];
        const int64_t scope = inst->imm.a, kind = inst->imm.b;
        if (el_tagged(cx, value)) {
          const int64_t old = cx->tag_scope[value];
          if (old != scope && is_ancestor(cx, old, scope) &&
              (!mir_bits_test(&disowned, value) ||
               defined_before_every_end(cx, order, norder, preds, &idom, &def_blocks, value, old))) continue;
          list_remove(&cx->owners[old], value);
        }
        cx->tag_scope[value] = scope;
        cx->tag_kind[value] = kind;
        mir_idlist_push(&cx->owners[scope], value);
      }
    }
  }
  MirBits seen = mir_bits_new(cx->ma, (uint32_t)func->blocks.len);
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t b = 0; b < func->blocks.len; b++) {
      const MirTerm *term = &func->blocks.ptr[b].term;
      for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
        const MirTarget *target = mir_term_target_const(term, t);
        const MirBlockData *dest = &func->blocks.ptr[target->block];
        for (size_t k = 0; k < target->nargs && k < dest->params.len; k++) {
          const MirBlockParam *param = &dest->params.ptr[k];
          const MirValue arg = target->args[k];
          if (param->mode != MM_MOVE || !el_tagged(cx, arg) ||
              disowned_before(cx, order, norder, preds, &seen, &idom, disowns, (MirBlock)b, arg)) continue;
          const bool fresh = !el_tagged(cx, param->value);
          const int64_t next_scope = cx->tag_scope[arg];
          if (!fresh && cx->tag_scope[param->value] != next_scope) {
            list_remove(&cx->owners[cx->tag_scope[param->value]], param->value);
            mir_idlist_push(&cx->owners[next_scope], param->value);
          }
          cx->tag_scope[param->value] = next_scope;
          cx->tag_kind[param->value] = cx->tag_kind[arg];
          if (fresh) { mir_idlist_push(&cx->owners[next_scope], param->value); changed = true; }
        }
      }
    }
  }
}

static void prune_undominated_drops(ElCx *cx) {
  const MirFunc *func = cx->f;
  const MirBlock *idom = NULL, *def_blocks = NULL;
  for (size_t b = 0; b < func->blocks.len; b++) {
    MirInstList *insts = &((MirBlockData *)(uintptr_t)&func->blocks.ptr[b])->insts;
    size_t kept = 0;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *inst = &insts->ptr[i];
      bool drop = false;
      if (inst->op == MOP_DropIf && inst->nargs == 2) {
        const MirBlock *defs = ensure_def_blocks(cx, &def_blocks);
        const MirBlock def = inst->args[1] < func->values.len ? defs[inst->args[1]] : MIR_NONE;
        if (def != MIR_NONE && def != (MirBlock)b) {
          if (idom == NULL) {
            MirBlock *order = NULL;
            const uint32_t count = mir_rpo(cx->ma, func, &order);
            const MirPreds preds = mir_preds(cx->ma, func);
            idom = mir_dominators(cx->ma, func, order, count, &preds);
          }
          drop = !mir_dominates(idom, def, (MirBlock)b);
        }
      }
      if (!drop) insts->ptr[kept++] = insts->ptr[i];
    }
    insts->len = kept;
  }
}

/* ---- flags & driver ---- */

static uint32_t collect_flags(ElCx *cx, const ElState *entry, const bool *has, uint32_t nblocks, bool *flagged,
                              MirValue *ckeys, MirValue *ckey_owners, uint32_t *nckeys) {
  __builtin_memset(flagged, 0, ((size_t)cx->nvalues0 + 1) * sizeof *flagged);
  if (ckeys != NULL) {
    __builtin_memset(ckeys, 0xFF, ((size_t)cx->nvalues0 + 1) * sizeof *ckeys);
    *nckeys = 0;
  }
  uint32_t nflagged = 0;
  for (uint32_t b = 0; b < nblocks; b++) {
    if (!has[b]) continue;
    uint32_t count = 0;
    const ElOwner *owners = el_owners(cx, &entry[b], &count);
    for (uint32_t i = 0; i < count; i++) {
      const MirValue v = owners[i].v;
      if ((owners[i].st == EL_MAYBE || owners[i].st == EL_CLOSED_OR_MOVED) && !flagged[v]) {
        flagged[v] = true;
        nflagged++;
      }
      if (ckeys != NULL && (owners[i].st == EL_MAYBE_CLOSED || owners[i].st == EL_CLOSED_OR_MOVED) && ckeys[v] == MIR_NONE) {
        ckeys[v] = mir_new_value((MirFunc *)(uintptr_t)cx->f, MIR_BOOL);
        ckey_owners[(*nckeys)++] = v;
      }
    }
  }
  return nflagged;
}

static void add_flag_param(MirFunc *func, uint32_t block, ElFparams *out, MirValue key) {
  const MirValue param = mir_new_value(func, MIR_BOOL);
  mir_block_param_list_push(&func->blocks.ptr[block].params, (MirBlockParam){param, MM_BORROW});
  mir_idlist_push(&out->key, key);
  mir_idlist_push(&out->param, param);
}

static void build_flag_params(ElCx *cx, MirFunc *func, const bool *flagged, const MirValue *ckeys,
                              const MirBlock *order, uint32_t norder, const ElState *entry, const bool *has,
                              ElFparams *out) {
  MirValue *candidates = MS_ARENA_NEW_ARRAY_UNINIT(cx->ma, MirValue, (size_t)cx->nvalues0 + 1);
  uint32_t ncandidates = 0;
  for (uint32_t v = 0; v < cx->nvalues0; v++) {
    if (flagged[v] || ckeys[v] != MIR_NONE) candidates[ncandidates++] = v;
  }
  ElOwner *live = MS_ARENA_NEW_ARRAY(cx->ma, ElOwner, (size_t)ncandidates + 1);
  for (uint32_t k = 0; k < norder; k++) {
    const MirBlock block = order[k];
    if (!has[block]) continue;
    uint32_t found = 0;
    for (uint32_t i = 0; i < ncandidates; i++) {
      ElOwner owner = {0, candidates[i], 0};
      if (el_lookup(&entry[block], owner.v, &owner.pos, &owner.st)) live[found++] = owner;
    }
    if (found > 1) ms_sort((uint8_t *)live, found, sizeof *live, el_owner_by_position, NULL);
    for (uint32_t i = 0; i < found; i++) {
      if (flagged[live[i].v]) add_flag_param(func, block, &out[block], live[i].v);
      if ((live[i].st == EL_MAYBE_CLOSED || live[i].st == EL_CLOSED_OR_MOVED) && ckeys[live[i].v] != MIR_NONE) {
        add_flag_param(func, block, &out[block], ckeys[live[i].v]);
      }
    }
  }
}

static bool block_states(ElCx *cx, const MirBlock *order, uint32_t norder, ElState *entry, bool *has,
                         bool *flagged) {
  cx->vflags = MS_ARENA_NEW_ARRAY(cx->ma, uint8_t, (size_t)cx->nvalues0 + 1);
  bool any_unpinned = false;
  for (size_t b = 0; b < cx->f->blocks.len; b++) {
    uint32_t nparams = 0;
    const MirValue *params = el_own_params(cx, (uint32_t)b, &nparams);
    for (uint32_t i = 0; i < nparams; i++) el_set_vflag(cx, params[i], EL_F_PARAM_OWNED);
    const MirInstList *insts = &cx->f->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *in = &insts->ptr[i];
      if (mir_is_scope_op(in, MSO_OWN)) el_set_vflag(cx, in->args[0], el_vflag(cx, in->args[0], EL_F_SEEN) ? EL_F_REOWNED : EL_F_SEEN);
      else if (mir_is_scope_mark(in, MSM_UNPIN)) { el_set_vflag(cx, in->args[0], EL_F_UNPINNED); any_unpinned = true; }
    }
  }
  for (size_t b = 0; any_unpinned && b < cx->f->blocks.len; b++) {
    const MirInstList *insts = &cx->f->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      MirMode mode = MM_BORROW;
      if (insts->ptr[i].res != MIR_NONE && el_vflag(cx, insts->ptr[i].res, EL_F_UNPINNED) &&
          mir_result_mode(cx->m, cx->f, &insts->ptr[i], &mode) && mode == MM_MOVE) {
        el_set_vflag(cx, insts->ptr[i].res, EL_F_UNPIN_LIVE);
      }
    }
  }
  if (!el_analyze(cx, order, norder, entry, has)) return false;
  const uint32_t nflagged = collect_flags(cx, entry, has, (uint32_t)cx->f->blocks.len, flagged, NULL, NULL, NULL);
  for (uint32_t v = 0; nflagged != 0 && v < cx->nvalues0; v++) {
    if (flagged[v]) el_set_vflag(cx, v, EL_F_DISOWN_MOVE);
  }
  return nflagged == 0 || el_analyze(cx, order, norder, entry, has);
}

static bool elaborate_function(ElCx *cx, MirModule *module, MirFunc *func) {
  cx->f = func;
  read_scopes(cx, func);
  MirBlock *order = NULL;
  const uint32_t norder = mir_rpo(cx->ma, func, &order);
  const MirPreds preds = mir_preds(cx->ma, func);
  own_implicit(cx, module, func, order, norder, &preds);
  el_tags(cx, order, norder, &preds);
  const size_t nblocks = func->blocks.len;
  ElState *entry = MS_ARENA_NEW_ARRAY(cx->ma, ElState, nblocks + 1);
  bool *has = MS_ARENA_NEW_ARRAY(cx->ma, bool, nblocks + 1);
  bool *flagged = MS_ARENA_NEW_ARRAY(cx->ma, bool, (size_t)cx->nvalues0 + 1);
  bool ok = block_states(cx, order, norder, entry, has, flagged);
  if (ok) {
    MirValue *ckeys = MS_ARENA_NEW_ARRAY_UNINIT(cx->ma, MirValue, (size_t)cx->nvalues0 + 1);
    MirValue *ckey_owners = MS_ARENA_NEW_ARRAY_UNINIT(cx->ma, MirValue, (size_t)cx->nvalues0 + 1);
    uint32_t nckeys = 0;
    (void)collect_flags(cx, entry, has, (uint32_t)nblocks, flagged, ckeys, ckey_owners, &nckeys);
    ElFparams *fparams = MS_ARENA_NEW_ARRAY(cx->ma, ElFparams, nblocks + 1);
    build_flag_params(cx, func, flagged, ckeys, order, norder, entry, has, fparams);
    ok = el_emit_blocks(cx, module, func, order, norder, entry, has, flagged, ckeys, ckey_owners, nckeys, fparams);
    for (size_t i = 0; i < nblocks + 1; i++) { mir_idlist_free(&fparams[i].key); mir_idlist_free(&fparams[i].param); }
  }
  if (ok) prune_undominated_drops(cx);
  for (uint32_t scope = 0; scope < cx->nscopes; scope++) mir_idlist_free(&cx->owners[scope]);
  return ok;
}

static bool elaborate_one(const ElCx *shared, MirModule *module, MsArena *scratch, MirFunc *func, bool dump_on,
                          MsStrBuild *error) {
  MsStrBuild message = ms_strbuild_new();
  ElCx cx = *shared;
  cx.ma = scratch;
  cx.m = module;
  cx.error = &message;
  const bool ok = elaborate_function(&cx, module, func);
  if (!ok) {
    if (dump_on) {
      MsStrBuild text = ms_strbuild_new();
      for (size_t b = 0; b < func->blocks.len; b++) {
        for (size_t k = 0; k < func->blocks.ptr[b].params.len; k++) {
          ms_strbuild_printf(&text, "param %u of b%u\n", (unsigned)func->blocks.ptr[b].params.ptr[k].value, (unsigned)b);
        }
        for (size_t i = 0; i < func->blocks.ptr[b].insts.len; i++) {
          const MirInst *in = &func->blocks.ptr[b].insts.ptr[i];
          if (in->res != MIR_NONE) ms_strbuild_printf(&text, "id %u = op %u in b%u\n", (unsigned)in->res, (unsigned)in->op, (unsigned)b);
        }
      }
      mir_print_func(module, func, &text);
      (void)fwrite(ms_strbuild_span(&text).ptr, 1, ms_strbuild_span(&text).len, stderr);
      ms_strbuild_free(&text);
    }
    ms_strbuild_append(error, ms_names_span(&module->names, func->name));
    ms_strbuild_append_text(error, ": ");
    ms_strbuild_append(error, ms_strbuild_span(&message));
  }
  ms_strbuild_free(&message);
  ms_arena_reset(scratch);
  return ok;
}

typedef struct ElabPool {
  const MirModule *module;
  const ElCx *shared;
  MirFunc *work;
  bool *oks;
  MsStrBuild *errors;
  MirModule views[MS_PARALLEL_MAX_WORKERS];
  MsArena scratches[MS_PARALLEL_MAX_WORKERS];
  bool started[MS_PARALLEL_MAX_WORKERS];
} ElabPool;

static void elab_worker(void *context, size_t worker, size_t idx) {
  ElabPool *pool = context;
  if (!pool->started[worker]) {
    pool->views[worker] = *pool->module;
    pool->views[worker].arena = ms_arena_new();
    pool->scratches[worker] = ms_arena_new();
    pool->started[worker] = true;
  }
  pool->oks[idx] = elaborate_one(pool->shared, &pool->views[worker], &pool->scratches[worker], &pool->work[idx], false,
                                 &pool->errors[idx]);
}

bool mir_elaborate(MirModule *module, MsStrBuild *error) {
  ElCx shared = {.shield_enter = MIR_NONE, .shield_exit = MIR_NONE};
  MsArena top = ms_arena_new();
  uint32_t *raw_ids = MS_ARENA_NEW_ARRAY(&top, uint32_t, module->funcs.len + 1);
  bool closes = false;
  uint32_t nraw = 0;
  for (size_t i = 0; i < module->funcs.len; i++) {
    if (mir_func_is_raw(&module->funcs.ptr[i], closes ? NULL : &closes)) raw_ids[nraw++] = (uint32_t)i;
  }
  if (nraw == 0) { ms_arena_free(&top); return true; }
  if (closes) {
    shared.shield_enter = mir_extern_get(module, ms_span_of_text("msrt_shield_enter"), NULL, 0, MIR_VOID, true, MR_SHIELD_ENTER);
    shared.shield_exit = mir_extern_get(module, ms_span_of_text("msrt_shield_exit"), NULL, 0, MIR_VOID, true, MR_SHIELD_EXIT);
  }
  MsString dump = ms_string_empty();
  const bool dump_on = ms_env_get("MS_ELAB_DUMP", &dump) && ms_string_span(&dump).len != 0;
  ms_string_release(&dump);
  bool ok = true;
  if (nraw < 8 || dump_on) {
    MsArena scratch = ms_arena_new();
    for (uint32_t k = 0; k < nraw && ok; k++) {
      MirFunc func = module->funcs.ptr[raw_ids[k]];
      MirFunc stand_in = mir_func_stand_in(module, &func);
      module->funcs.ptr[raw_ids[k]] = stand_in;
      ok = elaborate_one(&shared, module, &scratch, &func, dump_on, error);
      module->funcs.ptr[raw_ids[k]] = func;
      mir_func_release(&stand_in);
    }
    ms_arena_free(&scratch);
  } else {
    ElabPool *pool = MS_ARENA_NEW(&top, ElabPool);
    pool->module = module; pool->shared = &shared;
    pool->work = MS_ARENA_NEW_ARRAY(&top, MirFunc, nraw);
    pool->oks = MS_ARENA_NEW_ARRAY(&top, bool, nraw);
    pool->errors = MS_ARENA_NEW_ARRAY(&top, MsStrBuild, nraw);
    for (uint32_t k = 0; k < nraw; k++) { pool->work[k] = module->funcs.ptr[raw_ids[k]]; pool->errors[k] = ms_strbuild_new(); }
    (void)ms_parallel_for(nraw, 8, elab_worker, pool);
    for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
      if (!pool->started[w]) continue;
      ms_arena_free(&pool->scratches[w]);
      ms_arena_absorb(&module->arena, &pool->views[w].arena);
      MirModule expected = *module;
      expected.arena = pool->views[w].arena;
      if (!ms_span_equal(ms_span_of((const uint8_t *)&expected, sizeof expected),
                         ms_span_of((const uint8_t *)&pool->views[w], sizeof pool->views[w]))) {
        ms_fatal(MS_FATAL_INVARIANT, "mir_elaborate changed the module");
      }
    }
    for (uint32_t k = 0; k < nraw; k++) {
      module->funcs.ptr[raw_ids[k]] = pool->work[k];
      if (!pool->oks[k] && ok) { ok = false; ms_strbuild_append(error, ms_strbuild_span(&pool->errors[k])); }
      ms_strbuild_free(&pool->errors[k]);
    }
  }
  ms_arena_free(&top);
  for (size_t i = 0; ok && i < module->funcs.len; i++) {
    module->funcs.ptr[i].has_slot_result = false;
    module->funcs.ptr[i].has_close_exit = false;
  }
  return ok;
}
