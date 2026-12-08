/* compiler/lower/lower_c.c: the operations of @std/c.ms. A `Ptr[T]`/`ConstPtr[T]` is a C address: each operation is
 * MIR pointer arithmetic or unaligned loads/stores of a C value or C struct in C layout. */
#include "compiler/lower/lower_fn.h"

#include "base/alloc.h"
#include "compiler/mir/mir_c_abi.h"

static bool is_nullable_c_ptr(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  return d->kind == MK_OPT && d->elem == MIR_PTR;
}

/* The size in memory of a scalar C value, or 0 for a type that has no scalar C form. */
uint32_t fn_c_value_size(MirTy ty) {
  switch (ty) {
  case MIR_INT:
  case MIR_UINT64:
  case MIR_FLOAT:
  case MIR_PTR:
    return 8;
  case MIR_INT32:
  case MIR_UINT32:
  case MIR_FLOAT32:
    return 4;
  case MIR_INT16:
  case MIR_UINT16:
    return 2;
  case MIR_INT8:
  case MIR_UINT8:
  case MIR_BOOL:
    return 1;
  default:
    return 0;
  }
}

static uint32_t c_scalar_size(const MirModule *m, MirTy ty) {
  return is_nullable_c_ptr(m, ty) ? 8 : fn_c_value_size(ty);
}

static uint32_t c_element_size(LowerFn *fn, MirTy ty) {
  const uint32_t scalar = c_scalar_size(fn->cx->module, ty);
  if (scalar != 0) {
    return scalar;
  }
  if (!mir_is_c_struct(fn->cx->module, ty)) {
    return 0;
  }
  MirLayouts layouts;
  mir_layouts_init(&layouts, fn->cx->module);
  const uint32_t size = mir_c_layout(&layouts, ty, NULL).size;
  mir_layouts_free(&layouts);
  return size;
}

static MirTy leaf_mir_ty(MirLeaf leaf) {
  switch (leaf) {
  case MIR_LEAF_I8:
    return MIR_BOOL;
  case MIR_LEAF_N8:
    return MIR_INT8;
  case MIR_LEAF_U8:
    return MIR_UINT8;
  case MIR_LEAF_N16:
    return MIR_INT16;
  case MIR_LEAF_U16:
    return MIR_UINT16;
  case MIR_LEAF_N32:
    return MIR_INT32;
  case MIR_LEAF_U32:
    return MIR_UINT32;
  case MIR_LEAF_F32:
    return MIR_FLOAT32;
  case MIR_LEAF_F64:
    return MIR_FLOAT;
  default:
    return MIR_INT;
  }
}

static MirValue ptr_offset(LowerFn *fn, MirValue base, uint32_t offset) {
  if (offset == 0) {
    return base;
  }
  const MirValue step = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = (int64_t)offset}, MIR_INT);
  const MirValue pair[2] = {base, step};
  return fn_emit(fn, MOP_PtrAdd, pair, 2, (MirImm){0}, MIR_PTR);
}

/* Reads a scalar C value or C struct from `ptr` using unaligned loads (`imm.b = 1`), normalizing Bool with `!= 0`. */
static MirValue c_load_val(LowerFn *fn, MirValue ptr, MirTy ty) {
  if (ty == MIR_BOOL) {
    const MirValue byte = fn_emit(fn, MOP_Load, &ptr, 1, (MirImm){.tag = MI_TY, .a = MIR_UINT8, .b = 1}, MIR_UINT8);
    const MirValue zero = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = 0}, MIR_UINT8);
    const MirValue pair[2] = {byte, zero};
    return fn_emit(fn, MOP_ICmp, pair, 2, (MirImm){.tag = MI_CC, .a = MCC_NE}, MIR_BOOL);
  }
  if (c_scalar_size(fn->cx->module, ty) != 0) {
    return fn_emit(fn, MOP_Load, &ptr, 1, (MirImm){.tag = MI_TY, .a = ty, .b = 1}, ty);
  }
  if (!mir_is_c_struct(fn->cx->module, ty)) {
    (void)fn_fail(fn, "Ptr.get needs a C value or C struct");
    return MIR_NONE;
  }
  MirLayouts layouts;
  mir_layouts_init(&layouts, fn->cx->module);
  const MsSpan leaves = mir_leaves(&layouts, ty);
  uint32_t *c_offs = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  uint32_t *ms_offs = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(&layouts, ty, c_offs);
  (void)mir_mem_layout(leaves, ms_offs);
  const MirValue ms_slot = fn_emit(fn, MOP_Slot, NULL, 0, (MirImm){.tag = MI_TY, .a = ty}, MIR_PTR);
  for (size_t i = 0; i < leaves.len; i++) {
    const MirTy lty = leaf_mir_ty((MirLeaf)leaves.ptr[i]);
    const MirValue lv = c_load_val(fn, ptr_offset(fn, ptr, c_offs[i]), lty);
    const MirValue st[2] = {ptr_offset(fn, ms_slot, ms_offs[i]), lv};
    (void)mir_b_emit(&fn->b, MOP_Store, st, 2, (MirImm){0}, MIR_NONE);
  }
  ms_free(c_offs);
  ms_free(ms_offs);
  mir_layouts_free(&layouts);
  return fn_emit(fn, MOP_Load, &ms_slot, 1, (MirImm){.tag = MI_TY, .a = ty}, ty);
}

/* Writes a scalar C value or C struct `val` to `ptr` using unaligned stores (`imm.b = 1`). */
static bool c_store_val(LowerFn *fn, MirValue ptr, MirValue val, MirTy ty) {
  if (c_scalar_size(fn->cx->module, ty) != 0) {
    const MirValue st[2] = {ptr, val};
    (void)mir_b_emit(&fn->b, MOP_Store, st, 2, (MirImm){.tag = MI_NONE, .b = 1}, MIR_NONE);
    return true;
  }
  if (!mir_is_c_struct(fn->cx->module, ty)) {
    return fn_fail(fn, "Ptr.set needs a C value or C struct");
  }
  MirLayouts layouts;
  mir_layouts_init(&layouts, fn->cx->module);
  const MsSpan leaves = mir_leaves(&layouts, ty);
  uint32_t *c_offs = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  uint32_t *ms_offs = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(&layouts, ty, c_offs);
  (void)mir_mem_layout(leaves, ms_offs);
  const MirValue ms_slot = fn_emit(fn, MOP_Slot, NULL, 0, (MirImm){.tag = MI_TY, .a = ty}, MIR_PTR);
  const MirValue init_st[2] = {ms_slot, val};
  (void)mir_b_emit(&fn->b, MOP_Store, init_st, 2, (MirImm){0}, MIR_NONE);
  for (size_t i = 0; i < leaves.len; i++) {
    const MirTy lty = leaf_mir_ty((MirLeaf)leaves.ptr[i]);
    const MirValue src = ptr_offset(fn, ms_slot, ms_offs[i]);
    const MirValue lv = fn_emit(fn, MOP_Load, &src, 1, (MirImm){.tag = MI_TY, .a = lty}, lty);
    const MirValue dst[2] = {ptr_offset(fn, ptr, c_offs[i]), lv};
    (void)mir_b_emit(&fn->b, MOP_Store, dst, 2, (MirImm){.tag = MI_NONE, .b = 1}, MIR_NONE);
  }
  ms_free(c_offs);
  ms_free(ms_offs);
  mir_layouts_free(&layouts);
  return true;
}

/* Allocates a zeroed stack slot large enough for the C layout of `ty`. */
static MirValue c_layout_slot(LowerFn *fn, MirTy ty) {
  if (c_scalar_size(fn->cx->module, ty) != 0) {
    return fn_emit(fn, MOP_Slot, NULL, 0, (MirImm){.tag = MI_TY, .a = ty}, MIR_PTR);
  }
  const uint32_t bytes = c_element_size(fn, ty);
  const uint32_t words = bytes == 0 ? 1 : (bytes + 7) / 8;
  MirModule *m = fn->cx->module;
  const uint32_t id = mir_add_type(m, mir_name(m, ms_span_of_text("__c_slot")));
  MirField *fields = MS_ARENA_NEW_ARRAY(&m->arena, MirField, (size_t)words + 1);
  for (uint32_t i = 0; i < words; i++) {
    fields[i] = (MirField){mir_name(m, ms_span_of_text("w")), MIR_INT, 0, false};
  }
  m->type_defs.ptr[id].fields = fields;
  m->type_defs.ptr[id].nfields = words;
  m->type_defs.ptr[id].native = true;
  return fn_emit(fn, MOP_Slot, NULL, 0, (MirImm){.tag = MI_TY, .a = mir_ty_type(m, id)}, MIR_PTR);
}

/* Returns `raw` when non-null, or aligned non-null sentinel `16` when null. */
static MirValue non_null_sentinel(LowerFn *fn, MirValue raw) {
  const MirValue is_null = fn_emit(fn, MOP_PtrIsNull, &raw, 1, (MirImm){0}, MIR_BOOL);
  const MirValue null_p = fn_emit(fn, MOP_PtrNull, NULL, 0, (MirImm){0}, MIR_PTR);
  const MirValue step = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = 16}, MIR_INT);
  const MirValue add[2] = {null_p, step};
  const MirValue sentinel = fn_emit(fn, MOP_PtrAdd, add, 2, (MirImm){0}, MIR_PTR);
  const MirValue sel[3] = {is_null, sentinel, raw};
  return fn_emit(fn, MOP_Select, sel, 3, (MirImm){0}, MIR_PTR);
}

/* Reads the data pointer of a Bytes or List[T] value; returns non-null aligned sentinel `16` when null. */
static MirValue list_or_bytes_data_ptr(LowerFn *fn, MirValue arg) {
  const MirValue zero = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = 0}, MIR_INT);
  const MirValue pair[2] = {arg, zero};
  const MirValue raw = fn_emit(fn, MOP_ListAddrU, pair, 2, (MirImm){0}, MIR_PTR);
  return non_null_sentinel(fn, raw);
}

static uint32_t c_element_align(LowerFn *fn, MirTy ty) {
  const uint32_t scalar = c_scalar_size(fn->cx->module, ty);
  if (scalar != 0) {
    return scalar;
  }
  if (!mir_is_c_struct(fn->cx->module, ty)) {
    return 0;
  }
  MirLayouts layouts;
  mir_layouts_init(&layouts, fn->cx->module);
  const uint32_t align = mir_c_layout(&layouts, ty, NULL).align;
  mir_layouts_free(&layouts);
  return align;
}

/* Whether `owner` is the type `name` declared in @std/c.ms. */
static bool is_c_module_type(LowerFn *fn, MsTy owner, const char *name) {
  const MsCheckProgram *program = fn->cx->program;
  const MsTyTable *types = &program->types;
  if (owner == MS_TY_NONE || ms_ty_kind(types, owner) != MS_TY_TYPE) {
    return false;
  }
  const MsDef *def = ms_defs_get(&program->defs, ms_ty_row(types, owner)->def);
  if (def == NULL) {
    return false;
  }
  const MsSymbol *sym = &program->symbols.ptr[def->symbol];
  return ms_span_is_text(ms_names_span(program->names, program->modules.ptr[sym->module].id), "@std/c.ms") &&
         ms_span_is_text(ms_names_span(program->names, sym->name), name);
}

bool fn_is_c_memory(LowerFn *fn, MsTy owner) {
  return is_c_module_type(fn, owner, "CMemory");
}

/* Whether `owner` is CStr, CWStr, or CMemory[T] declared in @std/c.ms. */
bool fn_is_c_pointer_owner(LowerFn *fn, MsTy owner) {
  return is_c_module_type(fn, owner, "CStr") || is_c_module_type(fn, owner, "CWStr") || fn_is_c_memory(fn, owner);
}

/* Lowers CStr.pointer(), CWStr.pointer(), and CMemory[T].pointer() to a non-null C pointer. */
MirValue fn_c_pointer_method(LowerFn *fn, MsTy owner, const MirValue *args, uint32_t argc) {
  if (argc != 1) {
    (void)fn_fail(fn, ".pointer() expects 1 argument (self)");
    return MIR_NONE;
  }
  const MsCheckProgram *program = fn->cx->program;
  const MsDef *def = ms_defs_get(&program->defs, ms_ty_row(&program->types, owner)->def);
  const MsSpan name = ms_names_span(program->names, program->symbols.ptr[def->symbol].name);
  const MirTy self_ty = mir_b_ty(&fn->b, args[0]);
  const MirTyData *sd = mir_ty_data(fn->cx->module, self_ty);
  const bool is_cmem = ms_span_is_text(name, "CMemory");
  const uint32_t fidx = is_cmem ? 1u : 0u;
  if (sd->kind != MK_TYPE || fn->cx->module->type_defs.ptr[sd->id].nfields <= fidx) {
    (void)fn_fail(fn, ".pointer() receiver has no fields");
    return MIR_NONE;
  }
  const MirTy f0_ty = fn->cx->module->type_defs.ptr[sd->id].fields[fidx].ty;
  const MirValue f0 = fn_emit(fn, MOP_TypeGet, &args[0], 1, (MirImm){.tag = MI_FIELD, .a = sd->id, .b = fidx}, f0_ty);
  if (!is_cmem) {
    return list_or_bytes_data_ptr(fn, f0);
  }
  /* CMemory[T]: field 0 is Opt<Ptr>; return its pointer if present, else non-null sentinel 16. */
  const MirValue is_some = fn_emit(fn, MOP_OptIsSome, &f0, 1, (MirImm){0}, MIR_BOOL);
  const MirBlock b_some = mir_b_new_block(&fn->b);
  const MirBlock b_none = mir_b_new_block(&fn->b);
  const MirBlock b_join = mir_b_new_block(&fn->b);
  const MirValue joined = mir_b_add_block_param(&fn->b, b_join, MIR_PTR, MM_BORROW);
  mir_b_br_if(&fn->b, is_some, b_some, NULL, 0, b_none, NULL, 0);
  mir_b_seal_block(&fn->b, b_some);
  mir_b_seal_block(&fn->b, b_none);
  mir_b_switch_to(&fn->b, b_some);
  const MirValue raw = fn_emit(fn, MOP_OptGet, &f0, 1, (MirImm){0}, MIR_PTR);
  mir_b_br(&fn->b, b_join, &raw, 1);
  mir_b_switch_to(&fn->b, b_none);
  const MirValue null_p = fn_emit(fn, MOP_PtrNull, NULL, 0, (MirImm){0}, MIR_PTR);
  const MirValue step = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = 16}, MIR_INT);
  const MirValue add[2] = {null_p, step};
  const MirValue sentinel = fn_emit(fn, MOP_PtrAdd, add, 2, (MirImm){0}, MIR_PTR);
  mir_b_br(&fn->b, b_join, &sentinel, 1);
  mir_b_seal_block(&fn->b, b_join);
  mir_b_switch_to(&fn->b, b_join);
  return joined;
}

/* The address of element `index` of `memory`, a `CMemory[T]` (fields `len` and `raw`), after its bounds check. The
 * check is `bounds.chk`, so it is the compiler's own: a build without checks leaves it out. */
static MirValue c_memory_at(LowerFn *fn, MirValue memory, MirValue index, MirTy elem_ty) {
  const MirTyData *data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, memory));
  if (data->kind != MK_TYPE || fn->cx->module->type_defs.ptr[data->id].nfields < 2) {
    (void)fn_fail(fn, "CMemory has no `len` and `raw` fields");
    return MIR_NONE;
  }
  const MirTypeDef *def = &fn->cx->module->type_defs.ptr[data->id];
  const MirValue length = fn_emit(fn, MOP_TypeGet, &memory, 1, (MirImm){.tag = MI_FIELD, .a = data->id, .b = 0}, def->fields[0].ty);
  const MirValue raw = fn_emit(fn, MOP_TypeGet, &memory, 1, (MirImm){.tag = MI_FIELD, .a = data->id, .b = 1}, def->fields[1].ty);
  const MirValue checked = fn_checked_emit2(fn, MOP_BoundsChk, index, length, mir_imm_none(), MIR_INT);
  const MirValue base = fn_emit(fn, MOP_OptGet, &raw, 1, (MirImm){0}, MIR_PTR);
  const MirValue size = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = (int64_t)c_element_size(fn, elem_ty)}, MIR_INT);
  const MirValue scaled[2] = {checked, size};
  const MirValue offset = fn_emit(fn, MOP_IMul, scaled, 2, (MirImm){0}, MIR_INT);
  const MirValue moved[2] = {base, offset};
  return fn_emit(fn, MOP_PtrAdd, moved, 2, (MirImm){0}, MIR_PTR);
}

MirValue fn_c_memory_get(LowerFn *fn, MirValue memory, MirValue index, MirTy elem_ty) {
  const MirValue address = c_memory_at(fn, memory, index, elem_ty);
  return address == MIR_NONE ? MIR_NONE : c_load_val(fn, address, elem_ty);
}

MirValue fn_c_memory_set(LowerFn *fn, MirValue memory, MirValue index, MirValue value) {
  const MirTy elem_ty = mir_b_ty(&fn->b, value);
  const MirValue address = c_memory_at(fn, memory, index, elem_ty);
  if (address == MIR_NONE || !c_store_val(fn, address, value, elem_ty)) {
    return MIR_NONE;
  }
  return fn_emit(fn, MOP_VoidConst, NULL, 0, (MirImm){0}, MIR_VOID);
}

/* Whether the bodiless function `id` is one of @std/c.ms. */
bool fn_is_c_function(LowerFn *fn, MsSymbolId id) {
  const MsCheckProgram *program = fn->cx->program;
  const MsSymbol *symbol = &program->symbols.ptr[id];
  return ms_span_is_text(ms_names_span(program->names, program->modules.ptr[symbol->module].id), "@std/c.ms");
}

MirValue fn_c_function(LowerFn *fn, MsSymbolId id, const MsExpr *expr, const MsCall *call, const MirValue *args,
                       uint32_t argc, MirTy ret) {
  (void)ret;
  const MsSpan name = ms_names_span(fn->cx->program->names, fn->cx->program->symbols.ptr[id].name);
  if ((ms_span_is_text(name, "c_size") || ms_span_is_text(name, "c_align")) && call != NULL &&
      call->type_arg_count >= 1) {
    const MirTy target = fn_type(fn, call->type_args[0]);
    const uint32_t v = ms_span_is_text(name, "c_size") ? c_element_size(fn, target) : c_element_align(fn, target);
    if (v == 0) {
      (void)fn_fail(fn, "`%.*s` needs a C value or C struct", (int)name.len, (const char *)name.ptr);
      return MIR_NONE;
    }
    return fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = (int64_t)v}, MIR_INT);
  }
  if ((ms_span_is_text(name, "bytes_ptr") || ms_span_is_text(name, "list_ptr")) && argc == 1) {
    return list_or_bytes_data_ptr(fn, args[0]);
  }
  if ((ms_span_is_text(name, "pointer_to") || ms_span_is_text(name, "const_pointer_to")) && argc == 1) {
    const bool mut = ms_span_is_text(name, "pointer_to");
    const MsExpr *place = expr != NULL && expr->u.call.args.len >= 1 ? expr->u.call.args.ptr[0].value : NULL;
    const MirTy val_ty = mir_b_ty(&fn->b, args[0]);
    const MirValue slot = c_layout_slot(fn, val_ty);
    if (!c_store_val(fn, slot, args[0], val_ty)) {
      return MIR_NONE;
    }
    if (mut && place != NULL) {
      if (fn->nc_writebacks >= 16) {
        (void)fn_fail(fn, "too many pointer_to arguments in one call");
        return MIR_NONE;
      }
      fn->c_writebacks[fn->nc_writebacks].place = place;
      fn->c_writebacks[fn->nc_writebacks].slot = slot;
      fn->c_writebacks[fn->nc_writebacks].ty = val_ty;
      fn->nc_writebacks++;
    }
    return slot;
  }
  (void)fn_fail(fn, "@std/c.ms declares `%.*s`, which has no lowering", (int)name.len, (const char *)name.ptr);
  return MIR_NONE;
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
  MsTyTable *types = &fn->cx->program->types;
  const MsTy sub = ms_ty_subst(types, ty, fn->subst.vars, fn->subst.args, fn->subst.count);
  if (sub == MS_TY_NONE || ms_ty_kind(types, sub) != MS_TY_TYPE) {
    return false;
  }
  const uint32_t def_id = ms_ty_row(types, sub)->def;
  if (def_id == 0) {
    return false;
  }
  const MsDef *def = ms_defs_get(&fn->cx->program->defs, def_id);
  if (def->c_array_len == 0) {
    return false;
  }
  if (len != NULL) {
    *len = def->c_array_len;
  }
  if (elem != NULL) {
    *elem = def->c_array_elem;
  }
  return true;
}

/* Allocates and zero-fills a C-layout stack slot for `ty`. */
static MirValue c_zeroed_slot(LowerFn *fn, MirTy ty) {
  const MirValue slot = c_layout_slot(fn, ty);
  const uint32_t bytes = c_element_size(fn, ty);
  const uint32_t words = bytes == 0 ? 1 : (bytes + 7) / 8;
  const MirValue zero = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = 0}, MIR_INT);
  for (uint32_t w = 0; w < words; w++) {
    const MirValue st[2] = {ptr_offset(fn, slot, w * 8u), zero};
    (void)mir_b_emit(&fn->b, MOP_Store, st, 2, (MirImm){0}, MIR_NONE);
  }
  return slot;
}

MirValue fn_c_array_zero(LowerFn *fn, MirTy ty) {
  return c_load_val(fn, c_zeroed_slot(fn, ty), ty);
}

MirValue fn_c_array_lit(LowerFn *fn, const MsExpr *expr, MirTy ty, MirTy elem_ty) {
  const MirValue slot = c_zeroed_slot(fn, ty);
  const uint32_t stride = c_element_size(fn, elem_ty);
  for (uint32_t i = 0; i < expr->u.list.len; i++) {
    const MirValue item = fn_expr(fn, expr->u.list.ptr[i], LW_BORROW);
    if (item == MIR_NONE || !c_store_val(fn, ptr_offset(fn, slot, i * stride), item, elem_ty)) {
      return MIR_NONE;
    }
  }
  return c_load_val(fn, slot, ty);
}

/* The index of a fixed-size C array is checked like a list's: `bounds.chk` faults when it is outside the array, and
 * the build without checks leaves it out. */
static void c_array_bounds_check(LowerFn *fn, MirValue idx, uint32_t len) {
  const MirValue limit = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = (int64_t)len}, MIR_INT);
  (void)fn_checked_emit2(fn, MOP_BoundsChk, idx, limit, mir_imm_none(), MIR_INT);
}

static MirValue c_array_elem_ptr(LowerFn *fn, MirValue slot, MirValue idx, MirTy elem_ty) {
  const MirValue stride = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = (int64_t)c_element_size(fn, elem_ty)}, MIR_INT);
  const MirValue mul[2] = {idx, stride};
  const MirValue offset = fn_emit(fn, MOP_IMul, mul, 2, (MirImm){0}, MIR_INT);
  const MirValue add[2] = {slot, offset};
  return fn_emit(fn, MOP_PtrAdd, add, 2, (MirImm){0}, MIR_PTR);
}

MirValue fn_c_array_get(LowerFn *fn, MirValue arr, MirValue idx, MirTy arr_ty, uint32_t len, MirTy elem_ty) {
  c_array_bounds_check(fn, idx, len);
  const MirValue slot = c_layout_slot(fn, arr_ty);
  if (!c_store_val(fn, slot, arr, arr_ty)) {
    return MIR_NONE;
  }
  return c_load_val(fn, c_array_elem_ptr(fn, slot, idx, elem_ty), elem_ty);
}

MirValue fn_c_array_set(LowerFn *fn, MirValue arr, MirValue idx, MirValue val, MirTy arr_ty, uint32_t len, MirTy elem_ty) {
  c_array_bounds_check(fn, idx, len);
  const MirValue slot = c_layout_slot(fn, arr_ty);
  if (!c_store_val(fn, slot, arr, arr_ty)) {
    return MIR_NONE;
  }
  if (!c_store_val(fn, c_array_elem_ptr(fn, slot, idx, elem_ty), val, elem_ty)) {
    return MIR_NONE;
  }
  return c_load_val(fn, slot, arr_ty);
}

MirValue fn_ptr_operation(LowerFn *fn, MsTy owner, MsSpan operation, const MirValue *args, uint32_t argc, MirTy ret) {
  if (ms_span_is_text(operation, "read") && argc == 1) {
    return c_load_val(fn, args[0], ret);
  }
  if (ms_span_is_text(operation, "write") && argc == 2) {
    if (!c_store_val(fn, args[0], args[1], mir_b_ty(&fn->b, args[1]))) {
      return MIR_NONE;
    }
    return fn_emit(fn, MOP_VoidConst, NULL, 0, (MirImm){0}, MIR_VOID);
  }
  if (ms_span_is_text(operation, "at") && argc == 2) {
    const MirTy element = fn_type(fn, ms_ty_args(&fn->cx->program->types, owner)[0]);
    const uint32_t bytes = c_element_size(fn, element);
    if (bytes == 0) {
      (void)fn_fail(fn, "Ptr.at needs a C value or C struct");
      return MIR_NONE;
    }
    const MirValue size = fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = (int64_t)bytes}, MIR_INT);
    const MirValue scaled[2] = {args[1], size};
    const MirValue offset = fn_emit(fn, MOP_IMul, scaled, 2, (MirImm){0}, MIR_INT);
    const MirValue moved[2] = {args[0], offset};
    return fn_emit(fn, MOP_PtrAdd, moved, 2, (MirImm){0}, MIR_PTR);
  }
  if ((ms_span_is_text(operation, "as_const") || ms_span_is_text(operation, "to_fn")) && argc == 1) {
    /* a pointer and a function pointer are both one address word */
    return args[0];
  }
  if (ms_span_is_text(operation, "equals") && argc == 2) {
    return fn_emit(fn, MOP_ICmp, args, 2, (MirImm){.tag = MI_CC, .a = MCC_EQ}, MIR_BOOL);
  }
  if (ms_span_is_text(operation, "address") && argc == 1) {
    return fn_emit(fn, MOP_Conv, args, 1, (MirImm){0}, MIR_UINT64);
  }
  (void)fn_fail(fn, "Ptr.%.*s has no lowering", (int)operation.len, (const char *)operation.ptr);
  return MIR_NONE;
}

MirValue fn_c_zero(LowerFn *fn, MirTy ty) {
  const MirTyData *data = mir_ty_data(fn->cx->module, ty);
  if (ty == MIR_BOOL) {
    return fn_emit(fn, MOP_BConst, NULL, 0, (MirImm){.tag = MI_BOOL, .i = 0}, MIR_BOOL);
  }
  if (ty == MIR_FLOAT || ty == MIR_FLOAT32) {
    return fn_emit(fn, MOP_FConst, NULL, 0, (MirImm){.tag = MI_FLOAT, .i = 0}, ty);
  }
  if (fn_c_value_size(ty) != 0 && ty != MIR_PTR) {
    return fn_emit(fn, MOP_IConst, NULL, 0, (MirImm){.tag = MI_INT, .i = 0}, ty);
  }
  if (data->kind == MK_OPT) {
    return fn_emit(fn, MOP_OptNone, NULL, 0, (MirImm){0}, ty);
  }
  if (mir_is_c_struct(fn->cx->module, ty)) {
    return fn_c_array_zero(fn, ty);
  }
  return MIR_NONE;
}

MirValue fn_c_union_new(LowerFn *fn, const MsCall *call, const MirValue *args, MirTy ty) {
  const MirValue slot = c_zeroed_slot(fn, ty);
  for (uint32_t i = 0; i < call->arg_count; i++) {
    if (call->args[i].source == MS_ARG_WRITTEN && args[i] != MIR_NONE) {
      if (!c_store_val(fn, slot, args[i], mir_b_ty(&fn->b, args[i]))) {
        return MIR_NONE;
      }
      break;
    }
  }
  return c_load_val(fn, slot, ty);
}

MirValue fn_c_union_get(LowerFn *fn, MirValue base, MirTy field_ty) {
  const MirTy union_ty = mir_b_ty(&fn->b, base);
  const MirValue slot = c_layout_slot(fn, union_ty);
  if (!c_store_val(fn, slot, base, union_ty)) {
    return MIR_NONE;
  }
  return c_load_val(fn, slot, field_ty);
}

MirValue fn_c_union_set(LowerFn *fn, MirValue value, MirTy union_ty) {
  const MirValue slot = c_zeroed_slot(fn, union_ty);
  if (!c_store_val(fn, slot, value, mir_b_ty(&fn->b, value))) {
    return MIR_NONE;
  }
  return c_load_val(fn, slot, union_ty);
}

bool fn_c_errno_info(const LowerFn *fn, MsTy ty, MsTy *inner_out, bool *is_last_error) {
  const MsTyTable *types = &fn->cx->program->types;
  if (ty == MS_TY_NONE || ms_ty_arg_count(types, ty) != 1) {
    return false;
  }
  const MsTyRow *row = ms_ty_row(types, ty);
  const MsDef *def = row->def != 0 ? ms_defs_get(&fn->cx->program->defs, row->def) : NULL;
  if (def == NULL || def->symbol == 0) {
    return false;
  }
  const MsSymbol *sym = &fn->cx->program->symbols.ptr[def->symbol];
  if (!ms_span_is_text(ms_names_span(fn->cx->program->names, fn->cx->program->modules.ptr[sym->module].id),
                       "@std/c.ms")) {
    return false;
  }
  const MsSpan name = ms_names_span(fn->cx->program->names, sym->name);
  const bool is_errno = ms_span_is_text(name, "CErrno");
  const bool is_last = ms_span_is_text(name, "CLastError");
  if (!is_errno && !is_last) {
    return false;
  }
  if (inner_out != NULL) {
    *inner_out = ms_ty_args(types, ty)[0];
  }
  if (is_last_error != NULL) {
    *is_last_error = is_last;
  }
  return true;
}

