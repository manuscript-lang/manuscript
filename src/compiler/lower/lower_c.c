/* compiler/lower/lower_c.c: @std/c.ms operations: C pointers, unaligned C-layout loads/stores, C arrays, unions, CFn callbacks. */
#include "compiler/lower/lower_internal.h"

#include "base/alloc.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_c_abi.h"

static uint32_t fn_c_value_size(MirTy ty) {
  static const uint8_t C_SIZE[MIR_BUILTIN_TYPES] = {
      [MIR_BOOL] = 1,   [MIR_INT8] = 1,  [MIR_UINT8] = 1,
      [MIR_INT16] = 2,  [MIR_UINT16] = 2,
      [MIR_INT32] = 4,  [MIR_UINT32] = 4, [MIR_FLOAT32] = 4,
      [MIR_INT] = 8,    [MIR_UINT64] = 8, [MIR_FLOAT] = 8, [MIR_PTR] = 8,
  };
  return ty < MIR_BUILTIN_TYPES ? C_SIZE[ty] : 0;
}

static uint32_t c_scalar_size(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  return (d->kind == MK_OPT && d->elem == MIR_PTR) ? 8u : fn_c_value_size(ty);
}

static MirMemLayout c_element_layout(LowerFn *fn, MirTy ty) {
  const uint32_t scalar = c_scalar_size(fn->cx->module, ty);
  if (scalar != 0) return (MirMemLayout){scalar, scalar};
  if (!mir_is_c_struct(fn->cx->module, ty)) return (MirMemLayout){0, 0};
  MirLayouts layouts;
  mir_layouts_init(&layouts, fn->cx->module);
  const MirMemLayout layout = mir_c_layout(&layouts, ty, NULL);
  mir_layouts_free(&layouts);
  return layout;
}

static MirTy leaf_mir_ty(MirLeaf leaf) {
  static const MirTy LEAF_TY[MIR_LEAF_COUNT] = {
      [MIR_LEAF_I64] = MIR_INT,     [MIR_LEAF_F64] = MIR_FLOAT,   [MIR_LEAF_I8] = MIR_BOOL,
      [MIR_LEAF_N8] = MIR_INT8,     [MIR_LEAF_N16] = MIR_INT16,   [MIR_LEAF_N32] = MIR_INT32,
      [MIR_LEAF_U8] = MIR_UINT8,    [MIR_LEAF_U16] = MIR_UINT16,  [MIR_LEAF_U32] = MIR_UINT32,
      [MIR_LEAF_F32] = MIR_FLOAT32, [MIR_LEAF_PTR] = MIR_PTR,
  };
  return leaf < MIR_LEAF_COUNT ? LEAF_TY[leaf] : MIR_INT;
}

static MirValue ptr_offset(LowerFn *fn, MirValue base, uint32_t offset) {
  return offset == 0 ? base : fn_emit2(fn, MOP_PtrAdd, base, mir_b_iconst(&fn->b, (int64_t)offset), mir_imm_none(), MIR_PTR);
}

static MirValue c_load_val(LowerFn *fn, MirValue ptr, MirTy ty);

/* Transfers a C struct between `ptr` (C layout, unaligned) and `ms_slot` (MIR layout). */
static void c_struct_xfer(LowerFn *fn, MirValue ptr, MirValue ms_slot, MirTy ty, bool is_load) {
  MirLayouts layouts;
  mir_layouts_init(&layouts, fn->cx->module);
  const MsSpan leaves = mir_leaves(&layouts, ty);
  uint32_t *c_offs = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  uint32_t *ms_offs = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(&layouts, ty, c_offs);
  (void)mir_mem_layout(leaves, ms_offs);
  for (size_t i = 0; i < leaves.len; i++) {
    const MirTy lty = leaf_mir_ty((MirLeaf)leaves.ptr[i]);
    const MirValue c_addr = ptr_offset(fn, ptr, c_offs[i]), ms_addr = ptr_offset(fn, ms_slot, ms_offs[i]);
    if (is_load) {
      mir_b_store(&fn->b, ms_addr, c_load_val(fn, c_addr, lty));
    } else {
      const MirValue lv = mir_b_load(&fn->b, ms_addr, lty);
      (void)mir_b_emit2(&fn->b, MOP_Store, c_addr, lv, (MirImm){.b = 1}, MIR_NONE);
    }
  }
  ms_free(c_offs);
  ms_free(ms_offs);
  mir_layouts_free(&layouts);
}

/* Reads a scalar C value or C struct from `ptr` using unaligned loads (`imm.b = 1`), normalizing Bool with `!= 0`. */
static MirValue c_load_val(LowerFn *fn, MirValue ptr, MirTy ty) {
  if (ty == MIR_BOOL) {
    const MirValue byte = fn_emit1(fn, MOP_Load, ptr, (MirImm){.tag = MI_TY, .a = MIR_UINT8, .b = 1}, MIR_UINT8);
    return fn_emit2(fn, MOP_ICmp, byte, fn_emit0(fn, MOP_IConst, mir_imm_int(0), MIR_UINT8), mir_imm_cc(MCC_NE), MIR_BOOL);
  }
  if (c_scalar_size(fn->cx->module, ty) != 0) return fn_emit1(fn, MOP_Load, ptr, (MirImm){.tag = MI_TY, .a = ty, .b = 1}, ty);
  if (!mir_is_c_struct(fn->cx->module, ty)) return fn_fail_val(fn, "Ptr.get needs a C value or C struct");
  const MirValue ms_slot = mir_b_slot(&fn->b, ty);
  c_struct_xfer(fn, ptr, ms_slot, ty, true);
  return mir_b_load(&fn->b, ms_slot, ty);
}

/* Writes a scalar C value or C struct `val` to `ptr` using unaligned stores (`imm.b = 1`). */
static bool c_store_val(LowerFn *fn, MirValue ptr, MirValue val, MirTy ty) {
  if (c_scalar_size(fn->cx->module, ty) != 0) {
    return (void)mir_b_emit2(&fn->b, MOP_Store, ptr, val, (MirImm){.b = 1}, MIR_NONE), true;
  }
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

static MirValue non_null_sentinel(LowerFn *fn, MirValue raw) {
  const MirValue sentinel = ptr_offset(fn, mir_b_ptr_null(&fn->b), 16);
  return mir_b_select(&fn->b, mir_b_ptr_is_null(&fn->b, raw), sentinel, raw);
}

static MirValue list_or_bytes_data_ptr(LowerFn *fn, MirValue arg) {
  return non_null_sentinel(fn, fn_emit2(fn, MOP_ListAddrU, arg, mir_b_iconst(&fn->b, 0), mir_imm_none(), MIR_PTR));
}

/* Returns the symbol name if `owner` is a `type` declared in `@std/c.ms`. */
static bool c_module_type_name(const LowerFn *fn, MsTy owner, MsSpan *name_out) {
  const MsCheckProgram *program = fn->cx->program;
  const MsTyTable *types = &program->types;
  if (owner == MS_TY_NONE || ms_ty_kind(types, owner) != MS_TY_TYPE) return false;
  const MsTyRow *row = ms_ty_row(types, owner);
  const MsDef *def = row->def != 0 ? ms_defs_get(&program->defs, row->def) : NULL;
  if (def == NULL || def->symbol == 0) return false;
  const MsSymbol *sym = &program->symbols.ptr[def->symbol];
  if (!lower_name_is(fn->cx, program->modules.ptr[sym->module].id, "@std/c.ms")) return false;
  if (name_out != NULL) *name_out = ms_names_span(program->names, sym->name);
  return true;
}

bool fn_is_c_memory(LowerFn *fn, MsTy owner) {
  MsSpan name;
  return c_module_type_name(fn, owner, &name) && ms_span_is_text(name, "CMemory");
}

static MirValue c_pointer_method(LowerFn *fn, MsSpan type_name, const MirValue *args, uint32_t argc) {
  if (argc != 1) return fn_fail_val(fn, ".pointer() expects 1 argument (self)");
  const MirTyData *sd = fn_val_ty(fn, args[0]) != MIR_NONE ? fn_ty_data(fn, fn_val_ty(fn, args[0])) : NULL;
  const bool is_cmem = ms_span_is_text(type_name, "CMemory");
  const uint32_t fidx = is_cmem ? 1u : 0u;
  if (sd == NULL || sd->kind != MK_TYPE || fn->cx->module->type_defs.ptr[sd->id].nfields <= fidx) {
    return fn_fail_val(fn, ".pointer() receiver has no fields");
  }
  const MirValue field = mir_b_type_get(&fn->b, args[0], sd->id, fidx, fn->cx->module->type_defs.ptr[sd->id].fields[fidx].ty);
  if (!is_cmem) return list_or_bytes_data_ptr(fn, field);
  LowerPick pick = lower_pick_begin(&fn->b, mir_b_opt_is_some(&fn->b, field), MIR_PTR, MM_BORROW);
  lower_pick_else(&fn->b, &pick, mir_b_opt_get(&fn->b, field, MIR_PTR));
  return lower_pick_end(&fn->b, &pick, ptr_offset(fn, mir_b_ptr_null(&fn->b), 16));
}

/* A subscript or length that is a UInt as the Int the index operations read; the same word. */
static MirValue c_as_int(LowerFn *fn, MirValue value) {
  return fn_val_ty(fn, value) == MIR_UINT64 ? mir_b_emit1(&fn->b, MOP_Conv, value, mir_imm_none(), MIR_INT) : value;
}

static MirValue c_ptr_at(LowerFn *fn, MirValue base, MirValue index, MirTy elem_ty, uint32_t *size_out) {
  const uint32_t bytes = c_element_layout(fn, elem_ty).size;
  if (size_out != NULL) { *size_out = bytes; if (bytes == 0) return MIR_NONE; }
  index = c_as_int(fn, index);
  return fn_emit2(fn, MOP_PtrAdd, base, mir_b_binop(&fn->b, MOP_IMul, index, mir_b_iconst(&fn->b, (int64_t)bytes)), mir_imm_none(), MIR_PTR);
}

static MirValue c_memory_at(LowerFn *fn, MirValue memory, MirValue index, MirTy elem_ty) {
  const MirTyData *data = fn_ty_data(fn, fn_val_ty(fn, memory));
  if (data->kind != MK_TYPE || fn->cx->module->type_defs.ptr[data->id].nfields < 2) {
    return fn_fail_val(fn, "CMemory has no `len` and `raw` fields");
  }
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[data->id];
  const MirValue length = c_as_int(fn, mir_b_type_get(&fn->b, memory, data->id, 0, def->fields[0].ty));
  const MirValue raw = mir_b_type_get(&fn->b, memory, data->id, 1, def->fields[1].ty);
  const MirValue checked = fn_checked_emit2(fn, MOP_BoundsChk, c_as_int(fn, index), length, mir_imm_none(), MIR_INT);
  return c_ptr_at(fn, mir_b_opt_get(&fn->b, raw, MIR_PTR), checked, elem_ty, NULL);
}

MirValue fn_c_memory_get(LowerFn *fn, MirValue memory, MirValue index, MirTy elem_ty) {
  const MirValue addr = c_memory_at(fn, memory, index, elem_ty);
  return addr == MIR_NONE ? MIR_NONE : c_load_val(fn, addr, elem_ty);
}

bool fn_is_raw_function(LowerFn *fn, MsSymbolId id) {
  const MsCheckProgram *program = fn->cx->program;
  return lower_name_is(fn->cx, program->modules.ptr[program->symbols.ptr[id].module].id, "@std/internal/raw.ms");
}

/* @std/internal/raw.ms: each operation is one plain MIR op over a slot of `T` in MIR layout. */
MirValue fn_raw_function(LowerFn *fn, MsSymbolId id, const MsExpr *expr, const MsCall *call, const MirValue *args, uint32_t argc) {
  const MsSpan name = ms_names_span(fn->cx->program->names, fn->cx->program->symbols.ptr[id].name);
  if (ms_span_is_text(name, "raw_index") && argc == 2) {
    const MirValue checked = fn_checked_emit2(fn, MOP_BoundsChk, c_as_int(fn, args[0]), c_as_int(fn, args[1]), mir_imm_none(), MIR_INT);
    return mir_b_emit1(&fn->b, MOP_Conv, checked, mir_imm_none(), MIR_UINT64);
  }
  MirLayouts layouts;
  if ((ms_span_is_text(name, "raw_parts") || ms_span_is_text(name, "raw_set_parts")) && expr != NULL && call != NULL && call->type_arg_count == 2) {
    /* The bytes of a value read as another type of the same size, and written back over the place they came from. */
    const bool set = argc == 2;
    const MirTy whole = fn_type(fn, call->type_args[0]), parts = fn_type(fn, call->type_args[1]);
    mir_layouts_init(&layouts, fn->cx->module);
    const bool same = mir_type_mem(&layouts, whole).size == mir_type_mem(&layouts, parts).size;
    mir_layouts_free(&layouts);
    if (!same || mir_needs_drop(fn->cx->module, parts)) return fn_fail_val(fn, "`%.*s` needs two types of one size, the second with nothing to drop", (int)name.len, (const char *)name.ptr);
    const MirValue slot = mir_b_slot(&fn->b, set ? parts : whole);
    mir_b_store(&fn->b, slot, args[set ? 1 : 0]);
    if (!set) return mir_b_load(&fn->b, slot, parts);
    const MsExpr *place = expr->u.call.args.ptr[0].value;
    MirValue old = MIR_NONE;
    if (!fn_take_place(fn, place, &old)) return MIR_NONE;
    return fn_put_place(fn, place, mir_b_take(&fn->b, slot, whole)) ? mir_b_unit(&fn->b) : MIR_NONE;
  }
  if (call == NULL || call->type_arg_count != 1) return fn_fail_val(fn, "`%.*s` needs its element type", (int)name.len, (const char *)name.ptr);
  const MirTy elem = fn_type(fn, call->type_args[0]);
  if (ms_span_is_text(name, "raw_take") && argc == 1) { const MirValue taken = mir_b_take(&fn->b, args[0], elem); fn_own_if_drop(fn, taken); return taken; }
  if (ms_span_is_text(name, "raw_view") && argc == 1) return mir_b_load(&fn->b, args[0], elem);
  if (ms_span_is_text(name, "raw_put") && argc == 2) {
    /* The slot becomes the value's owner, as a list element's slot does. */
    return mir_b_store_or_put(&fn->b, args[0], args[1], mir_needs_drop(fn->cx->module, elem)), mir_b_unit(&fn->b);
  }
  mir_layouts_init(&layouts, fn->cx->module);
  const int64_t bytes = (int64_t)mir_type_mem(&layouts, elem).size;
  mir_layouts_free(&layouts);
  if (ms_span_is_text(name, "raw_size") && argc == 0) return fn_emit0(fn, MOP_IConst, mir_imm_int(bytes), MIR_UINT64);
  if (ms_span_is_text(name, "raw_at") && argc == 2) {
    const MirValue base = fn_val_ty(fn, args[0]) == MIR_PTR ? args[0] : mir_b_opt_get(&fn->b, args[0], MIR_PTR);
    return fn_emit2(fn, MOP_PtrAdd, base, mir_b_binop(&fn->b, MOP_IMul, c_as_int(fn, args[1]), mir_b_iconst(&fn->b, bytes)), mir_imm_none(), MIR_PTR);
  }
  return fn_fail_val(fn, "@std/internal/raw.ms declares `%.*s`, which has no lowering", (int)name.len, (const char *)name.ptr);
}

bool fn_is_c_function(LowerFn *fn, MsSymbolId id) {
  const MsCheckProgram *program = fn->cx->program;
  return lower_name_is(fn->cx, program->modules.ptr[program->symbols.ptr[id].module].id, "@std/c.ms");
}

MirValue fn_c_function(LowerFn *fn, MsSymbolId id, const MsExpr *expr, const MsCall *call, const MirValue *args,
                       uint32_t argc, MirTy ret) {
  const MsSpan name = ms_names_span(fn->cx->program->names, fn->cx->program->symbols.ptr[id].name);
  if ((ms_span_is_text(name, "c_size") || ms_span_is_text(name, "c_align")) && call != NULL && call->type_arg_count >= 1) {
    const MirMemLayout layout = c_element_layout(fn, fn_type(fn, call->type_args[0]));
    const uint32_t v = ms_span_is_text(name, "c_size") ? layout.size : layout.align;
    if (v == 0) return fn_fail_val(fn, "`%.*s` needs a C value or C struct", (int)name.len, (const char *)name.ptr);
    return ret == MIR_UINT64 ? mir_b_emit0(&fn->b, MOP_IConst, (MirImm){.tag = MI_INT, .i = (int64_t)v}, MIR_UINT64) : mir_b_iconst(&fn->b, (int64_t)v);
  }
  if (ms_span_is_text(name, "const_ptr_at") && argc == 2 && call != NULL && call->type_arg_count >= 1) {
    uint32_t bytes = 0;
    const MirValue shifted = c_ptr_at(fn, args[0], args[1], fn_type(fn, call->type_args[0]), &bytes);
    if (bytes == 0) return fn_fail_val(fn, "`%.*s` needs a C value or C struct", (int)name.len, (const char *)name.ptr);
    return shifted;
  }
  if ((ms_span_is_text(name, "bytes_ptr") || ms_span_is_text(name, "list_ptr")) && argc == 1) return list_or_bytes_data_ptr(fn, args[0]);
  if ((ms_span_is_text(name, "pointer_to") || ms_span_is_text(name, "const_pointer_to")) && argc == 1) {
    const MirTy val_ty = fn_val_ty(fn, args[0]);
    const MirValue slot = c_store_to_slot(fn, args[0], val_ty);
    if (slot == MIR_NONE) return MIR_NONE;
    const MsExpr *place = expr != NULL && expr->u.call.args.len >= 1 ? expr->u.call.args.ptr[0].value : NULL;
    if (ms_span_is_text(name, "pointer_to") && place != NULL) {
      if (fn->nc_writebacks >= 16) return fn_fail_val(fn, "too many pointer_to arguments in one call");
      fn->c_writebacks[fn->nc_writebacks].place = place;
      fn->c_writebacks[fn->nc_writebacks].slot = slot;
      fn->c_writebacks[fn->nc_writebacks].ty = val_ty;
      fn->nc_writebacks++;
    }
    return slot;
  }
  return fn_fail_val(fn, "@std/c.ms declares `%.*s`, which has no lowering", (int)name.len, (const char *)name.ptr);
}

bool fn_c_native_call(LowerFn *fn, MsTy receiver, MsSpan operation, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MsTyTable *types = &fn->cx->program->types;
  if (fn_is_c_ptr_builtin(types, receiver) || ms_ty_is(types, receiver, MS_BUILTIN_CFn)) {
    if (ms_span_is_text(operation, "read") && argc == 1) *out = c_load_val(fn, args[0], ret);
    else if (ms_span_is_text(operation, "write") && argc == 2) {
      *out = c_store_val(fn, args[0], args[1], fn_val_ty(fn, args[1])) ? mir_b_unit(&fn->b) : MIR_NONE;
    }
    else if ((ms_span_is_text(operation, "as_const") || ms_span_is_text(operation, "to_fn")) && argc == 1) *out = args[0];
    else if (ms_span_is_text(operation, "equals") && argc == 2) *out = mir_b_icmp(&fn->b, MCC_EQ, args[0], args[1]);
    else if (ms_span_is_text(operation, "address") && argc == 1) *out = fn_emit1(fn, MOP_Conv, args[0], mir_imm_none(), MIR_UINT64);
    else *out = fn_fail_val(fn, "Ptr.%.*s has no lowering", (int)operation.len, (const char *)operation.ptr);
    return true;
  }
  MsSpan tname;
  if (!c_module_type_name(fn, receiver, &tname)) return false;
  if (ms_span_is_text(tname, "CMemory")) {
    if (ms_span_is_text(operation, "get") && argc == 2) { *out = fn_c_memory_get(fn, args[0], args[1], ret); return true; }
    if (ms_span_is_text(operation, "set") && argc == 3) {
      const MirTy elem_ty = fn_val_ty(fn, args[2]);
      const MirValue addr = c_memory_at(fn, args[0], args[1], elem_ty);
      *out = addr != MIR_NONE && c_store_val(fn, addr, args[2], elem_ty) ? mir_b_unit(&fn->b) : MIR_NONE;
      return true;
    }
  }
  if (ms_span_is_text(operation, "pointer") && (ms_span_is_text(tname, "CStr") || ms_span_is_text(tname, "CWStr") || ms_span_is_text(tname, "CMemory"))) {
    *out = c_pointer_method(fn, tname, args, argc);
    return true;
  }
  return false;
}

bool fn_c_writebacks_finish(LowerFn *fn, uint32_t mark) {
  for (uint32_t i = mark; i < fn->nc_writebacks; i++) {
    const MirValue loaded = c_load_val(fn, fn->c_writebacks[i].slot, fn->c_writebacks[i].ty);
    if (loaded == MIR_NONE || !fn_put_place(fn, fn->c_writebacks[i].place, loaded)) {
      fn->nc_writebacks = mark;
      return false;
    }
  }
  fn->nc_writebacks = mark;
  return true;
}

bool fn_c_array_info(const LowerFn *fn, MsTy ty, uint32_t *len, MsTy *elem) {
  return ms_ty_array(&fn->cx->program->types, fn_subst(fn, ty), len, elem);
}

static MirValue c_zeroed_slot(LowerFn *fn, MirTy ty) {
  const MirValue slot = c_layout_slot(fn, ty);
  const uint32_t bytes = c_element_layout(fn, ty).size;
  const uint32_t words = bytes == 0 ? 1 : (bytes + 7) / 8;
  const MirValue zero = mir_b_iconst(&fn->b, 0);
  for (uint32_t w = 0; w < words; w++) mir_b_store(&fn->b, ptr_offset(fn, slot, w * 8u), zero);
  return slot;
}

static bool array_is_owned(const LowerFn *fn, MirTy ty) { return fn_ty_data(fn, ty)->kind == MK_ARRAY; }

/* An owned-element array is built in a frame slot, each element moved in. */
static MirValue owned_array_lit(LowerFn *fn, const MsExpr *expr, MirTy ty, MirTy elem_ty) {
  MirLayouts layouts;
  mir_layouts_init(&layouts, fn->cx->module);
  const uint32_t stride = mir_type_mem(&layouts, elem_ty).size, len = fn_ty_data(fn, ty)->id;
  mir_layouts_free(&layouts);
  const MirValue slot = fn_emit0(fn, MOP_Slot, mir_imm_int((int64_t)stride * len), ty);
  MirValue *items = MS_ARENA_NEW_ARRAY(&fn->cx->program->arena, MirValue, (size_t)expr->u.list.len + 1);
  for (uint32_t i = 0; i < expr->u.list.len; i++) {
    items[i] = fn_expr(fn, expr->u.list.ptr[i], LW_MOVE);
    if (items[i] == MIR_NONE) return MIR_NONE;
    if (fn_drops(fn, elem_ty) && !fn_fresh_owner(fn, items[i])) items[i] = fn_implicit_clone(fn, items[i], false);
  }
  for (uint32_t i = 0; i < expr->u.list.len; i++) mir_b_store_or_put(&fn->b, ptr_offset(fn, slot, i * stride), items[i], fn_drops(fn, elem_ty));
  return slot;
}

MirValue fn_c_array_lit(LowerFn *fn, const MsExpr *expr, MirTy ty, MirTy elem_ty) {
  if (array_is_owned(fn, ty)) return owned_array_lit(fn, expr, ty, elem_ty);
  const MirValue slot = c_zeroed_slot(fn, ty);
  const uint32_t stride = c_element_layout(fn, elem_ty).size;
  for (uint32_t i = 0; i < expr->u.list.len; i++) {
    const MirValue item = fn_expr(fn, expr->u.list.ptr[i], LW_BORROW);
    if (item == MIR_NONE || !c_store_val(fn, ptr_offset(fn, slot, i * stride), item, elem_ty)) return MIR_NONE;
  }
  return c_load_val(fn, slot, ty);
}

static MirValue c_array_slot(LowerFn *fn, MirValue arr, MirValue idx, MirTy arr_ty, uint32_t len) {
  idx = c_as_int(fn, idx);
  (void)fn_checked_emit2(fn, MOP_BoundsChk, idx, mir_b_iconst(&fn->b, (int64_t)len), mir_imm_none(), MIR_INT);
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
  if (slot == MIR_NONE || !c_store_val(fn, c_ptr_at(fn, slot, idx, elem_ty, NULL), val, elem_ty)) return MIR_NONE;
  return c_load_val(fn, slot, arr_ty);
}

/* `Array[T, N](fill: v)`: N copies of `v`, written by a loop. An owned element is cloned into every slot but the last,
 * which takes `v` itself; a C value is stored as is. */
MirValue fn_array_fill(LowerFn *fn, const MsExpr *expr) {
  MirBuilder *b = &fn->b;
  const MirTy ty = fn_node_ty(fn, expr->id);
  const MirTyData *data = fn_ty_data(fn, ty);
  const MsTy checked = fn_subst(fn, ms_facts_type(fn->facts, expr->id));
  uint32_t len = 0;
  MsTy elem_checked = MS_TY_NONE;
  if (!fn_c_array_info(fn, checked, &len, &elem_checked)) return fn_fail_val(fn, "this array type has no length");
  const MirTy elem_ty = fn_type(fn, elem_checked);
  const bool owned = data->kind == MK_ARRAY, owns = owned && fn_drops(fn, elem_ty);
  MirValue item = fn_expr(fn, expr->u.call.args.ptr[0].value, owned ? LW_MOVE : LW_BORROW);
  if (item == MIR_NONE) return MIR_NONE;
  if (owns && !fn_fresh_owner(fn, item)) item = fn_implicit_clone(fn, item, false);
  MirLayouts layouts;
  mir_layouts_init(&layouts, fn->cx->module);
  const uint32_t stride = owned ? mir_type_mem(&layouts, elem_ty).size : 0;
  mir_layouts_free(&layouts);
  const MirValue slot = owned ? fn_emit0(fn, MOP_Slot, mir_imm_int((int64_t)stride * len), ty) : c_zeroed_slot(fn, ty);
  const MirBlock head = mir_b_new_block(b), body = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue index = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW), first = mir_b_iconst(b, 0);
  mir_b_br(b, head, &first, 1);
  mir_b_switch_to(b, head);
  mir_b_cond(b, mir_b_icmp(b, MCC_LT, index, mir_b_iconst(b, (int64_t)len - (owns ? 1 : 0))), body, done);
  mir_b_seal_block(b, done);
  mir_b_enter(b, body);
  if (owned) {
    const MirValue at = fn_emit2(fn, MOP_PtrAdd, slot, mir_b_binop(b, MOP_IMul, index, mir_b_iconst(b, stride)), mir_imm_none(), MIR_PTR);
    mir_b_store_or_put(b, at, owns ? fn_clone(fn, item, elem_ty) : item, owns);
  } else if (!c_store_val(fn, c_ptr_at(fn, slot, index, elem_ty, NULL), item, elem_ty)) {
    return MIR_NONE;
  }
  const MirValue next = mir_b_binop(b, MOP_IAdd, index, mir_b_iconst(b, 1));
  mir_b_br(b, head, &next, 1);
  mir_b_seal_block(b, head);
  mir_b_switch_to(b, done);
  if (owns) mir_b_put(b, ptr_offset(fn, slot, (len - 1) * stride), item);
  return owned ? slot : c_load_val(fn, slot, ty);
}

/* Moves the elements of `src` into the block `dst` (a record's array field) and forgets `src`; both are `array_ty`. */
void fn_array_move_into(LowerFn *fn, MirValue dst, MirValue src, MirTy array_ty) {
  MirLayouts layouts;
  mir_layouts_init(&layouts, fn->cx->module);
  const MirTyData *data = fn_ty_data(fn, array_ty);
  const uint32_t bytes = mir_type_mem(&layouts, data->elem).size * data->id;
  mir_layouts_free(&layouts);
  const MirValue args[3] = {dst, src, mir_b_iconst(&fn->b, bytes)};
  (void)mir_b_emit(&fn->b, MOP_MemCopy, args, 3, mir_imm_none(), MIR_NONE);
  mir_b_forget(&fn->b, src);
}

bool fn_array_store(LowerFn *fn, MirValue arr, MirValue at, MirValue item, uint32_t len) {
  at = c_as_int(fn, at);
  (void)fn_checked_emit2(fn, MOP_BoundsChk, at, mir_b_iconst(&fn->b, (int64_t)len), mir_imm_none(), MIR_INT);
  mir_b_emit3(&fn->b, MOP_ArraySet, arr, at, item, mir_imm_none(), MIR_NONE);
  return true;
}

/* `array[index] = value` on owned-element storage: the old element drops, the new one moves in, in place. */
bool fn_array_set(LowerFn *fn, const MsExpr *array, const MsExpr *index, const MsExpr *value, uint32_t len) {
  const MirValue arr = fn_expr(fn, array, LW_BORROW);
  const MirValue at = arr == MIR_NONE ? MIR_NONE : fn_expr(fn, index, LW_BORROW);
  const MirValue item = at == MIR_NONE ? MIR_NONE : fn_expr(fn, value, LW_MOVE);
  return item != MIR_NONE && fn_array_store(fn, arr, at, item, len);
}

bool fn_c_array_call(LowerFn *fn, const MsExpr *expr, const MsExpr *callee, MirValue *out) {
  const MsSpan mname = ms_names_span(fn->cx->program->names, callee->u.member.name);
  const MsExpr *recv = callee->u.member.left;
  uint32_t c_len = 0;
  MsTy c_elem = MS_TY_NONE;
  if (!fn_c_array_info(fn, fn_read_type(fn, recv), &c_len, &c_elem)) return false;
  if (ms_span_is_text(mname, "length")) {
    *out = fn_expr(fn, recv, LW_BORROW) == MIR_NONE ? MIR_NONE : mir_b_iconst(&fn->b, (int64_t)c_len);
    return true;
  }
  if (ms_span_is_text(mname, "[]=") && expr->u.call.args.len == 2 && fn_ty_data(fn, fn_type(fn, ms_facts_type(fn->facts, recv->id)))->kind == MK_ARRAY) {
    *out = fn_array_set(fn, recv, expr->u.call.args.ptr[0].value, expr->u.call.args.ptr[1].value, c_len) ? mir_b_unit(&fn->b) : MIR_NONE;
    return true;
  }
  if (ms_span_is_text(mname, "[]=") && expr->u.call.args.len == 2 && fn_is_c_place(fn, recv)) {
    *out = fn_c_place_set_element(fn, recv, expr->u.call.args.ptr[0].value, expr->u.call.args.ptr[1].value) ? mir_b_unit(&fn->b) : MIR_NONE;
    return true;
  }
  if (ms_span_is_text(mname, "[]=") && expr->u.call.args.len == 2) {
    const MirValue arr = fn_expr(fn, recv, LW_BORROW);
    const MirValue idx = arr == MIR_NONE ? MIR_NONE : fn_expr(fn, expr->u.call.args.ptr[0].value, LW_BORROW);
    const MirValue val = idx == MIR_NONE ? MIR_NONE : fn_expr(fn, expr->u.call.args.ptr[1].value, LW_BORROW);
    const MirValue updated = val == MIR_NONE ? MIR_NONE : fn_c_array_set(fn, arr, idx, val, fn_val_ty(fn, arr), c_len, fn_type(fn, c_elem));
    *out = updated != MIR_NONE && fn_put_place(fn, recv, updated) ? mir_b_unit(&fn->b) : MIR_NONE;
    return true;
  }
  return false;
}

/* ---- C places: C memory named by `p.read()` or a `CMemory` element ---- */

/* The pointer `p` when `expr` is `p.read()` of a C struct: `read` borrows the struct, so nothing is copied. */
static const MsExpr *c_read_pointer(LowerFn *fn, const MsExpr *expr) {
  const MsExpr *callee = expr->kind == MS_E_CALL ? expr->u.call.callee : NULL;
  if (callee == NULL || callee->kind != MS_E_MEMBER || expr->u.call.args.len != 0 ||
      !ms_span_is_text(ms_names_span(fn->cx->program->names, callee->u.member.name), "read") ||
      !fn_is_c_ptr_builtin(&fn->cx->program->types, fn_subst(fn, fn_read_type(fn, callee->u.member.left))))
    return NULL;
  return mir_is_c_struct(fn->cx->module, fn_type(fn, ms_facts_type(fn->facts, expr->id))) ? callee->u.member.left : NULL;
}

static bool is_c_view(const LowerFn *fn, const MsExpr *expr) {
  const MsRef *ref = expr->kind == MS_E_NAME ? ms_facts_ref(fn->facts, expr->id) : NULL;
  return ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->c_view[ref->local] != MIR_VOID;
}

/* `e := p.read()` and `var e = p.read()` name the C struct at `p`: `e.f` loads, `e.f = v` and `e = v` store. */
bool fn_bind_c_view(LowerFn *fn, uint32_t local, const MsExpr *value) {
  const MsExpr *pointer = local < fn->nvars ? c_read_pointer(fn, value) : NULL;
  if (pointer == NULL) return false;
  const MirValue address = fn_expr(fn, pointer, LW_BORROW);
  if (address != MIR_NONE) mir_b_def_var(&fn->b, fn_local(fn, local, MIR_PTR), address);
  fn->c_view[local] = fn_type(fn, ms_facts_type(fn->facts, value->id));
  return true;
}

MirValue fn_c_view_read(LowerFn *fn, uint32_t local) {
  return c_load_val(fn, mir_b_use_var(&fn->b, fn->vars[local] - 1), fn->c_view[local]);
}

bool fn_c_view_assign(LowerFn *fn, uint32_t local, MirValue value) {
  return c_store_val(fn, mir_b_use_var(&fn->b, fn->vars[local] - 1), value, fn_val_ty(fn, value));
}

/* Whether `expr` names a place in C memory: a `p.read()` or a name bound to one, `m[i].f` with `m` a `CMemory`,
 * and any field or fixed-array element below one. A bare `m[i]` is `CMemory.get`/`set`, not a place here. */
bool fn_is_c_place(LowerFn *fn, const MsExpr *expr) {
  MsExpr *container = NULL;
  MsExpr *key = NULL;
  if (is_c_view(fn, expr) || c_read_pointer(fn, expr) != NULL) return true;
  if (expr->kind == MS_E_MEMBER) {
    const MsRef *ref = ms_facts_ref(fn->facts, expr->id);
    if (ref == NULL || ref->kind != MS_REF_FIELD) return false;
    const MsExpr *left = expr->u.member.left;
    if (fn_is_c_place(fn, left)) return true;
    return ms_expr_index(left, &container, &key) && fn_is_c_memory(fn, fn_subst(fn, ms_facts_type(fn->facts, container->id)));
  }
  return ms_expr_index(expr, &container, &key) && fn_c_array_info(fn, ms_facts_type(fn->facts, container->id), NULL, NULL) &&
         fn_is_c_place(fn, container);
}

/* The C-layout offset of field `index` of C struct `ty`: the offset of its first leaf. */
static bool c_field_offset(LowerFn *fn, MirTy ty, uint32_t index, uint32_t *offset) {
  const MirModule *m = fn->cx->module;
  const MirTyData *data = fn_ty_data(fn, ty);
  if (data->kind != MK_TYPE || index >= m->type_defs.ptr[data->id].nfields) {
    return fn_fail(fn, "a C place names a field its C struct does not have");
  }
  const MirTypeDef *def = &m->type_defs.ptr[data->id];
  MirLayouts layouts;
  mir_layouts_init(&layouts, fn->cx->module);
  const MsSpan leaves = mir_leaves(&layouts, ty);
  uint32_t *c_offs = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(&layouts, ty, c_offs);
  size_t leaf = 0;
  for (uint32_t at = 0; at < index; at++) leaf += mir_leaves(&layouts, def->fields[at].ty).len;
  const bool found = leaf < leaves.len;
  *offset = found ? c_offs[leaf] : 0;
  ms_free(c_offs);
  mir_layouts_free(&layouts);
  return found || fn_fail(fn, "a C place names a field with no C layout");
}

/* The address of the C struct a C place steps into, and its type. */
static MirValue c_place_base(LowerFn *fn, const MsExpr *left, MirTy *ty) {
  MsExpr *container = NULL;
  MsExpr *key = NULL;
  *ty = fn_type(fn, fn_subst(fn, ms_facts_type(fn->facts, left->id)));
  if (fn_is_c_place(fn, left)) return fn_c_place_address(fn, left);
  if (!ms_expr_index(left, &container, &key)) return fn_fail_val(fn, "a C place has no C memory under it");
  const MirValue memory = fn_expr(fn, container, LW_BORROW);
  const MirValue index = memory == MIR_NONE ? MIR_NONE : fn_expr(fn, key, LW_BORROW);
  return index == MIR_NONE ? MIR_NONE : c_memory_at(fn, memory, index, *ty);
}

/* Element `key` of the fixed C array at `base`, after its bounds check. */
static MirValue c_array_element(LowerFn *fn, MirValue base, const MsExpr *array, const MsExpr *key, MirTy *elem_ty) {
  uint32_t len = 0;
  MsTy elem = MS_TY_NONE;
  (void)fn_c_array_info(fn, ms_facts_type(fn->facts, array->id), &len, &elem);
  *elem_ty = fn_type(fn, elem);
  const MirValue index = base == MIR_NONE ? MIR_NONE : fn_expr(fn, key, LW_BORROW);
  if (index == MIR_NONE) return MIR_NONE;
  (void)fn_checked_emit2(fn, MOP_BoundsChk, index, mir_b_iconst(&fn->b, (int64_t)len), mir_imm_none(), MIR_INT);
  return c_ptr_at(fn, base, index, *elem_ty, NULL);
}

/* The address of C place `place` (fn_is_c_place): pointer arithmetic only, nothing is loaded but the pointer and the
 * indexes, so a field read is one load and a field write one store. */
MirValue fn_c_place_address(LowerFn *fn, const MsExpr *place) {
  MsExpr *container = NULL;
  MsExpr *key = NULL;
  if (is_c_view(fn, place)) return mir_b_use_var(&fn->b, fn->vars[ms_facts_ref(fn->facts, place->id)->local] - 1);
  if (c_read_pointer(fn, place) != NULL) return fn_expr(fn, c_read_pointer(fn, place), LW_BORROW);
  if (ms_expr_index(place, &container, &key)) {
    MirTy elem_ty = MIR_VOID;
    return c_array_element(fn, fn_c_place_address(fn, container), container, key, &elem_ty);
  }
  MirTy record = MIR_VOID;
  const MirValue base = c_place_base(fn, place->u.member.left, &record);
  uint32_t offset = 0;
  if (base == MIR_NONE || !c_field_offset(fn, record, ms_facts_ref(fn->facts, place->id)->index, &offset)) return MIR_NONE;
  return ptr_offset(fn, base, offset);
}

bool fn_c_place_set_element(LowerFn *fn, const MsExpr *array, const MsExpr *key, const MsExpr *value) {
  MirTy elem_ty = MIR_VOID;
  const MirValue address = c_array_element(fn, fn_c_place_address(fn, array), array, key, &elem_ty);
  const MirValue stored = address == MIR_NONE ? MIR_NONE : fn_expr(fn, value, LW_BORROW);
  return stored != MIR_NONE && c_store_val(fn, address, stored, elem_ty);
}

/* The place is addressed once, so an index in it runs once; C layout and Manuscript layout differ for a C struct, so
 * the callee gets a copy in Manuscript layout and the result is stored back in C layout. */
MirValue fn_c_place_var_slot(LowerFn *fn, const MsExpr *place, VarSlot *out) {
  const MirTy ty = fn_type(fn, ms_facts_type(fn->facts, place->id));
  const MirValue address = fn_c_place_address(fn, place);
  const MirValue value = address == MIR_NONE ? MIR_NONE : c_load_val(fn, address, ty);
  if (value == MIR_NONE) return MIR_NONE;
  const MirValue slot = mir_b_slot_with(&fn->b, ty, value, false);
  *out = (VarSlot){.place = place, .slot = slot, .ty = ty, .record = MIR_NONE, .home = address, .optional = MIR_NONE,
                   .c_memory = true};
  return slot;
}

bool fn_c_place_back(LowerFn *fn, const VarSlot *slot) {
  return c_store_val(fn, slot->home, mir_b_load(&fn->b, slot->slot, slot->ty), slot->ty);
}

MirValue fn_c_place_read(LowerFn *fn, const MsExpr *place) {
  const MirValue address = fn_c_place_address(fn, place);
  return address == MIR_NONE ? MIR_NONE : c_load_val(fn, address, fn_type(fn, ms_facts_type(fn->facts, place->id)));
}

bool fn_c_place_write(LowerFn *fn, const MsExpr *place, MirValue value) {
  const MirValue address = fn_c_place_address(fn, place);
  return address != MIR_NONE && c_store_val(fn, address, value, fn_type(fn, ms_facts_type(fn->facts, place->id)));
}

MirValue fn_c_zero(LowerFn *fn, MirTy ty) {
  const MirTyData *data = fn_ty_data(fn, ty);
  if (ty == MIR_BOOL) return mir_b_bconst(&fn->b, false);
  if (ty == MIR_FLOAT || ty == MIR_FLOAT32) return fn_emit0(fn, MOP_FConst, mir_imm_int(0), ty);
  if (fn_c_value_size(ty) != 0 && ty != MIR_PTR) return fn_emit0(fn, MOP_IConst, mir_imm_int(0), ty);
  if (data->kind == MK_OPT) return mir_b_opt_none(&fn->b, ty);
  if (mir_is_c_struct(fn->cx->module, ty)) return c_load_val(fn, c_zeroed_slot(fn, ty), ty);
  return MIR_NONE;
}

MirValue fn_c_union_new(LowerFn *fn, const MsCall *call, const MirValue *args, MirTy ty) {
  const MirValue slot = c_zeroed_slot(fn, ty);
  for (uint32_t i = 0; i < call->arg_count; i++) {
    if (call->args[i].source == MS_ARG_WRITTEN && args[i] != MIR_NONE) {
      return c_store_val(fn, slot, args[i], fn_val_ty(fn, args[i])) ? c_load_val(fn, slot, ty) : MIR_NONE;
    }
  }
  return c_load_val(fn, slot, ty);
}

MirValue fn_c_union_get(LowerFn *fn, MirValue base, MirTy field_ty) {
  const MirValue slot = c_store_to_slot(fn, base, fn_val_ty(fn, base));
  return slot == MIR_NONE ? MIR_NONE : c_load_val(fn, slot, field_ty);
}

MirValue fn_c_union_set(LowerFn *fn, MirValue value, MirTy union_ty) {
  const MirValue slot = c_zeroed_slot(fn, union_ty);
  return c_store_val(fn, slot, value, fn_val_ty(fn, value)) ? c_load_val(fn, slot, union_ty) : MIR_NONE;
}

bool fn_c_errno_info(const LowerFn *fn, MsTy ty, MsTy *inner_out, bool *is_last_error) {
  MsSpan name;
  if (!c_module_type_name(fn, ty, &name) || ms_ty_arg_count(&fn->cx->program->types, ty) != 1) return false;
  const bool is_errno = ms_span_is_text(name, "CErrno"), is_last = ms_span_is_text(name, "CLastError");
  if (!is_errno && !is_last) return false;
  if (inner_out != NULL) *inner_out = ms_ty_args(&fn->cx->program->types, ty)[0];
  if (is_last_error != NULL) *is_last_error = is_last;
  return true;
}

/* ---- CFn[F]: C function pointers ---- */

static MirTy c_entry_word(MirTy ty) {
  return (ty == MIR_BOOL || mir_is_narrow_int(ty)) ? MIR_INT : (ty == MIR_FLOAT32 ? MIR_FLOAT : ty);
}

static MirValue c_entry_low_bits(MirBuilder *b, MirValue word, uint32_t bits, bool is_signed) {
  if (!is_signed) return mir_b_binop(b, MOP_And, word, mir_b_iconst(b, (int64_t)((UINT64_C(1) << bits) - 1)));
  const MirValue shift = mir_b_iconst(b, (int64_t)(64 - bits));
  return mir_b_binop(b, MOP_Sshr, mir_b_binop(b, MOP_Shl, word, shift), shift);
}

static MirValue c_entry_rebuild(MirBuilder *b, MirValue word, MirTy ty) {
  if (ty == MIR_FLOAT32) return mir_b_emit1(b, MOP_BitsF, mir_b_emit1(b, MOP_FBits, word, mir_imm_int(64), MIR_INT), mir_imm_int(32), MIR_FLOAT32);
  if (ty == MIR_BOOL) return mir_b_icmp(b, MCC_NE, c_entry_low_bits(b, word, 8, false), mir_b_iconst(b, 0));
  const uint32_t bits = fn_c_value_size(ty) * 8u;
  if (bits == 0 || bits == 64) return word;
  const bool is_signed = ty == MIR_INT8 || ty == MIR_INT16 || ty == MIR_INT32;
  return mir_b_emit1(b, MOP_Conv, c_entry_low_bits(b, word, bits, is_signed), mir_imm_none(), ty);
}

static MirValue c_entry_result(MirBuilder *b, MirValue value, MirTy ty) {
  if (ty == MIR_BOOL) return mir_b_emit1(b, MOP_B2I, value, mir_imm_none(), MIR_INT);
  if (ty == MIR_FLOAT32) return mir_b_emit1(b, MOP_BitsF, mir_b_emit1(b, MOP_FBits, value, mir_imm_int(32), MIR_INT), mir_imm_int(64), MIR_FLOAT);
  return c_entry_word(ty) == ty ? value : mir_b_emit1(b, MOP_Conv, value, mir_imm_none(), MIR_INT);
}

static uint32_t callback_entry(LowerFn *fn, uint32_t callee) {
  MirModule *module = fn->cx->module;
  const MirFunc target = module->funcs.ptr[callee];
  const MsSpan cname = ms_names_span(&module->names, target.name);
  const MsName name = lower_fmt_name(fn->cx, "cfn.%.*s", (int)cname.len, (const char *)cname.ptr);
  const uint32_t existing = mir_func_by_name(module, name);
  if (existing != MIR_NONE) return existing;
  MirParam *wide = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, (size_t)target.nparams + 1);
  for (uint32_t i = 0; i < target.nparams; i++) { wide[i] = target.params[i]; wide[i].ty = c_entry_word(target.params[i].ty); }
  MirBuilder b;
  mir_b_init(&b, module, name, wide, target.nparams, c_entry_word(target.ret));
  MirValue *args = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, (size_t)target.nparams + 1);
  mir_b_params(&b, args, target.nparams);
  for (uint32_t i = 0; i < target.nparams; i++) args[i] = c_entry_rebuild(&b, args[i], target.params[i].ty);
  (void)mir_b_call_rt(&b, mir_extern_get(module, ms_span_of_text("msrt_c_callback_enter"), NULL, 0, MIR_VOID, false, MR_NONE), NULL, 0);
  const MirValue result = mir_b_call(&b, callee, args, target.nparams);
  mir_b_ret(&b, target.ret == MIR_VOID ? MIR_NONE : c_entry_result(&b, result, target.ret));
  const uint32_t id = lower_b_finish(&b);
  if (id == MIR_NONE) return fn_fail_val(fn, "a function handed to C could not be built");
  module->funcs.ptr[id].linkage = ML_INTERNAL;
  return id;
}

MirValue fn_c_callback_address(LowerFn *fn, const MsExpr *expr) {
  const MsExpr *named = expr->u.call.args.len == 1 ? expr->u.call.args.ptr[0].value : NULL;
  const MsRef *ref = fn_name_fact(fn, named);
  if (ref == NULL || ref->kind != MS_REF_FUNCTION) return fn_fail_val(fn, "`c_fn` needs the name of a top-level function");
  const MsSymbolId id = fn_symbol_at(fn->cx, ref->decl);
  const LowerTarget target = lower_symbol_target(fn->cx, id);
  if (id == 0 || target.nvariables != 0) return fn_fail_val(fn, "`c_fn` needs a function with no type parameters");
  const uint32_t callee = lower_instance(fn->cx, &target, NULL, 0, &fn->subst);
  const uint32_t entry = callee == MIR_NONE ? MIR_NONE : callback_entry(fn, callee);
  return entry == MIR_NONE ? MIR_NONE : fn_emit0(fn, MOP_FuncAddr, mir_imm_func(entry), MIR_PTR);
}

bool fn_is_c_function_pointer(LowerFn *fn, const MsExpr *callee) {
  return ms_ty_is(&fn->cx->program->types, fn_subst(fn, fn_read_type(fn, callee)), MS_BUILTIN_CFn);
}

MirValue fn_call_c_function_pointer(LowerFn *fn, const MsExpr *expr) {
  MsTyTable *types = &fn->cx->program->types;
  const MsExpr *callee = expr->u.call.callee;
  const MsTy checked = fn_subst(fn, fn_read_type(fn, callee));
  const MsTy sig = ms_ty_arg_count(types, checked) == 1 ? ms_ty_args(types, checked)[0] : MS_TY_NONE;
  const uint32_t count = sig == MS_TY_NONE ? 0 : (uint32_t)ms_ty_param_count(types, sig);
  if (sig == MS_TY_NONE || ms_ty_kind(types, sig) != MS_TY_FUNCTION || expr->u.call.args.len != count) {
    return fn_fail_val(fn, "a call through a C function pointer does not match its type");
  }
  MirParam *params = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, (size_t)count + 1);
  MirValue *args = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, (size_t)count + 1);
  const uint32_t cwb_mark = fn->nc_writebacks;
  params[0] = (MirParam){MIR_PTR, MM_BORROW};
  args[0] = fn_expr(fn, callee, LW_BORROW);
  if (args[0] == MIR_NONE) return MIR_NONE;
  for (uint32_t i = 0; i < count; i++) {
    params[i + 1] = (MirParam){fn_type(fn, fn_subst(fn, ms_ty_params(types, sig)[i].ty)), MM_BORROW};
    args[i + 1] = fn_expr(fn, expr->u.call.args.ptr[i].value, LW_BORROW);
    if (args[i + 1] == MIR_NONE) return fn->nc_writebacks = cwb_mark, MIR_NONE;
  }
  const MsTy result = fn_subst(fn, ms_ty_result(types, sig));
  const MirExtern def = {.name = fn_rt_name(fn, "cfn.call"), .params = params, .nparams = count + 1,
                         .ret = result == MS_TY_NONE ? MIR_VOID : fn_type(fn, result), .c_abi = true, .indirect = true};
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const MirValue answer = mir_b_call_rt(&fn->b, mir_extern_intern(fn->cx->module, &def), args, count + 1);
  return fn_c_writebacks_finish(fn, cwb_mark) ? answer : MIR_NONE;
}
