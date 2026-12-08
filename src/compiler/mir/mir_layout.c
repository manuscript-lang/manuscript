/* compiler/mir/mir_layout.c: recursive boxing, flattened shapes, alternative slots, and memory layouts. */
#include "compiler/mir/mir_layout.h"

#include "base/sort.h"
#include "base/strbuild.h"
#include "compiler/mir/mir_analysis.h"

MS_LIST_DEFINE(MirLeafList, mir_leaf_list, MirLeaf)

/* ---- boxing of recursive alternatives and optionals ---- */

typedef struct BoxKey {
  uint32_t id;
  MsSpan name;
} BoxKey;

static int64_t cmp_box_key(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  BoxKey left, right;
  __builtin_memcpy(&left, a, sizeof left);
  __builtin_memcpy(&right, b, sizeof right);
  const size_t min = left.name.len < right.name.len ? left.name.len : right.name.len;
  for (size_t i = 0; i < min; i++) {
    if (left.name.ptr[i] != right.name.ptr[i]) {
      return left.name.ptr[i] < right.name.ptr[i] ? -1 : 1;
    }
  }
  if (left.name.len != right.name.len) {
    return left.name.len < right.name.len ? -1 : 1;
  }
  return left.id < right.id ? -1 : (left.id > right.id ? 1 : 0);
}

static bool mir_boxing_alt(MirBoxing *boxing, uint32_t alt);
static bool mir_boxing_opt(MirBoxing *boxing, MirTy inner);

/* Pre-populates recursive boxing decisions in canonical alphabetical order so mutual recursion breaks identically. */
static void precompute_boxing(MirBoxing *boxing) {
  const MirModule *module = boxing->module;
  const size_t nalts = module->alts.len;
  const size_t ntypes = module->types.kinds.len;
  size_t nopts = 0;
  for (size_t i = 0; i < ntypes; i++) {
    nopts += module->types.kinds.ptr[i]->kind == MK_OPT ? 1 : 0;
  }
  if (nalts == 0 && nopts == 0) {
    return;
  }
  MsArena tmp = ms_arena_new();
  if (nalts > 0) {
    BoxKey *keys = MS_ARENA_NEW_ARRAY(&tmp, BoxKey, nalts);
    for (size_t i = 0; i < nalts; i++) {
      keys[i] = (BoxKey){.id = (uint32_t)i, .name = ms_names_span(&module->names, module->alts.ptr[i].name)};
    }
    if (nalts > 1) {
      ms_sort((uint8_t *)keys, nalts, sizeof *keys, cmp_box_key, NULL);
    }
    for (size_t i = 0; i < nalts; i++) {
      (void)mir_boxing_alt(boxing, keys[i].id);
    }
  }
  if (nopts > 0) {
    MsStrBuild scratch = ms_strbuild_new();
    BoxKey *keys = MS_ARENA_NEW_ARRAY(&tmp, BoxKey, nopts);
    size_t at = 0;
    for (size_t i = 0; i < ntypes; i++) {
      const MirTyData *td = module->types.kinds.ptr[i];
      if (td->kind != MK_OPT) continue;
      ms_strbuild_clear(&scratch);
      mir_print_ty(module, td->elem, &scratch);
      keys[at++] = (BoxKey){.id = td->elem, .name = ms_arena_copy(&tmp, ms_strbuild_span(&scratch))};
    }
    if (at > 1) {
      ms_sort((uint8_t *)keys, at, sizeof *keys, cmp_box_key, NULL);
    }
    for (size_t i = 0; i < at; i++) {
      (void)mir_boxing_opt(boxing, keys[i].id);
    }
    ms_strbuild_free(&scratch);
  }
  ms_arena_free(&tmp);
}

static void mir_boxing_init(MirBoxing *boxing, const MirModule *module) {
  *boxing = (MirBoxing){.module = module, .arena = ms_arena_new()};
  boxing->alts = MS_ARENA_NEW_ARRAY(&boxing->arena, uint8_t, module->alts.len + 1);
  boxing->opts = MS_ARENA_NEW_ARRAY(&boxing->arena, uint8_t, module->types.kinds.len + 1);
  precompute_boxing(boxing);
}

static void mir_boxing_free(MirBoxing *boxing) {
  ms_arena_free(&boxing->arena);
  *boxing = (MirBoxing){0};
}

static bool reaches_by_value(MirBoxing *boxing, MirTy from, MirTy target, MirTyList *seen);

static bool reaches_through(MirBoxing *boxing, MirTy child, MirTy target, MirTyList *seen) {
  if (child == target) {
    return true;
  }
  for (size_t index = 0; index < seen->len; index++) {
    if (seen->ptr[index] == child) {
      return false;
    }
  }
  mir_tylist_push(seen, child);
  const MirTyData *data = mir_ty_data(boxing->module, child);
  if ((data->kind == MK_ALT && mir_boxing_alt(boxing, data->id)) ||
      (data->kind == MK_OPT && mir_boxing_opt(boxing, data->elem))) {
    return false;
  }
  return reaches_by_value(boxing, child, target, seen);
}

static bool reaches_in_fields(MirBoxing *boxing, const MirField *fields, uint32_t count, MirTy target, MirTyList *seen) {
  for (uint32_t index = 0; index < count; index++) {
    if (reaches_through(boxing, fields[index].ty, target, seen)) {
      return true;
    }
  }
  return false;
}

static bool reaches_by_value(MirBoxing *boxing, MirTy from, MirTy target, MirTyList *seen) {
  if (boxing->depth >= MIR_LAYOUT_MAX_DEPTH) {
    boxing->failed = true;
    return false;
  }
  boxing->depth++;
  const MirModule *module = boxing->module;
  const MirTyData *data = mir_ty_data(module, from);
  bool found = false;
  if (data->kind == MK_TYPE) {
    found = reaches_in_fields(boxing, module->type_defs.ptr[data->id].fields, module->type_defs.ptr[data->id].nfields,
                              target, seen);
  } else if (data->kind == MK_ALT) {
    const MirAltDef *def = &module->alts.ptr[data->id];
    for (uint32_t i = 0; i < def->ncases && !found; i++) {
      found = reaches_in_fields(boxing, def->cases[i].fields, def->cases[i].nfields, target, seen);
    }
  } else if (data->kind == MK_OPT) {
    found = reaches_through(boxing, data->elem, target, seen);
  }
  boxing->depth--;
  return found;
}

static bool contains_itself(MirBoxing *boxing, MirTy target) {
  MirTyList seen = {0};
  const bool found = reaches_by_value(boxing, target, target, &seen);
  mir_tylist_free(&seen);
  return found;
}

static bool mir_boxing_alt(MirBoxing *boxing, uint32_t alt) {
  if (alt >= boxing->module->alts.len) {
    return false;
  }
  if (boxing->alts[alt] != 0) {
    return boxing->alts[alt] == 2;
  }
  boxing->alts[alt] = 1;
  const MirTyData key = {.kind = MK_ALT, .id = alt};
  MirTy type = 0;
  const bool boxed = mir_ty_find(boxing->module, &key, &type) && contains_itself(boxing, type);
  boxing->alts[alt] = boxed ? 2 : 1;
  return boxed;
}

static bool mir_boxing_opt(MirBoxing *boxing, MirTy inner) {
  if (inner >= boxing->module->types.kinds.len) {
    return false;
  }
  if (boxing->opts[inner] != 0) {
    return boxing->opts[inner] == 2;
  }
  boxing->opts[inner] = 1;
  const MirTyData key = {.kind = MK_OPT, .elem = inner};
  MirTy type = 0;
  const bool boxed = mir_ty_find(boxing->module, &key, &type) && contains_itself(boxing, type);
  boxing->opts[inner] = boxed ? 2 : 1;
  return boxed;
}

bool mir_ty_opt_boxed(const MirModule *module, MirTy inner) {
  MirBoxing boxing;
  mir_boxing_init(&boxing, module);
  const bool boxed = mir_boxing_opt(&boxing, inner);
  mir_boxing_free(&boxing);
  return boxed;
}

/* ---- shapes and leaf layout ---- */

static const MirLeaf no_leaves[1] = {MIR_LEAF_I64};
static const MirLeaf one_word[1] = {MIR_LEAF_I64};
static const MirShape empty_shape = {0};
static const MirLeaf slot_kinds[MIR_LEAF_COUNT] = {MIR_LEAF_I64, MIR_LEAF_F64, MIR_LEAF_F32, MIR_LEAF_N32,
                                                   MIR_LEAF_U32, MIR_LEAF_N16, MIR_LEAF_U16, MIR_LEAF_N8,
                                                   MIR_LEAF_U8,  MIR_LEAF_I8};

uint32_t mir_leaf_size(MirLeaf leaf) {
  switch (leaf) {
  case MIR_LEAF_I8: case MIR_LEAF_N8: case MIR_LEAF_U8: return 1;
  case MIR_LEAF_N16: case MIR_LEAF_U16: return 2;
  case MIR_LEAF_N32: case MIR_LEAF_U32: case MIR_LEAF_F32: return 4;
  default: return 8;
  }
}

MirMemLayout mir_mem_layout(MsSpan leaves, uint32_t *offsets) {
  uint64_t offset = 0;
  uint32_t align = 1;
  for (size_t index = 0; index < leaves.len; index++) {
    const uint32_t width = mir_leaf_size(leaves.ptr[index]);
    if (width > align) {
      align = width;
    }
    offset = (offset + width - 1) / width * width;
    if (offsets != NULL) {
      offsets[index] = (uint32_t)offset;
    }
    offset += width;
  }
  return (MirMemLayout){.size = (uint32_t)((offset + align - 1) / align * align), .align = align};
}

void mir_layouts_init(MirLayouts *layouts, const MirModule *module) {
  *layouts = (MirLayouts){.module = module, .arena = ms_arena_new()};
  mir_boxing_init(&layouts->boxing, module);
  const size_t ntypes = module->types.kinds.len + 1, nalts = module->alts.len + 1;
  MsArena *arena = &layouts->arena;
  layouts->shapes = MS_ARENA_NEW_ARRAY(arena, MirShape, ntypes);
  layouts->state = MS_ARENA_NEW_ARRAY(arena, uint8_t, ntypes);
  layouts->alt_fields = MS_ARENA_NEW_ARRAY(arena, MirAltFields, nalts);
  layouts->alt_fields_state = MS_ARENA_NEW_ARRAY(arena, uint8_t, nalts);
}

void mir_layouts_free(MirLayouts *layouts) {
  mir_boxing_free(&layouts->boxing);
  ms_arena_free(&layouts->arena);
  *layouts = (MirLayouts){0};
}

bool mir_layouts_alt_boxed(MirLayouts *layouts, uint32_t alt) { return mir_boxing_alt(&layouts->boxing, alt); }
bool mir_layouts_opt_boxed(MirLayouts *layouts, MirTy inner) { return mir_boxing_opt(&layouts->boxing, inner); }

static void layout_append(MirLayouts *layouts, MirLeafList *list, MsSpan leaves) {
  if (list->len + leaves.len > MIR_LAYOUT_MAX_LEAVES) {
    layouts->failed = true;
    return;
  }
  MirLeaf *room = mir_leaf_list_extend(list, leaves.len);
  if (leaves.len != 0) {
    __builtin_memcpy(room, leaves.ptr, leaves.len);
  }
}

static MsSpan layout_keep(MirLayouts *layouts, const MirLeafList *list) {
  return list->len == 0 ? ms_span_of(no_leaves, 0) : ms_arena_copy(&layouts->arena, ms_span_of(list->ptr, list->len));
}

static MsSpan one_word_span(void) { return ms_span_of(one_word, 1); }
static MirShape plain_shape(MsSpan leaves) { return (MirShape){.leaves = leaves}; }
static bool layout_is_map_or_set(const MirTyData *data) {
  return data->kind == MK_OBJ && data->obj_class == MIR_OBJ_COLLECTION;
}

bool mir_ty_is_map_or_set(const MirModule *module, MirTy ty) { return layout_is_map_or_set(mir_ty_data(module, ty)); }
bool mir_type_field_boxed(const MirLayouts *layouts, MirTy field_ty) {
  return mir_ty_is_map_or_set(layouts->module, field_ty);
}

bool mir_is_str_like(const MirLayouts *layouts, MirTy ty) {
  const MirTyData *data = mir_ty_data(layouts->module, ty);
  return data->kind == MK_STR || (data->kind == MK_OPT && mir_ty_data(layouts->module, data->elem)->kind == MK_STR);
}

bool mir_opt_is_nullable(MirLayouts *layouts, MirTy inner) {
  if (mir_boxing_opt(&layouts->boxing, inner)) {
    return true;
  }
  const MirTyData *data = mir_ty_data(layouts->module, inner);
  return data->kind == MK_PTR || data->kind == MK_FN || (data->kind == MK_OBJ && !layout_is_map_or_set(data));
}

MsSpan mir_leaves(MirLayouts *layouts, MirTy ty) { return mir_shape(layouts, ty)->leaves; }

static MirShape record_shape(MirLayouts *layouts, const MirField *fields, uint32_t count) {
  MirLeafList list = {0};
  for (uint32_t index = 0; index < count; index++) {
    layout_append(layouts, &list, mir_leaves(layouts, fields[index].ty));
  }
  const MirShape shape = plain_shape(layout_keep(layouts, &list));
  mir_leaf_list_free(&list);
  return shape;
}

static uint32_t slot_kind(MirLeaf leaf) {
  for (uint32_t kind = 0; kind < MIR_LEAF_COUNT; kind++) {
    if (slot_kinds[kind] == leaf) {
      return kind;
    }
  }
  return 0;
}

static MirShape alt_shape(MirLayouts *layouts, uint32_t alt) {
  const MirAltDef *def = &layouts->module->alts.ptr[alt];
  MsSpan *cases = MS_ARENA_NEW_ARRAY(&layouts->arena, MsSpan, (size_t)def->ncases + 1);
  uint32_t most[MIR_LEAF_COUNT] = {0}, total = 0;
  for (uint32_t index = 0; index < def->ncases; index++) {
    cases[index] = record_shape(layouts, def->cases[index].fields, def->cases[index].nfields).leaves;
    uint32_t seen[MIR_LEAF_COUNT] = {0};
    for (size_t leaf = 0; leaf < cases[index].len; leaf++) {
      const uint32_t kind = slot_kind(cases[index].ptr[leaf]);
      if (++seen[kind] > most[kind]) {
        most[kind] = seen[kind];
      }
    }
    total += (uint32_t)cases[index].len;
  }
  MirLeafList block = {0};
  mir_leaf_list_push(&block, MIR_LEAF_I64);
  uint32_t next[MIR_LEAF_COUNT] = {0};
  for (uint32_t kind = 0; kind < MIR_LEAF_COUNT; kind++) {
    next[kind] = (uint32_t)block.len;
    for (uint32_t count = 0; count < most[kind]; count++) {
      mir_leaf_list_push(&block, slot_kinds[kind]);
    }
  }
  uint32_t *start = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, (size_t)def->ncases + 1);
  uint32_t *slots = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, (size_t)total + 1);
  uint32_t at = 0;
  for (uint32_t index = 0; index < def->ncases; index++) {
    uint32_t cursor[MIR_LEAF_COUNT];
    __builtin_memcpy(cursor, next, sizeof cursor);
    start[index] = at;
    for (size_t leaf = 0; leaf < cases[index].len; leaf++) {
      slots[at++] = cursor[slot_kind(cases[index].ptr[leaf])]++;
    }
  }
  start[def->ncases] = at;
  MirShape shape = {.slot_start = start, .slots = slots, .block = layout_keep(layouts, &block)};
  mir_leaf_list_free(&block);
  if (mir_boxing_alt(&layouts->boxing, alt)) {
    shape.alt = MIR_ALT_BOXED;
    shape.leaves = one_word_span();
  } else {
    shape.alt = MIR_ALT_INLINE;
    shape.leaves = shape.block;
    shape.block = ms_span_of(no_leaves, 0);
  }
  return shape;
}

static MirShape compute_shape(MirLayouts *layouts, MirTy ty) {
  static const MirLeaf scalar[MK_PTR + 1] = {
      [MK_BOOL] = MIR_LEAF_I8,     [MK_INT] = MIR_LEAF_I64,    [MK_FLOAT] = MIR_LEAF_F64,
      [MK_INT8] = MIR_LEAF_N8,     [MK_INT16] = MIR_LEAF_N16,  [MK_INT32] = MIR_LEAF_N32,
      [MK_FLOAT32] = MIR_LEAF_F32, [MK_UINT8] = MIR_LEAF_U8,   [MK_UINT16] = MIR_LEAF_U16,
      [MK_UINT32] = MIR_LEAF_U32,  [MK_UINT64] = MIR_LEAF_I64, [MK_PTR] = MIR_LEAF_I64};
  static const MirLeaf words[MIR_MAP_WORDS] = {MIR_LEAF_I64, MIR_LEAF_I64, MIR_LEAF_I64, MIR_LEAF_I64,
                                               MIR_LEAF_I64, MIR_LEAF_I64, MIR_LEAF_I64};
  const MirModule *module = layouts->module;
  const MirTyData *data = mir_ty_data(module, ty);
  switch ((MirTyKind)data->kind) {
  case MK_VOID: return plain_shape(ms_span_of(no_leaves, 0));
  case MK_STR: case MK_IFACE: return plain_shape(ms_span_of(words, 2));
  case MK_BYTES: case MK_LIST: return plain_shape(ms_span_of(words, 3));
  case MK_FN: return plain_shape(one_word_span());
  case MK_OBJ: return plain_shape(ms_span_of(words, layout_is_map_or_set(data) ? MIR_MAP_WORDS : 1));
  case MK_BOOL: case MK_INT: case MK_FLOAT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_FLOAT32: case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64: case MK_PTR:
    return plain_shape(ms_span_of(&scalar[data->kind], 1));
  case MK_TYPE: {
    const MirTypeDef *def = &module->type_defs.ptr[data->id];
    return def->indirect ? plain_shape(one_word_span()) : record_shape(layouts, def->fields, def->nfields);
  }
  case MK_OPT: {
    static const MirLeaf two_words[2] = {MIR_LEAF_I64, MIR_LEAF_I64};
    if (mir_opt_is_nullable(layouts, data->elem)) {
      return plain_shape(one_word_span());
    }
    if (mir_is_str_like(layouts, ty)) {
      return plain_shape(ms_span_of(two_words, 2));
    }
    MirLeafList list = {0};
    mir_leaf_list_push(&list, MIR_LEAF_I8);
    layout_append(layouts, &list, mir_leaves(layouts, data->elem));
    const MirShape shape = plain_shape(layout_keep(layouts, &list));
    mir_leaf_list_free(&list);
    return shape;
  }
  case MK_ALT: return alt_shape(layouts, data->id);
  }
  return empty_shape;
}

const MirShape *mir_shape(MirLayouts *layouts, MirTy ty) {
  if (ty >= layouts->module->types.kinds.len || layouts->depth >= MIR_LAYOUT_MAX_DEPTH) {
    layouts->failed = true;
    return &empty_shape;
  }
  if (layouts->state[ty] != 0) {
    return &layouts->shapes[ty];
  }
  layouts->depth++;
  const MirTyData *data = mir_ty_data(layouts->module, ty);
  if (data->kind == MK_ALT && mir_boxing_alt(&layouts->boxing, data->id)) {
    layouts->shapes[ty] = plain_shape(one_word_span());
    layouts->state[ty] = 1;
  }
  layouts->shapes[ty] = compute_shape(layouts, ty);
  layouts->state[ty] = 1;
  layouts->depth--;
  return &layouts->shapes[ty];
}

MirMemLayout mir_type_mem(MirLayouts *layouts, MirTy ty) { return mir_mem_layout(mir_leaves(layouts, ty), NULL); }

/* ---- alternatives, record blocks, closures, runtime ABI flags ---- */

const MirAltFields *mir_alt_fields(MirLayouts *layouts, uint32_t alt) {
  static const MirAltFields none = {0};
  if (alt >= layouts->module->alts.len) {
    layouts->failed = true;
    return &none;
  }
  if (layouts->alt_fields_state[alt] != 0) {
    return &layouts->alt_fields[alt];
  }
  const MirTyData key = {.kind = MK_ALT, .id = alt};
  MirTy ty = 0;
  if (!mir_ty_find(layouts->module, &key, &ty)) {
    layouts->failed = true;
    return &none;
  }
  const MirShape *shape = mir_shape(layouts, ty);
  const MirAltDef *def = &layouts->module->alts.ptr[alt];
  uint32_t total = 0;
  for (uint32_t index = 0; index < def->ncases; index++) {
    total += def->cases[index].nfields;
  }
  uint32_t *case_start = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, (size_t)def->ncases + 1);
  MirAltField *fields = MS_ARENA_NEW_ARRAY(&layouts->arena, MirAltField, (size_t)total + 1);
  uint32_t next = 0;
  for (uint32_t index = 0; index < def->ncases && shape->slot_start != NULL; index++) {
    case_start[index] = next;
    uint32_t at = shape->slot_start[index];
    for (uint32_t field = 0; field < def->cases[index].nfields; field++) {
      const MirTy field_ty = def->cases[index].fields[field].ty;
      const uint32_t width = (uint32_t)mir_leaves(layouts, field_ty).len;
      fields[next++] = (MirAltField){.ty = field_ty, .leaves = shape->slots + at, .nleaves = width};
      at += width;
    }
  }
  case_start[def->ncases] = next;
  layouts->alt_fields[alt] = (MirAltFields){case_start, fields, def->ncases};
  layouts->alt_fields_state[alt] = 1;
  return &layouts->alt_fields[alt];
}

bool mir_alt_slot_source(const MirAltFields *fields, uint32_t case_index, uint32_t slot, uint32_t *operand,
                         uint32_t *leaf) {
  const uint32_t first = fields->case_start[case_index];
  for (uint32_t field = first; field < fields->case_start[case_index + 1]; field++) {
    for (uint32_t index = 0; index < fields->fields[field].nleaves; index++) {
      if (fields->fields[field].leaves[index] == slot) {
        *operand = field - first;
        *leaf = index;
        return true;
      }
    }
  }
  return false;
}

bool mir_opt_has_flag(MirLayouts *layouts, MirTy opt) {
  const MirTy inner = mir_ty_data(layouts->module, opt)->elem;
  return !mir_layouts_opt_boxed(layouts, inner) && !mir_opt_is_nullable(layouts, inner) &&
         !mir_is_str_like(layouts, opt);
}

bool mir_boxed_block_size(MirLayouts *layouts, MirTy ty, uint32_t *size) {
  const MirShape *shape = mir_shape(layouts, ty);
  if (shape->alt != MIR_ALT_BOXED) {
    return false;
  }
  *size = mir_mem_layout(shape->block, NULL).size;
  return true;
}

MirRecordBlock mir_record_block(MirLayouts *layouts, uint32_t type_id) {
  MsArena *arena = &layouts->arena;
  MirRecordBlock block = {.def = &layouts->module->type_defs.ptr[type_id]};
  MirLeafList list = {0};
  uint32_t *starts = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)block.def->nfields + 1);
  bool *boxed = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)block.def->nfields + 1);
  uint32_t at = 0;
  for (uint32_t index = 0; index < block.def->nfields; index++) {
    starts[index] = at;
    boxed[index] = mir_type_field_boxed(layouts, block.def->fields[index].ty);
    const MsSpan leaves = boxed[index] ? one_word_span() : mir_leaves(layouts, block.def->fields[index].ty);
    layout_append(layouts, &list, leaves);
    at += (uint32_t)leaves.len;
  }
  block.leaves = layout_keep(layouts, &list);
  mir_leaf_list_free(&list);
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(arena, uint32_t, block.leaves.len + 1);
  block.size = mir_mem_layout(block.leaves, offsets).size;
  block.offsets = offsets;
  block.starts = starts;
  block.boxed = boxed;
  return block;
}

static uint32_t field_offset_at(MirLayouts *layouts, uint32_t type_id, uint32_t field, bool has_inner,
                                uint32_t inner) {
  const MirTypeDef *def = &layouts->module->type_defs.ptr[type_id];
  const MirTypeDef *inner_def =
      has_inner ? &layouts->module->type_defs.ptr[mir_ty_data(layouts->module, def->fields[field].ty)->id] : NULL;
  MirLeafList all = {0};
  uint32_t start = 0;
  for (uint32_t index = 0; index < def->nfields; index++) {
    if (index == field) {
      start = (uint32_t)all.len;
      for (uint32_t before = 0; has_inner && before < inner; before++) {
        start += (uint32_t)mir_leaves(layouts, inner_def->fields[before].ty).len;
      }
    }
    layout_append(layouts, &all, mir_leaves(layouts, def->fields[index].ty));
  }
  uint32_t offset = 0;
  if (start < all.len) {
    uint32_t *offsets = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, all.len);
    (void)mir_mem_layout(ms_span_of(all.ptr, all.len), offsets);
    offset = offsets[start];
  }
  mir_leaf_list_free(&all);
  return offset;
}

uint32_t mir_field_offset(MirLayouts *layouts, uint32_t type_id, uint32_t field) {
  return field_offset_at(layouts, type_id, field, false, 0);
}

uint32_t mir_nested_field_offset(MirLayouts *layouts, uint32_t type_id, uint32_t field, uint32_t inner) {
  return field_offset_at(layouts, type_id, field, true, inner);
}

uint32_t mir_list_elem_size(MirLayouts *layouts, MirTy list) {
  return mir_type_mem(layouts, mir_ty_data(layouts->module, list)->elem).size;
}

MirClosureLayout mir_closure_layout(MirLayouts *layouts, const MirFunc *func) {
  const uint32_t count = func->kind == MFK_CLOSURE ? func->ncaptures : 0;
  MirCaptureSlot *slots = MS_ARENA_NEW_ARRAY(&layouts->arena, MirCaptureSlot, (size_t)count + 1);
  uint64_t offset = MIR_CLOSURE_CAPTURES_OFFSET;
  for (uint32_t index = 0; index < count; index++) {
    const MsSpan leaves = mir_leaves(layouts, func->captures[index]);
    const MirMemLayout mem = mir_mem_layout(leaves, NULL);
    offset = (offset + mem.align - 1) / mem.align * mem.align;
    slots[index] = (MirCaptureSlot){.ty = func->captures[index], .offset = (uint32_t)offset, .leaves = leaves};
    offset += mem.size;
    if (offset > UINT32_MAX / 2) {
      layouts->failed = true;
      offset = UINT32_MAX / 2;
    }
  }
  return (MirClosureLayout){.captures = slots, .ncaptures = count, .size = (uint32_t)((offset + 7) / 8 * 8)};
}

bool mir_rt_direct(const MirModule *module, MirLayouts *layouts, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  switch ((MirTyKind)data->kind) {
  case MK_VOID: case MK_BOOL: case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64: case MK_FLOAT:
  case MK_FLOAT32: case MK_PTR: case MK_FN: case MK_IFACE:
    return true;
  case MK_OBJ: return data->obj_class != MIR_OBJ_COLLECTION;
  case MK_OPT: return mir_opt_is_nullable(layouts, data->elem) || mir_is_scalar(module, data->elem);
  case MK_STR: case MK_BYTES: case MK_TYPE: case MK_ALT: case MK_LIST:
    return false;
  }
  return false;
}
