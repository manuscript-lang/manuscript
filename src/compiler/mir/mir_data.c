/* compiler/mir/mir_data.c: descriptors, desc glue, vtables, globals, constants, and unit blocks. */
#include "abi/layout.h"
#include "base/strbuild.h"
#include "compiler/mir/mir_internal.h"

void mir_data_free(MirData *data) {
  mir_data_sym_list_free(&data->syms);
  mir_idlist_free(&data->vtables);
  mir_unit_list_free(&data->units);
  mir_idlist_free(&data->blobs);
  mir_idlist_free(&data->list_consts);
  mir_idlist_free(&data->strings);
  mir_desc_map_free(&data->descs);
  mir_desc_map_free(&data->shapes);
}

uint32_t mird_add_sym(DataCx *cx, const MirDataSym *sym) {
  mir_data_sym_list_push(&cx->data->syms, *sym);
  return (uint32_t)cx->data->syms.len - 1;
}

MsSpan mird_name(DataCx *cx, const char *kind, uint32_t n) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "ms.%s.%u", kind, n);
  const MsSpan name = ms_arena_copy(&cx->module->arena, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

static void put_word(uint8_t *at, uint64_t value) {
  for (uint32_t index = 0; index < 8; index++) {
    at[index] = (uint8_t)(value >> (8 * index));
  }
}

typedef void (*InstFn)(DataCx *cx, const MirFunc *func, const MirInst *inst);

static void each_inst(DataCx *cx, InstFn visit) {
  const MirModule *module = cx->module;
  for (size_t fi = 0; fi < module->funcs.len; fi++) {
    const MirFunc *func = &module->funcs.ptr[fi];
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      const MirBlockData *block = &func->blocks.ptr[bi];
      for (size_t ii = 0; ii < block->insts.len; ii++) {
        visit(cx, func, &block->insts.ptr[ii]);
      }
    }
  }
}

/* ---- constants ---- */

void mir_str_lit_words(MsSpan text, bool *is_static, uint64_t *lo, uint64_t *hi) {
  *is_static = text.len > MS_STRING_INLINE_MAX;
  if (*is_static) {
    bool ascii = true;
    for (size_t index = 0; index < text.len; index++) {
      ascii = ascii && text.ptr[index] < 0x80;
    }
    *lo = 0;
    *hi = text.len | ((uint64_t)MS_STRING_TAG_STATIC << MS_STRING_TAG_SHIFT) | (ascii ? MS_STRING_ASCII_FLAG : 0);
    return;
  }
  uint8_t words[16] = {0};
  for (size_t index = 0; index < text.len; index++) {
    words[index] = text.ptr[index];
  }
  uint64_t first = 0, second = 0;
  for (uint32_t index = 0; index < 8; index++) {
    first |= (uint64_t)words[index] << (8 * index);
    second |= (uint64_t)words[8 + index] << (8 * index);
  }
  *lo = first;
  *hi = second | ((uint64_t)MS_STRING_TAG_INLINE << MS_STRING_TAG_SHIFT) |
        ((uint64_t)text.len << MS_STRING_INLINE_SHIFT);
}

static void visit_constant(DataCx *cx, const MirFunc *func, const MirInst *inst) {
  MirModule *module = cx->module;
  if (inst->op == MOP_StrLit) {
    const uint32_t id = inst->imm.a;
    if (cx->data->strings.ptr[id] != MIR_NONE) {
      return;
    }
    const MsSpan text = ms_names_span(&module->strings, id);
    if (text.len <= MS_STRING_INLINE_MAX) {
      return;
    }
    uint8_t *bytes = MS_ARENA_NEW_ARRAY(&module->arena, uint8_t, text.len + 1);
    __builtin_memcpy(bytes, text.ptr, text.len);
    const MirDataSym sym = {.name = mird_name(cx, "lit", id), .size = (uint32_t)text.len + 1, .align = 1,
                            .bytes = ms_span_of(bytes, text.len + 1)};
    cx->data->strings.ptr[id] = mird_add_sym(cx, &sym);
  } else if (inst->op == MOP_BytesLit) {
    const size_t id = (size_t)inst->imm.i;
    if (id >= module->blobs.len || cx->data->blobs.ptr[id] != MIR_NONE || module->blobs.ptr[id].len == 0) {
      return;
    }
    const MirDataSym sym = {.name = mird_name(cx, "blob", (uint32_t)id), .size = (uint32_t)module->blobs.ptr[id].len,
                            .align = 1, .bytes = module->blobs.ptr[id]};
    cx->data->blobs.ptr[id] = mird_add_sym(cx, &sym);
  } else if (inst->op == MOP_ListConstView) {
    const size_t id = (size_t)inst->imm.i;
    if (id >= module->list_consts.len || cx->data->list_consts.ptr[id] != MIR_NONE ||
        module->list_consts.ptr[id].count == 0) {
      return;
    }
    const MirTy elem = mir_ty_data(module, mir_value_ty(func, inst->res))->elem;
    const MirLeaf leaf = mir_leaves(cx->layouts, elem).ptr[0];
    const MirListConst *list = &module->list_consts.ptr[id];
    const uint32_t width = mir_leaf_size(leaf);
    const size_t size = (size_t)width * list->count;
    uint8_t *bytes = MS_ARENA_NEW_ARRAY(&module->arena, uint8_t, size);
    for (uint32_t index = 0; index < list->count; index++) {
      uint64_t bits = (uint64_t)module->list_const_values.ptr[list->start + index];
      if (leaf == MIR_LEAF_F32) {
        double wide = 0;
        __builtin_memcpy(&wide, &bits, sizeof wide);
        const float narrow = (float)wide;
        uint32_t word = 0;
        __builtin_memcpy(&word, &narrow, sizeof word);
        bits = word;
      }
      for (uint32_t byte = 0; byte < width; byte++) {
        bytes[(size_t)index * width + byte] = (uint8_t)(bits >> (8 * byte));
      }
    }
    const MirDataSym sym = {.name = mird_name(cx, "list", (uint32_t)id), .size = (uint32_t)size, .align = 16,
                            .bytes = ms_span_of(bytes, size)};
    cx->data->list_consts.ptr[id] = mird_add_sym(cx, &sym);
  }
}

static void fill_none(MirIdList *list, size_t count) {
  for (size_t index = 0; index < count; index++) {
    mir_idlist_push(list, MIR_NONE);
  }
}

/* ---- descriptors ---- */

static MirReloc func_reloc(uint32_t offset, uint32_t func) {
  return (MirReloc){offset, {.kind = MREF_FUNC, .index = func}};
}

static void add_reloc(DataCx *cx, uint32_t sym, MirReloc reloc) {
  MirDataSym *entry = &cx->data->syms.ptr[sym];
  entry->relocs[entry->nrelocs++] = reloc;
}

MirRef mird_descriptor(DataCx *cx, MirTy key) {
  const MirRef *known = mir_desc_map_get(&cx->data->descs, key);
  if (known != NULL) {
    return *known;
  }
  const MirDescPlan plan = mir_desc_plan(cx->module, cx->layouts, key);
  MirRef to = {.kind = MREF_RUNTIME, .runtime = plan.runtime};
  if (plan.runtime.len == 0) {
    uint8_t *bytes = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, MIR_DESC_BYTES);
    put_word(bytes, (uint64_t)plan.size | (uint64_t)plan.align << 32);
    put_word(bytes + 8, plan.kind);
    const MirDataSym sym = {.name = mird_name(cx, "desc", (uint32_t)cx->data->syms.len), .size = MIR_DESC_BYTES,
                            .align = 8, .bytes = ms_span_of(bytes, MIR_DESC_BYTES),
                            .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, 6)};
    to = (MirRef){.kind = MREF_DATA, .index = mird_add_sym(cx, &sym)};
  }
  mir_desc_map_put(&cx->data->descs, key, to);
  if (plan.runtime.len == 0) {
    for (uint32_t index = 0; index < 2; index++) {
      if (plan.inner[index] != MIR_NONE) {
        const MirRef inner = mird_descriptor(cx, plan.inner[index]);
        add_reloc(cx, to.index, (MirReloc){index == 0 ? MIR_DESC_INNER0 : MIR_DESC_INNER1, inner});
      }
    }
    if (plan.slot_glue != MIR_NONE) {
      add_reloc(cx, to.index, func_reloc(MIR_DESC_DROP, mir_glue_find(cx->glue, MG_SLOT_DROP, plan.slot_glue, 0, 0)));
      add_reloc(cx, to.index, func_reloc(MIR_DESC_COPY, mir_glue_find(cx->glue, MG_SLOT_COPY, plan.slot_glue, 0, 0)));
    }
    if (plan.has_eq_hash) {
      add_reloc(cx, to.index, func_reloc(MIR_DESC_EQ, plan.eq));
      add_reloc(cx, to.index, func_reloc(MIR_DESC_HASH, plan.hash));
    }
  }
  return to;
}

static void visit_descriptor(DataCx *cx, const MirFunc *func, const MirInst *inst) {
  (void)func;
  if (inst->op == MOP_TypeDesc && inst->imm.tag == MI_TY) {
    (void)mird_descriptor(cx, inst->imm.a);
  }
}

MirRef mir_data_desc(const MirData *data, MirTy key) {
  const MirRef *found = mir_desc_map_get(&data->descs, key);
  return found != NULL ? *found : (MirRef){.kind = MREF_RUNTIME};
}

/* ---- vtables and unit blocks ---- */

static void build_vtables(DataCx *cx) {
  const MirModule *module = cx->module;
  for (size_t index = 0; index < module->vtables.len; index++) {
    const MirVtable *vtable = &module->vtables.ptr[index];
    const MirTy data_ty = mir_ty_unscoped(vtable->data_ty);
    const uint32_t nslots = vtable->nmethods + 2;
    uint8_t *size_word = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, (size_t)(nslots + 1) * 8);
    put_word(size_word + (size_t)nslots * 8, mir_type_mem(cx->layouts, data_ty).size);
    MirDataSym sym = {.name = mird_name(cx, "vtable", (uint32_t)index),
                      .size = (nslots + 1) * 8,
                      .align = 8,
                      .bytes = ms_span_of(size_word, (size_t)(nslots + 1) * 8),
                      .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, nslots)};
    sym.relocs[sym.nrelocs++] = func_reloc(0, vtable->close_drop != 0 ? vtable->close_drop - 1
                                                                     : mir_glue_find(cx->glue, MG_BLOCK_DROP, data_ty, 0, 0));
    for (uint32_t method = 0; method < vtable->nmethods; method++) {
      sym.relocs[sym.nrelocs++] = func_reloc((method + 1) * 8, vtable->methods[method]);
    }
    const uint32_t clone = vtable->close_drop != 0 ? mir_glue_find(cx->glue, MG_BLOCK_CLONE_DENY, MIR_VOID, 0, 0)
                                                   : mir_glue_find(cx->glue, MG_BLOCK_CLONE, data_ty, 0, 0);
    sym.relocs[sym.nrelocs++] = func_reloc((vtable->nmethods + 1) * 8, clone);
    mir_idlist_push(&cx->data->vtables, mird_add_sym(cx, &sym));
  }
}

uint32_t mir_data_unit(const MirData *data, uint32_t alt, uint32_t case_index) {
  for (size_t index = 0; index < data->units.len; index++) {
    const MirUnit *unit = &data->units.ptr[index];
    if (unit->alt == alt && unit->case_index == case_index) {
      return unit->sym;
    }
  }
  return MIR_NONE;
}

static void visit_unit(DataCx *cx, const MirFunc *func, const MirInst *inst) {
  if (inst->op != MOP_AltNew && inst->op != MOP_AltView) {
    return;
  }
  const uint32_t alt = inst->imm.a, case_index = inst->imm.b;
  uint32_t size = 0;
  if (cx->module->alts.ptr[alt].cases[case_index].nfields != 0 ||
      mir_data_unit(cx->data, alt, case_index) != MIR_NONE ||
      !mir_boxed_block_size(cx->layouts, mir_value_ty(func, inst->res), &size)) {
    return;
  }
  size = size < 8 ? 8 : size;
  uint8_t *bytes = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, size);
  put_word(bytes, case_index);
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "ms.unit.%u.%u", alt, case_index);
  const MirDataSym sym = {.name = ms_arena_copy(&cx->module->arena, ms_strbuild_span(&text)),
                          .size = size, .align = 8, .bytes = ms_span_of(bytes, size)};
  ms_strbuild_free(&text);
  mir_unit_list_push(&cx->data->units, (MirUnit){alt, case_index, mird_add_sym(cx, &sym)});
}

void mir_data_build(MirModule *module, const MirGlue *glue, MirData *out) {
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  *out = (MirData){0};
  DataCx cx = {.module = module, .glue = glue, .layouts = &layouts, .data = out};
  build_vtables(&cx);
  fill_none(&out->strings, ms_names_count(&module->strings));
  fill_none(&out->blobs, module->blobs.len);
  fill_none(&out->list_consts, module->list_consts.len);
  each_inst(&cx, visit_constant);
  each_inst(&cx, visit_unit);
  each_inst(&cx, visit_descriptor);
  each_inst(&cx, mird_visit_shape);
  mir_layouts_free(&layouts);
}

/* ---- descriptor planning and aggregate eq/hash glue ---- */

static MsSpan runtime_descriptor(MirTyKind kind) {
  switch (kind) {
  case MK_INT: return ms_span_of_text("msrt_desc_int");
  case MK_FLOAT: return ms_span_of_text("msrt_desc_float");
  case MK_FLOAT32: return ms_span_of_text("msrt_desc_float32");
  case MK_BOOL: return ms_span_of_text("msrt_desc_bool");
  case MK_STR: return ms_span_of_text("msrt_desc_string");
  case MK_BYTES: return ms_span_of_text("msrt_desc_bytes");
  default: return (MsSpan){0};
  }
}

static MirTy arg_or_none(const MirTyData *data, uint32_t index) {
  return index < data->nargs ? data->args[index] : MIR_NONE;
}

static void plan_shape(const MirModule *module, MirLayouts *layouts, MirTy ty, MirDescPlan *plan) {
  const MirTyData *data = mir_ty_data(module, ty);
  const bool collection = data->kind == MK_OBJ && data->obj_class == MIR_OBJ_COLLECTION;
  if (data->kind == MK_LIST) {
    plan->kind = MIR_DESC_LIST;
    plan->inner[0] = data->elem;
  } else if (collection && data->nargs > 1) {
    plan->kind = MIR_DESC_MAP;
    plan->inner[0] = arg_or_none(data, 0);
    plan->inner[1] = arg_or_none(data, 1);
  } else if (collection) {
    plan->kind = MIR_DESC_SET;
    plan->inner[0] = arg_or_none(data, 0);
  } else if (data->kind == MK_OBJ || data->kind == MK_FN ||
             (data->kind == MK_OPT && mir_opt_is_nullable(layouts, data->elem))) {
    plan->kind = MIR_DESC_SHARED;
  } else if (!mir_needs_drop(module, ty)) {
    plan->kind = MIR_DESC_POD;
  } else {
    plan->kind = MIR_DESC_CUSTOM;
    plan->slot_glue = ty;
  }
}

static void plan_eq_hash(const MirModule *module, MirTy key, MirDescPlan *plan) {
  const MirTy wanted[2] = {key, mir_ty_unscoped(key)};
  for (uint32_t pass = 0; pass < 2 && !plan->has_eq_hash; pass++) {
    for (size_t index = 0; index < module->desc_glue.len; index++) {
      const MirDescGlue *glue = &module->desc_glue.ptr[index];
      if (glue->ty == wanted[pass]) {
        plan->has_eq_hash = true;
        plan->eq = glue->eq;
        plan->hash = glue->hash;
        break;
      }
    }
  }
}

MirDescPlan mir_desc_plan(const MirModule *module, MirLayouts *layouts, MirTy key) {
  const uint32_t scope = mir_ty_scope(key);
  const MirTy ty = mir_ty_unscoped(key);
  MirDescPlan plan = {.inner = {MIR_NONE, MIR_NONE}, .slot_glue = MIR_NONE};
  plan.runtime = runtime_descriptor((MirTyKind)mir_ty_data(module, ty)->kind);
  if (plan.runtime.len != 0) {
    return plan;
  }
  const MirMemLayout mem = mir_type_mem(layouts, ty);
  plan.size = mem.size;
  plan.align = mem.align;
  plan.kind = MIR_DESC_POD;
  if (scope == MIR_FORGOTTEN_SCOPE) {
    return plan;
  }
  plan_shape(module, layouts, ty, &plan);
  plan_eq_hash(module, key, &plan);
  for (uint32_t index = 0; index < 2; index++) {
    if (plan.inner[index] != MIR_NONE) {
      plan.inner[index] = mir_ty_unscoped(plan.inner[index]) | scope << MIR_SCOPE_SHIFT;
    }
  }
  return plan;
}

typedef struct GlueCx {
  MirModule *module;
  MirLayouts layouts;
  MirTyList seen;
  uint32_t equals_extern, hash_extern;
} GlueCx;

static bool contains_ty(const MirTyList *list, MirTy ty) {
  for (size_t index = 0; index < list->len; index++) {
    if (list->ptr[index] == ty) {
      return true;
    }
  }
  return false;
}

static uint32_t declare_desc_fn(GlueCx *cx, const char *name, uint32_t nparams, MirTy ret) {
  MirParam *params = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, nparams);
  for (uint32_t index = 0; index < nparams; index++) {
    params[index] = (MirParam){MIR_PTR, MM_BORROW};
  }
  const MirExtern external = {.name = mir_name(cx->module, ms_span_of_text(name)), .params = params,
                              .nparams = nparams, .ret = ret, .leaf = true, .pure = true, .reads = true};
  return mir_extern_intern(cx->module, &external);
}

static uint32_t make_desc_fn(GlueCx *cx, MirTy ty, bool equality) {
  MirParam params[2] = {{MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b;
  mir_b_init(&b, cx->module, mir_name(cx->module, ms_span_of_text(equality ? "desc.eq" : "desc.hash")), params,
             equality ? 2 : 1, equality ? MIR_BOOL : MIR_INT);
  MirValue args[2];
  mir_b_params(&b, args, equality ? 2 : 1);
  const MirValue table = mir_b_emit0(&b, MOP_Shape, mir_imm_ty(ty), MIR_PTR);
  const MirValue call_args[3] = {table, args[0], equality ? args[1] : MIR_NONE};
  mir_b_ret(&b, mir_b_call_rt(&b, equality ? cx->equals_extern : cx->hash_extern, call_args, equality ? 3 : 2));
  MirFunc built;
  if (!mir_b_into_func(&b, &built)) {
    return MIR_NONE;
  }
  built.linkage = ML_INTERNAL;
  return mir_add_func(cx->module, &built);
}

static bool is_custom_desc(GlueCx *cx, MirTy ty) {
  const MirTyData *data = mir_ty_data(cx->module, ty);
  if (data->kind == MK_LIST || data->kind == MK_OBJ || data->kind == MK_FN ||
      (data->kind == MK_OPT && mir_opt_is_nullable(&cx->layouts, data->elem))) {
    return false;
  }
  return mir_needs_drop(cx->module, ty);
}

static bool has_desc_glue(const GlueCx *cx, MirTy ty) {
  for (size_t index = 0; index < cx->module->desc_glue.len; index++) {
    if (cx->module->desc_glue.ptr[index].ty == ty) {
      return true;
    }
  }
  return false;
}

static void visit_desc_type(GlueCx *cx, MirTy key) {
  const MirTy ty = mir_ty_unscoped(key);
  if (ty == MIR_NONE || contains_ty(&cx->seen, ty)) {
    return;
  }
  mir_tylist_push(&cx->seen, ty);
  const MirTyData *data = mir_ty_data(cx->module, ty);
  if (data->kind == MK_LIST) {
    visit_desc_type(cx, data->elem);
  } else if (data->kind == MK_OBJ && data->obj_class == MIR_OBJ_COLLECTION) {
    for (uint32_t index = 0; index < data->nargs && index < 2; index++) {
      visit_desc_type(cx, data->args[index]);
    }
  } else if ((is_custom_desc(cx, ty) || (data->kind == MK_OBJ && data->obj_class == MIR_OBJ_VALUE)) &&
             !has_desc_glue(cx, ty)) {
    const uint32_t eq = make_desc_fn(cx, ty, true);
    const uint32_t hash = make_desc_fn(cx, ty, false);
    if (eq != MIR_NONE && hash != MIR_NONE) {
      mir_add_desc_glue(cx->module, ty, eq, hash);
    }
  }
}

void mir_desc_glue(MirModule *module) {
  GlueCx cx = {.module = module};
  mir_layouts_init(&cx.layouts, module);
  cx.equals_extern = declare_desc_fn(&cx, "msstd_value_equals", 3, MIR_BOOL);
  cx.hash_extern = declare_desc_fn(&cx, "msstd_value_hash", 2, MIR_INT);
  const size_t count = module->funcs.len;
  for (size_t f = 0; f < count; f++) {
    const MirBlockList blocks = module->funcs.ptr[f].blocks;
    for (uint32_t b = 0; b < blocks.len; b++) {
      const MirBlockData *block = &blocks.ptr[b];
      for (uint32_t i = 0; i < block->insts.len; i++) {
        const MirInst *inst = &block->insts.ptr[i];
        if (inst->op == MOP_TypeDesc && inst->imm.tag == MI_TY) {
          visit_desc_type(&cx, inst->imm.a);
        }
      }
    }
  }
  mir_tylist_free(&cx.seen);
  mir_layouts_free(&cx.layouts);
}
