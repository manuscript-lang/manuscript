/* compiler/lower/lower_list.c: lists, maps, interpolated text, panic formatting, and value object operators. */
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/own/own.h"
#include "compiler/check/properties.h"

/* ---- shape display and panic formatting ---- */

static MirValue value_shown_as(LowerFn *fn, MirValue value, MirTy ty, const char *function, MirTy ret) {
  return fn_rt_cstr2(fn, function, fn_shape(fn, ty), mir_b_slot_with(&fn->b, ty, value, false), ret);
}

void fn_bench_sink(LowerFn *fn, MirValue value) {
  (void)value_shown_as(fn, value, fn_val_ty(fn, value), "msstd_bench_sink", MIR_VOID);
}

MirValue fn_value_text(LowerFn *fn, MirValue value, MirTy ty) {
  static const char *const SCALAR_TEXT[MIR_BUILTIN_TYPES] = {
      [MIR_FLOAT] = "msrt_float_to_string",     [MIR_FLOAT32] = "msrt_float32_to_string",
      [MIR_BOOL] = "msrt_bool_to_string",       [MIR_UINT64] = "msrt_uint_to_string",
      [MIR_INT8] = "msrt_int_to_string",        [MIR_INT16] = "msrt_int_to_string",
      [MIR_INT32] = "msrt_int_to_string",       [MIR_UINT8] = "msrt_int_to_string",
      [MIR_UINT16] = "msrt_int_to_string",      [MIR_UINT32] = "msrt_int_to_string",
  };
  const MirTyData *data = fn_ty_data(fn, ty);
  if (data->kind == MK_IFACE) {
    return fn_emit1(fn, MOP_CallMethod, value, (MirImm){.tag = MI_METHOD, .a = data->id, .b = fn->cx->module->ifaces.ptr[data->id].nmethods - 1}, MIR_STR);
  }
  const char *scalar = ty < MIR_BUILTIN_TYPES ? SCALAR_TEXT[ty] : NULL;
  if (scalar != NULL) {
    const bool narrow = mir_is_narrow_int(ty);
    const MirValue operand = (ty == MIR_FLOAT32 || narrow) ? fn_emit1(fn, MOP_Conv, value, mir_imm_none(), narrow ? MIR_INT : MIR_FLOAT) : value;
    return fn_rt_cstr1(fn, scalar, operand, MIR_STR);
  }
  return value_shown_as(fn, value, ty, "msstd_value_text", MIR_STR);
}

bool fn_panic_with_repr(LowerFn *fn, const char *prefix, MirValue val, MirTy ty) {
  const MirValue text = value_shown_as(fn, val, ty, "msstd_test_repr", MIR_STR);
  if (text == MIR_NONE) return false;
  const MirValue message = fn_rt_cstr2(fn, "msrt_string_concat", mir_b_str_cstr(&fn->b, prefix), text, MIR_STR);
  if (message == MIR_NONE) return false;
  (void)fn_rt_cstr1(fn, "msrt_panic", message, MIR_VOID);
  fn_unwind_exit(fn);
  return true;
}

void fn_fault_missing_key(LowerFn *fn, MirValue key, MirTy key_ty) {
  (void)fn_panic_with_repr(fn, "map key not found: ", mir_b_load(&fn->b, key, key_ty), key_ty);
}

/* ---- map runtime calls, literals, indexing, and builders ---- */

static MirValue map_rt_call(LowerFn *fn, const char *rt_name, MirValue first, MirTy key_ty, MirTy val_ty,
                            MirValue key_slot, MirValue extra_slot, MirTy ret) {
  MirValue args[5] = {first, mir_b_type_desc(&fn->b, key_ty), mir_b_type_desc(&fn->b, val_ty), key_slot, extra_slot};
  return fn_runtime_call(fn, fn_rt_name(fn, rt_name), args, extra_slot != MIR_NONE ? 5 : 4, ret);
}

static MirValue map_index(LowerFn *fn, MirValue map, const MsExpr *key_expr, MirTy ty, LowerWant want) {
  const MirTyData *data = fn_ty_data(fn, ty);
  const MirValue key = fn_operand_slot(fn, key_expr, true);
  if (key == MIR_NONE) return MIR_NONE;
  if (want == LW_BORROW) {
    const MirValue addr = map_rt_call(fn, "msrt_map_get_ptr", map, data->args[0], data->args[1], key, MIR_NONE, MIR_PTR);
    if (addr == MIR_NONE) return MIR_NONE;
    const MirBlock found = lower_branch_fail(&fn->b, mir_b_ptr_is_null(&fn->b, addr), true, false);
    fn_fault_missing_key(fn, key, data->args[0]);
    mir_b_switch_to(&fn->b, found);
    return mir_b_load(&fn->b, addr, data->args[1]);
  }
  const MirValue out = mir_b_slot(&fn->b, data->args[1]);
  const MirValue found = map_rt_call(fn, "msrt_map_get", map, data->args[0], data->args[1], key, out, MIR_BOOL);
  const MirBlock hit = lower_branch_fail(&fn->b, found, false, false);
  fn_fault_missing_key(fn, key, data->args[0]);
  mir_b_switch_to(&fn->b, hit);
  return fn_load_or_take(fn, out, data->args[1], fn_drops(fn, data->args[1]));
}

MirValue fn_entry_address(LowerFn *fn, MirValue container, const MsExpr *key_expr, MirTy *entry_ty) {
  const MirTy ty = fn_val_ty(fn, container);
  const MirTyData *data = fn_ty_data(fn, ty);
  if (mir_ty_is_map_or_set(fn->cx->module, ty) && data->nargs >= 2) {
    const MirValue key = fn_operand_slot(fn, key_expr, true);
    if (key == MIR_NONE) return MIR_NONE;
    const MirValue addr = map_rt_call(fn, "msrt_map_get_ptr", container, data->args[0], data->args[1], key, MIR_NONE, MIR_PTR);
    if (addr != MIR_NONE) *entry_ty = data->args[1];
    return addr;
  }
  if (data->kind != MK_LIST) return fn_fail_val(fn, "only a list or a map can be probed");
  const MirValue at = fn_expr(fn, key_expr, LW_BORROW);
  if (at == MIR_NONE) return MIR_NONE;
  const MirValue inside = mir_b_icmp(&fn->b, MCC_ULT, at, mir_b_list_len(&fn->b, container));
  LowerPick pick = lower_pick_begin(&fn->b, inside, MIR_PTR, MM_BORROW);
  lower_pick_else(&fn->b, &pick, mir_b_emit2(&fn->b, MOP_ListAddrU, container, at, mir_imm_none(), MIR_PTR));
  *entry_ty = data->elem;
  return lower_pick_end(&fn->b, &pick, mir_b_ptr_null(&fn->b));
}

MirValue fn_map_get_view(LowerFn *fn, const MsExpr *call) {
  return ms_check_holds_resource(fn->cx->program, ms_facts_type(fn->facts, call->id)) ? fn_map_entry_view(fn, call) : MIR_NONE;
}

MirValue fn_map_entry_view(LowerFn *fn, const MsExpr *call) {
  if (ms_own_native_get(fn->cx->program, fn->facts, call) != MS_NATIVE_GET_MAP) return MIR_NONE;
  const MsTy map_ty = ms_facts_type(fn->facts, call->u.call.callee->u.member.left->id);
  const MirTy answer_ty = fn_node_ty(fn, call->id);
  const MirTy stored_ty = map_ty == MS_TY_NONE || ms_ty_arg_count(&fn->cx->program->types, map_ty) != 2
                              ? MIR_VOID : fn_type(fn, ms_ty_args(&fn->cx->program->types, map_ty)[1]);
  const bool wraps = stored_ty != MIR_VOID && fn_ty_data(fn, answer_ty)->elem == stored_ty;
  if (!wraps && answer_ty != stored_ty) return MIR_NONE;
  const MirValue map = fn_expr(fn, call->u.call.callee->u.member.left, LW_BORROW);
  MirTy entry_ty = MIR_VOID;
  const MirValue addr = map == MIR_NONE ? MIR_NONE : fn_entry_address(fn, map, call->u.call.args.ptr[0].value, &entry_ty);
  if (addr == MIR_NONE) return MIR_NONE;
  LowerPick pick = lower_pick_begin(&fn->b, mir_b_ptr_is_null(&fn->b, addr), answer_ty, MM_BORROW);
  lower_pick_else(&fn->b, &pick, mir_b_opt_none(&fn->b, answer_ty));
  const MirValue entry = mir_b_load(&fn->b, addr, entry_ty);
  return lower_pick_end(&fn->b, &pick, wraps ? mir_b_opt_view(&fn->b, entry, answer_ty) : entry);
}

MirValue fn_list(LowerFn *fn, const MsExpr *expr) {
  const MsTy checked_ty = ms_facts_type(fn->facts, expr->id);
  MsTy c_elem = MS_TY_NONE;
  if (fn_c_array_info(fn, checked_ty, NULL, &c_elem)) return fn_c_array_lit(fn, expr, fn_type(fn, checked_ty), fn_type(fn, c_elem));
  MirTy list_ty = fn_type(fn, checked_ty);
  const MirTyData *data = fn_ty_data(fn, list_ty);
  if (data->kind != MK_LIST && fn->hint != MIR_VOID && fn_ty_data(fn, fn->hint)->kind == MK_LIST) {
    list_ty = fn->hint;
    data = fn_ty_data(fn, list_ty);
  }
  if (data->kind != MK_LIST) return fn_fail_val(fn, "a list literal is not typed as a list");
  const uint32_t count = expr->u.list.len;
  if (count == 0) {
    const MirValue fresh = mir_b_list_new(&fn->b, data->elem, mir_b_iconst(&fn->b, 0));
    fn_own_result(fn, fresh);
    return fresh;
  }
  MirValue *items = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, count);
  for (uint32_t i = 0; i < count; i++) {
    items[i] = fn_expr(fn, expr->u.list.ptr[i], LW_MOVE);
    if (items[i] == MIR_NONE) return MIR_NONE;
    if (fn_drops(fn, data->elem) && !fn_fresh_owner(fn, items[i])) items[i] = fn_implicit_clone(fn, items[i], false);
  }
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  return fn_emit(fn, MOP_ListLit, items, count, mir_imm_none(), list_ty);
}

static bool constant_element(LowerFn *fn, const MsExpr *item, MirTy elem, int64_t *out) {
  const bool neg = item->kind == MS_E_UNARY && item->op == MS_U_NEG;
  const MsExpr *num = neg ? item->u.bin.left : item;
  uint64_t bits = 0;
  if (num->kind != MS_E_NUMBER || fn_type(fn, ms_facts_type(fn->facts, num->id)) != elem ||
      !fn_number_bits(ms_names_span(fn->cx->program->names, num->u.sym), &bits)) return false;
  *out = neg ? (int64_t)(0 - bits) : (int64_t)bits;
  return true;
}

static uint32_t constant_list_id(MirModule *module, const int64_t *values, uint32_t count) {
  for (uint32_t id = 0; id < module->list_consts.len; id++) {
    const MirListConst *k = &module->list_consts.ptr[id];
    if (k->count == count && __builtin_memcmp(&module->list_const_values.ptr[k->start], values, count * sizeof *values) == 0) return id;
  }
  const MirListConst added = {.start = (uint32_t)module->list_const_values.len, .count = count};
  for (uint32_t i = 0; i < count; i++) mir_int64list_push(&module->list_const_values, values[i]);
  mir_list_const_list_push(&module->list_consts, added);
  return (uint32_t)module->list_consts.len - 1;
}

MirValue fn_constant_list_view(LowerFn *fn, const MsExpr *expr) {
  const uint32_t count = expr->kind == MS_E_LIST ? expr->u.list.len : 0;
  if (count == 0) return MIR_NONE;
  const MirTy list_ty = fn_type(fn, ms_facts_type(fn->facts, expr->id));
  const MirTyData *data = fn_ty_data(fn, list_ty);
  if (data->kind != MK_LIST || !mir_is_scalar(fn->cx->module, data->elem) || data->elem == MIR_BOOL || data->elem == MIR_FLOAT || data->elem == MIR_FLOAT32) {
    return MIR_NONE;
  }
  int64_t *values = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, int64_t, count);
  for (uint32_t i = 0; i < count; i++) if (!constant_element(fn, expr->u.list.ptr[i], data->elem, &values[i])) return MIR_NONE;
  return fn_emit0(fn, MOP_ListConstView, mir_imm_int((int64_t)constant_list_id(fn->cx->module, values, count)), list_ty);
}

MirValue fn_index(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  MsExpr *left = NULL, *index = NULL;
  if (!ms_expr_index(expr, &left, &index)) return fn_fail_val(fn, "this bracket is not an index");
  if (fn_is_c_place(fn, expr)) { /* an element of a C array in C memory: one load, the array is not copied */
    mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
    return fn_c_place_read(fn, expr);
  }
  const MirValue read = fn_expr(fn, left, LW_BORROW);
  if (read == MIR_NONE) return MIR_NONE;
  const MirValue list = fn_closing_indexed(fn, expr, read);
  const MirTy container = fn_val_ty(fn, list);
  const MirTyData *data = fn_ty_data(fn, container);
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  if (mir_ty_is_map_or_set(fn->cx->module, container) && data->nargs >= 2) return map_index(fn, list, index, container, want);
  const MirValue at = fn_expr(fn, index, LW_BORROW);
  if (at == MIR_NONE) return MIR_NONE;
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  uint32_t c_len = 0;
  MsTy c_elem = MS_TY_NONE;
  if (fn_c_array_info(fn, ms_facts_type(fn->facts, left->id), &c_len, &c_elem)) return fn_c_array_get(fn, list, at, container, c_len, fn_type(fn, c_elem));
  if (fn_is_c_memory(fn, ms_facts_type(fn->facts, left->id))) return fn_c_memory_get(fn, list, at, fn_type(fn, ms_ty_args(&fn->cx->program->types, ms_facts_type(fn->facts, left->id))[0]));
  if (data->kind == MK_BYTES) return fn_checked_emit2(fn, MOP_ListGet, list, at, mir_imm_none(), MIR_UINT8);
  if (data->kind != MK_LIST) return fn_fail_val(fn, "only a list or bytes can be indexed for now");
  const MirValue elem = fn_checked_emit2(fn, MOP_ListGet, list, at, mir_imm_none(), data->elem);
  return (want == LW_MOVE && fn_drops(fn, data->elem)) ? fn_implicit_clone(fn, elem, true) : elem;
}

static MirValue collection_slot(LowerFn *fn, MirTy ty) {
  const MirValue empty = fn_empty_map(fn, ty);
  mir_b_disown(&fn->b, empty);
  return mir_b_slot_with(&fn->b, ty, empty, true);
}

typedef struct { MirBlock head, exit; MirValue index; } ListLoop;

static ListLoop list_loop_begin(LowerFn *fn, MirValue list) {
  const MirBlock head = mir_b_new_block(&fn->b), body = mir_b_new_block(&fn->b), exit = mir_b_new_block(&fn->b);
  const MirValue index = mir_b_add_block_param(&fn->b, head, MIR_INT, MM_BORROW), zero = mir_b_iconst(&fn->b, 0);
  mir_b_br(&fn->b, head, &zero, 1);
  mir_b_switch_to(&fn->b, head);
  mir_b_cond(&fn->b, mir_b_icmp(&fn->b, MCC_LT, index, mir_b_list_len(&fn->b, list)), body, exit);
  mir_b_seal_block(&fn->b, exit);
  mir_b_enter(&fn->b, body);
  return (ListLoop){head, exit, index};
}

static void list_loop_end(LowerFn *fn, ListLoop loop) {
  const MirValue stepped = mir_b_binop(&fn->b, MOP_IAdd, loop.index, mir_b_iconst(&fn->b, 1));
  mir_b_br(&fn->b, loop.head, &stepped, 1);
  mir_b_seal_block(&fn->b, loop.head);
  mir_b_switch_to(&fn->b, loop.exit);
}

MirValue fn_set_from_list(LowerFn *fn, MirValue values, MirTy ty) {
  const MirTyData *list = fn_ty_data(fn, fn_val_ty(fn, values)), *set = fn_ty_data(fn, ty);
  if (list->kind != MK_LIST || set->kind != MK_OBJ || set->nargs < 1 || set->args[0] != list->elem) {
    return fn_fail_val(fn, "a set is built from a list of its elements");
  }
  const MirValue set_slot = collection_slot(fn, ty), desc = mir_b_type_desc(&fn->b, list->elem);
  const ListLoop loop = list_loop_begin(fn, values);
  const MirValue element = fn_checked_emit2(fn, MOP_ListGet, values, loop.index, mir_imm_none(), list->elem);
  (void)fn_rt_cstr3(fn, "msrt_set_add_copy", set_slot, desc, mir_b_slot_with(&fn->b, list->elem, element, false), MIR_VOID);
  list_loop_end(fn, loop);
  return fn_take(fn, set_slot, ty);
}

bool fn_list_group_by(LowerFn *fn, const MirValue *args, MirTy ret, MirValue *out) {
  const MirTyData *list = fn_ty_data(fn, fn_val_ty(fn, args[0])), *map = fn_ty_data(fn, ret);
  if (list->kind != MK_LIST || map->kind != MK_OBJ || map->nargs < 2 || fn_ty_data(fn, map->args[1])->kind != MK_LIST) return false;
  const MirTy key_ty = map->args[0], group_ty = map->args[1], elem_ty = list->elem;
  const MirValue map_slot = collection_slot(fn, ret);
  const ListLoop loop = list_loop_begin(fn, args[0]);
  const MirValue element = fn_checked_emit2(fn, MOP_ListGet, args[0], loop.index, mir_imm_none(), elem_ty);
  const MirValue key = mir_b_emit2(&fn->b, MOP_CallInd, args[1], element, mir_imm_none(), key_ty);
  const MirValue found = map_rt_call(fn, "msrt_map_get_ptr", mir_b_load(&fn->b, map_slot, ret), key_ty, group_ty,
                                     mir_b_slot_with(&fn->b, key_ty, key, false), MIR_NONE, MIR_PTR);
  const MirBlock add = mir_b_new_block(&fn->b), grow = mir_b_new_block(&fn->b), next = mir_b_new_block(&fn->b);
  mir_b_cond(&fn->b, mir_b_ptr_is_null(&fn->b, found), add, grow);
  const bool owns = fn_drops(fn, elem_ty);
  mir_b_enter(&fn->b, add);
  const MirValue first = owns ? mir_b_clone(&fn->b, element, elem_ty) : element;
  const MirValue started = mir_b_emit2(&fn->b, MOP_ListPush, mir_b_emit0(&fn->b, MOP_ListLit, mir_imm_none(), group_ty), first, mir_imm_none(), group_ty);
  (void)map_rt_call(fn, "msrt_map_add", map_slot, key_ty, group_ty, mir_b_slot_with(&fn->b, key_ty, key, true),
                    mir_b_slot_with(&fn->b, group_ty, started, true), MIR_VOID);
  mir_b_jmp(&fn->b, next);
  mir_b_enter(&fn->b, grow);
  const MirValue more = owns ? mir_b_clone(&fn->b, element, elem_ty) : element;
  mir_b_put(&fn->b, found, mir_b_emit2(&fn->b, MOP_ListPush, mir_b_take(&fn->b, found, group_ty), more, mir_imm_none(), group_ty));
  mir_b_drop_if_owned(&fn->b, key);
  mir_b_jmp_enter(&fn->b, next);
  list_loop_end(fn, loop);
  *out = fn_take(fn, map_slot, ret);
  return true;
}

bool fn_map_from_entries(LowerFn *fn, const MirValue *args, MirTy ret, MirValue *out) {
  const MirTyData *list = fn_ty_data(fn, fn_val_ty(fn, args[0])), *map = fn_ty_data(fn, ret);
  const MirTyData *entry_data = list->kind == MK_LIST ? fn_ty_data(fn, list->elem) : NULL;
  if (entry_data == NULL || entry_data->kind != MK_TYPE || map->kind != MK_OBJ || map->nargs < 2) return false;
  const MirTy key_ty = map->args[0], value_ty = map->args[1];
  const MirValue map_slot = collection_slot(fn, ret);
  const ListLoop loop = list_loop_begin(fn, args[0]);
  const MirValue entry = fn_checked_emit2(fn, MOP_ListGet, args[0], loop.index, mir_imm_none(), list->elem);
  MirValue key = mir_b_type_get(&fn->b, entry, entry_data->id, 0, key_ty);
  MirValue value = mir_b_type_get(&fn->b, entry, entry_data->id, 1, value_ty);
  const bool owns_k = fn_drops(fn, key_ty), owns_v = fn_drops(fn, value_ty);
  if (owns_k) key = mir_b_clone(&fn->b, key, key_ty);
  if (owns_v) value = mir_b_clone(&fn->b, value, value_ty);
  (void)map_rt_call(fn, "msrt_map_add", map_slot, key_ty, value_ty,
                    mir_b_slot_with(&fn->b, key_ty, key, owns_k), mir_b_slot_with(&fn->b, value_ty, value, owns_v), MIR_VOID);
  list_loop_end(fn, loop);
  *out = fn_take(fn, map_slot, ret);
  return true;
}

MirValue fn_map_literal(LowerFn *fn, const MsExpr *expr) {
  MirTy ty = fn_type(fn, ms_facts_type(fn->facts, expr->id));
  const MirTyData *data = fn_ty_data(fn, ty);
  if (fn->hint != MIR_VOID && (!mir_ty_is_map_or_set(fn->cx->module, ty) || data->nargs < 2)) {
    ty = fn->hint;
    data = fn_ty_data(fn, ty);
  }
  if (!mir_ty_is_map_or_set(fn->cx->module, ty) || data->nargs < 2) return fn_fail_val(fn, "a map literal is not typed as a map");
  const MirValue map = collection_slot(fn, ty);
  for (uint32_t at = 0; at < expr->u.map.len; at++) {
    const MirValue key = fn_operand_slot(fn, expr->u.map.ptr[at].key, false);
    const MirValue value = key == MIR_NONE ? MIR_NONE : fn_operand_slot(fn, expr->u.map.ptr[at].value, false);
    if (value == MIR_NONE) return MIR_NONE;
    (void)map_rt_call(fn, "msrt_map_add", map, data->args[0], data->args[1], key, value, MIR_VOID);
  }
  return fn_take(fn, map, ty);
}

/* ---- interpolated text ---- */

enum { TEXT_MAX_PIECES = 16 };
typedef struct TextPiece { MirValue value; bool is_int, borrowed; } TextPiece;

static MirValue call_join(LowerFn *fn, const char *name_text, const MirTy *params, uint32_t nparams, const MirValue *args, MirRole role) {
  MirParam *wanted = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t at = 0; at < nparams; at++) wanted[at] = (MirParam){params[at], (uint8_t)MM_BORROW};
  const MirExtern def = {.name = fn_rt_name(fn, name_text), .params = wanted, .nparams = nparams, .ret = MIR_STR,
                         .fresh = true, .leaf = true, .role = (uint8_t)role};
  const MirValue result = mir_b_call_rt(&fn->b, mir_extern_intern(fn->cx->module, &def), args, nparams);
  fn_own_result(fn, result);
  return result;
}

MirValue fn_string_concat(LowerFn *fn, MirValue left, MirValue right) {
  const MirTy params[2] = {MIR_STR, MIR_STR};
  const MirValue args[2] = {left, right};
  return call_join(fn, "msrt_string_concat", params, 2, args, MR_STRING_CONCAT);
}

static bool piece_of(LowerFn *fn, const MsTextPart *part, TextPiece *out) {
  if (part->expr == NULL) { *out = (TextPiece){mir_b_str_lit(&fn->b, part->lit), false, false}; return true; }
  const MirValue value = fn_expr(fn, part->expr, LW_BORROW);
  if (value == MIR_NONE) return false;
  const MirTy ty = fn_val_ty(fn, value);
  if (ty == MIR_INT || ty == MIR_STR) { *out = (TextPiece){value, ty == MIR_INT, ty == MIR_STR}; return true; }
  const uint32_t own = lower_named_method(fn->cx, fn_node_checked(fn, part->expr->id), MS_HOOK_TO_STRING);
  MirValue text = MIR_NONE;
  if (own != MIR_NONE && fn->cx->module->funcs.ptr[own].ret == MIR_STR) {
    text = mir_b_call1(&fn->b, own, value);
    fn_own_result(fn, text);
  } else {
    text = fn_value_text(fn, value, ty);
  }
  *out = (TextPiece){text, false, false};
  return text != MIR_NONE;
}

static MirValue lower_text_pieces(LowerFn *fn, const MsExpr *expr, MirValue prefix) {
  const uint32_t count = expr->u.text.len, has_prefix = prefix != MIR_NONE ? 1u : 0u;
  if (count == 0 && !has_prefix) return mir_b_str_cstr(&fn->b, "");
  TextPiece *pieces = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, TextPiece, (size_t)count + has_prefix);
  if (has_prefix) pieces[0] = (TextPiece){prefix, false, true};
  for (uint32_t i = 0; i < count; i++) if (!piece_of(fn, &expr->u.text.ptr[i], &pieces[i + has_prefix])) return MIR_NONE;
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const uint32_t total = count + has_prefix;
  if (total == 1 && pieces[0].is_int) return call_join(fn, "msrt_int_to_string", &(const MirTy){MIR_INT}, 1, &pieces[0].value, MR_INT_TO_STRING);
  if (total == 1) return pieces[0].borrowed ? fn_clone(fn, pieces[0].value, MIR_STR) : pieces[0].value;
  MirTy params_buf[TEXT_MAX_PIECES], *wide = total <= TEXT_MAX_PIECES ? params_buf : MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirTy, total);
  MirValue args_buf[TEXT_MAX_PIECES], *values = total <= TEXT_MAX_PIECES ? args_buf : MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, total);
  bool ints = false;
  for (uint32_t i = 0; i < total; i++) { ints = ints || pieces[i].is_int; values[i] = pieces[i].value; wide[i] = pieces[i].is_int ? MIR_INT : MIR_STR; }
  return total == 2 && !ints ? call_join(fn, "msrt_string_concat", wide, 2, values, MR_STRING_CONCAT)
                             : call_join(fn, "msrt_string_join", wide, total, values, MR_STRING_JOIN);
}

MirValue fn_text(LowerFn *fn, const MsExpr *expr) { return lower_text_pieces(fn, expr, MIR_NONE); }
MirValue fn_text_append(LowerFn *fn, MirValue prefix, const MsExpr *expr) { return lower_text_pieces(fn, expr, prefix); }

/* ---- value operations & object operators ---- */

MirValue fn_value_operation(LowerFn *fn, MsSpan operation, const MirValue *args, uint32_t nargs, MirTy ret) {
  if (nargs == 0 || nargs > 4) return MIR_NONE;
  if (nargs == 2 && ret == MIR_BOOL && ms_span_is_text(operation, "equals")) return fn_compare_values(fn, MS_B_EQ, args[0], args[1]);
  const MirTy receiver = fn_val_ty(fn, args[0]);
  if (nargs == 1 && ms_span_is_text(operation, "to_string")) {
    if (fn_ty_data(fn, receiver)->kind == MK_IFACE) return fn_value_text(fn, args[0], receiver);
    if (receiver == MIR_STR) return fn_clone(fn, args[0], MIR_STR);
  }
  if (nargs == 1 && ms_span_is_text(operation, "hash")) {
    const MirValue slots[2] = {mir_b_type_desc(&fn->b, receiver), mir_b_slot_with(&fn->b, receiver, args[0], false)};
    return fn_runtime_call(fn, lower_fmt_name(fn->cx, "msrt_slot_hash"), slots, 2, ret);
  }
  /* The operations a value answers through its shape table: `msstd_value_<operation>` of the runtime. */
  static const char *const shape_operations[] = {"text", "to_string"};
  bool shaped = false;
  for (size_t at = 0; at < sizeof shape_operations / sizeof shape_operations[0]; at++) shaped = shaped || ms_span_is_text(operation, shape_operations[at]);
  if (!shaped) return MIR_NONE;
  const MsName name = lower_fmt_name(fn->cx, "msstd_value_%.*s", (int)operation.len, (const char *)operation.ptr);
  if (!fn_shape_native(ms_names_span(&fn->cx->module->names, name))) return MIR_NONE;
  MirValue operands[5] = {fn_shape(fn, receiver)};
  for (uint32_t at = 0; at < nargs; at++) operands[at + 1] = mir_b_slot_with(&fn->b, receiver, args[at], false);
  return fn_runtime_call(fn, name, operands, nargs + 1, ret);
}

typedef struct { bool external; MsName name; MsSymbolId symbol; } ObjectTarget;

static bool object_function_target(const LowerFn *fn, MsName name, ObjectTarget *out) {
  const MsSpan wanted = ms_names_span(&fn->cx->module->names, name);
  if (fn_shape_native(wanted)) { *out = (ObjectTarget){true, name, 0}; return true; }
  const MsSymbol *sym = lower_find_std_fn(fn->cx, wanted, false);
  if (sym == NULL) return false;
  *out = (ObjectTarget){sym->decl->u.fn.external, name, (MsSymbolId)(sym - fn->cx->program->symbols.ptr)};
  return true;
}

static MirValue call_object_target(LowerFn *fn, const ObjectTarget *t, const MirValue *ops, uint32_t nargs, MirTy ret) {
  if (t->external) return fn_runtime_call(fn, t->name, ops, nargs, ret);
  const LowerTarget lt = lower_symbol_target(fn->cx, t->symbol);
  const MirValue res = mir_b_call(&fn->b, lower_instance(fn->cx, &lt, NULL, 0, &fn->subst), ops, nargs);
  fn_own_result(fn, res);
  return res;
}

static bool value_type_name(const LowerFn *fn, MirTy type, MsName *name) {
  const MirTyData *data = fn_ty_data(fn, type);
  if (data->kind == MK_OBJ && data->obj_class == MIR_OBJ_VALUE) { *name = data->name; return true; }
  if (data->kind == MK_TYPE && fn->cx->module->type_defs.ptr[data->id].native) { *name = fn->cx->module->type_defs.ptr[data->id].name; return true; }
  return false;
}

static MsName object_fn_name(LowerFn *fn, MsName type, const char *word) {
  return lower_rt_type_op_name(fn->cx, "msstd_", ms_names_span(&fn->cx->module->names, type), ms_span_of_text(word));
}

bool fn_object_negate(LowerFn *fn, MirValue operand, MirValue *out) {
  MsName type = MS_NAME_EMPTY;
  ObjectTarget target;
  const MirTy ty = fn_val_ty(fn, operand);
  if (!value_type_name(fn, ty, &type) || !object_function_target(fn, object_fn_name(fn, type, "negate"), &target)) return false;
  *out = call_object_target(fn, &target, &operand, 1, ty);
  return true;
}

bool fn_object_binary(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirValue *out) {
  typedef struct ObjectOp { const char *word, *fallback; MirCc cc; bool cmp; } ObjectOp;
  static const ObjectOp OPS[] = {
      [MS_B_ADD] = {"add", NULL, MCC_EQ, false},       [MS_B_SUB] = {"subtract", NULL, MCC_EQ, false},
      [MS_B_MUL] = {"multiply", NULL, MCC_EQ, false},  [MS_B_DIV] = {"quotient", "divide", MCC_EQ, false},
      [MS_B_REM] = {"modulo", "remainder", MCC_EQ, false},
      [MS_B_EQ]  = {"equal", "compare", MCC_EQ, false}, [MS_B_NE] = {"equal", "compare", MCC_NE, false},
      [MS_B_LT]  = {"compare", NULL, MCC_LT, true},    [MS_B_GT] = {"compare", NULL, MCC_GT, true},
      [MS_B_LE]  = {"compare", NULL, MCC_LE, true},    [MS_B_GE] = {"compare", NULL, MCC_GE, true},
  };
  MsName type = MS_NAME_EMPTY;
  if (!value_type_name(fn, fn_val_ty(fn, left), &type) || (size_t)op >= MS_COUNT_OF(OPS) || OPS[op].word == NULL) return false;
  ObjectOp info = OPS[op];
  ObjectTarget target;
  if (!object_function_target(fn, object_fn_name(fn, type, info.word), &target)) {
    if (info.fallback == NULL || !object_function_target(fn, object_fn_name(fn, type, info.fallback), &target)) return false;
    if (op == MS_B_EQ || op == MS_B_NE) info.cmp = true;
  }
  const MirValue operands[2] = {left, right};
  const MirTy ret = info.cmp ? MIR_INT : (op == MS_B_EQ || op == MS_B_NE) ? MIR_BOOL : fn_val_ty(fn, left);
  const MirValue res = call_object_target(fn, &target, operands, 2, ret);
  *out = res == MIR_NONE ? MIR_NONE
         : info.cmp      ? mir_b_icmp(&fn->b, info.cc, res, mir_b_iconst(&fn->b, 0))
         : op == MS_B_NE ? mir_b_icmp(&fn->b, MCC_EQ, res, mir_b_bconst(&fn->b, false))
                         : res;
  return true;
}
