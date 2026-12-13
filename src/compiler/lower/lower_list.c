/* compiler/lower/lower_list.c: lists, maps, arrays, SIMD vectors, interpolated text, panic formatting, and value operators. */
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/own/own.h"
#include "compiler/check/properties.h"

/* ---- shape display and panic formatting ---- */

static MirValue value_shown_as(LowerFn *fn, MirValue value, MirTy ty, const char *function, MirTy ret) {
  return fn_rt_cstr2(fn, function, fn_shape(fn, ty), mir_b_slot_with(&fn->b, ty, value, false), ret);
}
void fn_bench_sink(LowerFn *fn, MirValue value) { (void)value_shown_as(fn, value, fn_val_ty(fn, value), "msstd_bench_sink", MIR_VOID); }

MirValue fn_value_text(LowerFn *fn, MirValue value, MirTy ty) {
  static const char *const SCALAR_TEXT[MIR_BUILTIN_TYPES] = {
      [MIR_FLOAT] = "msrt_float_to_string", [MIR_FLOAT32] = "msrt_float32_to_string", [MIR_BOOL] = "msrt_bool_to_string",
      [MIR_UINT64] = "msrt_uint_to_string", [MIR_INT8] = "msrt_int_to_string", [MIR_INT16] = "msrt_int_to_string",
      [MIR_INT32] = "msrt_int_to_string", [MIR_UINT8] = "msrt_int_to_string", [MIR_UINT16] = "msrt_int_to_string", [MIR_UINT32] = "msrt_int_to_string",
  };
  const MirTyData *d = fn_ty_data(fn, ty);
  if (d->kind == MK_IFACE) return fn_emit1(fn, MOP_Call, value, (MirImm){.tag = MI_METHOD, .a = d->id, .b = fn->cx->module->ifaces.ptr[d->id].nmethods - 1}, MIR_STR);
  const char *scalar = ty < MIR_BUILTIN_TYPES ? SCALAR_TEXT[ty] : NULL;
  if (scalar != NULL) {
    const bool narrow = mir_is_narrow_int(ty);
    const MirValue op = (ty == MIR_FLOAT32 || narrow) ? fn_emit1(fn, MOP_Conv, value, mir_imm_none(), narrow ? MIR_INT : MIR_FLOAT) : value;
    return fn_rt_cstr1(fn, scalar, op, MIR_STR);
  }
  return value_shown_as(fn, value, ty, "msstd_value_text", MIR_STR);
}

bool fn_panic_with_repr(LowerFn *fn, const char *prefix, MirValue val, MirTy ty) {
  const MirValue text = value_shown_as(fn, val, ty, "msstd_test_repr", MIR_STR);
  const MirValue msg = text != MIR_NONE ? fn_rt_cstr2(fn, "msrt_string_concat", mir_b_str_cstr(&fn->b, prefix), text, MIR_STR) : MIR_NONE;
  if (msg == MIR_NONE) return false;
  (void)fn_rt_cstr1(fn, "msrt_panic", msg, MIR_VOID);
  fn_unwind_exit(fn);
  return true;
}
void fn_fault_missing_key(LowerFn *fn, MirValue key, MirTy key_ty) { (void)fn_panic_with_repr(fn, "map key not found: ", mir_b_load(&fn->b, key, key_ty), key_ty); }

/* ---- map/set method calls, literals, indexing, and builders ---- */

static uint32_t map_entry_ptr_fn(LowerFn *fn, MirTy map_ty) {
  Lower *cx = fn->cx;
  const MsTy src = lower_source_type(cx, map_ty);
  if (src == MS_TY_NONE || ms_ty_arg_count(&cx->program->types, src) != 2) return MIR_NONE;
  const MsDef *def = ms_defs_get(&cx->program->defs, ms_ty_row(&cx->program->types, src)->def);
  const uint32_t mod = cx->program->symbols.ptr[def->symbol].module;
  MsName name = MS_NAME_EMPTY;
  if (!ms_names_find(cx->program->names, ms_span_of_text("map_entry_ptr"), &name)) return MIR_NONE;
  for (MsSymbolId i = 1; i < cx->program->symbols.len; i++) {
    const MsSymbol *sym = &cx->program->symbols.ptr[i];
    if (sym->module == mod && sym->kind == MS_SYMBOL_FN && sym->name == name && sym->decl != NULL) {
      const LowerTarget target = lower_symbol_target(cx, i);
      return lower_instance(cx, &target, ms_ty_args(&cx->program->types, src), 2, NULL);
    }
  }
  return MIR_NONE;
}

static uint32_t map_or_set_add_fn(LowerFn *fn, MirTy ty) {
  const MsTy src = lower_source_type(fn->cx, ty);
  MsName add = MS_NAME_EMPTY;
  if (src == MS_TY_NONE || !ms_names_find(fn->cx->program->names, ms_span_of_text("add"), &add)) return MIR_NONE;
  return lower_operation_method(fn->cx, src, add, NULL, 0, MS_TY_NONE, false);
}

static MirValue map_value_ptr(LowerFn *fn, MirValue map, MirValue key, MirTy map_ty) {
  const uint32_t probe = map_entry_ptr_fn(fn, map_ty);
  if (probe == MIR_NONE) return fn_fail_val(fn, "map_entry_ptr helper was not found");
  const MirTypeDef *mdef = &fn->cx->module->type_defs.ptr[fn_ty_data(fn, map_ty)->id];
  const uint32_t slot_id = fn_ty_data(fn, mdef->map_slot1 - 1)->id;
  const MirValue opt_slot = mir_b_call2(&fn->b, probe, map, key);
  LowerPick pick = lower_pick_begin(&fn->b, mir_b_opt_is_some(&fn->b, opt_slot), MIR_PTR, MM_BORROW);
  lower_pick_else(&fn->b, &pick, mir_b_ptr_field(&fn->b, mir_b_opt_get(&fn->b, opt_slot, MIR_PTR), slot_id, 2));
  return lower_pick_end(&fn->b, &pick, mir_b_ptr_null(&fn->b));
}

static MirValue map_index(LowerFn *fn, MirValue map, const MsExpr *key_expr, MirTy ty, LowerWant want) {
  MirTy kty = MIR_NONE, vty = MIR_NONE;
  (void)mir_ty_is_map(fn->cx->module, ty, &kty, &vty);
  const MirValue key = fn_expr(fn, key_expr, LW_BORROW);
  if (key == MIR_NONE) return MIR_NONE;
  const MirValue addr = map_value_ptr(fn, map, key, ty);
  if (addr == MIR_NONE) return MIR_NONE;
  const MirBlock found = lower_branch_fail(&fn->b, mir_b_ptr_is_null(&fn->b, addr), true, false);
  (void)fn_panic_with_repr(fn, "map key not found: ", key, kty);
  mir_b_switch_to(&fn->b, found);
  const MirValue val = mir_b_load(&fn->b, addr, vty);
  return want == LW_MOVE && fn_drops(fn, vty) ? fn_implicit_clone(fn, val, true) : val;
}

MirValue fn_entry_address(LowerFn *fn, MirValue container, const MsExpr *key_expr, MirTy *entry_ty) {
  const MirTy ty = fn_val_ty(fn, container);
  MirTy kty = MIR_NONE, vty = MIR_NONE;
  if (mir_ty_is_map(fn->cx->module, ty, &kty, &vty)) {
    const MirValue key = fn_expr(fn, key_expr, LW_BORROW);
    if (key == MIR_NONE) return MIR_NONE;
    const MirValue addr = map_value_ptr(fn, container, key, ty);
    if (addr != MIR_NONE) *entry_ty = vty;
    return addr;
  }
  MirTy seq_elem = MIR_NONE;
  if (!mir_ty_is_list(fn->cx->module, ty, &seq_elem)) return fn_fail_val(fn, "only a list or a map can be probed");
  const MirValue at = fn_expr(fn, key_expr, LW_BORROW);
  if (at == MIR_NONE) return MIR_NONE;
  LowerPick pick = lower_pick_begin(&fn->b, mir_b_icmp(&fn->b, MCC_ULT, at, fn_seq_len(fn, container)), MIR_PTR, MM_BORROW);
  lower_pick_else(&fn->b, &pick, fn_seq_addr(fn, container, at, seq_elem));
  *entry_ty = seq_elem;
  return lower_pick_end(&fn->b, &pick, mir_b_ptr_null(&fn->b));
}

bool fn_native_address(LowerFn *fn, MsSpan op, MirValue container, MirValue key, MirValue *addr) {
  const MirTy ty = fn_val_ty(fn, container);
  MirTy kty = MIR_NONE, vty = MIR_NONE;
  if (!ms_span_is_text(op, "get") || !mir_ty_is_map(fn->cx->module, ty, &kty, &vty)) return false;
  const MirValue kv = fn_val_ty(fn, key) == MIR_PTR && kty != MIR_PTR ? mir_b_load(&fn->b, key, kty) : key;
  return (*addr = map_value_ptr(fn, container, kv, ty)) != MIR_NONE;
}

MirValue fn_map_get_view(LowerFn *fn, const MsExpr *call) {
  return ms_check_holds_resource(fn->cx->program, ms_facts_type(fn->facts, call->id)) ? fn_map_entry_view(fn, call) : MIR_NONE;
}

MirValue fn_map_entry_view(LowerFn *fn, const MsExpr *call) {
  if (ms_own_native_get(fn->cx->program, fn->facts, call) != MS_NATIVE_GET_MAP) return MIR_NONE;
  const MsTy mty = ms_facts_type(fn->facts, call->u.call.callee->u.member.left->id);
  const MirTy ans_ty = fn_node_ty(fn, call->id);
  const MirTy stored = mty == MS_TY_NONE || ms_ty_arg_count(&fn->cx->program->types, mty) != 2 ? MIR_VOID : fn_type(fn, ms_ty_args(&fn->cx->program->types, mty)[1]);
  const bool wraps = stored != MIR_VOID && fn_ty_data(fn, ans_ty)->elem == stored;
  if (!wraps && ans_ty != stored) return MIR_NONE;
  const MirValue map = fn_expr(fn, call->u.call.callee->u.member.left, LW_BORROW);
  MirTy entry_ty = MIR_VOID;
  const MirValue addr = map == MIR_NONE ? MIR_NONE : fn_entry_address(fn, map, call->u.call.args.ptr[0].value, &entry_ty);
  if (addr == MIR_NONE) return MIR_NONE;
  LowerPick pick = lower_pick_begin(&fn->b, mir_b_ptr_is_null(&fn->b, addr), ans_ty, MM_BORROW);
  lower_pick_else(&fn->b, &pick, mir_b_opt_none(&fn->b, ans_ty));
  const MirValue entry = mir_b_load(&fn->b, addr, entry_ty);
  return lower_pick_end(&fn->b, &pick, wraps ? mir_b_opt_view(&fn->b, entry, ans_ty) : entry);
}

MirValue fn_build_list_new(LowerFn *fn, MirTy list_ty, MirTy elem, MirValue cap) {
  const MirTyData *d = fn_ty_data(fn, list_ty);
  const MirTy buf_ty = fn->cx->module->type_defs.ptr[d->id].fields[0].ty;
  const MirTyData *bd = fn_ty_data(fn, buf_ty);
  const MirTypeDef *bdef = &fn->cx->module->type_defs.ptr[bd->id];
  const MirTy ptr_opt = bdef->fields[0].ty, u64_ty = bdef->fields[1].ty;
  const MirValue zero_u = mir_b_emit0(&fn->b, MOP_Const, mir_imm_int(0), u64_ty);
  MirValue buf = MIR_NONE;
  if (cap == MIR_NONE) {
    const MirValue z[3] = {mir_b_opt_none(&fn->b, ptr_opt), zero_u, zero_u};
    buf = fn_emit(fn, MOP_TypeNew, z, 3, mir_imm_type(bd->id), buf_ty);
  } else {
    MirLayouts l; mir_layouts_init(&l, fn->cx->module); const uint32_t sz = mir_type_mem(&l, elem).size; mir_layouts_free(&l);
    const MirValue nonzero = mir_b_icmp(&fn->b, MCC_NE, cap, mir_b_iconst(&fn->b, 0));
    LowerPick pick = lower_pick_begin(&fn->b, nonzero, ptr_opt, MM_BORROW);
    const MirValue bytes = mir_b_binop(&fn->b, MOP_IMul, cap, mir_b_iconst(&fn->b, (int64_t)(sz > 0 ? sz : 1)));
    const MirValue raw = fn_rt_cstr1(fn, "msrt_alloc", bytes, MIR_PTR);
    lower_pick_else(&fn->b, &pick, mir_b_opt_some(&fn->b, raw, ptr_opt));
    const MirValue ptr = lower_pick_end(&fn->b, &pick, mir_b_opt_none(&fn->b, ptr_opt));
    const MirValue cap_u = mir_b_emit1(&fn->b, MOP_Conv, cap, mir_imm_none(), u64_ty);
    const MirValue fields[3] = {ptr, zero_u, cap_u};
    buf = fn_emit(fn, MOP_TypeNew, fields, 3, mir_imm_type(bd->id), buf_ty);
  }
  const MirValue res = fn_emit1(fn, MOP_TypeNew, buf, mir_imm_type(d->id), list_ty);
  fn_own_result(fn, res);
  return res;
}

MirValue fn_build_list_lit(LowerFn *fn, MirTy list_ty, MirTy elem, const MirValue *items, uint32_t count) {
  if (count == 0) return fn_build_list_new(fn, list_ty, elem, MIR_NONE);
  const MirTyData *d = fn_ty_data(fn, list_ty);
  const MirTy buf_ty = fn->cx->module->type_defs.ptr[d->id].fields[0].ty;
  const MirTyData *bd = fn_ty_data(fn, buf_ty);
  const MirTypeDef *bdef = &fn->cx->module->type_defs.ptr[bd->id];
  const MirTy ptr_opt = bdef->fields[0].ty, u64_ty = bdef->fields[1].ty;
  MirLayouts l; mir_layouts_init(&l, fn->cx->module); const uint32_t sz = mir_type_mem(&l, elem).size; mir_layouts_free(&l);
  const uint32_t stride = sz > 0 ? sz : 1;
  const MirValue raw = fn_rt_cstr1(fn, "msrt_alloc", mir_b_iconst(&fn->b, (int64_t)count * (int64_t)stride), MIR_PTR);
  const bool drops = fn_drops(fn, elem);
  for (uint32_t i = 0; i < count; i++) {
    const MirValue slot = i == 0 ? raw : fn_emit2(fn, MOP_PtrAdd, raw, mir_b_iconst(&fn->b, (int64_t)i * (int64_t)sz), mir_imm_none(), MIR_PTR);
    mir_b_store_or_put(&fn->b, slot, items[i], drops);
  }
  const MirValue n_u = mir_b_emit0(&fn->b, MOP_Const, mir_imm_int((int64_t)count), u64_ty);
  const MirValue fields[3] = {mir_b_opt_some(&fn->b, raw, ptr_opt), n_u, n_u};
  const MirValue buf = fn_emit(fn, MOP_TypeNew, fields, 3, mir_imm_type(bd->id), buf_ty);
  const MirValue res = fn_emit1(fn, MOP_TypeNew, buf, mir_imm_type(d->id), list_ty);
  fn_own_result(fn, res);
  return res;
}

MirValue fn_list(LowerFn *fn, const MsExpr *expr) {
  const MsTy cty = ms_facts_type(fn->facts, expr->id); MsTy c_elem = MS_TY_NONE;
  if (fn_c_array_info(fn, cty, NULL, &c_elem)) return fn_c_array_lit(fn, expr, fn_type(fn, cty), fn_type(fn, c_elem));
  MirTy lty = fn_type(fn, cty), elem = MIR_NONE;
  if (!mir_ty_is_list(fn->cx->module, lty, &elem) && fn->hint != MIR_VOID && mir_ty_is_list(fn->cx->module, fn->hint, &elem)) lty = fn->hint;
  if (!mir_ty_is_list(fn->cx->module, lty, &elem)) return fn_fail_val(fn, "a list literal is not typed as a list");
  const uint32_t n = expr->u.list.len;
  if (n == 0) return fn_build_list_new(fn, lty, elem, MIR_NONE);
  MirValue *items = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, n);
  for (uint32_t i = 0; i < n; i++) {
    items[i] = fn_expr(fn, expr->u.list.ptr[i], LW_MOVE);
    if (items[i] == MIR_NONE) return MIR_NONE;
    if (fn_drops(fn, elem) && !fn_fresh_owner(fn, items[i])) items[i] = fn_implicit_clone(fn, items[i], false);
  }
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  return fn_build_list_lit(fn, lty, elem, items, n);
}

MirValue fn_index(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  MsExpr *left = NULL, *index = NULL;
  if (!ms_expr_index(expr, &left, &index)) return fn_fail_val(fn, "this bracket is not an index");
  if (fn_is_c_place(fn, expr)) { mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos)); return fn_c_place_read(fn, expr); }
  const MirValue read = fn_expr(fn, left, LW_BORROW);
  if (read == MIR_NONE) return MIR_NONE;
  const MirValue list = fn_closing_indexed(fn, expr, read);
  const MirTy cont = fn_val_ty(fn, list); const MirTyData *d = fn_ty_data(fn, cont);
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  if (mir_ty_is_map(fn->cx->module, cont, NULL, NULL)) return map_index(fn, list, index, cont, want);
  const MirValue at = fn_expr(fn, index, LW_BORROW);
  if (at == MIR_NONE) return MIR_NONE;
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  uint32_t c_len = 0; MsTy c_elem = MS_TY_NONE;
  if (fn_c_array_info(fn, ms_facts_type(fn->facts, left->id), &c_len, &c_elem)) {
    const MirValue item = fn_c_array_get(fn, list, at, cont, c_len, fn_type(fn, c_elem));
    return want == LW_MOVE && item != MIR_NONE && fn_val_drops(fn, item) ? fn_implicit_clone(fn, item, true) : item;
  }
  if (fn_is_c_memory(fn, fn_read_type(fn, left))) return fn_c_memory_get(fn, list, at, fn_type(fn, ms_ty_args(&fn->cx->program->types, fn_read_type(fn, left))[0]));
  MirTy seq_elem = MIR_NONE;
  const bool is_bytes = d->kind == MK_TYPE && fn->cx->module->type_defs.ptr[d->id].bytes;
  if (is_bytes || mir_ty_is_list(fn->cx->module, cont, &seq_elem)) {
    const MirTy ety = is_bytes ? MIR_UINT8 : seq_elem;
    const MirTypeDef *ldef = &fn->cx->module->type_defs.ptr[d->id];
    const MirValue buf = mir_b_type_get(&fn->b, list, d->id, 0, ldef->fields[0].ty);
    const MirTyData *bd = fn_ty_data(fn, fn_val_ty(fn, buf));
    const MirTypeDef *bdef = &fn->cx->module->type_defs.ptr[bd->id];
    const MirValue base = mir_b_type_get(&fn->b, buf, bd->id, 0, bdef->fields[0].ty);
    const MirValue len = mir_b_type_get(&fn->b, buf, bd->id, 1, bdef->fields[1].ty);
    const MirValue slot = fn_buf_checked_slot(fn, base, len, at, ety);
    const MirValue item = mir_b_load(&fn->b, slot, ety);
    return want == LW_MOVE && fn_drops(fn, ety) ? fn_implicit_clone(fn, item, true) : item;
  }
  const MsTy owner = fn_subst(fn, fn_read_type(fn, left));
  MirValue elem = MIR_NONE;
  if (d->kind == MK_IFACE) {
    const MirIfaceDef *iface = &fn->cx->module->ifaces.ptr[d->id];
    uint32_t at_idx = UINT32_MAX;
    for (uint32_t i = 0; i < iface->nmethods; i++) {
      if (ms_span_is_text(ms_names_span(&fn->cx->module->names, iface->methods[i].name), "at")) at_idx = i;
    }
    if (at_idx == UINT32_MAX) return fn_fail_val(fn, "interface does not have an `at` method");
    elem = fn_emit2(fn, MOP_Call, list, at, (MirImm){.tag = MI_METHOD, .a = d->id, .b = at_idx}, iface->methods[at_idx].ret);
  } else {
    const uint32_t at_fn = lower_named_method(fn->cx, owner, MS_HOOK_AT);
    if (at_fn == MIR_NONE) return fn_fail_val(fn, "only a list, bytes, map, or Indexed[K, V] type can be indexed");
    const MirTy key_ty = fn->cx->module->funcs.ptr[at_fn].params[1].ty;
    const MirValue key_arg = (fn_val_ty(fn, at) == MIR_INT && key_ty == MIR_UINT64)
                                 ? mir_b_emit1(&fn->b, MOP_Conv, at, mir_imm_none(), MIR_UINT64)
                                 : at;
    elem = mir_b_call(&fn->b, at_fn, (const MirValue[]){list, key_arg}, 2);
  }
  if (elem == MIR_NONE) return MIR_NONE;
  fn_unwind_site(fn, elem);
  if (fn_is_borrowed_view(fn, elem)) {
    return want == LW_MOVE && fn_val_drops(fn, elem) ? fn_implicit_clone(fn, elem, true) : elem;
  }
  if (fn_val_drops(fn, elem)) fn_own_result(fn, elem);
  return elem;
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
  mir_b_br(&fn->b, head, &zero, 1); mir_b_switch_to(&fn->b, head);
  mir_b_cond(&fn->b, mir_b_icmp(&fn->b, MCC_LT, index, fn_seq_len(fn, list)), body, exit);
  mir_b_seal_block(&fn->b, exit); mir_b_enter(&fn->b, body);
  return (ListLoop){head, exit, index};
}
static void list_loop_end(LowerFn *fn, ListLoop loop) {
  const MirValue stepped = mir_b_binop(&fn->b, MOP_IAdd, loop.index, mir_b_iconst(&fn->b, 1));
  mir_b_br(&fn->b, loop.head, &stepped, 1); mir_b_seal_block(&fn->b, loop.head); mir_b_switch_to(&fn->b, loop.exit);
}

MirValue fn_set_from_list(LowerFn *fn, MirValue values, MirTy ty) {
  MirTy elem = MIR_NONE, set_key = MIR_NONE;
  if (!mir_ty_is_list(fn->cx->module, fn_val_ty(fn, values), &elem) || !mir_ty_is_set(fn->cx->module, ty, &set_key) || set_key != elem)
    return fn_fail_val(fn, "a set is built from a list of its elements");
  const uint32_t add_fn = map_or_set_add_fn(fn, ty);
  if (add_fn == MIR_NONE) return fn_fail_val(fn, "Set.add was not found");
  const MirValue slot = collection_slot(fn, ty);
  const ListLoop loop = list_loop_begin(fn, values);
  MirValue item = mir_b_load(&fn->b, fn_seq_addr(fn, values, loop.index, elem), elem);
  if (fn_drops(fn, elem)) item = mir_b_clone(&fn->b, item, elem);
  (void)mir_b_call2(&fn->b, add_fn, slot, item);
  list_loop_end(fn, loop);
  return fn_take(fn, slot, ty);
}

bool fn_map_from_entries(LowerFn *fn, const MirValue *args, MirTy ret, MirValue *out) {
  MirTy elem = MIR_NONE, kty = MIR_NONE, vty = MIR_NONE;
  const MirTyData *ed = mir_ty_is_list(fn->cx->module, fn_val_ty(fn, args[0]), &elem) ? fn_ty_data(fn, elem) : NULL;
  if (ed == NULL || ed->kind != MK_TYPE || !mir_ty_is_map(fn->cx->module, ret, &kty, &vty)) return false;
  const uint32_t add_fn = map_or_set_add_fn(fn, ret);
  if (add_fn == MIR_NONE) return false;
  const MirValue mslot = collection_slot(fn, ret);
  const ListLoop loop = list_loop_begin(fn, args[0]);
  const MirValue entry = mir_b_load(&fn->b, fn_seq_addr(fn, args[0], loop.index, elem), elem);
  MirValue key = mir_b_type_get(&fn->b, entry, ed->id, 0, kty), val = mir_b_type_get(&fn->b, entry, ed->id, 1, vty);
  if (fn_drops(fn, kty)) key = mir_b_clone(&fn->b, key, kty);
  if (fn_drops(fn, vty)) val = mir_b_clone(&fn->b, val, vty);
  (void)mir_b_call(&fn->b, add_fn, (const MirValue[]){mslot, key, val}, 3);
  list_loop_end(fn, loop);
  return (*out = fn_take(fn, mslot, ret)), true;
}

static MirValue map_lit_arg(LowerFn *fn, const MsExpr *expr, MirTy ty) {
  MirValue v = fn_expr(fn, expr, LW_MOVE);
  if (v == MIR_NONE) return MIR_NONE;
  if (fn_drops(fn, ty)) {
    if (fn_fresh_owner(fn, v)) mir_b_disown(&fn->b, v);
    else v = fn_implicit_clone(fn, v, false);
  }
  return v;
}

MirValue fn_map_literal(LowerFn *fn, const MsExpr *expr) {
  MirTy ty = fn_type(fn, ms_facts_type(fn->facts, expr->id));
  MirTy kty = MIR_NONE, vty = MIR_NONE;
  if (fn->hint != MIR_VOID && !mir_ty_is_map(fn->cx->module, ty, &kty, &vty)) ty = fn->hint;
  if (!mir_ty_is_map(fn->cx->module, ty, &kty, &vty)) return fn_fail_val(fn, "a map literal is not typed as a map");
  const uint32_t add_fn = map_or_set_add_fn(fn, ty);
  if (add_fn == MIR_NONE) return fn_fail_val(fn, "Map.add was not found");
  const MirValue map = collection_slot(fn, ty);
  for (uint32_t i = 0; i < expr->u.map.len; i++) {
    const MirValue key = map_lit_arg(fn, expr->u.map.ptr[i].key, kty);
    const MirValue val = key == MIR_NONE ? MIR_NONE : map_lit_arg(fn, expr->u.map.ptr[i].value, vty);
    if (val == MIR_NONE) return MIR_NONE;
    (void)mir_b_call(&fn->b, add_fn, (const MirValue[]){map, key, val}, 3);
  }
  return fn_take(fn, map, ty);
}

/* ---- array equality and hashing ---- */

MirValue fn_array_equal(LowerFn *fn, MirValue left, MirValue right, MirTy array) {
  MirBuilder *b = &fn->b; const MirTyData *d = fn_ty_data(fn, array);
  const MirBlock head = mir_b_new_block(b), body = mir_b_new_block(b), step = mir_b_new_block(b), yes = mir_b_new_block(b), no = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue idx = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW), res = mir_b_add_block_param(b, done, MIR_BOOL, MM_BORROW), z = mir_b_iconst(b, 0);
  mir_b_br(b, head, &z, 1); mir_b_switch_to(b, head);
  mir_b_cond(b, mir_b_icmp(b, MCC_LT, idx, mir_b_iconst(b, d->id)), body, yes);
  mir_b_seal_block(b, yes); mir_b_enter(b, body);
  mir_b_cond_seal(b, fn_compare_values(fn, MS_B_EQ, mir_b_array_get(b, left, idx, d->elem), mir_b_array_get(b, right, idx, d->elem)), step, no);
  mir_b_switch_to(b, step);
  const MirValue next = mir_b_binop(b, MOP_IAdd, idx, mir_b_iconst(b, 1));
  mir_b_br(b, head, &next, 1); mir_b_seal_block(b, head);
  mir_b_switch_to(b, yes); const MirValue t = mir_b_bconst(b, true); mir_b_br(b, done, &t, 1);
  mir_b_switch_to(b, no); const MirValue f = mir_b_bconst(b, false); mir_b_br(b, done, &f, 1);
  mir_b_enter(b, done);
  return res;
}

MirValue fn_array_hash(LowerFn *fn, MirValue value, MirTy array, MirValue (*element)(LowerFn *, MirValue), MirValue (*combine)(LowerFn *, MirValue, MirValue)) {
  MirBuilder *b = &fn->b; const MirTyData *d = fn_ty_data(fn, array);
  const MirBlock head = mir_b_new_block(b), body = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue idx = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW), acc = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const MirValue start[2] = {mir_b_iconst(b, 0), mir_b_iconst(b, 1)};
  mir_b_br(b, head, start, 2); mir_b_switch_to(b, head);
  mir_b_cond(b, mir_b_icmp(b, MCC_LT, idx, mir_b_iconst(b, d->id)), body, done);
  mir_b_seal_block(b, done); mir_b_enter(b, body);
  const MirValue next[2] = {mir_b_binop(b, MOP_IAdd, idx, mir_b_iconst(b, 1)), combine(fn, acc, element(fn, mir_b_array_get(b, value, idx, d->elem)))};
  mir_b_br(b, head, next, 2); mir_b_seal_block(b, head); mir_b_switch_to(b, done);
  return acc;
}

/* ---- interpolated text ---- */

enum { TEXT_MAX_PIECES = 16 };
typedef struct TextPiece { MirValue value; MirTy ty; bool is_int, borrowed; } TextPiece;

static MirValue call_join(LowerFn *fn, const char *name_text, const MirTy *params, uint32_t nparams, const MirValue *args, MirRole role) {
  MirParam *wanted = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t i = 0; i < nparams; i++) wanted[i] = (MirParam){params[i], (uint8_t)MM_BORROW};
  const MirExtern def = {.name = fn_rt_name(fn, name_text), .params = wanted, .nparams = nparams, .ret = MIR_STR, .fresh = true, .leaf = true, .role = (uint8_t)role};
  const MirValue res = mir_b_call_rt(&fn->b, mir_extern_intern(fn->cx->module, &def), args, nparams);
  fn_own_result(fn, res);
  return res;
}
MirValue fn_string_concat(LowerFn *fn, MirValue left, MirValue right) {
  return call_join(fn, "msrt_string_concat", (const MirTy[2]){MIR_STR, MIR_STR}, 2, (const MirValue[2]){left, right}, MR_STRING_CONCAT);
}
static bool piece_of(LowerFn *fn, const MsTextPart *part, TextPiece *out) {
  if (part->expr == NULL) { *out = (TextPiece){mir_b_str_lit(&fn->b, part->lit), MIR_STR, false, false}; return true; }
  const MirValue val = fn_expr(fn, part->expr, LW_BORROW);
  if (val == MIR_NONE) return false;
  const MirTy ty = fn_val_ty(fn, val);
  if (ty == MIR_INT || ty == MIR_UINT64 || ty == MIR_STR) { *out = (TextPiece){val, ty, ty != MIR_STR, ty == MIR_STR}; return true; }
  const uint32_t own = lower_named_method(fn->cx, fn_node_checked(fn, part->expr->id), MS_HOOK_TO_STRING);
  MirValue text = MIR_NONE;
  if (own != MIR_NONE && fn->cx->module->funcs.ptr[own].ret == MIR_STR) { text = mir_b_call1(&fn->b, own, val); fn_own_result(fn, text); }
  else text = fn_value_text(fn, val, ty);
  *out = (TextPiece){text, MIR_STR, false, false};
  return text != MIR_NONE;
}
static MirValue lower_text_pieces(LowerFn *fn, const MsExpr *expr, MirValue prefix) {
  const uint32_t count = expr->u.text.len, has_pre = prefix != MIR_NONE ? 1u : 0u;
  if (count == 0 && !has_pre) return mir_b_str_cstr(&fn->b, "");
  TextPiece *pieces = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, TextPiece, (size_t)count + has_pre);
  if (has_pre) pieces[0] = (TextPiece){prefix, MIR_STR, false, true};
  for (uint32_t i = 0; i < count; i++) if (!piece_of(fn, &expr->u.text.ptr[i], &pieces[i + has_pre])) return MIR_NONE;
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const uint32_t total = count + has_pre;
  if (total == 1 && pieces[0].is_int) return call_join(fn, pieces[0].ty == MIR_UINT64 ? "msrt_uint_to_string" : "msrt_int_to_string", &pieces[0].ty, 1, &pieces[0].value, MR_NONE);
  if (total == 1) return pieces[0].borrowed ? fn_clone(fn, pieces[0].value, MIR_STR) : pieces[0].value;
  MirTy pbuf[TEXT_MAX_PIECES], *wide = total <= TEXT_MAX_PIECES ? pbuf : MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirTy, total);
  MirValue abuf[TEXT_MAX_PIECES], *vals = total <= TEXT_MAX_PIECES ? abuf : MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, total);
  bool ints = false;
  for (uint32_t i = 0; i < total; i++) { ints = ints || pieces[i].is_int; vals[i] = pieces[i].value; wide[i] = pieces[i].ty; }
  return total == 2 && !ints ? call_join(fn, "msrt_string_concat", wide, 2, vals, MR_STRING_CONCAT) : call_join(fn, "msrt_string_join", wide, total, vals, MR_STRING_JOIN);
}
MirValue fn_text(LowerFn *fn, const MsExpr *expr) { return lower_text_pieces(fn, expr, MIR_NONE); }
MirValue fn_text_append(LowerFn *fn, MirValue prefix, const MsExpr *expr) { return lower_text_pieces(fn, expr, prefix); }

/* ---- value operations & object operators ---- */

MirValue fn_value_operation(LowerFn *fn, MsSpan op, const MirValue *args, uint32_t nargs, MirTy ret) {
  if (nargs == 0 || nargs > 4) return MIR_NONE;
  if (nargs == 2 && ret == MIR_BOOL && ms_span_is_text(op, "equals")) return fn_compare_values(fn, MS_B_EQ, args[0], args[1]);
  const MirTy recv = fn_val_ty(fn, args[0]);
  if (nargs == 1 && ms_span_is_text(op, "to_string")) {
    if (fn_ty_data(fn, recv)->kind == MK_IFACE) return fn_value_text(fn, args[0], recv);
    if (recv == MIR_STR) return fn_clone(fn, args[0], MIR_STR);
  }
  if (nargs == 1 && ms_span_is_text(op, "hash")) {
    const MirValue slots[2] = {mir_b_type_desc(&fn->b, recv), mir_b_slot_with(&fn->b, recv, args[0], false)};
    return fn_runtime_call(fn, lower_fmt_name(fn->cx, "msrt_slot_hash"), slots, 2, ret);
  }
  if (!ms_span_is_text(op, "text") && !ms_span_is_text(op, "to_string")) return MIR_NONE;
  const MsName name = lower_fmt_name(fn->cx, "msstd_value_%.*s", (int)op.len, (const char *)op.ptr);
  if (!fn_shape_native(ms_names_span(&fn->cx->module->names, name))) return MIR_NONE;
  MirValue ops[5] = {fn_shape(fn, recv)};
  for (uint32_t i = 0; i < nargs; i++) ops[i + 1] = mir_b_slot_with(&fn->b, recv, args[i], false);
  return fn_runtime_call(fn, name, ops, nargs + 1, ret);
}

typedef struct { bool external; MsName name; MsSymbolId symbol; } ObjectTarget;
static bool object_function_target(const LowerFn *fn, MsName name, ObjectTarget *out) {
  const MsSpan w = ms_names_span(&fn->cx->module->names, name);
  if (fn_shape_native(w)) { *out = (ObjectTarget){true, name, 0}; return true; }
  const MsSymbol *sym = lower_find_std_fn(fn->cx, w, false);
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
  const MirTyData *d = fn_ty_data(fn, type);
  if (d->kind == MK_OBJ && d->obj_class == MIR_OBJ_VALUE) { *name = d->name; return true; }
  if (d->kind == MK_TYPE && fn->cx->module->type_defs.ptr[d->id].native) { *name = fn->cx->module->type_defs.ptr[d->id].name; return true; }
  return false;
}
static MsName object_fn_name(LowerFn *fn, MsName type, const char *word) {
  return lower_rt_type_op_name(fn->cx, "msstd_", ms_names_span(&fn->cx->module->names, type), ms_span_of_text(word));
}
bool fn_object_negate(LowerFn *fn, MirValue operand, MirValue *out) {
  MsName type = MS_NAME_EMPTY; ObjectTarget t; const MirTy ty = fn_val_ty(fn, operand);
  if (!value_type_name(fn, ty, &type) || !object_function_target(fn, object_fn_name(fn, type, "negate"), &t)) return false;
  return (*out = call_object_target(fn, &t, &operand, 1, ty)), true;
}
bool fn_object_binary(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirValue *out) {
  typedef struct { const char *word, *fallback; MirCc cc; bool cmp; } ObjectOp;
  static const ObjectOp OPS[] = {
      [MS_B_ADD] = {"add", NULL, MCC_EQ, false}, [MS_B_SUB] = {"subtract", NULL, MCC_EQ, false}, [MS_B_MUL] = {"multiply", NULL, MCC_EQ, false},
      [MS_B_DIV] = {"quotient", "divide", MCC_EQ, false}, [MS_B_REM] = {"modulo", "remainder", MCC_EQ, false},
      [MS_B_EQ] = {"equal", "compare", MCC_EQ, false}, [MS_B_NE] = {"equal", "compare", MCC_NE, false},
      [MS_B_LT] = {"compare", NULL, MCC_LT, true}, [MS_B_GT] = {"compare", NULL, MCC_GT, true}, [MS_B_LE] = {"compare", NULL, MCC_LE, true}, [MS_B_GE] = {"compare", NULL, MCC_GE, true},
  };
  MsName type = MS_NAME_EMPTY; ObjectTarget t;
  if (!value_type_name(fn, fn_val_ty(fn, left), &type) || (size_t)op >= MS_COUNT_OF(OPS) || OPS[op].word == NULL) return false;
  ObjectOp info = OPS[op];
  if (!object_function_target(fn, object_fn_name(fn, type, info.word), &t)) {
    if (info.fallback == NULL || !object_function_target(fn, object_fn_name(fn, type, info.fallback), &t)) return false;
    if (op == MS_B_EQ || op == MS_B_NE) info.cmp = true;
  }
  const MirTy ret = info.cmp ? MIR_INT : (op == MS_B_EQ || op == MS_B_NE) ? MIR_BOOL : fn_val_ty(fn, left);
  const MirValue res = call_object_target(fn, &t, (const MirValue[2]){left, right}, 2, ret);
  *out = res == MIR_NONE ? MIR_NONE : info.cmp ? mir_b_icmp(&fn->b, info.cc, res, mir_b_iconst(&fn->b, 0))
       : op == MS_B_NE ? mir_b_icmp(&fn->b, MCC_EQ, res, mir_b_bconst(&fn->b, false)) : res;
  return true;
}

/* ---- Simd[T, N] vector operations ---- */

static MirTyKind lane_kind(const LowerFn *fn, MirTy vec) { return (MirTyKind)fn_ty_data(fn, fn_ty_data(fn, vec)->elem)->kind; }
static bool lane_is_float(MirTyKind k) { return k == MK_FLOAT || k == MK_FLOAT32; }
static bool lane_is_unsigned(MirTyKind k) { return k == MK_UINT8 || k == MK_UINT16 || k == MK_UINT32 || k == MK_UINT64; }
static MirTy mask_type(LowerFn *fn, MirTy vec) { return mir_ty_vec(fn->cx->module, MIR_BOOL, fn_ty_data(fn, vec)->id); }
static MirValue splat_const(LowerFn *fn, MirTy vec, int64_t bits) {
  const MirTy elem = fn_ty_data(fn, vec)->elem;
  const MirValue lane = elem == MIR_BOOL ? mir_b_bconst(&fn->b, bits != 0) : fn_emit0(fn, MOP_Const, mir_imm_int(bits), elem);
  return mir_b_emit1(&fn->b, MOP_VecSplat, lane, mir_imm_none(), vec);
}
static MirValue vec_bin(LowerFn *fn, MirVBin k, MirValue a, MirValue b) { return mir_b_emit2(&fn->b, MOP_VecBin, a, b, mir_imm_kind((uint32_t)k), fn_val_ty(fn, a)); }
static MirValue vec_cmp(LowerFn *fn, MirCc cc, MirValue a, MirValue b) { return mir_b_emit2(&fn->b, MOP_VecCmp, a, b, mir_imm_cc(cc), mask_type(fn, fn_val_ty(fn, a))); }
static MirValue vec_shuf(LowerFn *fn, MirVShuf k, int64_t amt, MirValue a, MirValue b) {
  MirImm imm = mir_imm_kind((uint32_t)k); imm.i = amt;
  return mir_b_emit2(&fn->b, MOP_VecShuffle, a, b, imm, fn_val_ty(fn, a));
}
static MirValue vec_truth(LowerFn *fn, MirValue v, MirVRed k) {
  const MirTy ty = fn_val_ty(fn, v);
  const MirValue mask = lane_kind(fn, ty) == MK_BOOL ? v : vec_cmp(fn, MCC_NE, v, splat_const(fn, ty, 0));
  return mir_b_emit1(&fn->b, MOP_VecReduce, mask, mir_imm_kind((uint32_t)k), k == MVR_MASK ? MIR_INT : MIR_BOOL);
}
static MirValue vec_shift(LowerFn *fn, MirValue v, MirValue count, bool left) {
  const MirTy vec = fn_val_ty(fn, v), elem = fn_ty_data(fn, vec)->elem;
  const MirTyKind k = lane_kind(fn, vec);
  const int64_t last = (k == MK_INT8 || k == MK_UINT8 ? 8 : k == MK_INT16 || k == MK_UINT16 ? 16 : k == MK_INT32 || k == MK_UINT32 ? 32 : 64) - 1;
  const MirBlock ok = lower_branch_fail(&fn->b, mir_b_icmp(&fn->b, MCC_LT, count, mir_b_iconst(&fn->b, 0)), true, true);
  if (!fn_panic_with_repr(fn, "shift count must not be negative, found ", count, MIR_INT)) return MIR_NONE;
  mir_b_switch_to(&fn->b, ok);
  const MirValue past = mir_b_icmp(&fn->b, MCC_GT, count, mir_b_iconst(&fn->b, last));
  MirValue amt = mir_b_select(&fn->b, past, mir_b_iconst(&fn->b, last), count);
  if (elem != MIR_INT) amt = mir_b_emit1(&fn->b, MOP_Conv, amt, mir_imm_none(), elem);
  const MirVBin op = left ? MVB_SHL : lane_is_unsigned(k) ? MVB_LSHR : MVB_ASHR;
  const MirValue shifted = vec_bin(fn, op, v, mir_b_emit1(&fn->b, MOP_VecSplat, amt, mir_imm_none(), vec));
  if (op == MVB_ASHR) return shifted;
  return mir_b_emit3(&fn->b, MOP_VecSelect, mir_b_emit1(&fn->b, MOP_VecSplat, past, mir_imm_none(), mask_type(fn, vec)), splat_const(fn, vec, 0), shifted, mir_imm_none(), vec);
}
static MirValue vec_rotate(LowerFn *fn, MirValue v, MirValue count) {
  const MirTy vec = fn_val_ty(fn, v); const int64_t lanes = (int64_t)fn_ty_data(fn, vec)->id;
  const MirInst *def = mir_b_def_inst(&fn->b, count, NULL);
  if (def != NULL && def->op == MOP_Const && def->imm.tag == MI_INT) return vec_shuf(fn, MVS_ROT, def->imm.i & (lanes - 1), v, v);
  const MirValue low = mir_b_binop(&fn->b, MOP_And, count, mir_b_iconst(&fn->b, lanes - 1));
  MirValue res = v;
  for (int64_t k = 1; k < lanes; k++) {
    const MirValue here = mir_b_emit1(&fn->b, MOP_VecSplat, mir_b_icmp(&fn->b, MCC_EQ, low, mir_b_iconst(&fn->b, k)), mir_imm_none(), mask_type(fn, vec));
    res = mir_b_emit3(&fn->b, MOP_VecSelect, here, vec_shuf(fn, MVS_ROT, k, v, v), res, mir_imm_none(), vec);
  }
  return res;
}

bool fn_simd_method(LowerFn *fn, MsSpan op, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  static const struct { const char *name; int kind, cc; } OPS[] = {
      {"add", MVB_ADD, -1}, {"subtract", MVB_SUB, -1}, {"multiply", MVB_MUL, -1}, {"divide", MVB_DIV, -1},
      {"bit_and", MVB_AND, -1}, {"bit_or", MVB_OR, -1}, {"bit_xor", MVB_XOR, -1},
      {"equal_lanes", -1, MCC_EQ}, {"not_equal_lanes", -1, MCC_NE}, {"less_lanes", -1, MCC_LT},
      {"less_equal_lanes", -1, MCC_LE}, {"greater_lanes", -1, MCC_GT}, {"greater_equal_lanes", -1, MCC_GE},
  };
  const MirTy vec = fn_val_ty(fn, args[0]); const MirTyKind lane = lane_kind(fn, vec); (void)ret;
  for (size_t i = 0; argc == 2 && i < MS_COUNT_OF(OPS); i++) {
    if (!ms_span_is_text(op, OPS[i].name)) continue;
    if (OPS[i].kind >= 0) return *out = vec_bin(fn, (MirVBin)OPS[i].kind, args[0], args[1]), true;
    return *out = vec_cmp(fn, lane_is_unsigned(lane) ? mir_cc_unsigned((MirCc)OPS[i].cc) : (MirCc)OPS[i].cc, args[0], args[1]), true;
  }
  if (argc == 2 && (ms_span_is_text(op, "min") || ms_span_is_text(op, "max"))) {
    const bool lo = ms_span_is_text(op, "min");
    return *out = vec_bin(fn, lane_is_float(lane) ? (lo ? MVB_FMIN : MVB_FMAX) : lane_is_unsigned(lane) ? (lo ? MVB_UMIN : MVB_UMAX) : (lo ? MVB_SMIN : MVB_SMAX), args[0], args[1]), true;
  }
  if (argc == 1 && ms_span_is_text(op, "bit_not")) {
    const int64_t ones = lane == MK_BOOL ? 1 : lane == MK_UINT8 ? 0xff : lane == MK_UINT16 ? 0xffff : lane == MK_UINT32 ? INT64_C(0xffffffff) : INT64_C(-1);
    return *out = vec_bin(fn, MVB_XOR, args[0], splat_const(fn, vec, ones)), true;
  }
  if (argc == 1 && ms_span_is_text(op, "negate")) {
    MirValue zero;
    if (lane_is_float(lane)) {
      const double mz = -0.0; MirImm imm = {.tag = MI_FLOAT}; __builtin_memcpy(&imm.i, &mz, sizeof mz);
      zero = mir_b_emit1(&fn->b, MOP_VecSplat, fn_emit0(fn, MOP_Const, imm, fn_ty_data(fn, vec)->elem), mir_imm_none(), vec);
    } else zero = splat_const(fn, vec, 0);
    return *out = vec_bin(fn, MVB_SUB, zero, args[0]), true;
  }
  if (argc == 3 && ms_span_is_text(op, "select")) return *out = mir_b_emit3(&fn->b, MOP_VecSelect, args[1], args[0], args[2], mir_imm_none(), vec), true;
  if (argc == 2 && ms_span_is_text(op, "lane")) {
    const MirValue at = fn_checked_emit2(fn, MOP_BoundsChk, args[1], mir_b_iconst(&fn->b, (int64_t)fn_ty_data(fn, vec)->id), mir_imm_none(), MIR_INT);
    return *out = mir_b_emit2(&fn->b, MOP_VecLane, args[0], at, mir_imm_none(), fn_ty_data(fn, vec)->elem), true;
  }
  if (argc == 2 && (ms_span_is_text(op, "shift_left") || ms_span_is_text(op, "shift_right"))) return (*out = vec_shift(fn, args[0], args[1], ms_span_is_text(op, "shift_left"))) != MIR_NONE;
  if (argc == 2 && ms_span_is_text(op, "rotate_lanes")) return *out = vec_rotate(fn, args[0], args[1]), true;
  if (argc == 1 && ms_span_is_text(op, "reverse_lanes")) return *out = vec_shuf(fn, MVS_REVERSE, 0, args[0], args[0]), true;
  static const struct { const char *name; MirVShuf kind; } SHUFS[] = {{"interleave_low", MVS_ZIP_LO}, {"interleave_high", MVS_ZIP_HI}, {"even_lanes", MVS_EVEN}, {"odd_lanes", MVS_ODD}};
  for (size_t i = 0; argc == 2 && i < MS_COUNT_OF(SHUFS); i++) if (ms_span_is_text(op, SHUFS[i].name)) return *out = vec_shuf(fn, SHUFS[i].kind, 0, args[0], args[1]), true;
  if (argc == 1 && ms_span_is_text(op, "bitmask")) return *out = vec_truth(fn, args[0], MVR_MASK), true;
  if (argc == 1 && (ms_span_is_text(op, "any") || ms_span_is_text(op, "all"))) return *out = vec_truth(fn, args[0], ms_span_is_text(op, "any") ? MVR_ANY : MVR_ALL), true;
  return false;
}
bool fn_simd_operator(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirValue *out) {
  const char *m = ms_simd_binary_method(op);
  return m != NULL && fn_simd_method(fn, ms_span_of_text(m), (const MirValue[2]){left, right}, 2, MIR_NONE, out);
}
bool fn_simd_unary(LowerFn *fn, MsUnaryOp op, MirValue operand, MirValue *out) {
  const char *m = ms_simd_unary_method(op);
  return m != NULL && fn_simd_method(fn, ms_span_of_text(m), &operand, 1, MIR_NONE, out);
}
MirValue fn_seq_len(LowerFn *fn, MirValue seq) {
  const MirTyData *d = fn_ty_data(fn, fn_val_ty(fn, seq));
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[d->id];
  const MirValue buf = mir_b_type_get(&fn->b, seq, d->id, 0, def->fields[0].ty);
  const MirTyData *bd = fn_ty_data(fn, fn_val_ty(fn, buf));
  const MirTypeDef *bdef = &fn->cx->module->type_defs.ptr[bd->id];
  const MirValue len = mir_b_type_get(&fn->b, buf, bd->id, 1, bdef->fields[1].ty);
  return fn_val_ty(fn, len) == MIR_UINT64 ? mir_b_emit1(&fn->b, MOP_Conv, len, mir_imm_none(), MIR_INT) : len;
}
MirValue fn_seq_addr(LowerFn *fn, MirValue seq, MirValue first, MirTy elem) {
  const MirTyData *d = fn_ty_data(fn, fn_val_ty(fn, seq));
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[d->id];
  const MirValue buf = mir_b_type_get(&fn->b, seq, d->id, 0, def->fields[0].ty);
  const MirTyData *bd = fn_ty_data(fn, fn_val_ty(fn, buf));
  const MirTypeDef *bdef = &fn->cx->module->type_defs.ptr[bd->id];
  const MirValue base = mir_b_opt_get(&fn->b, mir_b_type_get(&fn->b, buf, bd->id, 0, bdef->fields[0].ty), MIR_PTR);
  MirLayouts l; mir_layouts_init(&l, fn->cx->module); const int64_t bytes = (int64_t)mir_type_mem(&l, elem).size; mir_layouts_free(&l);
  return fn_emit2(fn, MOP_PtrAdd, base, mir_b_binop(&fn->b, MOP_IMul, first, mir_b_iconst(&fn->b, bytes)), mir_imm_none(), MIR_PTR);
}
MirValue fn_simd_check_range(LowerFn *fn, MirValue list, MirValue index, MirTy vec) {
  if (fn_val_ty(fn, index) == MIR_UINT64) index = mir_b_emit1(&fn->b, MOP_Conv, index, mir_imm_none(), MIR_INT);
  const MirValue len = fn_seq_len(fn, list), first = fn_checked_emit2(fn, MOP_BoundsChk, index, len, mir_imm_none(), MIR_INT);
  (void)fn_checked_emit2(fn, MOP_BoundsChk, mir_b_binop(&fn->b, MOP_IAdd, first, mir_b_iconst(&fn->b, (int64_t)fn_ty_data(fn, vec)->id - 1)), len, mir_imm_none(), MIR_INT);
  return first;
}
MirValue fn_simd_load(LowerFn *fn, MirValue list, MirValue index, MirTy vec) {
  return mir_b_emit1(&fn->b, MOP_VecLoad, fn_seq_addr(fn, list, fn_simd_check_range(fn, list, index, vec), fn_ty_data(fn, vec)->elem), mir_imm_none(), vec);
}
void fn_simd_store(LowerFn *fn, MirValue list, MirValue first, MirValue vec) {
  (void)mir_b_emit(&fn->b, MOP_VecStore, (const MirValue[2]){fn_seq_addr(fn, list, first, fn_ty_data(fn, fn_val_ty(fn, vec))->elem), vec}, 2, mir_imm_none(), MIR_NONE);
}
MirValue fn_simd_fill(LowerFn *fn, MirValue lane, MirTy vec) { return mir_b_emit1(&fn->b, MOP_VecSplat, lane, mir_imm_none(), vec); }
