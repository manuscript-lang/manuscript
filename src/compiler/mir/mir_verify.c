/* The MIR verifier: declarations, function shape, SSA dominance, operand types (mir_verify_types.c),
 * linear ownership, and scoped-closure containment. */

#include "compiler/mir/mir_internal.h"

#include <stdarg.h>
#include <stdatomic.h>

#include "base/message.h"
#include "base/parallel.h"

static void mv_push(MirVerifyErrors *errs, MsSpan func, MirBlock block, MsSpan message) {
  mir_verify_error_list_push(&errs->errors, (MirVerifyError){func, block, message});
}

void mir_verify_errors_free(MirVerifyErrors *errors) {
  mir_verify_error_list_free(&errors->errors);
  ms_arena_free(&errors->arena);
}

void mir_verify_error_text(const MirVerifyError *error, MsStrBuild *out) {
  ms_strbuild_append(out, error->func);
  ms_strbuild_append_text(out, ": ");
  if (error->block != MIR_NONE) {
    ms_strbuild_printf(out, "b%u: ", error->block);
  }
  ms_strbuild_append(out, error->message);
}

typedef struct Mv {
  MirVerifyErrors *errs;
  MirVerifyCx cx;
  MsArena scratch;
  bool require_locs;
  uint32_t first;
} Mv;

static bool mv_clean(const Mv *v) { return v->errs->errors.len == v->first; }

static MsSpan mv_sym(MirVerifyErrors *errs, const MirModule *m, MsName s) {
  return ms_arena_copy(&errs->arena, ms_names_span(&m->names, s));
}

static void mv_push_fmt(MirVerifyErrors *errs, MsSpan func, MirBlock block, const char *fmt, va_list ap) {
  MsSpan message = ms_message_vformat(&errs->arena, fmt, ap);
  mv_push(errs, func, block, message);
}

static void mv_err_(Mv *v, MirBlock block, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  mv_push_fmt(v->errs, mv_sym(v->errs, v->cx.m, v->cx.f->name), block, fmt, ap);
  va_end(ap);
}
#define mv_err(v, block, ...) mv_err_((v), (block), MS_FMT_ARGS(__VA_ARGS__))

static void mv_module_err_(MirVerifyErrors *errs, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  mv_push_fmt(errs, ms_span_of_text("<module>"), MIR_NONE, fmt, ap);
  va_end(ap);
}
#define mv_module_err(errs, ...) mv_module_err_((errs), MS_FMT_ARGS(__VA_ARGS__))

static MsSpan mv_type_name(Mv *v, MirTy t) {
  MsStrBuild b = ms_strbuild_new();
  mir_print_ty(v->cx.m, t, &b);
  MsSpan text = ms_arena_copy(&v->errs->arena, ms_strbuild_span(&b));
  ms_strbuild_free(&b);
  return text;
}

static const char *mv_op_name(const MirInst *in) { return mir_op_info[in->op].name; }
static MirTy mv_ty(const Mv *v, MirValue x) { return v->cx.f->values.ptr[x]; }
static bool mv_rc(const Mv *v, MirValue x) { return v->cx.drops[mv_ty(v, x)]; }

static MirMode *mv_modes(Mv *v, const MirInst *in) {
  MirMode *modes = MS_ARENA_NEW_ARRAY(&v->scratch, MirMode, in->nargs + 1);
  mir_arg_modes(v->cx.m, v->cx.f, in, modes);
  return modes;
}

/* ---- scoped closures ---- */

static bool mv_seed_family(const Mv *v, MirBits *family) {
  const MirFunc *f = v->cx.f;
  bool any = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->op == MOP_ClosureNew && in->imm.tag == MI_FUNC && in->res != MIR_NONE &&
          in->imm.a < v->cx.m->funcs.len && v->cx.m->funcs.ptr[in->imm.a].scoped) {
        mir_bits_set(family, in->res);
        any = true;
      }
    }
  }
  return any;
}

static bool mv_grow_family(const Mv *v, MirBits *family) {
  const MirFunc *f = v->cx.f;
  bool grew = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (in->op == MOP_Clone && in->nargs > 0 && in->res != MIR_NONE &&
          mir_bits_test(family, in->args[0]) && !mir_bits_test(family, in->res)) {
        mir_bits_set(family, in->res);
        grew = true;
      }
    }
    for (uint32_t k = 0; k < mir_term_ntargets(&blk->term); k++) {
      const MirTarget *t = mir_term_target_const(&blk->term, k);
      const MirBlockData *dest = &f->blocks.ptr[t->block];
      for (uint32_t a = 0; a < t->nargs && a < dest->params.len; a++) {
        MirValue p = dest->params.ptr[a].value;
        if (mir_bits_test(family, t->args[a]) && !mir_bits_test(family, p)) {
          mir_bits_set(family, p);
          grew = true;
        }
      }
    }
  }
  return grew;
}

static bool mv_keeps_closure(const Mv *v, const MirInst *in, uint32_t pos, MirMode mode,
                             const MirBits *frame_slots) {
  if ((in->op == MOP_Call || in->op == MOP_ClosureNew) && in->imm.tag == MI_FUNC &&
      v->cx.m->funcs.ptr[in->imm.a].keeps_scoped) {
    return false;
  }
  switch ((MirOp)in->op) {
  case MOP_Drop: case MOP_Forget: case MOP_DropIf: case MOP_Clone: case MOP_CallInd:
    return false;
  case MOP_Store:
    return pos == 1 && !mir_bits_test(frame_slots, in->args[0]);
  default:
    return mode == MM_MOVE;
  }
}

static void mv_scoped_closures(Mv *v) {
  const MirFunc *f = v->cx.f;
  MirBits family = mir_bits_new(&v->scratch, (uint32_t)f->values.len);
  if (!mv_seed_family(v, &family)) {
    return;
  }
  while (mv_grow_family(v, &family)) {}
  MirBits slots = mir_bits_new(&v->scratch, (uint32_t)f->values.len);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->op == MOP_Slot && in->res != MIR_NONE) {
        mir_bits_set(&slots, in->res);
      }
    }
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      const MirMode *modes = mv_modes(v, in);
      for (uint32_t k = 0; k < in->nargs; k++) {
        if (mir_bits_test(&family, in->args[k]) && mv_keeps_closure(v, in, k, modes[k], &slots)) {
          mv_err(v, b, "a closure that borrows its maker's variables is kept by %s", mv_op_name(in));
        }
      }
    }
    if (blk->term.kind == MT_RET && blk->term.value != MIR_NONE && mir_bits_test(&family, blk->term.value)) {
      mv_err(v, b, "a closure that borrows its maker's variables is returned");
    }
  }
}

/* ---- linear ownership ---- */

#define MV_NO_BIT UINT32_MAX

typedef struct MvOwn {
  Mv *v;
  bool *owned_def, *vacuous, *views, *watched, *has_entry;
  MirValue *owner_of, *pointer_owner, *scratch_values;
  uint64_t **dropped_in, *dropped;
  uint32_t words, *bit;
  OwnerSet *entry_state;
} MvOwn;

static MirValue *mv_values_none(Mv *v, uint32_t n) {
  MirValue *p = MS_ARENA_NEW_ARRAY_UNINIT(&v->scratch, MirValue, n + 1);
  __builtin_memset(p, 0xFF, sizeof *p * ((size_t)n + 1));
  return p;
}

static uint32_t mv_max_operands(const MirFunc *f) {
  uint32_t most = 0;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      most = blk->insts.ptr[i].nargs > most ? blk->insts.ptr[i].nargs : most;
    }
    for (uint32_t k = 0; k < mir_term_ntargets(&blk->term); k++) {
      uint32_t n = mir_term_target_const(&blk->term, k)->nargs;
      most = n > most ? n : most;
    }
  }
  return most;
}

static MsSpan mvs_difference_text(MsArena *out_arena, MsArena *scratch, const OwnerSet *a, const OwnerSet *b) {
  uint32_t na = 0, nb = 0;
  const uint32_t *va = owner_to_vec(scratch, a, &na);
  const uint32_t *vb = owner_to_vec(scratch, b, &nb);
  MsStrBuild text = ms_strbuild_new();
  uint32_t i = 0, j = 0;
  while (i < na || j < nb) {
    bool take_a = j >= nb || (i < na && va[i] <= vb[j]);
    uint32_t id = take_a ? va[i] : vb[j];
    bool both = i < na && j < nb && va[i] == vb[j];
    i += (take_a || both) ? 1 : 0;
    j += (!take_a || both) ? 1 : 0;
    if (!both) {
      ms_strbuild_printf(&text, ms_strbuild_length(&text) == 0 ? "%%%u" : ", %%%u", id);
    }
  }
  return ms_message_take_builder(out_arena, &text);
}

static void mv_own_init(Mv *v, MvOwn *o) {
  const MirModule *m = v->cx.m;
  const MirFunc *f = v->cx.f;
  o->v = v;
  o->owned_def = MS_ARENA_NEW_ARRAY(&v->scratch, bool, f->values.len + 1);
  o->views = MS_ARENA_NEW_ARRAY(&v->scratch, bool, f->values.len + 1);
  o->vacuous = MS_ARENA_NEW_ARRAY(&v->scratch, bool, f->values.len + 1);
  o->watched = MS_ARENA_NEW_ARRAY(&v->scratch, bool, f->values.len + 1);
  o->owner_of = mv_values_none(v, (uint32_t)f->values.len);
  o->pointer_owner = mv_values_none(v, (uint32_t)f->values.len);
  o->bit = MS_ARENA_NEW_ARRAY(&v->scratch, uint32_t, f->values.len + 1);
  uint32_t owners = 0;
  for (uint32_t x = 0; x < f->values.len; x++) {
    o->bit[x] = mv_rc(v, x) ? owners++ : MV_NO_BIT;
  }
  o->words = owners / 64 + 1;
  o->dropped_in = MS_ARENA_NEW_ARRAY(&v->scratch, uint64_t *, f->blocks.len + 1);
  o->dropped = MS_ARENA_NEW_ARRAY(&v->scratch, uint64_t, o->words);
  o->entry_state = MS_ARENA_NEW_ARRAY(&v->scratch, OwnerSet, f->blocks.len + 1);
  o->has_entry = MS_ARENA_NEW_ARRAY(&v->scratch, bool, f->blocks.len + 1);
  o->scratch_values = mv_values_none(v, mv_max_operands(f));
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->params.len; i++) {
      MirValue p = blk->params.ptr[i].value;
      o->owned_def[p] = mv_rc(v, p) && blk->params.ptr[i].mode == MM_MOVE;
      const MirTyData *d = mir_ty_data(m, mv_ty(v, p));
      o->views[p] = d->kind == MK_ALT && m->alts.ptr[d->id].borrowed != 0;
    }
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      MirMode mode = MM_BORROW;
      const MirInst *in = &blk->insts.ptr[i];
      if (mir_result_mode(m, f, in, &mode) && mode == MM_MOVE) {
        o->owned_def[in->res] = true;
      }
      o->vacuous[in->res == MIR_NONE ? 0 : in->res] |= in->op == MOP_AltNew && in->nargs == 0 && in->res != MIR_NONE;
    }
  }
}

static MirValue mv_owner_or_self(const MvOwn *o, MirValue x) {
  return o->owned_def[x] ? x : o->owner_of[x];
}

static bool mvd_has(const MvOwn *o, const uint64_t *bits, uint32_t id) {
  const uint32_t bit = o->bit[id];
  return bit != MV_NO_BIT && (bits[bit / 64] >> (bit % 64) & 1) != 0;
}

static void mvd_merge_into(MvOwn *o, MirBlock target, const uint64_t *from) {
  uint32_t last = o->words;
  while (last > 0 && from[last - 1] == 0) {
    last--;
  }
  if (last == 0) {
    return;
  }
  uint64_t **into = &o->dropped_in[target];
  if (*into == NULL) {
    *into = MS_ARENA_NEW_ARRAY(&o->v->scratch, uint64_t, o->words);
  }
  for (uint32_t i = 0; i < last; i++) {
    (*into)[i] |= from[i];
  }
}

static void mv_check_borrows(const MvOwn *o, MirBlock bi, const char *what, const MirValue *args, uint32_t nargs,
                             const uint64_t *dropped) {
  for (uint32_t k = 0; k < nargs; k++) {
    const MirValue owner = o->owner_of[args[k]];
    if (owner != MIR_NONE && mvd_has(o, dropped, owner)) {
      mv_err(o->v, bi, "%s: %%%u points into %%%u, which was consumed before this use", what, args[k], owner);
    }
  }
}

static void mv_track_result(MvOwn *o, const MirInst *in) {
  const Mv *v = o->v;
  MirValue r = in->res;
  if (r == MIR_NONE) {
    return;
  }
  o->views[r] = mir_result_views(v->cx.m, v->cx.f, in);
  if (in->nargs == 0) {
    return;
  }
  MirValue first = in->args[0];
  bool borrows_first = mv_rc(v, first) && !o->views[first];
  if (mv_rc(v, r) && !o->owned_def[r] && borrows_first) {
    o->owner_of[r] = mv_owner_or_self(o, first);
    if (o->owner_of[r] != MIR_NONE) {
      o->watched[o->owner_of[r]] = true;
    }
  }
  if (in->op == MOP_CallRt && !mv_rc(v, r) && borrows_first) {
    o->pointer_owner[r] = mv_owner_or_self(o, first);
  } else if (in->op == MOP_Load && mv_rc(v, r) && !o->owned_def[r] && o->pointer_owner[first] != MIR_NONE) {
    o->owner_of[r] = o->pointer_owner[first];
    o->watched[o->owner_of[r]] = true;
  }
}

static bool mv_seen(const MirValue *list, uint32_t n, MirValue x) {
  for (uint32_t i = 0; i < n; i++) {
    if (list[i] == x) {
      return true;
    }
  }
  return false;
}

static const char *mv_made_by(const Mv *v, MirValue value) {
  const MirFunc *fn = v->cx.f;
  for (uint32_t b = 0; b < fn->blocks.len; b++) {
    for (uint32_t k = 0; k < fn->blocks.ptr[b].insts.len; k++) {
      if (fn->blocks.ptr[b].insts.ptr[k].res == value) {
        return mir_op_info[fn->blocks.ptr[b].insts.ptr[k].op].name;
      }
    }
  }
  return "a parameter";
}

static void mv_check_operands(MvOwn *o, MirBlock bi, const MirInst *in, OwnerSet *live) {
  Mv *v = o->v;
  const MirMode *modes = mv_modes(v, in);
  MirValue *consumed = o->scratch_values;
  uint32_t nconsumed = 0;
  for (uint32_t k = 0; k < in->nargs; k++) {
    MirValue a = in->args[k];
    if (!mv_rc(v, a)) {
      continue;
    }
    if (o->owned_def[a] && !owner_has(live, a)) {
      mv_err(v, bi, "%s: %%%u used after it was consumed", mv_op_name(in), a);
    } else if (modes[k] != MM_MOVE) {
      continue;
    } else if (!o->owned_def[a]) {
      if (!o->vacuous[a]) {
        mv_err(v, bi, "%s: moving position needs an owned value, %%%u (made by %s) is borrowed (retain it first)",
               mv_op_name(in), a, mv_made_by(v, a));
      }
    } else if (mv_seen(consumed, nconsumed, a)) {
      mv_err(v, bi, "%s: %%%u consumed twice", mv_op_name(in), a);
    } else {
      consumed[nconsumed++] = a;
    }
  }
  for (uint32_t k = 0; k < in->nargs; k++) {
    if (modes[k] == MM_BORROW && mv_seen(consumed, nconsumed, in->args[k])) {
      mv_err(v, bi, "%s: %%%u is consumed and borrowed by the same instruction", mv_op_name(in), in->args[k]);
    }
  }
  for (uint32_t k = 0; k < nconsumed; k++) {
    (void)owner_remove(&v->scratch, live, consumed[k]);
  }
}

static void mv_own_ret(MvOwn *o, MirBlock bi, const MirTerm *t, OwnerSet *live) {
  Mv *v = o->v;
  MirValue x = t->value;
  if (x != MIR_NONE && mv_rc(v, x)) {
    if (v->cx.f->ret_borrowed) {
      if (o->owned_def[x]) {
        mv_err(v, bi, "ret: %%%u is owned, but this function returns a borrow; it would leak", x);
      }
    } else if (!o->owned_def[x]) {
      if (!o->vacuous[x]) {
        mv_err(v, bi, "ret: %%%u is borrowed; return an owned value (retain it first)", x);
      }
    } else if (!owner_remove(&v->scratch, live, x)) {
      mv_err(v, bi, "ret: %%%u used after it was consumed", x);
    }
  }
  if (!owner_is_empty(live)) {
    const uint32_t leaked = owner_first(live);
    mv_err(v, bi, "ret: owned value %%%u (made by %s) is never released", leaked, mv_made_by(v, leaked));
  }
}

static OwnerSet mv_edge_live(MvOwn *o, MirBlock bi, const MirTarget *t, const OwnerSet *live) {
  Mv *v = o->v;
  const MirBlockData *dest = &v->cx.f->blocks.ptr[t->block];
  OwnerSet after = *live;
  MirValue *seen = o->scratch_values;
  uint32_t nseen = 0;
  for (uint32_t k = 0; k < t->nargs; k++) {
    MirValue a = t->args[k];
    if (!mv_rc(v, a)) {
      continue;
    }
    if (o->owned_def[a] && !owner_has(live, a)) {
      mv_err(v, bi, "branch: %%%u used after it was consumed", a);
    } else if (dest->params.ptr[k].mode != MM_MOVE) {
      continue;
    } else if (!o->owned_def[a]) {
      if (!o->vacuous[a]) {
        mv_err(v, bi, "branch to b%u: parameter %%%u takes ownership but %%%u is borrowed",
               t->block, dest->params.ptr[k].value, a);
      }
    } else if (mv_seen(seen, nseen, a)) {
      mv_err(v, bi, "branch to b%u: %%%u passed to two owning parameters", t->block, a);
    } else {
      seen[nseen++] = a;
      (void)owner_remove(&v->scratch, &after, a);
    }
  }
  return after;
}

static void mv_own_block(MvOwn *o, MirBlock bi) {
  Mv *v = o->v;
  const MirBlockData *blk = &v->cx.f->blocks.ptr[bi];
  OwnerSet live = {0};
  if (o->has_entry[bi]) {
    live = o->entry_state[bi];
  } else if (bi != 0) {
    return;
  }
  for (uint32_t i = 0; i < blk->params.len; i++) {
    if (o->owned_def[blk->params.ptr[i].value]) {
      owner_insert(&v->scratch, &live, blk->params.ptr[i].value);
    }
  }
  uint64_t *dropped = o->dropped;
  if (o->dropped_in[bi] != NULL) {
    __builtin_memcpy(dropped, o->dropped_in[bi], sizeof *dropped * o->words);
  } else {
    __builtin_memset(dropped, 0, sizeof *dropped * o->words);
  }
  for (uint32_t i = 0; i < blk->insts.len; i++) {
    const MirInst *in = &blk->insts.ptr[i];
    mv_check_borrows(o, bi, mv_op_name(in), in->args, in->nargs, dropped);
    if ((in->op == MOP_Drop || in->op == MOP_DropIf) && in->nargs > 0 && o->watched[in->args[0]] &&
        o->bit[in->args[0]] != MV_NO_BIT) {
      const uint32_t bit = o->bit[in->args[0]];
      dropped[bit / 64] |= (uint64_t)1 << (bit % 64);
    }
    mv_track_result(o, in);
    mv_check_operands(o, bi, in, &live);
    if (in->res != MIR_NONE && o->owned_def[in->res]) {
      owner_insert(&v->scratch, &live, in->res);
    }
  }
  if (blk->term.kind == MT_RET) {
    mv_own_ret(o, bi, &blk->term, &live);
  }
  const uint32_t n = mir_term_ntargets(&blk->term);
  for (uint32_t k = 0; k < n; k++) {
    const MirTarget *t = mir_term_target_const(&blk->term, k);
    mv_check_borrows(o, bi, "branch", t->args, t->nargs, dropped);
  }
  for (uint32_t k = 0; k < n; k++) {
    const MirTarget *t = mir_term_target_const(&blk->term, k);
    mvd_merge_into(o, t->block, dropped);
    OwnerSet after = mv_edge_live(o, bi, t, &live);
    if (!o->has_entry[t->block]) {
      o->has_entry[t->block] = true;
      o->entry_state[t->block] = after;
    } else if (!owner_equal(&o->entry_state[t->block], &after)) {
      MsSpan diff = mvs_difference_text(&v->errs->arena, &v->scratch, &o->entry_state[t->block], &after);
      mv_err(v, bi, "branch to b%u: owned values differ between incoming edges (%S)", t->block, diff);
    }
  }
}

static void mv_check_ownership(Mv *v, const MirBlock *rpo, uint32_t count) {
  MvOwn o;
  mv_own_init(v, &o);
  for (uint32_t i = 0; i < count; i++) {
    mv_own_block(&o, rpo[i]);
  }
}

/* ---- shape: entry block, definitions, dominance, instructions ---- */

typedef struct MvDef {
  bool defined;
  uint32_t block;
  int64_t index;
} MvDef;

typedef struct MvFlow {
  const MvDef *defs;
  const uint32_t *tin, *tout;
} MvFlow;

static bool mv_check_entry(Mv *v) {
  const MirFunc *f = v->cx.f;
  const MirBlockData *entry = &f->blocks.ptr[0];
  if (entry->params.len != f->nparams) {
    mv_err(v, 0, "entry block parameters do not match the function signature");
    return false;
  }
  for (uint32_t i = 0; i < f->nparams; i++) {
    const MirBlockParam *bp = &entry->params.ptr[i];
    const MirParam *p = &f->params[i];
    if (bp->value >= f->values.len || mv_ty(v, bp->value) != p->ty ||
        (v->cx.drops[p->ty] && bp->mode != p->mode)) {
      mv_err(v, 0, "entry block parameter differs from the signature");
      return false;
    }
  }
  return true;
}

static void mv_define(Mv *v, MvDef *defs, MirValue x, uint32_t block, int64_t index, const char *what) {
  if (x >= v->cx.f->values.len) {
    mv_err(v, MIR_NONE, "%s Value(%u) out of range", what, x);
  } else if (defs[x].defined) {
    mv_err(v, MIR_NONE, "%%%u defined twice", x);
  } else {
    defs[x] = (MvDef){true, block, index};
  }
}

static MvDef *mv_collect_defs(Mv *v) {
  const MirFunc *f = v->cx.f;
  MvDef *defs = MS_ARENA_NEW_ARRAY(&v->scratch, MvDef, f->values.len + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->params.len; i++) {
      mv_define(v, defs, blk->params.ptr[i].value, b, -1, "block parameter");
    }
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      if (blk->insts.ptr[i].res != MIR_NONE) {
        mv_define(v, defs, blk->insts.ptr[i].res, b, (int64_t)i, "result");
      }
    }
  }
  return defs;
}

/* Euler tour entry/exit numbers over idom so dominance is two comparisons. */
static MvFlow mv_flow(Mv *v, const MvDef *defs, const MirBlock *idom) {
  const uint32_t n = (uint32_t)v->cx.f->blocks.len;
  uint32_t *tin = MS_ARENA_NEW_ARRAY(&v->scratch, uint32_t, n);
  uint32_t *tout = MS_ARENA_NEW_ARRAY(&v->scratch, uint32_t, n);
  uint32_t *child = MS_ARENA_NEW_ARRAY(&v->scratch, uint32_t, n);
  uint32_t *sibling = MS_ARENA_NEW_ARRAY(&v->scratch, uint32_t, n);
  uint32_t *stack = MS_ARENA_NEW_ARRAY(&v->scratch, uint32_t, n);
  for (uint32_t b = 0; b < n; b++) {
    tin[b] = tout[b] = child[b] = sibling[b] = MIR_NONE;
  }
  for (uint32_t b = n; b-- > 1;) {
    if (idom[b] != MIR_NONE && idom[b] != b) {
      sibling[b] = child[idom[b]];
      child[idom[b]] = b;
    }
  }
  uint32_t clock = 0, top = 0;
  if (n > 0) {
    tin[0] = clock++;
    stack[top++] = 0;
  }
  while (top > 0) {
    const uint32_t b = stack[top - 1], next = child[b];
    if (next == MIR_NONE) {
      tout[b] = clock++;
      top--;
    } else {
      child[b] = sibling[next];
      tin[next] = clock++;
      stack[top++] = next;
    }
  }
  return (MvFlow){defs, tin, tout};
}

static bool mv_use_ok(Mv *v, const MvFlow *flow, MirValue x, MirBlock block, int64_t index, const char *what) {
  if (x >= v->cx.f->values.len || !flow->defs[x].defined) {
    mv_err(v, block, "%s: use of undefined value %%%u", what, x);
    return false;
  }
  const MvDef *d = &flow->defs[x];
  bool ok;
  if (d->block == block) {
    ok = d->index < index;
  } else if (flow->tin[d->block] == MIR_NONE || flow->tin[block] == MIR_NONE) {
    ok = false;
  } else {
    ok = flow->tin[d->block] < flow->tin[block] && flow->tout[block] < flow->tout[d->block];
  }
  if (!ok) {
    mv_err(v, block, "%s: %%%u does not dominate its use", what, x);
  }
  return ok;
}

static void mv_check_block(Mv *v, const MvFlow *flow, MirBlock bi) {
  const MirFunc *f = v->cx.f;
  const MirBlockData *blk = &f->blocks.ptr[bi];
  for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
    const MirInst *in = &blk->insts.ptr[ii];
    const char *name = mv_op_name(in);
    if (v->require_locs && mir_loc_none(in->loc)) {
      mv_err(v, bi, "%s: missing source location", name);
    }
    if (in->op == MOP_DepthEnter && (bi != 0 || ii != 0)) {
      mv_err(v, bi, "%s: must be the first instruction of the entry block", name);
    }
    bool ok = true;
    for (uint32_t k = 0; k < in->nargs; k++) {
      ok &= mv_use_ok(v, flow, in->args[k], bi, (int64_t)ii, name);
    }
    if ((mir_op_info[in->op].has_result != 0) != (in->res != MIR_NONE)) {
      mv_err(v, bi, "%s: result presence does not match the opcode", name);
      continue;
    }
    if (ok) {
      MsSpan why = mir_verify_inst_types(&v->cx, in);
      if (why.len != 0) {
        mv_err(v, bi, "%s: %S", name, why);
      }
    }
  }
  const MirTerm *term = &blk->term;
  const int64_t at = (int64_t)blk->insts.len;
  bool ok = true;
  if ((term->kind == MT_CONDBR || term->kind == MT_SWITCH || term->kind == MT_RET) && term->value != MIR_NONE) {
    ok &= mv_use_ok(v, flow, term->value, bi, at, "terminator");
  }
  for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
    const MirTarget *t = mir_term_target_const(term, k);
    for (uint32_t a = 0; a < t->nargs; a++) {
      ok &= mv_use_ok(v, flow, t->args[a], bi, at, "terminator");
    }
  }
  if (!ok) {
    return;
  }
  for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
    const MirTarget *t = mir_term_target_const(term, k);
    if (t->block >= f->blocks.len) {
      mv_err(v, bi, "branch to a nonexistent block");
      continue;
    }
    const MirBlockData *dest = &f->blocks.ptr[t->block];
    if (t->nargs != dest->params.len) {
      mv_err(v, bi, "branch to b%u passes %u arguments for %u parameters", t->block, t->nargs,
             (uint32_t)dest->params.len);
      continue;
    }
    for (uint32_t a = 0; a < t->nargs; a++) {
      MirTy have = mv_ty(v, t->args[a]), want = mv_ty(v, dest->params.ptr[a].value);
      if (have != want) {
        MsSpan have_name = mv_type_name(v, have);
        mv_err(v, bi, "branch to b%u: argument %%%u has type %S but the parameter has %S",
               t->block, t->args[a], have_name, mv_type_name(v, want));
      }
    }
  }
  if (term->kind == MT_CONDBR && mv_ty(v, term->value) != MIR_BOOL) {
    mv_err(v, bi, "condition must be bool");
  } else if (term->kind == MT_SWITCH && mv_ty(v, term->value) != MIR_INT) {
    mv_err(v, bi, "switch value must be int");
  } else if (term->kind == MT_RET) {
    MirTy ty = term->value == MIR_NONE ? (MirTy)MIR_VOID : mv_ty(v, term->value);
    if (ty != f->ret) {
      MsSpan have = mv_type_name(v, ty);
      mv_err(v, bi, "returns %S but the function returns %S", have, mv_type_name(v, f->ret));
    }
  }
}

static void mv_fault_sites(Mv *v) {
  const MirFunc *f = v->cx.f;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *block = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < block->insts.len; i++) {
      const MirInst *in = &block->insts.ptr[i];
      if (!mir_op_has_fault_site((MirOp)in->op) || in->res == MIR_NONE) {
        continue;
      }
      bool found = false;
      for (uint32_t k = i + 1; k < block->insts.len && !found; k++) {
        found = block->insts.ptr[k].op == MOP_FaultSite && block->insts.ptr[k].args[0] == in->res;
      }
      if (!found) {
        mv_err(v, b, "%s has no fault.site: its fault has no exit", mv_op_name(in));
      }
    }
  }
}

static void mv_run(Mv *v) {
  const MirFunc *f = v->cx.f;
  if (f->blocks.len == 0) {
    if (f->linkage != ML_IMPORT) {
      mv_err(v, MIR_NONE, "function has no blocks");
    }
    return;
  }
  if (!mv_check_entry(v)) {
    return;
  }
  if (f->kind != MFK_NORMAL) {
    if (f->nparams == 0 || f->params[0].ty != MIR_PTR) {
      mv_err(v, MIR_NONE, "closure and method functions take the erased environment/receiver as parameter 0 (ptr)");
    }
    if (f->nparams > 0 && f->params[0].mode == MM_MOVE) {
      mv_err(v, MIR_NONE, "closure and method functions borrow their environment/receiver");
    }
  }
  const MvDef *defs = mv_collect_defs(v);
  if (!mv_clean(v)) {
    return;
  }
  MirBlock *rpo = NULL;
  uint32_t count = mir_rpo(&v->scratch, f, &rpo);
  MirPreds preds = mir_preds(&v->scratch, f);
  if (mir_preds_count(&preds, 0) > 0) {
    mv_err(v, 0, "the entry block must not have predecessors");
  }
  MvFlow flow = mv_flow(v, defs, mir_dominators(&v->scratch, f, rpo, count, &preds));
  for (uint32_t i = 0; i < count; i++) {
    mv_check_block(v, &flow, rpo[i]);
  }
  if (mv_clean(v) && !mir_func_is_raw(f, NULL)) {
    mv_check_ownership(v, rpo, count);
  }
  mv_fault_sites(v);
}

static void mv_function(MirVerifyErrors *errs, const MirModule *m, const MirFunc *f, const bool *drops,
                        MirLayouts *layouts, bool require_locs) {
  Mv v = {.errs = errs, .cx = {m, f, drops, &errs->arena, layouts}, .require_locs = require_locs,
          .first = (uint32_t)errs->errors.len};
  if (mir_ty_data(m, f->ret)->kind == MK_ARRAY) {
    mv_err(&v, 0, "an array of Strings or records cannot be returned yet: its storage dies with the frame (a function, closure or generic instance returned one)");
  }
  mv_run(&v);
  if (mv_clean(&v)) {
    mv_scoped_closures(&v);
  }
  ms_arena_free(&v.scratch);
}

/* ---- module ---- */

static bool mv_implements(const MirFunc *f, const MirMethodSig *sig) {
  if (f->kind != MFK_METHOD || f->nparams != sig->nparams + 1 || f->ret != sig->ret) {
    return false;
  }
  for (uint32_t k = 0; k < sig->nparams; k++) {
    const MirParam *p = &f->params[k + 1];
    if (p->ty != sig->params[k] || (p->mode == MM_MOVE) != mir_owns(sig->owned, k)) {
      return false;
    }
  }
  return true;
}

static void mv_check_declarations(MirVerifyErrors *errs, const MirModule *m) {
  for (uint32_t i = 0; i < m->vtables.len; i++) {
    const MirVtable *vt = &m->vtables.ptr[i];
    const MirIfaceDef *iface = &m->ifaces.ptr[vt->iface];
    if (vt->nmethods != iface->nmethods) {
      mv_module_err(errs, "vtable %S has %u methods, interface %S has %u", mv_sym(errs, m, vt->name),
                    vt->nmethods, mv_sym(errs, m, iface->name), iface->nmethods);
      continue;
    }
    for (uint32_t k = 0; k < vt->nmethods; k++) {
      const MirFunc *f = &m->funcs.ptr[vt->methods[k]];
      if (!mv_implements(f, &iface->methods[k])) {
        mv_module_err(errs, "vtable %S (#%u): function %S does not implement method %S",
                      mv_sym(errs, m, vt->name), i, mv_sym(errs, m, f->name),
                      mv_sym(errs, m, iface->methods[k].name));
      }
    }
  }
  if (m->entry != MIR_NONE) {
    const MirFunc *f = &m->funcs.ptr[m->entry];
    if (f->nparams != 0 || f->ret != MIR_INT) {
      mv_module_err(errs, "entry %S must be fn() -> int", mv_sym(errs, m, f->name));
    }
  }
}

typedef struct MvPool {
  const MirModule *m;
  const bool *drops;
  bool require_locs;
  atomic_bool any_error;
  MirLayouts layouts[MS_PARALLEL_MAX_WORKERS];
  MirVerifyErrors errs[MS_PARALLEL_MAX_WORKERS];
  bool started[MS_PARALLEL_MAX_WORKERS];
} MvPool;

static void mv_worker(void *context, size_t worker, size_t index) {
  MvPool *pool = context;
  if (!pool->started[worker]) {
    mir_layouts_init(&pool->layouts[worker], pool->m);
    pool->errs[worker] = (MirVerifyErrors){0};
    pool->started[worker] = true;
  }
  MirVerifyErrors *local = &pool->errs[worker];
  mv_function(local, pool->m, &pool->m->funcs.ptr[index], pool->drops, &pool->layouts[worker], pool->require_locs);
  if (local->errors.len != 0) {
    atomic_store_explicit(&pool->any_error, true, memory_order_relaxed);
    local->errors.len = 0;
  }
  ms_arena_reset(&local->arena);
  if (pool->layouts[worker].failed || pool->layouts[worker].boxing.failed) {
    mir_layouts_free(&pool->layouts[worker]);
    mir_layouts_init(&pool->layouts[worker], pool->m);
  }
}

bool mir_verify_module(const MirModule *m, bool require_locs, MirVerifyErrors *out) {
  mv_check_declarations(out, m);
  MsArena scratch = ms_arena_new();
  bool *drops = MS_ARENA_NEW_ARRAY(&scratch, bool, m->types.kinds.len + 1);
  for (uint32_t t = 0; t < m->types.kinds.len; t++) {
    drops[t] = mir_needs_drop(m, t);
  }
  bool run_serial = m->funcs.len < 16;
  if (!run_serial) {
    MvPool *pool = MS_ARENA_NEW(&scratch, MvPool);
    pool->m = m;
    pool->drops = drops;
    pool->require_locs = require_locs;
    atomic_init(&pool->any_error, false);
    (void)ms_parallel_for(m->funcs.len, 16, mv_worker, pool);
    for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
      if (pool->started[w]) {
        mir_verify_errors_free(&pool->errs[w]);
        mir_layouts_free(&pool->layouts[w]);
      }
    }
    run_serial = atomic_load_explicit(&pool->any_error, memory_order_relaxed);
  }
  if (run_serial) {
    MirLayouts layouts;
    mir_layouts_init(&layouts, m);
    for (uint32_t i = 0; i < m->funcs.len; i++) {
      mv_function(out, m, &m->funcs.ptr[i], drops, &layouts, require_locs);
    }
    mir_layouts_free(&layouts);
  }
  ms_arena_free(&scratch);
  return out->errors.len == 0;
}
