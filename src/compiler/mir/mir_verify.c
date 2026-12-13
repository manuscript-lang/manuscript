/* compiler/mir/mir_verify.c: MIR structural, SSA dominance, CFG, and declaration verifier. */
#include "compiler/mir/mir_internal.h"
#include <stdarg.h>
#include "base/message.h"

void mir_verify_errors_free(MirVerifyErrors *errors) { mir_verify_error_list_free(&errors->errors); ms_arena_free(&errors->arena); }

void mir_verify_error_text(const MirVerifyError *error, MsStrBuild *out) {
  ms_strbuild_append(out, error->func); ms_strbuild_append_text(out, ": ");
  if (error->block != MIR_NONE) ms_strbuild_printf(out, "b%u: ", error->block);
  ms_strbuild_append(out, error->message);
}

typedef struct MvDef { bool defined; uint32_t block; int64_t index; } MvDef;
typedef struct Mv { MirVerifyErrors *errs; const MirModule *m; const MirFunc *f; const bool *drops; MsArena scratch; bool require_locs; uint32_t first; } Mv;

static MsSpan mv_sym(MirVerifyErrors *errs, const MirModule *m, MsName s) { return ms_arena_copy(&errs->arena, ms_names_span(&m->names, s)); }
static void mv_push(MirVerifyErrors *errs, MsSpan func, MirBlock block, const char *fmt, va_list ap) {
  mir_verify_error_list_push(&errs->errors, (MirVerifyError){func, block, ms_message_vformat(&errs->arena, fmt, ap)});
}
static void mv_err_(Mv *v, MirBlock block, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); mv_push(v->errs, mv_sym(v->errs, v->m, v->f->name), block, fmt, ap); va_end(ap);
}
#define mv_err(v, block, ...) mv_err_((v), (block), MS_FMT_ARGS(__VA_ARGS__))
static void mv_mod_err_(MirVerifyErrors *errs, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); mv_push(errs, ms_span_of_text("<module>"), MIR_NONE, fmt, ap); va_end(ap);
}
#define mv_mod_err(errs, ...) mv_mod_err_((errs), MS_FMT_ARGS(__VA_ARGS__))

static void mv_define(Mv *v, MvDef *defs, MirValue x, uint32_t block, int64_t index) {
  if (x >= v->f->values.len) mv_err(v, block, "value %%%u out of range", x);
  else if (defs[x].defined) mv_err(v, block, "%%%u defined twice", x);
  else defs[x] = (MvDef){true, block, index};
}

static bool mv_use_ok(Mv *v, const MvDef *defs, const MirDomTree *dom, MirValue x, MirBlock block, int64_t index, const char *what) {
  if (x >= v->f->values.len || !defs[x].defined) { mv_err(v, block, "%s: use of undefined value %%%u", what, x); return false; }
  const MvDef *d = &defs[x];
  if (d->block == block ? d->index < index : mir_tree_dominates(dom, d->block, block)) return true;
  mv_err(v, block, "%s: %%%u does not dominate its use", what, x); return false;
}

static void mv_check_block(Mv *v, const MvDef *defs, const MirDomTree *dom, MirBlock bi) {
  const MirFunc *f = v->f; const MirBlockData *blk = &f->blocks.ptr[bi];
  for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
    const MirInst *in = &blk->insts.ptr[ii]; const char *name = mir_op_info[in->op].name;
    if (v->require_locs && mir_loc_none(in->loc)) mv_err(v, bi, "%s: missing source location", name);
    if (in->op == MOP_DepthEnter && (bi != 0 || ii != 0)) mv_err(v, bi, "%s: must be first in entry block", name);
    for (uint32_t k = 0; k < in->nargs; k++) (void)mv_use_ok(v, defs, dom, in->args[k], bi, (int64_t)ii, name);
    if ((mir_op_info[in->op].has_result != 0) != (in->res != MIR_NONE)) mv_err(v, bi, "%s: result presence mismatch", name);
  }
  const MirTerm *term = &blk->term; const int64_t at = (int64_t)blk->insts.len; bool ok = true;
  if ((term->kind == MT_CONDBR || term->kind == MT_SWITCH || term->kind == MT_RET) && term->value != MIR_NONE)
    ok &= mv_use_ok(v, defs, dom, term->value, bi, at, "terminator");
  for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
    const MirTarget *t = mir_term_target_const(term, k);
    for (uint32_t a = 0; a < t->nargs; a++) ok &= mv_use_ok(v, defs, dom, t->args[a], bi, at, "terminator");
  }
  if (!ok) return;
  for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
    const MirTarget *t = mir_term_target_const(term, k);
    if (t->block >= f->blocks.len) { mv_err(v, bi, "branch to nonexistent block"); continue; }
    const MirBlockData *dest = &f->blocks.ptr[t->block];
    if (t->nargs != dest->params.len) { mv_err(v, bi, "branch to b%u passes %u args for %u params", t->block, t->nargs, (uint32_t)dest->params.len); continue; }
    for (uint32_t a = 0; a < t->nargs; a++)
      if (f->values.ptr[t->args[a]] != f->values.ptr[dest->params.ptr[a].value]) mv_err(v, bi, "branch to b%u: arg %%%u type mismatch", t->block, t->args[a]);
  }
  if (term->kind == MT_CONDBR && f->values.ptr[term->value] != MIR_BOOL) mv_err(v, bi, "condition must be bool");
  else if (term->kind == MT_SWITCH && f->values.ptr[term->value] != MIR_INT) mv_err(v, bi, "switch value must be int");
  else if (term->kind == MT_RET && (term->value == MIR_NONE ? (MirTy)MIR_VOID : f->values.ptr[term->value]) != f->ret) mv_err(v, bi, "return type mismatch");
}

static void mv_function(MirVerifyErrors *errs, const MirModule *m, const MirFunc *f, const bool *drops, bool require_locs) {
  Mv v = {.errs = errs, .m = m, .f = f, .drops = drops, .require_locs = require_locs, .first = (uint32_t)errs->errors.len};
  if (mir_ty_data(m, f->ret)->kind == MK_ARRAY) mv_err(&v, 0, "array return not supported");
  if (f->blocks.len == 0) { if (f->linkage != ML_IMPORT) mv_err(&v, MIR_NONE, "function has no blocks"); return; }
  const MirBlockData *entry = &f->blocks.ptr[0];
  if (entry->params.len != f->nparams) { mv_err(&v, 0, "entry block params mismatch signature"); return; }
  for (uint32_t i = 0; i < f->nparams; i++) {
    const MirBlockParam *bp = &entry->params.ptr[i]; const MirParam *p = &f->params[i];
    if (bp->value >= f->values.len || f->values.ptr[bp->value] != p->ty || (drops[p->ty] && bp->mode != p->mode)) {
      mv_err(&v, 0, "entry block param differs from signature"); return;
    }
  }
  MvDef *defs = MS_ARENA_NEW_ARRAY(&v.scratch, MvDef, f->values.len + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->params.len; i++) mv_define(&v, defs, blk->params.ptr[i].value, b, -1);
    for (uint32_t i = 0; i < blk->insts.len; i++) if (blk->insts.ptr[i].res != MIR_NONE) mv_define(&v, defs, blk->insts.ptr[i].res, b, (int64_t)i);
  }
  if (v.errs->errors.len == v.first) {
    MirBlock *rpo = NULL; const uint32_t count = mir_rpo(&v.scratch, f, &rpo);
    const MirPreds preds = mir_preds(&v.scratch, f);
    if (mir_preds_count(&preds, 0) > 0) mv_err(&v, 0, "entry block must not have predecessors");
    const MirDomTree dom = mir_dom_tree(&v.scratch, f, rpo, count, mir_dominators(&v.scratch, f, rpo, count, &preds));
    for (uint32_t i = 0; i < count; i++) mv_check_block(&v, defs, &dom, rpo[i]);
  }
  ms_arena_free(&v.scratch);
}

bool mir_verify_module(const MirModule *m, bool require_locs, MirVerifyErrors *out) {
  for (uint32_t i = 0; i < m->vtables.len; i++) {
    const MirVtable *vt = &m->vtables.ptr[i]; const MirIfaceDef *iface = &m->ifaces.ptr[vt->iface];
    if (vt->nmethods != iface->nmethods) { mv_mod_err(out, "vtable %S method count mismatch", mv_sym(out, m, vt->name)); continue; }
    for (uint32_t k = 0; k < vt->nmethods; k++) {
      const MirFunc *f = &m->funcs.ptr[vt->methods[k]]; const MirMethodSig *sig = &iface->methods[k];
      bool ok = f->kind == MFK_METHOD && f->nparams == sig->nparams + 1 && f->ret == sig->ret;
      for (uint32_t p = 0; ok && p < sig->nparams; p++)
        ok = f->params[p + 1].ty == sig->params[p] && (f->params[p + 1].mode == MM_MOVE) == mir_owns(sig->owned, p);
      if (!ok) mv_mod_err(out, "vtable %S: %S does not implement %S", mv_sym(out, m, vt->name), mv_sym(out, m, f->name), mv_sym(out, m, sig->name));
    }
  }
  if (m->entry != MIR_NONE && (m->funcs.ptr[m->entry].nparams != 0 || m->funcs.ptr[m->entry].ret != MIR_INT))
    mv_mod_err(out, "entry %S must be fn() -> int", mv_sym(out, m, m->funcs.ptr[m->entry].name));
  MsArena scratch = ms_arena_new();
  bool *drops = MS_ARENA_NEW_ARRAY(&scratch, bool, m->types.kinds.len + 1);
  for (uint32_t t = 0; t < m->types.kinds.len; t++) drops[t] = mir_needs_drop(m, t);
  for (uint32_t i = 0; i < m->funcs.len; i++) mv_function(out, m, &m->funcs.ptr[i], drops, require_locs);
  ms_arena_free(&scratch);
  return out->errors.len == 0;
}
