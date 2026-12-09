/* compiler/mir/mir_data.c: descriptors, desc glue, vtables, globals, constants, unit blocks, and shape tables. */
#include <stdio.h>

#include "abi/layout.h"
#include "abi/shape.h"
#include "base/map.h"
#include "base/string.h"
#include "compiler/mir/mir_internal.h"

typedef struct DataCx {
  MirModule *module;
  const MirGlue *glue;
  MirLayouts *layouts;
  MirData *data;
} DataCx;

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

static uint32_t mird_add_sym(DataCx *cx, const MirDataSym *sym) {
  mir_data_sym_list_push(&cx->data->syms, *sym);
  return (uint32_t)cx->data->syms.len - 1;
}

static MsSpan mird_name(DataCx *cx, const char *kind, uint32_t n) {
  char buf[64];
  const int len = snprintf(buf, sizeof buf, "ms.%s.%u", kind, n);
  const size_t nbytes = len > 0 ? ((size_t)len < sizeof buf ? (size_t)len : sizeof buf - 1) : 0;
  return ms_arena_copy(&cx->module->arena, ms_span_of((const uint8_t *)buf, nbytes));
}

MirRef mir_data_desc(const MirData *data, MirTy key) {
  const MirRef *found = mir_desc_map_get(&data->descs, key);
  return found != NULL ? *found : (MirRef){.kind = MREF_RUNTIME};
}

MirRef mir_data_shape(const MirData *data, MirTy ty) {
  const MirRef *found = mir_desc_map_get(&data->shapes, ty);
  return found != NULL ? *found : (MirRef){.kind = MREF_RUNTIME};
}

uint32_t mir_data_unit(const MirData *data, uint32_t alt, uint32_t case_index) {
  for (size_t i = 0; i < data->units.len; i++) {
    if (data->units.ptr[i].alt == alt && data->units.ptr[i].case_index == case_index) return data->units.ptr[i].sym;
  }
  return MIR_NONE;
}

/* ---- constants & descriptors ---- */

void mir_str_lit_words(MsSpan text, bool *is_static, uint64_t *lo, uint64_t *hi) {
  *is_static = text.len > MS_STRING_INLINE_MAX;
  if (*is_static) {
    bool ascii = true;
    for (size_t i = 0; i < text.len; i++) ascii = ascii && text.ptr[i] < 0x80;
    *lo = 0;
    *hi = text.len | ((uint64_t)MS_STRING_TAG_STATIC << MS_STRING_TAG_SHIFT) | (ascii ? MS_STRING_ASCII_FLAG : 0);
    return;
  }
  uint8_t words[16] = {0};
  for (size_t i = 0; i < text.len; i++) words[i] = text.ptr[i];
  uint64_t first = 0, second = 0;
  for (uint32_t i = 0; i < 8; i++) {
    first |= (uint64_t)words[i] << (8 * i);
    second |= (uint64_t)words[8 + i] << (8 * i);
  }
  *lo = first;
  *hi = second | ((uint64_t)MS_STRING_TAG_INLINE << MS_STRING_TAG_SHIFT) | ((uint64_t)text.len << MS_STRING_INLINE_SHIFT);
}

/* The data symbol of long string literal `id` (created on first use), or MIR_NONE for a short one. */
static uint32_t string_sym(DataCx *cx, uint32_t id) {
  const MsSpan text = ms_names_span(&cx->module->strings, id);
  if (cx->data->strings.ptr[id] != MIR_NONE || text.len <= MS_STRING_INLINE_MAX) return cx->data->strings.ptr[id];
  uint8_t *bytes = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, text.len + 1);
  __builtin_memcpy(bytes, text.ptr, text.len);
  const MirDataSym sym = {.name = mird_name(cx, "lit", id), .size = (uint32_t)text.len + 1, .align = 1,
                          .bytes = ms_span_of(bytes, text.len + 1)};
  return cx->data->strings.ptr[id] = mird_add_sym(cx, &sym);
}

MS_LIST_DEFINE(ConstRelocList, const_reloc_list, MirReloc)

/* ---- constant collections: the image of a list or map literal of literals ---- */

static void const_write(DataCx *cx, MirTy ty, const int64_t **w, uint8_t *dst, uint32_t base, ConstRelocList *relocs);

/* A symbol holding `size` bytes and the relocations gathered while writing them. */
static uint32_t const_sym(DataCx *cx, const char *kind, uint8_t *bytes, uint32_t size, uint32_t align, ConstRelocList *relocs) {
  MirDataSym sym = {.name = mird_name(cx, kind, (uint32_t)cx->data->syms.len), .size = size, .align = align, .bytes = ms_span_of(bytes, size)};
  sym.nrelocs = (uint32_t)relocs->len;
  sym.relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, relocs->len + 1);
  for (size_t i = 0; i < relocs->len; i++) sym.relocs[i] = relocs->ptr[i];
  const_reloc_list_free(relocs);
  return mird_add_sym(cx, &sym);
}

static void const_put(uint8_t *dst, uint64_t bits, uint32_t width) {
  for (uint32_t b = 0; b < width; b++) dst[b] = (uint8_t)(bits >> (8 * b));
}

/* The elements array of a list: `count` elements of `elem` read from the recipe. */
static uint32_t const_elements(DataCx *cx, MirTy elem, uint32_t count, const int64_t **w) {
  const MirMemLayout mem = mir_type_mem(cx->layouts, elem);
  const uint32_t stride = mem.size, size = stride * count;
  uint8_t *bytes = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, size);
  ConstRelocList relocs = {0};
  for (uint32_t i = 0; i < count; i++) const_write(cx, elem, w, bytes + (size_t)i * stride, i * stride, &relocs);
  return const_sym(cx, "cd", bytes, size, 16, &relocs);
}

/* The image of a map of `count` entries: the `MsMap` header, its entries and its index, laid out by the
 * runtime's own table code with the hashes the runtime computes, so lookups probe it like any map. Int and
 * String keys only (the lowering checks). */
static uint32_t const_map(DataCx *cx, MirTy ty, uint32_t count, const int64_t **w) {
  const MirTyData *d = mir_ty_data(cx->module, ty);
  const MirMemLayout key = mir_type_mem(cx->layouts, d->args[0]), value = mir_type_mem(cx->layouts, d->args[1]);
  const MsMapLayout layout = ms_map_layout_of(key.size, key.align, value.size, value.align);
  uint8_t *image = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, sizeof(MsMap));
  ConstRelocList image_relocs = {0}, slot_relocs = {0};
  MsMap table = {0};
  if (count != 0) {
    ms_table_reserve(&table, &layout, count);
    for (uint32_t i = 0; i < count; i++) {
      uint8_t *entry = ms_table_next_entry(&table, &layout);
      const uint32_t at = (uint32_t)(entry - table.slots);
      uint64_t hash = 0;
      if (d->args[0] == MIR_STR) {
        MsString text = ms_string_from_span(ms_names_span(&cx->module->strings, (MsName)(*w)[0]));
        hash = ms_string_hash(&text);
        ms_string_release(&text);
      } else {
        hash = ms_hash_int((uint64_t)(*w)[0]);
      }
      hash |= MS_MAP_LIVE;
      mir_put_le64(entry, hash);
      const_write(cx, d->args[0], w, entry + layout.key_offset, at + (uint32_t)layout.key_offset, &slot_relocs);
      const_write(cx, d->args[1], w, entry + layout.value_offset, at + (uint32_t)layout.value_offset, &slot_relocs);
      ms_table_publish(&table, hash);
    }
    const uint32_t slots_size = (uint32_t)(table.used * layout.stride), index_size = (uint32_t)((table.mask + 1) * 8);
    uint8_t *slots = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, slots_size), *index = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, index_size);
    __builtin_memcpy(slots, table.slots, slots_size);
    __builtin_memcpy(index, table.index, index_size);
    const_reloc_list_push(&image_relocs, (MirReloc){0, {.kind = MREF_DATA, .index = const_sym(cx, "cd", slots, slots_size, 16, &slot_relocs)}});
    const_reloc_list_push(&image_relocs, (MirReloc){8, {.kind = MREF_DATA, .index = const_sym(cx, "cd", index, index_size, 8, &(ConstRelocList){0})}});
    mir_put_le64(image + 16, table.len);
    mir_put_le64(image + 24, table.used);
    mir_put_le64(image + 32, table.used);
    mir_put_le64(image + 40, table.mask);
    ms_table_free(&table);
  }
  return const_sym(cx, "cd", image, sizeof(MsMap), 8, &image_relocs);
}

/* Writes the value of type `ty` read from the recipe at `*w` into `dst`, `base` bytes into its symbol. */
static void const_write(DataCx *cx, MirTy ty, const int64_t **w, uint8_t *dst, uint32_t base, ConstRelocList *relocs) {
  const MsSpan leaves = mir_leaves(cx->layouts, ty);
  uint32_t offsets[4] = {0};
  (void)mir_mem_layout(leaves, leaves.len <= 4 ? offsets : NULL);
  const MirTyData *d = mir_ty_data(cx->module, ty);
  const int64_t word = *(*w)++;
  if (d->kind == MK_LIST) {
    if (word != 0) const_reloc_list_push(relocs, (MirReloc){base + offsets[0], {.kind = MREF_DATA, .index = const_elements(cx, d->elem, (uint32_t)word, w)}});
    const_put(dst + offsets[1], (uint64_t)word, 8);
  } else if (mir_ty_is_map_or_set(cx->module, ty)) {
    const uint32_t made = const_map(cx, ty, (uint32_t)word, w);
    const MirDataSym *image = &cx->data->syms.ptr[made]; /* a map is its header inline: copy the image */
    __builtin_memcpy(dst + offsets[0], image->bytes.ptr, sizeof(MsMap));
    for (uint32_t r = 0; r < image->nrelocs; r++) {
      MirReloc moved = image->relocs[r];
      moved.offset += base + offsets[0];
      const_reloc_list_push(relocs, moved);
    }
  } else if (ty == MIR_STR) {
    bool is_static = false;
    uint64_t lo = 0, hi = 0;
    mir_str_lit_words(ms_names_span(&cx->module->strings, (MsName)word), &is_static, &lo, &hi);
    if (is_static) const_reloc_list_push(relocs, (MirReloc){base + offsets[0], {.kind = MREF_DATA, .index = string_sym(cx, (uint32_t)word)}});
    else const_put(dst + offsets[0], lo, 8);
    const_put(dst + offsets[1], hi, 8);
  } else {
    uint64_t bits = (uint64_t)word;
    if (leaves.ptr[0] == MIR_LEAF_F32) {
      double wide = 0;
      __builtin_memcpy(&wide, &bits, sizeof wide);
      const float narrow = (float)wide;
      uint32_t narrow_bits = 0;
      __builtin_memcpy(&narrow_bits, &narrow, sizeof narrow_bits);
      bits = narrow_bits;
    }
    const_put(dst + offsets[0], bits, mir_leaf_size(leaves.ptr[0]));
  }
}

static void visit_constant(DataCx *cx, const MirFunc *func, const MirInst *inst) {
  MirModule *module = cx->module;
  if (inst->op == MOP_StrLit) {
    (void)string_sym(cx, inst->imm.a);
  } else if (inst->op == MOP_BytesLit) {
    const size_t id = (size_t)inst->imm.i;
    if (id >= module->blobs.len || cx->data->blobs.ptr[id] != MIR_NONE || module->blobs.ptr[id].len == 0) return;
    const MirDataSym sym = {.name = mird_name(cx, "blob", (uint32_t)id), .size = (uint32_t)module->blobs.ptr[id].len,
                            .align = 1, .bytes = module->blobs.ptr[id]};
    cx->data->blobs.ptr[id] = mird_add_sym(cx, &sym);
  } else if (inst->op == MOP_ConstView) {
    const size_t id = (size_t)inst->imm.i;
    if (id >= module->list_consts.len || cx->data->list_consts.ptr[id] != MIR_NONE || module->list_consts.ptr[id].count == 0) return;
    const MirTy ty = mir_value_ty(func, inst->res);
    const int64_t *w = &module->list_const_values.ptr[module->list_consts.ptr[id].start];
    const uint32_t count = (uint32_t)*w++;
    cx->data->list_consts.ptr[id] = mir_ty_is_map_or_set(module, ty) ? const_map(cx, ty, count, &w)
                                                                       : const_elements(cx, mir_ty_data(module, ty)->elem, count, &w);
  }
}

static MirReloc func_reloc(uint32_t offset, uint32_t func) { return (MirReloc){offset, {.kind = MREF_FUNC, .index = func}}; }
static void add_reloc(DataCx *cx, uint32_t sym, MirReloc r) { MirDataSym *e = &cx->data->syms.ptr[sym]; e->relocs[e->nrelocs++] = r; }

static MirRef mird_descriptor(DataCx *cx, MirTy key) {
  const MirRef *known = mir_desc_map_get(&cx->data->descs, key);
  if (known != NULL) return *known;
  const MirDescPlan plan = mir_desc_plan(cx->module, cx->layouts, key);
  MirRef to = {.kind = MREF_RUNTIME, .runtime = plan.runtime};
  if (plan.runtime.len == 0) {
    uint8_t *bytes = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, MIR_DESC_BYTES);
    mir_put_le64(bytes, (uint64_t)plan.size | (uint64_t)plan.align << 32);
    mir_put_le64(bytes + 8, plan.kind);
    const MirDataSym sym = {.name = mird_name(cx, "desc", (uint32_t)cx->data->syms.len), .size = MIR_DESC_BYTES,
                            .align = 8, .bytes = ms_span_of(bytes, MIR_DESC_BYTES),
                            .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, 6)};
    to = (MirRef){.kind = MREF_DATA, .index = mird_add_sym(cx, &sym)};
  }
  mir_desc_map_put(&cx->data->descs, key, to);
  if (plan.runtime.len == 0) {
    for (uint32_t i = 0; i < 2; i++) {
      if (plan.inner[i] != MIR_NONE) {
        add_reloc(cx, to.index, (MirReloc){i == 0 ? MIR_DESC_INNER0 : MIR_DESC_INNER1, mird_descriptor(cx, plan.inner[i])});
      }
    }
    if (plan.slot_glue != MIR_NONE) {
      add_reloc(cx, to.index, func_reloc(MIR_DESC_DROP, mir_glue_find(cx->glue, MG_SLOT_DROP, plan.slot_glue, 0)));
      add_reloc(cx, to.index, func_reloc(MIR_DESC_COPY, mir_glue_find(cx->glue, MG_SLOT_COPY, plan.slot_glue, 0)));
    }
    if (plan.has_eq_hash) {
      add_reloc(cx, to.index, func_reloc(MIR_DESC_EQ, plan.eq));
      add_reloc(cx, to.index, func_reloc(MIR_DESC_HASH, plan.hash));
    }
  }
  return to;
}

/* ---- vtables and unit blocks ---- */

static void build_vtables(DataCx *cx) {
  const MirModule *module = cx->module;
  for (size_t i = 0; i < module->vtables.len; i++) {
    const MirVtable *vt = &module->vtables.ptr[i];
    const MirTy data_ty = mir_ty_unscoped(vt->data_ty);
    const uint32_t nslots = vt->nmethods + 2;
    uint8_t *words = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, (size_t)(nslots + 2) * 8);
    mir_put_le64(words + (size_t)nslots * 8, mir_type_mem(cx->layouts, data_ty).size);
    mir_put_le64(words + (size_t)(nslots + 1) * 8, vt->type_id);
    MirDataSym sym = {.name = mird_name(cx, "vtable", (uint32_t)i), .size = (nslots + 2) * 8, .align = 8,
                      .bytes = ms_span_of(words, (size_t)(nslots + 2) * 8),
                      .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, nslots)};
    sym.relocs[sym.nrelocs++] = func_reloc(0, vt->close_drop != 0 ? vt->close_drop - 1
                                                                 : mir_glue_find(cx->glue, MG_BLOCK_DROP, data_ty, 0));
    for (uint32_t m = 0; m < vt->nmethods; m++) sym.relocs[sym.nrelocs++] = func_reloc((m + 1) * 8, vt->methods[m]);
    const uint32_t clone = vt->close_drop != 0 ? mir_glue_find(cx->glue, MG_BLOCK_CLONE_DENY, MIR_VOID, 0)
                                               : mir_glue_find(cx->glue, MG_BLOCK_CLONE, data_ty, 0);
    sym.relocs[sym.nrelocs++] = func_reloc((vt->nmethods + 1) * 8, clone);
    mir_idlist_push(&cx->data->vtables, mird_add_sym(cx, &sym));
  }
}

static void visit_unit(DataCx *cx, const MirFunc *func, const MirInst *inst) {
  if (inst->op != MOP_AltNew && inst->op != MOP_AltView) return;
  const uint32_t alt = inst->imm.a, case_index = inst->imm.b;
  uint32_t size = 0;
  if (cx->module->alts.ptr[alt].cases[case_index].nfields != 0 ||
      mir_data_unit(cx->data, alt, case_index) != MIR_NONE ||
      !mir_boxed_block_size(cx->layouts, mir_value_ty(func, inst->res), &size)) return;
  size = size < 8 ? 8 : size;
  uint8_t *bytes = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, size);
  mir_put_le64(bytes, case_index);
  char buf[64];
  const int len = snprintf(buf, sizeof buf, "ms.unit.%u.%u", alt, case_index);
  const size_t nbytes = len > 0 ? ((size_t)len < sizeof buf ? (size_t)len : sizeof buf - 1) : 0;
  const MirDataSym sym = {.name = ms_arena_copy(&cx->module->arena, ms_span_of((const uint8_t *)buf, nbytes)),
                          .size = size, .align = 8, .bytes = ms_span_of(bytes, size)};
  mir_unit_list_push(&cx->data->units, (MirUnit){alt, case_index, mird_add_sym(cx, &sym)});
}

/* ---- shape tables ---- */

MS_LIST_DEFINE(ShapeList, shape_list, MsShape)
MS_LIST_DEFINE(MemberList, member_list, MsShapeMember)
MS_LIST_DEFINE(ByteList, byte_list, uint8_t)

typedef struct ShapeBuild {
  const MirModule *module;
  MirLayouts *layouts;
  MsArena arena;
  ShapeList shapes;
  MemberList members;
  ByteList strings;
  MirTyList types;
} ShapeBuild;

static uint32_t add_name(ShapeBuild *build, MsSpan text) {
  const uint32_t at = (uint32_t)build->strings.len;
  uint8_t *dst = byte_list_extend(&build->strings, text.len + 1);
  if (text.len > 0) __builtin_memcpy(dst, text.ptr, text.len);
  dst[text.len] = 0;
  return at;
}
static uint32_t add_mir_name(ShapeBuild *b, MsName n) { return add_name(b, ms_names_span(&b->module->names, n)); }
static uint32_t add_type_name(ShapeBuild *b, MsName n) {
  MsSpan text = ms_names_span(&b->module->names, n);
  for (size_t at = 0; at < text.len; at++) if (text.ptr[at] == '[') { text.len = at; break; }
  return add_name(b, text);
}

static MsShape scalar_shape(MsShapeKind kind, uint32_t size) {
  return (MsShape){.kind = (uint8_t)kind, .align = (uint16_t)(size == 0 ? 1 : (size > 8 ? 8 : size)), .size = size,
                   .name = MS_SHAPE_NONE, .first = MS_SHAPE_NONE, .elem = MS_SHAPE_NONE,
                   .value = MS_SHAPE_NONE, .extra = MS_SHAPE_NONE};
}

static uint32_t shape_of(ShapeBuild *build, MirTy ty);
static uint32_t embed_shape(ShapeBuild *build, uint32_t shape_index, const uint32_t *abs, size_t n);

static bool plain_shape(const MirTyData *data, MsShape *out) {
  static const struct { uint8_t mir, shape, size; } tbl[] = {
    {MK_VOID, MS_SHAPE_VOID, 0}, {MK_BOOL, MS_SHAPE_BOOL, 1}, {MK_INT, MS_SHAPE_INT, 8},
    {MK_INT8, MS_SHAPE_INT, 1}, {MK_INT16, MS_SHAPE_INT, 2}, {MK_INT32, MS_SHAPE_INT, 4},
    {MK_UINT8, MS_SHAPE_UINT, 1}, {MK_UINT16, MS_SHAPE_UINT, 2}, {MK_UINT32, MS_SHAPE_UINT, 4},
    {MK_UINT64, MS_SHAPE_UINT, 8}, {MK_FLOAT, MS_SHAPE_FLOAT, 8}, {MK_FLOAT32, MS_SHAPE_FLOAT, 4},
    {MK_STR, MS_SHAPE_STRING, 16}, {MK_FN, MS_SHAPE_FUNCTION, 8},
    {MK_PTR, MS_SHAPE_OPAQUE, 8}, {MK_IFACE, MS_SHAPE_OPAQUE, 8},
  };
  for (size_t i = 0; i < MS_COUNT_OF(tbl); i++) {
    if (tbl[i].mir == data->kind) { *out = scalar_shape((MsShapeKind)tbl[i].shape, tbl[i].size); return true; }
  }
  return false;
}

static void fill_slot(ShapeBuild *build, MsShape *shape, MirTy ty) {
  const MirMemLayout mem = mir_type_mem(build->layouts, ty);
  shape->size = mem.size;
  shape->align = (uint16_t)mem.align;
}

static void optional_shape(ShapeBuild *build, MirTy ty, const MirTyData *data, MsShape *shape) {
  MirLayouts *layouts = build->layouts;
  shape->kind = MS_SHAPE_OPTIONAL;
  fill_slot(build, shape, ty);
  shape->elem = shape_of(build, data->elem);
  if (mir_opt_has_flag(layouts, ty)) {
    const MsSpan leaves = mir_leaves(layouts, ty);
    uint32_t offsets[64] = {0};
    if (leaves.len > 1 && leaves.len <= 64) {
      (void)mir_mem_layout(leaves, offsets);
      shape->extra = offsets[1];
      shape->elem = embed_shape(build, shape->elem, offsets + 1, leaves.len - 1);
    } else {
      shape->extra = 8;
    }
  } else {
    shape->flags |= MS_SHAPE_NULLABLE | (mir_layouts_opt_boxed(layouts, data->elem) ? MS_SHAPE_HEAP_PAYLOAD : 0);
  }
}

static uint32_t push_copy(ShapeBuild *build, uint32_t original, MsShape copy) {
  const uint32_t index = (uint32_t)build->shapes.len;
  shape_list_push(&build->shapes, copy);
  mir_tylist_push(&build->types, build->types.ptr[original]);
  return index;
}

static uint32_t embed_optional(ShapeBuild *build, uint32_t shape_index, const uint32_t *abs, size_t n) {
  const MsShape shape = build->shapes.ptr[shape_index];
  if ((shape.flags & MS_SHAPE_NULLABLE) != 0 || n < 2) return shape_index;
  MsShape copy = shape;
  copy.extra = abs[1] - abs[0];
  copy.elem = embed_shape(build, shape.elem, abs + 1, n - 1);
  return (copy.extra == shape.extra && copy.elem == shape.elem) ? shape_index : push_copy(build, shape_index, copy);
}

static uint32_t embed_fields(ShapeBuild *build, const MirTypeDef *def, uint32_t old_first, const uint32_t *abs,
                             size_t n, const uint32_t *counts, uint32_t *offsets, uint32_t *kids, bool *changed) {
  uint32_t start = 0;
  for (uint32_t i = 0; i < def->nfields; i++) {
    const uint32_t leaves = counts[i];
    const uint32_t old_shape = old_first == MS_SHAPE_NONE ? shape_of(build, def->fields[i].ty)
                                                          : build->members.ptr[old_first + i].shape;
    const bool placed = start + leaves <= n && leaves > 0;
    offsets[i] = placed ? abs[start] - abs[0] : (old_first == MS_SHAPE_NONE ? 0 : build->members.ptr[old_first + i].offset);
    kids[i] = placed ? embed_shape(build, old_shape, abs + start, leaves) : old_shape;
    if (old_first != MS_SHAPE_NONE && (offsets[i] != build->members.ptr[old_first + i].offset || kids[i] != old_shape)) *changed = true;
    start += leaves;
  }
  return start;
}

static void push_fields(ShapeBuild *build, const MirTypeDef *def, uint32_t old_first, const uint32_t *offsets,
                        const uint32_t *kids) {
  for (uint32_t i = 0; i < def->nfields; i++) {
    MsShapeMember member = {.name = MS_SHAPE_NONE};
    if (old_first != MS_SHAPE_NONE) {
      member = build->members.ptr[old_first + i];
    } else {
      member.name = add_mir_name(build, def->fields[i].name);
      member.flags = def->fields[i].default_fn1 != 0 ? MS_SHAPE_MEMBER_DEFAULT : 0;
      member.reserved = def->fields[i].default_fn1;
    }
    member.shape = kids[i];
    member.offset = offsets[i];
    member_list_push(&build->members, member);
  }
}

static uint32_t *inline_counts(ShapeBuild *build, const MirTypeDef *def) {
  uint32_t *counts = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, (size_t)def->nfields + 1);
  for (uint32_t i = 0; i < def->nfields; i++) counts[i] = (uint32_t)mir_leaves(build->layouts, def->fields[i].ty).len;
  return counts;
}

static void embed_leaves(ShapeBuild *build, MirTy ty, MsShape *copy, const uint32_t *abs, size_t n) {
  const MsSpan leaves = mir_leaves(build->layouts, ty);
  if (leaves.len != n) return;
  uint32_t *own = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, n + 1);
  (void)mir_mem_layout(leaves, own);
  copy->flags |= MS_SHAPE_EMBEDDED;
  copy->value = (uint32_t)build->members.len;
  member_list_push(&build->members, (MsShapeMember){.name = MS_SHAPE_NONE, .shape = MS_SHAPE_NONE, .count = (uint32_t)n});
  for (size_t leaf = 0; leaf < n; leaf++) {
    member_list_push(&build->members, (MsShapeMember){.name = MS_SHAPE_NONE, .shape = MS_SHAPE_NONE,
                                                      .offset = abs[leaf] - abs[0], .tag = own[leaf],
                                                      .count = mir_leaf_size((MirLeaf)leaves.ptr[leaf])});
  }
}

static uint32_t embed_record(ShapeBuild *build, uint32_t shape_index, const uint32_t *abs, size_t n) {
  const MsShape shape = build->shapes.ptr[shape_index];
  const MirTyData *data = mir_ty_data(build->module, build->types.ptr[shape_index]);
  const MirTypeDef *def = &build->module->type_defs.ptr[data->id];
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, (size_t)def->nfields + 1);
  uint32_t *kids = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, (size_t)def->nfields + 1);
  bool changed = false;
  const uint32_t used = embed_fields(build, def, shape.first, abs, n, inline_counts(build, def), offsets, kids, &changed);
  if (!changed || used > n) return shape_index;
  MsShape copy = shape;
  copy.first = (uint32_t)build->members.len;
  push_fields(build, def, shape.first, offsets, kids);
  embed_leaves(build, build->types.ptr[shape_index], &copy, abs, n);
  return push_copy(build, shape_index, copy);
}

static void record_shape(ShapeBuild *build, MirTy ty, const MirTyData *data, MsShape *shape) {
  MirLayouts *layouts = build->layouts;
  const MirTypeDef *def = &build->module->type_defs.ptr[data->id];
  shape->kind = def->decimal ? MS_SHAPE_DECIMAL : MS_SHAPE_RECORD;
  shape->flags |= (def->opaque ? MS_SHAPE_NAME_ONLY : 0) | (def->text_fn1 != 0 ? MS_SHAPE_TEXT_FORM : 0) |
                  (def->json_fn1 != 0 ? MS_SHAPE_JSON_FORM : 0);
  shape->name = add_type_name(build, def->name);
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, (size_t)def->nfields + 1);
  uint32_t *kids = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, (size_t)def->nfields + 1);
  uint32_t *counts = NULL;
  MsSpan leaves = {0};
  if (def->indirect) {
    const MirRecordBlock block = mir_record_block(layouts, data->id);
    shape->flags |= MS_SHAPE_BOXED;
    shape->size = 8; shape->align = 8; shape->value = block.size;
    leaves = block.leaves;
    counts = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, (size_t)def->nfields + 1);
    for (uint32_t i = 0; i < def->nfields; i++) {
      counts[i] = block.boxed[i] ? 1 : (uint32_t)mir_leaves(layouts, def->fields[i].ty).len;
    }
  } else {
    fill_slot(build, shape, ty);
    leaves = mir_leaves(layouts, ty);
    counts = inline_counts(build, def);
  }
  if (def->decimal) { shape->first = (uint32_t)build->members.len; return; }
  uint32_t *abs = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, leaves.len + 1);
  (void)mir_mem_layout(leaves, abs);
  bool changed = false;
  (void)embed_fields(build, def, MS_SHAPE_NONE, abs, leaves.len, counts, offsets, kids, &changed);
  shape->first = (uint32_t)build->members.len;
  shape->count = def->nfields;
  push_fields(build, def, MS_SHAPE_NONE, offsets, kids);
}

static uint32_t alt_members(ShapeBuild *build, const MirAltDef *def, const MirAltFields *fields,
                            const uint32_t *abs, size_t n, uint32_t old_first, bool *changed) {
  const uint32_t total = fields->case_start[fields->ncases];
  uint32_t *shapes = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, (size_t)total + 1);
  uint32_t *offs = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, (size_t)total + 1);
  for (uint32_t i = 0; i < total; i++) {
    const MirAltField *field = &fields->fields[i];
    const uint32_t old = old_first == MS_SHAPE_NONE ? shape_of(build, field->ty)
                                                    : build->members.ptr[old_first + def->ncases + i].shape;
    shapes[i] = old;
    offs[i] = 0;
    bool placed = field->nleaves > 0;
    uint32_t *gathered = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, (size_t)field->nleaves + 1);
    for (uint32_t leaf = 0; leaf < field->nleaves && placed; leaf++) {
      placed = field->leaves[leaf] < n;
      gathered[leaf] = placed ? abs[field->leaves[leaf]] : 0;
    }
    if (placed) { offs[i] = gathered[0] - abs[0]; shapes[i] = embed_shape(build, old, gathered, field->nleaves); }
    if (old_first != MS_SHAPE_NONE &&
        (shapes[i] != old || offs[i] != build->members.ptr[old_first + def->ncases + i].offset)) *changed = true;
  }
  const uint32_t cases_at = (uint32_t)build->members.len;
  for (uint32_t k = 0; k < def->ncases; k++) {
    MsShapeMember member = {.name = MS_SHAPE_NONE, .shape = MS_SHAPE_NONE, .tag = k,
                            .first = cases_at + def->ncases + fields->case_start[k],
                            .count = fields->case_start[k + 1] - fields->case_start[k]};
    member.name = old_first == MS_SHAPE_NONE ? add_mir_name(build, def->cases[k].name)
                                             : build->members.ptr[old_first + k].name;
    member_list_push(&build->members, member);
  }
  for (uint32_t k = 0; k < def->ncases; k++) {
    for (uint32_t at = fields->case_start[k]; at < fields->case_start[k + 1]; at++) {
      const uint32_t name_at = at - fields->case_start[k];
      MsShapeMember member = {.name = MS_SHAPE_NONE, .shape = shapes[at], .offset = offs[at]};
      if (old_first != MS_SHAPE_NONE) member.name = build->members.ptr[old_first + def->ncases + at].name;
      else if (name_at < def->cases[k].nfields) member.name = add_mir_name(build, def->cases[k].fields[name_at].name);
      member_list_push(&build->members, member);
    }
  }
  return cases_at;
}

static uint32_t embed_alternative(ShapeBuild *build, uint32_t shape_index, const uint32_t *abs, size_t n) {
  const MsShape shape = build->shapes.ptr[shape_index];
  const MirTy ty = build->types.ptr[shape_index];
  const MirTyData *data = mir_ty_data(build->module, ty);
  bool changed = false;
  const uint32_t before = (uint32_t)build->members.len;
  const uint32_t first = alt_members(build, &build->module->alts.ptr[data->id], mir_alt_fields(build->layouts, data->id),
                                     abs, n, shape.first, &changed);
  if (!changed) { build->members.len = before; return shape_index; }
  MsShape copy = shape;
  copy.first = first;
  embed_leaves(build, ty, &copy, abs, n);
  return push_copy(build, shape_index, copy);
}

static uint32_t embed_shape(ShapeBuild *build, uint32_t shape_index, const uint32_t *abs, size_t n) {
  const MsShape shape = build->shapes.ptr[shape_index];
  if (n == 0 || shape_index == MS_SHAPE_NONE || (shape.flags & MS_SHAPE_BOXED) != 0) return shape_index;
  switch ((MsShapeKind)shape.kind) {
  case MS_SHAPE_OPTIONAL: return embed_optional(build, shape_index, abs, n);
  case MS_SHAPE_RECORD: return embed_record(build, shape_index, abs, n);
  case MS_SHAPE_ALTERNATIVE: return embed_alternative(build, shape_index, abs, n);
  default: return shape_index;
  }
}

static void alternative_shape(ShapeBuild *build, MirTy ty, const MirTyData *data, MsShape *shape) {
  MirLayouts *layouts = build->layouts;
  const MirAltDef *def = &build->module->alts.ptr[data->id];
  const MirAltFields *fields = mir_alt_fields(layouts, data->id);
  uint32_t block_size = 0;
  const bool boxed = mir_boxed_block_size(layouts, ty, &block_size);
  const MirShape *flat = mir_shape(layouts, ty);
  const MsSpan leaves = boxed ? flat->block : flat->leaves;
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, leaves.len + 1);
  (void)mir_mem_layout(leaves, offsets);
  shape->kind = MS_SHAPE_ALTERNATIVE;
  shape->flags |= (def->opaque ? MS_SHAPE_NAME_ONLY : 0) | (def->text_fn1 != 0 ? MS_SHAPE_TEXT_FORM : 0) |
                  (def->json_fn1 != 0 ? MS_SHAPE_JSON_FORM : 0) |
                  (mir_json_tree_shape(build->module, ty) ? MS_SHAPE_JSON_TREE : 0);
  shape->name = add_type_name(build, def->name);
  shape->extra = 0;
  if (boxed) { shape->flags |= MS_SHAPE_BOXED; shape->size = 8; shape->align = 8; shape->value = block_size; }
  else fill_slot(build, shape, ty);
  bool changed = false;
  shape->first = alt_members(build, def, fields, offsets, leaves.len, MS_SHAPE_NONE, &changed);
  shape->count = def->ncases;
}

static void hook_functions(const ShapeBuild *build, size_t index, uint32_t *text, uint32_t *json) {
  const MirTyData *data = mir_ty_data(build->module, build->types.ptr[index]);
  *text = *json = 0;
  if (data->kind == MK_TYPE) {
    *text = build->module->type_defs.ptr[data->id].text_fn1;
    *json = build->module->type_defs.ptr[data->id].json_fn1;
  } else if (data->kind == MK_ALT) {
    *text = build->module->alts.ptr[data->id].text_fn1;
    *json = build->module->alts.ptr[data->id].json_fn1;
  } else if (data->kind == MK_OBJ) {
    for (size_t at = 0; at < build->module->obj_hooks.len; at++) {
      if (build->module->obj_hooks.ptr[at].ty == build->types.ptr[index]) {
        *text = build->module->obj_hooks.ptr[at].text_fn1;
        *json = build->module->obj_hooks.ptr[at].json_fn1;
      }
    }
  }
}

static uint32_t tree_function(const ShapeBuild *build, size_t index) {
  const MirTyData *data = mir_ty_data(build->module, build->types.ptr[index]);
  return data->kind == MK_ALT ? build->module->alts.ptr[data->id].tree_fn1 : 0;
}

static uint32_t build_shape(ShapeBuild *build, MirTy ty, uint32_t index) {
  const MirTyData *data = mir_ty_data(build->module, ty);
  MsShape shape = scalar_shape(MS_SHAPE_OPAQUE, 8);
  if (plain_shape(data, &shape)) { build->shapes.ptr[index] = shape; return index; }
  if (data->kind == MK_BYTES || data->kind == MK_LIST) {
    shape.kind = data->kind == MK_LIST ? MS_SHAPE_LIST : MS_SHAPE_BYTES;
    fill_slot(build, &shape, ty);
    shape.elem = data->kind == MK_LIST ? shape_of(build, data->elem) : MS_SHAPE_NONE;
  } else if (data->kind == MK_OPT) {
    optional_shape(build, ty, data, &shape);
  } else if (data->kind == MK_TYPE) {
    record_shape(build, ty, data, &shape);
  } else if (data->kind == MK_ALT) {
    alternative_shape(build, ty, data, &shape);
  } else if (data->kind == MK_OBJ && data->obj_class == MIR_OBJ_COLLECTION) {
    fill_slot(build, &shape, ty);
    shape.kind = data->nargs > 1 ? MS_SHAPE_MAP : MS_SHAPE_SET;
    shape.size = MIR_MAP_WORDS * 8;
    shape.align = 8;
    shape.elem = data->nargs > 0 ? shape_of(build, data->args[0]) : MS_SHAPE_NONE;
    shape.value = data->nargs > 1 ? shape_of(build, data->args[1]) : MS_SHAPE_NONE;
  } else if (data->kind == MK_OBJ) {
    shape.kind = data->obj_class == MIR_OBJ_VALUE ? MS_SHAPE_BIGINT : MS_SHAPE_OBJECT;
    uint32_t text = 0, json = 0;
    hook_functions(build, index, &text, &json);
    shape.flags |= (text != 0 ? MS_SHAPE_TEXT_FORM : 0) | (json != 0 ? MS_SHAPE_JSON_FORM : 0);
    shape.name = add_mir_name(build, data->name);
  }
  build->shapes.ptr[index] = shape;
  return index;
}

static uint32_t shape_of(ShapeBuild *build, MirTy ty) {
  const MirTy key = mir_ty_unscoped(ty);
  for (size_t i = 0; i < build->types.len; i++) if (build->types.ptr[i] == key) return (uint32_t)i;
  const uint32_t index = (uint32_t)build->shapes.len;
  shape_list_push(&build->shapes, scalar_shape(MS_SHAPE_OPAQUE, 8));
  mir_tylist_push(&build->types, key);
  return build_shape(build, key, index);
}

static void want_child(const ShapeBuild *build, bool *wants, uint32_t child) {
  if (child != MS_SHAPE_NONE && child < build->shapes.len && build->shapes.ptr[child].kind > MS_SHAPE_BYTES) {
    wants[child] = true;
  }
}

static bool *descriptor_wants(ShapeBuild *build) {
  bool *wants = MS_ARENA_NEW_ARRAY(&build->arena, bool, build->shapes.len + 1);
  for (size_t i = 0; i < build->shapes.len; i++) {
    const MsShape *s = &build->shapes.ptr[i];
    if (tree_function(build, i) != 0) wants[i] = true;
    if (s->kind == MS_SHAPE_LIST || s->kind == MS_SHAPE_MAP || s->kind == MS_SHAPE_SET) {
      wants[i] = true;
      want_child(build, wants, s->elem);
      if (s->kind == MS_SHAPE_MAP) want_child(build, wants, s->value);
    } else if (s->kind == MS_SHAPE_RECORD || s->kind == MS_SHAPE_ALTERNATIVE) {
      for (uint32_t at = 0; at < s->count && s->first + at < build->members.len; at++) {
        want_child(build, wants, build->members.ptr[s->first + at].shape);
      }
    }
  }
  return wants;
}

static MsSpan image_bytes(ShapeBuild *build, uint32_t root) {
  const uint32_t shapes_at = sizeof(MsShapeImage);
  const uint32_t members_at = shapes_at + (uint32_t)build->shapes.len * (uint32_t)sizeof(MsShape);
  const uint32_t strings_at = members_at + (uint32_t)build->members.len * (uint32_t)sizeof(MsShapeMember);
  const uint32_t size = strings_at + (uint32_t)build->strings.len;
  uint8_t *bytes = MS_ARENA_NEW_ARRAY(&build->arena, uint8_t, (size_t)size + 8);
  const uint32_t header[8] = {MS_SHAPE_MAGIC, shapes_at, (uint32_t)build->shapes.len, members_at,
                              (uint32_t)build->members.len, strings_at, (uint32_t)build->strings.len, root};
  for (uint32_t i = 0; i < 8; i++) mir_put_le32(bytes + 4 * i, header[i]);
  for (size_t i = 0; i < build->shapes.len; i++) {
    uint8_t *at = bytes + shapes_at + i * sizeof(MsShape);
    const MsShape *s = &build->shapes.ptr[i];
    at[0] = s->kind; at[1] = s->flags; at[2] = (uint8_t)(s->align & 0xff); at[3] = (uint8_t)(s->align >> 8);
    const uint32_t words[7] = {s->size, s->name, s->first, s->count, s->elem, s->value, s->extra};
    for (uint32_t w = 0; w < 7; w++) mir_put_le32(at + 4 + 4 * w, words[w]);
  }
  for (size_t i = 0; i < build->members.len; i++) {
    uint8_t *at = bytes + members_at + i * sizeof(MsShapeMember);
    const MsShapeMember *m = &build->members.ptr[i];
    const uint32_t words[8] = {m->name, m->shape, m->offset, m->tag, m->first, m->count, m->flags, 0};
    for (uint32_t w = 0; w < 8; w++) mir_put_le32(at + 4 * w, words[w]);
  }
  if (build->strings.len > 0) __builtin_memcpy(bytes + strings_at, build->strings.ptr, build->strings.len);
  return ms_span_of(bytes, size);
}

static uint32_t hook_symbol(DataCx *cx, ShapeBuild *build, uint32_t number) {
  const bool *wants = descriptor_wants(build);
  uint32_t wanted = 0;
  for (size_t i = 0; i < build->shapes.len; i++) {
    uint32_t text, json;
    hook_functions(build, i, &text, &json);
    wanted += (wants[i] ? 1 : 0) + (text != 0 ? 1 : 0) + (json != 0 ? 1 : 0) + (tree_function(build, i) != 0 ? 1 : 0);
  }
  if (wanted == 0) return MIR_NONE;
  const uint32_t entry = (uint32_t)sizeof(MsShapeHook);
  MirDataSym sym = {.name = mird_name(cx, "shape.hooks", number), .size = (uint32_t)build->shapes.len * entry, .align = 8,
                    .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, wanted)};
  for (size_t i = 0; i < build->shapes.len; i++) {
    uint32_t text, json;
    hook_functions(build, i, &text, &json);
    const uint32_t tree = tree_function(build, i);
    if (wants[i]) sym.relocs[sym.nrelocs++] = (MirReloc){(uint32_t)i * entry, mird_descriptor(cx, build->types.ptr[i])};
    if (text != 0) sym.relocs[sym.nrelocs++] = func_reloc((uint32_t)(i * entry + offsetof(MsShapeHook, to_text)), text - 1);
    if (json != 0) sym.relocs[sym.nrelocs++] = func_reloc((uint32_t)(i * entry + offsetof(MsShapeHook, json_encode)), json - 1);
    if (tree != 0) sym.relocs[sym.nrelocs++] = func_reloc((uint32_t)(i * entry + offsetof(MsShapeHook, tree_ctor)), tree - 1);
  }
  return mird_add_sym(cx, &sym);
}

static uint32_t defaults_symbol(DataCx *cx, ShapeBuild *build, uint32_t number) {
  uint32_t wanted = 0;
  for (size_t i = 0; i < build->members.len; i++) wanted += build->members.ptr[i].reserved != 0 ? 1 : 0;
  if (wanted == 0) return MIR_NONE;
  MirDataSym sym = {.name = mird_name(cx, "shape.defaults", number), .size = (uint32_t)build->members.len * 8, .align = 8,
                    .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, wanted)};
  for (size_t i = 0; i < build->members.len; i++) {
    if (build->members.ptr[i].reserved != 0) {
      sym.relocs[sym.nrelocs++] = func_reloc((uint32_t)i * 8, build->members.ptr[i].reserved - 1);
    }
  }
  return mird_add_sym(cx, &sym);
}

static void shape_build_free(ShapeBuild *b) {
  shape_list_free(&b->shapes); member_list_free(&b->members);
  byte_list_free(&b->strings); mir_tylist_free(&b->types);
  ms_arena_free(&b->arena);
}

static void visit_shape(DataCx *cx, const MirInst *inst) {
  if (inst->op != MOP_Shape || inst->imm.tag != MI_TY || mir_desc_map_get(&cx->data->shapes, inst->imm.a) != NULL) return;
  ShapeBuild build = {.module = cx->module, .layouts = cx->layouts, .arena = ms_arena_new()};
  const uint32_t root = shape_of(&build, inst->imm.a);
  const MsSpan image = ms_arena_copy(&cx->module->arena, image_bytes(&build, root));
  const uint32_t number = (uint32_t)cx->data->syms.len;
  const MirDataSym image_sym = {.name = mird_name(cx, "shape.image", number), .size = (uint32_t)image.len,
                                .align = 8, .bytes = image};
  const uint32_t image_at = mird_add_sym(cx, &image_sym);
  const uint32_t hooks_at = hook_symbol(cx, &build, number);
  const uint32_t defaults_at = defaults_symbol(cx, &build, number);
  MirDataSym table = {.name = mird_name(cx, "shape", number), .size = (uint32_t)sizeof(MsShapeTable), .align = 8,
                      .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, 3)};
  table.relocs[table.nrelocs++] = (MirReloc){(uint32_t)offsetof(MsShapeTable, image), {.kind = MREF_DATA, .index = image_at}};
  if (hooks_at != MIR_NONE) {
    table.relocs[table.nrelocs++] = (MirReloc){(uint32_t)offsetof(MsShapeTable, hooks), {.kind = MREF_DATA, .index = hooks_at}};
  }
  if (defaults_at != MIR_NONE) {
    table.relocs[table.nrelocs++] = (MirReloc){(uint32_t)offsetof(MsShapeTable, defaults), {.kind = MREF_DATA, .index = defaults_at}};
  }
  mir_desc_map_put(&cx->data->shapes, inst->imm.a, (MirRef){.kind = MREF_DATA, .index = mird_add_sym(cx, &table)});
  shape_build_free(&build);
}

void mir_shape_desc_types(const MirModule *module, MirLayouts *layouts, MirTy ty, MirIdList *out) {
  ShapeBuild build = {.module = module, .layouts = layouts, .arena = ms_arena_new()};
  (void)shape_of(&build, ty);
  const bool *wants = descriptor_wants(&build);
  for (size_t i = 0; i < build.shapes.len; i++) if (wants[i]) mir_idlist_push(out, build.types.ptr[i]);
  shape_build_free(&build);
}

void mir_data_build(MirModule *module, const MirGlue *glue, MirData *out) {
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  *out = (MirData){0};
  DataCx cx = {.module = module, .glue = glue, .layouts = &layouts, .data = out};
  build_vtables(&cx);
  for (size_t i = 0; i < ms_names_count(&module->strings); i++) mir_idlist_push(&out->strings, MIR_NONE);
  for (size_t i = 0; i < module->blobs.len; i++) mir_idlist_push(&out->blobs, MIR_NONE);
  for (size_t i = 0; i < module->list_consts.len; i++) mir_idlist_push(&out->list_consts, MIR_NONE);
  for (int pass = 0; pass < 4; pass++) {
    for (size_t fi = 0; fi < module->funcs.len; fi++) {
      const MirFunc *func = &module->funcs.ptr[fi];
      for (size_t bi = 0; bi < func->blocks.len; bi++) {
        const MirBlockData *block = &func->blocks.ptr[bi];
        for (size_t ii = 0; ii < block->insts.len; ii++) {
          const MirInst *inst = &block->insts.ptr[ii];
          if (pass == 0) visit_constant(&cx, func, inst);
          else if (pass == 1) visit_unit(&cx, func, inst);
          else if (pass == 2) { if (inst->op == MOP_TypeDesc && inst->imm.tag == MI_TY) (void)mird_descriptor(&cx, inst->imm.a); }
          else visit_shape(&cx, inst);
        }
      }
    }
  }
  mir_layouts_free(&layouts);
}

/* ---- descriptor planning and aggregate eq/hash glue ---- */

static MsSpan runtime_descriptor(MirTyKind kind) {
  static const struct { uint8_t kind; const char *name; } rt[] = {
    {MK_INT, "msrt_desc_int"}, {MK_FLOAT, "msrt_desc_float"}, {MK_FLOAT32, "msrt_desc_float32"},
    {MK_BOOL, "msrt_desc_bool"}, {MK_STR, "msrt_desc_string"}, {MK_BYTES, "msrt_desc_bytes"},
  };
  for (size_t i = 0; i < MS_COUNT_OF(rt); i++) if (rt[i].kind == kind) return ms_span_of_text(rt[i].name);
  return (MsSpan){0};
}

static MirTy arg_or_none(const MirTyData *d, uint32_t i) { return i < d->nargs ? d->args[i] : MIR_NONE; }

static void plan_shape(const MirModule *module, MirLayouts *layouts, MirTy ty, MirDescPlan *plan) {
  const MirTyData *data = mir_ty_data(module, ty);
  const bool collection = data->kind == MK_OBJ && data->obj_class == MIR_OBJ_COLLECTION;
  if (data->kind == MK_LIST) { plan->kind = MIR_DESC_LIST; plan->inner[0] = data->elem; }
  else if (collection && data->nargs > 1) { plan->kind = MIR_DESC_MAP; plan->inner[0] = arg_or_none(data, 0); plan->inner[1] = arg_or_none(data, 1); }
  else if (collection) { plan->kind = MIR_DESC_SET; plan->inner[0] = arg_or_none(data, 0); }
  else if (data->kind == MK_OBJ || data->kind == MK_FN ||
           (data->kind == MK_OPT && mir_opt_is_nullable(layouts, data->elem))) plan->kind = MIR_DESC_SHARED;
  else if (!mir_needs_drop(module, ty)) plan->kind = MIR_DESC_POD;
  else { plan->kind = MIR_DESC_CUSTOM; plan->slot_glue = ty; }
}

MirDescPlan mir_desc_plan(const MirModule *module, MirLayouts *layouts, MirTy key) {
  const uint32_t scope = mir_ty_scope(key);
  const MirTy ty = mir_ty_unscoped(key);
  MirDescPlan plan = {.inner = {MIR_NONE, MIR_NONE}, .slot_glue = MIR_NONE};
  plan.runtime = runtime_descriptor((MirTyKind)mir_ty_data(module, ty)->kind);
  if (plan.runtime.len != 0) return plan;
  const MirMemLayout mem = mir_type_mem(layouts, ty);
  plan.size = mem.size; plan.align = mem.align; plan.kind = MIR_DESC_POD;
  if (scope == MIR_FORGOTTEN_SCOPE) return plan;
  plan_shape(module, layouts, ty, &plan);
  const MirTy wanted[2] = {key, ty};
  for (uint32_t pass = 0; pass < 2 && !plan.has_eq_hash; pass++) {
    for (size_t i = 0; i < module->desc_glue.len; i++) {
      const MirDescGlue *g = &module->desc_glue.ptr[i];
      if (g->ty == wanted[pass]) { plan.has_eq_hash = true; plan.eq = g->eq; plan.hash = g->hash; break; }
    }
  }
  for (uint32_t i = 0; i < 2; i++) {
    if (plan.inner[i] != MIR_NONE) plan.inner[i] = mir_ty_unscoped(plan.inner[i]) | scope << MIR_SCOPE_SHIFT;
  }
  return plan;
}

typedef struct GlueCx {
  MirModule *module;
  MirLayouts layouts;
  MirBits seen;
  uint32_t equals_extern, hash_extern;
} GlueCx;

static uint32_t declare_desc_fn(GlueCx *cx, const char *name, uint32_t nparams, MirTy ret) {
  MirParam params[3];
  for (uint32_t i = 0; i < nparams; i++) params[i] = (MirParam){MIR_PTR, MM_BORROW};
  const MirExtern ext = {.name = mir_name(cx->module, ms_span_of_text(name)), .params = params,
                         .nparams = nparams, .ret = ret, .leaf = true, .pure = true, .reads = true};
  return mir_extern_intern(cx->module, &ext);
}

static uint32_t make_desc_fn(GlueCx *cx, MirTy ty, bool equality) {
  MirParam params[2] = {{MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b;
  mir_b_init(&b, cx->module, mir_name(cx->module, ms_span_of_text(equality ? "desc.eq" : "desc.hash")), params,
             equality ? 2 : 1, equality ? MIR_BOOL : MIR_INT);
  MirValue args[2];
  mir_b_params(&b, args, equality ? 2 : 1);
  const MirValue call_args[3] = {mir_b_emit0(&b, MOP_Shape, mir_imm_ty(ty), MIR_PTR), args[0], equality ? args[1] : MIR_NONE};
  mir_b_ret(&b, mir_b_call_rt(&b, equality ? cx->equals_extern : cx->hash_extern, call_args, equality ? 3 : 2));
  MirFunc built;
  if (!mir_b_into_func(&b, &built)) return MIR_NONE;
  built.linkage = ML_INTERNAL;
  return mir_add_func(cx->module, &built);
}

static bool has_desc_glue(const GlueCx *cx, MirTy ty) {
  for (size_t i = 0; i < cx->module->desc_glue.len; i++) if (cx->module->desc_glue.ptr[i].ty == ty) return true;
  return false;
}

static void visit_desc_type(GlueCx *cx, MirTy key) {
  const MirTy ty = mir_ty_unscoped(key);
  if (ty == MIR_NONE || ty >= cx->seen.nbits || mir_bits_test(&cx->seen, ty)) return;
  mir_bits_set(&cx->seen, ty);
  const MirTyData *data = mir_ty_data(cx->module, ty);
  if (data->kind == MK_LIST) visit_desc_type(cx, data->elem);
  else if (data->kind == MK_OBJ && data->obj_class == MIR_OBJ_COLLECTION) {
    for (uint32_t i = 0; i < data->nargs && i < 2; i++) visit_desc_type(cx, data->args[i]);
  } else {
    MirDescPlan plan = {0};
    plan_shape(cx->module, &cx->layouts, ty, &plan);
    if ((plan.kind == MIR_DESC_CUSTOM || (data->kind == MK_OBJ && data->obj_class == MIR_OBJ_VALUE)) &&
        !has_desc_glue(cx, ty)) {
      const uint32_t eq = make_desc_fn(cx, ty, true), hash = make_desc_fn(cx, ty, false);
      if (eq != MIR_NONE && hash != MIR_NONE) mir_add_desc_glue(cx->module, ty, eq, hash);
    }
  }
}

void mir_desc_glue(MirModule *module) {
  MsArena scratch = ms_arena_new();
  GlueCx cx = {.module = module, .seen = mir_bits_new(&scratch, (uint32_t)module->types.kinds.len)};
  mir_layouts_init(&cx.layouts, module);
  cx.equals_extern = declare_desc_fn(&cx, "msstd_value_equals", 3, MIR_BOOL);
  cx.hash_extern = declare_desc_fn(&cx, "msstd_value_hash", 2, MIR_INT);
  for (size_t f = 0; f < module->funcs.len; f++) {
    const MirBlockList blocks = module->funcs.ptr[f].blocks;
    for (uint32_t b = 0; b < blocks.len; b++) {
      const MirBlockData *block = &blocks.ptr[b];
      for (uint32_t i = 0; i < block->insts.len; i++) {
        if (block->insts.ptr[i].op == MOP_TypeDesc && block->insts.ptr[i].imm.tag == MI_TY) {
          visit_desc_type(&cx, block->insts.ptr[i].imm.a);
        }
      }
    }
  }
  ms_arena_free(&scratch);
  mir_layouts_free(&cx.layouts);
}
