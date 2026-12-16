/* compiler/lower/lower_util.c: pure MIR/symbol/runtime helpers shared across lowering modules. */
#include "base/alloc.h"
#include "base/decimal_parse.h"
#include "compiler/lower/lower_internal.h"
#include <stdarg.h>
#include <stdio.h>

/* ---- name formatting and runtime extern helpers ---- */

MsName lower_fmt_name(Lower *cx, const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  const int n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  const size_t len = n < 0 ? 0 : (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1;
  return mir_name(cx->module, (MsSpan){(const uint8_t *)buf, len});
}

MsName lower_rt_type_op_name(Lower *cx, const char *prefix, MsSpan type_span, MsSpan op) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, prefix);
  for (size_t i = 0; i < type_span.len; i++) {
    const uint8_t ch = type_span.ptr[i];
    ms_strbuild_append_byte(&text, (uint8_t)(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch));
  }
  ms_strbuild_append_byte(&text, '_');
  ms_strbuild_append(&text, op);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

uint32_t lower_rt_extern(Lower *cx, const char *name, const MirParam *params, uint32_t count, MirTy ret, bool leaf) {
  MirParam small[8];
  MirParam *copy = count == 0 ? NULL : count <= 8 ? small : MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, count);
  for (uint32_t i = 0; i < count; i++) copy[i] = params[i];
  return mir_extern_intern(
      cx->module, &(const MirExtern){.name = mir_name(cx->module, ms_span_of_text(name)),
                                     .params = copy, .nparams = count, .ret = ret, .leaf = leaf});
}

MirValue lower_b_rt1(Lower *cx, MirBuilder *b, const char *name, MirValue a, MirTy ret) {
  const MirParam p = {mir_b_ty(b, a), (uint8_t)MM_BORROW};
  return mir_b_call_rt1(b, lower_rt_extern(cx, name, &p, 1, ret, false), a);
}

MirValue lower_b_rt2(Lower *cx, MirBuilder *b, const char *name, MirValue a, MirValue c, MirTy ret) {
  const MirParam p[2] = {{mir_b_ty(b, a), (uint8_t)MM_BORROW}, {mir_b_ty(b, c), (uint8_t)MM_BORROW}};
  const MirValue args[2] = {a, c};
  return mir_b_call_rt(b, lower_rt_extern(cx, name, p, 2, ret, false), args, 2);
}

MirValue lower_b_rt3(Lower *cx, MirBuilder *b, const char *name, MirValue a, MirValue c, MirValue d, MirTy ret) {
  const MirParam p[3] = {
      {mir_b_ty(b, a), (uint8_t)MM_BORROW},
      {mir_b_ty(b, c), (uint8_t)MM_BORROW},
      {mir_b_ty(b, d), (uint8_t)MM_BORROW},
  };
  const MirValue args[3] = {a, c, d};
  return mir_b_call_rt(b, lower_rt_extern(cx, name, p, 3, ret, false), args, 3);
}

/* ---- function reservation, installation, and substitution ---- */

uint32_t lower_ptr_reserve(Lower *cx, const char *what, uint32_t nparams, MirTy ret) {
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t at = 0; at < nparams; at++) params[at] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  MirFunc func;
  mir_func_init(cx->module, &func, lower_fmt_name(cx, "%s.%zu", what, (size_t)cx->module->funcs.len), params, nparams,
                ret);
  func.linkage = ML_INTERNAL;
  return mir_add_func(cx->module, &func);
}

uint32_t lower_closure_func(Lower *cx, MirTy fn_ty, const LowerCapture *captures, uint32_t count) {
  const MirTyData *data = mir_ty_data(cx->module, fn_ty);
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)data->nargs + 1);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  for (uint32_t i = 0; i < data->nargs; i++) {
    params[i + 1] = (MirParam){data->args[i], (uint8_t)(mir_owns(data->owned, i) ? MM_MOVE : MM_BORROW)};
  }
  MirFunc func;
  mir_func_init(cx->module, &func, lower_fmt_name(cx, "closure.%zu", (size_t)cx->module->funcs.len), params,
                data->nargs + 1, data->elem);
  func.kind = MFK_CLOSURE;
  func.linkage = ML_INTERNAL;
  func.ret_borrowed = data->ret_borrowed;
  func.captures = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) func.captures[i] = captures[i].ty;
  func.ncaptures = count;
  return mir_add_func(cx->module, &func);
}

bool lower_install_built(Lower *cx, uint32_t slot, MirBuilder *b, bool ok, MirFuncKind kind, MirLinkage linkage) {
  MirFunc built = {0};
  if (!mir_b_into_func(b, &built) || !ok) {
    mir_func_release(&built);
    return false;
  }
  MirFunc *t = &cx->module->funcs.ptr[slot];
  built.linkage = (uint8_t)linkage;
  built.kind = (uint8_t)kind;
  built.ret_borrowed = t->ret_borrowed;
  built.keeps_scoped |= t->keeps_scoped;
  built.ret_view |= t->ret_view;
  built.scoped |= t->scoped;
  built.closer |= t->closer;
  if (built.display == MS_NAME_EMPTY) built.display = t->display;
  if (built.captures == NULL && t->captures != NULL) {
    built.captures = t->captures;
    built.ncaptures = t->ncaptures;
  }
  if (built.capture_closers == NULL && t->capture_closers != NULL) {
    built.capture_closers = t->capture_closers;
    built.ncapture_closers = t->ncapture_closers;
  }
  mir_func_release(t);
  *t = built;
  return true;
}

LowerSubst lower_subst_copy(MsArena *arena, LowerSubst subst) {
  if (subst.count == 0) return subst;
  MsTy *vars = MS_ARENA_NEW_ARRAY(arena, MsTy, subst.count * 2 + 1);
  for (size_t i = 0; i < subst.count; i++) {
    vars[i] = subst.vars[i];
    vars[subst.count + i] = subst.args[i];
  }
  return (LowerSubst){vars, vars + subst.count, subst.count};
}

uint32_t lower_drop_thunk(Lower *cx, const char *prefix, MirTy ty) {
  const MsName name = lower_fmt_name(cx, "%s.%u", prefix, (unsigned)ty);
  const uint32_t found = mir_func_by_name(cx->module, name);
  if (found != MIR_NONE) return found;
  MirBuilder b;
  const MirValue slot = lower_b_thunk_begin(cx, &b, name, MIR_PTR, MM_BORROW, MIR_VOID);
  mir_b_drop(&b, mir_b_take(&b, slot, ty));
  mir_b_ret(&b, mir_b_unit(&b));
  return lower_b_finish(&b);
}

/* ---- stdlib symbol lookup, native metadata, and literal decoding ---- */

const MsSymbol *lower_find_std_fn(const Lower *cx, MsSpan name, bool require_external) {
  const MsCheckProgram *p = cx->program;
  for (size_t id = 1; id < p->symbols.len; id++) {
    const MsSymbol *sym = &p->symbols.ptr[id];
    if (sym->decl != NULL && sym->decl->kind == MS_D_FN && (!require_external || sym->decl->u.fn.external) &&
        !ms_check_is_user_module(p, sym->module) && ms_span_equal(ms_names_span(p->names, sym->name), name)) {
      return sym;
    }
  }
  return NULL;
}

const char *fn_native_repr(MsSpan type) {
  static const struct { const char *name, *val; } R[] = {
      {"BigInt", "value"}, {"Decimal", "inline24"}, {"Map", "collection"}, {"Set", "collection"},
  };
  for (size_t i = 0; i < MS_COUNT_OF(R); i++) {
    if (ms_span_is_text(type, R[i].name)) return R[i].val;
  }
  return NULL;
}

MirRole fn_native_role(MsSpan name) {
  if (ms_span_is_text(name, "msrt_panic")) return MR_POSTS_FAULT;
  if (ms_span_is_text(name, "msrt_bytes_concat")) return MR_BYTES_CONCAT;
  return MR_NONE;
}

bool fn_number_bits(MsSpan text, uint64_t *out) {
  uint8_t byte_val = 0;
  if (ms_decode_byte_literal(text, &byte_val)) {
    *out = (uint64_t)byte_val;
    return true;
  }
  uint64_t radix = 10, val = 0;
  size_t at = 0;
  if (text.len > 2 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b' || text.ptr[1] == 'o')) {
    radix = text.ptr[1] == 'x' ? 16 : (text.ptr[1] == 'b' ? 2 : 8);
    at = 2;
  }
  for (; at < text.len; at++) {
    const uint8_t b = text.ptr[at];
    if (b == '_') continue;
    const uint64_t d = (b >= '0' && b <= '9') ? (uint64_t)(b - '0')
                       : (b >= 'a' && b <= 'f') ? (uint64_t)(b - 'a' + 10)
                       : (b >= 'A' && b <= 'F') ? (uint64_t)(b - 'A' + 10)
                                                : radix;
    if (d >= radix || val > (UINT64_MAX - d) / radix) return false;
    val = val * radix + d;
  }
  *out = val;
  return true;
}

/* ---- structural equality and array hashing for generated descriptor glue ---- */

MirValue lower_slot_eq(Lower *cx, MirBuilder *b, MirValue left, MirValue right, MirTy ty) {
  return lower_b_rt3(cx, b, "msrt_slot_eq", mir_b_type_desc(b, ty), mir_b_slot_with(b, ty, left, false),
                     mir_b_slot_with(b, ty, right, false), MIR_BOOL);
}

MirValue lower_slot_hash(Lower *cx, MirBuilder *b, MirValue value, MirTy ty) {
  return lower_b_rt2(cx, b, "msrt_slot_hash", mir_b_type_desc(b, ty), mir_b_slot_with(b, ty, value, false), MIR_INT);
}

static MirValue lower_eq_rec(Lower *cx, MirBuilder *b, MirValue left, MirValue right, MirTy *seen, uint32_t *nseen);

static MirValue lower_array_eq(Lower *cx, MirBuilder *b, MirValue left, MirValue right, MirTy array,
                               MirTy *seen, uint32_t *nseen) {
  const MirTyData *d = mir_ty_data(cx->module, array);
  const MirBlock head = mir_b_new_block(b), body = mir_b_new_block(b), step = mir_b_new_block(b);
  const MirBlock yes = mir_b_new_block(b), no = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue idx = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const MirValue res = mir_b_add_block_param(b, done, MIR_BOOL, MM_BORROW);
  const MirValue z = mir_b_iconst(b, 0);
  mir_b_br(b, head, &z, 1);
  mir_b_switch_to(b, head);
  mir_b_cond(b, mir_b_icmp(b, MCC_LT, idx, mir_b_iconst(b, d->id)), body, yes);
  mir_b_seal_block(b, yes);
  mir_b_enter(b, body);
  const MirValue eq = lower_eq_rec(cx, b, mir_b_array_get(b, left, idx, d->elem),
                                   mir_b_array_get(b, right, idx, d->elem), seen, nseen);
  mir_b_cond_seal(b, eq, step, no);
  mir_b_switch_to(b, step);
  const MirValue next = mir_b_binop(b, MOP_IAdd, idx, mir_b_iconst(b, 1));
  mir_b_br(b, head, &next, 1);
  mir_b_seal_block(b, head);
  mir_b_switch_to(b, yes);
  const MirValue t = mir_b_bconst(b, true);
  mir_b_br(b, done, &t, 1);
  mir_b_switch_to(b, no);
  const MirValue f = mir_b_bconst(b, false);
  mir_b_br(b, done, &f, 1);
  mir_b_enter(b, done);
  return res;
}

static MirValue lower_eq_rec(Lower *cx, MirBuilder *b, MirValue left, MirValue right, MirTy *seen, uint32_t *nseen) {
  const MirTy ty = mir_b_ty(b, left);
  if (ty == MIR_VOID) return mir_b_bconst(b, true);
  if (ty == MIR_STR) return lower_b_rt2(cx, b, "msrt_string_eq", left, right, MIR_BOOL);
  const MirTyData *d = mir_ty_data(cx->module, ty);
  if (d->kind == MK_REF) {
    return lower_eq_rec(cx, b, mir_b_load(b, left, d->elem), mir_b_load(b, right, d->elem), seen, nseen);
  }
  const MsTy checked = lower_source_type(cx, ty);
  const uint32_t method = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(cx, checked, MS_PROPERTY_EQUAL);
  if (method != MIR_NONE && (*nseen > 0 || b->func.name != cx->module->funcs.ptr[method].name)) {
    return mir_b_call2(b, method, left, right);
  }
  if (d->kind == MK_OBJ) {
    if (d->obj_class == MIR_OBJ_COLLECTION) return lower_slot_eq(cx, b, left, right, ty);
    return lower_b_rt2(cx, b, "msstd_bigint_equal", left, right, MIR_BOOL);
  }
  if (d->kind == MK_ARRAY) return lower_array_eq(cx, b, left, right, ty, seen, nseen);
  if (d->is_opt) {
    const MirValue ls = mir_b_opt_is_some(b, left), rs = mir_b_opt_is_some(b, right);
    const LowerPick match = lower_pick_begin(b, mir_b_icmp(b, MCC_NE, ls, rs), MIR_BOOL, MM_BORROW);
    lower_pick_else(b, &match, mir_b_bconst(b, false));
    const LowerPick pres = lower_pick_begin(b, ls, MIR_BOOL, MM_BORROW);
    lower_pick_else(b, &pres, lower_eq_rec(cx, b, mir_b_opt_get(b, left, d->elem), mir_b_opt_get(b, right, d->elem), seen, nseen));
    return lower_pick_end(b, &match, lower_pick_end(b, &pres, mir_b_bconst(b, true)));
  }
  if (d->kind == MK_TYPE || d->kind == MK_ALTERNATIVE) {
    for (uint32_t i = 0; i < *nseen; i++) if (seen[i] == ty) return lower_slot_eq(cx, b, left, right, ty);
    if (*nseen >= 16) return lower_slot_eq(cx, b, left, right, ty);
    seen[(*nseen)++] = ty;
    MirValue res = MIR_NONE;
    if (d->kind == MK_TYPE) {
      const MirTypeDef *def = &cx->module->type_defs.ptr[d->id];
      res = mir_b_bconst(b, true);
      for (uint32_t f = 0; f < def->nfields; f++) {
        const MirValue feq = lower_eq_rec(cx, b, mir_b_type_get(b, left, d->id, f, def->fields[f].ty),
                                          mir_b_type_get(b, right, d->id, f, def->fields[f].ty), seen, nseen);
        res = mir_b_emit2(b, MOP_And, res, feq, mir_imm_none(), MIR_BOOL);
      }
    } else {
      const MirAltDef *alt = &cx->module->alts.ptr[d->id];
      const MirValue ltag = mir_b_alt_tag(b, left);
      const LowerPick same_tag = lower_pick_begin(b, mir_b_icmp(b, MCC_NE, ltag, mir_b_alt_tag(b, right)), MIR_BOOL, MM_BORROW);
      lower_pick_else(b, &same_tag, mir_b_bconst(b, false));
      for (uint32_t k = 0; k < alt->ncases; k++) {
        const MirBlock here = mir_b_new_block(b), next = mir_b_new_block(b);
        mir_b_cond_enter(b, mir_b_icmp(b, MCC_EQ, ltag, mir_b_iconst(b, k)), here, next);
        MirValue all = mir_b_bconst(b, true);
        for (uint32_t at = 0; at < alt->cases[k].nfields; at++) {
          const MirTy fty = alt->cases[k].fields[at].ty;
          if (fty == MIR_VOID) continue;
          const MirValue feq = lower_eq_rec(cx, b, mir_b_alt_get(b, left, d->id, k, at, fty),
                                            mir_b_alt_get(b, right, d->id, k, at, fty), seen, nseen);
          all = mir_b_emit2(b, MOP_And, all, feq, mir_imm_none(), MIR_BOOL);
        }
        mir_b_br(b, same_tag.join, &all, 1);
        mir_b_switch_to(b, next);
      }
      res = lower_pick_end(b, &same_tag, mir_b_bconst(b, true));
    }
    (*nseen)--;
    return res;
  }
  if (ty == MIR_FLOAT || ty == MIR_FLOAT32) {
    return mir_b_emit2(b, MOP_FCmp, left, right, mir_imm_cc(MCC_EQ), MIR_BOOL);
  }
  return mir_b_icmp(b, MCC_EQ, left, right);
}

MirValue lower_values_equal(Lower *cx, MirBuilder *b, MirValue left, MirValue right) {
  MirTy seen[16];
  uint32_t nseen = 0;
  return lower_eq_rec(cx, b, left, right, seen, &nseen);
}

MirValue lower_array_hash(Lower *cx, MirBuilder *b, MirValue value, MirTy array,
                          MirValue (*element)(Lower *, MirBuilder *, MirValue),
                          MirValue (*combine)(Lower *, MirBuilder *, MirValue, MirValue)) {
  const MirTyData *d = mir_ty_data(cx->module, array);
  const MirBlock head = mir_b_new_block(b), body = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue idx = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const MirValue acc = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const MirValue start[2] = {mir_b_iconst(b, 0), mir_b_iconst(b, 1)};
  mir_b_br(b, head, start, 2);
  mir_b_switch_to(b, head);
  mir_b_cond(b, mir_b_icmp(b, MCC_LT, idx, mir_b_iconst(b, d->id)), body, done);
  mir_b_seal_block(b, done);
  mir_b_enter(b, body);
  const MirValue next[2] = {mir_b_binop(b, MOP_IAdd, idx, mir_b_iconst(b, 1)),
                            combine(cx, b, acc, element(cx, b, mir_b_array_get(b, value, idx, d->elem)))};
  mir_b_br(b, head, next, 2);
  mir_b_seal_block(b, head);
  mir_b_switch_to(b, done);
  return acc;
}

void lower_buf_parts(const MirModule *m, MirBuilder *b, MirValue seq, MirTy seq_ty, MirValue *ptr_opt_out,
                     MirValue *len_int_out, MirValue *cap_int_out) {
  const uint32_t sid = mir_ty_data(m, seq_ty)->id;
  const MirTy buf_ty = m->type_defs.ptr[sid].fields[0].ty;
  const uint32_t bid = mir_ty_data(m, buf_ty)->id;
  const MirTypeDef *bdef = &m->type_defs.ptr[bid];
  const MirValue buf = mir_b_type_get(b, seq, sid, 0, buf_ty);
  if (ptr_opt_out != NULL) *ptr_opt_out = mir_b_type_get(b, buf, bid, 0, bdef->fields[0].ty);
  if (len_int_out != NULL) {
    const MirValue len_u = mir_b_type_get(b, buf, bid, 1, bdef->fields[1].ty);
    *len_int_out = mir_b_ty(b, len_u) == MIR_INT ? len_u : mir_b_emit1(b, MOP_Conv, len_u, mir_imm_none(), MIR_INT);
  }
  if (cap_int_out != NULL) {
    const MirValue cap_u = mir_b_type_get(b, buf, bid, 2, bdef->fields[2].ty);
    *cap_int_out = mir_b_ty(b, cap_u) == MIR_INT ? cap_u : mir_b_emit1(b, MOP_Conv, cap_u, mir_imm_none(), MIR_INT);
  }
}

MirValue lower_build_list(Lower *cx, MirBuilder *b, MirTy list_ty, MirTy elem, const MirValue *items, uint32_t count) {
  const MirTyData *d = mir_ty_data(cx->module, list_ty);
  const MirTy buf_ty = cx->module->type_defs.ptr[d->id].fields[0].ty;
  const MirTyData *bd = mir_ty_data(cx->module, buf_ty);
  const MirTypeDef *bdef = &cx->module->type_defs.ptr[bd->id];
  const MirTy ptr_opt = bdef->fields[0].ty, u64_ty = bdef->fields[1].ty;
  MirValue opt_ptr = mir_b_opt_none(b, ptr_opt);
  if (count > 0) {
    const uint32_t sz = lower_type_mem(cx->module, elem).size;
    const uint32_t stride = sz > 0 ? sz : 1;
    const MirValue raw = lower_b_rt1(cx, b, "msrt_alloc", mir_b_iconst(b, (int64_t)count * (int64_t)stride), MIR_PTR);
    const bool drops = mir_needs_drop(cx->module, elem);
    for (uint32_t i = 0; i < count; i++) {
      const MirValue slot = i == 0 ? raw : mir_b_emit2(b, MOP_PtrAdd, raw, mir_b_iconst(b, (int64_t)i * (int64_t)sz), mir_imm_none(), MIR_PTR);
      mir_b_store_or_put(b, slot, items[i], drops);
    }
    opt_ptr = mir_b_opt_some(b, raw, ptr_opt);
  }
  const MirValue n_u = mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)count), u64_ty);
  const MirValue fields[3] = {opt_ptr, n_u, n_u};
  const MirValue buf = mir_b_emit(b, MOP_TypeNew, fields, 3, mir_imm_type(bd->id), buf_ty);
  return mir_b_emit1(b, MOP_TypeNew, buf, mir_imm_type(d->id), list_ty);
}
