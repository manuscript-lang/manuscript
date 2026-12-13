/* compiler/mir/mir_print.c: MIR type and module/function text dump (`ms build --emit mir`). */
#include "compiler/mir/mir.h"
#include "base/fmt.h"
#include "base/strbuild.h"

static void put(MsStrBuild *out, const char *s) { ms_strbuild_append_text(out, s); }
static void put_sep(MsStrBuild *out, size_t i) { if (i > 0) put(out, ", "); }
static void put_name(const MirModule *m, MsStrBuild *out, MsName n) { ms_strbuild_append(out, ms_names_span(&m->names, n)); }
static void put_fn(const MirModule *m, MsStrBuild *out, uint32_t f) { put(out, "@"); put_name(m, out, m->funcs.ptr[f].name); }

static const char *const scalar_names[MK_PTR + 1] = {
    [MK_VOID] = "void", [MK_BOOL] = "bool", [MK_INT] = "int", [MK_FLOAT] = "float", [MK_INT8] = "int8",
    [MK_INT16] = "int16", [MK_INT32] = "int32", [MK_FLOAT32] = "float32", [MK_UINT8] = "uint8", [MK_UINT16] = "uint16",
    [MK_UINT32] = "uint32", [MK_UINT64] = "uint64", [MK_STR] = "str", [MK_BYTES] = "bytes", [MK_PTR] = "ptr"};

static void print_unscoped(const MirModule *m, MirTy type, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, type);
  if (d->kind <= MK_PTR && scalar_names[d->kind] != NULL) { put(out, scalar_names[d->kind]); return; }
  switch ((MirTyKind)d->kind) {
  case MK_TYPE: put_name(m, out, m->type_defs.ptr[d->id].name); break;
  case MK_ALT: put_name(m, out, m->alts.ptr[d->id].name); break;
  case MK_LIST: put(out, "list<"); mir_print_ty(m, d->elem, out); ms_strbuild_append_byte(out, '>'); break;
  case MK_REF: put(out, "ref<"); mir_print_ty(m, d->elem, out); ms_strbuild_append_byte(out, '>'); break;
  case MK_VEC: put(out, "simd<"); mir_print_ty(m, d->elem, out); ms_strbuild_printf(out, ", %u>", d->id); break;
  case MK_ARRAY: put(out, "array<"); mir_print_ty(m, d->elem, out); ms_strbuild_printf(out, ", %u>", d->id); break;
  case MK_OBJ:
    if (d->nargs == 0) { put(out, "obj "); put_name(m, out, d->name); break; }
    put_name(m, out, d->name); ms_strbuild_append_byte(out, '<');
    for (uint32_t i = 0; i < d->nargs; i++) { put_sep(out, i); mir_print_ty(m, d->args[i], out); }
    ms_strbuild_append_byte(out, '>'); break;
  case MK_FN:
    put(out, "fn(");
    for (uint32_t i = 0; i < d->nargs; i++) { put_sep(out, i); if (mir_owns(d->owned, i)) put(out, "move "); mir_print_ty(m, d->args[i], out); }
    put(out, d->ret_borrowed ? ") -> &" : ") -> "); mir_print_ty(m, d->elem, out); break;
  default: put(out, "dyn "); put_name(m, out, m->ifaces.ptr[d->id].name); break;
  }
}

void mir_print_ty(const MirModule *module, MirTy type, MsStrBuild *out) {
  print_unscoped(module, mir_ty_unscoped(type), out);
  if (mir_ty_scope(type) != 0) ms_strbuild_printf(out, "@%u", mir_ty_scope(type));
}

static void put_quoted(MsStrBuild *out, MsSpan text) {
  ms_strbuild_append_byte(out, '"');
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    if (b == '"' || b == '\\') { ms_strbuild_append_byte(out, '\\'); ms_strbuild_append_byte(out, b); }
    else if (b == '\n') put(out, "\\n"); else if (b == '\t') put(out, "\\t"); else if (b == '\r') put(out, "\\r");
    else if (b < 0x20 || b == 0x7f) ms_strbuild_printf(out, "\\x%02x", b); else ms_strbuild_append_byte(out, b);
  }
  ms_strbuild_append_byte(out, '"');
}

typedef struct PrintCx { const MirModule *m; const MirFunc *f; MirIdList num; MsStrBuild *out; } PrintCx;
static void put_v(PrintCx *c, MirValue v) { ms_strbuild_printf(c->out, "%%%u", c->num.ptr[v]); }
static void put_vs(PrintCx *c, const MirValue *vs, uint32_t n) { for (uint32_t i = 0; i < n; i++) { put_sep(c->out, i); put_v(c, vs[i]); } }
static void put_target(PrintCx *c, const MirTarget *t) { ms_strbuild_printf(c->out, "b%u(", t->block); put_vs(c, t->args, t->nargs); put(c->out, ")"); }
static void put_loc(PrintCx *c, MirLoc l) { if (!mir_loc_none(l)) ms_strbuild_printf(c->out, " !%u:%u:%u", l.file, l.line, l.col); }

static void put_imm(PrintCx *c, const MirImm *im) {
  const MirModule *m = c->m;
  switch ((MirImmTag)im->tag) {
  case MI_INT: ms_strbuild_append_i64(c->out, im->i); break;
  case MI_FLOAT: { uint64_t b = (uint64_t)im->i; double v = 0; uint8_t buf[64]; size_t len = 0; __builtin_memcpy(&v, &b, sizeof v);
    if (__builtin_isfinite(v) && ms_fmt_float(v, buf, sizeof buf, &len)) ms_strbuild_append(c->out, ms_span_of(buf, len));
    else ms_strbuild_printf(c->out, "0x%016llx", (unsigned long long)b); break; }
  case MI_BOOL: put(c->out, im->a ? "true" : "false"); break;
  case MI_STR: put_quoted(c->out, ms_names_span(&m->strings, im->a)); break;
  case MI_TY: mir_print_ty(m, im->a, c->out); break;
  case MI_IDX: case MI_KIND: ms_strbuild_append_u64(c->out, im->a); break;
  case MI_SCOPE: ms_strbuild_printf(c->out, "%u %u", im->a, im->b); break;
  case MI_FUNC: put_fn(m, c->out, im->a); break;
  case MI_EXT: put(c->out, "@"); put_name(m, c->out, m->externs.ptr[im->a].name); break;
  case MI_TYPE: case MI_TYPEMASK: put_name(m, c->out, m->type_defs.ptr[im->a].name); break;
  case MI_FIELD: put_name(m, c->out, m->type_defs.ptr[im->a].name); put(c->out, "."); put_name(m, c->out, m->type_defs.ptr[im->a].fields[im->b].name); break;
  case MI_CASE: case MI_ALTMASK: put_name(m, c->out, m->alts.ptr[im->a].name); put(c->out, "."); put_name(m, c->out, m->alts.ptr[im->a].cases[im->b].name); break;
  case MI_ALTFIELD: put_name(m, c->out, m->alts.ptr[im->a].name); put(c->out, "."); put_name(m, c->out, m->alts.ptr[im->a].cases[im->b].name); put(c->out, "."); put_name(m, c->out, m->alts.ptr[im->a].cases[im->b].fields[im->c].name); break;
  case MI_VTABLE: put(c->out, "@"); put_name(m, c->out, m->vtables.ptr[im->a].name); break;
  case MI_METHOD: put_name(m, c->out, m->ifaces.ptr[im->a].name); put(c->out, "."); put_name(m, c->out, m->ifaces.ptr[im->a].methods[im->b].name); break;
  default: break;
  }
}

static void put_block(PrintCx *c, size_t bi) {
  static const char *const cc_names[] = {"eq", "ne", "lt", "le", "gt", "ge", "ult", "ule", "ugt", "uge"};
  static const char *const scope_ops[] = {".begin", ".own", ".end"};
  const MirBlockData *blk = &c->f->blocks.ptr[bi];
  ms_strbuild_printf(c->out, "b%zu", bi);
  if (bi > 0) {
    put(c->out, "(");
    for (size_t i = 0; i < blk->params.len; i++) {
      const MirBlockParam *p = &blk->params.ptr[i]; put_sep(c->out, i); put_v(c, p->value); put(c->out, ": ");
      if (p->mode == MM_MOVE) put(c->out, "move ");
      mir_print_ty(c->m, mir_value_ty(c->f, p->value), c->out);
    }
    put(c->out, ")");
  }
  put(c->out, ":\n");
  for (size_t i = 0; i < blk->insts.len; i++) {
    const MirInst *in = &blk->insts.ptr[i]; put(c->out, "  ");
    if (in->res != MIR_NONE) { put_v(c, in->res); put(c->out, ": "); mir_print_ty(c->m, mir_value_ty(c->f, in->res), c->out); put(c->out, " = "); }
    put(c->out, mir_op_info[in->op].name);
    if (in->op == MOP_Scope) put(c->out, scope_ops[in->imm.i]);
    if (in->imm.tag == MI_KIND) { put(c->out, "."); put(c->out, mir_kind_name((MirOp)in->op, in->imm.a)); }
    else if (in->imm.tag == MI_CC) { put(c->out, "."); put(c->out, cc_names[in->imm.a]); }
    else if (in->imm.tag != MI_NONE) { put(c->out, " "); put_imm(c, &in->imm); }
    if (mir_op_is_call((MirOp)in->op)) { put(c->out, " ("); put_vs(c, in->args, in->nargs); put(c->out, ")"); }
    else if (in->nargs > 0) { put(c->out, " "); put_vs(c, in->args, in->nargs); }
    put_loc(c, in->loc); put(c->out, "\n");
  }
  put(c->out, "  "); const MirTerm *t = &blk->term;
  switch ((MirTermKind)t->kind) {
  case MT_BR: put(c->out, "br "); put_target(c, &t->a); break;
  case MT_CONDBR: put(c->out, "br_if "); put_v(c, t->value); put(c->out, ", "); put_target(c, &t->a); put(c->out, ", "); put_target(c, &t->b); break;
  case MT_SWITCH:
    put(c->out, "switch "); put_v(c, t->value); put(c->out, " [");
    for (uint32_t i = 0; i < t->ncases; i++) { put_sep(c->out, i); ms_strbuild_append_i64(c->out, t->cases[i].value); put(c->out, ": "); put_target(c, &t->cases[i].target); }
    put(c->out, "] default "); put_target(c, &t->b); break;
  case MT_RET: put(c->out, "ret"); if (t->value != MIR_NONE) { put(c->out, " "); put_v(c, t->value); } break;
  case MT_FAULT: put(c->out, t->fault == MF_POSTED ? "fault posted" : "fault unreachable_code"); break;
  case MT_UNREACHABLE: put(c->out, "unreachable"); break;
  }
  put_loc(c, blk->term_loc); put(c->out, "\n");
}

void mir_print_func(const MirModule *m, const MirFunc *f, MsStrBuild *out) {
  PrintCx c = {m, f, {0}, out};
  if (f->values.len > 0) __builtin_memset(mir_idlist_extend(&c.num, f->values.len), 0xFF, f->values.len * sizeof(uint32_t));
  uint32_t next = 0;
  for (size_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (size_t i = 0; i < blk->params.len; i++) if (c.num.ptr[blk->params.ptr[i].value] == MIR_NONE) c.num.ptr[blk->params.ptr[i].value] = next++;
    for (size_t i = 0; i < blk->insts.len; i++) if (blk->insts.ptr[i].res != MIR_NONE && c.num.ptr[blk->insts.ptr[i].res] == MIR_NONE) c.num.ptr[blk->insts.ptr[i].res] = next++;
  }
  put(out, "fn @"); put_name(m, out, f->name); put(out, "(");
  for (uint32_t i = 0; i < f->nparams; i++) {
    put_sep(out, i); put_v(&c, f->blocks.ptr[0].params.ptr[i].value); put(out, ": ");
    if (f->params[i].mode == MM_MOVE) put(out, "move ");
    mir_print_ty(m, f->params[i].ty, out);
  }
  put(out, ") -> "); mir_print_ty(m, f->ret, out); put_loc(&c, f->loc); put(out, " {\n");
  for (size_t i = 0; i < f->blocks.len; i++) put_block(&c, i);
  put(out, "}\n"); mir_idlist_free(&c.num);
}

void mir_print_module(const MirModule *m, MsStrBuild *out) {
  put(out, "module "); put_quoted(out, ms_names_span(&m->names, m->name)); put(out, "\n");
  for (size_t i = 0; i < m->files.len; i++) { ms_strbuild_printf(out, "file %zu ", i); put_quoted(out, m->files.ptr[i]); put(out, "\n"); }
  if (m->entry != MIR_NONE) { put(out, "entry "); put_fn(m, out, m->entry); put(out, "\n"); }
  for (size_t i = 0; i < m->funcs.len; i++) { put(out, "\n"); mir_print_func(m, &m->funcs.ptr[i], out); }
}
