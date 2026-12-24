/* compiler/mirdata/mir_data.c: descriptors, desc glue, vtables, globals, constants, unit blocks, and shape tables. */
#include <stdio.h>
#include "abi/layout.h"
#include "abi/shape.h"
#include "base/map.h"
#include "base/string.h"
#include "compiler/mir/mir_internal.h"
#include "compiler/mir/mir_data.h"

typedef struct DataCx { MirModule *module; const MirGlue *glue; MirLayouts *layouts; MirData *data; } DataCx;
static void visit_constant(DataCx *cx, const MirInst *inst);
static uint32_t mird_string_sym(DataCx *cx, uint32_t id);
static uint32_t mird_unit_sym(DataCx *cx, MirTy ty, uint32_t alt, uint32_t case_index);

void mir_data_free(MirData *d) {
  mir_data_sym_list_free(&d->syms); mir_idlist_free(&d->vtables); mir_unit_list_free(&d->units);
  mir_idlist_free(&d->blobs); mir_idlist_free(&d->list_consts); mir_idlist_free(&d->strings);
  mir_desc_map_free(&d->descs); mir_desc_map_free(&d->shapes);
}

static uint32_t mird_add_sym(DataCx *cx, const MirDataSym *sym) { mir_data_sym_list_push(&cx->data->syms, *sym); return (uint32_t)cx->data->syms.len - 1; }
static MsSpan mird_name(DataCx *cx, const char *kind, uint32_t n) {
  char buf[64]; const int len = snprintf(buf, sizeof buf, "ms.%s.%u", kind, n);
  return ms_arena_copy(&cx->module->arena, ms_span_of((const uint8_t *)buf, len > 0 ? ((size_t)len < sizeof buf ? (size_t)len : sizeof buf - 1) : 0));
}
MirRef mir_static_ref(const MirData *d, const MirInst *inst) {
  if (inst->op == MOP_StaticAddr && inst->imm.tag == MI_FUNC) return (MirRef){.kind = MREF_FUNC, .index = inst->imm.a};
  const MirRef *ref = d == NULL ? NULL : mir_desc_map_get(mir_static_is_shape(inst) ? &d->shapes : &d->descs, inst->imm.a);
  return ref != NULL ? *ref : (MirRef){.kind = MREF_RUNTIME};
}
uint32_t mir_data_unit(const MirData *d, uint32_t alt, uint32_t ci) {
  for (size_t i = 0; i < d->units.len; i++) if (d->units.ptr[i].alt == alt && d->units.ptr[i].case_index == ci) return d->units.ptr[i].sym;
  return MIR_NONE;
}

/* ---- constants & descriptors ---- */

void mir_str_lit_words(MsSpan text, bool *is_static, uint64_t *lo, uint64_t *hi) {
  *is_static = text.len > MS_STRING_INLINE_MAX;
  if (*is_static) {
    bool ascii = true; for (size_t i = 0; i < text.len; i++) ascii = ascii && text.ptr[i] < 0x80;
    *lo = 0; *hi = text.len | ((uint64_t)MS_STRING_TAG_STATIC << MS_STRING_TAG_SHIFT) | (ascii ? MS_STRING_ASCII_FLAG : 0); return;
  }
  uint8_t words[16] = {0}; for (size_t i = 0; i < text.len; i++) words[i] = text.ptr[i];
  uint64_t first = 0, second = 0;
  for (uint32_t i = 0; i < 8; i++) { first |= (uint64_t)words[i] << (8 * i); second |= (uint64_t)words[8 + i] << (8 * i); }
  *lo = first; *hi = second | ((uint64_t)MS_STRING_TAG_INLINE << MS_STRING_TAG_SHIFT) | ((uint64_t)text.len << MS_STRING_INLINE_SHIFT);
}

static uint32_t mird_string_sym(DataCx *cx, uint32_t id) {
  const MsSpan text = ms_names_span(&cx->module->strings, id);
  if (cx->data->strings.ptr[id] != MIR_NONE || text.len <= MS_STRING_INLINE_MAX) return cx->data->strings.ptr[id];
  uint8_t *bytes = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, text.len + 1); __builtin_memcpy(bytes, text.ptr, text.len);
  const MirDataSym sym = {.name = mird_name(cx, "lit", id), .size = (uint32_t)text.len + 1, .align = 1, .bytes = ms_span_of(bytes, text.len + 1)};
  return cx->data->strings.ptr[id] = mird_add_sym(cx, &sym);
}

static MirReloc func_reloc(uint32_t offset, uint32_t func) { return (MirReloc){offset, {.kind = MREF_FUNC, .index = func}}; }
static void add_reloc(DataCx *cx, uint32_t sym, MirReloc r) { MirDataSym *e = &cx->data->syms.ptr[sym]; e->relocs[e->nrelocs++] = r; }

static MirRef mird_descriptor(DataCx *cx, MirTy key) {
  const MirRef *known = mir_desc_map_get(&cx->data->descs, key); if (known != NULL) return *known;
  const MirDescPlan plan = mir_desc_plan(cx->module, cx->layouts, key);
  MirRef to = {.kind = MREF_RUNTIME, .runtime = plan.runtime};
  if (plan.runtime.len == 0) {
    uint8_t *bytes = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, MIR_DESC_BYTES);
    mir_put_le64(bytes, (uint64_t)plan.size | (uint64_t)plan.align << 32); mir_put_le64(bytes + 8, plan.kind);
    const MirDataSym sym = {.name = mird_name(cx, "desc", (uint32_t)cx->data->syms.len), .size = MIR_DESC_BYTES, .align = 8,
                            .bytes = ms_span_of(bytes, MIR_DESC_BYTES), .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, 6)};
    to = (MirRef){.kind = MREF_DATA, .index = mird_add_sym(cx, &sym)};
  }
  mir_desc_map_put(&cx->data->descs, key, to);
  if (plan.runtime.len == 0) {
    for (uint32_t i = 0; i < 2; i++) if (plan.inner[i] != MIR_NONE) add_reloc(cx, to.index, (MirReloc){i == 0 ? MIR_DESC_INNER0 : MIR_DESC_INNER1, mird_descriptor(cx, plan.inner[i])});
    if (plan.slot_glue != MIR_NONE) { add_reloc(cx, to.index, func_reloc(MIR_DESC_DROP, mir_glue_find(cx->glue, MG_SLOT_DROP, plan.slot_glue, 0))); add_reloc(cx, to.index, func_reloc(MIR_DESC_COPY, mir_glue_find(cx->glue, MG_SLOT_COPY, plan.slot_glue, 0))); }
    if (plan.has_eq_hash) { add_reloc(cx, to.index, func_reloc(MIR_DESC_EQ, plan.eq)); add_reloc(cx, to.index, func_reloc(MIR_DESC_HASH, plan.hash)); }
  }
  return to;
}

/* ---- vtables and unit blocks ---- */

static void build_vtables(DataCx *cx) {
  const MirModule *module = cx->module;
  for (size_t i = 0; i < module->vtables.len; i++) {
    const MirVtable *vt = &module->vtables.ptr[i]; const MirTy data_ty = mir_ty_unscoped(vt->data_ty); const uint32_t nslots = vt->nmethods + 2;
    uint8_t *words = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, (size_t)(nslots + 2) * 8);
    mir_put_le64(words + (size_t)nslots * 8, mir_type_mem(cx->layouts, data_ty).size); mir_put_le64(words + (size_t)(nslots + 1) * 8, vt->type_id);
    MirDataSym sym = {.name = mird_name(cx, "vtable", (uint32_t)i), .size = (nslots + 2) * 8, .align = 8,
                      .bytes = ms_span_of(words, (size_t)(nslots + 2) * 8), .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, nslots)};
    sym.relocs[sym.nrelocs++] = func_reloc(0, vt->close_drop != 0 ? vt->close_drop - 1 : mir_glue_find(cx->glue, MG_BLOCK_DROP, data_ty, 0));
    for (uint32_t m = 0; m < vt->nmethods; m++) sym.relocs[sym.nrelocs++] = func_reloc((m + 1) * 8, vt->methods[m]);
    sym.relocs[sym.nrelocs++] = func_reloc((vt->nmethods + 1) * 8, (vt->close_drop != 0 || vt->deny_clone) ? mir_glue_find(cx->glue, MG_BLOCK_CLONE_DENY, MIR_VOID, 0) : mir_glue_find(cx->glue, MG_BLOCK_CLONE, data_ty, 0));
    mir_idlist_push(&cx->data->vtables, mird_add_sym(cx, &sym));
  }
}

static uint32_t mird_unit_sym(DataCx *cx, MirTy ty, uint32_t alt, uint32_t case_index) {
  uint32_t size = 0; const uint32_t known = mir_data_unit(cx->data, alt, case_index);
  if (known != MIR_NONE || cx->module->alts.ptr[alt].cases[case_index].nfields != 0 || !mir_boxed_block_size(cx->layouts, ty, &size)) return known;
  size = size < 8 ? 8 : size; uint8_t *bytes = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, size); mir_put_le64(bytes, case_index);
  char buf[64]; const int len = snprintf(buf, sizeof buf, "ms.unit.%u.%u", alt, case_index);
  const MirDataSym sym = {.name = ms_arena_copy(&cx->module->arena, ms_span_of((const uint8_t *)buf, len > 0 ? ((size_t)len < sizeof buf ? (size_t)len : sizeof buf - 1) : 0)),
                          .size = size, .align = 8, .bytes = ms_span_of(bytes, size)};
  const uint32_t made = mird_add_sym(cx, &sym); mir_unit_list_push(&cx->data->units, (MirUnit){alt, case_index, made}); return made;
}

static void visit_unit(DataCx *cx, const MirFunc *func, const MirInst *inst) {
  if (inst->op == MOP_AltNew) (void)mird_unit_sym(cx, mir_value_ty(func, inst->res), inst->imm.a, inst->imm.b);
}

/* ---- shape tables ---- */

MS_LIST_DEFINE(ShapeList, shape_list, MsShape)
MS_LIST_DEFINE(MemberList, member_list, MsShapeMember)
MS_LIST_DEFINE(ByteList, byte_list, uint8_t)

typedef struct ShapeBuild { const MirModule *module; MirLayouts *layouts; MsArena arena; ShapeList shapes; MemberList members; ByteList strings; MirTyList types; } ShapeBuild;

static uint32_t add_name(ShapeBuild *b, MsSpan text) {
  const uint32_t at = (uint32_t)b->strings.len; uint8_t *dst = byte_list_extend(&b->strings, text.len + 1);
  if (text.len > 0) __builtin_memcpy(dst, text.ptr, text.len); dst[text.len] = 0; return at;
}
static uint32_t add_mir_name(ShapeBuild *b, MsName n) { return add_name(b, ms_names_span(&b->module->names, n)); }
static uint32_t add_type_name(ShapeBuild *b, MsName n) {
  MsSpan text = ms_names_span(&b->module->names, n);
  for (size_t at = 0; at < text.len; at++) if (text.ptr[at] == '[') { text.len = at; break; }
  return add_name(b, text);
}
static MsShape scalar_shape(MsShapeKind kind, uint32_t size) {
  return (MsShape){.kind = (uint8_t)kind, .align = (uint16_t)(size == 0 ? 1 : (size > 8 ? 8 : size)), .size = size,
                   .name = MS_SHAPE_NONE, .first = MS_SHAPE_NONE, .elem = MS_SHAPE_NONE, .value = MS_SHAPE_NONE, .extra = MS_SHAPE_NONE};
}

static uint32_t shape_of(ShapeBuild *build, MirTy ty);
static uint32_t embed_shape(ShapeBuild *build, uint32_t shape_index, const uint32_t *abs, size_t n);

static bool plain_shape(const MirTyData *data, MsShape *out) {
  static const struct { uint8_t mir, shape, size; } tbl[] = {
    {MK_VOID, MS_SHAPE_VOID, 0}, {MK_BOOL, MS_SHAPE_BOOL, 1}, {MK_INT, MS_SHAPE_INT, 8}, {MK_INT8, MS_SHAPE_INT, 1},
    {MK_INT16, MS_SHAPE_INT, 2}, {MK_INT32, MS_SHAPE_INT, 4}, {MK_UINT8, MS_SHAPE_UINT, 1}, {MK_UINT16, MS_SHAPE_UINT, 2},
    {MK_UINT32, MS_SHAPE_UINT, 4}, {MK_UINT64, MS_SHAPE_UINT, 8}, {MK_FLOAT, MS_SHAPE_FLOAT, 8}, {MK_FLOAT32, MS_SHAPE_FLOAT, 4},
    {MK_STR, MS_SHAPE_STRING, 16}, {MK_FN, MS_SHAPE_FUNCTION, 8}, {MK_PTR, MS_SHAPE_OPAQUE, 8}, {MK_IFACE, MS_SHAPE_OPAQUE, 8},
  };
  for (size_t i = 0; i < MS_COUNT_OF(tbl); i++) if (tbl[i].mir == data->kind) { *out = scalar_shape((MsShapeKind)tbl[i].shape, tbl[i].size); return true; }
  return false;
}

static void fill_slot(ShapeBuild *b, MsShape *s, MirTy ty) { const MirMemLayout mem = mir_type_mem(b->layouts, ty); s->size = mem.size; s->align = (uint16_t)mem.align; }

static void optional_shape(ShapeBuild *build, MirTy ty, MsShape *shape) {
  const MirTy elem = mir_opt_elem(build->module, ty); MirLayouts *layouts = build->layouts;
  shape->kind = MS_SHAPE_OPTIONAL; fill_slot(build, shape, ty); shape->elem = shape_of(build, elem);
  if (mir_opt_has_flag(layouts, ty)) {
    const MsSpan leaves = mir_leaves(layouts, ty);
    if (leaves.len > 1) {
      uint32_t stack_offsets[64] = {0};
      uint32_t *offsets = leaves.len <= 64 ? stack_offsets : MS_ARENA_NEW_ARRAY(&build->arena, uint32_t, leaves.len);
      (void)mir_type_layout(layouts, ty, offsets);
      shape->extra = offsets[1];
      shape->elem = embed_shape(build, shape->elem, offsets + 1, leaves.len - 1);
    } else shape->extra = 8;
  } else shape->flags |= MS_SHAPE_NULLABLE | (mir_layouts_opt_boxed(layouts, elem) ? MS_SHAPE_HEAP_PAYLOAD : 0) |
                         (mir_shape(layouts, ty)->niche == MIR_NICHE_STR ? MS_SHAPE_STR_NICHE : 0);
}

static uint32_t push_copy(ShapeBuild *b, uint32_t original, MsShape copy) {
  const uint32_t index = (uint32_t)b->shapes.len; shape_list_push(&b->shapes, copy); mir_tylist_push(&b->types, b->types.ptr[original]); return index;
}

static uint32_t embed_optional(ShapeBuild *b, uint32_t si, const uint32_t *abs, size_t n) {
  const MsShape s = b->shapes.ptr[si]; if ((s.flags & MS_SHAPE_NULLABLE) != 0 || n < 2) return si;
  MsShape copy = s; copy.extra = abs[1] - abs[0]; copy.elem = embed_shape(b, s.elem, abs + 1, n - 1);
  return (copy.extra == s.extra && copy.elem == s.elem) ? si : push_copy(b, si, copy);
}

static uint32_t embed_fields(ShapeBuild *b, const MirTypeDef *def, uint32_t old_first, const uint32_t *abs, size_t n, const uint32_t *counts, uint32_t *offsets, uint32_t *kids, bool *changed) {
  uint32_t start = 0;
  for (uint32_t i = 0; i < def->nfields; i++) {
    const uint32_t leaves = counts[i], old_shape = old_first == MS_SHAPE_NONE ? shape_of(b, def->fields[i].ty) : b->members.ptr[old_first + i].shape;
    const bool placed = start + leaves <= n && leaves > 0;
    offsets[i] = placed ? abs[start] - abs[0] : (old_first == MS_SHAPE_NONE ? 0 : b->members.ptr[old_first + i].offset);
    kids[i] = placed ? embed_shape(b, old_shape, abs + start, leaves) : old_shape;
    if (old_first != MS_SHAPE_NONE && (offsets[i] != b->members.ptr[old_first + i].offset || kids[i] != old_shape)) *changed = true;
    start += leaves;
  }
  return start;
}

static void push_fields(ShapeBuild *b, const MirTypeDef *def, uint32_t old_first, const uint32_t *offsets, const uint32_t *kids) {
  for (uint32_t i = 0; i < def->nfields; i++) {
    MsShapeMember m = old_first != MS_SHAPE_NONE ? b->members.ptr[old_first + i]
                                                  : (MsShapeMember){.name = add_mir_name(b, def->fields[i].name), .flags = def->fields[i].default_fn1 != 0 ? MS_SHAPE_MEMBER_DEFAULT : 0, .reserved = def->fields[i].default_fn1};
    m.shape = kids[i]; m.offset = offsets[i]; member_list_push(&b->members, m);
  }
}

static uint32_t *inline_counts(ShapeBuild *b, const MirTypeDef *def) {
  uint32_t *c = MS_ARENA_NEW_ARRAY(&b->arena, uint32_t, (size_t)def->nfields + 1);
  for (uint32_t i = 0; i < def->nfields; i++) c[i] = (uint32_t)mir_leaves(b->layouts, def->fields[i].ty).len;
  return c;
}

static void embed_leaves(ShapeBuild *b, MirTy ty, MsShape *copy, const uint32_t *abs, size_t n) {
  const MsSpan leaves = mir_leaves(b->layouts, ty); if (leaves.len != n) return;
  uint32_t *own = MS_ARENA_NEW_ARRAY(&b->arena, uint32_t, n + 1); (void)mir_type_layout(b->layouts, ty, own);
  copy->flags |= MS_SHAPE_EMBEDDED; copy->value = (uint32_t)b->members.len;
  member_list_push(&b->members, (MsShapeMember){.name = MS_SHAPE_NONE, .shape = MS_SHAPE_NONE, .count = (uint32_t)n});
  for (size_t leaf = 0; leaf < n; leaf++)
    member_list_push(&b->members, (MsShapeMember){.name = MS_SHAPE_NONE, .shape = MS_SHAPE_NONE, .offset = abs[leaf] - abs[0], .tag = own[leaf], .count = mir_leaf_size((MirLeaf)leaves.ptr[leaf])});
}

static uint32_t embed_record(ShapeBuild *b, uint32_t si, const uint32_t *abs, size_t n) {
  const MsShape s = b->shapes.ptr[si]; const MirTypeDef *def = &b->module->type_defs.ptr[mir_ty_data(b->module, b->types.ptr[si])->id];
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&b->arena, uint32_t, (size_t)def->nfields + 1), *kids = MS_ARENA_NEW_ARRAY(&b->arena, uint32_t, (size_t)def->nfields + 1);
  bool changed = false;
  if (embed_fields(b, def, s.first, abs, n, inline_counts(b, def), offsets, kids, &changed) > n || !changed) return si;
  MsShape copy = s; copy.first = (uint32_t)b->members.len; push_fields(b, def, s.first, offsets, kids);
  embed_leaves(b, b->types.ptr[si], &copy, abs, n); return push_copy(b, si, copy);
}

static void record_shape(ShapeBuild *b, MirTy ty, const MirTyData *data, MsShape *s) {
  MirLayouts *layouts = b->layouts; const MirTypeDef *def = &b->module->type_defs.ptr[data->id];
  if (def->c_union) {
    s->kind = MS_SHAPE_OPAQUE; s->name = add_type_name(b, def->name); fill_slot(b, s, ty); return;
  }
  if (def->c_array) {
    s->kind = MS_SHAPE_ARRAY; s->name = add_type_name(b, def->name); fill_slot(b, s, ty);
    s->count = def->nfields; s->value = s->size;
    if (def->nfields > 0) {
      const MirTy elem_ty = def->fields[0].ty;
      s->elem = shape_of(b, elem_ty);
      s->extra = def->nfields > 1 ? mir_field_offset(layouts, data->id, 1) : mir_type_mem(layouts, elem_ty).size;
    }
    return;
  }
  const bool is_map = def->map_key1 != 0 && def->map_val1 != 0, is_set = def->map_key1 != 0 && def->map_val1 == 0;
  s->kind = def->decimal ? MS_SHAPE_DECIMAL : def->bytes ? MS_SHAPE_BYTES : def->ip ? MS_SHAPE_IP
          : def->cidr ? MS_SHAPE_CIDR : def->seq_elem1 != 0 ? MS_SHAPE_LIST
          : is_map ? MS_SHAPE_MAP : is_set ? MS_SHAPE_SET : def->shared_elem1 != 0 ? MS_SHAPE_SHARED : MS_SHAPE_RECORD;
  s->flags |= ((def->opaque && !def->bytes && def->seq_elem1 == 0 && def->map_key1 == 0 && def->shared_elem1 == 0) ? MS_SHAPE_NAME_ONLY : 0) |
              (def->text_fn1 != 0 ? MS_SHAPE_TEXT_FORM : 0) | (def->json_fn1 != 0 ? MS_SHAPE_JSON_FORM : 0);
  s->name = add_type_name(b, def->name);
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&b->arena, uint32_t, (size_t)def->nfields + 1), *kids = MS_ARENA_NEW_ARRAY(&b->arena, uint32_t, (size_t)def->nfields + 1);
  fill_slot(b, s, ty);
  const MsSpan leaves = mir_leaves(layouts, ty);
  uint32_t *counts = inline_counts(b, def);
  if (def->decimal || def->bytes || def->seq_elem1 != 0 || def->map_key1 != 0 || def->shared_elem1 != 0) {
    if (def->seq_elem1 != 0) s->elem = shape_of(b, def->seq_elem1 - 1);
    if (def->shared_elem1 != 0) s->elem = shape_of(b, def->shared_elem1 - 1);
    if (def->map_key1 != 0) {
      s->elem = shape_of(b, def->map_key1 - 1);
      s->value = is_map ? shape_of(b, def->map_val1 - 1) : MS_SHAPE_NONE;
      if (def->map_slot1 != 0) {
        const MirTy slot_ty = def->map_slot1 - 1;
        const uint32_t slot_id = mir_ty_data(b->module, slot_ty)->id;
        s->first = mir_field_offset(layouts, slot_id, 1);
        s->count = is_map ? mir_field_offset(layouts, slot_id, 2) : 0;
        s->extra = mir_type_mem(layouts, slot_ty).size;
      }
      return;
    }
    s->first = (uint32_t)b->members.len;
    return;
  }
  uint32_t *abs = MS_ARENA_NEW_ARRAY(&b->arena, uint32_t, leaves.len + 1);
  (void)mir_type_layout(layouts, ty, abs);
  bool changed = false; (void)embed_fields(b, def, MS_SHAPE_NONE, abs, leaves.len, counts, offsets, kids, &changed);
  s->first = (uint32_t)b->members.len; s->count = def->nfields; push_fields(b, def, MS_SHAPE_NONE, offsets, kids);
}

static uint32_t alt_members(ShapeBuild *b, const MirAltDef *def, const MirAltFields *fields, const uint32_t *abs, size_t n, uint32_t old_first, bool *changed) {
  const uint32_t total = fields->case_start[fields->ncases];
  uint32_t *shapes = MS_ARENA_NEW_ARRAY(&b->arena, uint32_t, (size_t)total + 1), *offs = MS_ARENA_NEW_ARRAY(&b->arena, uint32_t, (size_t)total + 1);
  for (uint32_t i = 0; i < total; i++) {
    const MirAltField *field = &fields->fields[i];
    const uint32_t old = old_first == MS_SHAPE_NONE ? shape_of(b, field->ty) : b->members.ptr[old_first + def->ncases + i].shape;
    shapes[i] = old; offs[i] = 0; bool placed = field->nleaves > 0;
    uint32_t *gathered = MS_ARENA_NEW_ARRAY(&b->arena, uint32_t, (size_t)field->nleaves + 1);
    for (uint32_t leaf = 0; leaf < field->nleaves && placed; leaf++) { placed = field->leaves[leaf] < n; gathered[leaf] = placed ? abs[field->leaves[leaf]] : 0; }
    if (placed) { offs[i] = gathered[0] - abs[0]; shapes[i] = embed_shape(b, old, gathered, field->nleaves); }
    if (old_first != MS_SHAPE_NONE && (shapes[i] != old || offs[i] != b->members.ptr[old_first + def->ncases + i].offset)) *changed = true;
  }
  const uint32_t cases_at = (uint32_t)b->members.len;
  for (uint32_t k = 0; k < def->ncases; k++)
    member_list_push(&b->members, (MsShapeMember){.name = old_first == MS_SHAPE_NONE ? add_mir_name(b, def->cases[k].name) : b->members.ptr[old_first + k].name,
                                                  .shape = MS_SHAPE_NONE, .tag = k, .first = cases_at + def->ncases + fields->case_start[k], .count = fields->case_start[k + 1] - fields->case_start[k]});
  for (uint32_t k = 0; k < def->ncases; k++)
    for (uint32_t at = fields->case_start[k]; at < fields->case_start[k + 1]; at++) {
      const uint32_t name_at = at - fields->case_start[k];
      MsShapeMember m = {.name = MS_SHAPE_NONE, .shape = shapes[at], .offset = offs[at]};
      if (old_first != MS_SHAPE_NONE) m.name = b->members.ptr[old_first + def->ncases + at].name;
      else if (name_at < def->cases[k].nfields) m.name = add_mir_name(b, def->cases[k].fields[name_at].name);
      member_list_push(&b->members, m);
    }
  return cases_at;
}

static uint32_t embed_alternative(ShapeBuild *b, uint32_t si, const uint32_t *abs, size_t n) {
  const MsShape s = b->shapes.ptr[si]; const MirTy ty = b->types.ptr[si]; const MirTyData *d = mir_ty_data(b->module, ty);
  bool changed = false; const uint32_t before = (uint32_t)b->members.len;
  const uint32_t first = alt_members(b, &b->module->alts.ptr[d->id], mir_alt_fields(b->layouts, d->id), abs, n, s.first, &changed);
  if (!changed) { b->members.len = before; return si; }
  MsShape copy = s; copy.first = first; embed_leaves(b, ty, &copy, abs, n); return push_copy(b, si, copy);
}

static uint32_t embed_shape(ShapeBuild *b, uint32_t si, const uint32_t *abs, size_t n) {
  const MsShape s = b->shapes.ptr[si]; if (n == 0 || si == MS_SHAPE_NONE || (s.flags & MS_SHAPE_BOXED) != 0) return si;
  return s.kind == MS_SHAPE_OPTIONAL ? embed_optional(b, si, abs, n) : (s.kind == MS_SHAPE_RECORD || s.kind == MS_SHAPE_IP || s.kind == MS_SHAPE_CIDR) ? embed_record(b, si, abs, n) : s.kind == MS_SHAPE_ALTERNATIVE ? embed_alternative(b, si, abs, n) : si;
}

static void alternative_shape(ShapeBuild *b, MirTy ty, const MirTyData *data, MsShape *s) {
  MirLayouts *layouts = b->layouts; const MirAltDef *def = &b->module->alts.ptr[data->id]; const MirAltFields *fields = mir_alt_fields(layouts, data->id);
  uint32_t block_size = 0; const bool boxed = mir_boxed_block_size(layouts, ty, &block_size);
  const MirShape *flat = mir_shape(layouts, ty); const MsSpan leaves = boxed ? flat->block : flat->leaves;
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&b->arena, uint32_t, leaves.len + 1);
  __builtin_memcpy(offsets, boxed ? flat->block_offsets : flat->offsets, leaves.len * sizeof *offsets);
  s->kind = MS_SHAPE_ALTERNATIVE;
  s->flags |= (def->opaque ? MS_SHAPE_NAME_ONLY : 0) | (def->text_fn1 != 0 ? MS_SHAPE_TEXT_FORM : 0) | (def->json_fn1 != 0 ? MS_SHAPE_JSON_FORM : 0) | (mir_json_tree_shape(b->module, ty) ? MS_SHAPE_JSON_TREE : 0);
  s->name = add_type_name(b, def->name); s->extra = 0;
  if (boxed) { s->flags |= MS_SHAPE_BOXED; s->size = 8; s->align = 8; s->value = block_size; }
  else { fill_slot(b, s, ty); if (flat->leaves.ptr[0] == MIR_LEAF_I8) s->flags |= MS_SHAPE_BYTE_TAG; }
  bool changed = false; s->first = alt_members(b, def, fields, offsets, leaves.len, MS_SHAPE_NONE, &changed); s->count = def->ncases;
}

static void hook_functions(const ShapeBuild *b, size_t index, uint32_t *text, uint32_t *json) {
  const MirTyData *d = mir_ty_data(b->module, b->types.ptr[index]); *text = *json = 0;
  if (d->kind == MK_TYPE) { *text = b->module->type_defs.ptr[d->id].text_fn1; *json = b->module->type_defs.ptr[d->id].json_fn1; }
  else if (d->kind == MK_ALTERNATIVE) { *text = b->module->alts.ptr[d->id].text_fn1; *json = b->module->alts.ptr[d->id].json_fn1; }
  else if (d->kind == MK_OBJ) for (size_t at = 0; at < b->module->obj_hooks.len; at++) if (b->module->obj_hooks.ptr[at].ty == b->types.ptr[index]) { *text = b->module->obj_hooks.ptr[at].text_fn1; *json = b->module->obj_hooks.ptr[at].json_fn1; }
}
static uint32_t tree_function(const ShapeBuild *b, size_t index) { const MirTyData *d = mir_ty_data(b->module, b->types.ptr[index]); return d->kind == MK_ALTERNATIVE ? b->module->alts.ptr[d->id].tree_fn1 : 0; }

static uint32_t build_shape(ShapeBuild *b, MirTy ty, uint32_t index) {
  const MirTyData *d = mir_ty_data(b->module, ty); MsShape s = scalar_shape(MS_SHAPE_OPAQUE, 8);
  if (plain_shape(d, &s)) { b->shapes.ptr[index] = s; return index; }
  if (d->kind == MK_REF) { s.kind = MS_SHAPE_BORROW; s.elem = shape_of(b, d->elem); }
  else if (d->is_opt) optional_shape(b, ty, &s);
  else if (d->kind == MK_TYPE) record_shape(b, ty, d, &s);
  else if (d->kind == MK_ALTERNATIVE) alternative_shape(b, ty, d, &s);
  else if (d->kind == MK_ARRAY) {
    s.kind = MS_SHAPE_ARRAY; s.flags |= MS_SHAPE_BOXED; s.size = 8; s.align = 8;
    s.count = d->id; s.elem = shape_of(b, d->elem);
    s.extra = mir_type_mem(b->layouts, d->elem).size; s.value = s.count * s.extra;
  } else if (d->kind == MK_VEC) {
    s.kind = MS_SHAPE_ARRAY; fill_slot(b, &s, ty);
    s.count = d->id; s.elem = shape_of(b, d->elem);
    s.extra = mir_type_mem(b->layouts, d->elem).size; s.value = s.size;
  } else if (d->kind == MK_OBJ && d->obj_class == MIR_OBJ_COLLECTION) {
    fill_slot(b, &s, ty); s.kind = d->nargs > 1 ? MS_SHAPE_MAP : MS_SHAPE_SET; s.size = MIR_MAP_WORDS * 8; s.align = 8;
    s.elem = d->nargs > 0 ? shape_of(b, d->args[0]) : MS_SHAPE_NONE; s.value = d->nargs > 1 ? shape_of(b, d->args[1]) : MS_SHAPE_NONE;
  } else if (d->kind == MK_OBJ) {
    uint32_t text = 0, json = 0; hook_functions(b, index, &text, &json);
    s.kind = d->obj_class == MIR_OBJ_VALUE ? MS_SHAPE_BIGINT : MS_SHAPE_OBJECT;
    s.flags |= (text != 0 ? MS_SHAPE_TEXT_FORM : 0) | (json != 0 ? MS_SHAPE_JSON_FORM : 0); s.name = add_mir_name(b, d->name);
  }
  b->shapes.ptr[index] = s; return index;
}

static uint32_t shape_of(ShapeBuild *b, MirTy ty) {
  const MirTy key = mir_ty_unscoped(ty);
  for (size_t i = 0; i < b->types.len; i++) if (b->types.ptr[i] == key) return (uint32_t)i;
  const uint32_t index = (uint32_t)b->shapes.len;
  shape_list_push(&b->shapes, scalar_shape(MS_SHAPE_OPAQUE, 8)); mir_tylist_push(&b->types, key);
  return build_shape(b, key, index);
}

static void want_child(const ShapeBuild *b, bool *wants, uint32_t c) { if (c != MS_SHAPE_NONE && c < b->shapes.len && b->shapes.ptr[c].kind > MS_SHAPE_BYTES) wants[c] = true; }

static bool *descriptor_wants(ShapeBuild *b, uint32_t root) {
  bool *wants = MS_ARENA_NEW_ARRAY(&b->arena, bool, b->shapes.len + 1);
  want_child(b, wants, root);
  for (size_t i = 0; i < b->shapes.len; i++) {
    const MsShape *s = &b->shapes.ptr[i]; if (tree_function(b, i) != 0) wants[i] = true;
    if (s->kind == MS_SHAPE_LIST || s->kind == MS_SHAPE_ARRAY || s->kind == MS_SHAPE_MAP || s->kind == MS_SHAPE_SET || s->kind == MS_SHAPE_SHARED) {
      wants[i] = true; want_child(b, wants, s->elem); if (s->kind == MS_SHAPE_MAP) want_child(b, wants, s->value);
    } else if (s->kind == MS_SHAPE_OPTIONAL) {
      want_child(b, wants, s->elem);
    } else if (s->kind == MS_SHAPE_RECORD) {
      for (uint32_t at = 0; at < s->count && s->first + at < b->members.len; at++) want_child(b, wants, b->members.ptr[s->first + at].shape);
    } else if (s->kind == MS_SHAPE_ALTERNATIVE) {
      for (uint32_t at = 0; at < s->count && s->first + at < b->members.len; at++) {
        const MsShapeMember *c = &b->members.ptr[s->first + at];
        for (uint32_t f = 0; f < c->count && c->first + f < b->members.len; f++)
          want_child(b, wants, b->members.ptr[c->first + f].shape);
      }
    }
  }
  return wants;
}

static MsSpan image_bytes(ShapeBuild *b, uint32_t root) {
  const uint32_t shapes_at = sizeof(MsShapeImage), members_at = shapes_at + (uint32_t)b->shapes.len * (uint32_t)sizeof(MsShape);
  const uint32_t strings_at = members_at + (uint32_t)b->members.len * (uint32_t)sizeof(MsShapeMember), size = strings_at + (uint32_t)b->strings.len;
  uint8_t *bytes = MS_ARENA_NEW_ARRAY(&b->arena, uint8_t, (size_t)size + 8);
  const uint32_t header[8] = {MS_SHAPE_MAGIC, shapes_at, (uint32_t)b->shapes.len, members_at, (uint32_t)b->members.len, strings_at, (uint32_t)b->strings.len, root};
  for (uint32_t i = 0; i < 8; i++) mir_put_le32(bytes + 4 * i, header[i]);
  for (size_t i = 0; i < b->shapes.len; i++) {
    uint8_t *at = bytes + shapes_at + i * sizeof(MsShape); const MsShape *s = &b->shapes.ptr[i];
    at[0] = s->kind; at[1] = s->flags; at[2] = (uint8_t)(s->align & 0xff); at[3] = (uint8_t)(s->align >> 8);
    const uint32_t w[7] = {s->size, s->name, s->first, s->count, s->elem, s->value, s->extra};
    for (uint32_t j = 0; j < 7; j++) mir_put_le32(at + 4 + 4 * j, w[j]);
  }
  for (size_t i = 0; i < b->members.len; i++) {
    uint8_t *at = bytes + members_at + i * sizeof(MsShapeMember); const MsShapeMember *m = &b->members.ptr[i];
    const uint32_t w[8] = {m->name, m->shape, m->offset, m->tag, m->first, m->count, m->flags, 0};
    for (uint32_t j = 0; j < 8; j++) mir_put_le32(at + 4 * j, w[j]);
  }
  if (b->strings.len > 0) __builtin_memcpy(bytes + strings_at, b->strings.ptr, b->strings.len);
  return ms_span_of(bytes, size);
}

static uint32_t hook_symbol(DataCx *cx, ShapeBuild *b, uint32_t root, uint32_t number) {
  const bool *wants = descriptor_wants(b, root); uint32_t wanted = 0;
  for (size_t i = 0; i < b->shapes.len; i++) { uint32_t t, j; hook_functions(b, i, &t, &j); wanted += (wants[i] ? 1 : 0) + (t != 0 ? 1 : 0) + (j != 0 ? 1 : 0) + (tree_function(b, i) != 0 ? 1 : 0); }
  if (wanted == 0) return MIR_NONE;
  const uint32_t entry = (uint32_t)sizeof(MsShapeHook);
  MirDataSym sym = {.name = mird_name(cx, "shape.hooks", number), .size = (uint32_t)b->shapes.len * entry, .align = 8, .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, wanted)};
  for (size_t i = 0; i < b->shapes.len; i++) {
    uint32_t t, j; hook_functions(b, i, &t, &j); const uint32_t tr = tree_function(b, i);
    if (wants[i]) sym.relocs[sym.nrelocs++] = (MirReloc){(uint32_t)i * entry, mird_descriptor(cx, b->types.ptr[i])};
    if (t != 0) sym.relocs[sym.nrelocs++] = func_reloc((uint32_t)(i * entry + offsetof(MsShapeHook, to_text)), t - 1);
    if (j != 0) sym.relocs[sym.nrelocs++] = func_reloc((uint32_t)(i * entry + offsetof(MsShapeHook, json_encode)), j - 1);
    if (tr != 0) sym.relocs[sym.nrelocs++] = func_reloc((uint32_t)(i * entry + offsetof(MsShapeHook, tree_ctor)), tr - 1);
  }
  return mird_add_sym(cx, &sym);
}

static uint32_t defaults_symbol(DataCx *cx, ShapeBuild *b, uint32_t number) {
  uint32_t wanted = 0; for (size_t i = 0; i < b->members.len; i++) wanted += b->members.ptr[i].reserved != 0 ? 1 : 0;
  if (wanted == 0) return MIR_NONE;
  MirDataSym sym = {.name = mird_name(cx, "shape.defaults", number), .size = (uint32_t)b->members.len * 8, .align = 8, .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, wanted)};
  for (size_t i = 0; i < b->members.len; i++) if (b->members.ptr[i].reserved != 0) sym.relocs[sym.nrelocs++] = func_reloc((uint32_t)i * 8, b->members.ptr[i].reserved - 1);
  return mird_add_sym(cx, &sym);
}

static void shape_build_free(ShapeBuild *b) { shape_list_free(&b->shapes); member_list_free(&b->members); byte_list_free(&b->strings); mir_tylist_free(&b->types); ms_arena_free(&b->arena); }

static void visit_shape(DataCx *cx, const MirInst *inst) {
  if (!mir_static_is_shape(inst) || mir_desc_map_get(&cx->data->shapes, inst->imm.a) != NULL) return;
  ShapeBuild build = {.module = cx->module, .layouts = cx->layouts, .arena = ms_arena_new()};
  const uint32_t root = shape_of(&build, inst->imm.a), number = (uint32_t)cx->data->syms.len;
  const MsSpan image = ms_arena_copy(&cx->module->arena, image_bytes(&build, root));
  const MirDataSym image_sym = {.name = mird_name(cx, "shape.image", number), .size = (uint32_t)image.len, .align = 8, .bytes = image};
  const uint32_t image_at = mird_add_sym(cx, &image_sym), hooks_at = hook_symbol(cx, &build, root, number), defaults_at = defaults_symbol(cx, &build, number);
  MirDataSym table = {.name = mird_name(cx, "shape", number), .size = (uint32_t)sizeof(MsShapeTable), .align = 8, .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, 3)};
  table.relocs[table.nrelocs++] = (MirReloc){(uint32_t)offsetof(MsShapeTable, image), {.kind = MREF_DATA, .index = image_at}};
  if (hooks_at != MIR_NONE) table.relocs[table.nrelocs++] = (MirReloc){(uint32_t)offsetof(MsShapeTable, hooks), {.kind = MREF_DATA, .index = hooks_at}};
  if (defaults_at != MIR_NONE) table.relocs[table.nrelocs++] = (MirReloc){(uint32_t)offsetof(MsShapeTable, defaults), {.kind = MREF_DATA, .index = defaults_at}};
  mir_desc_map_put(&cx->data->shapes, inst->imm.a, (MirRef){.kind = MREF_DATA, .index = mird_add_sym(cx, &table)});
  shape_build_free(&build);
}

void mir_shape_desc_types(const MirModule *module, MirLayouts *layouts, MirTy ty, MirIdList *out) {
  ShapeBuild build = {.module = module, .layouts = layouts, .arena = ms_arena_new()};
  const uint32_t root = shape_of(&build, ty);
  const bool *wants = descriptor_wants(&build, root);
  for (size_t i = 0; i < build.shapes.len; i++) if (wants[i]) mir_idlist_push(out, build.types.ptr[i]);
  shape_build_free(&build);
}

void mir_data_build(MirModule *module, const MirGlue *glue, MirData *out) {
  MirLayouts layouts; mir_layouts_init(&layouts, module); *out = (MirData){0};
  DataCx cx = {.module = module, .glue = glue, .layouts = &layouts, .data = out};
  build_vtables(&cx);
  for (size_t i = 0; i < ms_names_count(&module->strings); i++) mir_idlist_push(&out->strings, MIR_NONE);
  for (size_t i = 0; i < module->blobs.len; i++) mir_idlist_push(&out->blobs, MIR_NONE);
  for (size_t i = 0; i < module->list_consts.len; i++) mir_idlist_push(&out->list_consts, MIR_NONE);
  for (int pass = 0; pass < 4; pass++)
    for (size_t fi = 0; fi < module->funcs.len; fi++)
      for (size_t bi = 0; bi < module->funcs.ptr[fi].blocks.len; bi++)
        for (size_t ii = 0; ii < module->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
          const MirInst *inst = &module->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
          if (pass == 0) visit_constant(&cx, inst);
          else if (pass == 1) visit_unit(&cx, &module->funcs.ptr[fi], inst);
          else if (pass == 2) { if (inst->op == MOP_StaticAddr && inst->imm.tag == MI_TY && inst->imm.b == 0) (void)mird_descriptor(&cx, inst->imm.a); }
          else visit_shape(&cx, inst);
        }
  mir_layouts_free(&layouts);
}

/* ---- descriptor planning and aggregate eq/hash glue ---- */

static MsSpan runtime_descriptor(MirTyKind kind) {
  static const struct { uint8_t kind; const char *name; } rt[] = {
    {MK_INT, "msrt_desc_int"}, {MK_FLOAT, "msrt_desc_float"}, {MK_FLOAT32, "msrt_desc_float32"},
    {MK_BOOL, "msrt_desc_bool"}, {MK_STR, "msrt_desc_string"},
  };
  for (size_t i = 0; i < MS_COUNT_OF(rt); i++) if (rt[i].kind == kind) return ms_span_of_text(rt[i].name);
  return (MsSpan){0};
}
static MirTy arg_or_none(const MirTyData *d, uint32_t i) { return i < d->nargs ? d->args[i] : MIR_NONE; }

static void plan_shape(const MirModule *module, MirLayouts *layouts, MirTy ty, MirDescPlan *plan) {
  const MirTyData *data = mir_ty_data(module, ty); const bool coll = data->kind == MK_OBJ && data->obj_class == MIR_OBJ_COLLECTION;
  MirTy elem = MIR_NONE, k = MIR_NONE, v = MIR_NONE;
  if (mir_ty_is_list(module, ty, &elem)) { plan->kind = MIR_DESC_LIST; plan->inner[0] = elem; }
  else if (mir_ty_is_map(module, ty, &k, &v)) { plan->kind = MIR_DESC_MAP; plan->inner[0] = k; plan->inner[1] = v; }
  else if (mir_ty_is_set(module, ty, &k)) { plan->kind = MIR_DESC_SET; plan->inner[0] = k; }
  else if (coll && data->nargs > 1) { plan->kind = MIR_DESC_MAP; plan->inner[0] = arg_or_none(data, 0); plan->inner[1] = arg_or_none(data, 1); }
  else if (coll) { plan->kind = MIR_DESC_SET; plan->inner[0] = arg_or_none(data, 0); }
  else if (!mir_needs_drop(module, ty) && !mir_needs_clone(module, ty)) plan->kind = MIR_DESC_POD;
  else if (data->kind == MK_OBJ || data->kind == MK_FN ||
           (data->is_opt && mir_opt_is_nullable(layouts, mir_opt_elem(module, ty)) &&
            !mir_layouts_opt_boxed(layouts, mir_opt_elem(module, ty))))
    plan->kind = MIR_DESC_SHARED;
  else { plan->kind = MIR_DESC_CUSTOM; plan->slot_glue = ty; }
}

MirDescPlan mir_desc_plan(const MirModule *module, MirLayouts *layouts, MirTy key) {
  const uint32_t scope = mir_ty_scope(key); const MirTy ty = mir_ty_unscoped(key);
  MirDescPlan plan = {.inner = {MIR_NONE, MIR_NONE}, .slot_glue = MIR_NONE, .runtime = runtime_descriptor((MirTyKind)mir_ty_data(module, ty)->kind)};
  if (plan.runtime.len != 0) return plan;
  const MirMemLayout mem = mir_type_mem(layouts, ty); plan.size = mem.size; plan.align = mem.align; plan.kind = MIR_DESC_POD;
  if (scope == MIR_FORGOTTEN_SCOPE) return plan;
  plan_shape(module, layouts, ty, &plan);
  const MirTy wanted[2] = {key, ty};
  for (uint32_t pass = 0; pass < 2 && !plan.has_eq_hash; pass++)
    for (size_t i = 0; i < module->desc_glue.len; i++)
      if (module->desc_glue.ptr[i].ty == wanted[pass]) { plan.has_eq_hash = true; plan.eq = module->desc_glue.ptr[i].eq; plan.hash = module->desc_glue.ptr[i].hash; break; }
  for (uint32_t i = 0; i < 2; i++) if (plan.inner[i] != MIR_NONE) plan.inner[i] = mir_ty_unscoped(plan.inner[i]) | scope << MIR_SCOPE_SHIFT;
  return plan;
}

/* ---- static constant lists & maps ---- */

MS_LIST_DEFINE(ConstRelocList, const_reloc_list, MirReloc)
typedef struct ConstLeaf { uint64_t bits; bool is_data; uint32_t sym; } ConstLeaf;
MS_LIST_DEFINE(ConstLeafList, const_leaf_list, ConstLeaf)

static void const_leaves(DataCx *cx, MirTy ty, const int64_t **w, ConstLeafList *out);

static uint32_t const_sym(DataCx *cx, const char *kind, uint8_t *bytes, uint32_t size, uint32_t align, ConstRelocList *relocs) {
  MirDataSym sym = {.name = mird_name(cx, kind, (uint32_t)cx->data->syms.len), .size = size, .align = align, .bytes = ms_span_of(bytes, size),
                    .nrelocs = (uint32_t)relocs->len, .relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, relocs->len + 1)};
  for (size_t i = 0; i < relocs->len; i++) sym.relocs[i] = relocs->ptr[i];
  const_reloc_list_free(relocs); return mird_add_sym(cx, &sym);
}
static void put_bits(uint8_t *dst, uint64_t bits, uint32_t width) { for (uint32_t b = 0; b < width; b++) dst[b] = (uint8_t)(bits >> (8 * b)); }

static void write_leaves(DataCx *cx, MirTy ty, const ConstLeafList *values, uint8_t *dst, uint32_t base, ConstRelocList *relocs) {
  const MsSpan leaves = mir_leaves(cx->layouts, ty);
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint32_t, leaves.len + 1); (void)mir_type_layout(cx->layouts, ty, offsets);
  for (size_t i = 0; i < leaves.len && i < values->len; i++) {
    const ConstLeaf *leaf = &values->ptr[i];
    if (leaf->is_data) { put_bits(dst + offsets[i], 0, 8); const_reloc_list_push(relocs, (MirReloc){base + offsets[i], {.kind = MREF_DATA, .index = leaf->sym}}); continue; }
    uint64_t bits = leaf->bits;
    if (leaves.ptr[i] == MIR_LEAF_F32) { double wide = 0; __builtin_memcpy(&wide, &bits, sizeof wide); const float nw = (float)wide; uint32_t nb = 0; __builtin_memcpy(&nb, &nw, sizeof nw); bits = nb; }
    put_bits(dst + offsets[i], bits, mir_leaf_size(leaves.ptr[i]));
  }
}

static uint32_t const_elements(DataCx *cx, MirTy elem, uint32_t count, const int64_t **w) {
  const uint32_t stride = mir_type_mem(cx->layouts, elem).size, size = stride * count;
  uint8_t *bytes = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, size); ConstRelocList relocs = {0};
  for (uint32_t i = 0; i < count; i++) { ConstLeafList v = {0}; const_leaves(cx, elem, w, &v); write_leaves(cx, elem, &v, bytes + (size_t)i * stride, i * stride, &relocs); const_leaf_list_free(&v); }
  return const_sym(cx, "cd", bytes, size, 16, &relocs);
}

static uint32_t const_map(DataCx *cx, MirTy ty, uint32_t count, const int64_t **w) {
  MirTy kty = MIR_NONE, vty = MIR_NONE;
  (void)mir_ty_is_map(cx->module, ty, &kty, &vty);
  const MirMemLayout key = mir_type_mem(cx->layouts, kty), value = mir_type_mem(cx->layouts, vty);
  MsMapLayout layout = ms_map_layout_of(key.size, key.align, value.size, value.align);
  const MirTyData *d = mir_ty_data(cx->module, ty);
  if (d->kind == MK_TYPE && cx->module->type_defs.ptr[d->id].map_slot1 != 0) {
    const MirTy slot_ty = cx->module->type_defs.ptr[d->id].map_slot1 - 1;
    const uint32_t slot_id = mir_ty_data(cx->module, slot_ty)->id;
    layout = (MsMapLayout){mir_field_offset(cx->layouts, slot_id, 1), mir_field_offset(cx->layouts, slot_id, 2), mir_type_mem(cx->layouts, slot_ty).size, key.size, value.size};
  }
  uint8_t *image = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, sizeof(MsMap));
  ConstRelocList image_relocs = {0}, slot_relocs = {0}; MsMap table = {0};
  if (count != 0) {
    ms_table_reserve(&table, &layout, count);
    for (uint32_t i = 0; i < count; i++) {
      uint8_t *entry = ms_table_next_entry(&table, &layout); const uint32_t at = (uint32_t)(entry - table.slots);
      __builtin_memset(entry, 0, layout.stride); uint64_t hash = 0;
      if (kty == MIR_STR) { MsString text = ms_string_from_span(ms_names_span(&cx->module->strings, (MsName)(*w)[0])); hash = ms_string_hash(&text); ms_string_release(&text); }
      else hash = ms_hash_int((uint64_t)(*w)[0]);
      hash |= MS_MAP_LIVE; mir_put_le64(entry, hash);
      ConstLeafList keys = {0}, values = {0}; const_leaves(cx, kty, w, &keys); const_leaves(cx, vty, w, &values);
      write_leaves(cx, kty, &keys, entry + layout.key_offset, at + (uint32_t)layout.key_offset, &slot_relocs);
      write_leaves(cx, vty, &values, entry + layout.value_offset, at + (uint32_t)layout.value_offset, &slot_relocs);
      const_leaf_list_free(&keys); const_leaf_list_free(&values); ms_table_publish(&table, hash);
    }
    const uint32_t slots_size = (uint32_t)(table.used * layout.stride), index_size = (uint32_t)((table.mask + 1) * 8);
    uint8_t *slots = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, slots_size), *index = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, index_size);
    __builtin_memcpy(slots, table.slots, slots_size); __builtin_memcpy(index, table.index, index_size);
    ConstRelocList none = {0};
    const_reloc_list_push(&image_relocs, (MirReloc){0, {.kind = MREF_DATA, .index = const_sym(cx, "cd", slots, slots_size, 16, &slot_relocs)}});
    const_reloc_list_push(&image_relocs, (MirReloc){8, {.kind = MREF_DATA, .index = const_sym(cx, "cd", index, index_size, 8, &none)}});
    mir_put_le64(image + 16, table.len); mir_put_le64(image + 24, table.used); mir_put_le64(image + 32, table.used); mir_put_le64(image + 40, table.mask);
    ms_table_free(&table);
  }
  return const_sym(cx, "cd", image, sizeof(MsMap), 8, &image_relocs);
}

static void push_data(ConstLeafList *out, uint32_t sym) { const_leaf_list_push(out, (ConstLeaf){.is_data = true, .sym = sym}); }
static void push_bits(ConstLeafList *out, uint64_t bits) { const_leaf_list_push(out, (ConstLeaf){.bits = bits}); }

static void const_leaves(DataCx *cx, MirTy ty, const int64_t **w, ConstLeafList *out) {
  const MirTyData *d = mir_ty_data(cx->module, ty); const int64_t word = *(*w)++;
  MirTy seq_elem = MIR_NONE;
  if (mir_ty_is_list(cx->module, ty, &seq_elem)) {
    if (word != 0) push_data(out, const_elements(cx, seq_elem, (uint32_t)word, w)); else push_bits(out, 0);
    push_bits(out, (uint64_t)word); push_bits(out, 0);
  } else if (mir_ty_is_map_or_set(cx->module, ty)) {
    const uint32_t made = const_map(cx, ty, (uint32_t)word, w);
    const MirDataSym *image = &cx->data->syms.ptr[made];
    for (uint32_t i = 0; i < MIR_MAP_WORDS; i++) {
      uint64_t bits = 0; for (uint32_t b = 0; b < 8; b++) bits |= (uint64_t)image->bytes.ptr[i * 8 + b] << (8 * b);
      bool pointed = false;
      for (uint32_t r = 0; r < image->nrelocs; r++) if (image->relocs[r].offset == i * 8) { push_data(out, image->relocs[r].to.index); pointed = true; }
      if (!pointed) push_bits(out, bits);
    }
  } else if (ty == MIR_STR) {
    bool is_static = false; uint64_t lo = 0, hi = 0;
    mir_str_lit_words(ms_names_span(&cx->module->strings, (MsName)word), &is_static, &lo, &hi);
    if (is_static) push_data(out, mird_string_sym(cx, (uint32_t)word)); else push_bits(out, lo);
    push_bits(out, hi);
  } else if (d->is_opt) {
    const size_t first = out->len, width = mir_leaves(cx->layouts, ty).len;
    if (word != 0) { if (mir_opt_has_flag(cx->layouts, ty)) push_bits(out, 1); const_leaves(cx, mir_opt_elem(cx->module, ty), w, out); }
    else if (mir_is_str_like(cx->layouts, ty)) { push_bits(out, 0); push_bits(out, (uint64_t)MS_STRING_TAG_STATIC << MS_STRING_TAG_SHIFT); }
    while (out->len - first < width) push_bits(out, 0);
  } else if (d->kind == MK_ALTERNATIVE) {
    const MirShape *shape = mir_shape(cx->layouts, ty);
    if (shape->alt == MIR_ALT_BOXED) { push_data(out, mird_unit_sym(cx, ty, d->id, (uint32_t)word)); return; }
    push_bits(out, (uint64_t)word); for (size_t i = 1; i < shape->leaves.len; i++) push_bits(out, 0);
  } else push_bits(out, (uint64_t)word);
}

static void visit_constant(DataCx *cx, const MirInst *inst) {
  MirModule *module = cx->module;
  if (mir_lit_str(inst)) (void)mird_string_sym(cx, inst->imm.a);
  else if (mir_lit_bytes(inst)) {
    const size_t id = (size_t)inst->imm.i;
    if (id >= module->blobs.len || cx->data->blobs.ptr[id] != MIR_NONE || module->blobs.ptr[id].len == 0) return;
    const MirDataSym sym = {.name = mird_name(cx, "blob", (uint32_t)id), .size = (uint32_t)module->blobs.ptr[id].len, .align = 1, .bytes = module->blobs.ptr[id]};
    cx->data->blobs.ptr[id] = mird_add_sym(cx, &sym);
  } else if (mir_lit_view(inst)) {
    const size_t id = (size_t)inst->imm.i;
    if (id >= module->list_consts.len || cx->data->list_consts.ptr[id] != MIR_NONE) return;
    const MirListConst *view = &module->list_consts.ptr[id];
    const uint32_t count = mir_const_view_count(view);
    if (count == 0) return;
    const int64_t *w = view->recipe + 1;
    MirTy elem = MIR_NONE;
    (void)mir_ty_is_list(module, view->ty, &elem);
    cx->data->list_consts.ptr[id] = mir_ty_is_map_or_set(module, view->ty) ? const_map(cx, view->ty, count, &w) : const_elements(cx, elem, count, &w);
  }
}
