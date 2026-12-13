/* compiler/lower/lower_c.c: @std/c.ms FFI/layout/array/CFn lowering, extern status/optional calls, and runtime roles. */
#include "abi/status.h"
#include "base/alloc.h"
#include "compiler/check/program.h"
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_c_abi.h"
#include "compiler/own/own.h"

/* ---- C layout, unaligned loads/stores, and @std/c.ms operations ---- */

static uint32_t fn_c_value_size(MirTy ty) {
  static const uint8_t S[MIR_BUILTIN_TYPES] = {
      [MIR_BOOL] = 1, [MIR_INT8] = 1, [MIR_UINT8] = 1, [MIR_INT16] = 2, [MIR_UINT16] = 2,
      [MIR_INT32] = 4, [MIR_UINT32] = 4, [MIR_FLOAT32] = 4, [MIR_INT] = 8, [MIR_UINT64] = 8, [MIR_FLOAT] = 8, [MIR_PTR] = 8,
  };
  return ty < MIR_BUILTIN_TYPES ? S[ty] : 0;
}
static uint32_t c_scalar_size(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  return d->is_opt && d->elem == MIR_PTR ? 8u : fn_c_value_size(ty);
}
static MirMemLayout c_element_layout(LowerFn *fn, MirTy ty) {
  const uint32_t s = c_scalar_size(fn->cx->module, ty);
  if (s != 0) return (MirMemLayout){s, s};
  if (!mir_is_c_struct(fn->cx->module, ty)) return (MirMemLayout){0, 0};
  MirLayouts l; mir_layouts_init(&l, fn->cx->module);
  const MirMemLayout out = mir_c_layout(&l, ty, NULL);
  mir_layouts_free(&l);
  return out;
}
static MirTy leaf_mir_ty(MirLeaf leaf) {
  static const MirTy T[MIR_LEAF_COUNT] = {
      [MIR_LEAF_I64] = MIR_INT, [MIR_LEAF_F64] = MIR_FLOAT, [MIR_LEAF_I8] = MIR_BOOL, [MIR_LEAF_N8] = MIR_INT8,
      [MIR_LEAF_N16] = MIR_INT16, [MIR_LEAF_N32] = MIR_INT32, [MIR_LEAF_U8] = MIR_UINT8, [MIR_LEAF_U16] = MIR_UINT16,
      [MIR_LEAF_U32] = MIR_UINT32, [MIR_LEAF_F32] = MIR_FLOAT32, [MIR_LEAF_PTR] = MIR_PTR,
  };
  return leaf < MIR_LEAF_COUNT ? T[leaf] : MIR_INT;
}
static MirValue ptr_offset(LowerFn *fn, MirValue base, uint32_t off) {
  return off == 0 ? base : fn_emit2(fn, MOP_PtrAdd, base, mir_b_iconst(&fn->b, (int64_t)off), mir_imm_none(), MIR_PTR);
}
static MirValue c_load_val(LowerFn *fn, MirValue ptr, MirTy ty);

static void c_struct_xfer(LowerFn *fn, MirValue ptr, MirValue ms_slot, MirTy ty, bool is_load) {
  MirLayouts l; mir_layouts_init(&l, fn->cx->module);
  const MsSpan leaves = mir_leaves(&l, ty);
  uint32_t *co = ms_alloc(sizeof(uint32_t) * (leaves.len + 1)), *mo = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(&l, ty, co); (void)mir_type_layout(&l, ty, mo);
  for (size_t i = 0; i < leaves.len; i++) {
    const MirTy lty = leaf_mir_ty((MirLeaf)leaves.ptr[i]);
    const MirValue ca = ptr_offset(fn, ptr, co[i]), ma = ptr_offset(fn, ms_slot, mo[i]);
    if (is_load) mir_b_store(&fn->b, ma, c_load_val(fn, ca, lty));
    else (void)mir_b_emit2(&fn->b, MOP_Store, ca, mir_b_load(&fn->b, ma, lty), (MirImm){.b = 1}, MIR_NONE);
  }
  ms_free(co); ms_free(mo); mir_layouts_free(&l);
}
static MirValue c_load_val(LowerFn *fn, MirValue ptr, MirTy ty) {
  if (ty == MIR_BOOL) {
    const MirValue byte = fn_emit1(fn, MOP_Load, ptr, (MirImm){.tag = MI_TY, .a = MIR_UINT8, .b = 1}, MIR_UINT8);
    return fn_emit2(fn, MOP_ICmp, byte, fn_emit0(fn, MOP_Const, mir_imm_int(0), MIR_UINT8), mir_imm_cc(MCC_NE), MIR_BOOL);
  }
  if (c_scalar_size(fn->cx->module, ty) != 0) return fn_emit1(fn, MOP_Load, ptr, (MirImm){.tag = MI_TY, .a = ty, .b = 1}, ty);
  if (!mir_is_c_struct(fn->cx->module, ty)) return fn_fail_val(fn, "Ptr.get needs a C value or C struct");
  const MirValue ms_slot = mir_b_slot(&fn->b, ty);
  c_struct_xfer(fn, ptr, ms_slot, ty, true);
  return mir_b_load(&fn->b, ms_slot, ty);
}
static bool c_store_val(LowerFn *fn, MirValue ptr, MirValue val, MirTy ty) {
  if (c_scalar_size(fn->cx->module, ty) != 0) return (void)mir_b_emit2(&fn->b, MOP_Store, ptr, val, (MirImm){.b = 1}, MIR_NONE), true;
  if (!mir_is_c_struct(fn->cx->module, ty)) return fn_fail(fn, "Ptr.set needs a C value or C struct");
  c_struct_xfer(fn, ptr, mir_b_slot_with(&fn->b, ty, val, false), ty, false);
  return true;
}
static MirValue c_layout_slot(LowerFn *fn, MirTy ty) {
  if (c_scalar_size(fn->cx->module, ty) != 0) return mir_b_slot(&fn->b, ty);
  const uint32_t bytes = c_element_layout(fn, ty).size;
  MirModule *m = fn->cx->module;
  const uint32_t id = mir_add_type(m, mir_name(m, ms_span_of_text("__c_slot")));
  lower_set_uniform_fields(m, id, "w", MIR_INT, bytes == 0 ? 1 : (bytes + 7) / 8);
  m->type_defs.ptr[id].native = true;
  return mir_b_slot(&fn->b, mir_ty_type(m, id));
}
static MirValue c_store_to_slot(LowerFn *fn, MirValue val, MirTy ty) {
  const MirValue slot = c_layout_slot(fn, ty);
  return c_store_val(fn, slot, val, ty) ? slot : MIR_NONE;
}
static MirValue list_or_bytes_data_ptr(LowerFn *fn, MirValue arg) {
  const MirValue raw = fn_emit2(fn, MOP_ListAddrU, arg, mir_b_iconst(&fn->b, 0), mir_imm_none(), MIR_PTR);
  return mir_b_select(&fn->b, mir_b_ptr_is_null(&fn->b, raw), ptr_offset(fn, mir_b_ptr_null(&fn->b), 16), raw);
}
static bool c_module_type_name(const LowerFn *fn, MsTy owner, MsSpan *name_out) {
  const MsCheckProgram *p = fn->cx->program;
  if (owner == MS_TY_NONE || ms_ty_kind(&p->types, owner) != MS_TY_TYPE) return false;
  const MsTyRow *row = ms_ty_row(&p->types, owner);
  const MsDef *def = row->def != 0 ? ms_defs_get(&p->defs, row->def) : NULL;
  if (def == NULL || def->symbol == 0) return false;
  const MsSymbol *sym = &p->symbols.ptr[def->symbol];
  if (!lower_name_is(fn->cx, p->modules.ptr[sym->module].id, "@std/c.ms")) return false;
  if (name_out != NULL) *name_out = ms_names_span(p->names, sym->name);
  return true;
}
bool fn_is_c_memory(LowerFn *fn, MsTy owner) { MsSpan n; return c_module_type_name(fn, owner, &n) && ms_span_is_text(n, "CMemory"); }

static MirValue c_as_int(LowerFn *fn, MirValue v) { return fn_val_ty(fn, v) == MIR_UINT64 ? mir_b_emit1(&fn->b, MOP_Conv, v, mir_imm_none(), MIR_INT) : v; }
static MirValue c_ptr_at(LowerFn *fn, MirValue base, MirValue idx, MirTy elem_ty, uint32_t *size_out) {
  const uint32_t bytes = c_element_layout(fn, elem_ty).size;
  if (size_out != NULL) { *size_out = bytes; if (bytes == 0) return MIR_NONE; }
  return fn_emit2(fn, MOP_PtrAdd, base, mir_b_binop(&fn->b, MOP_IMul, c_as_int(fn, idx), mir_b_iconst(&fn->b, (int64_t)bytes)), mir_imm_none(), MIR_PTR);
}
static MirValue c_memory_at(LowerFn *fn, MirValue mem, MirValue idx, MirTy elem_ty) {
  const MirTyData *d = fn_ty_data(fn, fn_val_ty(fn, mem));
  if (d->kind != MK_TYPE || fn->cx->module->type_defs.ptr[d->id].nfields < 2) return fn_fail_val(fn, "CMemory has no `len` and `raw` fields");
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[d->id];
  const MirValue len = c_as_int(fn, mir_b_type_get(&fn->b, mem, d->id, 0, def->fields[0].ty));
  const MirValue raw = mir_b_type_get(&fn->b, mem, d->id, 1, def->fields[1].ty);
  const MirValue checked = fn_checked_emit2(fn, MOP_BoundsChk, c_as_int(fn, idx), len, mir_imm_none(), MIR_INT);
  return c_ptr_at(fn, mir_b_opt_get(&fn->b, raw, MIR_PTR), checked, elem_ty, NULL);
}
MirValue fn_c_memory_get(LowerFn *fn, MirValue mem, MirValue idx, MirTy elem_ty) {
  const MirValue addr = c_memory_at(fn, mem, idx, elem_ty);
  return addr == MIR_NONE ? MIR_NONE : c_load_val(fn, addr, elem_ty);
}
bool fn_is_raw_function(LowerFn *fn, MsSymbolId id) {
  return lower_name_is(fn->cx, fn->cx->program->modules.ptr[fn->cx->program->symbols.ptr[id].module].id, "@std/internal/runtime/raw.ms");
}
MirValue fn_raw_function(LowerFn *fn, MsSymbolId id, const MsCall *call, const MirValue *args, uint32_t argc) {
  const MsSpan name = ms_names_span(fn->cx->program->names, fn->cx->program->symbols.ptr[id].name);
  if (ms_span_is_text(name, "raw_index") && argc == 2) {
    return mir_b_emit1(&fn->b, MOP_Conv, fn_checked_emit2(fn, MOP_BoundsChk, c_as_int(fn, args[0]), c_as_int(fn, args[1]), mir_imm_none(), MIR_INT), mir_imm_none(), MIR_UINT64);
  }
  if (call == NULL || call->type_arg_count != 1) return fn_fail_val(fn, "`%.*s` needs its element type", (int)name.len, (const char *)name.ptr);
  const MirTy elem = fn_type(fn, call->type_args[0]);
  if (ms_span_is_text(name, "raw_take") && argc == 1) return mir_b_take(&fn->b, args[0], elem);
  if (ms_span_is_text(name, "raw_view") && argc == 1) return mir_b_load(&fn->b, args[0], elem);
  if (ms_span_is_text(name, "raw_put") && argc == 2) return mir_b_store_or_put(&fn->b, args[0], args[1], mir_needs_drop(fn->cx->module, elem)), mir_b_unit(&fn->b);
  MirLayouts l; mir_layouts_init(&l, fn->cx->module); const int64_t bytes = (int64_t)mir_type_mem(&l, elem).size; mir_layouts_free(&l);
  if (ms_span_is_text(name, "raw_size") && argc == 0) return fn_emit0(fn, MOP_Const, mir_imm_int(bytes), MIR_UINT64);
  if (ms_span_is_text(name, "raw_at") && argc == 2) {
    const MirValue base = fn_val_ty(fn, args[0]) == MIR_PTR ? args[0] : mir_b_opt_get(&fn->b, args[0], MIR_PTR);
    return fn_emit2(fn, MOP_PtrAdd, base, mir_b_binop(&fn->b, MOP_IMul, c_as_int(fn, args[1]), mir_b_iconst(&fn->b, bytes)), mir_imm_none(), MIR_PTR);
  }
  return fn_fail_val(fn, "@std/internal/runtime/raw.ms declares `%.*s`, which has no lowering", (int)name.len, (const char *)name.ptr);
}
bool fn_is_c_function(LowerFn *fn, MsSymbolId id) {
  return lower_name_is(fn->cx, fn->cx->program->modules.ptr[fn->cx->program->symbols.ptr[id].module].id, "@std/c.ms");
}
MirValue fn_c_function(LowerFn *fn, MsSymbolId id, const MsExpr *expr, const MsCall *call, const MirValue *args, uint32_t argc, MirTy ret) {
  const MsSpan name = ms_names_span(fn->cx->program->names, fn->cx->program->symbols.ptr[id].name);
  if ((ms_span_is_text(name, "c_size") || ms_span_is_text(name, "c_align")) && call != NULL && call->type_arg_count >= 1) {
    const MirMemLayout lo = c_element_layout(fn, fn_type(fn, call->type_args[0]));
    const uint32_t v = ms_span_is_text(name, "c_size") ? lo.size : lo.align;
    if (v == 0) return fn_fail_val(fn, "`%.*s` needs a C value or C struct", (int)name.len, (const char *)name.ptr);
    return ret == MIR_UINT64 ? mir_b_emit0(&fn->b, MOP_Const, (MirImm){.tag = MI_INT, .i = (int64_t)v}, MIR_UINT64) : mir_b_iconst(&fn->b, (int64_t)v);
  }
  if (ms_span_is_text(name, "const_ptr_at") && argc == 2 && call != NULL && call->type_arg_count >= 1) {
    uint32_t bytes = 0; const MirValue shifted = c_ptr_at(fn, args[0], args[1], fn_type(fn, call->type_args[0]), &bytes);
    return bytes == 0 ? fn_fail_val(fn, "`%.*s` needs a C value or C struct", (int)name.len, (const char *)name.ptr) : shifted;
  }
  if ((ms_span_is_text(name, "bytes_ptr") || ms_span_is_text(name, "list_ptr")) && argc == 1) return list_or_bytes_data_ptr(fn, args[0]);
  if ((ms_span_is_text(name, "pointer_to") || ms_span_is_text(name, "const_pointer_to")) && argc == 1) {
    const MirTy vty = fn_val_ty(fn, args[0]); const MirValue slot = c_store_to_slot(fn, args[0], vty);
    if (slot == MIR_NONE) return MIR_NONE;
    const MsExpr *place = expr != NULL && expr->u.call.args.len >= 1 ? expr->u.call.args.ptr[0].value : NULL;
    if (ms_span_is_text(name, "pointer_to") && place != NULL) {
      if (fn->nc_writebacks >= 16) return fn_fail_val(fn, "too many pointer_to arguments in one call");
      fn->c_writebacks[fn->nc_writebacks].place = place; fn->c_writebacks[fn->nc_writebacks].slot = slot;
      fn->c_writebacks[fn->nc_writebacks].ty = vty; fn->nc_writebacks++;
    }
    return slot;
  }
  return fn_fail_val(fn, "@std/c.ms declares `%.*s`, which has no lowering", (int)name.len, (const char *)name.ptr);
}

bool fn_c_native_call(LowerFn *fn, MsTy receiver, MsSpan op, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MsTyTable *t = &fn->cx->program->types;
  if (fn_is_c_ptr_builtin(t, receiver) || ms_ty_is(t, receiver, MS_BUILTIN_CFn)) {
    if (ms_span_is_text(op, "read") && argc == 1) *out = c_load_val(fn, args[0], ret);
    else if (ms_span_is_text(op, "write") && argc == 2) *out = c_store_val(fn, args[0], args[1], fn_val_ty(fn, args[1])) ? mir_b_unit(&fn->b) : MIR_NONE;
    else if ((ms_span_is_text(op, "as_const") || ms_span_is_text(op, "to_fn")) && argc == 1) *out = args[0];
    else if (ms_span_is_text(op, "equals") && argc == 2) *out = mir_b_icmp(&fn->b, MCC_EQ, args[0], args[1]);
    else if (ms_span_is_text(op, "address") && argc == 1) *out = fn_emit1(fn, MOP_Conv, args[0], mir_imm_none(), MIR_UINT64);
    else *out = fn_fail_val(fn, "Ptr.%.*s has no lowering", (int)op.len, (const char *)op.ptr);
    return true;
  }
  MsSpan tname;
  if (!c_module_type_name(fn, receiver, &tname)) return false;
  if (ms_span_is_text(tname, "CMemory")) {
    if (ms_span_is_text(op, "get") && argc == 2) return *out = fn_c_memory_get(fn, args[0], args[1], ret), true;
    if (ms_span_is_text(op, "set") && argc == 3) {
      const MirTy ety = fn_val_ty(fn, args[2]); const MirValue addr = c_memory_at(fn, args[0], args[1], ety);
      return *out = addr != MIR_NONE && c_store_val(fn, addr, args[2], ety) ? mir_b_unit(&fn->b) : MIR_NONE, true;
    }
  }
  if (ms_span_is_text(op, "pointer") && (ms_span_is_text(tname, "CStr") || ms_span_is_text(tname, "CWStr") || ms_span_is_text(tname, "CMemory"))) {
    if (argc != 1) return *out = fn_fail_val(fn, ".pointer() expects 1 argument (self)"), true;
    const MirTyData *sd = fn_val_ty(fn, args[0]) != MIR_NONE ? fn_ty_data(fn, fn_val_ty(fn, args[0])) : NULL;
    const bool is_cmem = ms_span_is_text(tname, "CMemory"); const uint32_t fidx = is_cmem ? 1u : 0u;
    if (sd == NULL || sd->kind != MK_TYPE || fn->cx->module->type_defs.ptr[sd->id].nfields <= fidx) return *out = fn_fail_val(fn, ".pointer() receiver has no fields"), true;
    const MirValue field = mir_b_type_get(&fn->b, args[0], sd->id, fidx, fn->cx->module->type_defs.ptr[sd->id].fields[fidx].ty);
    if (!is_cmem) return *out = list_or_bytes_data_ptr(fn, field), true;
    LowerPick pick = lower_pick_begin(&fn->b, mir_b_opt_is_some(&fn->b, field), MIR_PTR, MM_BORROW);
    lower_pick_else(&fn->b, &pick, mir_b_opt_get(&fn->b, field, MIR_PTR));
    return *out = lower_pick_end(&fn->b, &pick, ptr_offset(fn, mir_b_ptr_null(&fn->b), 16)), true;
  }
  return false;
}

bool fn_c_writebacks_finish(LowerFn *fn, uint32_t mark) {
  for (uint32_t i = mark; i < fn->nc_writebacks; i++) {
    const MirValue loaded = c_load_val(fn, fn->c_writebacks[i].slot, fn->c_writebacks[i].ty);
    if (loaded == MIR_NONE || !fn_put_place(fn, fn->c_writebacks[i].place, loaded)) { fn->nc_writebacks = mark; return false; }
  }
  fn->nc_writebacks = mark;
  return true;
}

bool fn_c_array_info(const LowerFn *fn, MsTy ty, uint32_t *len, MsTy *elem) { return ms_ty_array(&fn->cx->program->types, fn_subst(fn, ty), len, elem); }

static MirValue c_zeroed_slot(LowerFn *fn, MirTy ty) {
  const MirValue slot = c_layout_slot(fn, ty), zero = mir_b_iconst(&fn->b, 0);
  const uint32_t bytes = c_element_layout(fn, ty).size, words = bytes == 0 ? 1 : (bytes + 7) / 8;
  for (uint32_t w = 0; w < words; w++) mir_b_store(&fn->b, ptr_offset(fn, slot, w * 8u), zero);
  return slot;
}
static bool array_is_owned(const LowerFn *fn, MirTy ty) { return fn_ty_data(fn, ty)->kind == MK_ARRAY; }

MirValue fn_c_array_lit(LowerFn *fn, const MsExpr *expr, MirTy ty, MirTy elem_ty) {
  if (array_is_owned(fn, ty)) {
    MirLayouts l; mir_layouts_init(&l, fn->cx->module); const uint32_t stride = mir_type_mem(&l, elem_ty).size, len = fn_ty_data(fn, ty)->id; mir_layouts_free(&l);
    const MirValue slot = fn_emit0(fn, MOP_Slot, mir_imm_int((int64_t)stride * len), ty);
    MirValue *items = MS_ARENA_NEW_ARRAY(&fn->cx->program->arena, MirValue, (size_t)expr->u.list.len + 1);
    for (uint32_t i = 0; i < expr->u.list.len; i++) {
      if ((items[i] = fn_expr(fn, expr->u.list.ptr[i], LW_MOVE)) == MIR_NONE) return MIR_NONE;
      if (fn_drops(fn, elem_ty) && !fn_fresh_owner(fn, items[i])) items[i] = fn_implicit_clone(fn, items[i], false);
    }
    for (uint32_t i = 0; i < expr->u.list.len; i++) mir_b_store_or_put(&fn->b, ptr_offset(fn, slot, i * stride), items[i], fn_drops(fn, elem_ty));
    return slot;
  }
  const MirValue slot = c_zeroed_slot(fn, ty); const uint32_t stride = c_element_layout(fn, elem_ty).size;
  for (uint32_t i = 0; i < expr->u.list.len; i++) {
    const MirValue item = fn_expr(fn, expr->u.list.ptr[i], LW_BORROW);
    if (item == MIR_NONE || !c_store_val(fn, ptr_offset(fn, slot, i * stride), item, elem_ty)) return MIR_NONE;
  }
  return c_load_val(fn, slot, ty);
}
static MirValue c_array_slot(LowerFn *fn, MirValue arr, MirValue idx, MirTy arr_ty, uint32_t len) {
  (void)fn_checked_emit2(fn, MOP_BoundsChk, c_as_int(fn, idx), mir_b_iconst(&fn->b, (int64_t)len), mir_imm_none(), MIR_INT);
  return c_store_to_slot(fn, arr, arr_ty);
}
MirValue fn_c_array_get(LowerFn *fn, MirValue arr, MirValue idx, MirTy arr_ty, uint32_t len, MirTy elem_ty) {
  idx = c_as_int(fn, idx);
  if (array_is_owned(fn, arr_ty)) {
    (void)fn_checked_emit2(fn, MOP_BoundsChk, idx, mir_b_iconst(&fn->b, (int64_t)len), mir_imm_none(), MIR_INT);
    return mir_b_emit2(&fn->b, MOP_ArrayGet, arr, idx, mir_imm_none(), elem_ty);
  }
  const MirValue slot = c_array_slot(fn, arr, idx, arr_ty, len);
  return slot == MIR_NONE ? MIR_NONE : c_load_val(fn, c_ptr_at(fn, slot, idx, elem_ty, NULL), elem_ty);
}
MirValue fn_c_array_set(LowerFn *fn, MirValue arr, MirValue idx, MirValue val, MirTy arr_ty, uint32_t len, MirTy elem_ty) {
  const MirValue slot = c_array_slot(fn, arr, idx, arr_ty, len);
  return slot != MIR_NONE && c_store_val(fn, c_ptr_at(fn, slot, idx, elem_ty, NULL), val, elem_ty) ? c_load_val(fn, slot, arr_ty) : MIR_NONE;
}
MirValue fn_array_fill(LowerFn *fn, const MsExpr *expr) {
  MirBuilder *b = &fn->b; const MirTy ty = fn_node_ty(fn, expr->id); const MirTyData *d = fn_ty_data(fn, ty);
  if (d->kind == MK_VEC) { const MirValue lane = fn_expr(fn, expr->u.call.args.ptr[0].value, LW_BORROW); return lane == MIR_NONE ? MIR_NONE : fn_simd_fill(fn, lane, ty); }
  uint32_t len = 0; MsTy ec = MS_TY_NONE;
  if (!fn_c_array_info(fn, fn_subst(fn, ms_facts_type(fn->facts, expr->id)), &len, &ec)) return fn_fail_val(fn, "this array type has no length");
  const MirTy ety = fn_type(fn, ec); const bool owned = d->kind == MK_ARRAY, owns = owned && fn_drops(fn, ety);
  MirValue item = fn_expr(fn, expr->u.call.args.ptr[0].value, owned ? LW_MOVE : LW_BORROW);
  if (item == MIR_NONE) return MIR_NONE;
  if (owns && !fn_fresh_owner(fn, item)) item = fn_implicit_clone(fn, item, false);
  MirLayouts l; mir_layouts_init(&l, fn->cx->module); const uint32_t stride = owned ? mir_type_mem(&l, ety).size : 0; mir_layouts_free(&l);
  const MirValue slot = owned ? fn_emit0(fn, MOP_Slot, mir_imm_int((int64_t)stride * len), ty) : c_zeroed_slot(fn, ty);
  const MirBlock head = mir_b_new_block(b), body = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue idx = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW), first = mir_b_iconst(b, 0);
  mir_b_br(b, head, &first, 1); mir_b_switch_to(b, head);
  mir_b_cond(b, mir_b_icmp(b, MCC_LT, idx, mir_b_iconst(b, (int64_t)len - (owns ? 1 : 0))), body, done);
  mir_b_seal_block(b, done); mir_b_enter(b, body);
  if (owned) {
    const MirValue at = fn_emit2(fn, MOP_PtrAdd, slot, mir_b_binop(b, MOP_IMul, idx, mir_b_iconst(b, stride)), mir_imm_none(), MIR_PTR);
    mir_b_store_or_put(b, at, owns ? fn_clone(fn, item, ety) : item, owns);
  } else if (!c_store_val(fn, c_ptr_at(fn, slot, idx, ety, NULL), item, ety)) return MIR_NONE;
  const MirValue next = mir_b_binop(b, MOP_IAdd, idx, mir_b_iconst(b, 1));
  mir_b_br(b, head, &next, 1); mir_b_seal_block(b, head); mir_b_switch_to(b, done);
  if (owns) mir_b_put(b, ptr_offset(fn, slot, (len - 1) * stride), item);
  return owned ? slot : c_load_val(fn, slot, ty);
}
void fn_array_move_into(LowerFn *fn, MirValue dst, MirValue src, MirTy array_ty) {
  MirLayouts l; mir_layouts_init(&l, fn->cx->module); const MirTyData *d = fn_ty_data(fn, array_ty);
  const uint32_t bytes = mir_type_mem(&l, d->elem).size * d->id; mir_layouts_free(&l);
  (void)mir_b_emit(&fn->b, MOP_MemCopy, (const MirValue[3]){dst, src, mir_b_iconst(&fn->b, bytes)}, 3, mir_imm_none(), MIR_NONE);
  mir_b_forget(&fn->b, src);
}
bool fn_array_store(LowerFn *fn, MirValue arr, MirValue at, MirValue item, uint32_t len) {
  at = c_as_int(fn, at);
  (void)fn_checked_emit2(fn, MOP_BoundsChk, at, mir_b_iconst(&fn->b, (int64_t)len), mir_imm_none(), MIR_INT);
  mir_b_emit3(&fn->b, MOP_ArraySet, arr, at, item, mir_imm_none(), MIR_NONE);
  return true;
}
bool fn_array_set(LowerFn *fn, const MsExpr *array, const MsExpr *index, const MsExpr *value, uint32_t len) {
  const MirValue arr = fn_expr(fn, array, LW_BORROW), at = arr == MIR_NONE ? MIR_NONE : fn_expr(fn, index, LW_BORROW), item = at == MIR_NONE ? MIR_NONE : fn_expr(fn, value, LW_MOVE);
  return item != MIR_NONE && fn_array_store(fn, arr, at, item, len);
}
bool fn_c_array_call(LowerFn *fn, const MsExpr *expr, const MsExpr *callee, MirValue *out) {
  const MsSpan mname = ms_names_span(fn->cx->program->names, callee->u.member.name);
  const MsExpr *recv = callee->u.member.left; uint32_t c_len = 0; MsTy c_elem = MS_TY_NONE;
  if (!fn_c_array_info(fn, fn_read_type(fn, recv), &c_len, &c_elem)) return false;
  if (ms_span_is_text(mname, "length")) return *out = fn_expr(fn, recv, LW_BORROW) == MIR_NONE ? MIR_NONE : mir_b_iconst(&fn->b, (int64_t)c_len), true;
  if (!ms_span_is_text(mname, "[]=") || expr->u.call.args.len != 2) return false;
  if (fn_ty_data(fn, fn_type(fn, ms_facts_type(fn->facts, recv->id)))->kind == MK_ARRAY) return *out = fn_array_set(fn, recv, expr->u.call.args.ptr[0].value, expr->u.call.args.ptr[1].value, c_len) ? mir_b_unit(&fn->b) : MIR_NONE, true;
  if (fn_is_c_place(fn, recv)) return *out = fn_c_place_set_element(fn, recv, expr->u.call.args.ptr[0].value, expr->u.call.args.ptr[1].value) ? mir_b_unit(&fn->b) : MIR_NONE, true;
  const MirValue arr = fn_expr(fn, recv, LW_BORROW), idx = arr == MIR_NONE ? MIR_NONE : fn_expr(fn, expr->u.call.args.ptr[0].value, LW_BORROW), val = idx == MIR_NONE ? MIR_NONE : fn_expr(fn, expr->u.call.args.ptr[1].value, LW_BORROW);
  const MirValue upd = val == MIR_NONE ? MIR_NONE : fn_c_array_set(fn, arr, idx, val, fn_val_ty(fn, arr), c_len, fn_type(fn, c_elem));
  return *out = upd != MIR_NONE && fn_put_place(fn, recv, upd) ? mir_b_unit(&fn->b) : MIR_NONE, true;
}

/* ---- C places, unions, zero, and CFn[F] ---- */

static const MsExpr *c_read_pointer(LowerFn *fn, const MsExpr *e) {
  const MsExpr *c = e->kind == MS_E_CALL ? e->u.call.callee : NULL;
  if (c == NULL || c->kind != MS_E_MEMBER || e->u.call.args.len != 0 || !ms_span_is_text(ms_names_span(fn->cx->program->names, c->u.member.name), "read") ||
      !fn_is_c_ptr_builtin(&fn->cx->program->types, fn_subst(fn, fn_read_type(fn, c->u.member.left)))) return NULL;
  return mir_is_c_struct(fn->cx->module, fn_type(fn, ms_facts_type(fn->facts, e->id))) ? c->u.member.left : NULL;
}
static bool is_c_view(const LowerFn *fn, const MsExpr *e) {
  const MsRef *ref = e->kind == MS_E_NAME ? ms_facts_ref(fn->facts, e->id) : NULL;
  return ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->c_view[ref->local] != MIR_VOID;
}
bool fn_bind_c_view(LowerFn *fn, uint32_t local, const MsExpr *value) {
  const MsExpr *ptr = local < fn->nvars ? c_read_pointer(fn, value) : NULL;
  if (ptr == NULL) return false;
  const MirValue addr = fn_expr(fn, ptr, LW_BORROW);
  if (addr != MIR_NONE) mir_b_def_var(&fn->b, fn_local(fn, local, MIR_PTR), addr);
  fn->c_view[local] = fn_type(fn, ms_facts_type(fn->facts, value->id));
  return true;
}
MirValue fn_c_view_read(LowerFn *fn, uint32_t local) { return c_load_val(fn, mir_b_use_var(&fn->b, fn->vars[local] - 1), fn->c_view[local]); }
bool fn_c_view_assign(LowerFn *fn, uint32_t local, MirValue val) { return c_store_val(fn, mir_b_use_var(&fn->b, fn->vars[local] - 1), val, fn_val_ty(fn, val)); }

bool fn_is_c_place(LowerFn *fn, const MsExpr *e) {
  MsExpr *cont = NULL, *key = NULL;
  if (is_c_view(fn, e) || c_read_pointer(fn, e) != NULL) return true;
  if (e->kind == MS_E_MEMBER) {
    const MsRef *ref = ms_facts_ref(fn->facts, e->id);
    if (ref == NULL || ref->kind != MS_REF_FIELD) return false;
    return fn_is_c_place(fn, e->u.member.left) || (ms_expr_index(e->u.member.left, &cont, &key) && fn_is_c_memory(fn, fn_subst(fn, ms_facts_type(fn->facts, cont->id))));
  }
  return ms_expr_index(e, &cont, &key) && fn_c_array_info(fn, ms_facts_type(fn->facts, cont->id), NULL, NULL) && fn_is_c_place(fn, cont);
}
static bool c_field_offset(LowerFn *fn, MirTy ty, uint32_t index, uint32_t *offset) {
  const MirModule *m = fn->cx->module; const MirTyData *d = fn_ty_data(fn, ty);
  if (d->kind != MK_TYPE || index >= m->type_defs.ptr[d->id].nfields) return fn_fail(fn, "a C place names a field its C struct does not have");
  const MirTypeDef *def = &m->type_defs.ptr[d->id];
  MirLayouts l; mir_layouts_init(&l, m);
  const MsSpan leaves = mir_leaves(&l, ty); uint32_t *co = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(&l, ty, co);
  size_t leaf = 0; for (uint32_t i = 0; i < index; i++) leaf += mir_leaves(&l, def->fields[i].ty).len;
  const bool found = leaf < leaves.len; *offset = found ? co[leaf] : 0;
  ms_free(co); mir_layouts_free(&l);
  return found || fn_fail(fn, "a C place names a field with no C layout");
}
static MirValue c_array_element(LowerFn *fn, MirValue base, const MsExpr *array, const MsExpr *key, MirTy *elem_ty) {
  uint32_t len = 0; MsTy elem = MS_TY_NONE; (void)fn_c_array_info(fn, ms_facts_type(fn->facts, array->id), &len, &elem);
  *elem_ty = fn_type(fn, elem);
  const MirValue idx = base == MIR_NONE ? MIR_NONE : fn_expr(fn, key, LW_BORROW);
  if (idx == MIR_NONE) return MIR_NONE;
  (void)fn_checked_emit2(fn, MOP_BoundsChk, idx, mir_b_iconst(&fn->b, (int64_t)len), mir_imm_none(), MIR_INT);
  return c_ptr_at(fn, base, idx, *elem_ty, NULL);
}
MirValue fn_c_place_address(LowerFn *fn, const MsExpr *place) {
  MsExpr *cont = NULL, *key = NULL;
  if (is_c_view(fn, place)) return mir_b_use_var(&fn->b, fn->vars[ms_facts_ref(fn->facts, place->id)->local] - 1);
  if (c_read_pointer(fn, place) != NULL) return fn_expr(fn, c_read_pointer(fn, place), LW_BORROW);
  if (ms_expr_index(place, &cont, &key)) { MirTy ety = MIR_VOID; return c_array_element(fn, fn_c_place_address(fn, cont), cont, key, &ety); }
  const MsExpr *left = place->u.member.left; const MirTy rec = fn_type(fn, fn_subst(fn, ms_facts_type(fn->facts, left->id)));
  MirValue base = MIR_NONE;
  if (fn_is_c_place(fn, left)) base = fn_c_place_address(fn, left);
  else if (ms_expr_index(left, &cont, &key)) {
    const MirValue mem = fn_expr(fn, cont, LW_BORROW), idx = mem == MIR_NONE ? MIR_NONE : fn_expr(fn, key, LW_BORROW);
    base = idx == MIR_NONE ? MIR_NONE : c_memory_at(fn, mem, idx, rec);
  } else return fn_fail_val(fn, "a C place has no C memory under it");
  uint32_t off = 0;
  return base != MIR_NONE && c_field_offset(fn, rec, ms_facts_ref(fn->facts, place->id)->index, &off) ? ptr_offset(fn, base, off) : MIR_NONE;
}
bool fn_c_place_set_element(LowerFn *fn, const MsExpr *array, const MsExpr *key, const MsExpr *value) {
  MirTy ety = MIR_VOID; const MirValue addr = c_array_element(fn, fn_c_place_address(fn, array), array, key, &ety);
  const MirValue stored = addr == MIR_NONE ? MIR_NONE : fn_expr(fn, value, LW_BORROW);
  return stored != MIR_NONE && c_store_val(fn, addr, stored, ety);
}
MirValue fn_c_place_var_slot(LowerFn *fn, const MsExpr *place, VarSlot *out) {
  const MirTy ty = fn_type(fn, ms_facts_type(fn->facts, place->id)); const MirValue addr = fn_c_place_address(fn, place);
  const MirValue val = addr == MIR_NONE ? MIR_NONE : c_load_val(fn, addr, ty);
  if (val == MIR_NONE) return MIR_NONE;
  const MirValue slot = mir_b_slot_with(&fn->b, ty, val, false);
  *out = (VarSlot){.place = place, .slot = slot, .ty = ty, .record = MIR_NONE, .home = addr, .optional = MIR_NONE, .c_memory = true};
  return slot;
}
bool fn_c_place_back(LowerFn *fn, const VarSlot *slot) { return c_store_val(fn, slot->home, mir_b_load(&fn->b, slot->slot, slot->ty), slot->ty); }
MirValue fn_c_place_read(LowerFn *fn, const MsExpr *place) {
  const MirValue addr = fn_c_place_address(fn, place);
  return addr == MIR_NONE ? MIR_NONE : c_load_val(fn, addr, fn_type(fn, ms_facts_type(fn->facts, place->id)));
}
bool fn_c_place_write(LowerFn *fn, const MsExpr *place, MirValue val) {
  const MirValue addr = fn_c_place_address(fn, place);
  return addr != MIR_NONE && c_store_val(fn, addr, val, fn_type(fn, ms_facts_type(fn->facts, place->id)));
}
MirValue fn_c_zero(LowerFn *fn, MirTy ty) {
  if (ty == MIR_BOOL) return mir_b_bconst(&fn->b, false);
  if (ty == MIR_FLOAT || ty == MIR_FLOAT32) return fn_emit0(fn, MOP_Const, (MirImm){.tag = MI_FLOAT}, ty);
  if (fn_c_value_size(ty) != 0 && ty != MIR_PTR) return fn_emit0(fn, MOP_Const, mir_imm_int(0), ty);
  if (fn_ty_data(fn, ty)->is_opt) return mir_b_opt_none(&fn->b, ty);
  return mir_is_c_struct(fn->cx->module, ty) ? c_load_val(fn, c_zeroed_slot(fn, ty), ty) : MIR_NONE;
}
MirValue fn_c_union_new(LowerFn *fn, const MsCall *call, const MirValue *args, MirTy ty) {
  const MirValue slot = c_zeroed_slot(fn, ty);
  for (uint32_t i = 0; i < call->arg_count; i++) if (call->args[i].source == MS_ARG_WRITTEN && args[i] != MIR_NONE) return c_store_val(fn, slot, args[i], fn_val_ty(fn, args[i])) ? c_load_val(fn, slot, ty) : MIR_NONE;
  return c_load_val(fn, slot, ty);
}
MirValue fn_c_union_get(LowerFn *fn, MirValue base, MirTy fty) { const MirValue slot = c_store_to_slot(fn, base, fn_val_ty(fn, base)); return slot == MIR_NONE ? MIR_NONE : c_load_val(fn, slot, fty); }
MirValue fn_c_union_set(LowerFn *fn, MirValue val, MirTy uty) { const MirValue slot = c_zeroed_slot(fn, uty); return c_store_val(fn, slot, val, fn_val_ty(fn, val)) ? c_load_val(fn, slot, uty) : MIR_NONE; }
bool fn_c_errno_info(const LowerFn *fn, MsTy ty, MsTy *inner_out, bool *is_last_error) {
  MsSpan name;
  if (!c_module_type_name(fn, ty, &name) || ms_ty_arg_count(&fn->cx->program->types, ty) != 1) return false;
  const bool is_errno = ms_span_is_text(name, "CErrno"), is_last = ms_span_is_text(name, "CLastError");
  if (!is_errno && !is_last) return false;
  if (inner_out != NULL) *inner_out = ms_ty_args(&fn->cx->program->types, ty)[0];
  if (is_last_error != NULL) *is_last_error = is_last;
  return true;
}

static MirTy c_entry_word(MirTy ty) { return (ty == MIR_BOOL || mir_is_narrow_int(ty)) ? MIR_INT : (ty == MIR_FLOAT32 ? MIR_FLOAT : ty); }
static MirValue c_entry_low_bits(MirBuilder *b, MirValue w, uint32_t bits, bool is_signed) {
  if (!is_signed) return mir_b_binop(b, MOP_And, w, mir_b_iconst(b, (int64_t)((UINT64_C(1) << bits) - 1)));
  const MirValue sh = mir_b_iconst(b, (int64_t)(64 - bits));
  return mir_b_shift(b, MSH_SSHR, mir_b_shift(b, MSH_SHL, w, sh), sh);
}
static MirValue c_entry_rebuild(MirBuilder *b, MirValue w, MirTy ty) {
  if (ty == MIR_FLOAT32) return mir_b_emit1(b, MOP_Cast, mir_b_emit1(b, MOP_Cast, w, mir_imm_cast(MCA_FBITS, 64), MIR_INT), mir_imm_cast(MCA_BITSF, 32), MIR_FLOAT32);
  if (ty == MIR_BOOL) return mir_b_icmp(b, MCC_NE, c_entry_low_bits(b, w, 8, false), mir_b_iconst(b, 0));
  const uint32_t bits = fn_c_value_size(ty) * 8u;
  if (bits == 0 || bits == 64) return w;
  return mir_b_emit1(b, MOP_Conv, c_entry_low_bits(b, w, bits, ty == MIR_INT8 || ty == MIR_INT16 || ty == MIR_INT32), mir_imm_none(), ty);
}
static MirValue c_entry_result(MirBuilder *b, MirValue v, MirTy ty) {
  if (ty == MIR_BOOL) return mir_b_emit1(b, MOP_Cast, v, mir_imm_cast(MCA_B2I, 0), MIR_INT);
  if (ty == MIR_FLOAT32) return mir_b_emit1(b, MOP_Cast, mir_b_emit1(b, MOP_Cast, v, mir_imm_cast(MCA_FBITS, 32), MIR_INT), mir_imm_cast(MCA_BITSF, 64), MIR_FLOAT);
  return c_entry_word(ty) == ty ? v : mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_INT);
}
MirValue fn_c_callback_address(LowerFn *fn, const MsExpr *expr) {
  const MsExpr *named = expr->u.call.args.len == 1 ? expr->u.call.args.ptr[0].value : NULL;
  const MsRef *ref = fn_name_fact(fn, named);
  if (ref == NULL || ref->kind != MS_REF_FUNCTION) return fn_fail_val(fn, "`c_fn` needs the name of a top-level function");
  const MsSymbolId id = fn_symbol_at(fn->cx, ref->decl); const LowerTarget target = lower_symbol_target(fn->cx, id);
  if (id == 0 || target.nvariables != 0) return fn_fail_val(fn, "`c_fn` needs a function with no type parameters");
  const uint32_t callee = lower_instance(fn->cx, &target, NULL, 0, &fn->subst);
  if (callee == MIR_NONE) return MIR_NONE;
  MirModule *m = fn->cx->module; const MirFunc t = m->funcs.ptr[callee];
  const MsSpan cn = ms_names_span(&m->names, t.name); const MsName name = lower_fmt_name(fn->cx, "cfn.%.*s", (int)cn.len, (const char *)cn.ptr);
  uint32_t entry = mir_func_by_name(m, name);
  if (entry == MIR_NONE) {
    MirParam *wide = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, (size_t)t.nparams + 1);
    for (uint32_t i = 0; i < t.nparams; i++) { wide[i] = t.params[i]; wide[i].ty = c_entry_word(t.params[i].ty); }
    MirBuilder b; mir_b_init(&b, m, name, wide, t.nparams, c_entry_word(t.ret));
    MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)t.nparams + 1);
    mir_b_params(&b, args, t.nparams);
    for (uint32_t i = 0; i < t.nparams; i++) args[i] = c_entry_rebuild(&b, args[i], t.params[i].ty);
    (void)mir_b_call_rt(&b, mir_extern_get(m, ms_span_of_text("msrt_c_callback_enter"), NULL, 0, MIR_VOID, false, MR_NONE), NULL, 0);
    const MirValue res = mir_b_call(&b, callee, args, t.nparams);
    mir_b_ret(&b, t.ret == MIR_VOID ? MIR_NONE : c_entry_result(&b, res, t.ret));
    entry = lower_b_finish(&b);
    if (entry == MIR_NONE) return fn_fail_val(fn, "a function handed to C could not be built");
    m->funcs.ptr[entry].linkage = ML_INTERNAL;
  }
  return fn_emit0(fn, MOP_FuncAddr, mir_imm_func(entry), MIR_PTR);
}
bool fn_is_c_function_pointer(LowerFn *fn, const MsExpr *callee) { return ms_ty_is(&fn->cx->program->types, fn_subst(fn, fn_read_type(fn, callee)), MS_BUILTIN_CFn); }
MirValue fn_call_c_function_pointer(LowerFn *fn, const MsExpr *expr) {
  MsTyTable *t = &fn->cx->program->types; const MsExpr *callee = expr->u.call.callee;
  const MsTy chk = fn_subst(fn, fn_read_type(fn, callee)), sig = ms_ty_arg_count(t, chk) == 1 ? ms_ty_args(t, chk)[0] : MS_TY_NONE;
  const uint32_t n = sig == MS_TY_NONE ? 0 : (uint32_t)ms_ty_param_count(t, sig);
  if (sig == MS_TY_NONE || ms_ty_kind(t, sig) != MS_TY_FUNCTION || expr->u.call.args.len != n) return fn_fail_val(fn, "a call through a C function pointer does not match its type");
  MirParam *params = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, (size_t)n + 1);
  MirValue *args = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, (size_t)n + 1);
  const uint32_t mark = fn->nc_writebacks;
  params[0] = (MirParam){MIR_PTR, MM_BORROW};
  if ((args[0] = fn_expr(fn, callee, LW_BORROW)) == MIR_NONE) return MIR_NONE;
  for (uint32_t i = 0; i < n; i++) {
    params[i + 1] = (MirParam){fn_type(fn, fn_subst(fn, ms_ty_params(t, sig)[i].ty)), MM_BORROW};
    if ((args[i + 1] = fn_expr(fn, expr->u.call.args.ptr[i].value, LW_BORROW)) == MIR_NONE) return fn->nc_writebacks = mark, MIR_NONE;
  }
  const MsTy res = fn_subst(fn, ms_ty_result(t, sig));
  const MirExtern def = {.name = fn_rt_name(fn, "cfn.call"), .params = params, .nparams = n + 1, .ret = res == MS_TY_NONE ? MIR_VOID : fn_type(fn, res), .c_abi = true, .indirect = true};
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const MirValue ans = mir_b_call_rt(&fn->b, mir_extern_intern(fn->cx->module, &def), args, n + 1);
  return fn_c_writebacks_finish(fn, mark) ? ans : MIR_NONE;
}

/* ---- extern runtime calls, status/optional marshaling, and optimizer roles ---- */

enum { MAX_NATIVE_PARAMS = 24 };

const MsSymbol *lower_find_std_fn(const Lower *cx, MsSpan name, bool require_external) {
  const MsCheckProgram *p = cx->program;
  for (size_t id = 1; id < p->symbols.len; id++) {
    const MsSymbol *sym = &p->symbols.ptr[id];
    if (sym->decl != NULL && sym->decl->kind == MS_D_FN && (!require_external || sym->decl->u.fn.external) &&
        !ms_check_is_user_module(p, sym->module) && ms_span_equal(ms_names_span(p->names, sym->name), name)) return sym;
  }
  return NULL;
}
void fn_note_value_type(LowerFn *fn, const MirValue *args, uint32_t nargs) {
  fn->native_value_ty = MIR_NONE;
  for (uint32_t i = 0; i < nargs; i++) {
    const MirTy ty = fn_val_ty(fn, args[i]); const MirTyData *d = fn_ty_data(fn, ty);
    if (d->kind == MK_LIST || mir_ty_is_map_or_set(fn->cx->module, ty)) {
      fn->native_value_ty = d->kind == MK_LIST ? d->elem : (1 < d->nargs ? d->args[1] : MIR_NONE);
      return;
    }
  }
}
MirValue fn_move_out_of_scope(LowerFn *fn, MirValue value) {
  if (!fn_fresh_owner(fn, value)) value = fn_implicit_clone(fn, value, false);
  mir_b_disown(&fn->b, value);
  return value;
}
MirValue fn_spill_operand(LowerFn *fn, MirValue value, bool moved) {
  const MirTy ty = fn_val_ty(fn, value); const MirTyData *d = fn_ty_data(fn, ty);
  const bool by_addr = d->kind == MK_FN || d->kind == MK_IFACE || d->kind == MK_REF || (d->is_opt && !fn_drops(fn, ty)) || (d->kind == MK_OBJ && d->obj_class != MIR_OBJ_COLLECTION);
  return !mir_is_scalar(fn->cx->module, ty) && !by_addr ? value : mir_b_slot_with(&fn->b, ty, value, moved && fn_drops(fn, ty));
}
static bool is_plain_enum(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  if (!mir_tydata_is_alt(d)) return false;
  const MirAltDef *alt = &m->alts.ptr[d->id];
  for (uint32_t i = 0; i < alt->ncases; i++) if (alt->cases[i].nfields > 0) return false;
  return alt->ncases > 0;
}
static bool is_int_wrapper(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  return d->kind == MK_TYPE && m->type_defs.ptr[d->id].nfields == 1 && m->type_defs.ptr[d->id].fields[0].ty == MIR_INT;
}
static MirValue native_scalar(LowerFn *fn, MirValue op) {
  const MirTy ty = fn_val_ty(fn, op);
  if (is_int_wrapper(fn->cx->module, ty)) return mir_b_type_get(&fn->b, op, fn_ty_data(fn, ty)->id, 0, MIR_INT);
  return is_plain_enum(fn->cx->module, ty) ? mir_b_alt_tag(&fn->b, op) : op;
}
static bool has_raw_pair(LowerFn *fn, MirValue opt, MirValue *out) {
  const MirTyData *d = fn_ty_data(fn, fn_val_ty(fn, opt));
  if (!d->is_opt) return false;
  if (d->elem == MIR_STR) { out[0] = mir_b_opt_is_some(&fn->b, opt); out[1] = mir_b_slot_with(&fn->b, MIR_STR, mir_b_opt_get(&fn->b, opt, MIR_STR), false); return true; }
  if (d->elem != MIR_INT && d->elem != MIR_UINT64 && !is_int_wrapper(fn->cx->module, d->elem) && !is_plain_enum(fn->cx->module, d->elem)) return false;
  const MirValue pres = mir_b_opt_is_some(&fn->b, opt), pay = native_scalar(fn, mir_b_opt_get(&fn->b, opt, d->elem));
  out[0] = pres;
  out[1] = mir_b_select(&fn->b, pres, pay, fn_val_ty(fn, pay) == MIR_UINT64 ? mir_b_emit0(&fn->b, MOP_Const, (MirImm){.tag = MI_INT, .i = 0}, MIR_UINT64) : mir_b_iconst(&fn->b, 0));
  return true;
}
uint32_t fn_closure_thunk(LowerFn *fn, MirTy closure, bool replaces) {
  const MirTyData *t = mir_ty_data(fn->cx->module, closure);
  if (t->kind != MK_FN || t->nargs == 0 || t->nargs > 3) return MIR_NONE;
  const MirTy res = replaces ? t->args[0] : t->elem;
  MirParam params[4] = {{closure, MM_BORROW}, {MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b; mir_b_init(&b, fn->cx->module, mir_name(fn->cx->module, ms_span_of_text(replaces ? "sort.cmp.update" : "sort.cmp")), params, t->nargs + 1, replaces ? MIR_VOID : res);
  MirValue args[4], call[4]; mir_b_params(&b, args, t->nargs + 1); call[0] = args[0];
  for (uint32_t i = 0; i < t->nargs; i++) call[i + 1] = mir_b_load(&b, args[i + 1], t->args[i]);
  const MirValue ans = mir_b_emit(&b, MOP_Call, call, t->nargs + 1, mir_imm_none(), t->elem);
  if (!replaces) { mir_b_ret(&b, ans); return lower_b_finish(&b); }
  const bool owns = mir_needs_drop(fn->cx->module, res);
  if (owns) (void)mir_b_call_rt2(&b, lower_rt_extern(fn->cx, "msrt_slot_drop", (const MirParam[2]){{MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}}, 2, MIR_VOID, false), mir_b_type_desc(&b, res), args[1]);
  mir_b_store_or_put(&b, args[1], ans, owns); mir_b_ret(&b, mir_b_unit(&b));
  return lower_b_finish(&b);
}
MirValue fn_optional_from_status(LowerFn *fn, MsName name, MirValue *wanted, uint32_t count, MirTy ret, MirValue slot) {
  const MirValue st = mir_b_call_rt(&fn->b, fn_runtime_extern(fn, name, wanted, count, MIR_UINT8), wanted, count);
  const LowerPick pick = lower_pick_begin(&fn->b, mir_b_icmp(&fn->b, MCC_NE, st, fn_emit0(fn, MOP_Const, mir_imm_int(0), MIR_UINT8)), ret, MM_MOVE);
  const bool whole = fn->native_value_ty == ret; const MirTy pay = whole ? ret : fn_ty_data(fn, ret)->elem;
  const MirValue val = mir_b_load_or_take(&fn->b, slot, pay, fn_drops(fn, pay));
  lower_pick_else(&fn->b, &pick, whole ? val : mir_b_opt_some(&fn->b, val, ret));
  const MirValue res = lower_pick_end(&fn->b, &pick, mir_b_opt_none(&fn->b, ret));
  fn_own_if_drop(fn, res);
  return res;
}
static uint32_t find_native_source_fn(LowerFn *fn, const char *name) {
  const MsSymbol *sym = lower_find_std_fn(fn->cx, ms_span_of_text(name), false);
  if (sym == NULL || sym->native != MS_NATIVE_SOURCE) return MIR_NONE;
  const LowerTarget target = lower_symbol_target(fn->cx, (MsSymbolId)(sym - fn->cx->program->symbols.ptr));
  return lower_instance(fn->cx, &target, NULL, 0, &fn->subst);
}
MirValue fn_missing_value(LowerFn *fn, MsPos at) {
  const uint32_t build = find_native_source_fn(fn, "status_error_text");
  if (build == MIR_NONE) return fn_fail_val(fn, "`ok_or` without a cause needs core's Error builder");
  const MsSpan path = fn->cx->module->files.ptr[fn->file]; size_t base = path.len;
  while (base > 0 && path.ptr[base - 1] != '/' && path.ptr[base - 1] != '\\') base--;
  MsStrBuild said = ms_strbuild_new();
  ms_strbuild_printf(&said, "missing value at %.*s:%u", (int)(path.len - base), (const char *)(path.ptr + base), at.line);
  const MirValue text = fn_clone(fn, mir_b_str_lit(&fn->b, ms_strbuild_span(&said)), MIR_STR); ms_strbuild_free(&said);
  const MirValue err = mir_b_call(&fn->b, build, (const MirValue[4]){mir_b_str_cstr(&fn->b, "-"), fn_clone(fn, mir_b_str_cstr(&fn->b, "ENOENT"), MIR_STR), mir_b_str_cstr(&fn->b, ""), text}, 4);
  fn_own_result(fn, err);
  return err;
}
static bool is_presence_operand(LowerFn *fn, MirValue op) {
  const MirTyData *d = fn_ty_data(fn, fn_val_ty(fn, op));
  if (d->is_opt) return fn_ty_data(fn, d->elem)->kind != MK_PTR;
  if (d->kind != MK_TYPE) return false;
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[d->id];
  for (uint32_t f = 0; f < def->nfields; f++) if (!fn_ty_data(fn, def->fields[f].ty)->is_opt) return false;
  return def->nfields > 0;
}
static bool marshal_has_raw(LowerFn *fn, MirValue op, MirValue *wanted, uint32_t *count) {
  const MirTyData *rec = fn_ty_data(fn, fn_val_ty(fn, op));
  if (rec->kind != MK_TYPE) { if (!has_raw_pair(fn, op, &wanted[*count])) return false; *count += 2; return true; }
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[rec->id];
  for (uint32_t f = 0; f < def->nfields; f++) {
    if (*count + 4 > MAX_NATIVE_PARAMS || !has_raw_pair(fn, mir_b_type_get(&fn->b, op, rec->id, f, def->fields[f].ty), &wanted[*count])) return false;
    *count += 2;
  }
  return true;
}
static MirValue checked_payload(LowerFn *fn, bool has_out, MirValue slot, MirTy ty, bool takes) {
  const MirValue v = has_out ? mir_b_load_or_take(&fn->b, slot, ty, takes) : mir_b_unit(&fn->b);
  fn_own_if_drop(fn, v); fn_unwind_site(fn, v); fn_disown_if_drop(fn, v);
  return v;
}
bool fn_status_call(LowerFn *fn, MsName name, uint32_t module, const MirValue *args, uint32_t nargs, MirTy ret, const StatusGeneric *generic, MirValue *out) {
  uint32_t alt = 0;
  if (module >= fn->cx->program->modules.len || ms_check_is_user_module(fn->cx->program, module) || !lower_result_def(fn->cx->module, ret, &alt) || nargs + 2 > MAX_NATIVE_PARAMS) return false;
  const MirCaseDef *okc = &fn->cx->module->alts.ptr[alt].cases[0];
  MirTy payload_ty = okc->nfields > 0 ? okc->fields[0].ty : MIR_VOID;
  const MirTy ok_ty = payload_ty; const bool ends = fn_ty_data(fn, ok_ty)->is_opt, shaped = generic != NULL && generic->type_arg != MIR_NONE;
  if (ends) payload_ty = fn_ty_data(fn, ok_ty)->elem;
  const bool has_out = payload_ty != MIR_VOID, scratch_out = !has_out && shaped;
  const uint32_t error_fn = find_native_source_fn(fn, "msstd_status_error");
  if (error_fn == MIR_NONE) return false;
  MirValue wanted[MAX_NATIVE_PARAMS]; uint32_t count = 0, src = 0, shape_at = MAX_NATIVE_PARAMS;
  bool described = generic == NULL || !generic->lists; fn->native_moves = 0;
  if (shaped) shape_at = count++;
  for (uint32_t at = 0; at < nargs; at++) {
    const bool by_addr = shaped && src < nargs && (generic->by_address >> src & 1u) != 0;
    if (count + 4 > MAX_NATIVE_PARAMS || src >= nargs) return false;
    if (!by_addr && is_presence_operand(fn, args[src])) { if (!marshal_has_raw(fn, args[src++], wanted, &count)) return false; }
    else if (by_addr) { wanted[count++] = mir_b_slot_with(&fn->b, fn_val_ty(fn, args[src]), args[src], false); src++; }
    else {
      if (src < 32 && (fn->native_arg_moves >> src & 1u) != 0 && count < 32 && fn_val_drops(fn, args[src])) fn->native_moves |= 1u << count;
      wanted[count++] = native_scalar(fn, args[src]);
      if (!described && fn_ty_data(fn, fn_val_ty(fn, args[src]))->kind == MK_LIST) { wanted[count++] = mir_b_type_desc(&fn->b, fn_ty_data(fn, fn_val_ty(fn, args[src]))->elem); described = true; }
      src++;
    }
  }
  if (src != nargs) return false;
  if (shape_at != MAX_NATIVE_PARAMS) wanted[shape_at] = fn_shape(fn, generic->type_arg);
  const MirValue out_slot = has_out ? mir_b_slot(&fn->b, payload_ty) : MIR_NONE;
  if (has_out) wanted[count++] = out_slot;
  if (scratch_out) wanted[count++] = mir_b_slot(&fn->b, MIR_INT);
  const MirValue err_slot = mir_b_slot(&fn->b, MIR_STR); wanted[count++] = err_slot;
  const MirValue st = mir_b_call_rt(&fn->b, fn_runtime_extern(fn, name, wanted, count, MIR_UINT8), wanted, count);
  const MirValue zero = fn_emit0(fn, MOP_Const, mir_imm_int(0), MIR_UINT8);
  MirValue failed = mir_b_icmp(&fn->b, MCC_NE, st, zero);
  if (ends) failed = mir_b_emit2(&fn->b, MOP_And, failed, mir_b_icmp(&fn->b, MCC_NE, st, fn_emit0(fn, MOP_Const, mir_imm_int(MS_STATUS_NONE), MIR_UINT8)), mir_imm_none(), MIR_BOOL);
  const LowerPick outer = lower_pick_begin(&fn->b, failed, ret, MM_MOVE);
  const MirValue err = mir_b_call(&fn->b, error_fn, (const MirValue[2]){st, err_slot}, 2);
  fn_unwind_site(fn, err);
  lower_pick_else(&fn->b, &outer, fn_emit1(fn, MOP_AltNew, err, mir_imm_case(alt, 1), ret));
  const bool takes = fn_drops(fn, payload_ty); MirValue succ;
  if (ends) {
    const LowerPick in = lower_pick_begin(&fn->b, mir_b_icmp(&fn->b, MCC_EQ, st, zero), ret, MM_MOVE);
    lower_pick_else(&fn->b, &in, fn_emit1(fn, MOP_AltNew, mir_b_opt_some(&fn->b, checked_payload(fn, has_out, out_slot, payload_ty, takes), ok_ty), mir_imm_case(alt, 0), ret));
    fn_unwind_site(fn, MIR_NONE);
    succ = lower_pick_end(&fn->b, &in, fn_emit1(fn, MOP_AltNew, mir_b_opt_none(&fn->b, ok_ty), mir_imm_case(alt, 0), ret));
  } else succ = fn_emit1(fn, MOP_AltNew, checked_payload(fn, has_out, out_slot, payload_ty, takes), mir_imm_case(alt, 0), ret);
  const MirValue res = lower_pick_end(&fn->b, &outer, succ);
  fn->sited = res + 1; fn_own_if_drop(fn, res);
  if (fn->native_view_of != 0 && name == fn->native_view_of) FN_PUSH(fn, fn->native_views, fn->nnative_views, fn->cnative_views, res);
  return *out = res, true;
}

static MirTy vararg_promoted(MirTy ty) {
  return (ty == MIR_INT8 || ty == MIR_INT16 || ty == MIR_UINT8 || ty == MIR_UINT16) ? MIR_INT32 : ty == MIR_FLOAT32 ? MIR_FLOAT : ty;
}
static uint32_t runtime_function(LowerFn *fn, const MsSymbol *sym, MirTy ret, MsTy call_ty) {
  const MsTyTable *t = &fn->cx->program->types;
  const bool var = sym->decl != NULL && sym->decl->kind == MS_D_FN && sym->decl->u.fn.variadic;
  const MsTy sig_ty = var ? call_ty : sym->ty; const uint32_t n = (uint32_t)ms_ty_param_count(t, sig_ty);
  const MsTyParam *ps = ms_ty_params(t, sig_ty);
  MirParam *mp = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, (size_t)n + 1);
  for (uint32_t i = 0; i < n; i++) {
    MirTy ty = (ps[i].flags & MS_PARAM_VAR) != 0 ? MIR_PTR : fn_type(fn, ps[i].ty);
    if (var && i >= ms_ty_param_count(t, sym->ty)) ty = vararg_promoted(ty);
    mp[i] = (MirParam){ty, (uint8_t)((ps[i].flags & MS_PARAM_MOVE) != 0 ? MM_MOVE : MM_BORROW)};
  }
  const MsName name = mir_name(fn->cx->module, ms_names_span(fn->cx->program->names, sym->name));
  const MsSpan sn = ms_names_span(&fn->cx->module->names, name);
  const bool bundled = sym->decl != NULL && !ms_check_is_user_module(fn->cx->program, sym->module);
  const bool view_ret = ms_own_result_is_borrowed(fn->cx->program, sym->module, sym->decl->id) &&
                        ms_ty_ref_is_itself(t, ms_ty_result(t, sig_ty));
  const MirExtern def = {.name = name, .params = mp, .nparams = n, .ret = ret,
                         .fresh = bundled && fn_drops(fn, ret) && !view_ret &&
                                  ms_own_result_borrow_mask(fn->cx->program, sym->module, sym->decl->id) == 0,
                         .views = bundled && view_ret && n > 0,
                         .variadic = var, .nfixed = var ? (uint32_t)ms_ty_param_count(t, sym->ty) : n,
                         .role = (uint8_t)fn_native_role(fn->cx->module, sn, n > 0 ? mp[0].ty : MIR_VOID),
                         .c_abi = !ms_span_starts_with_text(sn, "msrt_") && !ms_span_starts_with_text(sn, "msstd_")};
  return mir_extern_intern(fn->cx->module, &def);
}
static MirValue embedded_bytes(LowerFn *fn, const MsExpr *expr) {
  if (expr->u.call.args.len != 1 || expr->u.call.args.ptr[0].value->kind != MS_E_TEXT || expr->u.call.args.ptr[0].value->u.text.len > 1) return MIR_NONE;
  const MsExpr *text = expr->u.call.args.ptr[0].value;
  const MsSpan enc = text->u.text.len == 0 ? ms_span_of_text("") : text->u.text.ptr[0].lit;
  MsStrBuild dec = ms_strbuild_new(); uint32_t bits = 0; int held = 0;
  for (size_t i = 0; i < enc.len && enc.ptr[i] != '='; i++) {
    const uint8_t c = enc.ptr[i];
    const int d = (c >= 'A' && c <= 'Z') ? c - 'A' : (c >= 'a' && c <= 'z') ? c - 'a' + 26 : (c >= '0' && c <= '9') ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
    if (d < 0) return ms_strbuild_free(&dec), fn_fail_val(fn, "an embedded file is not base64 text");
    bits = bits << 6 | (uint32_t)d; held += 6;
    if (held >= 8) { held -= 8; ms_strbuild_append_byte(&dec, (uint8_t)(bits >> held & 0xffu)); }
  }
  const MsSpan bytes = ms_strbuild_span(&dec);
  uint8_t *stored = ms_arena_alloc_array(&fn->cx->module->arena, 1, 1, bytes.len + 1);
  __builtin_memcpy(stored, bytes.ptr, bytes.len);
  const MirValue data = lower_bytes_blob(fn, ms_span_of(stored, bytes.len));
  ms_strbuild_free(&dec);
  return fn_clone(fn, data, MIR_BYTES);
}

MirValue fn_extern_call(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret) {
  const MsSymbolId id = fn_symbol_at(fn->cx, call->callee.decl);
  if (id == 0 || fn->cx->program->symbols.ptr[id].native != MS_NATIVE_EXTERN) return fn_fail_val(fn, "this callee is not lowered yet (reference kind %d)", (int)call->callee.kind);
  const MsSymbol *sym = &fn->cx->program->symbols.ptr[id];
  const MsName name = mir_name(fn->cx->module, ms_names_span(fn->cx->program->names, sym->name));
  const MsSpan sn = ms_names_span(&fn->cx->module->names, name);
  if (ms_span_is_text(sn, "msstd_embed_bytes")) return embedded_bytes(fn, expr);
  MirValue checked = MIR_NONE; fn->native_arg_moves = fn_arg_move_mask(call, 0);
  StatusGeneric gen = {.type_arg = call->type_arg_count == 1 ? fn_type(fn, call->type_args[0]) : MIR_NONE};
  const MsTyTable *t = &fn->cx->program->types;
  const size_t dn = ms_ty_param_count(t, call->callee_ty), extra = call->arg_count >= dn ? call->arg_count - dn : call->arg_count;
  const MsTyParam *dp = ms_ty_params(t, call->callee_ty);
  for (uint32_t i = 0; gen.type_arg != MIR_NONE && i < call->arg_count && i < 32 && dn > 0; i++) {
    if (ms_ty_row(t, dp[i >= extra ? i - extra : 0].ty)->kind == MS_TY_VARIABLE) gen.by_address |= 1u << i;
  }
  if (sym->decl != NULL && sym->decl->kind == MS_D_FN && sym->decl->u.fn.variadic) {
    MirValue *prom = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, (size_t)call->arg_count + 1);
    const uint32_t fixed = (uint32_t)ms_ty_param_count(t, sym->ty);
    for (uint32_t i = 0; i < call->arg_count; i++) {
      const MirTy ty = fn_val_ty(fn, args[i]), wide = i < fixed ? ty : vararg_promoted(ty);
      prom[i] = wide == ty ? args[i] : fn_emit1(fn, MOP_Conv, args[i], mir_imm_none(), wide);
    }
    args = prom;
  }
  fn->native_view_of = ms_own_declared_view_result(fn->cx->program, &call->callee) ? name : 0;
  const bool status = fn_status_call(fn, name, sym->module, args, call->arg_count, ret, &gen, &checked);
  fn->native_arg_moves = 0;
  if (status) return checked;
  fn->native_arg_moves = fn_arg_move_mask(call, 0);
  const bool decl = fn_declared_generic_call(fn, name, args, call->arg_count, ret, call->type_arg_count > 0 ? fn_type(fn, call->type_args[0]) : MIR_NONE, &checked);
  fn->native_arg_moves = 0;
  if (decl) return checked;
  const MirTyData *rd = fn_ty_data(fn, ret);
  if (sym->module < fn->cx->program->modules.len && !ms_check_is_user_module(fn->cx->program, sym->module) &&
      rd->is_opt && fn_ty_data(fn, rd->elem)->kind != MK_PTR && !lower_result_def(fn->cx->module, ret, NULL) && call->arg_count + 1 <= MAX_NATIVE_PARAMS) {
    MirValue wanted[MAX_NATIVE_PARAMS];
    for (uint32_t i = 0; i < call->arg_count; i++) wanted[i] = native_scalar(fn, args[i]);
    const MirValue slot = mir_b_slot(&fn->b, rd->elem); wanted[call->arg_count] = slot;
    fn->native_value_ty = MIR_NONE;
    return fn_optional_from_status(fn, name, wanted, call->arg_count + 1, ret, slot);
  }
  MsTy einner = MS_TY_NONE; bool is_last = false;
  if (fn_c_errno_info(fn, ms_facts_type(fn->facts, expr->id), &einner, &is_last)) {
    const MirValue raw = mir_b_call_rt(&fn->b, runtime_function(fn, sym, fn_type(fn, einner), call->callee_ty), args, call->arg_count);
    const uint32_t eext = mir_extern_get(fn->cx->module, ms_span_of_text(is_last ? "msrt_c_last_error" : "msrt_c_errno"), NULL, 0, is_last ? MIR_UINT32 : MIR_INT32, false, MR_NONE);
    return fn_emit2(fn, MOP_TypeNew, raw, mir_b_call_rt(&fn->b, eext, NULL, 0), mir_imm_type(fn_ty_data(fn, ret)->id), ret);
  }
  const uint32_t external = runtime_function(fn, sym, ret, call->callee_ty);
  if (fn_inline_scalar_name(fn, sn, args, call->arg_count, ret, &checked) == 1) return checked;
  MirValue scalars[MAX_NATIVE_PARAMS];
  const bool by_sig = !ms_check_is_user_module(fn->cx->program, sym->module) && call->arg_count <= MAX_NATIVE_PARAMS;
  bool retyped = false;
  for (uint32_t i = 0; by_sig && i < call->arg_count; i++) {
    scalars[i] = (call->args[i].flags & MS_PARAM_VAR) == 0 ? native_scalar(fn, args[i]) : args[i];
    retyped |= scalars[i] != args[i];
  }
  const MirValue res = mir_b_call_rt(&fn->b, retyped ? fn_runtime_extern(fn, name, scalars, call->arg_count, ret) : external, by_sig ? scalars : args, call->arg_count);
  fn_own_result(fn, res);
  return res;
}

const char *fn_native_repr(MsSpan type) {
  static const struct { const char *name, *val; } R[] = {
      {"BigInt", "value"}, {"Bytes", "bytes_buffer"}, {"Decimal", "inline24"}, {"Map", "collection"}, {"Set", "collection"},
  };
  for (size_t i = 0; i < MS_COUNT_OF(R); i++) if (ms_span_is_text(type, R[i].name)) return R[i].val;
  return NULL;
}
bool fn_shape_native(MsSpan name) { return ms_span_is_text(name, "msstd_value_text") || ms_span_is_text(name, "msstd_value_to_string"); }

MirRole fn_native_role(const MirModule *m, MsSpan name, MirTy first) {
  const bool set = ms_span_is_text(name, "msrt_set_contains");
  const bool map = ms_span_is_text(name, "msrt_map_contains") || ms_span_is_text(name, "msrt_map_get") || ms_span_is_text(name, "msrt_map_get_ptr");
  const MirTyData *d = mir_ty_data(m, first);
  if ((set || map) && mir_ty_is_map_or_set(m, first)) {
    if (set && d->nargs == 1) return d->args[0] == MIR_INT ? MR_SET_PROBE_INT : d->args[0] == MIR_STR ? MR_SET_PROBE_STR : MR_NONE;
    if (map && d->nargs == 2 && (!ms_span_is_text(name, "msrt_map_get") || d->args[1] == MIR_INT || d->args[1] == MIR_FLOAT)) {
      return d->args[0] == MIR_INT ? MR_MAP_PROBE_INT : d->args[0] == MIR_STR ? MR_MAP_PROBE_STR : MR_NONE;
    }
    return MR_NONE;
  }
  static const struct { const char *name; MirRole role; } T[] = {
      {"msrt_panic", MR_POSTS_FAULT}, {"msrt_bytesbuilder_append", MR_BYTES_APPEND}, {"msrt_bytes_concat", MR_BYTES_CONCAT},
      {"msrt_bytes_read_word", MR_BYTES_READ_WORD}, {"msrt_bytes_index_of_byte", MR_BYTES_INDEX_OF_BYTE}, {"msrt_string_parse_int", MR_STRING_PARSE_INT},
      {"msrt_string_contains", MR_STRING_CONTAINS}, {"msrt_string_eq", MR_STRING_EQ}, {"msrt_string_compare", MR_STRING_COMPARE},
      {"msrt_string_starts_with", MR_STRING_STARTS_WITH}, {"msrt_string_ends_with", MR_STRING_ENDS_WITH}, {"msrt_string_slice", MR_STRING_SLICE},
      {"msrt_string_scalar_at", MR_STRING_SCALAR_AT}, {"msrt_string_to_bytes", MR_STRING_TO_BYTES}, {"msrt_bytesbuilder_reserve", MR_BYTES_RESERVE},
  };
  for (size_t i = 0; i < MS_COUNT_OF(T); i++) if (ms_span_is_text(name, T[i].name)) return T[i].role;
  return MR_NONE;
}
