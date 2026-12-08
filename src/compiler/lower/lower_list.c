/* compiler/lower/lower_list.c: list/map literals, indexing, map views, and collection builders. */
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/own/own.h"
#include "compiler/check/properties.h"

void fn_fault_missing_key(LowerFn *fn, MirValue key, MirTy key_ty) {
  const MirValue missing = mir_b_load(&fn->b, key, key_ty);
  const MirValue text = fn_value_repr(fn, missing, key_ty);
  const MirValue prefix_lit = mir_b_str_cstr(&fn->b, "map key not found: ");
  const MirValue message = fn_rt_cstr2(fn, "msrt_string_concat", prefix_lit, text, MIR_STR);
  (void)fn_rt_cstr1(fn, "msrt_panic", message, MIR_VOID);
  fn_unwind_exit(fn);
}

static MirValue map_get_ptr(LowerFn *fn, MirValue map, const MirTyData *data, const MsExpr *key_expr, MirValue *key_out) {
  const MirValue key = fn_operand_slot(fn, key_expr, true);
  if (key == MIR_NONE) {
    return MIR_NONE;
  }
  if (key_out != NULL) {
    *key_out = key;
  }
  const MirValue probe[4] = {map, mir_b_type_desc(&fn->b, data->args[0]), mir_b_type_desc(&fn->b, data->args[1]), key};
  return fn_runtime_call(fn, fn_rt_name(fn, "msrt_map_get_ptr"), probe, 4, MIR_PTR);
}

static MirValue map_index(LowerFn *fn, MirValue map, const MsExpr *key_expr, MirTy ty, LowerWant want) {
  const MirTyData *data = mir_ty_data(fn->cx->module, ty);
  if (want == LW_BORROW) {
    MirValue key = MIR_NONE;
    const MirValue address = map_get_ptr(fn, map, data, key_expr, &key);
    if (address == MIR_NONE) {
      return MIR_NONE;
    }
    const MirBlock found = lower_branch_fail(&fn->b, mir_b_ptr_is_null(&fn->b, address), true, false);
    fn_fault_missing_key(fn, key, data->args[0]);
    mir_b_switch_to(&fn->b, found);
    return mir_b_load(&fn->b, address, data->args[1]);
  }
  const MirValue key = fn_operand_slot(fn, key_expr, true);
  if (key == MIR_NONE) {
    return MIR_NONE;
  }
  const MirValue key_desc = mir_b_type_desc(&fn->b, data->args[0]);
  const MirValue value_desc = mir_b_type_desc(&fn->b, data->args[1]);
  const MirValue out = mir_b_slot(&fn->b, data->args[1]);
  const MirValue operands[5] = {map, key_desc, value_desc, key, out};
  const MirValue found = fn_runtime_call(fn, fn_rt_name(fn, "msrt_map_get"), operands, 5, MIR_BOOL);
  const bool owns_value = mir_needs_drop(fn->cx->module, data->args[1]);
  const MirBlock hit = lower_branch_fail(&fn->b, found, false, false);
  fn_fault_missing_key(fn, key, data->args[0]);
  mir_b_switch_to(&fn->b, hit);
  return fn_load_or_take(fn, out, data->args[1], owns_value);
}

MirValue fn_entry_address(LowerFn *fn, MirValue container, const MsExpr *key_expr, MirTy *entry_ty) {
  const MirTy ty = mir_b_ty(&fn->b, container);
  const MirTyData *data = mir_ty_data(fn->cx->module, ty);
  if (mir_ty_is_map_or_set(fn->cx->module, ty) && data->nargs >= 2) {
    const MirValue address = map_get_ptr(fn, container, data, key_expr, NULL);
    if (address == MIR_NONE) {
      return MIR_NONE;
    }
    *entry_ty = data->args[1];
    return address;
  }
  if (data->kind != MK_LIST) {
    (void)fn_fail(fn, "only a list or a map can be probed");
    return MIR_NONE;
  }
  const MirValue at = fn_expr(fn, key_expr, LW_BORROW);
  if (at == MIR_NONE) {
    return MIR_NONE;
  }
  const MirValue zero = mir_b_iconst(&fn->b, 0);
  const MirValue length = mir_b_list_len(&fn->b, container);
  const MirValue not_negative = mir_b_icmp(&fn->b, MCC_GE, at, zero);
  const MirValue below = mir_b_icmp(&fn->b, MCC_LT, at, length);
  const MirValue inside = mir_b_select(&fn->b, not_negative, below, mir_b_bconst(&fn->b, false));
  LowerPick pick = lower_pick_begin(&fn->b, inside, MIR_PTR, MM_BORROW);
  const MirValue found = mir_b_emit2(&fn->b, MOP_ListAddrU, container, at, mir_imm_none(), MIR_PTR);
  lower_pick_else(&fn->b, &pick, found);
  *entry_ty = data->elem;
  return lower_pick_end(&fn->b, &pick, mir_b_ptr_null(&fn->b));
}

MirValue fn_map_get_view(LowerFn *fn, const MsExpr *call) {
  return ms_check_holds_resource(fn->cx->program, ms_facts_type(fn->facts, call->id)) ? fn_map_entry_view(fn, call) : MIR_NONE;
}

MirValue fn_map_entry_view(LowerFn *fn, const MsExpr *call) {
  if (ms_own_native_get(fn->cx->program, fn->facts, call) != MS_NATIVE_GET_MAP) {
    return MIR_NONE;
  }
  const MsTy map_ty = ms_facts_type(fn->facts, call->u.call.callee->u.member.left->id);
  const MirTy answer_ty = fn_node_ty(fn, call->id);
  const MirTy stored_ty = map_ty == MS_TY_NONE || ms_ty_arg_count(&fn->cx->program->types, map_ty) != 2
                              ? MIR_VOID : fn_type(fn, ms_ty_args(&fn->cx->program->types, map_ty)[1]);
  const bool wraps = stored_ty != MIR_VOID && mir_ty_data(fn->cx->module, answer_ty)->elem == stored_ty;
  if (!wraps && answer_ty != stored_ty) {
    return MIR_NONE;
  }
  const MirValue map = fn_expr(fn, call->u.call.callee->u.member.left, LW_BORROW);
  MirTy entry_ty = MIR_VOID;
  const MirValue address = map == MIR_NONE ? MIR_NONE : fn_entry_address(fn, map, call->u.call.args.ptr[0].value, &entry_ty);
  if (address == MIR_NONE) {
    return MIR_NONE;
  }
  LowerPick pick = lower_pick_begin(&fn->b, mir_b_ptr_is_null(&fn->b, address), answer_ty, MM_BORROW);
  lower_pick_else(&fn->b, &pick, mir_b_opt_none(&fn->b, answer_ty));
  const MirValue entry = mir_b_load(&fn->b, address, entry_ty);
  return lower_pick_end(&fn->b, &pick, wraps ? mir_b_opt_view(&fn->b, entry, answer_ty) : entry);
}

MirValue fn_list(LowerFn *fn, const MsExpr *expr) {
  const MsTy checked_ty = ms_facts_type(fn->facts, expr->id);
  MsTy c_elem = MS_TY_NONE;
  if (fn_c_array_info(fn, checked_ty, NULL, &c_elem)) {
    return fn_c_array_lit(fn, expr, fn_type(fn, checked_ty), fn_type(fn, c_elem));
  }
  MirTy list_ty = fn_type(fn, checked_ty);
  const MirTyData *data = mir_ty_data(fn->cx->module, list_ty);
  if (data->kind != MK_LIST && fn->hint != MIR_VOID && mir_ty_data(fn->cx->module, fn->hint)->kind == MK_LIST) {
    /* The checker left the literal's type open (`get_or([])`): the parameter it fills gives it. */
    list_ty = fn->hint;
    data = mir_ty_data(fn->cx->module, list_ty);
  }
  if (data->kind != MK_LIST) {
    (void)fn_fail(fn, "a list literal is not typed as a list");
    return MIR_NONE;
  }
  const uint32_t count = expr->u.list.len;
  if (count == 0) {
    const MirValue capacity = mir_b_iconst(&fn->b, 0);
    const MirValue fresh = mir_b_list_new(&fn->b, data->elem, capacity);
    fn_own_result(fn, fresh);
    return fresh;
  }
  MirValue *items = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, count);
  for (uint32_t index = 0; index < count; index++) {
    items[index] = fn_expr(fn, expr->u.list.ptr[index], LW_MOVE);
    if (items[index] == MIR_NONE) {
      return MIR_NONE;
    }
    if (!mir_needs_drop(fn->cx->module, data->elem)) {
      continue;
    }
    if (!fn_fresh_owner(fn, items[index])) {
      items[index] = fn_implicit_clone(fn, items[index], false);
    } /* a fresh owner stays the scope's until `list.lit` consumes it: a later element may unwind */
  }
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  return fn_emit(fn, MOP_ListLit, items, count, mir_imm_none(), list_ty);
}

/* The value of a list element that is an integer literal (`7`, `-7`); false for anything else. */
static bool constant_element(LowerFn *fn, const MsExpr *item, MirTy elem, int64_t *out) {
  const bool negative = item->kind == MS_E_UNARY && item->op == MS_U_NEG;
  const MsExpr *number = negative ? item->u.bin.left : item;
  uint64_t bits = 0;
  if (number->kind != MS_E_NUMBER || fn_type(fn, ms_facts_type(fn->facts, number->id)) != elem ||
      !fn_number_bits(ms_names_span(fn->cx->program->names, number->u.sym), &bits)) {
    return false;
  }
  *out = negative ? (int64_t)(0 - bits) : (int64_t)bits;
  return true;
}

/* The id of the module's constant list with these `count` values, added when it is new. */
static uint32_t constant_list_id(MirModule *module, const int64_t *values, uint32_t count) {
  for (uint32_t id = 0; id < module->list_consts.len; id++) {
    const MirListConst *known = &module->list_consts.ptr[id];
    if (known->count == count && __builtin_memcmp(&module->list_const_values.ptr[known->start], values, count * sizeof *values) == 0) {
      return id;
    }
  }
  const MirListConst added = {.start = (uint32_t)module->list_const_values.len, .count = count};
  for (uint32_t index = 0; index < count; index++) {
    mir_int64list_push(&module->list_const_values, values[index]);
  }
  mir_list_const_list_push(&module->list_consts, added);
  return (uint32_t)module->list_consts.len - 1;
}

MirValue fn_constant_list_view(LowerFn *fn, const MsExpr *expr) {
  const uint32_t count = expr->kind == MS_E_LIST ? expr->u.list.len : 0;
  if (count == 0) {
    return MIR_NONE;
  }
  const MirTy list_ty = fn_type(fn, ms_facts_type(fn->facts, expr->id));
  const MirTyData *data = mir_ty_data(fn->cx->module, list_ty);
  if (data->kind != MK_LIST || !mir_is_scalar(fn->cx->module, data->elem) || data->elem == MIR_BOOL ||
      data->elem == MIR_FLOAT || data->elem == MIR_FLOAT32) {
    return MIR_NONE;
  }
  int64_t *values = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, int64_t, count);
  for (uint32_t index = 0; index < count; index++) {
    if (!constant_element(fn, expr->u.list.ptr[index], data->elem, &values[index])) {
      return MIR_NONE;
    }
  }
  return mir_b_emit0(&fn->b, MOP_ListConstView, mir_imm_int((int64_t)constant_list_id(fn->cx->module, values, count)),
                     list_ty);
}

/* `list[index]`: the element, borrowed from the list; a droppable element wanted as an owner is cloned. */
MirValue fn_index(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  MsExpr *left = NULL;
  MsExpr *index = NULL;
  if (!ms_expr_index(expr, &left, &index)) {
    (void)fn_fail(fn, "this bracket is not an index");
    return MIR_NONE;
  }
  if (fn_is_c_place(fn, expr)) { /* an element of a C array in C memory: one load, the array is not copied */
    mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
    return fn_c_place_read(fn, expr);
  }
  const MirValue read = fn_expr(fn, left, LW_BORROW);
  if (read == MIR_NONE) {
    return MIR_NONE;
  }
  const MirValue list = fn_closing_indexed(fn, expr, read);
  const MirTy container = mir_b_ty(&fn->b, list);
  const MirTyData *data = mir_ty_data(fn->cx->module, container);
  if (mir_ty_is_map_or_set(fn->cx->module, container) && data->nargs >= 2) {
    mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
    return map_index(fn, list, index, container, want);
  }
  const MirValue at = fn_expr(fn, index, LW_BORROW);
  if (at == MIR_NONE) {
    return MIR_NONE;
  }
  uint32_t c_len = 0;
  MsTy c_elem = MS_TY_NONE;
  if (fn_c_array_info(fn, ms_facts_type(fn->facts, left->id), &c_len, &c_elem)) {
    mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
    return fn_c_array_get(fn, list, at, container, c_len, fn_type(fn, c_elem));
  }
  if (fn_is_c_memory(fn, ms_facts_type(fn->facts, left->id))) { /* `memory[i]` is the checked `memory.get(i)` */
    mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
    return fn_c_memory_get(fn, list, at, fn_type(fn, ms_ty_args(&fn->cx->program->types, ms_facts_type(fn->facts, left->id))[0]));
  }
  if (data->kind == MK_BYTES) { /* a byte of a Bytes value */
    mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
    return fn_checked_emit2(fn, MOP_ListGet, list, at, mir_imm_none(), MIR_UINT8);
  }
  if (data->kind != MK_LIST) {
    (void)fn_fail(fn, "only a list or bytes can be indexed for now");
    return MIR_NONE;
  }
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const MirValue element = fn_checked_emit2(fn, MOP_ListGet, list, at, mir_imm_none(), data->elem);
  if (want == LW_MOVE && mir_needs_drop(fn->cx->module, data->elem)) {
    return fn_implicit_clone(fn, element, true);
  }
  return element;
}

/* An empty collection of type `ty` held in a slot the function's scope no longer owns: the slot a builder fills. */
static MirValue collection_slot(LowerFn *fn, MirTy ty) {
  const MirValue empty = fn_empty_map(fn, ty);
  mir_b_disown(&fn->b, empty);
  const MirValue slot = mir_b_slot(&fn->b, ty);
  mir_b_put(&fn->b, slot, empty);
  return slot;
}

/* A counted loop over a list: `index` runs from 0 to the list's length; the body block is current after begin. */
typedef struct {
  MirBlock head;
  MirBlock exit;
  MirValue index;
} ListLoop;

static ListLoop list_loop_begin(LowerFn *fn, MirValue list) {
  const MirBlock head = mir_b_new_block(&fn->b);
  const MirBlock body = mir_b_new_block(&fn->b);
  const MirBlock exit = mir_b_new_block(&fn->b);
  const MirValue index = mir_b_add_block_param(&fn->b, head, MIR_INT, MM_BORROW);
  const MirValue zero = mir_b_iconst(&fn->b, 0);
  mir_b_br(&fn->b, head, &zero, 1);
  mir_b_switch_to(&fn->b, head);
  const MirValue length = mir_b_list_len(&fn->b, list);
  mir_b_cond(&fn->b, mir_b_icmp(&fn->b, MCC_LT, index, length), body, exit);
  mir_b_seal_block(&fn->b, exit);
  mir_b_enter(&fn->b, body);
  return (ListLoop){head, exit, index};
}

/* Steps the index and closes the loop; the exit block is current after. */
static void list_loop_end(LowerFn *fn, ListLoop loop) {
  const MirValue stepped = mir_b_binop(&fn->b, MOP_IAdd, loop.index, mir_b_iconst(&fn->b, 1));
  mir_b_br(&fn->b, loop.head, &stepped, 1);
  mir_b_seal_block(&fn->b, loop.head);
  mir_b_switch_to(&fn->b, loop.exit);
}

/* `Set[T](values)`: an empty set, then each element of the list added in order (the set keeps a copy of its keys). */
MirValue fn_set_from_list(LowerFn *fn, MirValue values, MirTy ty) {
  MirModule *module = fn->cx->module;
  const MirTyData *list = mir_ty_data(module, mir_b_ty(&fn->b, values));
  const MirTyData *set = mir_ty_data(module, ty);
  if (list->kind != MK_LIST || set->kind != MK_OBJ || set->nargs < 1 || set->args[0] != list->elem) {
    (void)fn_fail(fn, "a set is built from a list of its elements");
    return MIR_NONE;
  }
  const MirTy elem_ty = list->elem;
  const MirValue set_slot = collection_slot(fn, ty);
  const MirValue desc = mir_b_type_desc(&fn->b, elem_ty);
  const ListLoop loop = list_loop_begin(fn, values);
  const MirValue element = fn_checked_emit2(fn, MOP_ListGet, values, loop.index, mir_imm_none(), elem_ty);
  const MirValue key_slot = mir_b_slot(&fn->b, elem_ty);
  mir_b_store(&fn->b, key_slot, element);
  (void)fn_rt_cstr3(fn, "msrt_set_add_copy", set_slot, desc, key_slot, MIR_VOID);
  list_loop_end(fn, loop);
  return fn_take(fn, set_slot, ty);
}

/* `list.group_by(key)`: a map from each distinct key to the (cloned) elements that produced it, in first-seen order.
 * A closure cannot be called from the runtime, so the loop is expanded here: each element's key is looked up; a present
 * group is taken out of its entry, grown and put back where it lies, and an absent one starts as `[x]`. */
bool fn_list_group_by(LowerFn *fn, const MirValue *args, MirTy ret, MirValue *out) {
  MirModule *module = fn->cx->module;
  const MirTy list_ty = mir_b_ty(&fn->b, args[0]);
  const MirTyData *list = mir_ty_data(module, list_ty);
  const MirTyData *map = mir_ty_data(module, ret);
  if (list->kind != MK_LIST || map->kind != MK_OBJ || map->nargs < 2 || mir_ty_data(module, map->args[1])->kind != MK_LIST) {
    return false;
  }
  const MirTy key_ty = map->args[0];
  const MirTy group_ty = map->args[1];
  const MirTy elem_ty = list->elem;
  const MirValue map_slot = collection_slot(fn, ret);
  const MirValue key_desc = mir_b_type_desc(&fn->b, key_ty);
  const MirValue group_desc = mir_b_type_desc(&fn->b, group_ty);
  const ListLoop loop = list_loop_begin(fn, args[0]);
  const MirValue element = fn_checked_emit2(fn, MOP_ListGet, args[0], loop.index, mir_imm_none(), elem_ty);
  const MirValue key = mir_b_emit2(&fn->b, MOP_CallInd, args[1], element, mir_imm_none(), key_ty);
  const MirValue probe = mir_b_slot(&fn->b, key_ty);
  mir_b_store(&fn->b, probe, key);
  const MirValue current = mir_b_load(&fn->b, map_slot, ret);
  const MirValue probe_args[4] = {current, key_desc, group_desc, probe};
  const MirValue found = fn_runtime_call(fn, fn_rt_name(fn, "msrt_map_get_ptr"), probe_args, 4, MIR_PTR);
  const MirValue absent = mir_b_ptr_is_null(&fn->b, found);
  const MirBlock add = mir_b_new_block(&fn->b);
  const MirBlock grow = mir_b_new_block(&fn->b);
  const MirBlock next = mir_b_new_block(&fn->b);
  mir_b_cond(&fn->b, absent, add, grow);
  const bool owns = mir_needs_drop(module, elem_ty);
  mir_b_enter(&fn->b, add);
  const MirValue fresh = mir_b_emit0(&fn->b, MOP_ListLit, mir_imm_none(), group_ty);
  const MirValue first = owns ? mir_b_clone(&fn->b, element, elem_ty) : element;
  const MirValue started = mir_b_emit2(&fn->b, MOP_ListPush, fresh, first, mir_imm_none(), group_ty);
  const MirValue key_slot = mir_b_slot(&fn->b, key_ty);
  mir_b_put(&fn->b, key_slot, key);
  const MirValue group_slot = mir_b_slot(&fn->b, group_ty);
  mir_b_put(&fn->b, group_slot, started);
  const MirValue add_args[5] = {map_slot, key_desc, group_desc, key_slot, group_slot};
  (void)fn_runtime_call(fn, fn_rt_name(fn, "msrt_map_add"), add_args, 5, MIR_VOID);
  mir_b_jmp(&fn->b, next);
  mir_b_enter(&fn->b, grow);
  const MirValue taken = mir_b_take(&fn->b, found, group_ty);
  const MirValue more = owns ? mir_b_clone(&fn->b, element, elem_ty) : element;
  const MirValue grown = mir_b_emit2(&fn->b, MOP_ListPush, taken, more, mir_imm_none(), group_ty);
  mir_b_put(&fn->b, found, grown);
  mir_b_drop_if_owned(&fn->b, key);
  mir_b_jmp_enter(&fn->b, next);
  list_loop_end(fn, loop);
  *out = fn_take(fn, map_slot, ret);
  return true;
}

/* `map_from_entries(entries)`: an empty map, then the key and value of each entry (copies; the list keeps its own) added
 * in order, so a later entry for a key replaces the value of an earlier one. */
bool fn_map_from_entries(LowerFn *fn, const MirValue *args, MirTy ret, MirValue *out) {
  MirModule *module = fn->cx->module;
  const MirTyData *list = mir_ty_data(module, mir_b_ty(&fn->b, args[0]));
  const MirTyData *map = mir_ty_data(module, ret);
  const MirTyData *entry_data = list->kind == MK_LIST ? mir_ty_data(module, list->elem) : NULL;
  if (entry_data == NULL || entry_data->kind != MK_TYPE || map->kind != MK_OBJ || map->nargs < 2) {
    return false;
  }
  const MirTy entry_ty = list->elem;
  const MirTy key_ty = map->args[0];
  const MirTy value_ty = map->args[1];
  const MirValue map_slot = collection_slot(fn, ret);
  const MirValue key_desc = mir_b_type_desc(&fn->b, key_ty);
  const MirValue value_desc = mir_b_type_desc(&fn->b, value_ty);
  const ListLoop loop = list_loop_begin(fn, args[0]);
  const MirValue entry = fn_checked_emit2(fn, MOP_ListGet, args[0], loop.index, mir_imm_none(), entry_ty);
  MirValue key = mir_b_type_get(&fn->b, entry, entry_data->id, 0, key_ty);
  MirValue value = mir_b_type_get(&fn->b, entry, entry_data->id, 1, value_ty);
  const bool owns_key = mir_needs_drop(module, key_ty);
  const bool owns_value = mir_needs_drop(module, value_ty);
  if (owns_key) {
    key = mir_b_clone(&fn->b, key, key_ty);
  }
  if (owns_value) {
    value = mir_b_clone(&fn->b, value, value_ty);
  }
  const MirValue key_slot = mir_b_slot(&fn->b, key_ty);
  const MirValue value_slot = mir_b_slot(&fn->b, value_ty);
  mir_b_store_or_put(&fn->b, key_slot, key, owns_key);
  mir_b_store_or_put(&fn->b, value_slot, value, owns_value);
  const MirValue add_args[5] = {map_slot, key_desc, value_desc, key_slot, value_slot};
  (void)fn_runtime_call(fn, fn_rt_name(fn, "msrt_map_add"), add_args, 5, MIR_VOID);
  list_loop_end(fn, loop);
  *out = fn_take(fn, map_slot, ret);
  return true;
}

MirValue fn_map_literal(LowerFn *fn, const MsExpr *expr) {
  MirTy ty = fn_type(fn, ms_facts_type(fn->facts, expr->id));
  const MirTyData *data = mir_ty_data(fn->cx->module, ty);
  if (fn->hint != MIR_VOID && (!mir_ty_is_map_or_set(fn->cx->module, ty) || data->nargs < 2)) {
    ty = fn->hint; /* the checker left the literal's type open: the parameter it fills gives it */
    data = mir_ty_data(fn->cx->module, ty);
  }
  if (!mir_ty_is_map_or_set(fn->cx->module, ty) || data->nargs < 2) {
    (void)fn_fail(fn, "a map literal is not typed as a map");
    return MIR_NONE;
  }
  const MirValue map = collection_slot(fn, ty);
  const MsName add = fn_rt_name(fn, "msrt_map_add");
  for (uint32_t at = 0; at < expr->u.map.len; at++) {
    const MirValue key = fn_operand_slot(fn, expr->u.map.ptr[at].key, false);
    const MirValue value = key == MIR_NONE ? MIR_NONE : fn_operand_slot(fn, expr->u.map.ptr[at].value, false);
    if (value == MIR_NONE) {
      return MIR_NONE;
    }
    const MirValue key_desc = mir_b_type_desc(&fn->b, data->args[0]);
    const MirValue value_desc = mir_b_type_desc(&fn->b, data->args[1]);
    const MirValue operands[5] = {map, key_desc, value_desc, key, value};
    (void)fn_runtime_call(fn, add, operands, 5, MIR_VOID);
  }
  return fn_take(fn, map, ty);
}
