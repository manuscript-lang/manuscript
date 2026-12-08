/* The closure half of `inline`: devirtualises/inlines `call.ind` on known closures, deletes dead
 * plain-data closures, turns non-escaping closure bodies into plain functions, fuses nested
 * closures (`opt_inline_fuse_captured`), and specialises closure/sort-thunk callees. */
#include "compiler/opt/opt_internal.h"

enum { IC_SPECIALIZE_ROUNDS = 4 };

typedef struct IcKnown {
  uint32_t n, count;
  uint32_t *code, *ncaps;
  const MirValue **caps;
} IcKnown;

/* ---- known closures built in a function ---- */

static IcKnown ic_known_new(MsArena *arena, uint32_t nvalues) {
  return (IcKnown){
    .n = nvalues,
    .code = opt_new_u32_none(arena, nvalues),
    .caps = MS_ARENA_NEW_ARRAY(arena, const MirValue *, nvalues),
    .ncaps = MS_ARENA_NEW_ARRAY(arena, uint32_t, nvalues),
  };
}

static bool ic_known_has(const IcKnown *k, MirValue v) { return v < k->n && k->code[v] != MIR_NONE; }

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
      for (uint32_t a = 0; a < in->nargs && plain; a++) {
        plain = !mir_needs_drop(m, mir_value_ty(f, in->args[a]));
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

static MirValue *ic_aliases(MsArena *arena, const MirFunc *f, const IcKnown *roots) {
  MirValue *alias = MS_ARENA_NEW_ARRAY(arena, MirValue, f->values.len);
  for (uint32_t v = 0; v < f->values.len; v++) {
    alias[v] = ic_known_has(roots, v) ? v : MIR_NONE;
  }
  const OptIncoming in = opt_incoming_args(arena, f);
  for (bool grew = true; grew;) {
    grew = false;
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
    grew |= opt_propagate_param_vals(f, &in, alias);
  }
  return alias;
}

static IcKnown ic_known_aliased(MsArena *arena, const MirModule *m, const MirFunc *f) {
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

static bool ic_delete_unused(MirModule *m, uint32_t fi) {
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
  bool changed = false;
  for (uint32_t b = 1; b < f->blocks.len; b++) {
    for (uint32_t j = 0; j < f->blocks.ptr[b].params.len; j++) {
      const bool dead = ic_dead(&d, f->blocks.ptr[b].params.ptr[j].value);
      d.dead_param[d.base[b] + j] = dead;
      changed |= dead;
    }
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b];
    uint32_t kept = 0;
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      const bool gone = ((inst->op == MOP_ClosureNew || inst->op == MOP_Clone) && inst->res != MIR_NONE &&
                         ic_dead(&d, inst->res)) ||
                        (inst->op == MOP_Drop && ic_dead(&d, inst->args[0]));
      if (!gone) {
        blk->insts.ptr[kept++] = *inst;
      }
    }
    changed |= kept != blk->insts.len;
    blk->insts.len = kept;
  }
  opt_drop_block_params(m, f, d.base, d.dead_param);
  ms_arena_free(&arena);
  return changed;
}

/* ---- closure body and parameter splicing ---- */

static bool ic_closure_usable(const MirFunc *f) {
  if (f->kind != MFK_CLOSURE || f->blocks.len == 0) {
    return false;
  }
  const MirValue env = f->blocks.ptr[0].params.ptr[0].value;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (!(in->op == MOP_ClosureCap && in->imm.tag == MI_IDX && in->res != MIR_NONE) && opt_inst_uses(in, env)) {
        return false;
      }
    }
    if (opt_term_uses(&f->blocks.ptr[b].term, env)) {
      return false;
    }
  }
  return true;
}

static void ic_splice_params(MirModule *m, MirFunc *f, const MirTy *tys, const MirValue *caps,
                             uint32_t nc, uint32_t at) {
  MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, (size_t)f->nparams + nc);
  MirBlockData *entry = &f->blocks.ptr[0];
  MirBlockParam *bparams = MS_ARENA_NEW_ARRAY(&m->arena, MirBlockParam, (size_t)entry->params.len + nc);
  uint32_t n = 0;
  for (uint32_t j = 0; j < f->nparams; j++) {
    if (j == at) {
      for (uint32_t k = 0; k < nc; k++) {
        params[n] = (MirParam){tys[k], MM_BORROW};
        bparams[n++] = (MirBlockParam){caps[k], MM_BORROW};
      }
      continue;
    }
    params[n] = f->params[j];
    bparams[n++] = entry->params.ptr[j];
  }
  f->params = params;
  f->nparams = n;
  opt_block_set_params(entry, bparams, n);
}

static bool ic_closure_body(MirModule *m, const MirFunc *f, MirFunc *out) {
  if (!ic_closure_usable(f)) {
    return false;
  }
  opt_func_deep_clone(m, f, out);
  out->linkage = ML_INTERNAL;
  MsArena arena = ms_arena_new();
  OptSubst sub = opt_subst_new(&arena, (uint32_t)f->values.len);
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
        opt_subst_set(&sub, in->res, cap[in->imm.a]);
      } else {
        blk->insts.ptr[kept++] = *in;
      }
    }
    blk->insts.len = kept;
  }
  opt_subst_apply(out, &sub);
  ic_splice_params(m, out, f->captures, cap, f->ncaptures, 0);
  ms_arena_free(&arena);
  return true;
}

/* ---- fusing captured closures (`opt_inline_fuse_captured`) ---- */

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
  for (uint32_t b = 0; b < w->blocks.len; b++) {
    for (uint32_t i = 0; i < w->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &w->blocks.ptr[b].insts.ptr[i];
      for (uint32_t a = 0; a < in->nargs; a++) {
        if (in->args[a] == cap && !(in->op == MOP_CallInd && a == 0)) {
          return MIR_NONE;
        }
      }
    }
    if (opt_term_uses(&w->blocks.ptr[b].term, cap)) {
      return MIR_NONE;
    }
  }
  return cap;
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
      in.op = MOP_Call;
      in.imm = (MirImm){.tag = MI_FUNC, .a = plain};
      in.args = opt_splice_vals(m, in.args, in.nargs, 0, inner, n);
      in.nargs = in.nargs - 1 + n;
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
  const MirFunc *w = &m->funcs.ptr[wi], *c = &m->funcs.ptr[ci];
  const uint32_t n = c->ncaptures;
  const MirValue cap = cf_called_capture(w, k);
  MirFunc out;
  opt_func_deep_clone(m, w, &out);
  out.linkage = ML_INTERNAL;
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

typedef struct CfMade {
  OptCache cache;
  uint32_t nnamed;
  const bool *named;
} CfMade;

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
    const uint64_t key[3] = {wi, ci, k};
    uint32_t copy = opt_cache_get(&made->cache, key, 3);
    if (copy == MIR_NONE) {
      copy = cf_fuse(m, wi, ci, k);
      opt_cache_put(arena, &made->cache, key, 3, copy);
    }
    if (copy == MIR_NONE) {
      continue;
    }
    MirInst *in = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
    const uint32_t n = known->ncaps[captured];
    in->args = opt_splice_vals(m, in->args, in->nargs, k, known->caps[captured], n);
    in->nargs = in->nargs - 1 + n;
    in->imm.a = copy;
    return true;
  }
  return false;
}

bool opt_inline_fuse_captured(MirModule *m) {
  MsArena arena = ms_arena_new();
  CfMade made = {.named = cf_named_elsewhere(&arena, m), .nnamed = (uint32_t)m->funcs.len};
  bool changed = false;
  const uint32_t count = (uint32_t)m->funcs.len;
  for (uint32_t fi = 0; fi < count; fi++) {
    const IcKnown known = ic_known_aliased(&arena, m, &m->funcs.ptr[fi]);
    if (known.count == 0) {
      continue;
    }
    bool fn_changed = false;
    for (uint32_t b = 0; b < m->funcs.ptr[fi].blocks.len; b++) {
      for (uint32_t i = 0; i < m->funcs.ptr[fi].blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i];
        while (in->op == MOP_ClosureNew && in->imm.tag == MI_FUNC && in->res != MIR_NONE &&
               cf_fuse_at(m, &arena, &made, &known, fi, b, i)) {
          fn_changed = true;
          in = &m->funcs.ptr[fi].blocks.ptr[b].insts.ptr[i];
        }
      }
    }
    if (fn_changed) {
      (void)ic_delete_unused(m, fi);
      changed = true;
    }
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- inlining known `call.ind` sites (with constant closure fields) ---- */

typedef struct IcInline {
  MirModule *m;
  MsArena *arena;
  uint32_t fi, budget, grown, nwork, cwork;
  uint32_t *work;
} IcInline;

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
  call->op = MOP_Call;
  call->imm = (MirImm){.tag = MI_FUNC, .a = gi};
  call->args = opt_splice_vals(m, call->args, call->nargs, 0, known->caps[callee_value], ncaps);
  call->nargs = call->nargs - 1 + ncaps;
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
      const uint32_t bi = w.work[--w.nwork];
      const MirFunc *f = &m->funcs.ptr[fi];
      for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        if (f->blocks.ptr[bi].insts.ptr[ii].op == MOP_CallInd && ic_inline_call(&w, &known, bi, ii)) {
          changed = true;
          break;
        }
      }
    }
    changed |= ic_delete_unused(m, fi);
  }
  ms_arena_free(&arena);
  return changed;
}

bool opt_inline_closures(MirModule *m) {
  MsArena arena = ms_arena_new();
  const OptFieldTab fields = opt_inline_field_scan(&arena, m, (uint32_t)m->funcs.len, true);
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    changed |= ic_inline_closures_in(m, fi, &fields);
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- specialising closure arguments ---- */

typedef struct IcSpecialize {
  MirModule *m;
  MsArena *arena;
  OptCache made;
  uint32_t spent, ncyc;
  const bool *cyc;
  OptInlineGraph graph;
} IcSpecialize;

static bool ic_has_call_ind(const MirModule *m, const MirFunc *f) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->op == MOP_CallInd) {
        return true;
      }
      for (uint32_t a = 0; in->op == MOP_Call && a < in->nargs; a++) {
        for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) {
          if (in->args[a] == f->blocks.ptr[0].params.ptr[p].value &&
              mir_ty_data(m, mir_value_ty(f, in->args[a]))->kind == MK_FN) {
            return true;
          }
        }
      }
    }
  }
  return false;
}

static bool ic_specializable(const IcSpecialize *s, uint32_t fi, uint32_t ci) {
  const MirFunc *callee = &s->m->funcs.ptr[ci];
  bool only_self = true;
  for (uint32_t k = 0; ci < s->ncyc && s->cyc[ci] && k < opt_inline_degree(&s->graph, ci) && only_self; k++) {
    const uint32_t to = opt_inline_edge(&s->graph, ci, k);
    only_self = to == ci || to >= s->ncyc || !s->cyc[to];
  }
  return ci != fi && !(ci < s->ncyc && s->cyc[ci] && !only_self) && callee->kind == MFK_NORMAL &&
         callee->inline_hint != MINL_NEVER &&
         mir_inst_count(callee) <= OPT_INLINE_SPECIALIZE_MAX_SIZE && ic_has_call_ind(s->m, callee);
}

static uint32_t ic_specialized(IcSpecialize *s, uint32_t c, uint32_t g, uint32_t i) {
  const uint64_t key[3] = {c, g, i};
  const uint32_t have = opt_cache_get(&s->made, key, 3);
  if (have != MIR_NONE) {
    return have;
  }
  MirFunc f;
  MirModule *m = s->m;
  opt_func_deep_clone(m, &m->funcs.ptr[c], &f);
  f.linkage = ML_INTERNAL;
  const MirFunc *code = &m->funcs.ptr[g];
  const MirValue old = f.blocks.ptr[0].params.ptr[i].value;
  const MirValue k = mir_new_value(&f, mir_value_ty(&f, old));
  MirValue *caps = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)code->ncaptures + 1);
  for (uint32_t idx = 0; idx < code->ncaptures; idx++) {
    caps[idx] = mir_new_value(&f, code->captures[idx]);
  }
  ic_splice_params(m, &f, code->captures, caps, code->ncaptures, i);
  mir_func_replace_uses(&f, old, k);
  for (uint32_t b = 0; b < f.blocks.len; b++) {
    if (f.blocks.ptr[b].term.kind == MT_RET) {
      const MirInst drop = opt_inst_make(m, MOP_Drop, &k, 1, (MirImm){0}, MIR_NONE, f.blocks.ptr[b].term_loc);
      mir_block_insert(&f.blocks.ptr[b], (uint32_t)f.blocks.ptr[b].insts.len, &drop);
    }
  }
  const MirInst make =
    opt_inst_make(m, MOP_ClosureNew, caps, code->ncaptures, (MirImm){.tag = MI_FUNC, .a = g}, k, f.loc);
  mir_block_insert(&f.blocks.ptr[0], mir_entry_insert_at(&f), &make);
  const uint32_t size = mir_inst_count(&f);
  if (s->spent + size > OPT_INLINE_SPECIALIZE_BUDGET) {
    mir_func_release(&f);
    return MIR_NONE;
  }
  s->spent += size;
  const uint32_t id = mir_add_func(m, &f);
  opt_cache_put(s->arena, &s->made, key, 3, id);
  return id;
}

static bool ic_pick_arg(const MirModule *m, const IcKnown *known, const MirInst *call,
                        const MirFunc *callee, uint32_t *index) {
  for (uint32_t i = 0; i < call->nargs; i++) {
    if (!ic_known_has(known, call->args[i])) {
      continue;
    }
    const MirFunc *code = &m->funcs.ptr[known->code[call->args[i]]];
    if (callee->params[i].mode == MM_BORROW && code->inline_hint != MINL_NEVER &&
        mir_inst_count(code) <= OPT_INLINE_SPECIALIZE_MAX_SIZE && ic_closure_usable(code)) {
      *index = i;
      return true;
    }
  }
  return false;
}

static bool ic_specialize_in(IcSpecialize *s, uint32_t fi) {
  MirModule *m = s->m;
  MsArena arena = ms_arena_new();
  const IcKnown known = ic_known_aliased(&arena, m, &m->funcs.ptr[fi]);
  bool changed = false;
  for (uint32_t bi = 0; known.count > 0 && bi < m->funcs.ptr[fi].blocks.len; bi++) {
    for (uint32_t ii = 0; ii < m->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
      uint32_t i = 0;
      if (inst->op != MOP_Call || inst->imm.tag != MI_FUNC || !ic_specializable(s, fi, inst->imm.a) ||
          !ic_pick_arg(m, &known, inst, &m->funcs.ptr[inst->imm.a], &i)) {
        continue;
      }
      const MirValue arg = inst->args[i];
      const uint32_t spec = ic_specialized(s, inst->imm.a, known.code[arg], i);
      if (spec == MIR_NONE) {
        continue;
      }
      MirInst *call = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
      call->imm.a = spec;
      call->args = opt_splice_vals(m, call->args, call->nargs, i, known.caps[arg], known.ncaps[arg]);
      call->nargs = call->nargs - 1 + known.ncaps[arg];
      changed = true;
    }
  }
  if (changed) {
    (void)ic_delete_unused(m, fi);
  }
  ms_arena_free(&arena);
  return changed;
}

bool opt_inline_specialize_closure_args(MirModule *m) {
  MsArena arena = ms_arena_new();
  IcSpecialize s = {.m = m, .arena = &arena};
  bool changed = false;
  for (uint32_t round = 0; round < IC_SPECIALIZE_ROUNDS; round++) {
    const OptInlineGraph g = opt_inline_direct_graph(&arena, m);
    s.cyc = opt_inline_cyclic(&arena, &g);
    s.ncyc = g.n;
    s.graph = g;
    bool any = false;
    const uint32_t nfuncs = (uint32_t)m->funcs.len;
    for (uint32_t fi = 0; fi < nfuncs; fi++) {
      any |= ic_specialize_in(&s, fi);
    }
    changed |= any;
    if (!any) {
      break;
    }
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- runtime sort comparators ---- */

typedef struct IcSortEdit {
  MirValue addr;
  uint32_t thunk, code;
} IcSortEdit;

static bool ic_specialized_thunk(MirModule *m, uint32_t thunk, uint32_t g, MirFunc *t) {
  const MirFunc *code = &m->funcs.ptr[g];
  if (code->kind != MFK_CLOSURE || code->inline_hint == MINL_NEVER) {
    return false;
  }
  opt_func_deep_clone(m, &m->funcs.ptr[thunk], t);
  t->linkage = ML_INTERNAL;
  MsStrBuild full = ms_strbuild_new();
  ms_strbuild_append_text(&full, "sort.cmp.");
  ms_strbuild_append(&full, ms_names_span(&m->names, code->name));
  t->name = mir_name(m, ms_strbuild_span(&full));
  ms_strbuild_free(&full);
  t->sort = MSORT_SPECIALIZED;
  MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, (size_t)t->nparams + 1);
  __builtin_memcpy(params, t->params, sizeof(MirParam) * t->nparams);
  params[0].ty = MIR_PTR;
  t->params = params;
  const MirValue env = t->blocks.ptr[0].params.ptr[0].value;
  t->values.ptr[env] = MIR_PTR;
  for (uint32_t bi = 0; bi < t->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < t->blocks.ptr[bi].insts.len; ii++) {
      MirInst *call = &t->blocks.ptr[bi].insts.ptr[ii];
      if (call->op != MOP_CallInd || call->args[0] != env) {
        continue;
      }
      call->op = MOP_Call;
      call->imm = (MirImm){.tag = MI_FUNC, .a = g};
      if (mir_inst_count(code) <= OPT_INLINE_BASE_THRESHOLD && code->ncaptures == 0) {
        (void)opt_inline_at(m, t, bi, ii, code, mir_needs_drop(m, code->ret) && !code->ret_borrowed);
      }
      return true;
    }
  }
  return false;
}

bool opt_inline_specialize_sort_thunks(MirModule *m) {
  MsArena arena = ms_arena_new();
  OptCache made = {0};
  bool changed = false;
  const uint32_t nfuncs = (uint32_t)m->funcs.len;
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const MirFunc *f = &m->funcs.ptr[fi];
    uint32_t *thunks = opt_new_u32_none(&arena, f->values.len);
    uint32_t *codes = opt_new_u32_none(&arena, f->values.len);
    bool any_thunk = false, any_code = false;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        if (in->res == MIR_NONE || in->imm.tag != MI_FUNC) {
          continue;
        }
        if (in->op == MOP_ClosureNew) {
          codes[in->res] = in->imm.a;
          any_code = true;
        } else if (in->op == MOP_FuncAddr && m->funcs.ptr[in->imm.a].sort == MSORT_GENERIC) {
          thunks[in->res] = in->imm.a;
          any_thunk = true;
        }
      }
    }
    if (!any_thunk || !any_code) {
      continue;
    }
    IcSortEdit *edits = NULL;
    uint32_t n = 0, cap = 0;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
        for (uint32_t w = 0; in->op == MOP_CallRt && w + 1 < in->nargs; w++) {
          if (thunks[in->args[w]] != MIR_NONE && codes[in->args[w + 1]] != MIR_NONE) {
            OPT_PUSH(&arena, edits, n, cap, IcSortEdit,
                     ((IcSortEdit){in->args[w], thunks[in->args[w]], codes[in->args[w + 1]]}));
          }
        }
      }
    }
    for (uint32_t e = 0; e < n; e++) {
      const uint64_t key[2] = {edits[e].thunk, edits[e].code};
      uint32_t spec = opt_cache_get(&made, key, 2);
      MirFunc thunk;
      if (spec == MIR_NONE && !ic_specialized_thunk(m, edits[e].thunk, edits[e].code, &thunk)) {
        continue;
      }
      if (spec == MIR_NONE) {
        spec = mir_add_func(m, &thunk);
        opt_cache_put(&arena, &made, key, 2, spec);
      }
      MirFunc *mf = &m->funcs.ptr[fi];
      for (uint32_t b = 0; b < mf->blocks.len; b++) {
        for (uint32_t i = 0; i < mf->blocks.ptr[b].insts.len; i++) {
          MirInst *in = &mf->blocks.ptr[b].insts.ptr[i];
          if (in->res == edits[e].addr) {
            in->imm.a = spec;
            changed = true;
          }
        }
      }
    }
  }
  ms_arena_free(&arena);
  return changed;
}
