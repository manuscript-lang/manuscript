/* compiler/lower/lower_vtable.c: interface vtables/thunks, expression conversions, and static constant collections. */
#include "base/float_parse.h"
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_c_abi.h"
#include "compiler/own/own.h"
#include "compiler/check/methods.h"
#include "base/sha256.h"

/* ---- interface vtables and thunks ---- */

enum { LOWER_THUNK_PARAMS = 33 };
typedef struct { const bool *moved; uint32_t count; MirValue recv_block; MirTy recv_ty; } IfaceMismatch;

static void require_same_iface(MirBuilder *b, const MirValue *args, uint32_t at, uint32_t own, MirTy ret, const IfaceMismatch *owned) {
  const MirBlock yes = lower_branch_fail(b, mir_b_emit1(b, MOP_IfaceIs, args[at], (MirImm){.tag = MI_VTABLE, .a = own}, MIR_BOOL), false, false);
  for (uint32_t j = 1; j < owned->count; j++) if (owned->moved[j]) mir_b_drop(b, args[j]);
  if (owned->recv_block != MIR_NONE) {
    mir_b_drop(b, mir_b_load_or_take(b, owned->recv_block, owned->recv_ty, true));
    (void)mir_b_emit1(b, MOP_Free, owned->recv_block, mir_imm_none(), MIR_NONE);
  }
  if (ret == MIR_BOOL) mir_b_ret(b, mir_b_bconst(b, false)); else mir_b_unreachable(b);
  mir_b_switch_to(b, yes);
}

static void unwrap_iface_self(MirBuilder *b, MirValue *args, uint32_t at, MirTy target_ty, bool moved) {
  const MirValue data = mir_b_emit1(b, MOP_Leaf, args[at], mir_imm_kind(MWD_DATA), MIR_PTR);
  args[at] = target_ty == MIR_PTR ? data : mir_b_load_or_take(b, data, target_ty, moved);
}

static void release_moved_iface(MirBuilder *b, MirValue iface) {
  const MirBlock boxed = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue tag = mir_b_binop(b, MOP_And, mir_b_emit1(b, MOP_Leaf, iface, mir_imm_kind(MWD_TABLE), MIR_INT), mir_b_iconst(b, MIR_IFACE_TAG_MASK));
  mir_b_cond(b, mir_b_icmp(b, MCC_NE, tag, mir_b_iconst(b, MIR_IFACE_TAG_VIEW)), boxed, done);
  mir_b_switch_to(b, boxed);
  (void)mir_b_emit1(b, MOP_Free, mir_b_emit1(b, MOP_Leaf, iface, mir_imm_kind(MWD_DATA), MIR_PTR), mir_imm_none(), MIR_NONE);
  mir_b_jmp(b, done); mir_b_switch_to(b, done); mir_b_forget(b, iface);
}

static uint32_t method_thunk(Lower *cx, uint32_t method, MirTy data_ty, MsName name, bool changes_recv, const MirMethodSig *sig, uint32_t own) {
  const MirFunc target = cx->module->funcs.ptr[method];
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)target.nparams + 1);
  __builtin_memcpy(params, target.params, target.nparams * sizeof *params);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) {
    if (sig->params[i - 1] != params[i].ty && mir_ty_data(cx->module, sig->params[i - 1])->kind == MK_IFACE) params[i].ty = sig->params[i - 1];
  }
  MirBuilder b; mir_b_init(&b, cx->module, name, params, target.nparams, target.ret);
  b.func.kind = MFK_METHOD; b.func.ret_borrowed = sig->ret_borrowed && target.ret_borrowed; b.func.linkage = ML_INTERNAL;
  MirValue args[LOWER_THUNK_PARAMS] = {MIR_NONE}, wrapped[LOWER_THUNK_PARAMS]; bool moved[LOWER_THUNK_PARAMS] = {0};
  mir_b_params(&b, args, target.nparams);
  const MirValue block = args[0];
  const bool by_addr = changes_recv || (target.ret == MIR_PTR && sig->ret == MIR_PTR && target.params[0].ty == MIR_PTR);
  const bool takes_recv = !by_addr && target.params[0].mode == MM_MOVE;
  for (uint32_t i = 0; i < LOWER_THUNK_PARAMS; i++) wrapped[i] = MIR_NONE;
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) {
    if (params[i].ty != target.params[i].ty) { wrapped[i] = args[i]; moved[i] = target.params[i].mode == MM_MOVE; }
  }
  const IfaceMismatch owned = {moved, target.nparams, takes_recv ? block : MIR_NONE, data_ty};
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) if (wrapped[i] != MIR_NONE) require_same_iface(&b, args, i, own, target.ret, &owned);
  if (!by_addr) args[0] = mir_b_load_or_take(&b, args[0], data_ty, takes_recv);
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) if (wrapped[i] != MIR_NONE) unwrap_iface_self(&b, args, i, target.params[i].ty, moved[i]);
  const MirValue res = mir_b_call(&b, method, args, target.nparams);
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) if (moved[i]) release_moved_iface(&b, wrapped[i]);
  if (takes_recv) (void)mir_b_emit1(&b, MOP_Free, block, mir_imm_none(), MIR_NONE);
  mir_b_ret(&b, res);
  return lower_b_finish(&b);
}

static uint32_t native_thunk(Lower *cx, MsTy recv, MsName op_name, const MirMethodSig *sig, MirTy data_ty, MsName name, MirTy iface_ty, uint32_t own) {
  const uint32_t nparams = sig->nparams + 1;
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)nparams + 1);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  for (uint32_t i = 0; i < sig->nparams; i++) params[i + 1] = (MirParam){sig->params[i], (uint8_t)(mir_owns(sig->owned, i) ? MM_MOVE : MM_BORROW)};
  const MirFunc stub = {.name = name, .params = params, .nparams = nparams, .ret = sig->ret};
  LowerFn fn = lower_fn_begin(cx, 0, &stub, MFK_METHOD, 16, false); fn.b.func.linkage = ML_INTERNAL;
  MirValue args[LOWER_THUNK_PARAMS] = {MIR_NONE}; mir_b_params(&fn.b, args, nparams);
  const MirValue at = args[0]; args[0] = mir_b_load(&fn.b, args[0], data_ty);
  bool moved[LOWER_THUNK_PARAMS] = {0};
  for (uint32_t i = 1; i < nparams; i++) moved[i] = params[i].ty == iface_ty && mir_owns(sig->owned, i - 1);
  const IfaceMismatch owned = {moved, nparams, MIR_NONE, data_ty};
  for (uint32_t i = 1; i < nparams; i++) if (params[i].ty == iface_ty) require_same_iface(&fn.b, args, i, own, sig->ret, &owned);
  for (uint32_t i = 1; i < nparams; i++) if (params[i].ty == iface_ty) unwrap_iface_self(&fn.b, args, i, data_ty, moved[i]);
  MirValue res = MIR_NONE; const MsSpan op = ms_names_span(cx->program->names, op_name);
  if (sig->ret == MIR_PTR) {
    if (nparams != 2 || !fn_native_address(&fn, op, args[0], args[1], &res) || fn.failed) {
      return (void)lower_fail(cx, "the interface operation `%.*s` returns the address of a part, and its receiver type's own form names none", (int)op.len, (const char *)op.ptr), MIR_NONE;
    }
    mir_b_ret(&fn.b, res); return lower_b_finish(&fn.b);
  }
  fn_native_returns_view(&fn, recv, op, sig->ret_borrowed);
  const bool done = sig->ret_borrowed ? fn_native_through(&fn, at, recv, op, nparams, args, sig->ret, &res) : fn_native_on(&fn, NULL, recv, op, nparams, args, sig->ret, &res);
  fn.native_view_of = 0;
  if (!done || fn.failed) return (void)lower_fail(cx, "the interface operation `%.*s` has no native form for its receiver type", (int)op.len, (const char *)op.ptr), MIR_NONE;
  if (sig->ret != MIR_VOID && res != MIR_NONE && fn_fresh_owner(&fn, res)) mir_b_disown(&fn.b, res);
  fn_scope_unwind(&fn, 0); mir_b_ret(&fn.b, res);
  return lower_b_finish(&fn.b);
}

static uint32_t build_vtable(Lower *cx, const LowerSubst *subst, MsTy recv, MsTy iface, MsName name) {
  recv = lower_apply_subst(cx, subst, recv);
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, iface)->def);
  uint32_t *methods = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint32_t, def->operations.len + 2);
  MsName text_name = MS_NAME_EMPTY;
  if (!ms_names_find(cx->program->names, ms_span_of_text("to_string"), &text_name)) return (void)lower_fail(cx, "the text of an interface value needs `to_string`"), MIR_NONE;
  const MirTy iface_ty = lower_type(cx, subst, iface), recv_ty = lower_type(cx, subst, recv);
  const uint32_t iface_id = mir_ty_data(cx->module, iface_ty)->id;
  const MirVtable vt = {name, iface_id, methods, (uint32_t)def->operations.len + 1, recv_ty, 0, lower_vtable_type_id(cx, iface, recv)};
  const uint32_t own = mir_add_vtable(cx->module, &vt);
  for (size_t i = 0; i <= def->operations.len; i++) {
    const MsName op = i < def->operations.len ? def->operations.ptr[i].name : text_name;
    const MsMethodEntry *entry = lower_resolve_operation(cx, recv, op);
    const MirMethodSig *sig = &cx->module->ifaces.ptr[iface_id].methods[i];
    if (entry == NULL || !ms_func_has_body(&entry->source->func)) {
      const MsSpan base = ms_names_span(&cx->module->names, name);
      methods[i] = native_thunk(cx, recv, op, sig, recv_ty, lower_fmt_name(cx, "%.*s.native.%zu", (int)base.len, (const char *)base.ptr, i), iface_ty, own);
    } else if ((methods[i] = lower_method_function(cx, entry, recv, NULL, 0, MS_TY_NONE, sig->ret == MIR_PTR)) != MIR_NONE) {
      const MsSpan mn = ms_names_span(&cx->module->names, cx->module->funcs.ptr[methods[i]].name);
      methods[i] = method_thunk(cx, methods[i], recv_ty, lower_fmt_name(cx, "%.*s.vt", (int)mn.len, (const char *)mn.ptr), entry->source->mutating, sig, own);
    }
    if (methods[i] == MIR_NONE) return MIR_NONE;
  }
  const uint32_t closer = lower_vtable_close_drop(cx, recv, recv_ty);
  if (closer != MIR_NONE) cx->module->vtables.ptr[own].close_drop = closer + 1;
  return own;
}

uint32_t lower_vtable(Lower *cx, const LowerSubst *subst, MsTy recv, MsTy iface) {
  MsStrBuild key = ms_strbuild_new();
  ms_strbuild_append_text(&key, "vtable "); lower_type_text(cx, subst, recv, &key);
  ms_strbuild_append_text(&key, " as "); lower_type_text(cx, subst, iface, &key);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&key)), id = ms_names_intern(&cx->vtable_keys, ms_strbuild_span(&key));
  ms_strbuild_free(&key);
  if (id < cx->vtables.len) return cx->vtables.ptr[id];
  mir_idlist_push(&cx->vtables, MIR_NONE);
  const uint32_t built = build_vtable(cx, subst, recv, iface, name);
  cx->vtables.ptr[id] = built;
  return built;
}

MirValue lower_place_read(LowerFn *fn, MirValue addr, MirTy ret, bool nullable, bool ret_borrowed) {
  fn_unwind_site(fn, addr);
  MirValue part = nullable ? lower_opt_view_at(&fn->b, addr, ret)
                           : mir_ty_data(fn->cx->module, ret)->kind == MK_VOID ? mir_b_unit(&fn->b) : mir_b_load(&fn->b, addr, ret);
  if (!ret_borrowed && mir_needs_drop(fn->cx->module, ret)) {
    const MirTyData *rd = mir_ty_data(fn->cx->module, ret);
    part = rd->kind == MK_IFACE ? mir_b_emit1(&fn->b, MOP_IfaceOwn, part, mir_imm_none(), ret)
           : mir_tydata_is_alt(rd) ? mir_b_emit1(&fn->b, MOP_AltBorrow, part, mir_imm_none(), ret) : mir_b_clone(&fn->b, part, ret);
    mir_b_disown(&fn->b, part);
  }
  return part;
}

uint32_t lower_operation_reader(Lower *cx, MirTy iface_ty, uint32_t index, bool nullable, const MirTy *params, uint32_t nparams, MirTy ret) {
  const MirTyData *d = mir_ty_data(cx->module, iface_ty);
  const MirMethodSig *sig = &cx->module->ifaces.ptr[d->id].methods[index];
  const MsSpan iface = ms_names_span(&cx->module->names, cx->module->ifaces.ptr[d->id].name), op = ms_names_span(&cx->module->names, sig->name);
  MsStrBuild key = ms_strbuild_new();
  ms_strbuild_printf(&key, "%.*s.%.*s.read", (int)iface.len, (const char *)iface.ptr, (int)op.len, (const char *)op.ptr);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&key)), id = ms_names_intern(&cx->vtable_keys, ms_strbuild_span(&key));
  ms_strbuild_free(&key);
  if (id < cx->vtables.len) return cx->vtables.ptr[id];
  mir_idlist_push(&cx->vtables, MIR_NONE);
  if (nparams > LOWER_MAX_ARGS) return (void)lower_fail(cx, "an interface operation takes too many arguments"), MIR_NONE;
  MirParam *mp = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t i = 0; i < nparams; i++) mp[i] = (MirParam){params[i], (uint8_t)(i > 0 && mir_owns(sig->owned, i - 1) ? MM_MOVE : MM_BORROW)};
  const MirFunc stub = {.name = name, .params = mp, .nparams = nparams, .ret = ret, .ret_borrowed = mir_needs_drop(cx->module, ret)};
  LowerFn fn = lower_fn_begin(cx, 0, &stub, MFK_NORMAL, 0, false); fn.b.func.linkage = ML_INTERNAL; fn.b.func.loc.file = MIR_NONE;
  MirValue args[LOWER_MAX_ARGS]; mir_b_params(&fn.b, args, nparams);
  for (uint32_t i = 1; i < nparams; i++) if (i - 1 < sig->nparams && sig->params[i - 1] == MIR_PTR && params[i] != MIR_PTR) args[i] = mir_b_ptr_of(&fn.b, args[i]);
  const MirValue addr = mir_b_emit(&fn.b, MOP_Call, args, nparams, (MirImm){.tag = MI_METHOD, .a = d->id, .b = index}, MIR_PTR);
  mir_b_ret(&fn.b, lower_place_read(&fn, addr, ret, nullable, stub.ret_borrowed));
  const uint32_t built = lower_b_finish(&fn.b);
  cx->vtables.ptr[id] = built;
  return built;
}

/* ---- expression conversions ---- */

static const MsConversion *find_conversion(const MsFacts *facts, MsNode node) {
  size_t lo = 0, hi = facts->conversions.len;
  while (lo < hi) { const size_t mid = lo + (hi - lo) / 2; if (facts->conversions.ptr[mid].node < node) lo = mid + 1; else hi = mid; }
  return lo < facts->conversions.len && facts->conversions.ptr[lo].node == node ? &facts->conversions.ptr[lo] : NULL;
}

static MirValue view_as_interface(LowerFn *fn, const MsExpr *expr, const MsConversion *conv, MirValue value) {
  const uint32_t vt = lower_vtable(fn->cx, &fn->subst, conv->from, conv->to);
  if (vt == MIR_NONE) return fn_fail_val(fn, "a value cannot be viewed as this interface: a method of the interface has no body for its type");
  const MirImm imm = {.tag = MI_VTABLE, .a = vt}; const MirTy to = fn_type(fn, conv->to);
  const bool place = expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER;
  if (!place && fn->temps && fn_temp_closes(fn, conv->from) && fn_owns_result(fn, value) && fn_type(fn, conv->from) == fn_val_ty(fn, value)) {
    const bool held = fn_val_drops(fn, value); const MirValue owned = fn_own_temporary(fn, conv->from, value);
    return held ? fn_emit1(fn, MOP_IfaceBorrow, owned, imm, to) : mir_b_emit1(&fn->b, MOP_IfaceNew, owned, imm, to);
  }
  const bool shared = place ? ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE || fn_names_borrowed_place(fn, expr) : !fn_fresh_owner(fn, value);
  if (!((shared && fn_val_drops(fn, value)) || (place && fn->returns_borrow))) {
    if (fn_fresh_owner(fn, value)) mir_b_disown(&fn->b, value);
    return fn_emit1(fn, MOP_IfaceNew, value, imm, to);
  }
  if (!fn->returns_borrow) return fn_emit1(fn, MOP_IfaceBorrow, value, imm, to);
  const MirValue view = mir_b_emit1(&fn->b, MOP_IfaceNew, value, (MirImm){.tag = MI_VTABLE, .a = vt, .b = 1}, to);
  mir_b_disown(&fn->b, view);
  return view;
}

static MirValue apply_conversion(LowerFn *fn, const MsExpr *expr, const MsConversion *conv, MirValue value) {
  switch (conv->kind) {
  case MS_CONV_INTERFACE_VIEW: return view_as_interface(fn, expr, conv, value);
  case MS_CONV_OPTIONAL_WRAP: {
    const MirTy to = fn_type(fn, conv->to);
    if (fn_val_ty(fn, value) == to) return value;
    const MsTy payload = ms_ty_args(&fn->cx->program->types, conv->to)[0]; const MsTyTable *t = &fn->cx->program->types;
    if (payload != conv->from && !(fn_is_c_ptr_builtin(t, payload) && fn_is_c_ptr_builtin(t, conv->from))) {
      const MsConversion inner = {conv->node, MS_CONV_INTERFACE_VIEW, conv->from, payload};
      value = view_as_interface(fn, expr, &inner, value);
      if (value == MIR_NONE) return MIR_NONE;
      return fn_val_drops(fn, value) && !fn_fresh_owner(fn, value) ? mir_b_opt_view(&fn->b, value, to) : fn_opt_some(fn, value, to);
    }
    const MsRef *ref = expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, expr->id) : NULL;
    const bool of_temp = fn->read_moves && expr->kind == MS_E_MEMBER && (expr->u.member.left->kind == MS_E_CALL || expr->u.member.left->kind == MS_E_BINARY);
    const bool kept = ref != NULL && ref->kind != MS_REF_CASE && ref->kind != MS_REF_TYPE && ref->kind != MS_REF_CONSTANT && ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE && !of_temp;
    if (!fn_val_drops(fn, value) || (!kept && fn_fresh_owner(fn, value))) return fn_opt_some(fn, value, to);
    if (!mir_ty_opt_boxed(fn->cx->module, fn_val_ty(fn, value))) return mir_b_opt_view(&fn->b, value, to);
    const MirValue cell = mir_b_slot_with(&fn->b, fn_val_ty(fn, value), value, false);
    return mir_b_emit1(&fn->b, MOP_Conv, cell, mir_imm_none(), to);
  }
  case MS_CONV_NARROW: {
    const MirTy payload = fn_type(fn, conv->to); const MsRef *ref = fn_name_fact(fn, expr);
    const uint32_t pat = ref != NULL ? ref->local + (fn->lambda != NULL ? 1u : 0u) : 0;
    const bool bparam = ref != NULL && ref->kind == MS_REF_PARAM && pat < fn->b.func.nparams && fn->b.func.params[pat].mode != MM_MOVE;
    const bool moves = fn->narrow_take == expr || ((ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE || (fn->read_moves && expr->kind == MS_E_NAME && fn_is_last(fn, expr->id))) && fn_fresh_owner(fn, value));
    if (!bparam && moves) {
      MirTy taken = payload; MirValue unboxed = value;
      if (fn_val_ty(fn, value) == payload) mir_b_disown(&fn->b, value); else unboxed = fn_take_payload(fn, value, &taken);
      MirVar owner = 0;
      if (expr->kind == MS_E_NAME && fn_owned_local(fn, expr, &owner) && fn->b.vars.ptr[owner].mode == MM_MOVE) mir_b_def_var(&fn->b, owner, mir_b_opt_none(&fn->b, fn_val_ty(fn, value)));
      if (fn->narrow_take == expr || fn_val_drops(fn, unboxed)) fn_own(fn, fn_scope(fn), unboxed);
      return unboxed;
    }
    return fn_val_ty(fn, value) == payload ? value : mir_b_opt_get(&fn->b, value, payload);
  }
  case MS_CONV_FUNCTION_VALUE: return fn_adapt_function(fn, value, fn_type(fn, conv->to), conv->to);
  case MS_CONV_UINT_INDEX: return mir_b_emit1(&fn->b, MOP_Conv, value, mir_imm_none(), MIR_INT);
  case MS_CONV_DEREF: return fn_val_kind(fn, value) == MK_REF ? mir_b_load(&fn->b, value, fn_type(fn, conv->to)) : value;
  case MS_CONV_SHARED_BORROW: {
    const MirTyData *sd = fn_ty_data(fn, fn_val_ty(fn, value));
    const MirTy cell_ty = fn->cx->module->type_defs.ptr[sd->id].fields[0].ty;
    MirValue cell = fn_emit1(fn, MOP_TypeGet, value, mir_imm_field(sd->id, 0), cell_ty);
    if (fn_ty_data(fn, cell_ty)->is_opt) cell = mir_b_opt_get(&fn->b, cell, MIR_PTR);
    return mir_b_load(&fn->b, cell, fn_type(fn, conv->to));
  }
  default: return fn_fail_val(fn, "this conversion (kind %d) is not lowered yet", (int)conv->kind);
  }
}

const MsConversion *fn_conversion(const LowerFn *fn, const MsExpr *expr, MsConversionKind kind) {
  const MsConversion *c = find_conversion(fn->facts, expr->id), *end = fn->facts->conversions.ptr + fn->facts->conversions.len;
  for (; c != NULL && c < end && c->node == expr->id; c++) if (c->kind == kind) return c;
  return NULL;
}
MirValue fn_convert_until(LowerFn *fn, const MsExpr *expr, MirValue value, const MsConversion *stop) {
  const MsConversion *c = find_conversion(fn->facts, expr->id), *end = fn->facts->conversions.ptr + fn->facts->conversions.len;
  if (c == NULL || value == MIR_NONE) return value;
  const bool chain = c->kind == MS_CONV_NARROW || c->kind == MS_CONV_DEREF || c->kind == MS_CONV_SHARED_BORROW;
  for (const MsConversion *at = c; at < end && at->node == expr->id && at != stop && value != MIR_NONE && (at == c || chain); at++) value = apply_conversion(fn, expr, at, value);
  return value;
}
MsTy fn_read_type(const LowerFn *fn, const MsExpr *expr) {
  const MsConversion *s = fn_conversion(fn, expr, MS_CONV_SHARED_BORROW);
  if (s != NULL) return s->to;
  const MsConversion *c = find_conversion(fn->facts, expr->id);
  if (c == NULL || c->kind != MS_CONV_NARROW) return ms_facts_type(fn->facts, expr->id);
  const MsConversion *r = fn_conversion(fn, expr, MS_CONV_DEREF);
  return r != NULL ? r->to : c->to;
}

/* ---- static constant collections ---- */

typedef struct { MirInt64List words; } ConstRecipe;
typedef struct { Lower *cx; const MsFacts *facts; } ConstEval;
static bool encode_const(ConstEval *ev, const MsExpr *expr, MirTy ty, ConstRecipe *out);
static void cpush(ConstRecipe *out, int64_t w) { mir_int64list_push(&out->words, w); }
static MirTy cnode_ty(const ConstEval *ev, const MsExpr *e) {
  const LowerSubst empty = {0};
  return lower_type(ev->cx, &empty, ms_facts_type(ev->facts, e->id));
}

static const MsExpr *constant_init(ConstEval *ev, const MsExpr *expr, const MsFacts **facts) {
  const MsRef *ref = expr->kind == MS_E_NAME ? ms_facts_ref(ev->facts, expr->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_CONSTANT) return NULL;
  const MsSymbolId id = fn_symbol_at(ev->cx, ref->decl);
  const MsDecl *d = id == 0 ? NULL : ev->cx->program->symbols.ptr[id].decl;
  if (d == NULL || d->kind != MS_D_CONST || d->u.konst.value == NULL) return NULL;
  *facts = ev->facts; ev->facts = &ev->cx->program->modules.ptr[ref->decl.module].facts;
  return d->u.konst.value;
}
static bool literal_bits(const ConstEval *ev, const MsExpr *expr, MirTy ty, bool neg, uint64_t *bits) {
  const MsSpan text = ms_names_span(ev->cx->program->names, expr->u.sym);
  if (ty == MIR_FLOAT || ty == MIR_FLOAT32) {
    MsStrBuild d = ms_strbuild_new(); double v = 0;
    for (size_t i = 0; i < text.len; i++) if (text.ptr[i] != '_') ms_strbuild_append_byte(&d, text.ptr[i]);
    const bool ok = ms_parse_float(ms_strbuild_span(&d), &v) == MS_PARSE_FLOAT_OK;
    ms_strbuild_free(&d);
    if (neg) v = -v;
    __builtin_memcpy(bits, &v, sizeof *bits);
    return ok;
  }
  const bool ok = fn_number_bits(text, bits);
  if (neg) *bits = 0 - *bits;
  return ok;
}
static bool eval_number(ConstEval *ev, const MsExpr *expr, MirTy ty, uint64_t *bits);
static bool int_binary(int op, int64_t x, int64_t y, int64_t *out) {
  switch (op) {
  case MS_B_ADD: return !__builtin_add_overflow(x, y, out);
  case MS_B_SUB: return !__builtin_sub_overflow(x, y, out);
  case MS_B_MUL: return !__builtin_mul_overflow(x, y, out);
  case MS_B_DIV: if (y == 0 || (x == INT64_MIN && y == -1)) return false; *out = x / y; return true;
  case MS_B_REM: if (y == 0) return false; *out = y == -1 ? 0 : x % y; return true;
  case MS_B_BITAND: *out = x & y; return true;
  case MS_B_BITOR: *out = x | y; return true;
  case MS_B_BITXOR: *out = x ^ y; return true;
  case MS_B_SHL: if (y < 0) return false; *out = y > 63 ? 0 : (int64_t)((uint64_t)x << y); return true;
  case MS_B_SHR: if (y < 0) return false; *out = x >> (y > 63 ? 63 : y); return true;
  case MS_B_USHR: if (y < 0) return false; *out = y > 63 ? 0 : (int64_t)((uint64_t)x >> y); return true;
  default: return false;
  }
}
static bool eval_operator(ConstEval *ev, const MsExpr *e, MirTy ty, uint64_t *bits) {
  const bool un = e->kind == MS_E_UNARY;
  if (un && e->op != MS_U_NEG && e->op != MS_U_PLUS && !(e->op == MS_U_BITNOT && ty == MIR_INT)) return false;
  uint64_t l = 0, r = 0;
  if (!eval_number(ev, e->u.bin.left, ty, &l)) return false;
  if (un) {
    if (e->op == MS_U_PLUS) { *bits = l; return true; }
    if (e->op == MS_U_BITNOT) { *bits = ~l; return true; }
    if (ty == MIR_INT) return !__builtin_sub_overflow((int64_t)0, (int64_t)l, (int64_t *)bits);
    double d = 0; __builtin_memcpy(&d, &l, sizeof d); d = -d; __builtin_memcpy(bits, &d, sizeof d);
    return true;
  }
  if (!eval_number(ev, e->u.bin.right, ty, &r)) return false;
  if (ty == MIR_INT) return int_binary(e->op, (int64_t)l, (int64_t)r, (int64_t *)bits);
  if (e->op != MS_B_ADD && e->op != MS_B_SUB && e->op != MS_B_MUL && e->op != MS_B_DIV) return false;
  double a = 0, b = 0; __builtin_memcpy(&a, &l, sizeof a); __builtin_memcpy(&b, &r, sizeof b);
  const double res = e->op == MS_B_ADD ? a + b : e->op == MS_B_SUB ? a - b : e->op == MS_B_MUL ? a * b : a / b;
  __builtin_memcpy(bits, &res, sizeof res);
  return true;
}
static bool eval_number(ConstEval *ev, const MsExpr *e, MirTy ty, uint64_t *bits) {
  const MsFacts *saved = ev->facts; const MsExpr *init = constant_init(ev, e, &saved);
  if (init != NULL) { const bool ok = eval_number(ev, init, ty, bits); ev->facts = saved; return ok; }
  if (cnode_ty(ev, e) != ty) return false;
  if (e->kind == MS_E_NUMBER) return literal_bits(ev, e, ty, false, bits);
  if (e->kind == MS_E_UNARY && e->op == MS_U_NEG && e->u.bin.left->kind == MS_E_NUMBER) return cnode_ty(ev, e->u.bin.left) == ty && literal_bits(ev, e->u.bin.left, ty, true, bits);
  return (e->kind == MS_E_UNARY || e->kind == MS_E_BINARY) && (ty == MIR_INT || ty == MIR_FLOAT) && eval_operator(ev, e, ty, bits);
}
static bool eval_text(ConstEval *ev, const MsExpr *e, MsStrBuild *text) {
  const MsFacts *saved = ev->facts; const MsExpr *init = constant_init(ev, e, &saved);
  if (init != NULL) { const bool ok = eval_text(ev, init, text); ev->facts = saved; return ok; }
  if (e->kind == MS_E_BINARY) return e->op == MS_B_ADD && cnode_ty(ev, e) == MIR_STR && eval_text(ev, e->u.bin.left, text) && eval_text(ev, e->u.bin.right, text);
  if (e->kind != MS_E_TEXT || cnode_ty(ev, e) != MIR_STR) return false;
  for (uint32_t i = 0; i < e->u.text.len; i++) {
    const MsTextPart *pt = &e->u.text.ptr[i];
    if (pt->expr == NULL) { ms_strbuild_append(text, pt->lit); continue; }
    const MirTy hole = cnode_ty(ev, pt->expr); uint64_t bits = 0;
    if (hole == MIR_STR) { if (!eval_text(ev, pt->expr, text)) return false; }
    else if (hole == MIR_INT && eval_number(ev, pt->expr, MIR_INT, &bits)) ms_strbuild_append_i64(text, (int64_t)bits);
    else if (hole == MIR_BOOL && pt->expr->kind == MS_E_BOOL) ms_strbuild_append_text(text, pt->expr->u.flag ? "true" : "false");
    else return false;
  }
  return true;
}
static bool encode_const(ConstEval *ev, const MsExpr *e, MirTy ty, ConstRecipe *out) {
  const MirTyData *d = mir_ty_data(ev->cx->module, ty);
  const MsFacts *saved = ev->facts; const MsExpr *init = constant_init(ev, e, &saved);
  if (init != NULL) { const bool ok = encode_const(ev, init, ty, out); ev->facts = saved; return ok; }
  if (d->is_opt) {
    const MirTy in = d->elem;
    if (!(in == MIR_STR || mir_is_scalar(ev->cx->module, in) || mir_ty_is_list(ev->cx->module, in, NULL) || mir_ty_is_map_or_set(ev->cx->module, in))) return false;
    if (e->kind == MS_E_NAME && lower_name_is(ev->cx, e->u.sym, "null")) { cpush(out, 0); return true; }
    cpush(out, 1); return encode_const(ev, e, in, out);
  }
  if (d->kind == MK_ALT) {
    const MsRef *ref = (e->kind == MS_E_NAME || e->kind == MS_E_MEMBER) ? ms_facts_ref(ev->facts, e->id) : NULL;
    const MsTy chk = ms_facts_type(ev->facts, e->id); const MirAltDef *def = &ev->cx->module->alts.ptr[d->id];
    const LowerSubst empty = {0};
    if (ref == NULL || ref->kind != MS_REF_CASE || (chk != MS_TY_NONE && lower_type(ev->cx, &empty, chk) != ty) || ref->index >= def->ncases || def->cases[ref->index].nfields != 0) return false;
    cpush(out, ref->index); return true;
  }
  if (cnode_ty(ev, e) != ty) return false;
  MirTy seq_elem = MIR_NONE;
  if (mir_ty_is_list(ev->cx->module, ty, &seq_elem)) {
    if (e->kind != MS_E_LIST) return false;
    cpush(out, e->u.list.len);
    for (uint32_t i = 0; i < e->u.list.len; i++) if (!encode_const(ev, e->u.list.ptr[i], seq_elem, out)) return false;
    return true;
  }
  MirTy map_k = MIR_NONE, map_v = MIR_NONE;
  if (mir_ty_is_map(ev->cx->module, ty, &map_k, &map_v)) {
    if (e->kind != MS_E_MAP || (map_k != MIR_INT && map_k != MIR_STR)) return false;
    const uint32_t n = e->u.map.len;
    ConstRecipe *ks = MS_ARENA_NEW_ARRAY(&ev->cx->module->arena, ConstRecipe, (size_t)n + 1), *vs = MS_ARENA_NEW_ARRAY(&ev->cx->module->arena, ConstRecipe, (size_t)n + 1);
    uint32_t dist = 0; bool ok = true;
    for (uint32_t i = 0; ok && i < n; i++) {
      ConstRecipe k = {0}, v = {0};
      ok = e->u.map.ptr[i].value != NULL && encode_const(ev, e->u.map.ptr[i].key, map_k, &k) && encode_const(ev, e->u.map.ptr[i].value, map_v, &v);
      uint32_t at = 0; while (ok && at < dist && ks[at].words.ptr[0] != k.words.ptr[0]) at++;
      if (!ok) { mir_int64list_free(&k.words); mir_int64list_free(&v.words); continue; }
      if (at == dist) { ks[dist] = k; vs[dist++] = v; } else { mir_int64list_free(&k.words); mir_int64list_free(&vs[at].words); vs[at] = v; }
    }
    if (ok) cpush(out, dist);
    for (uint32_t i = 0; i < dist; i++) {
      for (size_t w = 0; ok && w < ks[i].words.len; w++) cpush(out, ks[i].words.ptr[w]);
      for (size_t w = 0; ok && w < vs[i].words.len; w++) cpush(out, vs[i].words.ptr[w]);
      mir_int64list_free(&ks[i].words); mir_int64list_free(&vs[i].words);
    }
    return ok;
  }
  if (ty == MIR_STR) {
    MsStrBuild text = ms_strbuild_new(); const bool ok = eval_text(ev, e, &text);
    if (ok) cpush(out, (int64_t)mir_add_string(ev->cx->module, ms_strbuild_span(&text)));
    ms_strbuild_free(&text); return ok;
  }
  if (!mir_is_scalar(ev->cx->module, ty)) return false;
  uint64_t bits = 0;
  if (e->kind == MS_E_BOOL) { cpush(out, e->u.flag ? 1 : 0); return ty == MIR_BOOL; }
  if (ty == MIR_BOOL || !eval_number(ev, e, ty, &bits)) return false;
  cpush(out, (int64_t)bits); return true;
}

MirValue lower_constant_view(Lower *cx, MirBuilder *b, const MsFacts *facts, const MsExpr *expr) {
  if (expr->kind != MS_E_LIST && expr->kind != MS_E_MAP) return MIR_NONE;
  ConstEval ev = {.cx = cx, .facts = facts};
  const MirTy ty = cnode_ty(&ev, expr);
  if (!mir_ty_is_list(cx->module, ty, NULL) && !mir_ty_is_map_or_set(cx->module, ty)) return MIR_NONE;
  ConstRecipe r = {0};
  const bool ok = encode_const(&ev, expr, ty, &r) && r.words.len != 0 && r.words.ptr[0] != 0;
  uint32_t id = 0;
  if (ok) {
    MirModule *m = cx->module; const uint32_t words = (uint32_t)r.words.len, count = (uint32_t)r.words.ptr[0];
    for (id = 0; id < m->list_consts.len; id++) {
      const MirListConst *k = &m->list_consts.ptr[id];
      if (k->ty == ty && k->words == words && k->count == count && __builtin_memcmp(&m->list_const_values.ptr[k->start], r.words.ptr, words * sizeof(int64_t)) == 0) break;
    }
    if (id == m->list_consts.len) {
      const MirListConst added = {.start = (uint32_t)m->list_const_values.len, .words = words, .count = count, .ty = ty};
      for (uint32_t i = 0; i < words; i++) mir_int64list_push(&m->list_const_values, r.words.ptr[i]);
      mir_list_const_list_push(&m->list_consts, added);
    }
  }
  mir_int64list_free(&r.words);
  return ok ? mir_b_emit0(b, MOP_ConstView, mir_imm_int((int64_t)id), ty) : MIR_NONE;
}
MirValue fn_constant_view(LowerFn *fn, const MsExpr *expr) { return lower_constant_view(fn->cx, &fn->b, fn->facts, expr); }

/* ---- vtable type IDs and test/bench entry lowering (formerly lower_file.c) ---- */

static uint64_t hex16_to_u64(const uint8_t hex[16]) {
  uint64_t acc = 0;
  for (unsigned i = 0; i < 16; i++) acc = (acc << 4) | (uint64_t)(hex[i] >= '0' && hex[i] <= '9' ? hex[i] - '0' : hex[i] - 'a' + 10);
  return acc;
}

static void hash_module_id(const MsCheckProgram *program, uint32_t module, MsSha256 *ctx) {
  if (module < program->modules.len) ms_sha256_span(ctx, ms_names_span(program->names, program->modules.ptr[module].id));
  else ms_sha256_u32(ctx, module);
}

static void hash_qual_type(const MsCheckProgram *program, MsTy ty, MsSha256 *ctx) {
  if (ty == MS_TY_NONE) { ms_sha256_u8(ctx, 0); return; }
  const MsTyTable *types = &program->types;
  const MsTyRow *row = ms_ty_row(types, ty);
  ms_sha256_u8(ctx, 1);
  ms_sha256_u8(ctx, row->kind);
  ms_sha256_u8(ctx, row->builtin);
  ms_sha256_u8(ctx, row->result_ref ? 1 : 0);
  const bool has_def = row->def != 0 && (row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE ||
                                        row->kind == MS_TY_CONTRACT || row->kind == MS_TY_NATIVE);
  if (has_def) {
    const MsDef *def = ms_defs_get(&program->defs, row->def);
    ms_sha256_u8(ctx, 2);
    if (def->symbol != 0 && def->symbol < program->symbols.len) {
      const MsSymbol *sym = &program->symbols.ptr[def->symbol];
      hash_module_id(program, sym->module, ctx);
      ms_sha256_span(ctx, ms_names_span(program->names, sym->name));
    } else {
      ms_sha256_span(ctx, ms_names_span(program->names, row->name));
    }
  } else {
    ms_sha256_u8(ctx, 1);
    ms_sha256_span(ctx, ms_names_span(program->names, row->name));
  }
  ms_sha256_u32(ctx, row->arg_count);
  const MsTy *args = ms_ty_args(types, ty);
  for (uint32_t i = 0; i < row->arg_count; i++) hash_qual_type(program, args[i], ctx);
  ms_sha256_u32(ctx, row->param_count);
  const MsTyParam *params = ms_ty_params(types, ty);
  for (uint32_t i = 0; i < row->param_count; i++) {
    ms_sha256_u8(ctx, params[i].flags);
    hash_qual_type(program, params[i].ty, ctx);
  }
  hash_qual_type(program, row->result, ctx);
}

uint64_t lower_vtable_type_id(const Lower *cx, MsTy iface, MsTy receiver) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, ms_span_of_text("ms-vt-id-v1"));
  hash_qual_type(cx->program, iface, &ctx);
  hash_qual_type(cx->program, receiver, &ctx);
  uint8_t hex[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&ctx, hex);
  const uint64_t id = hex16_to_u64(hex);
  return id != 0 ? id : 1;
}

static MsSymbolId find_scope_symbol(const MsCheckProgram *program, uint32_t module, const char *name) {
  MsName id = MS_NAME_EMPTY;
  if (!ms_names_find(program->names, ms_span_of_text(name), &id)) return 0;
  const MsSymbolId *found = ms_scope_get(&program->modules.ptr[module].scope, id);
  return found != NULL ? *found : 0;
}

/* ---- test & bench entries (`ms_lower_tests`, `ms_lower_benches`) ---- */

typedef struct TestRun {
  Lower *cx;
  uint32_t plain, run_files, driver;
  MirTy test_fn, runner_fn;
  uint32_t next_index;
  bool bench;
  MsSymbolId fixture_driver;
} TestRun;

static MsSymbolId module_symbol(const MsCheckProgram *program, const char *module, const char *name) {
  for (uint32_t i = program->user_modules; i < program->modules.len; i++) {
    if (ms_span_ends_with_text(ms_names_span(program->names, program->modules.ptr[i].file), module)) {
      return find_scope_symbol(program, i, name);
    }
  }
  return 0;
}

static uint32_t lower_sym_inst(Lower *cx, MsSymbolId sym, const MsTy *args, uint32_t nargs) {
  const LowerTarget target = lower_symbol_target(cx, sym);
  return lower_instance(cx, &target, args, nargs, NULL);
}

static LowerFn test_closure_begin(Lower *cx, uint32_t mod, MirTy fn_ty, uint32_t nvars, bool init, uint32_t *slot_out,
                                  MirValue *params, uint32_t nparams) {
  *slot_out = lower_closure_func(cx, fn_ty, NULL, 0);
  const MirFunc reserved = cx->module->funcs.ptr[*slot_out];
  LowerFn fn = lower_fn_begin(cx, mod, &reserved, MFK_CLOSURE, nvars, init);
  mir_b_params(&fn.b, params, nparams);
  return fn;
}

static uint32_t test_fn_finish(LowerFn *fn, uint32_t slot, bool ok, MirFuncKind kind, MirLinkage linkage, MirValue ret,
                               bool unwind, const char *err) {
  if (unwind) {
    fn_scope_unwind(fn, 0);
    mir_b_ret(&fn->b, ret);
  }
  return lower_fn_finish(fn, slot, ok, kind, linkage, err) ? slot : MIR_NONE;
}

static MirValue closures_list(LowerFn *fn, const uint32_t *funcs, uint32_t count, MirTy elem_ty, MirTy list_ty) {
  MirTy seq_elem = MIR_NONE;
  (void)mir_ty_is_list(fn->cx->module, list_ty, &seq_elem);
  if (count == 0) return fn_build_list_new(fn, list_ty, seq_elem, MIR_NONE);
  MirValue *items = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, count);
  for (uint32_t i = 0; i < count; i++) items[i] = fn_emit0(fn, MOP_ClosureNew, mir_imm_func(funcs[i]), elem_ty);
  if (mir_needs_drop(fn->cx->module, seq_elem)) {
    for (uint32_t i = 0; i < count; i++) mir_b_disown(&fn->b, items[i]);
  }
  return fn_build_list_lit(fn, list_ty, seq_elem, items, count);
}

static uint32_t lower_test(TestRun *run, uint32_t module_index, const MsDecl *decl, MirTy test_fn, MsTy fixture) {
  Lower *cx = run->cx;
  if (cx->hir_lower) {
    const uint32_t hir_slot = lower_hir_try_test(cx, module_index, decl, test_fn);
    if (hir_slot != MIR_NONE) return hir_slot;
  }
  const uint32_t *lc = cx->program->modules.ptr[module_index].facts.local_counts;
  uint32_t slot = MIR_NONE;
  MirValue values[2];
  LowerFn fn = test_closure_begin(cx, module_index, test_fn, lc != NULL ? lc[decl->id] : 0, true, &slot, values, fixture == MS_TY_NONE ? 1 : 2);
  fn.param_vars = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirVar, 2);
  if (fixture != MS_TY_NONE) fn_bind_var_param(&fn, &fn.param_vars[0], values[1], fn_type(&fn, fixture));
  fn_find_shared(&fn, decl->u.test.body);
  if (decl->u.test.bench && decl->u.test.body.len > 0) fn.sink_stmt = decl->u.test.body.ptr[decl->u.test.body.len - 1];
  const bool ok = fn_stmts(&fn, decl->u.test.body);
  const MirValue done = !fn.terminated ? fn_result_wrap(&fn, MIR_NONE) : MIR_NONE;
  if (test_fn_finish(&fn, slot, ok, MFK_CLOSURE, ML_INTERNAL, done, !fn.terminated, "a test function could not be built") == MIR_NONE) return MIR_NONE;
  cx->module->funcs.ptr[slot].runs_once = !decl->u.test.bench;
  cx->module->funcs.ptr[slot].display = lower_fmt_name(cx, decl->u.test.bench ? "bench %.*s" : "test %.*s",
                                                       (int)decl->u.test.name.len, (const char *)decl->u.test.name.ptr);
  return slot;
}

static uint32_t bench_closure(TestRun *run, uint32_t mod, uint32_t body, MirTy test_fn, MsTy fixture, int64_t per) {
  Lower *cx = run->cx;
  const uint32_t driver = fixture != MS_TY_NONE ? lower_sym_inst(cx, run->fixture_driver, &fixture, 1) : run->driver;
  if (driver == MIR_NONE) return MIR_NONE;
  uint32_t slot = MIR_NONE;
  MirValue values[2];
  LowerFn fn = test_closure_begin(cx, mod, test_fn, 0, false, &slot, values, fixture != MS_TY_NONE ? 2 : 1);
  const MirValue closure = fn_emit0(&fn, MOP_ClosureNew, mir_imm_func(body), test_fn);
  if (cx->module->funcs.ptr[driver].params[0].mode == MM_MOVE) mir_b_disown(&fn.b, closure);
  const MirValue args[3] = {closure, mir_b_iconst(&fn.b, per), fixture != MS_TY_NONE ? values[1] : MIR_NONE};
  const MirValue result = mir_b_call(&fn.b, driver, args, fixture != MS_TY_NONE ? 3 : 2);
  fn_own_result(&fn, result);
  mir_b_disown(&fn.b, result);
  return test_fn_finish(&fn, slot, true, MFK_CLOSURE, ML_INTERNAL, result, true, "a test function could not be built");
}

static uint32_t *lower_test_list(TestRun *run, uint32_t mod, const MsDecl **decls, uint32_t count, MirTy test_fn, MsTy fixture) {
  uint32_t *tests = MS_ARENA_NEW_ARRAY(&run->cx->module->arena, uint32_t, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) {
    tests[i] = lower_test(run, mod, decls[i], test_fn, fixture);
    if (tests[i] != MIR_NONE && run->bench) tests[i] = bench_closure(run, mod, tests[i], test_fn, fixture, decls[i]->u.test.per);
    if (tests[i] == MIR_NONE) return NULL;
  }
  return tests;
}

static MirValue indices_list(LowerFn *fn, uint32_t count, uint32_t first_index, MirTy indices_ty) {
  if (count == 0) return fn_build_list_new(fn, indices_ty, MIR_INT, MIR_NONE);
  MirValue *idx = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) idx[i] = mir_b_iconst(&fn->b, (int64_t)first_index + i);
  return fn_build_list_lit(fn, indices_ty, MIR_INT, idx, count);
}

static uint32_t lower_runner_call(TestRun *run, uint32_t mod, uint32_t driver, uint32_t file, const uint32_t *tests,
                                  uint32_t count, uint32_t first_index, MirTy test_fn, MirTy closures_ty, MirTy indices_ty) {
  Lower *cx = run->cx;
  uint32_t slot = MIR_NONE;
  MirValue params[3], args[5];
  LowerFn fn = test_closure_begin(cx, mod, run->runner_fn, 0, false, &slot, params, 3);
  args[0] = mir_b_iconst(&fn.b, file);
  args[1] = closures_list(&fn, tests, count, test_fn, closures_ty);
  args[2] = indices_list(&fn, count, first_index, indices_ty);
  args[3] = params[1];
  args[4] = params[2];
  fn_own_result(&fn, mir_b_call(&fn.b, driver, args, 5));
  return test_fn_finish(&fn, slot, true, MFK_CLOSURE, ML_INTERNAL, MIR_NONE, true, "a test function could not be built");
}

static uint32_t lower_fixture_runner(TestRun *run, uint32_t mod, uint32_t file, MsSymbolId factory,
                                     const MsDecl **decls, uint32_t count, uint32_t first_index) {
  static const MsHook HOOKS[4] = {MS_HOOK_BEFORE_ALL, MS_HOOK_BEFORE_EACH, MS_HOOK_AFTER_EACH, MS_HOOK_AFTER_ALL};
  Lower *cx = run->cx;
  const MsTy fixture = ms_ty_result(&cx->program->types, cx->program->symbols.ptr[factory].ty);
  const uint32_t f_run = lower_sym_inst(cx, module_symbol(cx->program, "internal/test/runner.ms", "run_fixture_file"), &fixture, 1);
  if (f_run == MIR_NONE) return MIR_NONE;
  const MirParam *rp = cx->module->funcs.ptr[f_run].params;
  const MirTyData *record = mir_ty_data(cx->module, rp[0].ty);
  /* Fixture[F] fields: make, before_all, before_each, after_each, after_all, tests. Lowering the tests and hooks adds
   * types, which moves `type_defs`, so the field types are copied out first. */
  MirTy field_ty[6];
  for (uint32_t i = 0; i < 6; i++) field_ty[i] = cx->module->type_defs.ptr[record->id].fields[i].ty;
  MirTy test_fn = MIR_NONE;
  (void)mir_ty_is_list(cx->module, field_ty[5], &test_fn);
  const uint32_t *tests = lower_test_list(run, mod, decls, count, test_fn, fixture);
  const uint32_t make_fn = tests != NULL ? lower_sym_inst(cx, factory, NULL, 0) : MIR_NONE;
  const uint32_t make = make_fn != MIR_NONE ? lower_forwarding_closure(cx, field_ty[0], make_fn) : MIR_NONE;
  if (make == MIR_NONE) return MIR_NONE;
  uint32_t hooks[5];
  hooks[0] = make;
  for (uint32_t i = 0; i < 4; i++) {
    const uint32_t m = lower_named_method(cx, fixture, HOOKS[i]);
    uint32_t h = MIR_NONE;
    if (m != MIR_NONE) {
      h = lower_forwarding_closure(cx, field_ty[1 + i], m);
    } else {
      MirValue p[2];
      LowerFn hook = test_closure_begin(cx, mod, field_ty[1 + i], 0, false, &h, p, 2);
      const MirValue done = fn_result_wrap(&hook, MIR_NONE);
      h = test_fn_finish(&hook, h, true, MFK_CLOSURE, ML_INTERNAL, done, true, "a test function could not be built");
    }
    if (h == MIR_NONE) return MIR_NONE;
    hooks[1 + i] = h;
  }
  uint32_t slot = MIR_NONE;
  MirValue params[3], args[5], fields[6];
  LowerFn fn = test_closure_begin(cx, mod, run->runner_fn, 0, false, &slot, params, 3);
  for (uint32_t i = 0; i < 5; i++) fields[i] = fn_emit0(&fn, MOP_ClosureNew, mir_imm_func(hooks[i]), field_ty[i]);
  fields[5] = closures_list(&fn, tests, count, test_fn, field_ty[5]);
  args[0] = fn_emit(&fn, MOP_TypeNew, fields, 6, mir_imm_type(record->id), rp[0].ty);
  args[1] = mir_b_iconst(&fn.b, file);
  args[2] = indices_list(&fn, count, first_index, rp[2].ty);
  args[3] = params[1];
  args[4] = params[2];
  fn_own_result(&fn, mir_b_call(&fn.b, f_run, args, 5));
  return test_fn_finish(&fn, slot, true, MFK_CLOSURE, ML_INTERNAL, MIR_NONE, true, "a test function could not be built");
}

static bool lower_file_tests(TestRun *run, uint32_t mod, uint32_t *runners, uint32_t *nrunners) {
  const MsModule *tree = run->cx->program->modules.ptr[mod].tree;
  const MsDecl **decls = MS_ARENA_NEW_ARRAY(&run->cx->module->arena, const MsDecl *, (size_t)tree->ndecls + 1);
  uint32_t count = 0;
  for (uint32_t i = 0; i < tree->ndecls; i++) if (tree->decls[i]->kind == MS_D_TEST && tree->decls[i]->u.test.bench == run->bench) decls[count++] = tree->decls[i];
  if (count == 0) return true;
  const uint32_t first = run->next_index;
  run->next_index += count;
  const MsSymbolId f_sym = find_scope_symbol(run->cx->program, mod, "make_fixture");
  const bool has_f = f_sym != 0 && run->cx->program->symbols.ptr[f_sym].kind == MS_SYMBOL_FN && run->cx->program->symbols.ptr[f_sym].ty != MS_TY_NONE;
  uint32_t runner = MIR_NONE;
  if (has_f) {
    runner = lower_fixture_runner(run, mod, *nrunners, f_sym, decls, count, first);
  } else {
    const uint32_t *tests = lower_test_list(run, mod, decls, count, run->test_fn, MS_TY_NONE);
    const MirParam *plain = run->cx->module->funcs.ptr[run->plain].params;
    if (tests != NULL) runner = lower_runner_call(run, mod, run->plain, *nrunners, tests, count, first, run->test_fn, plain[1].ty, plain[2].ty);
  }
  runners[(*nrunners)++] = runner;
  return runner != MIR_NONE;
}

static bool lower_blocks(MsCheckProgram *program, MirModule *module, MsStrBuild *error, bool bench) {
  Lower cx;
  lower_init(&cx, program, module, error);
  TestRun run = {.cx = &cx, .bench = bench};
  const MsSymbolId p_sym = module_symbol(program, "internal/test/runner.ms", "run_plain_file");
  const MsSymbolId f_sym = module_symbol(program, "internal/test/runner.ms", "run_test_files");
  run.plain = p_sym != 0 ? lower_sym_inst(&cx, p_sym, NULL, 0)
                         : ((void)lower_fail(&cx, "the test runner `run_plain_file` is not loaded"), MIR_NONE);
  run.run_files = run.plain == MIR_NONE ? MIR_NONE
                  : f_sym != 0          ? lower_sym_inst(&cx, f_sym, NULL, 0)
                                        : ((void)lower_fail(&cx, "the test runner `run_test_files` is not loaded"), MIR_NONE);
  bool ok = run.run_files != MIR_NONE;
  if (ok && bench) {
    const MsSymbolId drv = module_symbol(program, "test/bench.ms", "run_bench_block");
    run.driver = drv != 0 ? lower_sym_inst(&cx, drv, NULL, 0) : MIR_NONE;
    run.fixture_driver = module_symbol(program, "test/bench.ms", "run_bench_fixture");
    ok = (drv != 0 || lower_fail(&cx, "the bench driver @std/test/bench.ms is not loaded")) && run.driver != MIR_NONE && run.fixture_driver != 0;
  }
  if (ok) {
    const MirFunc files_fn = module->funcs.ptr[run.run_files];
    (void)mir_ty_is_list(module, files_fn.params[0].ty, &run.runner_fn);
    (void)mir_ty_is_list(module, module->funcs.ptr[run.plain].params[1].ty, &run.test_fn);
    uint32_t *runners = MS_ARENA_NEW_ARRAY(&module->arena, uint32_t, (size_t)program->user_modules + 1);
    uint32_t nrunners = 0;
    for (uint32_t i = 0; ok && i < program->user_modules; i++) ok = lower_file_tests(&run, i, runners, &nrunners);
    if (ok) {
      MirParam none = {0};
      MirFunc entry;
      mir_func_init(module, &entry, mir_name(module, ms_span_of_text("main.tests")), &none, 0, files_fn.ret);
      const uint32_t slot = mir_add_func(module, &entry);
      const MirFunc reserved = module->funcs.ptr[slot];
      LowerFn fn = lower_fn_begin(&cx, 0, &reserved, MFK_NORMAL, 0, false);
      const MirValue result = mir_b_call1(&fn.b, run.run_files, closures_list(&fn, runners, nrunners, run.runner_fn, files_fn.params[0].ty));
      fn_own_result(&fn, result);
      mir_b_disown(&fn.b, result);
      module->entry = test_fn_finish(&fn, slot, true, MFK_NORMAL, ML_EXPORT, result, true, "the test entry could not be built");
      ok = module->entry != MIR_NONE && lower_pending(&cx);
    }
  }
  lower_release(&cx);
  return ok && !cx.failed;
}

bool ms_lower_tests(MsCheckProgram *program, MirModule *module, MsStrBuild *error) { return lower_blocks(program, module, error, false); }
bool ms_lower_benches(MsCheckProgram *program, MirModule *module, MsStrBuild *error) { return lower_blocks(program, module, error, true); }
