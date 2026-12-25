/* compiler/mir/mir_layout.c: boxing, flattened shapes, memory layouts, C ABI struct classification, and backend layout queries. */
#include "abi/c_layout.h"
#include "compiler/mir/mir_c_abi.h"
#include "compiler/mir/mir_internal.h"
#include "base/alloc.h"
#include "base/sort.h"
#include "base/strbuild.h"

MS_LIST_DEFINE(MirLeafList, mir_leaf_list, MirLeaf)

/* ---- boxing of recursive alternatives and optionals ---- */

static bool mir_boxing_alt(MirBoxing *boxing, uint32_t alt);

static void boxing_in_name_order(MirBoxing *boxing, bool options) {
  const MirModule *module = boxing->module; MsArena tmp = ms_arena_new();
  MirIdSpan *keys = MS_ARENA_NEW_ARRAY(&tmp, MirIdSpan, module->alts.len + 1); size_t at = 0;
  for (size_t i = 0; i < module->alts.len; i++)
    if ((module->alts.ptr[i].std == MSTD_OPTION) == options) keys[at++] = (MirIdSpan){(uint32_t)i, ms_names_span(&module->names, module->alts.ptr[i].name)};
  if (at > 1) ms_sort((uint8_t *)keys, at, sizeof *keys, mir_cmp_id_span, NULL);
  for (size_t i = 0; i < at; i++) (void)mir_boxing_alt(boxing, keys[i].id);
  ms_arena_free(&tmp);
}

static void mir_boxing_init(MirBoxing *boxing, const MirModule *module) {
  *boxing = (MirBoxing){.module = module};
}
static void mir_boxing_free(MirBoxing *boxing) {
  if (boxing->ready) ms_arena_free(&boxing->arena);
  *boxing = (MirBoxing){0};
}

static void mir_boxing_ensure(MirBoxing *boxing) {
  if (boxing->ready) return;
  boxing->ready = true;
  boxing->arena = ms_arena_new();
  const MirModule *module = boxing->module;
  boxing->alts = MS_ARENA_NEW_ARRAY(&boxing->arena, uint8_t, module->alts.len + 1);
  boxing->visit = MS_ARENA_NEW_ARRAY(&boxing->arena, uint32_t, module->types.kinds.len + 1);
  if (module->alts.len != 0) { boxing_in_name_order(boxing, false); boxing_in_name_order(boxing, true); }
}

static bool reaches_by_value(MirBoxing *boxing, MirTy from, MirTy target, uint32_t gen);

static bool reaches_through(MirBoxing *boxing, MirTy child, MirTy target, uint32_t gen) {
  if (child == target) return true;
  const MirTyData *data = mir_ty_data(boxing->module, child);
  if (data->kind != MK_TYPE && data->kind != MK_ALTERNATIVE) return false;
  if (boxing->visit[child] == gen) return false;
  if (data->kind == MK_ALTERNATIVE && mir_boxing_alt(boxing, data->id)) return false;
  boxing->visit[child] = gen;
  return reaches_by_value(boxing, child, target, gen);
}

static bool reaches_in_fields(MirBoxing *boxing, const MirField *fields, uint32_t count, MirTy target, uint32_t gen) {
  for (uint32_t i = 0; i < count; i++) if (reaches_through(boxing, fields[i].ty, target, gen)) return true;
  return false;
}

static bool reaches_by_value(MirBoxing *boxing, MirTy from, MirTy target, uint32_t gen) {
  if (boxing->depth >= MIR_LAYOUT_MAX_DEPTH) { boxing->failed = true; return false; }
  boxing->depth++;
  const MirModule *module = boxing->module; const MirTyData *data = mir_ty_data(module, from); bool found = false;
  if (data->kind == MK_TYPE) found = reaches_in_fields(boxing, module->type_defs.ptr[data->id].fields, module->type_defs.ptr[data->id].nfields, target, gen);
  else if (data->kind == MK_ALTERNATIVE) {
    const MirAltDef *def = &module->alts.ptr[data->id];
    for (uint32_t i = 0; i < def->ncases && !found; i++) found = reaches_in_fields(boxing, def->cases[i].fields, def->cases[i].nfields, target, gen);
  }
  boxing->depth--;
  return found;
}

static bool mir_boxing_alt(MirBoxing *boxing, uint32_t alt) {
  if (alt >= boxing->module->alts.len) return false;
  if (!boxing->ready) mir_boxing_ensure(boxing);
  if (boxing->alts[alt] != 0) return boxing->alts[alt] == 2;
  boxing->alts[alt] = 1;
  const MirTyData key = mir_ty_alt_key(boxing->module, alt); MirTy type = 0; bool boxed = false;
  if (mir_ty_find(boxing->module, &key, &type)) boxed = reaches_by_value(boxing, type, type, ++boxing->gen);
  boxing->alts[alt] = boxed ? 2 : 1;
  return boxed;
}

/* Monotone pre-check: if `target` is unreachable from `start` with zero alts boxed, it can never be boxed. */
static bool can_reach_unboxed(const MirModule *module, MirTy start, MirTy target) {
  const MirTyData *sd = mir_ty_data(module, start);
  if (sd->kind != MK_TYPE && sd->kind != MK_ALTERNATIVE) return start == target;
  MirTy stack_buf[64], seen_buf[64];
  MirTyList stack = {0}, seen = {0};
  uint32_t sp = 0, sn = 0;
  stack_buf[sp++] = start; seen_buf[sn++] = start;
  bool found = false;
  while ((sp > 0 || stack.len > 0) && !found) {
    const MirTy cur = stack.len > 0 ? stack.ptr[--stack.len] : stack_buf[--sp];
    const MirTyData *d = mir_ty_data(module, cur);
    const uint32_t ncases = d->kind == MK_TYPE ? 1u : module->alts.ptr[d->id].ncases;
    for (uint32_t c = 0; c < ncases && !found; c++) {
      const MirField *fields = d->kind == MK_TYPE ? module->type_defs.ptr[d->id].fields : module->alts.ptr[d->id].cases[c].fields;
      const uint32_t nfields = d->kind == MK_TYPE ? module->type_defs.ptr[d->id].nfields : module->alts.ptr[d->id].cases[c].nfields;
      for (uint32_t i = 0; i < nfields; i++) {
        const MirTy child = fields[i].ty;
        if (child == target) { found = true; break; }
        const MirTyData *cd = mir_ty_data(module, child);
        if (cd->kind != MK_TYPE && cd->kind != MK_ALTERNATIVE) continue;
        bool dup = false;
        for (uint32_t j = 0; j < sn && !dup; j++) dup = seen_buf[j] == child;
        for (size_t j = 0; j < seen.len && !dup; j++) dup = seen.ptr[j] == child;
        if (dup) continue;
        if (sn < 64) seen_buf[sn++] = child; else mir_tylist_push(&seen, child);
        if (sp < 64) stack_buf[sp++] = child; else mir_tylist_push(&stack, child);
      }
    }
  }
  mir_tylist_free(&stack); mir_tylist_free(&seen);
  return found;
}

bool mir_ty_opt_boxed(const MirModule *module, MirTy inner) {
  const MirTyData *id = mir_ty_data(module, inner);
  if (id->kind != MK_TYPE && id->kind != MK_ALTERNATIVE) return false;
  MirTy opt = 0;
  if (!mir_ty_opt_find(module, inner, &opt)) return false;
  if (!can_reach_unboxed(module, inner, opt)) return false;
  MirBoxing boxing; mir_boxing_init(&boxing, module);
  const bool boxed = mir_boxing_alt(&boxing, mir_ty_data(module, opt)->id);
  mir_boxing_free(&boxing); return boxed;
}

/* ---- shapes and leaf layout ---- */

static const MirLeaf one_word[1] = {MIR_LEAF_I64};
static const MirShape empty_shape = {0};

uint32_t mir_leaf_size(MirLeaf leaf) {
  switch (leaf) {
  case MIR_LEAF_I8: case MIR_LEAF_N8: case MIR_LEAF_U8: return 1;
  case MIR_LEAF_N16: case MIR_LEAF_U16: return 2;
  case MIR_LEAF_N32: case MIR_LEAF_U32: case MIR_LEAF_F32: return 4;
  default: return mir_leaf_is_vec(leaf) ? mir_leaf_lanes(leaf) * mir_lane_bytes(mir_leaf_lane_kind(leaf)) : 8;
  }
}

void mir_layouts_init(MirLayouts *layouts, const MirModule *module) {
  *layouts = (MirLayouts){.module = module, .arena = ms_arena_new()};
  mir_boxing_init(&layouts->boxing, module);
  const size_t nt = module->types.kinds.len + 1, na = module->alts.len + 1; MsArena *a = &layouts->arena;
  layouts->shapes = MS_ARENA_NEW_ARRAY(a, MirShape, nt); layouts->state = MS_ARENA_NEW_ARRAY(a, uint8_t, nt);
  layouts->alt_fields = MS_ARENA_NEW_ARRAY(a, MirAltFields, na); layouts->alt_fields_state = MS_ARENA_NEW_ARRAY(a, uint8_t, na);
}
void mir_layouts_free(MirLayouts *layouts) { mir_boxing_free(&layouts->boxing); ms_arena_free(&layouts->arena); *layouts = (MirLayouts){0}; }

bool mir_layouts_alt_boxed(MirLayouts *layouts, uint32_t alt) { return mir_boxing_alt(&layouts->boxing, alt); }
bool mir_layouts_opt_boxed(MirLayouts *layouts, MirTy inner) {
  MirTy opt = 0; return mir_ty_opt_find(layouts->module, inner, &opt) && mir_boxing_alt(&layouts->boxing, mir_ty_data(layouts->module, opt)->id);
}

static void layout_append(MirLayouts *layouts, MirLeafList *list, MsSpan leaves) {
  if (list->len + leaves.len > MIR_LAYOUT_MAX_LEAVES) { layouts->failed = true; return; }
  MirLeaf *room = mir_leaf_list_extend(list, leaves.len);
  if (leaves.len != 0) __builtin_memcpy(room, leaves.ptr, leaves.len);
}
static MsSpan layout_keep(MirLayouts *layouts, const MirLeafList *list) { return list->len == 0 ? ms_span_of(one_word, 0) : ms_arena_copy(&layouts->arena, ms_span_of(list->ptr, list->len)); }
static MsSpan one_word_span(void) { return ms_span_of(one_word, 1); }
static MirShape plain_shape(MsSpan leaves) { return (MirShape){.leaves = leaves}; }
static bool layout_is_map_or_set(const MirTyData *data) { return data->kind == MK_OBJ && data->obj_class == MIR_OBJ_COLLECTION; }

bool mir_ty_is_map_or_set(const MirModule *module, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  return (data->kind == MK_TYPE && module->type_defs.ptr[data->id].map_key1 != 0) || layout_is_map_or_set(data);
}

bool mir_is_str_like(const MirLayouts *layouts, MirTy ty) {
  const MirTyData *data = mir_ty_data(layouts->module, ty);
  return data->kind == MK_STR || (data->is_opt && mir_ty_data(layouts->module, mir_opt_elem(layouts->module, ty))->kind == MK_STR);
}

bool mir_opt_is_nullable(MirLayouts *layouts, MirTy inner) {
  if (mir_layouts_opt_boxed(layouts, inner)) return true;
  const MirTyData *d = mir_ty_data(layouts->module, inner);
  return d->kind == MK_PTR || d->kind == MK_REF || d->kind == MK_FN || (d->kind == MK_OBJ && !layout_is_map_or_set(d));
}

MsSpan mir_leaves(MirLayouts *layouts, MirTy ty) { return mir_shape(layouts, ty)->leaves; }
static uint32_t round_up(uint32_t at, uint32_t align) { return align <= 1 ? at : (at + align - 1) / align * align; }

static void shape_natural(MirLayouts *layouts, MirShape *shape) {
  for (int part = 0; part < 2; part++) {
    const MsSpan leaves = part == 0 ? shape->leaves : shape->block;
    if ((part == 0 ? shape->offsets : shape->block_offsets) != NULL) continue;
    uint32_t *offsets = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, leaves.len + 1), end = 0, align = 1;
    for (size_t i = 0; i < leaves.len; i++) {
      const uint32_t w = mir_leaf_size(leaves.ptr[i]); offsets[i] = round_up(end, w); end = offsets[i] + w;
      if (w > align) align = w;
    }
    if (part == 0) { shape->offsets = offsets; shape->end = end; shape->align = align; }
    else { shape->block_offsets = offsets; shape->block_end = end; shape->block_align = align; }
  }
}

static MirShape record_shape(MirLayouts *layouts, const MirField *fields, uint32_t count) {
  MirLeafList list = {0}; size_t width = 0;
  for (uint32_t i = 0; i < count; i++) width += mir_leaves(layouts, fields[i].ty).len;
  if (width > MIR_LAYOUT_MAX_LEAVES) { layouts->failed = true; width = 0; count = 0; }
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, width + 1), end = 0, align = 1;
  for (uint32_t i = 0; i < count; i++) {
    const MirShape *own = mir_shape(layouts, fields[i].ty);
    const MsSpan leaves = own->leaves;
    const uint32_t fa = own->align < 1 ? 1 : own->align, base = round_up(end, fa);
    for (size_t l = 0; l < leaves.len; l++) offsets[list.len + l] = base + own->offsets[l];
    layout_append(layouts, &list, leaves);
    if (leaves.len != 0) { end = base + own->end; if (fa > align) align = fa; }
  }
  MirShape shape = plain_shape(layout_keep(layouts, &list));
  shape.offsets = offsets; shape.end = end; shape.align = align;
  mir_leaf_list_free(&list); return shape;
}

static MirShape c_record_shape(MirLayouts *layouts, const MirTypeDef *def) {
  MirLeafList list = {0}; size_t width = 0; uint32_t count = def->nfields;
  for (uint32_t i = 0; i < count; i++) width += mir_leaves(layouts, def->fields[i].ty).len;
  if (width > MIR_LAYOUT_MAX_LEAVES) { layouts->failed = true; width = 0; count = 0; }
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, width + 1);
  AbiCAgg agg = abi_c_agg(def->c_packed ? ABI_C_PACKED : ABI_C_STRUCT);
  for (uint32_t i = 0; i < count; i++) {
    const MirShape *own = mir_shape(layouts, def->fields[i].ty);
    const MsSpan leaves = own->leaves;
    const uint32_t fa = own->align < 1 ? 1 : own->align;
    const uint32_t fs = leaves.len != 0 ? round_up(own->end, fa) : 0u;
    const uint32_t base = abi_c_field(&agg, fs, fa);
    for (size_t l = 0; l < leaves.len; l++) offsets[list.len + l] = base + own->offsets[l];
    layout_append(layouts, &list, leaves);
  }
  MirShape shape = plain_shape(layout_keep(layouts, &list));
  shape.offsets = offsets; shape.end = abi_c_size(&agg); shape.align = agg.align;
  mir_leaf_list_free(&list); return shape;
}

static uint8_t alt_niche(MirLayouts *layouts, uint32_t alt, MirTy *elem) {
  const MirAltDef *def = &layouts->module->alts.ptr[alt];
  if (def->std != MSTD_OPTION) return MIR_NICHE_NONE;
  *elem = def->cases[1].fields[0].ty;
  if (mir_boxing_alt(&layouts->boxing, alt)) return MIR_NICHE_CELL;
  if (mir_opt_is_nullable(layouts, *elem)) return MIR_NICHE_WORD;
  return mir_ty_data(layouts->module, *elem)->kind == MK_STR ? MIR_NICHE_STR : MIR_NICHE_NONE;
}

static MirShape niche_shape(MirLayouts *layouts, uint8_t niche, MirTy elem) {
  const MsSpan payload = mir_leaves(layouts, elem);
  const uint32_t width = niche == MIR_NICHE_CELL ? (uint32_t)payload.len : niche == MIR_NICHE_STR ? 2u : 1u;
  uint32_t *start = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, 3), *slots = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, (size_t)width + 1);
  for (uint32_t i = 0; i < width; i++) slots[i] = i;
  start[0] = start[1] = 0; start[2] = width;
  MirShape shape = {.slot_start = start, .slots = slots, .niche = niche};
  if (niche == MIR_NICHE_CELL) {
    const MirShape *inner = mir_shape(layouts, elem);
    shape.alt = MIR_ALT_BOXED; shape.leaves = one_word_span(); shape.block = payload;
    shape.block_offsets = inner->offsets; shape.block_end = inner->end; shape.block_align = inner->align;
  } else {
    static const MirLeaf words[2] = {MIR_LEAF_I64, MIR_LEAF_I64};
    shape.alt = MIR_ALT_INLINE; shape.leaves = ms_span_of(words, width); shape.block = ms_span_of(one_word, 0);
  }
  return shape;
}

static MirShape alt_shape(MirLayouts *layouts, uint32_t alt) {
  const MirAltDef *def = &layouts->module->alts.ptr[alt]; MirTy niche_elem = 0;
  const uint8_t niche = alt_niche(layouts, alt, &niche_elem);
  if (niche != MIR_NICHE_NONE) return niche_shape(layouts, niche, niche_elem);
  MirShape *cases = MS_ARENA_NEW_ARRAY(&layouts->arena, MirShape, (size_t)def->ncases + 1);
  uint32_t total = 0, widest = 1;
  for (uint32_t i = 0; i < def->ncases; i++) {
    cases[i] = record_shape(layouts, def->cases[i].fields, def->cases[i].nfields);
    total += (uint32_t)cases[i].leaves.len;
    if (cases[i].leaves.len != 0 && cases[i].align > widest) widest = cases[i].align;
  }
  MirLeafList block = {0}; const bool boxed = mir_boxing_alt(&layouts->boxing, alt);
  mir_leaf_list_push(&block, def->ncases == 2 && !boxed && !(def->std != MSTD_OPTION && widest >= 8) ? MIR_LEAF_I8 : MIR_LEAF_I64);
  uint32_t *start = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, (size_t)def->ncases + 1);
  uint32_t *slots = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, (size_t)total + 1);
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, (size_t)total + 2);
  uint32_t *runs = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, (size_t)def->ncases + 1);
  uint32_t nruns = 0, at = 0, end = mir_leaf_size(block.ptr[0]), align = end > widest ? end : widest;
  offsets[0] = 0;
  for (uint32_t i = 0; i < def->ncases; i++) {
    const MirShape *one = &cases[i]; start[i] = at;
    if (one->leaves.len == 0) continue;
    uint32_t run = UINT32_MAX;
    for (uint32_t r = 0; r < nruns && run == UINT32_MAX; r++) {
      const uint32_t first = runs[r], stop = r + 1 < nruns ? runs[r + 1] : (uint32_t)block.len;
      bool same = offsets[first] % one->align == 0 && (r + 1 == nruns || one->leaves.len <= stop - first);
      for (uint32_t l = 0; same && l < one->leaves.len && first + l < stop; l++)
        same = block.ptr[first + l] == one->leaves.ptr[l] && offsets[first + l] - offsets[first] == one->offsets[l];
      if (same) run = first;
    }
    const uint32_t base = run != UINT32_MAX ? offsets[run] : round_up(end, one->align);
    if (run == UINT32_MAX) run = runs[nruns++] = (uint32_t)block.len;
    for (size_t l = 0; l < one->leaves.len; l++) {
      if (run + l == block.len) { offsets[block.len] = base + one->offsets[l]; mir_leaf_list_push(&block, one->leaves.ptr[l]); }
      slots[at++] = run + (uint32_t)l;
    }
    if (base + one->end > end) end = base + one->end;
  }
  start[def->ncases] = at;
  MirShape shape = {.slot_start = start, .slots = slots, .block = layout_keep(layouts, &block)};
  mir_leaf_list_free(&block);
  if (boxed) { shape.alt = MIR_ALT_BOXED; shape.leaves = one_word_span(); shape.block_offsets = offsets; shape.block_end = end; shape.block_align = align; }
  else { shape.alt = MIR_ALT_INLINE; shape.leaves = shape.block; shape.block = ms_span_of(one_word, 0); shape.offsets = offsets; shape.end = end; shape.align = align; }
  return shape;
}

static const MirLeaf SCALAR_LEAF[MK_PTR + 1] = {
    [MK_BOOL] = MIR_LEAF_I8, [MK_INT] = MIR_LEAF_I64, [MK_FLOAT] = MIR_LEAF_F64, [MK_INT8] = MIR_LEAF_N8,
    [MK_INT16] = MIR_LEAF_N16, [MK_INT32] = MIR_LEAF_N32, [MK_FLOAT32] = MIR_LEAF_F32, [MK_UINT8] = MIR_LEAF_U8,
    [MK_UINT16] = MIR_LEAF_U16, [MK_UINT32] = MIR_LEAF_U32, [MK_UINT64] = MIR_LEAF_I64, [MK_PTR] = MIR_LEAF_PTR};

static MirShape vec_shape(MirLayouts *layouts, const MirTyData *data) {
  const MirModule *module = layouts->module; const MirTyKind lane = (MirTyKind)mir_ty_data(module, data->elem)->kind;
  if (module->scalar_vectors) {
    MirLeaf *leaves = MS_ARENA_NEW_ARRAY(&layouts->arena, MirLeaf, data->id);
    for (uint32_t i = 0; i < data->id; i++) leaves[i] = SCALAR_LEAF[lane];
    return plain_shape(ms_span_of(leaves, data->id));
  }
  MirLeaf *leaf = MS_ARENA_NEW(&layouts->arena, MirLeaf);
  *leaf = mir_leaf_vec(mir_vec_lane_kind(lane), data->id);
  return plain_shape(ms_span_of(leaf, 1));
}

static MirShape compute_shape(MirLayouts *layouts, MirTy ty) {
  static const MirLeaf words[MIR_MAP_WORDS] = {MIR_LEAF_I64, MIR_LEAF_I64, MIR_LEAF_I64, MIR_LEAF_I64, MIR_LEAF_I64, MIR_LEAF_I64};
  const MirModule *module = layouts->module; const MirTyData *data = mir_ty_data(module, ty);
  switch ((MirTyKind)data->kind) {
  case MK_VOID: return plain_shape(ms_span_of(one_word, 0));
  case MK_STR: case MK_IFACE: return plain_shape(ms_span_of(words, 2));
  case MK_FN: case MK_ARRAY: case MK_REF: return plain_shape(one_word_span());
  case MK_VEC: return vec_shape(layouts, data);
  case MK_OBJ: return plain_shape(ms_span_of(words, layout_is_map_or_set(data) ? MIR_MAP_WORDS : 1));
  case MK_BOOL: case MK_INT: case MK_FLOAT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_FLOAT32: case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64: case MK_PTR: return plain_shape(ms_span_of(&SCALAR_LEAF[data->kind], 1));
  case MK_TYPE: { const MirTypeDef *def = &module->type_defs.ptr[data->id]; return def->c_struct ? c_record_shape(layouts, def) : record_shape(layouts, def->fields, def->nfields); }
  case MK_ALTERNATIVE: return alt_shape(layouts, data->id);
  }
  return empty_shape;
}

const MirShape *mir_shape(MirLayouts *layouts, MirTy ty) {
  if (ty >= layouts->module->types.kinds.len || layouts->depth >= MIR_LAYOUT_MAX_DEPTH) { layouts->failed = true; return &empty_shape; }
  if (layouts->state[ty] != 0) return &layouts->shapes[ty];
  layouts->depth++;
  const MirTyData *data = mir_ty_data(layouts->module, ty);
  if (data->kind == MK_ALTERNATIVE && mir_boxing_alt(&layouts->boxing, data->id)) {
    layouts->shapes[ty] = plain_shape(one_word_span()); shape_natural(layouts, &layouts->shapes[ty]); layouts->state[ty] = 1;
  }
  MirShape made = compute_shape(layouts, ty); shape_natural(layouts, &made);
  layouts->shapes[ty] = made; layouts->state[ty] = 1; layouts->depth--;
  return &layouts->shapes[ty];
}

MirMemLayout mir_type_layout(MirLayouts *layouts, MirTy ty, uint32_t *offsets) {
  const MirShape *shape = mir_shape(layouts, ty);
  if (shape->offsets == NULL) return (MirMemLayout){.size = 0, .align = 1};
  if (offsets != NULL && shape->leaves.len != 0) __builtin_memcpy(offsets, shape->offsets, shape->leaves.len * sizeof *offsets);
  return (MirMemLayout){.size = round_up(shape->end, shape->align), .align = shape->align < 1 ? 1 : shape->align};
}
MirMemLayout mir_type_mem(MirLayouts *layouts, MirTy ty) { return mir_type_layout(layouts, ty, NULL); }

const MirAltFields *mir_alt_fields(MirLayouts *layouts, uint32_t alt) {
  static const MirAltFields none = {0};
  if (alt >= layouts->module->alts.len) { layouts->failed = true; return &none; }
  if (layouts->alt_fields_state[alt] != 0) return &layouts->alt_fields[alt];
  MirTy ty = 0; const MirTyData key = mir_ty_alt_key(layouts->module, alt);
  if (!mir_ty_find(layouts->module, &key, &ty)) { layouts->failed = true; return &none; }
  const MirShape *shape = mir_shape(layouts, ty); const MirAltDef *def = &layouts->module->alts.ptr[alt];
  uint32_t total = 0; for (uint32_t i = 0; i < def->ncases; i++) total += def->cases[i].nfields;
  uint32_t *case_start = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, (size_t)def->ncases + 1);
  MirAltField *fields = MS_ARENA_NEW_ARRAY(&layouts->arena, MirAltField, (size_t)total + 1);
  uint32_t next = 0;
  for (uint32_t i = 0; i < def->ncases && shape->slot_start != NULL; i++) {
    case_start[i] = next; uint32_t at = shape->slot_start[i];
    for (uint32_t f = 0; f < def->cases[i].nfields; f++) {
      const MirTy fty = def->cases[i].fields[f].ty; const uint32_t w = (uint32_t)mir_leaves(layouts, fty).len;
      fields[next++] = (MirAltField){.ty = fty, .leaves = shape->slots + at, .nleaves = w}; at += w;
    }
  }
  case_start[def->ncases] = next;
  layouts->alt_fields[alt] = (MirAltFields){case_start, fields, def->ncases}; layouts->alt_fields_state[alt] = 1;
  return &layouts->alt_fields[alt];
}

bool mir_alt_slot_source(const MirAltFields *fields, uint32_t case_index, uint32_t slot, uint32_t *operand, uint32_t *leaf) {
  const uint32_t first = fields->case_start[case_index];
  for (uint32_t field = first; field < fields->case_start[case_index + 1]; field++)
    for (uint32_t i = 0; i < fields->fields[field].nleaves; i++)
      if (fields->fields[field].leaves[i] == slot) { *operand = field - first; *leaf = i; return true; }
  return false;
}

bool mir_alt_is_zero_unit(MirLayouts *layouts, MirTy ty, uint32_t case_index) {
  const MirTyData *data = mir_ty_data(layouts->module, ty);
  if (data->kind != MK_ALTERNATIVE || case_index != 0 || layouts->module->alts.ptr[data->id].cases[0].nfields != 0) return false;
  const MirShape *shape = mir_shape(layouts, ty);
  return shape->alt == MIR_ALT_INLINE && shape->niche == MIR_NICHE_NONE && shape->leaves.ptr[0] == MIR_LEAF_I8;
}

bool mir_opt_has_flag(MirLayouts *layouts, MirTy opt) { return mir_ty_is_opt(layouts->module, opt) && mir_shape(layouts, opt)->niche == MIR_NICHE_NONE; }
bool mir_boxed_block_size(MirLayouts *layouts, MirTy ty, uint32_t *size) {
  const MirShape *shape = mir_shape(layouts, ty); if (shape->alt != MIR_ALT_BOXED) return false; *size = mir_block_size(shape); return true;
}

static uint32_t field_leaf_start(MirLayouts *layouts, const MirTypeDef *def, uint32_t field) {
  uint32_t start = 0; for (uint32_t i = 0; i < field; i++) start += (uint32_t)mir_leaves(layouts, def->fields[i].ty).len; return start;
}

uint32_t mir_field_offset(MirLayouts *layouts, uint32_t type_id, uint32_t field) {
  const MirTypeDef *def = &layouts->module->type_defs.ptr[type_id];
  MirTy ty = 0;
  const MirShape *cached = mir_ty_find(layouts->module, &(MirTyData){.kind = MK_TYPE, .id = type_id}, &ty) ? mir_shape(layouts, ty) : NULL;
  const MirShape fallback = cached != NULL ? empty_shape : (def->c_struct ? c_record_shape(layouts, def) : record_shape(layouts, def->fields, def->nfields));
  const MirShape *shape = cached != NULL ? cached : &fallback;
  const uint32_t start = field_leaf_start(layouts, def, field);
  return start < shape->leaves.len ? shape->offsets[start] : 0;
}

const MirCaptureSlot *mir_capture_slot(MirLayouts *layouts, const MirFunc *func, uint32_t index) {
  const MirClosureLayout layout = mir_closure_layout(layouts, func);
  return index < layout.ncaptures ? &layout.captures[index] : NULL;
}

bool mir_ptr_field_offset(MirLayouts *layouts, const MirFunc *func, const MirImm *field, uint32_t *offset) {
  if (field->tag == MI_FIELD) { *offset = mir_field_offset(layouts, field->a, field->b); return true; }
  const MirCaptureSlot *slot = field->tag == MI_IDX ? mir_capture_slot(layouts, func, field->a) : NULL;
  if (slot == NULL) return false;
  *offset = slot->offset; return true;
}

MirClosureLayout mir_closure_layout(MirLayouts *layouts, const MirFunc *func) {
  const uint32_t count = func->kind == MFK_CLOSURE ? func->ncaptures : 0;
  MirCaptureSlot *slots = MS_ARENA_NEW_ARRAY(&layouts->arena, MirCaptureSlot, (size_t)count + 1);
  uint64_t offset = MIR_CLOSURE_CAPTURES_OFFSET;
  for (uint32_t i = 0; i < count; i++) {
    const MsSpan leaves = mir_leaves(layouts, func->captures[i]); const MirMemLayout mem = mir_type_mem(layouts, func->captures[i]);
    offset = (offset + mem.align - 1) / mem.align * mem.align;
    slots[i] = (MirCaptureSlot){.ty = func->captures[i], .offset = (uint32_t)offset, .leaves = leaves};
    offset += mem.size;
    if (offset > UINT32_MAX / 2) { layouts->failed = true; offset = UINT32_MAX / 2; }
  }
  return (MirClosureLayout){.captures = slots, .ncaptures = count, .size = (uint32_t)((offset + 7) / 8 * 8)};
}

bool mir_rt_direct(const MirModule *module, MirLayouts *layouts, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  switch ((MirTyKind)data->kind) {
  case MK_VOID: case MK_BOOL: case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32: case MK_UINT8:
  case MK_UINT16: case MK_UINT32: case MK_UINT64: case MK_FLOAT: case MK_FLOAT32: case MK_PTR: case MK_REF: case MK_FN: case MK_IFACE: return true;
  case MK_OBJ: return data->obj_class != MIR_OBJ_COLLECTION;
  case MK_ALTERNATIVE: { if (!data->is_opt) return false; const MirTy elem = mir_opt_elem(module, ty); return mir_opt_is_nullable(layouts, elem) || mir_is_scalar(module, elem); }
  default: return false;
  }
}

/* ---- C struct ABI classification ---- */

MirCAbi mir_c_abi_host(void) {
#if defined(__APPLE__) && defined(__aarch64__)
  return MIR_CABI_APPLE_ARM64;
#elif defined(__aarch64__) || defined(_M_ARM64)
  return MIR_CABI_AAPCS64;
#elif defined(_WIN32)
  return MIR_CABI_WIN64;
#else
  return MIR_CABI_SYSV;
#endif
}

bool mir_c_abi_variadic_floats_in_ints(void) {
#if defined(_WIN32)
  return true;
#else
  return false;
#endif
}

MirCVarKind mir_c_vararg_kind(MirCAbi abi, MirLeaf leaf) {
  if (leaf == MIR_LEAF_F64) return mir_c_abi_variadic_floats_in_ints() ? MIR_CVAR_FLOAT_BITS : MIR_CVAR_SCALAR;
  if (abi != MIR_CABI_APPLE_ARM64) return MIR_CVAR_SCALAR;
  return leaf == MIR_LEAF_N32 ? MIR_CVAR_SEXT64 : leaf == MIR_LEAF_U32 ? MIR_CVAR_ZEXT64 : MIR_CVAR_SCALAR;
}

bool mir_c_vararg_stack_only(MirCAbi abi) { return abi == MIR_CABI_APPLE_ARM64; }
bool mir_is_c_struct(const MirModule *module, MirTy ty) { const MirTyData *d = mir_ty_data(module, ty); return d->kind == MK_TYPE && module->type_defs.ptr[d->id].c_struct; }

static MirMemLayout c_layout_at(MirLayouts *layouts, MirTy ty, uint32_t *offsets, uint32_t *leaf) {
  const MirModule *module = layouts->module;
  if (!mir_is_c_struct(module, ty)) {
    const MsSpan leaves = mir_leaves(layouts, ty);
    const MirMemLayout layout = mir_type_layout(layouts, ty, offsets != NULL ? offsets + *leaf : NULL);
    *leaf += (uint32_t)leaves.len; return layout;
  }
  const MirTypeDef *def = &module->type_defs.ptr[mir_ty_data(module, ty)->id];
  AbiCAgg agg = abi_c_agg(def->c_packed ? ABI_C_PACKED : ABI_C_STRUCT);
  for (uint32_t field = 0; field < def->nfields; field++) {
    const uint32_t first = *leaf; const MirMemLayout inner = c_layout_at(layouts, def->fields[field].ty, offsets, leaf);
    const uint32_t at = abi_c_field(&agg, inner.size, inner.align);
    if (offsets != NULL) for (uint32_t k = first; k < *leaf; k++) offsets[k] += at;
  }
  return (MirMemLayout){.size = abi_c_size(&agg), .align = agg.align};
}

MirMemLayout mir_c_layout(MirLayouts *layouts, MirTy ty, uint32_t *offsets) { uint32_t leaf = 0; return c_layout_at(layouts, ty, offsets, &leaf); }
static bool float_leaf(MirLeaf leaf) { return leaf == MIR_LEAF_F64 || leaf == MIR_LEAF_F32; }

typedef struct CLeaf { MirLeaf leaf; uint32_t offset; } CLeaf;
MS_LIST_DEFINE(CLeafList, c_leaf_list, CLeaf)
typedef struct CRegs { uint32_t ints, floats, used_ints, used_floats; } CRegs;
typedef struct CStruct { CLeafList leaves; MirMemLayout layout; } CStruct;

static void c_abi_leaves_at(MirLayouts *layouts, MirTy ty, uint32_t base, CLeafList *out) {
  const MirModule *module = layouts->module;
  if (!mir_is_c_struct(module, ty)) {
    const MsSpan leaves = mir_leaves(layouts, ty);
    uint32_t *offs = ms_alloc(sizeof(uint32_t) * (leaves.len + 1u));
    (void)mir_type_layout(layouts, ty, offs);
    for (size_t i = 0; i < leaves.len; i++) c_leaf_list_push(out, (CLeaf){(MirLeaf)leaves.ptr[i], base + offs[i]});
    ms_free(offs);
    return;
  }
  const MirTypeDef *def = &module->type_defs.ptr[mir_ty_data(module, ty)->id];
  if (def->c_union && def->nunion_members > 0) {
    for (uint32_t m = 0; m < def->nunion_members; m++) c_abi_leaves_at(layouts, def->union_members[m].ty, base, out);
    return;
  }
  AbiCAgg agg = abi_c_agg(def->c_packed ? ABI_C_PACKED : ABI_C_STRUCT);
  for (uint32_t field = 0; field < def->nfields; field++) {
    const MirMemLayout inner = mir_c_layout(layouts, def->fields[field].ty, NULL);
    const uint32_t at = abi_c_field(&agg, inner.size, inner.align);
    c_abi_leaves_at(layouts, def->fields[field].ty, base + at, out);
  }
}

static void c_take(CRegs *regs, uint32_t ints, uint32_t floats) { regs->ints -= ints; regs->floats -= floats; regs->used_ints += ints; regs->used_floats += floats; }
static uint8_t int_part(uint32_t bytes) { return bytes <= 1 ? MIR_CPART_I8 : bytes <= 2 ? MIR_CPART_I16 : bytes <= 4 ? MIR_CPART_I32 : MIR_CPART_I64; }

static void to_memory(const CStruct *s, MirCArg *arg) {
  const uint32_t count = (s->layout.size + 7) / 8;
  arg->memory = true; arg->nparts = 0;
  if (count > MIR_C_MAX_PARTS) { arg->pass = MIR_CPASS_ADDRESS; return; }
  arg->pass = MIR_CPASS_PARTS;
  for (uint32_t eight = 0; eight < count; eight++) arg->parts[arg->nparts++] = (MirCPart){MIR_CPART_I64, eight * 8};
}

static void sysv(const CStruct *s, MirCArg *arg, CRegs *regs, bool result) {
  for (size_t at = 0; at < s->leaves.len; at++) {
    const uint32_t sz = mir_leaf_size(s->leaves.ptr[at].leaf);
    if (sz > 1 && (s->leaves.ptr[at].offset % sz) != 0) {
      if (result) { arg->pass = MIR_CPASS_SRET; c_take(regs, 1, 0); }
      else to_memory(s, arg);
      return;
    }
  }
  const uint32_t count = (s->layout.size + 7) / 8; uint32_t ints = 0, floats = 0;
  if (count > 2) {
    if (result) { arg->pass = MIR_CPASS_SRET; c_take(regs, 1, 0); }
    else to_memory(s, arg);
    return;
  }
  for (uint32_t eight = 0; eight < count; eight++) {
    bool integer = false; uint32_t end = 0;
    for (size_t at = 0; at < s->leaves.len; at++) {
      const uint32_t lo = s->leaves.ptr[at].offset, hi = lo + mir_leaf_size(s->leaves.ptr[at].leaf);
      if (hi <= eight * 8 || lo >= (eight + 1) * 8) continue;
      integer = integer || !float_leaf(s->leaves.ptr[at].leaf);
      const uint32_t le = hi > (eight + 1) * 8 ? 8 : hi - eight * 8;
      if (le > end) end = le;
    }
    MirCPart *part = &arg->parts[arg->nparts++]; part->offset = eight * 8;
    if (integer) { part->kind = int_part(end); ints++; } else { part->kind = end <= 4 ? MIR_CPART_F32 : MIR_CPART_F64; floats++; }
  }
  arg->pass = MIR_CPASS_PARTS;
  if (result) return;
  if (ints > regs->ints || floats > regs->floats) to_memory(s, arg); else c_take(regs, ints, floats);
}

static void aapcs64(const CStruct *s, MirCArg *arg, CRegs *regs, bool result, bool apple) {
  const MirLeaf base = s->leaves.len > 0 ? s->leaves.ptr[0].leaf : MIR_LEAF_I64;
  const uint32_t fsz = float_leaf(base) ? mir_leaf_size(base) : 0;
  const uint32_t hfa_count = fsz > 0 && s->layout.size > 0 && (s->layout.size % fsz) == 0 ? s->layout.size / fsz : 0;
  bool hfa = fsz > 0 && s->layout.align >= fsz && hfa_count >= 1 && hfa_count <= 4;
  uint32_t covered = 0;
  for (size_t at = 0; hfa && at < s->leaves.len; at++) {
    if (s->leaves.ptr[at].leaf != base || (s->leaves.ptr[at].offset % fsz) != 0) { hfa = false; break; }
    covered |= 1u << (s->leaves.ptr[at].offset / fsz);
  }
  hfa = hfa && covered == ((1u << hfa_count) - 1u);
  arg->pass = MIR_CPASS_PARTS;
  if (hfa) {
    for (uint32_t at = 0; at < hfa_count; at++) arg->parts[arg->nparts++] = (MirCPart){base == MIR_LEAF_F32 ? MIR_CPART_F32 : MIR_CPART_F64, at * fsz};
    if (result) return;
    if (hfa_count > regs->floats) { regs->floats = 0; if (apple) arg->memory = true; else to_memory(s, arg); return; }
    c_take(regs, 0, hfa_count); return;
  }
  const uint32_t count = (s->layout.size + 7) / 8;
  if (count > 2) {
    if (result) { arg->pass = MIR_CPASS_SRET; return; }
    arg->pass = MIR_CPASS_ADDRESS;
    if (regs->ints > 0) c_take(regs, 1, 0);
    else arg->memory = true;
    return;
  }
  for (uint32_t eight = 0; eight < count; eight++) arg->parts[arg->nparts++] = (MirCPart){MIR_CPART_I64, eight * 8};
  if (result) return;
  if (count > regs->ints) { regs->ints = 0; to_memory(s, arg); } else c_take(regs, count, 0);
}

static void win64(const CStruct *s, MirCArg *arg, bool result) {
  const uint32_t sz = s->layout.size;
  if (sz == 1 || sz == 2 || sz == 4 || sz == 8) { arg->pass = MIR_CPASS_PARTS; arg->parts[arg->nparts++] = (MirCPart){int_part(sz), 0}; }
  else arg->pass = result ? MIR_CPASS_SRET : MIR_CPASS_ADDRESS;
}

static void classify_struct(MirLayouts *layouts, MirTy ty, MirCAbi abi, MirCArg *arg, CRegs *regs, bool result) {
  CStruct s = {.layout = mir_c_layout(layouts, ty, NULL)};
  c_abi_leaves_at(layouts, ty, 0, &s.leaves);
  *arg = (MirCArg){.size = s.layout.size, .align = s.layout.align};
  if (abi == MIR_CABI_SYSV) sysv(&s, arg, regs, result);
  else if (abi == MIR_CABI_WIN64) win64(&s, arg, result);
  else aapcs64(&s, arg, regs, result, abi == MIR_CABI_APPLE_ARM64);
  c_leaf_list_free(&s.leaves);
}

static bool take_plain(MirLayouts *layouts, MirTy ty, bool floats_in_ints, CRegs *regs) {
  const MsSpan leaves = mir_leaves(layouts, ty);
  const bool is_float = ty != MIR_PTR && leaves.len == 1 && float_leaf(leaves.ptr[0]) && !floats_in_ints;
  uint32_t *left = is_float ? &regs->floats : &regs->ints;
  if (*left == 0) return false;
  c_take(regs, left == &regs->ints, left == &regs->floats); return true;
}

bool mir_c_classify(MirLayouts *layouts, const MirExtern *def, MirCAbi abi, bool places_varargs, MirCSig *sig) {
  const MirModule *module = layouts->module;
  if (!def->c_abi) return false;
  const uint32_t first = def->indirect ? 1u : 0u;
  bool any = (places_varargs && def->variadic) || mir_is_c_struct(module, def->ret);
  for (uint32_t p = first; p < def->nparams && !any; p++) any = mir_is_c_struct(module, def->params[p].ty);
  if (!any) return false;
  const CRegs all = abi == MIR_CABI_SYSV ? (CRegs){6, 8, 0, 0} : (CRegs){8, 8, 0, 0}; CRegs regs = all;
  sig->ret = (MirCArg){.pass = MIR_CPASS_PLAIN}; sig->any_memory = false; sig->indirect = def->indirect;
  if (def->indirect && def->nparams > 0) sig->params[0] = (MirCArg){.pass = MIR_CPASS_PLAIN};
  if (mir_is_c_struct(module, def->ret)) classify_struct(layouts, def->ret, abi, &sig->ret, &regs, true);
  for (uint32_t p = first; p < def->nparams; p++) {
    const MirTy ty = def->params[p].ty; MirCArg *arg = &sig->params[p]; *arg = (MirCArg){.pass = MIR_CPASS_PLAIN};
    if (mir_is_c_struct(module, ty)) classify_struct(layouts, ty, abi, arg, &regs, false);
    else if (places_varargs && def->variadic && p >= def->nfixed && mir_c_vararg_stack_only(abi)) arg->memory = true;
    else if (abi != MIR_CABI_WIN64) arg->memory = !take_plain(layouts, ty, def->variadic && p >= def->nfixed && mir_c_abi_variadic_floats_in_ints(), &regs);
    sig->any_memory = sig->any_memory || arg->memory;
  }
  sig->free_ints = (uint8_t)(all.ints - regs.used_ints); sig->free_floats = (uint8_t)(all.floats - regs.used_floats);
  return true;
}

static bool classify_host(MirLayouts *layouts, const MirExtern *def, bool places_varargs, MirCSig *sig) {
  sig->params = ms_alloc(sizeof(MirCArg) * (def->nparams + 1u));
  if (!mir_c_classify(layouts, def, mir_c_abi_host(), places_varargs, sig)) { ms_free(sig->params); sig->params = NULL; return false; }
  return true;
}
bool mir_c_sig(MirLayouts *layouts, const MirExtern *def, MirCSig *sig) { return classify_host(layouts, def, false, sig); }
bool mir_c_sig_placed(MirLayouts *layouts, const MirExtern *def, MirCSig *sig) { return classify_host(layouts, def, true, sig); }
void mir_c_sig_free(MirCSig *sig) { ms_free(sig->params); sig->params = NULL; }

uint32_t mir_c_slot_bytes(MirLayouts *layouts, const MirExtern *def, uint32_t param) {
  MirCSig sig; if (!mir_c_sig(layouts, def, &sig)) return 0;
  const MirCArg *arg = param == UINT32_MAX ? &sig.ret : &sig.params[param];
  const uint32_t bytes = arg->pass == MIR_CPASS_PLAIN ? 0 : mir_c_area_bytes(arg);
  mir_c_sig_free(&sig); return bytes;
}

uint32_t mir_c_operand_order(const MirCSig *sig, uint32_t nparams, uint32_t *order) {
  const uint32_t first = sig->indirect ? 1u : 0u;
  uint32_t count = 0;
  for (uint32_t p = first; p < nparams; p++) if (!sig->params[p].memory) order[count++] = p;
  if (!sig->any_memory) return count;
  order[count++] = MIR_C_FILLERS;
  for (uint32_t p = first; p < nparams; p++) if (sig->params[p].memory) order[count++] = p;
  return count;
}

static bool plain_ok(MirLayouts *layouts, MirTy type) {
  return mir_ty_data(layouts->module, type)->kind == MK_VOID || type == MIR_PTR || (mir_rt_direct(layouts->module, layouts, type) && mir_leaves(layouts, type).len == 1);
}
bool mir_c_plain_ok(MirLayouts *layouts, const MirExtern *def, const MirCSig *sig) {
  bool ok = sig->ret.pass != MIR_CPASS_PLAIN || plain_ok(layouts, def->ret);
  for (uint32_t p = def->indirect ? 1u : 0u; ok && p < def->nparams; p++) ok = sig->params[p].pass != MIR_CPASS_PLAIN || plain_ok(layouts, def->params[p].ty);
  return ok;
}

/* ---- backend layout queries shared by emit and emit_cl ---- */

uint32_t mir_slot_bytes(MirLayouts *layouts, MirTy ty) { uint32_t sz = mir_type_mem(layouts, ty).size; return ((sz < 8 ? 8 : sz) + 7U) / 8U * 8U; }
bool mir_rt_scalar_option(MirLayouts *layouts, MirTy ty) { return mir_ty_is_opt(layouts->module, ty) && mir_rt_direct(layouts->module, layouts, ty) && mir_leaves(layouts, ty).len == 2; }

bool mir_func_emit_ok(MirLayouts *layouts, const MirFunc *func, const char **why) {
  for (uint32_t v = 0; v < func->values.len; v++) (void)mir_leaves(layouts, func->values.ptr[v]);
  if (layouts->failed) { *why = "type layout"; return false; }
  for (uint32_t b = 0; b < func->blocks.len; b++)
    for (uint32_t e = 0; e < mir_term_ntargets(&func->blocks.ptr[b].term); e++)
      if (mir_term_target_const(&func->blocks.ptr[b].term, e)->block == 0) { *why = "entry block is a branch target"; return false; }
  return true;
}

bool mir_record_field_span(MirLayouts *layouts, MirTy ty, uint32_t field, uint32_t *start, uint32_t *count) {
  const MirModule *m = layouts->module; const MirTyData *data = mir_ty_data(m, ty);
  if (data->kind != MK_TYPE) return false;
  const MirTypeDef *def = &m->type_defs.ptr[data->id];
  *start = field_leaf_start(layouts, def, field); *count = (uint32_t)mir_leaves(layouts, def->fields[field].ty).len; return true;
}

bool mir_alt_field_place(MirLayouts *layouts, uint32_t alt, uint32_t kase, uint32_t field, uint32_t *offset, bool *boxed) {
  MirTy ty = 0; const MirTyData key = mir_ty_alt_key(layouts->module, alt);
  if (!mir_ty_find(layouts->module, &key, &ty)) return false;
  const MirShape *shape = mir_shape(layouts, ty); const MirAltFields *fields = mir_alt_fields(layouts, alt);
  if (kase >= fields->ncases || fields->case_start[kase] + field >= fields->case_start[kase + 1]) return false;
  const MirAltField *part = &fields->fields[fields->case_start[kase] + field];
  *boxed = shape->alt == MIR_ALT_BOXED; *offset = 0;
  if (part->nleaves == 0) return true;
  const MsSpan block = *boxed ? shape->block : shape->leaves; const uint32_t *at = *boxed ? shape->block_offsets : shape->offsets;
  const MirShape *own = mir_shape(layouts, part->ty);
  if (own->leaves.len != part->nleaves || part->leaves[0] >= block.len) return false;
  *offset = at[part->leaves[0]];
  for (uint32_t l = 0; l < part->nleaves; l++) if (part->leaves[l] != part->leaves[0] + l || at[part->leaves[l]] - *offset != own->offsets[l]) return false;
  return true;
}

uint32_t mir_block_size(const MirShape *shape) { return round_up(shape->block_end, shape->block_align); }
uint32_t *mir_block_offsets(MsArena *arena, const MirShape *shape) {
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)shape->block.len + 1);
  if (shape->block.len != 0) __builtin_memcpy(offsets, shape->block_offsets, shape->block.len * sizeof *offsets);
  return offsets;
}
