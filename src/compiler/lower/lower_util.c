/* compiler/lower/lower_util.c: pure MIR/symbol/runtime helpers shared across lowering modules. */
#include "base/alloc.h"
#include "base/decimal_parse.h"
#include "base/hash.h"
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
  const MsSpan sp = ms_span_of_text(name);
  MirRole role = MR_NONE;
  bool views = false;
  if (ms_span_is_text(sp, "msrt_shield_enter")) role = MR_SHIELD_ENTER;
  else if (ms_span_is_text(sp, "msrt_shield_exit")) role = MR_SHIELD_EXIT;
  else if (ms_span_is_text(sp, "msrt_unwinding")) { role = MR_UNWINDING; leaf = true; }
  else if (ms_span_is_text(sp, "msrt_panic") || ms_span_is_text(sp, "msrt_post_fault")) role = MR_POSTS_FAULT;
  else if (ms_span_is_text(sp, "msrt_string_borrow") || ms_span_is_text(sp, "msrt_bytes_borrow") ||
           ms_span_is_text(sp, "msrt_string_split_at") || ms_span_is_text(sp, "msrt_string_view_bytes")) {
    role = MR_VIEW_RESULT;
    views = true;
  }
  return mir_extern_intern(cx->module, &(const MirExtern){.name = mir_name(cx->module, sp),
                                                          .params = copy,
                                                          .nparams = count,
                                                          .ret = ret,
                                                          .leaf = leaf,
                                                          .views = views,
                                                          .role = (uint8_t)role});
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
  built.deny_clone |= t->deny_clone;
  built.closer |= t->closer;
  if (built.display == MS_NAME_EMPTY) built.display = t->display;
  if (built.var_pointees == NULL && t->var_pointees != NULL) built.var_pointees = t->var_pointees;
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
  if (ms_span_is_text(name, "msrt_panic") || ms_span_is_text(name, "msrt_post_fault")) return MR_POSTS_FAULT;
  if (ms_span_is_text(name, "msrt_bytes_concat")) return MR_BYTES_CONCAT;
  return MR_NONE;
}

bool fn_native_is_leaf(MsSpan name) {
  static const char *const LEAVES[] = {
      "msrt_string_split",      "msrt_string_contains",   "msrt_string_starts_with", "msrt_string_ends_with",
      "msrt_string_index_of",   "msrt_string_last_index_of", "msrt_string_count",    "msrt_string_compare",
      "msrt_string_parse_int",  "msrt_string_parse_uint", "msrt_string_parse_float", "msrt_string_trim",
      "msrt_string_trim_start", "msrt_string_trim_end",   "msrt_string_trim_by",     "msrt_string_to_bytes",
      "msrt_string_chars",
  };
  for (size_t i = 0; i < MS_COUNT_OF(LEAVES); i++) {
    if (ms_span_is_text(name, LEAVES[i])) return true;
  }
  return false;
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

static MirValue emit_hash_mix(MirBuilder *b, MirValue h) {
  h = mir_b_binop(b, MOP_Xor, h, mir_b_binary(b, MB_LSHR, h, mir_b_iconst(b, 32)));
  h = mir_b_binop(b, MOP_IMul, h, mir_b_iconst(b, (int64_t)MS_HASH_K0));
  return mir_b_binop(b, MOP_Xor, h, mir_b_binary(b, MB_LSHR, h, mir_b_iconst(b, 29)));
}

MirValue lower_slot_eq(Lower *cx, MirBuilder *b, MirValue left, MirValue right, MirTy ty) {
  if (ty == MIR_INT || ty == MIR_UINT64 || ty == MIR_BOOL || ty == MIR_PTR || mir_is_narrow_int(ty)) {
    return mir_b_icmp(b, MCC_EQ, left, right);
  }
  return lower_b_rt3(cx, b, "msrt_slot_eq", mir_b_type_desc(b, ty), mir_b_slot_with(b, ty, left, false),
                     mir_b_slot_with(b, ty, right, false), MIR_BOOL);
}

MirValue lower_slot_hash(Lower *cx, MirBuilder *b, MirValue value, MirTy ty) {
  if (ty == MIR_INT) return emit_hash_mix(b, mir_b_binop(b, MOP_Xor, value, mir_b_iconst(b, (int64_t)MS_HASH_K0)));
  if (ty == MIR_UINT64) {
    const MirValue as_i = mir_b_emit1(b, MOP_Conv, value, mir_imm_none(), MIR_INT);
    return emit_hash_mix(b, mir_b_binop(b, MOP_Xor, as_i, mir_b_iconst(b, (int64_t)MS_HASH_K0)));
  }
  if (ty == MIR_BOOL) return emit_hash_mix(b, mir_b_select(b, value, mir_b_iconst(b, 2), mir_b_iconst(b, 1)));
  if (ty == MIR_STR) {
    const MirParam p = {MIR_STR, (uint8_t)MM_BORROW};
    return mir_b_call_rt1(b, lower_rt_extern(cx, "msrt_string_hash", &p, 1, MIR_INT, true), value);
  }
  return lower_b_rt2(cx, b, "msrt_slot_hash", mir_b_type_desc(b, ty), mir_b_slot_with(b, ty, value, false), MIR_INT);
}

MirValue lower_array_eq(Lower *cx, MirBuilder *b, MirValue left, MirValue right, MirTy array) {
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
  const MirValue le = mir_b_array_get(b, left, idx, d->elem), re = mir_b_array_get(b, right, idx, d->elem);
  const MirValue eq = mir_ty_data(cx->module, d->elem)->kind == MK_ARRAY ? lower_array_eq(cx, b, le, re, d->elem)
                                                                         : lower_slot_eq(cx, b, le, re, d->elem);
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
