/* The `simplify` pass, dead owned values: an owned value that only a drop, an `alt.release` or another dead
 * constructor consumes is never observed, so its construction and the drops go. This subsumes the per-shape cases
 * (an `alt.new` only dropped, a `type.new` of a dropped record) and removes whole trees: the error arm of
 * `r = if c: error(Error("bad")) else: ok(x)` built before a test that proved the arm is not an error. */
#include "compiler/opt/opt_simplify.h"

enum { SD_MAX_ARGS = 64 };

/* An operation that only allocates and takes ownership of its owned operands: dropping its result undoes it. */
static bool sd_constructor(const MirModule *m, const MirFunc *f, const MirInst *i) {
  MirMode mode;
  if (i->res == MIR_NONE || !mir_result_mode(m, f, i, &mode) || mode != MM_MOVE || i->nargs > SD_MAX_ARGS) {
    return false;
  }
  switch (i->op) {
  case MOP_AltNew: case MOP_TypeNew: case MOP_Clone: case MOP_ListNew: case MOP_ListLit: case MOP_OptSome:
    return true;
  case MOP_CallRt: return i->imm.tag == MI_EXT && m->externs.ptr[i->imm.a].pure && m->externs.ptr[i->imm.a].fresh;
  default: return false;
  }
}

typedef struct SdCtx {
  const MirModule *m;
  const MirFunc *f;
  bool *cand;
  MirBits owned; /* values that hold something to drop; valid once `have_owned` */
  uint32_t remaining;
  bool have_owned;
  bool changed;
} SdCtx;

static void sd_clear(SdCtx *c, MirValue v) {
  if (c->cand[v]) {
    c->cand[v] = false;
    c->remaining--;
    c->changed = true;
  }
}

static void sd_term_use(void *context, MirValue v) {
  sd_clear(context, v);
}

/* One sweep that clears every candidate with a use that keeps it alive. */
static void sd_sweep(SdCtx *c) {
  const MirFunc *f = c->f;
  const bool have_owned = c->have_owned;
  for (uint32_t bi = 0; bi < f->blocks.len && c->remaining > 0; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *i = &b->insts.ptr[ii];
      if (i->nargs == 0) {
        continue;
      }
      if (i->nargs > SD_MAX_ARGS) {
        for (uint32_t k = 0; k < i->nargs; k++) {
          sd_clear(c, i->args[k]);
        }
        continue;
      }
      const bool self = i->res != MIR_NONE && c->cand[i->res];
      if (self) {
        if (!have_owned) {
          continue; /* the first sweeps leave the owned-operand rule out: it only clears more */
        }
        MirMode modes[SD_MAX_ARGS];
        mir_arg_modes(c->m, f, i, modes);
        for (uint32_t k = 0; k < i->nargs; k++) {
          const MirValue v = i->args[k];
          if ((i->op == MOP_Drop || i->op == MOP_AltRelease) && c->cand[v]) {
            continue;
          }
          if (modes[k] == MM_MOVE && !c->cand[v] && mir_bits_test(&c->owned, v)) {
            sd_clear(c, i->res);
            break;
          }
        }
      } else if (i->op != MOP_Drop && i->op != MOP_AltRelease) {
        for (uint32_t k = 0; k < i->nargs; k++) {
          sd_clear(c, i->args[k]);
        }
      }
    }
    mir_term_each_value(&b->term, sd_term_use, c);
  }
}

static bool sd_remove(const void *ctx, const MirInst *i) {
  const bool *cand = ctx;
  return ((i->op == MOP_Drop || i->op == MOP_AltRelease) && cand[i->args[0]]) || (i->res != MIR_NONE && cand[i->res]);
}

bool opt_simplify_dead_owned(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  bool *cand = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)f->values.len + 1);
  uint32_t remaining = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (sd_constructor(m, f, i)) {
        if (!cand[i->res]) {
          cand[i->res] = true;
          remaining++;
        }
      }
    }
  }
  if (remaining == 0) {
    ms_arena_free(&arena);
    return false;
  }
  SdCtx c = {.m = m, .f = f, .cand = cand, .remaining = remaining};
  /* Clearing only ever grows, so the cheap rule alone finds a superset of what is left. Most functions have none
   * left, and then the ownership analysis below is never needed. */
  for (int pass = 0; pass < 2 && c.remaining > 0; pass++) {
    if (pass == 1) {
      c.owned = mir_owned_values(&arena, m, f, true);
      c.have_owned = true;
    }
    do {
      c.changed = false;
      sd_sweep(&c);
    } while (c.changed && c.remaining > 0);
  }
  const bool any = c.remaining > 0;
  if (any) {
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      MirBlockData *b = &f->blocks.ptr[bi];
      uint32_t kept = 0;
      for (uint32_t ii = 0; ii < b->insts.len; ii++) {
        if (!sd_remove(cand, &b->insts.ptr[ii])) {
          if (kept != ii) {
            b->insts.ptr[kept] = b->insts.ptr[ii];
          }
          kept++;
        }
      }
      b->insts.len = kept;
    }
  }
  ms_arena_free(&arena);
  return any;
}
