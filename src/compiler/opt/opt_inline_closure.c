/* The closure half of `inline`: devirtualises/inlines `call.ind` on known closures, deletes dead
 * plain-data closures, turns non-escaping closure bodies into plain functions, and fuses outer
 * closures that capture and only call known inner closures (`opt_inline_fuse_captured`). */
#include "compiler/opt/opt_internal.h"

/* ---- known closures built in a function ---- */

static IcKnown ic_known_new(MsArena *arena, uint32_t nvalues) {
  IcKnown k = {.n = nvalues};
  k.code = MS_ARENA_NEW_ARRAY(arena, uint32_t, nvalues);
  __builtin_memset(k.code, 0xff, sizeof(uint32_t) * nvalues);
  k.caps = MS_ARENA_NEW_ARRAY(arena, const MirValue *, nvalues);
  k.ncaps = MS_ARENA_NEW_ARRAY(arena, uint32_t, nvalues);
  return k;
}

bool ic_known_has(const IcKnown *k, MirValue v) { return v < k->n && k->code[v] != MIR_NONE; }

static void ic_known_set(IcKnown *k, MirValue v, uint32_t code, const MirValue *caps, uint32_t n) {
  k->count += k->code[v] == MIR_NONE ? 1u : 0u;
  k->code[v] = code;
  k->caps[v] = caps;
  k->ncaps[v] = n;
}

static IcKnown ic_known_closures(MsArena *arena, const MirModule *m, const MirFunc *f) {
  IcKnown known = {0};
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->op != MOP_ClosureNew || in->imm.tag != MI_FUNC || in->res == MIR_NONE ||
          m->funcs.ptr[in->imm.a].ncapture_closers != 0) {
        continue;
      }
      bool plain = true;
      for (uint32_t a = 0; a < in->nargs; a++) {
        plain = plain && !mir_needs_drop(m, mir_value_ty(f, in->args[a]));
      }
      if (plain) {
        if (known.n == 0) {
          known = ic_known_new(arena, (uint32_t)f->values.len);
        }
        ic_known_set(&known, in->res, in->imm.a, in->args, in->nargs);
      }
    }
  }
  return known;
}

static bool ic_alias_sweep(const MirFunc *f, const OptIncoming *in, MirValue *alias) {
  bool grew = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      if (inst->op == MOP_Clone && inst->res != MIR_NONE && alias[inst->res] == MIR_NONE &&
          alias[inst->args[0]] != MIR_NONE) {
        alias[inst->res] = alias[inst->args[0]];
        grew = true;
      }
    }
  }
  for (uint32_t b = 1; b < f->blocks.len; b++) {
    for (uint32_t j = 0; j < f->blocks.ptr[b].params.len; j++) {
      const MirValue p = f->blocks.ptr[b].params.ptr[j].value;
      uint32_t root = MIR_NONE;
      if (alias[p] == MIR_NONE && opt_param_single_val(in, in->base[b] + j, p, alias, &root)) {
        alias[p] = root;
        grew = true;
      }
    }
  }
  return grew;
}

static MirValue *ic_aliases(MsArena *arena, const MirFunc *f, const IcKnown *roots) {
  MirValue *alias = MS_ARENA_NEW_ARRAY(arena, MirValue, f->values.len);
  for (uint32_t v = 0; v < f->values.len; v++) {
    alias[v] = ic_known_has(roots, v) ? v : MIR_NONE;
  }
  const OptIncoming in = opt_incoming_args(arena, f);
  while (ic_alias_sweep(f, &in, alias)) {
  }
  return alias;
}

/* ---- deleting unused closures ---- */

typedef struct IcDelete {
  const MirValue *alias;
  bool *live, *dead_param;
  const uint32_t *base;
} IcDelete;

static void ic_note(const IcDelete *d, MirValue v) {
  if (d->alias[v] != MIR_NONE) {
    d->live[d->alias[v]] = true;
  }
}

static bool ic_dead(const IcDelete *d, MirValue v) {
  return d->alias[v] != MIR_NONE && !d->live[d->alias[v]];
}

static void ic_note_block(const IcDelete *d, const MirFunc *f, const MirBlockData *b) {
  for (uint32_t i = 0; i < b->insts.len; i++) {
    const MirInst *in = &b->insts.ptr[i];
    const bool class_only = in->op == MOP_Drop ||
                            (in->op == MOP_Clone && in->res != MIR_NONE && d->alias[in->res] != MIR_NONE);
    for (uint32_t a = 0; a < in->nargs && !class_only; a++) {
      ic_note(d, in->args[a]);
    }
  }
  if (b->term.kind == MT_CONDBR || b->term.kind == MT_SWITCH ||
      (b->term.kind == MT_RET && b->term.value != MIR_NONE)) {
    ic_note(d, b->term.value);
  }
  for (uint32_t k = 0; k < mir_term_ntargets(&b->term); k++) {
    const MirTarget *t = mir_term_target_const(&b->term, k);
    for (uint32_t j = 0; j < t->nargs; j++) {
      if (d->alias[f->blocks.ptr[t->block].params.ptr[j].value] == MIR_NONE) {
        ic_note(d, t->args[j]);
      }
    }
  }
}

static bool ic_delete_dead(MirModule *m, MirFunc *f, IcDelete *d) {
  bool changed = false;
  for (uint32_t b = 1; b < f->blocks.len; b++) {
    for (uint32_t j = 0; j < f->blocks.ptr[b].params.len; j++) {
      const bool dead = ic_dead(d, f->blocks.ptr[b].params.ptr[j].value);
      d->dead_param[d->base[b] + j] = dead;
      changed |= dead;
    }
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b];
    uint32_t kept = 0;
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      const bool gone = ((in->op == MOP_ClosureNew || in->op == MOP_Clone) && in->res != MIR_NONE &&
                         ic_dead(d, in->res)) ||
                        (in->op == MOP_Drop && ic_dead(d, in->args[0]));
      if (!gone) {
        blk->insts.ptr[kept++] = *in;
      }
    }
    changed |= kept != blk->insts.len;
    blk->insts.len = kept;
    for (uint32_t k = 0; k < mir_term_ntargets(&blk->term); k++) {
      MirTarget *t = mir_term_target(&blk->term, k);
      uint32_t tkept = 0;
      MirValue *args = NULL;
      for (uint32_t j = 0; j < t->nargs; j++) {
        if (d->dead_param[d->base[t->block] + j]) {
          continue;
        }
        if (args == NULL) {
          args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)t->nargs + 1);
        }
        args[tkept++] = t->args[j];
      }
      if (tkept != t->nargs) {
        t->args = args != NULL ? args : MS_ARENA_NEW_ARRAY(&m->arena, MirValue, 1);
        t->nargs = tkept;
      }
    }
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b];
    uint32_t pkept = 0;
    for (uint32_t j = 0; j < blk->params.len; j++) {
      if (!d->dead_param[d->base[b] + j]) {
        blk->params.ptr[pkept++] = blk->params.ptr[j];
      }
    }
    blk->params.len = pkept;
  }
  return changed;
}

bool ic_delete_unused(MirModule *m, uint32_t fi) {
  MsArena arena = ms_arena_new();
  MirFunc *f = &m->funcs.ptr[fi];
  const IcKnown roots = ic_known_closures(&arena, m, f);
  if (roots.count == 0) {
    ms_arena_free(&arena);
    return false;
  }
  const OptIncoming in = opt_incoming_args(&arena, f);
  IcDelete d = {
    .alias = ic_aliases(&arena, f, &roots),
    .live = MS_ARENA_NEW_ARRAY(&arena, bool, f->values.len),
    .dead_param = MS_ARENA_NEW_ARRAY(&arena, bool, in.base[f->blocks.len]),
    .base = in.base,
  };
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    ic_note_block(&d, f, &f->blocks.ptr[b]);
  }
  const bool changed = ic_delete_dead(m, f, &d);
  ms_arena_free(&arena);
  return changed;
}

/* ---- closure body and capture fusion ---- */

typedef struct IcEnvUse {
  MirValue env;
  bool used;
} IcEnvUse;

static void ic_env_term(void *ctx, MirValue v) {
  IcEnvUse *u = ctx;
  u->used = u->used || v == u->env;
}

static bool ic_env_escapes(const MirFunc *f, MirValue env) {
  IcEnvUse u = {.env = env};
  for (uint32_t b = 0; b < f->blocks.len && !u.used; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      const bool cap = in->op == MOP_ClosureCap && in->imm.tag == MI_IDX && in->res != MIR_NONE;
      for (uint32_t a = 0; a < in->nargs && !cap; a++) {
        u.used = u.used || in->args[a] == env;
      }
    }
    mir_term_each_value(&f->blocks.ptr[b].term, ic_env_term, &u);
  }
  return u.used;
}

bool ic_closure_usable(const MirFunc *f) {
  return f->kind == MFK_CLOSURE && f->blocks.len > 0 && !ic_env_escapes(f, f->blocks.ptr[0].params.ptr[0].value);
}

static MirValue ic_sub(const MirValue *sub, MirValue v) { return sub[v] == MIR_NONE ? v : sub[v]; }
static void ic_subst_term(void *ctx, MirValue *v) { *v = ic_sub(ctx, *v); }

static bool ic_closure_body(MirModule *m, const MirFunc *f, MirFunc *out) {
  if (!ic_closure_usable(f)) {
    return false;
  }
  opt_func_deep_clone(m, f, out);
  MsArena arena = ms_arena_new();
  MirValue *sub = MS_ARENA_NEW_ARRAY(&arena, MirValue, f->values.len);
  __builtin_memset(sub, 0xff, sizeof(MirValue) * f->values.len);
  MirValue *cap = MS_ARENA_NEW_ARRAY(&arena, MirValue, (size_t)f->ncaptures + 1);
  for (uint32_t k = 0; k < f->ncaptures; k++) {
    cap[k] = mir_new_value(out, f->captures[k]);
  }
  for (uint32_t b = 0; b < out->blocks.len; b++) {
    MirBlockData *blk = &out->blocks.ptr[b];
    uint32_t kept = 0;
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (in->op == MOP_ClosureCap && in->imm.tag == MI_IDX && in->res != MIR_NONE) {
        sub[in->res] = cap[in->imm.a];
      } else {
        blk->insts.ptr[kept++] = *in;
      }
    }
    blk->insts.len = kept;
  }
  for (uint32_t b = 0; b < out->blocks.len; b++) {
    for (uint32_t i = 0; i < out->blocks.ptr[b].insts.len; i++) {
      MirInst *in = &out->blocks.ptr[b].insts.ptr[i];
      for (uint32_t a = 0; a < in->nargs; a++) {
        in->args[a] = ic_sub(sub, in->args[a]);
      }
    }
    mir_term_each_use(&out->blocks.ptr[b].term, ic_subst_term, sub);
  }
  MirBlockData *entry = &out->blocks.ptr[0];
  MirBlockParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirBlockParam, (size_t)entry->params.len + f->ncaptures);
  for (uint32_t k = 0; k < f->ncaptures; k++) {
    params[k] = (MirBlockParam){cap[k], MM_BORROW};
  }
  for (uint32_t j = 1; j < entry->params.len; j++) {
    params[f->ncaptures + j - 1] = entry->params.ptr[j];
  }
  opt_block_set_params(entry, params, (uint32_t)(entry->params.len - 1 + f->ncaptures));
  MirParam *signature = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, (size_t)f->nparams + f->ncaptures);
  for (uint32_t k = 0; k < f->ncaptures; k++) {
    signature[k] = (MirParam){f->captures[k], MM_BORROW};
  }
  for (uint32_t j = 1; j < f->nparams; j++) {
    signature[f->ncaptures + j - 1] = f->params[j];
  }
  out->params = signature;
  out->nparams = f->nparams - 1 + f->ncaptures;
  ms_arena_free(&arena);
  return true;
}

typedef struct CfUse {
  MirValue value;
  bool used;
} CfUse;

static void cf_term(void *ctx, MirValue v) {
  CfUse *u = ctx;
  u->used = u->used || v == u->value;
}

static MirValue cf_called_capture(const MirFunc *w, uint32_t k) {
  MirValue cap = MIR_NONE;
  for (uint32_t b = 0; b < w->blocks.len; b++) {
    for (uint32_t i = 0; i < w->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &w->blocks.ptr[b].insts.ptr[i];
      if (in->op == MOP_ClosureCap && in->imm.tag == MI_IDX && in->imm.a == k && in->res != MIR_NONE) {
        if (cap != MIR_NONE) {
          return MIR_NONE;
        }
        cap = in->res;
      }
    }
  }
  if (cap == MIR_NONE) {
    return MIR_NONE;
  }
  CfUse use = {.value = cap};
  for (uint32_t b = 0; b < w->blocks.len && !use.used; b++) {
    for (uint32_t i = 0; i < w->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &w->blocks.ptr[b].insts.ptr[i];
      for (uint32_t a = 0; a < in->nargs; a++) {
        use.used = use.used || (in->args[a] == cap && !(in->op == MOP_CallInd && a == 0));
      }
    }
    mir_term_each_value(&w->blocks.ptr[b].term, cf_term, &use);
  }
  return use.used ? MIR_NONE : cap;
}

static bool *cf_named_elsewhere(MsArena *arena, const MirModule *m) {
  bool *named = MS_ARENA_NEW_ARRAY(arena, bool, m->funcs.len + 1);
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    const MirFunc *f = &m->funcs.ptr[fi];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if (in->imm.tag == MI_FUNC && in->op != MOP_ClosureNew && in->imm.a < m->funcs.len) {
          named[in->imm.a] = true;
        }
      }
    }
  }
  return named;
}

static bool cf_fusable(const MirFunc *w, const MirFunc *c, uint32_t k) {
  return w != c && w->kind == MFK_CLOSURE && c->kind == MFK_CLOSURE && k < w->ncaptures &&
         w->ncapture_closers == 0 && c->ncapture_closers == 0 &&
         mir_inst_count(w) <= OPT_INLINE_SPECIALIZE_MAX_SIZE && ic_closure_usable(w) &&
         cf_called_capture(w, k) != MIR_NONE;
}

static void cf_rewrite_block(MirModule *m, MsArena *scratch, MirBlockData *b, uint32_t k, uint32_t n,
                             MirValue cap, const MirValue *inner, uint32_t plain) {
  OptInstVec out = {0};
  for (uint32_t i = 0; i < b->insts.len; i++) {
    MirInst in = b->insts.ptr[i];
    const bool reads = in.op == MOP_ClosureCap && in.imm.tag == MI_IDX && in.res != MIR_NONE;
    if (reads && in.imm.a == k) {
      for (uint32_t j = 0; j < n; j++) {
        const MirInst read =
          opt_inst_make(m, MOP_ClosureCap, in.args, 1, (MirImm){.tag = MI_IDX, .a = k + j}, inner[j], in.loc);
        opt_inst_vec_push(scratch, &out, &read);
      }
      continue;
    }
    if (reads && in.imm.a > k) {
      in.imm.a += n - 1;
    }
    if (in.op == MOP_CallInd && in.nargs > 0 && in.args[0] == cap) {
      MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)n + in.nargs);
      for (uint32_t j = 0; j < n; j++) {
        args[j] = inner[j];
      }
      for (uint32_t a = 1; a < in.nargs; a++) {
        args[n + a - 1] = in.args[a];
      }
      in.op = MOP_Call;
      in.imm = (MirImm){.tag = MI_FUNC, .a = plain};
      in.args = args;
      in.nargs = n + in.nargs - 1;
    }
    opt_inst_vec_push(scratch, &out, &in);
  }
  opt_block_set_insts(b, out.v, out.n);
}

static uint32_t cf_fuse(MirModule *m, uint32_t wi, uint32_t ci, uint32_t k) {
  MirFunc body;
  if (!ic_closure_body(m, &m->funcs.ptr[ci], &body)) {
    return MIR_NONE;
  }
  body.kind = MFK_NORMAL;
  const uint32_t plain = mir_add_func(m, &body);
  const MirFunc *w = &m->funcs.ptr[wi];
  const MirFunc *c = &m->funcs.ptr[ci];
  const uint32_t n = c->ncaptures;
  const MirValue cap = cf_called_capture(w, k);
  MirFunc out;
  opt_func_deep_clone(m, w, &out);
  MirTy *captures = MS_ARENA_NEW_ARRAY(&m->arena, MirTy, (size_t)w->ncaptures + n);
  for (uint32_t j = 0; j < k; j++) {
    captures[j] = w->captures[j];
  }
  for (uint32_t j = 0; j < n; j++) {
    captures[k + j] = c->captures[j];
  }
  for (uint32_t j = k + 1; j < w->ncaptures; j++) {
    captures[n + j - 1] = w->captures[j];
  }
  out.captures = captures;
  out.ncaptures = w->ncaptures - 1 + n;
  MsArena scratch = ms_arena_new();
  MirValue *inner = MS_ARENA_NEW_ARRAY(&scratch, MirValue, (size_t)n + 1);
  for (uint32_t j = 0; j < n; j++) {
    inner[j] = mir_new_value(&out, c->captures[j]);
  }
  for (uint32_t b = 0; b < out.blocks.len; b++) {
    cf_rewrite_block(m, &scratch, &out.blocks.ptr[b], k, n, cap, inner, plain);
  }
  ms_arena_free(&scratch);
  return mir_add_func(m, &out);
}

typedef struct CfEntry {
  uint32_t outer, inner, capture, copy;
} CfEntry;

typedef struct CfMade {
  CfEntry *v;
  uint32_t n, cap, nnamed;
  const bool *named;
} CfMade;

static uint32_t cf_copy(MirModule *m, MsArena *arena, CfMade *made, uint32_t wi, uint32_t ci, uint32_t k) {
  for (uint32_t i = 0; i < made->n; i++) {
    if (made->v[i].outer == wi && made->v[i].inner == ci && made->v[i].capture == k) {
      return made->v[i].copy;
    }
  }
  const uint32_t copy = cf_fuse(m, wi, ci, k);
  const CfEntry e = {wi, ci, k, copy};
  OPT_PUSH(arena, made->v, made->n, made->cap, CfEntry, e);
  return copy;
}

static bool cf_fuse_at(MirModule *m, MsArena *arena, CfMade *made, const IcKnown *known, uint32_t fi,
                       uint32_t bi, uint32_t ii) {
  const MirInst *at = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
  const uint32_t wi = at->imm.a;
  for (uint32_t k = 0; k < at->nargs; k++) {
    const MirValue captured = at->args[k];
    if (!ic_known_has(known, captured)) {
      continue;
    }
    const uint32_t ci = known->code[captured];
    if (wi == fi || ci == fi || wi >= made->nnamed || made->named[wi] ||
        !cf_fusable(&m->funcs.ptr[wi], &m->funcs.ptr[ci], k)) {
      continue;
    }
    const uint32_t copy = cf_copy(m, arena, made, wi, ci, k);
    if (copy == MIR_NONE) {
      continue;
    }
    MirInst *in = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
    const uint32_t n = known->ncaps[captured];
    MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)in->nargs + n);
    for (uint32_t j = 0; j < k; j++) {
      args[j] = in->args[j];
    }
    for (uint32_t j = 0; j < n; j++) {
      args[k + j] = known->caps[captured][j];
    }
    for (uint32_t j = k + 1; j < in->nargs; j++) {
      args[n + j - 1] = in->args[j];
    }
    in->args = args;
    in->nargs = in->nargs - 1 + n;
    in->imm.a = copy;
    return true;
  }
  return false;
}

static bool cf_fuse_in(MirModule *m, MsArena *arena, CfMade *made, uint32_t fi) {
  const IcKnown known = ic_known_aliased(arena, m, &m->funcs.ptr[fi]);
  if (known.count == 0) {
    return false;
  }
  bool changed = false;
  for (uint32_t b = 0; b < m->funcs.ptr[fi].blocks.len; b++) {
    for (uint32_t i = 0; i < m->funcs.ptr[fi].blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i];
      while (in->op == MOP_ClosureNew && in->imm.tag == MI_FUNC && in->res != MIR_NONE &&
             cf_fuse_at(m, arena, made, &known, fi, b, i)) {
        changed = true;
        in = &m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i];
      }
    }
  }
  if (changed) {
    (void)ic_delete_unused(m, fi);
  }
  return changed;
}

bool opt_inline_fuse_captured(MirModule *m) {
  MsArena arena = ms_arena_new();
  CfMade made = {.named = cf_named_elsewhere(&arena, m), .nnamed = (uint32_t)m->funcs.len};
  bool changed = false;
  const uint32_t count = (uint32_t)m->funcs.len;
  for (uint32_t fi = 0; fi < count; fi++) {
    changed |= cf_fuse_in(m, &arena, &made, fi);
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- constant closure fields and inlining known `call.ind` sites ---- */

static uint32_t ic_capture_free_code(const MirInst *const *defs, MirValue v) {
  while (defs[v] != NULL && defs[v]->op == MOP_Clone) {
    v = defs[v]->args[0];
  }
  const MirInst *d = defs[v];
  if (d != NULL && d->op == MOP_ClosureNew && d->imm.tag == MI_FUNC && d->nargs == 0) {
    return d->imm.a;
  }
  return MIR_NONE;
}

static void ic_fields_scan(OptFieldTab *t, MsArena *arena, const MirModule *m, const MirFunc *f) {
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
      }
      if (in->op != MOP_TypeNew || in->imm.tag != MI_TYPE) {
        continue;
      }
      for (uint32_t k = 0; k < in->nargs; k++) {
        if (mir_ty_data(m, mir_value_ty(f, in->args[k]))->kind == MK_FN) {
          opt_field_tab_note(t, in->imm.a, k, ic_capture_free_code(defs, in->args[k]), false);
        }
      }
    }
  }
}

typedef struct IcInline {
  MirModule *m;
  MsArena *arena;
  uint32_t fi, budget, grown;
  uint32_t *work, nwork, cwork;
} IcInline;

IcKnown ic_known_aliased(MsArena *arena, const MirModule *m, const MirFunc *f) {
  const IcKnown roots = ic_known_closures(arena, m, f);
  if (roots.count == 0) {
    return roots;
  }
  IcKnown known = ic_known_new(arena, (uint32_t)f->values.len);
  const MirValue *alias = ic_aliases(arena, f, &roots);
  for (uint32_t v = 0; v < f->values.len; v++) {
    if (alias[v] != MIR_NONE) {
      ic_known_set(&known, v, roots.code[alias[v]], roots.caps[alias[v]], roots.ncaps[alias[v]]);
    }
  }
  return known;
}

static IcKnown ic_known_with_fields(MsArena *arena, const MirModule *m, const MirFunc *f,
                                    const OptFieldTab *fields) {
  IcKnown known = ic_known_aliased(arena, m, f);
  const MirValue *origin = opt_inline_origin(arena, m, f);
  const MirInst **defs = NULL;
  opt_defs(arena, f, &defs, NULL);
  for (uint32_t v = 0; v < f->values.len; v++) {
    if (!ic_known_has(&known, v) && origin[v] != v && ic_known_has(&known, origin[v])) {
      const MirValue o = origin[v];
      ic_known_set(&known, v, known.code[o], known.caps[o], known.ncaps[o]);
    }
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->res == MIR_NONE || ic_known_has(&known, in->res)) {
        continue;
      }
      uint32_t ty_id = MIR_NONE, fld_id = MIR_NONE;
      if (in->op == MOP_TypeGet && in->imm.tag == MI_FIELD) {
        ty_id = in->imm.a;
        fld_id = in->imm.b;
      } else if (in->op == MOP_Load && in->nargs == 1) {
        const MirInst *p = defs[in->args[0]];
        if (p != NULL && p->op == MOP_PtrField && p->imm.tag == MI_FIELD && p->imm.c == 0) {
          ty_id = p->imm.a;
          fld_id = p->imm.b;
        }
      }
      const uint32_t code = ty_id != MIR_NONE ? opt_field_tab_get(fields, ty_id, fld_id) : MIR_NONE;
      if (code != MIR_NONE) {
        if (known.n == 0) {
          known = ic_known_new(arena, (uint32_t)f->values.len);
        }
        ic_known_set(&known, in->res, code, NULL, 0);
      }
    }
  }
  return known;
}

static bool ic_inline_call(IcInline *w, const IcKnown *known, uint32_t bi, uint32_t ii) {
  MirModule *m = w->m;
  MirFunc *f = &m->funcs.ptr[w->fi];
  MirInst *call = &f->blocks.ptr[bi].insts.ptr[ii];
  const MirValue callee_value = call->args[0];
  if (!ic_known_has(known, callee_value)) {
    return false;
  }
  const uint32_t gi = known->code[callee_value];
  const MirFunc *callee = &m->funcs.ptr[gi];
  const uint32_t size = mir_inst_count(callee);
  const bool big = size > OPT_INLINE_BASE_THRESHOLD;
  if (gi == w->fi || callee->inline_hint == MINL_NEVER || size > OPT_INLINE_SPECIALIZE_MAX_SIZE ||
      w->grown + size > w->budget) {
    return false;
  }
  MirFunc body;
  if (!ic_closure_body(m, callee, &body)) {
    return false;
  }
  w->grown += size;
  const uint32_t ncaps = known->ncaps[callee_value];
  MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)ncaps + call->nargs);
  if (ncaps > 0) {
    __builtin_memcpy(args, known->caps[callee_value], sizeof(MirValue) * ncaps);
  }
  __builtin_memcpy(args + ncaps, call->args + 1, sizeof(MirValue) * (call->nargs - 1));
  call->op = MOP_Call;
  call->imm = (MirImm){.tag = MI_FUNC, .a = gi};
  call->args = args;
  call->nargs = ncaps + call->nargs - 1;
  if (big) {
    body.kind = MFK_NORMAL;
    MsStrBuild plain_name = ms_strbuild_new();
    ms_strbuild_append(&plain_name, ms_names_span(&m->names, callee->name));
    ms_strbuild_printf(&plain_name, ".direct.%u", (unsigned)m->funcs.len);
    body.name = mir_name(m, ms_strbuild_span(&plain_name));
    ms_strbuild_free(&plain_name);
    const uint32_t plain = mir_add_func(m, &body);
    m->funcs.ptr[w->fi].blocks.ptr[bi].insts.ptr[ii].imm.a = plain;
    return true;
  }
  const bool ret_own = mir_needs_drop(m, body.ret) && !body.ret_borrowed;
  const uint32_t cont = opt_inline_at(m, f, bi, ii, &body, ret_own);
  OPT_PUSH(w->arena, w->work, w->nwork, w->cwork, uint32_t, cont);
  return true;
}

static bool ic_inline_block(IcInline *w, const IcKnown *known, uint32_t bi) {
  const MirFunc *f = &w->m->funcs.ptr[w->fi];
  for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
    if (f->blocks.ptr[bi].insts.ptr[ii].op == MOP_CallInd && ic_inline_call(w, known, bi, ii)) {
      return true;
    }
  }
  return false;
}

static bool ic_inline_closures_in(MirModule *m, uint32_t fi, const OptFieldTab *fields) {
  MsArena arena = ms_arena_new();
  IcInline w = {
    .m = m,
    .arena = &arena,
    .fi = fi,
    .budget = mir_inst_count(&m->funcs.ptr[fi]) * OPT_INLINE_GROWTH_FACTOR + OPT_INLINE_GROWTH_SLACK,
  };
  for (uint32_t b = 0; b < m->funcs.ptr[fi].blocks.len; b++) {
    OPT_PUSH(&arena, w.work, w.nwork, w.cwork, uint32_t, b);
  }
  const IcKnown known = ic_known_with_fields(&arena, m, &m->funcs.ptr[fi], fields);
  bool changed = false;
  if (known.count > 0) {
    while (w.nwork > 0) {
      changed |= ic_inline_block(&w, &known, w.work[--w.nwork]);
    }
    changed |= ic_delete_unused(m, fi);
  }
  ms_arena_free(&arena);
  return changed;
}

bool opt_inline_closures(MirModule *m) {
  MsArena arena = ms_arena_new();
  OptFieldTab fields = opt_field_tab_new(&arena, opt_fields_bound(m));
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    ic_fields_scan(&fields, &arena, m, &m->funcs.ptr[fi]);
  }
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    changed |= ic_inline_closures_in(m, fi, &fields);
  }
  ms_arena_free(&arena);
  return changed;
}
