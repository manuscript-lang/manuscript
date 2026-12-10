/* cli/lean_export.c: `ms build --emit lean`, a spike. Writes the optimized MIR of the functions whose source path contains
 * `only` as Lean 4 definitions over the prelude in design/lean (`Ms.*`): one fuel-indexed function per block, block
 * parameters and live-in values as arguments. A function using an operation the prelude does not model is skipped and
 * counted, so the output states how much of the program it carries. */
#include <stdio.h>
#include <string.h>

#include "base/alloc.h"
#include "cli/backend.h"
#include "compiler/mir/mir_pipeline.h"
#include "compiler/opt/opt.h"

typedef struct Ex {
  const MirModule *m;
  const MirFunc *f;
  MsStrBuild *out;
  uint32_t nv, nb;
  uint8_t *needs; /* nb * nv: values block b needs from its callers */
} Ex;

static const MirTyData *vty(const Ex *x, MirValue v) { return mir_ty_data(x->m, x->f->values.ptr[v]); }

/* The Lean type of a value, or NULL when the prelude has no model of it. */
static const char *lean_ty(const Ex *x, MirTy t) {
  const MirTyData *d = mir_ty_data(x->m, t);
  switch (d->kind) {
  case MK_BOOL: return "Bool";
  case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32: return "Int";
  case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64: return "Nat";
  case MK_LIST: return mir_ty_data(x->m, d->elem)->kind == MK_INT ? "Array Int" : NULL;
  default: return NULL;
  }
}

static bool is_uint(const Ex *x, MirValue v) { return vty(x, v)->kind == MK_UINT64; }

/* Operations that carry no value semantics here: ownership and cleanup, erased in the pure model. */
static bool erased(MirOp op) {
  return op == MOP_Drop || op == MOP_DropIf || op == MOP_Forget || op == MOP_ListRelease || op == MOP_Free;
}

/* The Lean text of a value-producing instruction; NULL when unmodeled. `monadic` says it can fault. */
static const char *op_fn(const Ex *x, const MirInst *i, bool *monadic) {
  *monadic = false;
  const bool u = i->nargs > 0 && is_uint(x, i->args[0]);
  switch ((MirOp)i->op) {
  case MOP_UAddChk: *monadic = true; return "uaddChk";
  case MOP_USubChk: *monadic = true; return "usubChk";
  case MOP_UMulChk: *monadic = true; return "umulChk";
  case MOP_IAddChk: *monadic = true; return "iaddChk";
  case MOP_ISubChk: *monadic = true; return "isubChk";
  case MOP_IMulChk: *monadic = true; return "imulChk";
  case MOP_UDivChk: *monadic = true; return "udivChk";
  case MOP_URemChk: *monadic = true; return "uremChk";
  case MOP_SDivChk: *monadic = true; return "sdivChk";
  case MOP_SRemChk: *monadic = true; return "sremChk";
  case MOP_ListGet: *monadic = true; return "listGet";
  case MOP_IAdd: return u ? "uaddW" : NULL;
  case MOP_ISub: return u ? "usubW" : NULL;
  case MOP_IMul: return u ? "umulW" : NULL;
  case MOP_ListLen: return "listLen";
  case MOP_Conv: return i->res == MIR_NONE ? NULL
                      : (u ? "u2i" : (vty(x, i->res)->kind == MK_UINT64 ? "i2u" : NULL));
  default: return NULL;
  }
}

static const char *cmp_text(MirCc cc) {
  switch (cc) {
  case MCC_EQ: return "=="; case MCC_NE: return "!="; case MCC_LT: case MCC_ULT: return "<";
  case MCC_LE: case MCC_ULE: return "<="; case MCC_GT: case MCC_UGT: return ">"; default: return ">=";
  }
}

/* Why `f` cannot be exported: the first unmodeled thing in it, or NULL. */
static const char *unmodeled(const Ex *x) {
  for (size_t v = 0; v < x->f->values.len; v++) {
    const MirTyData *d = mir_ty_data(x->m, x->f->values.ptr[v]);
    if (d->kind != MK_VOID && lean_ty(x, x->f->values.ptr[v]) == NULL) return "a value type";
  }
  for (size_t b = 0; b < x->f->blocks.len; b++) {
    const MirBlockData *bd = &x->f->blocks.ptr[b];
    for (size_t k = 0; k < bd->insts.len; k++) {
      const MirInst *i = &bd->insts.ptr[k];
      bool mon;
      switch ((MirOp)i->op) {
      case MOP_IConst: case MOP_BConst: case MOP_FaultSite: case MOP_ICmp: case MOP_Undef: case MOP_VoidConst: break;
      default:
        if (!erased((MirOp)i->op) && op_fn(x, i, &mon) == NULL) return mir_op_info[i->op].name;
      }
    }
    if (bd->term.kind == MT_SWITCH) return "switch";
  }
  return NULL;
}

/* `-- uses NAME | op op ... | kind kind ...`: every distinct operation and value-type kind of a function, for the coverage count. */
static void uses_line(const Ex *x, MsSpan fname) {
  static const char *const kinds[] = {"void", "bool", "int", "float", "int8", "int16", "int32", "float32", "uint8", "uint16",
                                      "uint32", "uint64", "str", "bytes", "ptr", "record", "alt", "list", "obj", "fn", "iface", "array"};
  uint8_t ops[MOP_COUNT] = {0};
  uint8_t kseen[22] = {0};
  for (size_t b = 0; b < x->f->blocks.len; b++)
    for (size_t k = 0; k < x->f->blocks.ptr[b].insts.len; k++) ops[x->f->blocks.ptr[b].insts.ptr[k].op] = 1;
  for (size_t v = 0; v < x->f->values.len; v++) {
    const MirTyData *d = mir_ty_data(x->m, x->f->values.ptr[v]);
    kseen[d->kind] = 1;
    if (d->kind == MK_LIST) kseen[mir_ty_data(x->m, d->elem)->kind] |= 2;
  }
  ms_strbuild_printf(x->out, "-- uses %.*s |", (int)fname.len, fname.ptr);
  for (int o = 0; o < MOP_COUNT; o++) if (ops[o]) ms_strbuild_printf(x->out, " %s", mir_op_info[o].name);
  ms_strbuild_append_text(x->out, " |");
  for (int k = 0; k < 22; k++) if (kseen[k] & 1) ms_strbuild_printf(x->out, " %s", kinds[k]);
  ms_strbuild_append_text(x->out, " |");
  for (size_t b = 0; b < x->f->blocks.len; b++)
    for (size_t k = 0; k < x->f->blocks.ptr[b].insts.len; k++) {
      const MirInst *i = &x->f->blocks.ptr[b].insts.ptr[k];
      if (i->op == MOP_Call && i->imm.a < x->m->funcs.len) {
        const MsSpan cn = ms_names_span(&x->m->names, x->m->funcs.ptr[i->imm.a].name);
        ms_strbuild_printf(x->out, " ->%.*s", (int)cn.len, cn.ptr);
      }
      if (i->op == MOP_CallRt && i->imm.a < x->m->externs.len) {
        const MsSpan en = ms_names_span(&x->m->names, x->m->externs.ptr[i->imm.a].name);
        ms_strbuild_printf(x->out, " rt:%.*s", (int)en.len, en.ptr);
      }
    }
  ms_strbuild_append_byte(x->out, '\n');
}

static void name(MsStrBuild *o, MirValue v) { ms_strbuild_printf(o, "v%u", v); }

static void target(const Ex *x, const char *fname, const MirTarget *t, int ind) {
  MsStrBuild *o = x->out;
  for (int k = 0; k < ind; k++) ms_strbuild_append_text(o, "  ");
  ms_strbuild_printf(o, "%s_b%u fuel", fname, t->block);
  for (uint32_t v = 0; v < x->nv; v++) if (x->needs[(size_t)t->block * x->nv + v]) { ms_strbuild_append_byte(o, ' '); name(o, v); }
  for (uint32_t k = 0; k < t->nargs; k++) { ms_strbuild_append_byte(o, ' '); name(o, t->args[k]); }
  ms_strbuild_append_byte(o, '\n');
}

static bool is_defined_by(const MirBlockData *bd, MirValue v, MirOp op) {
  for (size_t k = 0; k < bd->insts.len; k++) if (bd->insts.ptr[k].res == v && bd->insts.ptr[k].op == op) return true;
  return false;
}

static bool is_fault_flag(const MirBlockData *bd, MirValue v) {
  for (size_t k = 0; k < bd->insts.len; k++) if (bd->insts.ptr[k].op == MOP_FaultSite && bd->insts.ptr[k].res == v) return true;
  return false;
}

static void use_of(const MirInst *i, const MirBlockData *bd, uint8_t *used) {
  (void)bd;
  for (uint32_t a = 0; a < i->nargs; a++) used[i->args[a]] = 1;
}

/* free[b] = values b (or what it jumps to) reads that it neither defines nor receives as a parameter. */
static void compute_free(Ex *x) {
  const MirFunc *f = x->f;
  uint8_t *def = ms_alloc_zeroed((size_t)x->nb * x->nv);
  x->needs = ms_alloc_zeroed((size_t)x->nb * x->nv);
  for (uint32_t b = 0; b < x->nb; b++) {
    const MirBlockData *bd = &f->blocks.ptr[b];
    for (size_t k = 0; k < bd->params.len; k++) def[(size_t)b * x->nv + bd->params.ptr[k].value] = 1;
    for (size_t k = 0; k < bd->insts.len; k++) if (bd->insts.ptr[k].res != MIR_NONE) def[(size_t)b * x->nv + bd->insts.ptr[k].res] = 1;
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t b = 0; b < x->nb; b++) {
      const MirBlockData *bd = &f->blocks.ptr[b];
      uint8_t *used = ms_alloc_zeroed(x->nv);
      for (size_t k = 0; k < bd->insts.len; k++) use_of(&bd->insts.ptr[k], bd, used);
      const MirTerm *t = &bd->term;
      if (t->value != MIR_NONE) used[t->value] = 1;
      const MirTarget *ts[2] = {t->kind == MT_BR || t->kind == MT_CONDBR ? &t->a : NULL, t->kind == MT_CONDBR ? &t->b : NULL};
      for (int s = 0; s < 2; s++) {
        if (ts[s] == NULL) continue;
        for (uint32_t k = 0; k < ts[s]->nargs; k++) used[ts[s]->args[k]] = 1;
        for (uint32_t v = 0; v < x->nv; v++) if (x->needs[(size_t)ts[s]->block * x->nv + v]) used[v] = 1;
      }
      for (uint32_t v = 0; v < x->nv; v++) {
        if (used[v] && !def[(size_t)b * x->nv + v] && !x->needs[(size_t)b * x->nv + v]) { x->needs[(size_t)b * x->nv + v] = 1; changed = true; }
      }
      ms_free(used);
    }
  }
  ms_free(def);
}

static void emit_function(Ex *x, MsSpan fname) {
  MsStrBuild *o = x->out;
  const MirFunc *f = x->f;
  char fn[128];
  (void)snprintf(fn, sizeof fn, "%.*s", (int)fname.len, fname.ptr);
  for (char *c = fn; *c; c++) if (*c == '.' || *c == '@' || *c == '[' || *c == ']' || *c == ',' || *c == ' ') *c = '_';
  x->nv = (uint32_t)f->values.len;
  x->nb = (uint32_t)f->blocks.len;
  compute_free(x);
  ms_strbuild_append_text(o, "mutual\n");
  for (uint32_t b = 0; b < x->nb; b++) {
    const MirBlockData *bd = &f->blocks.ptr[b];
    ms_strbuild_printf(o, "def %s_b%u (fuel : Nat)", fn, b);
    for (uint32_t v = 0; v < x->nv; v++) if (x->needs[(size_t)b * x->nv + v]) { ms_strbuild_printf(o, " (v%u : %s)", v, lean_ty(x, f->values.ptr[v])); }
    for (size_t k = 0; k < bd->params.len; k++) ms_strbuild_printf(o, " (v%u : %s)", bd->params.ptr[k].value, lean_ty(x, f->values.ptr[bd->params.ptr[k].value]));
    const char *ret = f->ret != 0 && lean_ty(x, f->ret) ? lean_ty(x, f->ret) : "Nat";
    ms_strbuild_printf(o, " : M %s :=\n  match fuel with\n  | 0 => none\n  | fuel+1 => do\n", ret);
    for (size_t k = 0; k < bd->insts.len; k++) {
      const MirInst *i = &bd->insts.ptr[k];
      bool mon;
      if (i->op == MOP_FaultSite || erased((MirOp)i->op) || i->op == MOP_VoidConst || i->op == MOP_Undef) continue;
      ms_strbuild_append_text(o, "    let ");
      name(o, i->res);
      if (i->op == MOP_IConst) {
        ms_strbuild_printf(o, " : %s := %lld\n", lean_ty(x, f->values.ptr[i->res]), (long long)i->imm.i);
      } else if (i->op == MOP_BConst) {
        ms_strbuild_printf(o, " := %s\n", i->imm.a ? "true" : "false");
      } else if (i->op == MOP_ICmp) {
        ms_strbuild_append_text(o, " := decide ("); name(o, i->args[0]);
        ms_strbuild_printf(o, " %s ", cmp_text((MirCc)i->imm.a)); name(o, i->args[1]); ms_strbuild_append_text(o, ")\n");
      } else {
        const char *fnm = op_fn(x, i, &mon);
        ms_strbuild_append_text(o, mon ? " ← " : " := ");
        ms_strbuild_append_text(o, fnm);
        for (uint32_t a = 0; a < i->nargs; a++) { ms_strbuild_append_byte(o, ' '); name(o, i->args[a]); }
        ms_strbuild_append_byte(o, '\n');
      }
    }
    const MirTerm *t = &bd->term;
    if (t->kind == MT_RET && t->value != MIR_NONE && is_defined_by(bd, t->value, MOP_Undef)) ms_strbuild_append_text(o, "    some .fault\n");
    else if (t->kind == MT_RET) { ms_strbuild_append_text(o, "    pure "); if (t->value != MIR_NONE) name(o, t->value); else ms_strbuild_append_text(o, "0"); ms_strbuild_append_byte(o, '\n'); }
    else if (t->kind == MT_FAULT) ms_strbuild_append_text(o, "    some .fault\n");
    else if (t->kind == MT_UNREACHABLE) ms_strbuild_append_text(o, "    none\n");
    else if (t->kind == MT_BR) target(x, fn, &t->a, 2);
    else if (t->kind == MT_CONDBR && is_fault_flag(bd, t->value)) target(x, fn, &t->b, 2);
    else if (t->kind == MT_CONDBR) {
      ms_strbuild_append_text(o, "    if "); name(o, t->value); ms_strbuild_append_text(o, " then\n");
      target(x, fn, &t->a, 3); ms_strbuild_append_text(o, "    else\n"); target(x, fn, &t->b, 3);
    }
  }
  ms_strbuild_append_text(o, "end\n\n");
  ms_free(x->needs);
}

bool ms_backend_lean(MsCheckProgram *program, uint32_t entry_module, bool tests, MsSpan only, MsStrBuild *out,
                     MsStrBuild *why) {
  MirModule module;
  mir_module_init(&module);
  bool ok = ms_backend_lower_prepared(program, entry_module, tests, &module, why);
  ok = ok && mir_optimize(&module, true, why);
  unsigned exported = 0, skipped = 0;
  if (ok) ms_strbuild_append_text(out, "import Prelude\nopen Ms\n\n");
  for (size_t fi = 0; ok && fi < module.funcs.len; fi++) {
    const MirFunc *f = &module.funcs.ptr[fi];
    if (f->glue || f->loc.file == MIR_NONE || f->loc.file >= module.files.len) continue;
    size_t at = 0;
    if (only.len != 0 && !ms_span_find(module.files.ptr[f->loc.file], only, &at)) continue;
    Ex x = {.m = &module, .f = f, .out = out};
    const MsSpan fname = ms_names_span(&module.names, f->name);
    uses_line(&x, fname);
    const char *why_not = unmodeled(&x);
    if (why_not != NULL) {
      ms_strbuild_printf(out, "-- skipped %.*s: %s is not modeled\n\n", (int)fname.len, fname.ptr, why_not);
      skipped++;
      continue;
    }
    ms_strbuild_printf(out, "-- exported %.*s\n", (int)fname.len, fname.ptr);
    emit_function(&x, fname);
    exported++;
  }
  if (ok) ms_strbuild_printf(out, "-- exported %u functions, skipped %u\n", exported, skipped);
  mir_module_free(&module);
  return ok;
}
