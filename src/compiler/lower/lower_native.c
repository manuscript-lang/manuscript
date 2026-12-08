/* compiler/lower/lower_native.c: calls to bodiless standard operations (`fn String.trim() String`, the
 * operations of intrinsics.ms). The runtime function an operation maps to is named from its declaration: the
 * receiver type's lowercase name, then the operation (`msrt_string_trim`, `msrt_int_to_string`). The few that are
 * one MIR instruction are written out here: copying a string is `clone`, and joining two strings is the concat
 * function with its result fresh. */
#include "compiler/lower/lower_internal.h"
#include "compiler/own/own.h"
#include "compiler/natives/native_sigs.h"
#include "compiler/mir/mir_analysis.h"

static MsSpan receiver_type_span(const LowerFn *fn, MsTy receiver) {
  const MsTyTable *types = &fn->cx->program->types;
  const char *builtin_name = ms_builtin_name(ms_ty_builtin(types, receiver));
  return builtin_name[0] != '\0' ? ms_span_of_text(builtin_name)
                                 : ms_names_span(fn->cx->program->names, ms_ty_row(types, receiver)->name);
}

static MsName runtime_name(LowerFn *fn, MsTy receiver, MsSpan operation) {
  return lower_rt_type_op_name(fn->cx, "msrt_", receiver_type_span(fn, receiver), operation);
}

static bool native_on(LowerFn *fn, const MsExpr *place, MirValue slot, MsTy owner, MsSpan operation, uint32_t argc,
                      const MirValue *args, MirTy ret, MirValue *out);
static bool update_in_line(LowerFn *fn, MsName name, const MirValue *wanted, uint32_t count);

/* Calls `name` with `wanted`, through a result slot when `slot` is set. */
static MirValue call_native(LowerFn *fn, MsName name, MirValue *wanted, uint32_t count, MirTy ret, MirValue slot) {
  if (slot == MIR_NONE && ret == MIR_VOID && update_in_line(fn, name, wanted, count)) {
    return mir_b_unit(&fn->b);
  }
  if (slot == MIR_NONE) {
    return fn_runtime_call(fn, name, wanted, count, ret);
  }
  wanted[count++] = slot;
  const MirTyData *data = mir_ty_data(fn->cx->module, ret);
  const MsNativeSig *answers = ms_native_sig_find(ms_names_span(&fn->cx->module->names, name));
  if (data->kind == MK_OPT && (answers == NULL || answers->status)) {
    return fn_optional_from_status(fn, name, wanted, count, ret, slot);
  }
  (void)fn_runtime_call(fn, name, wanted, count, MIR_VOID);
  return fn_load_or_take(fn, slot, ret, mir_needs_drop(fn->cx->module, ret));
}

static uint32_t runtime_extern(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret, bool pure) {
  MirParam *params = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, (size_t)nargs + 1);
  for (uint32_t index = 0; index < nargs; index++) {
    params[index] = (MirParam){mir_b_ty(&fn->b, args[index]),
                               (uint8_t)(index < 32 && (fn->native_moves >> index & 1u) != 0 ? MM_MOVE : MM_BORROW)};
  }
  fn->native_moves = 0;
  const MsSpan text = ms_names_span(&fn->cx->module->names, name);
  const MsNativeSig *sig = ms_native_sig_find(text);
  const bool views = (fn->native_view_of != 0 && name == fn->native_view_of) || (sig != NULL && sig->borrows);
  const MirExtern def = {.name = name, .params = params, .nparams = nargs, .ret = ret,
                         .fresh = !views && mir_needs_drop(fn->cx->module, ret), .pure = pure,
                         .views = views,
                         .role = (uint8_t)(views ? MR_VIEW_RESULT
                                           : sig != NULL && sig->keeps ? MR_KEEPS_SLOT
                                           : fn_native_takes_dying(sig) ? MR_TAKES_DYING
                                           : fn_native_role(fn->cx->module, text, nargs > 0 ? params[0].ty : MIR_VOID))};
  return mir_extern_intern(fn->cx->module, &def);
}

uint32_t fn_runtime_extern(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret) {
  return runtime_extern(fn, name, args, nargs, ret, false);
}

MirValue fn_empty_map(LowerFn *fn, MirTy ty) {
  const MirValue result = mir_b_call_rt(&fn->b, runtime_extern(fn, fn_rt_name(fn, "msrt_map_new"), NULL, 0, ty, true), NULL, 0);
  fn_own_result(fn, result);
  return result;
}

MirValue fn_runtime_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret) {
  const uint32_t external = fn_runtime_extern(fn, name, args, nargs, ret);
  const MirValue result = mir_b_call_rt(&fn->b, external, args, nargs);
  fn_own_result(fn, result);
  return result;
}

/* Whether the first parameter of `sig` is the receiver the native writes in place (a `var` list, string or
 * map), rather than the result slot. */
static bool mutates_receiver(const MsNativeSig *sig, MirTy ret) {
  const uint8_t kind = sig->count > 0 ? sig->kinds[0] : NS_VALUE;
  const bool mutable_kind = kind == NS_VEC_MUT || kind == NS_STR_MUT || kind == NS_MAP_MUT;
  return mutable_kind && !(ret != MIR_VOID && sig->count == 1);
}

/* The local a call's receiver names, or NULL when the receiver is not a plain local. */

/* An operand in a new slot of its own: the runtime function takes the value from the slot's address. A `lookup`
 * only reads the value (a map key it searches for), so the slot borrows it and nothing is copied. */
MirValue fn_operand_slot(LowerFn *fn, const MsExpr *expr, bool lookup) {
  MirValue value = fn_expr(fn, expr, lookup ? LW_BORROW : LW_MOVE);
  if (value == MIR_NONE) {
    return MIR_NONE;
  }
  const MirTy ty = mir_b_ty(&fn->b, value);
  const bool owns = !lookup && mir_needs_drop(fn->cx->module, ty);
  if (owns) {
    const bool fresh = fn_fresh_owner(fn, value);
    value = fresh ? value : fn_implicit_clone(fn, value, false);
    if (fresh) {
      mir_b_disown(&fn->b, value);
    }
  }
  return mir_b_slot_with(&fn->b, ty, value, owns);
}

/* `place?` where `place` can be changed: the method changes the optional's payload in place. */
static bool is_try_place(LowerFn *fn, const MsExpr *place) {
  return place != NULL && place->kind == MS_E_UNARY && place->op == MS_U_TRY && fn_try_place_changeable(fn, place->u.bin.left);
}

static bool list_changeable(LowerFn *fn, const MsExpr *place, MirValue slot) {
  if (slot != MIR_NONE) {
    return true;
  }
  MsExpr *container = NULL, *key = NULL;
  if (place != NULL && ms_expr_index(place, &container, &key) && fn_is_list(fn, container) && lists_in_place(fn, container)) {
    return false;
  }
  return place != NULL && fn_place_changeable(fn, place);
}

static bool list_prepare(LowerFn *fn, const MsExpr *place, MirValue *slot) {
  if (*slot == MIR_NONE) {
    MirValue field = MIR_NONE;
    if (fn_mutable_place_address(fn, place, false, true, &field)) {
      *slot = field;
    }
  }
  return list_changeable(fn, place, *slot);
}

static bool list_take(LowerFn *fn, const MsExpr *place, MirValue slot, MirTy list_ty, MirValue *owned, MirValue *record) {
  *record = MIR_NONE;
  if (slot != MIR_NONE) {
    *owned = mir_b_take(&fn->b, slot, list_ty);
    return true;
  }
  return fn_take_field(fn, place, record, owned) || fn_take_place(fn, place, owned);
}

static bool list_begin(LowerFn *fn, const MsExpr *place, MirValue *slot, MirTy list_ty, MirValue *owned, MirValue *record) {
  return list_prepare(fn, place, slot) && list_take(fn, place, *slot, list_ty, owned, record);
}

static bool list_put(LowerFn *fn, const MsExpr *place, MirValue slot, MirValue record, MirValue updated) {
  if (record != MIR_NONE) {
    return fn_put_field(fn, place, record, updated);
  }
  if (slot == MIR_NONE) {
    return fn_put_place(fn, place, updated);
  }
  mir_b_put(&fn->b, slot, updated);
  return true;
}

static bool list_append(LowerFn *fn, const MsExpr *place, MirValue slot, const MirValue *args, MirValue *out) {
  const MirTy list_ty = mir_b_ty(&fn->b, args[0]);
  const MirTyData *list = mir_ty_data(fn->cx->module, list_ty);
  MirValue owned, record;
  if (list->kind != MK_LIST || mir_b_ty(&fn->b, args[1]) != list->elem ||
      !list_begin(fn, place, &slot, list_ty, &owned, &record)) {
    return false;
  }
  const MirValue updated = mir_b_emit2(&fn->b, MOP_ListPush, owned, args[1], mir_imm_none(), list_ty);
  *out = mir_b_unit(&fn->b);
  return list_put(fn, place, slot, record, updated);
}

static bool list_pop(LowerFn *fn, const MsExpr *place, MirValue slot, const MirValue *args, MirTy ret, MirValue *out) {
  const MirTy list_ty = mir_b_ty(&fn->b, args[0]);
  const MirTyData *list = mir_ty_data(fn->cx->module, list_ty);
  const MirTyData *result = mir_ty_data(fn->cx->module, ret);
  MirValue owned, record;
  if (list->kind != MK_LIST || result->kind != MK_OPT || result->elem != list->elem ||
      !list_begin(fn, place, &slot, list_ty, &owned, &record)) {
    return false;
  }
  const MirBlock some = mir_b_new_block(&fn->b), none = mir_b_new_block(&fn->b), join = mir_b_new_block(&fn->b);
  const MirValue answer = mir_b_add_block_param(&fn->b, join, ret, MM_MOVE);
  const MirValue length = mir_b_list_len(&fn->b, owned);
  mir_b_cond_enter(&fn->b, mir_b_icmp(&fn->b, MCC_GT, length, mir_b_iconst(&fn->b, 0)), some, none);
  const MirValue index = mir_b_binop(&fn->b, MOP_ISub, length, mir_b_iconst(&fn->b, 1));
  const MirValue item = mir_b_emit2(&fn->b, MOP_ListTake, owned, index, mir_imm_none(), list->elem);
  const MirValue shorter = mir_b_emit1(&fn->b, MOP_ListDropLast, owned, mir_imm_int(1), list_ty);
  if (!list_put(fn, place, slot, record, shorter)) {
    return false;
  }
  const MirValue found = mir_b_opt_some(&fn->b, item, ret);
  mir_b_br(&fn->b, join, &found, 1);
  mir_b_switch_to(&fn->b, none);
  if (!list_put(fn, place, slot, record, owned)) {
    return false;
  }
  const MirValue missing = mir_b_opt_none(&fn->b, ret);
  mir_b_br(&fn->b, join, &missing, 1);
  mir_b_enter(&fn->b, join);
  fn_own_if_drop(fn, answer);
  *out = answer;
  return true;
}

static MirValue checked_index(LowerFn *fn, MirValue index, MirValue length, int64_t kind) {
  const MirValue inside = mir_b_emit2(&fn->b, MOP_ICmp, index, length, mir_imm_cc(MCC_ULT), MIR_BOOL);
  const MirBlock hit = lower_branch_fail(&fn->b, inside, false, false);
  (void)fn_rt_cstr3(fn, "msrt_post_list_index", mir_b_iconst(&fn->b, kind), index, length, MIR_VOID);
  fn_unwind_exit(fn);
  mir_b_switch_to(&fn->b, hit);
  return index;
}

static const MsSymbol *declared_native(LowerFn *fn, MsName name);

/* The check the standard library declares beside the native `name` (`msrt_list_set` has `msrt_list_set_check`), or
 * 0: the native's own argument validation, called first so that a fault leaves an owned operand with the caller. */
static MsName native_check_of(LowerFn *fn, MsName name) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, ms_names_span(&fn->cx->module->names, name));
  ms_strbuild_append_text(&text, "_check");
  const MsName check = mir_name(fn->cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return declared_native(fn, check) != NULL ? check : 0;
}

static void native_precheck(LowerFn *fn, const MsNativeSig *sig, MsName name, MsTy owner, uint32_t argc, const MirValue *args) {
  MsTyTable *types = &fn->cx->program->types;
  if (argc < 2 || !ms_ty_is(types, owner, MS_BUILTIN_List) ||
      !mir_needs_drop(fn->cx->module, mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, args[0]))->elem)) {
    return;
  }
  const MsName check = sig != NULL ? (sig->checks != NULL ? fn_rt_name(fn, sig->checks) : 0) : native_check_of(fn, name);
  if (check == 0) {
    return;
  }
  MirValue checked[4];
  uint32_t count = 0;
  checked[count++] = mir_b_list_len(&fn->b, args[0]);
  for (uint32_t at = 1; at < argc && count < 4; at++) {
    if (mir_b_ty(&fn->b, args[at]) == MIR_INT) {
      checked[count++] = args[at];
    }
  }
  (void)fn_runtime_call(fn, check, checked, count, MIR_VOID);
  const MirInstList *insts = &fn->b.func.blocks.ptr[fn->b.cur].insts;
  LowerTaken taken[LOWER_MAX_ARGS];
  uint32_t ntaken = 0;
  for (uint32_t at = 1; at < argc && ntaken < LOWER_MAX_ARGS; at++) {
    for (size_t index = insts->len; index > 0; index--) {
      const MirInst *inst = &insts->ptr[index - 1];
      if (inst->res == args[at]) {
        if ((MirOp)inst->op == MOP_Take) {
          taken[ntaken++] = (LowerTaken){.slot = inst->args[0], .value = args[at]};
        }
        break;
      }
    }
  }
  fn_unwind_site_forgetting(fn, MIR_NONE, taken, ntaken);
}

static bool list_set(LowerFn *fn, const MsExpr *place, MirValue slot, const MirValue *args, MirTy ret, MirValue *out) {
  const MirTy list_ty = mir_b_ty(&fn->b, args[0]);
  const MirTyData *list = mir_ty_data(fn->cx->module, list_ty);
  const bool replace = ret != MIR_VOID;
  if (list->kind != MK_LIST || mir_needs_drop(fn->cx->module, list->elem) || mir_b_ty(&fn->b, args[2]) != list->elem ||
      (replace && ret != list->elem) || !list_prepare(fn, place, &slot)) {
    return false;
  }
  const MirValue at = checked_index(fn, args[1], mir_b_list_len(&fn->b, args[0]), replace ? 4 : 2);
  MirValue owned, record;
  if (!list_take(fn, place, slot, list_ty, &owned, &record)) {
    return false;
  }
  *out = replace ? mir_b_emit2(&fn->b, MOP_ListGetU, owned, at, mir_imm_none(), list->elem) : mir_b_unit(&fn->b);
  const MirValue updated = mir_b_emit3(&fn->b, MOP_ListSetU, owned, at, args[2], mir_imm_none(), list_ty);
  return list_put(fn, place, slot, record, updated);
}

static bool list_swap(LowerFn *fn, const MsExpr *place, MirValue slot, const MirValue *args, MirValue *out) {
  const MirTy list_ty = mir_b_ty(&fn->b, args[0]);
  const MirTyData *list = mir_ty_data(fn->cx->module, list_ty);
  if (list->kind != MK_LIST || mir_needs_drop(fn->cx->module, list->elem) || !list_prepare(fn, place, &slot)) {
    return false;
  }
  const MirValue length = mir_b_list_len(&fn->b, args[0]);
  const MirValue first = checked_index(fn, args[1], length, 3);
  const MirValue second = checked_index(fn, args[2], length, 3);
  MirValue owned, record;
  if (!list_take(fn, place, slot, list_ty, &owned, &record)) {
    return false;
  }
  const MirValue a = mir_b_emit2(&fn->b, MOP_ListGetU, owned, first, mir_imm_none(), list->elem);
  const MirValue b = mir_b_emit2(&fn->b, MOP_ListGetU, owned, second, mir_imm_none(), list->elem);
  const MirValue half = mir_b_emit3(&fn->b, MOP_ListSetU, owned, first, b, mir_imm_none(), list_ty);
  const MirValue updated = mir_b_emit3(&fn->b, MOP_ListSetU, half, second, a, mir_imm_none(), list_ty);
  *out = mir_b_unit(&fn->b);
  return list_put(fn, place, slot, record, updated);
}

static MsTy list_of(LowerFn *fn, MsTy elem) {
  MsTyTable *types = &fn->cx->program->types;
  for (size_t at = 1; at < types->rows.len; at++) {
    const MsTyRow *row = &types->rows.ptr[at];
    if (row->builtin == MS_BUILTIN_List && row->arg_count == 1) {
      const MsTyDesc desc = {.name = row->name, .id = row->id, .kind = (MsTyKind)row->kind, .builtin = MS_BUILTIN_List,
                             .def = row->def, .args = &elem, .arg_count = 1};
      return ms_ty_intern(types, &desc);
    }
  }
  return MS_TY_NONE;
}

static bool native_closing_take(LowerFn *fn, const MsExpr *place, MirValue slot, MsTy owner, MsSpan operation, uint32_t argc,
                                const MirValue *args, MirValue *out) {
  static const struct {
    bool is_list;
    const char *op;
    uint32_t argc;
    const char *take_op;
    bool single_elem;
  } ops[] = {{true, "set", 3, "replace", true},
             {true, "remove", 2, "remove_take", false},
             {true, "splice", 4, "splice_take", false},
             {false, "remove", 2, "remove_take", false},
             {false, "add", 3, "add_take", false},
             {false, "clear", 1, "clear_take", false}};
  MsTyTable *types = &fn->cx->program->types;
  const bool is_list = ms_ty_is(types, owner, MS_BUILTIN_List);
  const bool is_map = ms_ty_is(types, owner, MS_BUILTIN_Map);
  if ((!is_list && (!is_map || ms_ty_arg_count(types, owner) != 2)) || fn->closing == NULL) {
    return false;
  }
  uint32_t match = MS_COUNT_OF(ops);
  for (uint32_t at = 0; at < MS_COUNT_OF(ops); at++) {
    if (ops[at].is_list == is_list && ops[at].argc == argc && ms_span_is_text(operation, ops[at].op)) {
      match = at;
      break;
    }
  }
  if (match == MS_COUNT_OF(ops)) {
    return false;
  }
  const MsTy elem = fn_subst(fn, ms_ty_args(types, owner)[is_list ? 0 : 1]);
  if (!fn_temp_closes(fn, elem)) {
    return false;
  }
  const MsTy removed = ops[match].single_elem ? elem : (is_list ? owner : list_of(fn, elem));
  if (removed == MS_TY_NONE) {
    return false;
  }
  const MirTy taken_ty = ops[match].single_elem ? mir_b_ty(&fn->b, args[2]) : fn_type(fn, fn_subst(fn, removed));
  MirValue taken = MIR_NONE;
  if (!native_on(fn, place, slot, owner, ms_span_of_text(ops[match].take_op), argc, args, taken_ty, &taken) || taken == MIR_NONE) {
    return false;
  }
  fn_unwind_site(fn, taken);
  if (!fn_close_replaced(fn, removed, taken)) {
    return false;
  }
  *out = mir_b_unit(&fn->b);
  return true;
}

static bool update_in_line(LowerFn *fn, MsName name, const MirValue *wanted, uint32_t count) {
  const uint32_t thunk = fn->update_thunk;
  const MirTy map_ty = fn->update_map;
  fn->update_thunk = MIR_NONE;
  if (thunk == MIR_NONE || count != 7 || !ms_span_is_text(ms_names_span(&fn->cx->module->names, name), "msrt_map_update") ||
      mir_b_ty(&fn->b, wanted[0]) != MIR_PTR) {
    return false;
  }
  const MsSpan probe_text = ms_span_of_text("msrt_map_get_ptr");
  const MirRole role = fn_native_role(fn->cx->module, probe_text, map_ty);
  if (role == MR_NONE || mir_needs_drop(fn->cx->module, mir_ty_data(fn->cx->module, map_ty)->args[1])) {
    return false;
  }
  MirParam *params = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, 4);
  for (uint32_t at = 0; at < 4; at++) {
    params[at] = (MirParam){mir_b_ty(&fn->b, wanted[at]), MM_BORROW};
  }
  const MirExtern def = {.name = mir_name(fn->cx->module, probe_text), .params = params, .nparams = 4, .ret = MIR_PTR,
                         .role = (uint8_t)role};
  const MirValue probe_args[4] = {wanted[0], wanted[1], wanted[2], wanted[3]};
  const MirValue entry = mir_b_call_rt(&fn->b, mir_extern_intern(fn->cx->module, &def), probe_args, 4);
  const MirValue absent = mir_b_ptr_is_null(&fn->b, entry);
  const MirBlock miss = mir_b_new_block(&fn->b), hit = mir_b_new_block(&fn->b), join = mir_b_new_block(&fn->b);
  mir_b_cond(&fn->b, absent, miss, hit);
  mir_b_enter(&fn->b, hit);
  (void)mir_b_call2(&fn->b, thunk, wanted[6], entry);
  mir_b_jmp(&fn->b, join);
  mir_b_enter(&fn->b, miss);
  (void)fn_runtime_call(fn, name, wanted, count, MIR_VOID);
  mir_b_jmp_enter(&fn->b, join);
  return true;
}

/* A native that changes its receiver (`var` list or string): the receiver's value moves into a slot, the native
 * writes through the slot's address, and the value in the slot goes back to the place. `wanted[0]` is replaced. */
static MirValue call_changing(LowerFn *fn, const MsExpr *place, MsName name, MirValue *wanted, uint32_t count,
                              MirTy ret, MirValue result_slot) {
  if (is_try_place(fn, place)) {
    VarSlot var;
    const MirValue slot = fn_try_var_slot(fn, place, &var);
    if (slot == MIR_NONE) {
      return MIR_NONE;
    }
    wanted[0] = slot;
    const MirValue result = call_native(fn, name, wanted, count, ret, result_slot);
    return fn_var_slots_back(fn, &var, 1) ? result : MIR_NONE;
  }
  MirValue element = MIR_NONE;
  if (fn_mutable_place_address(fn, place, true, false, &element)) {
    if (element == MIR_NONE) {
      return MIR_NONE;
    }
    wanted[0] = element;
    return call_native(fn, name, wanted, count, ret, result_slot);
  }
  MirValue owned;
  MirValue record = MIR_NONE;
  const uint32_t taken = fn->native_moves; /* reading the receiver's place builds runtime calls of its own */
  const bool in_place = fn_take_field(fn, place, &record, &owned);
  if (!in_place && !fn_take_place(fn, place, &owned)) {
    return MIR_NONE;
  }
  fn->native_moves = taken;
  const MirTy ty = mir_b_ty(&fn->b, owned);
  /* While the value is out of its place, a fault in the native closes the resources it holds. */
  const MsTy checked = ms_ty_subst(&fn->cx->program->types, ms_facts_type(fn->facts, place->id), fn->subst.vars, fn->subst.args,
                                   fn->subst.count);
  const MirValue guarded = checked != MS_TY_NONE && mir_needs_drop(fn->cx->module, ty) ? fn_pending_own(fn, checked, owned) : MIR_NONE;
  MirValue slot = guarded;
  if (guarded == MIR_NONE) {
    slot = mir_b_slot_with(&fn->b, ty, owned, true);
  }
  wanted[0] = slot;
  const MirValue result = call_native(fn, name, wanted, count, ret, result_slot);
  const MirValue updated = guarded != MIR_NONE ? fn_pending_take(fn, guarded, ty) : mir_b_take(&fn->b, slot, ty);
  if (in_place ? !fn_put_field(fn, place, record, updated) : !fn_put_place(fn, place, updated)) {
    return MIR_NONE;
  }
  return result;
}

/* `String.scalar_at(offset)`: the scalar at a byte offset is the byte itself when it is ASCII, so that case is read
 * in line; any other offset (inside a multibyte scalar, out of range, or a default to answer) calls the runtime. */
static MirValue scalar_at_inline(LowerFn *fn, MsName name, const MsNativeSig *sig, const MirValue *args, MirValue *wanted,
                                 uint32_t count, MirTy ret) {
  const MirValue length = mir_b_emit1(&fn->b, MOP_StrBytes, args[0], mir_imm_none(), MIR_INT);
  const MirValue inside = mir_b_emit2(&fn->b, MOP_ICmp, args[1], length, mir_imm_cc(MCC_ULT), MIR_BOOL);
  const MirBlock probe = mir_b_new_block(&fn->b);
  const MirBlock slow = mir_b_new_block(&fn->b);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirValue result = mir_b_add_block_param(&fn->b, join, MIR_INT, MM_BORROW);
  mir_b_br_if(&fn->b, inside, probe, NULL, 0, slow, NULL, 0);
  mir_b_enter(&fn->b, probe);
  const MirValue byte = mir_b_str_byte(&fn->b, args[0], args[1]);
  const MirValue ascii = mir_b_icmp(&fn->b, MCC_LT, byte, mir_b_iconst(&fn->b, 128));
  mir_b_br_if(&fn->b, ascii, join, &byte, 1, slow, NULL, 0);
  mir_b_enter(&fn->b, slow);
  const MirValue other = call_native(fn, name, wanted, count, ret, fn_scalar_result_slot(fn, sig, ret));
  mir_b_br(&fn->b, join, &other, 1);
  mir_b_enter(&fn->b, join);
  return result;
}

static bool generic_receiver(const LowerFn *fn, const MsCall *call) {
  return !fn_is_standard_ty(fn->cx, call->callee.owner);
}

static bool standard_form(LowerFn *fn, const MirValue *args, uint32_t count, MirTy ret, MirValue *out) {
  if (count != 1) {
    return false;
  }
  const MirTy type = mir_b_ty(&fn->b, args[0]);
  if (ret == type) {
    *out = mir_needs_drop(fn->cx->module, type) ? fn_clone(fn, args[0], type) : args[0];
    return true;
  }
  if (ret == MIR_STR) {
    *out = type == MIR_STR ? fn_clone(fn, args[0], MIR_STR) : fn_value_text(fn, args[0], type);
    return true;
  }
  return false;
}

static MirValue bound_native(LowerFn *fn, const MsExpr *callee, const MsCall *call, const MirValue *args, MirTy ret) {
  const MsSpan operation = ms_names_span(fn->cx->program->names, callee->u.member.name);
  const MsTy receiver = fn_subst(fn, fn_read_type(fn, callee->u.member.left));
  const uint32_t method = lower_operation_method(fn->cx, receiver, callee->u.member.name, NULL, 0, MS_TY_NONE);
  if (method != MIR_NONE && fn->cx->module->funcs.ptr[method].ret == ret && fn->cx->module->funcs.ptr[method].nparams == call->arg_count) {
    const MirValue result = mir_b_call(&fn->b, method, args, call->arg_count);
    fn_own_result(fn, result);
    return result;
  }
  const MirValue structural = fn_value_operation(fn, operation, args, call->arg_count, ret);
  if (structural != MIR_NONE) {
    return structural;
  }
  MirValue standard;
  if (standard_form(fn, args, call->arg_count, ret, &standard)) {
    return standard;
  }
  (void)fn_fail(fn, "the operation `%.*s` on a value of a bound type is not lowered yet", (int)operation.len, (const char *)operation.ptr);
  return MIR_NONE;
}

MirValue fn_builtin_call(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret) {
  const MsSymbolId id = fn_symbol_at(fn->cx, call->callee.decl);
  return fn_is_c_function(fn, id) ? fn_c_function(fn, id, expr, call, args, call->arg_count, ret)
                                  : fn_builtin_named(fn, id, call->arg_count, args, ret);
}

MirValue fn_builtin_named(LowerFn *fn, MsSymbolId id, uint32_t arg_count, const MirValue *args, MirTy ret) {
  if (fn_is_c_function(fn, id)) {
    return fn_c_function(fn, id, NULL, NULL, args, arg_count, ret);
  }
  const MsSpan sname = ms_names_span(fn->cx->program->names, fn->cx->program->symbols.ptr[id].name);
  const MsName name = lower_fmt_name(fn->cx, "msrt_%.*s", (int)sname.len, (const char *)sname.ptr);
  const MsNativeSig *sig = ms_native_sig_find(ms_names_span(&fn->cx->module->names, name));
  fn_note_value_type(fn, args, arg_count);
  MirValue expanded;
  if (sig == NULL && arg_count == 1 && ms_span_is_text(sname, "map_from_entries") &&
      fn_map_from_entries(fn, args, ret, &expanded)) {
    return expanded;
  }
  MirValue wanted[NS_MAX_PARAMS];
  uint32_t count = 0;
  if (sig != NULL && arg_count <= NS_MAX_PARAMS &&
      fn_signature_arguments(fn, sig, args, arg_count, ret, wanted, &count)) {
    return call_native(fn, name, wanted, count, ret, fn_scalar_result_slot(fn, sig, ret));
  }
  return fn_runtime_call(fn, name, args, arg_count, ret);
}

static const MsNativeSig *native_sig_of(LowerFn *fn, MsTy owner, MsSpan operation, MsName *name) {
  const MsTyTable *types = &fn->cx->program->types;
  if (ms_span_is_text(operation, "to_string_radix")) {
    const MsBuiltin b = ms_ty_builtin(types, owner);
    if (b == MS_BUILTIN_Int || b == MS_BUILTIN_Int8 || b == MS_BUILTIN_Int16 || b == MS_BUILTIN_Int32 ||
        b == MS_BUILTIN_Int64 || b == MS_BUILTIN_UInt8 || b == MS_BUILTIN_UInt16 || b == MS_BUILTIN_UInt32 ||
        b == MS_BUILTIN_UInt64) {
      const char *target = b == MS_BUILTIN_UInt64 ? "msrt_uint_to_string_radix" : "msrt_int_to_string_radix";
      *name = mir_name(fn->cx->module, ms_span_of_text(target));
      return ms_native_sig_find(ms_span_of_text(target));
    }
  }
  const MsNativeSig *named = ms_native_sig_find_method(receiver_type_span(fn, owner), operation);
  *name = named != NULL ? mir_name(fn->cx->module, ms_span_of_text(named->name)) : runtime_name(fn, owner, operation);
  return named != NULL ? named : ms_native_sig_find(ms_names_span(&fn->cx->module->names, *name));
}

/* The standard library's `extern fn` declaration of the native called `name`, or NULL. */
static const MsSymbol *declared_native(LowerFn *fn, MsName name) {
  const MsSpan wanted = ms_names_span(&fn->cx->module->names, name);
  MsCheckProgram *program = fn->cx->program;
  for (size_t at = 0; at < program->symbols.len; at++) {
    const MsSymbol *symbol = &program->symbols.ptr[at];
    if (symbol->decl != NULL && symbol->decl->kind == MS_D_FN && symbol->decl->u.fn.external &&
        !ms_check_is_user_module(program, symbol->module) && ms_span_equal(ms_names_span(program->names, symbol->name), wanted)) {
      return symbol;
    }
  }
  return NULL;
}

/* The standard operation `operation` of `owner` returns a view of its receiver: the next call of it builds a view result. */
void fn_native_returns_view(LowerFn *fn, MsTy owner, MsSpan operation, bool view) {
  fn->native_view_of = view ? runtime_name(fn, owner, operation) : 0;
}

bool fn_native_changes_receiver(LowerFn *fn, MsTy owner, MsSpan operation, MirTy ret) {
  MsName name;
  const MsNativeSig *sig = native_sig_of(fn, owner, operation, &name);
  if (sig != NULL) {
    return mutates_receiver(sig, ret);
  }
  const MsSymbol *declared = declared_native(fn, name);
  return declared != NULL && ms_ty_param_count(&fn->cx->program->types, declared->ty) > 0 &&
         (ms_ty_params(&fn->cx->program->types, declared->ty)[0].flags & MS_PARAM_VAR) != 0;
}

typedef struct DeclaredCall {
  MirValue wanted[8];
  MirValue result_slot;  /* where an `T?` result's payload is written after the status the native returns, else none */
  uint32_t count;
  bool mutating;         /* the first parameter is `var`: the native writes the receiver in place */
} DeclaredCall;

/* A native the standard library declares as an `extern fn` (`msrt_list_take[T](hold list List[T], count Int) List[T]`):
 * the arguments of the C call the declaration implies. A parameter whose type is a type variable passes by address, the
 * descriptor of the first list's element (a map's key and value, a set's element) follows that collection, a `var` first parameter is the receiver the native writes
 * in place, a scalar result is the C return, and any other result is written through a trailing out pointer. */
static bool declared_arguments(LowerFn *fn, MsName name, const MirValue *args, uint32_t argc, MirTy ret, MirTy type_arg,
                               DeclaredCall *out) {
  MsCheckProgram *program = fn->cx->program;
  const MsSymbol *symbol = declared_native(fn, name);
  if (symbol != NULL) {
    const MsTyParam *params = ms_ty_params(&program->types, symbol->ty);
    if (ms_ty_param_count(&program->types, symbol->ty) != argc || argc == 0 || argc > 6) {
      return false;
    }
    bool described = false;
    MirTy list_elem = MIR_NONE;
    MirValue operands[6];
    __builtin_memcpy(operands, args, argc * sizeof operands[0]);
    out->count = 0;
    for (uint32_t index = 0; index < argc; index++) {
      const bool by_address = ms_ty_variable(&program->types, params[index].ty) != NULL;
      if (by_address && list_elem != MIR_NONE && mir_b_ty(&fn->b, args[index]) != list_elem &&
          mir_ty_data(fn->cx->module, list_elem)->kind == MK_OPT &&
          mir_ty_data(fn->cx->module, list_elem)->elem == mir_b_ty(&fn->b, args[index])) {
        operands[index] = mir_b_opt_some(&fn->b, args[index], list_elem); /* a `T?` element takes a `T` */
      }
      const bool moved = index < 32 && (fn->native_arg_moves >> index & 1u) != 0 &&
                         mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, operands[index])); /* `move value: T` */
      if (moved) {
        fn->native_moves |= 1u << out->count;
      }
      const MirTyData *kind = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, operands[index]));
      if (kind->kind == MK_FN && ms_ty_row(&program->types, params[index].ty)->kind == MS_TY_FUNCTION) { /* a closure parameter: the callback that calls it, then the closure as its environment */
        const MsTyTable *types = &program->types;
        const MsTy declared = params[index].ty;
        const bool replaces = ms_ty_param_count(types, declared) == 1 && ms_ty_params(types, declared)[0].ty == ms_ty_row(types, declared)->result;
        const uint32_t thunk = fn_closure_thunk(fn, mir_b_ty(&fn->b, operands[index]), replaces);
        if (thunk == MIR_NONE) {
          return false;
        }
        if (replaces && index > 0 && mir_ty_is_map_or_set(fn->cx->module, mir_b_ty(&fn->b, operands[0]))) {
          fn->update_thunk = thunk; /* `Map.update` runs the callback in line when the key is present */
          fn->update_map = mir_b_ty(&fn->b, operands[0]);
        }
        out->wanted[out->count++] = fn_emit0(fn, MOP_FuncAddr, mir_imm_func(thunk), MIR_PTR);
        out->wanted[out->count++] = operands[index];
        continue;
      }
      out->wanted[out->count++] = by_address ? fn_spill_operand(fn, operands[index], moved) : operands[index];
      if (moved && !by_address) {
        out->wanted[out->count - 1] = fn_move_out_of_scope(fn, operands[index]); /* `move replacement List[T]`: the native owns it */
      }
      if (!described && mir_ty_is_map_or_set(fn->cx->module, mir_b_ty(&fn->b, operands[index])) && kind->nargs > 0) {
        out->wanted[out->count++] = mir_b_type_desc(&fn->b, kind->args[0]); /* the key (a set's element) */
        if (kind->nargs > 1) {
          out->wanted[out->count++] = mir_b_type_desc(&fn->b, kind->args[1]);
        }
        described = true;
      } else if (!described && (kind->kind == MK_LIST || by_address) && (kind->kind == MK_LIST || symbol->decl->u.fn.type_params.len > 0)) {
        out->wanted[out->count++] = mir_b_type_desc(&fn->b, kind->kind == MK_LIST ? kind->elem : mir_b_ty(&fn->b, operands[index]));
        list_elem = kind->kind == MK_LIST ? kind->elem : MIR_NONE;
        described = true;
      }
    }
    out->mutating = (params[0].flags & MS_PARAM_VAR) != 0;
    const MirTyData *result = mir_ty_data(fn->cx->module, ret);
    /* Only a declared `T?` is a status and a payload; a `T` that happens to be optional is the C result as it is. */
    const bool optional = result->kind == MK_OPT && ms_ty_unwrap_nullable(&program->types, ms_ty_result(&program->types, symbol->ty)) != MS_TY_NONE;
    /* `pop` of a list of `T?` answers `T?`, not `T??`, and `take[T]` of a nullable `T` answers `T`: the payload is the whole value. */
    const bool whole = optional && ((list_elem != MIR_NONE && ret == list_elem) || type_arg == ret);
    const MirTy payload = whole ? ret : result->elem;
    if (!described && optional && symbol->decl->u.fn.type_params.len > 0) {
      out->wanted[out->count++] = mir_b_type_desc(&fn->b, payload); /* a descriptor of the payload comes before the out pointer */
    }
    fn->native_value_ty = whole ? ret : fn->native_value_ty;
    out->result_slot = optional ? mir_b_slot(&fn->b, payload) : MIR_NONE;
    return true;
  }
  return false;
}

/* A direct call of a generic `extern fn` the standard library declares (`msrt_list_distinct[T](values List[T])`): built
 * from the declaration like a method call of the same native, so a type variable never reaches a C signature. */
bool fn_declared_generic_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t argc, MirTy ret, MirTy type_arg,
                              MirValue *out) {
  const MsSymbol *symbol = declared_native(fn, name);
  DeclaredCall declared;
  if (symbol == NULL || symbol->decl->u.fn.type_params.len == 0 || ms_native_sig_find(ms_names_span(&fn->cx->module->names, name)) != NULL ||
      !declared_arguments(fn, name, args, argc, ret, type_arg, &declared)) {
    return false;
  }
  *out = call_native(fn, name, declared.wanted, declared.count, ret, declared.result_slot);
  return *out != MIR_NONE;
}

/* Calls `name` with `wanted`: through `slot` when the caller holds the receiver in one, in place when the receiver is a
 * place the native may change, on a fresh receiver it owns, or plainly. */
static MirValue dispatch_call(LowerFn *fn, const MsExpr *place, MirValue slot, MsTy owner, MsName name, const MirValue *args,
                              uint32_t argc, MirValue *wanted, uint32_t count, MirTy ret, MirValue result_slot, bool mutates) {
  MirValue out;
  if (slot != MIR_NONE && mutates) {
    wanted[0] = slot;
    out = call_native(fn, name, wanted, count, ret, result_slot);
  } else if (mutates && (fn_place_changeable(fn, place) || is_try_place(fn, place))) {
    out = call_changing(fn, place, name, wanted, count, ret, result_slot);
  } else if (mutates && argc > 0 && wanted[0] == args[0] && fn_fresh_owner(fn, args[0])) {
    const MirTy ty = mir_b_ty(&fn->b, args[0]);
    const MirValue owned = fn_temp_closes(fn, owner) ? fn_pending_own(fn, owner, args[0]) : MIR_NONE;
    if (owned != MIR_NONE) {
      wanted[0] = owned;
      out = call_native(fn, name, wanted, count, ret, result_slot);
    } else {
      const MirValue held = mir_b_slot_with(&fn->b, ty, args[0], true);
      mir_b_disown(&fn->b, args[0]);
      wanted[0] = held;
      out = call_native(fn, name, wanted, count, ret, result_slot);
      fn_own(fn, fn_scope(fn), mir_b_take(&fn->b, held, ty));
    }
  } else {
    out = call_native(fn, name, wanted, count, ret, result_slot);
  }
  return out;
}

/* The list natives lowered in line when the receiver is a place (`set`, `swap`, `append`, `pop`): the same checked
 * element access the native performs, without the call. */
static bool list_inline(LowerFn *fn, const MsExpr *place, MirValue slot, MsName name, uint32_t argc, const MirValue *args,
                        MirTy ret, MirValue *out) {
  const MsSpan runtime = ms_names_span(&fn->cx->module->names, name);
  return (ms_span_is_text(runtime, "msrt_list_set") && argc == 3 && list_set(fn, place, slot, args, ret, out)) ||
         (ms_span_is_text(runtime, "msrt_list_replace") && argc == 3 && list_set(fn, place, slot, args, ret, out)) ||
         (ms_span_is_text(runtime, "msrt_list_swap") && argc == 3 && list_swap(fn, place, slot, args, out)) ||
         (ms_span_is_text(runtime, "msrt_list_append") && argc == 2 && list_append(fn, place, slot, args, out)) ||
         (ms_span_is_text(runtime, "msrt_list_pop") && argc == 1 && list_pop(fn, place, slot, args, ret, out));
}

static bool native_on(LowerFn *fn, const MsExpr *place, MirValue slot, MsTy owner, MsSpan operation, uint32_t argc,
                      const MirValue *args, MirTy ret, MirValue *out) {
  if (ms_span_is_text(operation, "slice") && ms_ty_is(&fn->cx->program->types, owner, MS_BUILTIN_List)) {
    operation = ms_span_of_text("slice_view");
  }
  if (native_closing_take(fn, place, slot, owner, operation, argc, args, out) ||
      fn_inline_scalar_method(fn, operation, args, argc, ret, out)) {
    return true;
  }
  MirValue wide_args[2];
  if (ms_span_is_text(operation, "to_string_radix") && argc == 2) {
    const MirTy rty = mir_b_ty(&fn->b, args[0]);
    if (rty == MIR_INT8 || rty == MIR_INT16 || rty == MIR_INT32 || rty == MIR_UINT8 || rty == MIR_UINT16 ||
        rty == MIR_UINT32) {
      wide_args[0] = fn_emit(fn, MOP_Conv, &args[0], 1, (MirImm){0}, MIR_INT);
      wide_args[1] = args[1];
      args = wide_args;
    }
  }
  MsName name;
  fn_note_value_type(fn, args, argc);
  const MsNativeSig *sig = native_sig_of(fn, owner, operation, &name);
  native_precheck(fn, sig, name, owner, argc, args);
  const char *op = fn_native_op(ms_names_span(&fn->cx->module->names, name));
  if (op != NULL && fn_inline_scalar_op(fn, op, args, argc, ret, out)) {
    return true;
  }
  if (op != NULL && sig == NULL) {
    *out = fn_runtime_call(fn, name, args, argc, ret);
    return *out != MIR_NONE;
  }
  if (sig == NULL && argc == 2 && ms_span_is_text(operation, "group_by") && fn_list_group_by(fn, args, ret, out)) {
    return true;
  }
  if (list_inline(fn, place, slot, name, argc, args, ret, out)) {
    return true;
  }
  if (sig == NULL) {
    if (argc == 0) {
      return false;
    }
    DeclaredCall declared;
    if (declared_arguments(fn, name, args, argc, ret, MIR_NONE, &declared)) {
      *out = dispatch_call(fn, place, slot, owner, name, args, argc, declared.wanted, declared.count, ret, declared.result_slot, /* the back end writes a non-scalar result through the out pointer */
                           declared.mutating);
      return *out != MIR_NONE;
    }
    *out = fn_value_operation(fn, operation, args, argc, ret);
    return *out != MIR_NONE;
  }
  if (sig->status && mir_ty_data(fn->cx->module, ret)->kind == MK_ALT && slot == MIR_NONE &&
      fn_status_call(fn, name, UINT32_MAX, args, argc, ret, NULL, out)) {
    return true;
  }
  MirValue wanted[NS_MAX_PARAMS];
  uint32_t count = 0;
  if (argc <= NS_MAX_PARAMS && fn_signature_arguments(fn, sig, args, argc, ret, wanted, &count)) {
    if (sig->inline_op != NULL && ms_span_is_text(ms_span_of_text(sig->inline_op), "scalar_at") && argc >= 2 &&
        ret == MIR_INT && mir_b_ty(&fn->b, args[0]) == MIR_STR) {
      *out = scalar_at_inline(fn, name, sig, args, wanted, count, ret);
      return true;
    }
    *out = dispatch_call(fn, place, slot, owner, name, args, argc, wanted, count, ret, fn_scalar_result_slot(fn, sig, ret),
                         mutates_receiver(sig, ret));
    return true;
  }
  *out = fn_runtime_call(fn, name, args, argc, ret);
  return true;
}

bool fn_native_on(LowerFn *fn, const MsExpr *place, MsTy owner, MsSpan operation, uint32_t argc, const MirValue *args,
                  MirTy ret, MirValue *out) {
  return native_on(fn, place, MIR_NONE, owner, operation, argc, args, ret, out);
}

bool fn_native_through(LowerFn *fn, MirValue slot, MsTy owner, MsSpan operation, uint32_t argc, const MirValue *args,
                       MirTy ret, MirValue *out) {
  return native_on(fn, NULL, slot, owner, operation, argc, args, ret, out);
}

bool fn_signature_extern_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret, MirValue *out) {
  const MsNativeSig *sig = ms_native_sig_find(ms_names_span(&fn->cx->module->names, name));
  if (sig == NULL || nargs > NS_MAX_PARAMS) {
    return false;
  }
  bool described = false;
  for (uint32_t at = 0; at < sig->count; at++) {
    described = described || sig->kinds[at] == NS_ELEM_DESC || sig->kinds[at] == NS_KEY_DESC || sig->kinds[at] == NS_VAL_DESC;
  }
  MirValue wanted[NS_MAX_PARAMS];
  uint32_t count = 0;
  described = described || (sig->count == nargs + 1 && fn_is_result_kind(sig->kinds[sig->count - 1]) && ret != MIR_VOID);
  if (!described || !fn_signature_arguments(fn, sig, args, nargs, ret, wanted, &count)) {
    return false;
  }
  *out = call_native(fn, name, wanted, count, ret, fn_scalar_result_slot(fn, sig, ret));
  return true;
}

static bool is_universal_operation(const LowerFn *fn, MsTy receiver, MsSpan operation) {
  MsCheckProgram *program = fn->cx->program;
  MsMethodMatchList found = {0};
  ms_check_find_native(program, receiver, ms_names_intern(program->names, operation), &found);
  bool universal = false;
  for (size_t at = 0; at < found.len && !universal; at++) {
    const MsSpan interface = ms_names_span(program->names, ms_ty_row(&program->types, found.ptr[at].contract)->name);
    universal = ms_span_is_text(interface, "ValueOperations") || ms_span_is_text(interface, "CloneOperations");
  }
  ms_method_match_list_free(&found);
  return universal;
}

MirValue fn_native_call(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret) {
  const MsExpr *callee = fn_call_callee(expr);
  if (callee->kind != MS_E_MEMBER || call->arg_count == 0) {
    (void)fn_fail(fn, "a standard operation is called through a receiver");
    return MIR_NONE;
  }
  const MsTyTable *declared_types = &fn->cx->program->types;
  const MsMethodEntry *declared = fn_method_entry(fn->cx, call->callee.decl.module, call->callee.decl.node);
  if (declared != NULL && ms_ty_row(declared_types, declared->receiver)->name != ms_ty_row(declared_types, call->callee.owner)->name) {
    declared = NULL;
  }
  const MsSpan operation = declared != NULL ? ms_names_span(fn->cx->program->names, declared->source->func.name)
                                            : ms_names_span(fn->cx->program->names, callee->u.member.name);
  const MsTy read = fn_subst(fn, fn_read_type(fn, callee->u.member.left));
  if (ms_ty_is(declared_types, read, MS_BUILTIN_Ptr) || ms_ty_is(declared_types, read, MS_BUILTIN_ConstPtr) ||
      ms_ty_is(declared_types, read, MS_BUILTIN_CFn)) {
    return fn_ptr_operation(fn, operation, args, call->arg_count, ret);
  }
  if (fn_is_c_memory(fn, read) && ms_span_is_text(operation, "get") && call->arg_count == 2) {
    return fn_c_memory_get(fn, args[0], args[1], ret);
  }
  if (fn_is_c_memory(fn, read) && ms_span_is_text(operation, "set") && call->arg_count == 3) {
    return fn_c_memory_set(fn, args[0], args[1], args[2]);
  }
  if (ms_span_is_text(operation, "pointer") && fn_is_c_pointer_owner(fn, read)) {
    return fn_c_pointer_method(fn, read, args, call->arg_count);
  }
  if (call->arg_count == 1 && ret == mir_b_ty(&fn->b, args[0]) && ms_span_is_text(operation, "clone") &&
      mir_needs_drop(fn->cx->module, ret)) {
    return fn_emit(fn, MOP_Clone, args, 1, (MirImm){0}, ret);
  }
  MsTy owner = call->callee.owner;
  const bool via_bound = generic_receiver(fn, call);
  if (via_bound) {
    if (!fn_is_standard_ty(fn->cx, read)) {
      return bound_native(fn, callee, call, args, ret);
    }
    owner = read;
  }
  /* `read_all(..).get().decode_utf8()`: the receiver is a view of the payload of a Result that dies with the statement.
   * A native with a `_take` twin gets the payload itself, so the call can reuse its storage (`opt_bytetake`). */
  MirValue own_args[LOWER_MAX_ARGS];
  if (!via_bound && call->arg_count <= LOWER_MAX_ARGS && callee->u.member.left->kind == MS_E_CALL &&
      mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, args[0])) && fn_is_borrowed_view(fn, args[0]) &&
      fn_native_takes_dying(ms_native_sig_find(ms_names_span(&fn->cx->module->names, runtime_name(fn, owner, operation))))) {
    const MirValue owned = fn_take_from_temporary(fn, callee->u.member.left, args[0]);
    if (owned != MIR_NONE) {
      for (uint32_t at = 0; at < call->arg_count; at++) {
        own_args[at] = at == 0 ? owned : args[at];
      }
      fn_own_result(fn, owned);
      args = own_args;
    }
  }
  MirValue result;
  fn->native_view_of = ms_own_result_is_view(fn->cx->program, call) ? runtime_name(fn, owner, operation) : 0;
  fn->native_arg_moves = 0; /* the operands the declaration takes (`move value: T`) */
  for (uint32_t index = 1; index < call->arg_count && index < 32; index++) {
    fn->native_arg_moves |= (call->args[index].flags & MS_PARAM_MOVE) != 0 ? 1u << index : 0;
  }
  /* A `move fn` receiver in a closing slot was taken out of it when the arguments ran: the native consumes that value
   * through a slot of its own, and nothing is put back. */
  const MsExpr *receiver = callee->u.member.left;
  const MsRef *receiver_ref = receiver->kind == MS_E_NAME ? ms_facts_ref(fn->facts, receiver->id) : NULL;
  const bool taken = receiver_ref != NULL && fn_arg_moves(fn, expr, call, 0, receiver) &&
                     fn_closing_at(fn, receiver_ref, receiver->u.sym) != UINT32_MAX && !via_bound &&
                     fn_native_changes_receiver(fn, owner, operation, ret);
  MirValue through = MIR_NONE;
  const MirValue eager = fn->receiver_slot; /* the fresh receiver is already in a closing slot */
  fn->receiver_slot = MIR_NONE;
  if (eager != MIR_NONE && !via_bound && fn_native_changes_receiver(fn, owner, operation, ret)) {
    through = eager;
  } else if (taken) {
    through = mir_b_slot(&fn->b, mir_b_ty(&fn->b, args[0]));
    mir_b_disown(&fn->b, args[0]);
    mir_b_put(&fn->b, through, args[0]);
  }
  const bool done = taken || through != MIR_NONE ? fn_native_through(fn, through, owner, operation, call->arg_count, args, ret, &result)
                          : fn_native_on(fn, receiver, owner, operation, call->arg_count, args, ret, &result);
  fn->native_arg_moves = 0;
  if (done) {
    fn->native_view_of = 0;
    return result;
  }
  const bool universal = via_bound || (ms_native_sig_find(ms_names_span(&fn->cx->module->names, runtime_name(fn, owner, operation))) == NULL &&
                                       is_universal_operation(fn, owner, operation));
  if (universal && standard_form(fn, args, call->arg_count, ret, &result)) {
    fn->native_view_of = 0;
    return result; /* the operation every value has, with no runtime function of its own */
  }
  result = fn_native_default(fn, owner, operation, call->arg_count, args, ret);
  fn->native_view_of = 0;
  return result;
}

MirValue fn_native_default(LowerFn *fn, MsTy owner, MsSpan operation, uint32_t argc, const MirValue *args, MirTy ret) {
  const MsName runtime = runtime_name(fn, owner, operation);
  /* A conversion to the receiver's own scalar type (`Int.to_int()`) has no runtime function: it is the value. */
  const MsSpan conversion = ms_span_of_text("to_");
  if (ms_native_sig_find(ms_names_span(&fn->cx->module->names, runtime)) == NULL && argc == 1 &&
      operation.len > conversion.len && __builtin_memcmp(operation.ptr, conversion.ptr, conversion.len) == 0 &&
      mir_b_ty(&fn->b, args[0]) == ret && mir_is_scalar(fn->cx->module, ret)) {
    return args[0];
  }
  return fn_runtime_call(fn, runtime, args, argc, ret);
}
