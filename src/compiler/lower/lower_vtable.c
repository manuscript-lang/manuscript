/* Interface vtables and their thunks: how a value of a concrete type answers the operations of an interface. */
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_c_abi.h"
#include "compiler/own/own.h"
#include "compiler/check/methods.h"

enum { LOWER_THUNK_PARAMS = 33 };

/* What a thunk owns when an interface argument turns out to be another type: the arguments it was given by value
 * (`moved`, one flag per parameter) and, when it takes its receiver, the receiver's block. */
typedef struct {
  const bool *moved;
  uint32_t count;
  MirValue recv_block;
  MirTy recv_ty;
} IfaceMismatch;

/* Branches to a return of false (or unreachable) unless `args[at]` holds the type behind vtable `own`, releasing
 * what the thunk owns on that path first so nothing leaks. */
static void require_same_iface(MirBuilder *b, const MirValue *args, uint32_t at, uint32_t own, MirTy ret, const IfaceMismatch *owned) {
  const MirValue same = mir_b_emit1(b, MOP_IfaceIs, args[at], (MirImm){.tag = MI_VTABLE, .a = own}, MIR_BOOL);
  const MirBlock yes = lower_branch_fail(b, same, false, false);
  for (uint32_t j = 1; j < owned->count; j++)
    if (owned->moved[j]) mir_b_drop(b, args[j]);
  if (owned->recv_block != MIR_NONE) {
    mir_b_drop(b, mir_b_load_or_take(b, owned->recv_block, owned->recv_ty, true));
    (void)mir_b_emit1(b, MOP_Free, owned->recv_block, mir_imm_none(), MIR_NONE);
  }
  if (ret == MIR_BOOL)
    mir_b_ret(b, mir_b_bconst(b, false));
  else
    mir_b_unreachable(b);
  mir_b_switch_to(b, yes);
}

/* Replaces the interface value `args[at]`, already known to hold the right type, by the value inside it. */
static void unwrap_iface_self(MirBuilder *b, MirValue *args, uint32_t at, MirTy target_ty, bool moved) {
  const MirValue data = mir_b_emit1(b, MOP_Leaf, args[at], mir_imm_kind(MWD_DATA), MIR_PTR);
  args[at] = target_ty == MIR_PTR ? data : mir_b_load_or_take(b, data, target_ty, moved);
}

/* An interface value whose payload moved into a call: free the block that held it unless it only viewed another
 * value (the payload itself is the callee's now). */
static void release_moved_iface(MirBuilder *b, MirValue iface) {
  const MirBlock boxed = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue table = mir_b_emit1(b, MOP_Leaf, iface, mir_imm_kind(MWD_TABLE), MIR_INT);
  const MirValue tag = mir_b_binop(b, MOP_And, table, mir_b_iconst(b, MIR_IFACE_TAG_MASK));
  mir_b_cond(b, mir_b_icmp(b, MCC_NE, tag, mir_b_iconst(b, MIR_IFACE_TAG_VIEW)), boxed, done);
  mir_b_switch_to(b, boxed);
  (void)mir_b_emit1(b, MOP_Free, mir_b_emit1(b, MOP_Leaf, iface, mir_imm_kind(MWD_DATA), MIR_PTR), mir_imm_none(), MIR_NONE);
  mir_b_jmp(b, done);
  mir_b_switch_to(b, done);
  mir_b_forget(b, iface);
}

static uint32_t method_thunk(Lower *cx, uint32_t method, MirTy data_ty, MsName name, bool changes_receiver,
                             const MirMethodSig *sig, uint32_t own) {
  const MirFunc target = cx->module->funcs.ptr[method];
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)target.nparams + 1);
  __builtin_memcpy(params, target.params, target.nparams * sizeof *params);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) {
    const MirTy declared = sig->params[i - 1];
    if (declared != params[i].ty && mir_ty_data(cx->module, declared)->kind == MK_IFACE) params[i].ty = declared;
  }
  MirBuilder b;
  mir_b_init(&b, cx->module, name, params, target.nparams, target.ret);
  b.func.kind = MFK_METHOD;
  b.func.ret_borrowed = sig->ret_borrowed && target.ret_borrowed;
  b.func.linkage = ML_INTERNAL;
  MirValue args[LOWER_THUNK_PARAMS] = {MIR_NONE};
  mir_b_params(&b, args, target.nparams);
  const MirValue block = args[0];
  /* A function that returns the address of a part takes its receiver by address, as the table hands it over. */
  const bool by_address = changes_receiver || (target.ret == MIR_PTR && sig->ret == MIR_PTR && target.params[0].ty == MIR_PTR);
  const bool takes_receiver = !by_address && target.params[0].mode == MM_MOVE;
  MirValue wrapped[LOWER_THUNK_PARAMS];
  bool moved[LOWER_THUNK_PARAMS];
  for (uint32_t i = 0; i < LOWER_THUNK_PARAMS; i++) wrapped[i] = MIR_NONE, moved[i] = false;
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++) {
    if (params[i].ty == target.params[i].ty) continue;
    wrapped[i] = args[i];
    moved[i] = target.params[i].mode == MM_MOVE;
  }
  /* Every argument is checked before anything is taken, so a mismatch has one thing to release. */
  const IfaceMismatch owned = {moved, target.nparams, takes_receiver ? block : MIR_NONE, data_ty};
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++)
    if (wrapped[i] != MIR_NONE) require_same_iface(&b, args, i, own, target.ret, &owned);
  if (!by_address) args[0] = mir_b_load_or_take(&b, args[0], data_ty, takes_receiver);
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++)
    if (wrapped[i] != MIR_NONE) unwrap_iface_self(&b, args, i, target.params[i].ty, moved[i]);
  const MirValue result = mir_b_call(&b, method, args, target.nparams);
  for (uint32_t i = 1; i < target.nparams && i <= sig->nparams; i++)
    if (moved[i]) release_moved_iface(&b, wrapped[i]);
  if (takes_receiver)
    (void)mir_b_emit1(&b, MOP_Free, block, mir_imm_none(), MIR_NONE);
  mir_b_ret(&b, result);
  return lower_b_finish(&b);
}

static uint32_t native_thunk(Lower *cx, MsTy receiver, MsName operation, const MirMethodSig *sig, MirTy data_ty,
                             MsName name, MirTy iface_ty, uint32_t own) {
  const uint32_t nparams = sig->nparams + 1;
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)nparams + 1);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  for (uint32_t i = 0; i < sig->nparams; i++)
    params[i + 1] = (MirParam){sig->params[i], (uint8_t)(mir_owns(sig->owned, i) ? MM_MOVE : MM_BORROW)};
  const MirFunc stub = {.name = name, .params = params, .nparams = nparams, .ret = sig->ret};
  LowerFn fn = lower_fn_begin(cx, 0, &stub, MFK_METHOD, 16, false);
  fn.b.func.linkage = ML_INTERNAL;
  MirValue args[LOWER_THUNK_PARAMS] = {MIR_NONE};
  mir_b_params(&fn.b, args, nparams);
  const MirValue at = args[0];
  args[0] = mir_b_load(&fn.b, args[0], data_ty);
  bool moved[LOWER_THUNK_PARAMS];
  for (uint32_t i = 0; i < LOWER_THUNK_PARAMS; i++) moved[i] = i >= 1 && i < nparams && params[i].ty == iface_ty && mir_owns(sig->owned, i - 1);
  const IfaceMismatch owned = {moved, nparams, MIR_NONE, data_ty};
  for (uint32_t i = 1; i < nparams; i++)
    if (params[i].ty == iface_ty) require_same_iface(&fn.b, args, i, own, sig->ret, &owned);
  for (uint32_t i = 1; i < nparams; i++)
    if (params[i].ty == iface_ty) unwrap_iface_self(&fn.b, args, i, data_ty, moved[i]);
  MirValue result = MIR_NONE;
  const MsSpan op = ms_names_span(cx->program->names, operation);
  if (sig->ret == MIR_PTR) {
    /* The operation returns the address of a part: the receiver's own form has to name one. */
    if (nparams != 2 || !fn_native_address(&fn, op, args[0], args[1], &result) || fn.failed) {
      return (void)lower_fail(cx, "the interface operation `%.*s` returns the address of a part, and its receiver type's own form names none", (int)op.len, (const char *)op.ptr), MIR_NONE;
    }
    mir_b_ret(&fn.b, result);
    return lower_b_finish(&fn.b);
  }
  /* A view of the receiver is taken through the table's address of it: a loaded copy would die with this call. */
  fn_native_returns_view(&fn, receiver, op, sig->ret_borrowed);
  const bool done = sig->ret_borrowed ? fn_native_through(&fn, at, receiver, op, nparams, args, sig->ret, &result)
                                      : fn_native_on(&fn, NULL, receiver, op, nparams, args, sig->ret, &result);
  fn.native_view_of = 0;
  if (!done || fn.failed) {
    return (void)lower_fail(cx, "the interface operation `%.*s` has no native form for its receiver type", (int)op.len,
                            (const char *)op.ptr),
           MIR_NONE;
  }
  if (sig->ret != MIR_VOID && result != MIR_NONE && fn_fresh_owner(&fn, result)) mir_b_disown(&fn.b, result);
  fn_scope_unwind(&fn, 0);
  mir_b_ret(&fn.b, result);
  return lower_b_finish(&fn.b);
}

static uint32_t build_vtable(Lower *cx, const LowerSubst *subst, MsTy receiver, MsTy iface, MsName name) {
  receiver = lower_apply_subst(cx, subst, receiver);
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, iface)->def);
  uint32_t *methods = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint32_t, def->operations.len + 2);
  MsName text_name = MS_NAME_EMPTY;
  if (!ms_names_find(cx->program->names, ms_span_of_text("to_string"), &text_name))
    return (void)lower_fail(cx, "the text of an interface value needs `to_string`"), MIR_NONE;
  const MirTy iface_ty = lower_type(cx, subst, iface), recv_ty = lower_type(cx, subst, receiver);
  const uint32_t iface_id = mir_ty_data(cx->module, iface_ty)->id;
  const MirVtable vtable = {name,
                            iface_id,
                            methods,
                            (uint32_t)def->operations.len + 1,
                            recv_ty,
                            0,
                            lower_vtable_type_id(cx, iface, receiver)};
  const uint32_t own = mir_add_vtable(cx->module, &vtable);
  for (size_t i = 0; i <= def->operations.len; i++) {
    const MsName operation = i < def->operations.len ? def->operations.ptr[i].name : text_name;
    const MsMethodEntry *entry = lower_resolve_operation(cx, receiver, operation);
    const MirMethodSig *sig = &cx->module->ifaces.ptr[iface_id].methods[i];
    if (entry == NULL || !ms_func_has_body(&entry->source->func)) {
      const MsSpan base = ms_names_span(&cx->module->names, name);
      methods[i] =
          native_thunk(cx, receiver, operation, sig, recv_ty,
                       lower_fmt_name(cx, "%.*s.native.%zu", (int)base.len, (const char *)base.ptr, i), iface_ty, own);
    } else {
      methods[i] = lower_method_function(cx, entry, receiver, NULL, 0, MS_TY_NONE, sig->ret == MIR_PTR);
      if (methods[i] != MIR_NONE) {
        const MsSpan mname = ms_names_span(&cx->module->names, cx->module->funcs.ptr[methods[i]].name);
        methods[i] = method_thunk(cx, methods[i], recv_ty,
                                  lower_fmt_name(cx, "%.*s.vt", (int)mname.len, (const char *)mname.ptr),
                                  entry->source->mutating, sig, own);
      }
    }
    if (methods[i] == MIR_NONE) return MIR_NONE;
  }
  const uint32_t closer = lower_vtable_close_drop(cx, receiver, recv_ty);
  if (closer != MIR_NONE) cx->module->vtables.ptr[own].close_drop = closer + 1;
  return own;
}

uint32_t lower_vtable(Lower *cx, const LowerSubst *subst, MsTy receiver, MsTy iface) {
  MsStrBuild key = ms_strbuild_new();
  ms_strbuild_append_text(&key, "vtable ");
  lower_type_text(cx, subst, receiver, &key);
  ms_strbuild_append_text(&key, " as ");
  lower_type_text(cx, subst, iface, &key);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&key));
  const MsName id = ms_names_intern(&cx->vtable_keys, ms_strbuild_span(&key));
  ms_strbuild_free(&key);
  if (id < cx->vtables.len) return cx->vtables.ptr[id];
  mir_idlist_push(&cx->vtables, MIR_NONE);
  const uint32_t vtable = build_vtable(cx, subst, receiver, iface, name);
  cx->vtables.ptr[id] = vtable;
  return vtable;
}

/* The reader of an interface operation that returns an address, as a function has one (lower_func.c): it takes
 * the interface value and each argument by value, calls the operation with their addresses, and loads the part as
 * a borrowed value. A call that only reads the result goes through it. */
uint32_t lower_operation_reader(Lower *cx, MirTy iface_ty, uint32_t index, bool nullable, const MirTy *params, uint32_t nparams, MirTy ret) {
  const MirTyData *data = mir_ty_data(cx->module, iface_ty);
  const MirMethodSig *sig = &cx->module->ifaces.ptr[data->id].methods[index];
  const MsSpan iface = ms_names_span(&cx->module->names, cx->module->ifaces.ptr[data->id].name);
  const MsSpan op = ms_names_span(&cx->module->names, sig->name);
  MsStrBuild key = ms_strbuild_new();
  ms_strbuild_printf(&key, "%.*s.%.*s.read", (int)iface.len, (const char *)iface.ptr, (int)op.len, (const char *)op.ptr);
  const MsName name = mir_name(cx->module, ms_strbuild_span(&key));
  const MsName id = ms_names_intern(&cx->vtable_keys, ms_strbuild_span(&key));
  ms_strbuild_free(&key);
  if (id < cx->vtables.len) return cx->vtables.ptr[id];
  mir_idlist_push(&cx->vtables, MIR_NONE);
  if (nparams > LOWER_MAX_ARGS) return (void)lower_fail(cx, "an interface operation takes too many arguments"), MIR_NONE;
  MirParam *mp = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t i = 0; i < nparams; i++) mp[i] = (MirParam){params[i], (uint8_t)(i > 0 && mir_owns(sig->owned, i - 1) ? MM_MOVE : MM_BORROW)};
  const MirFunc stub = {.name = name, .params = mp, .nparams = nparams, .ret = ret, .ret_borrowed = mir_needs_drop(cx->module, ret)};
  LowerFn fn = lower_fn_begin(cx, 0, &stub, MFK_NORMAL, 0, false);
  fn.b.func.linkage = ML_INTERNAL;
  fn.b.func.loc.file = MIR_NONE;
  MirValue args[LOWER_MAX_ARGS];
  mir_b_params(&fn.b, args, nparams);
  for (uint32_t i = 1; i < nparams; i++) {
    if (i - 1 < sig->nparams && sig->params[i - 1] == MIR_PTR && params[i] != MIR_PTR) args[i] = mir_b_ptr_of(&fn.b, args[i]);
  }
  const MirValue addr = mir_b_emit(&fn.b, MOP_Call, args, nparams, (MirImm){.tag = MI_METHOD, .a = data->id, .b = index}, MIR_PTR);
  fn_unwind_site(&fn, addr); /* a fault inside leaves no address to read */
  const MirValue part = nullable ? lower_opt_view_at(&fn.b, addr, ret)
                        : mir_ty_data(cx->module, ret)->kind == MK_VOID ? mir_b_unit(&fn.b) : mir_b_load(&fn.b, addr, ret);
  mir_b_ret(&fn.b, part);
  const uint32_t func = lower_b_finish(&fn.b);
  cx->vtables.ptr[id] = func;
  return func;
}

