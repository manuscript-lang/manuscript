/* compiler/mir/mir_layout.h: boxing of recursive types and flattened leaf/memory layouts. */
#ifndef MS_COMPILER_MIR_MIR_LAYOUT_H
#define MS_COMPILER_MIR_MIR_LAYOUT_H

#include "compiler/mir/mir.h"

#define MIR_LAYOUT_MAX_DEPTH 2000
#define MIR_LAYOUT_MAX_LEAVES (1u << 20)
#define MIR_CLOSURE_CAPTURES_OFFSET 24
#define MIR_MAP_WORDS 7
#define MIR_LIST_LEN_LEAF 1
#define MIR_LIST_CAP_LEAF 2
#define MIR_IFACE_DATA_LEAF 0
#define MIR_IFACE_TABLE_LEAF 1

typedef struct MirBoxing { const MirModule *module; MsArena arena; uint8_t *alts; uint32_t depth; bool failed; } MirBoxing;
bool mir_ty_opt_boxed(const MirModule *module, MirTy inner);

typedef uint8_t MirLeaf;
enum {
  MIR_LEAF_I64, MIR_LEAF_F64, MIR_LEAF_I8, MIR_LEAF_N8, MIR_LEAF_N16, MIR_LEAF_N32,
  MIR_LEAF_U8, MIR_LEAF_U16, MIR_LEAF_U32, MIR_LEAF_F32, MIR_LEAF_PTR,
  MIR_LEAF_VEC = 16, MIR_LEAF_COUNT = MIR_LEAF_VEC + 7 * 8
};
typedef enum MirLaneKind { MIR_LANE_BOOL, MIR_LANE_I8, MIR_LANE_I16, MIR_LANE_I32, MIR_LANE_I64, MIR_LANE_F32, MIR_LANE_F64 } MirLaneKind;

static inline bool mir_leaf_is_vec(MirLeaf leaf) { return leaf >= MIR_LEAF_VEC && leaf < MIR_LEAF_COUNT; }
static inline MirLeaf mir_leaf_vec(MirLaneKind kind, uint32_t lanes) { return (MirLeaf)(MIR_LEAF_VEC + (uint32_t)kind * 8 + (uint32_t)__builtin_ctz(lanes)); }
static inline MirLaneKind mir_leaf_lane_kind(MirLeaf leaf) { return (MirLaneKind)((leaf - MIR_LEAF_VEC) / 8); }
static inline uint32_t mir_leaf_lanes(MirLeaf leaf) { return UINT32_C(1) << ((leaf - MIR_LEAF_VEC) % 8); }
static inline uint32_t mir_lane_bytes(MirLaneKind kind) { static const uint8_t b[] = {1, 1, 2, 4, 8, 4, 8}; return b[kind]; }
static inline uint32_t mir_word_leaf(MirWord kind) {
  return kind == MWD_LEN ? MIR_LIST_LEN_LEAF : kind == MWD_CAP ? MIR_LIST_CAP_LEAF : kind == MWD_DATA ? MIR_IFACE_DATA_LEAF : MIR_IFACE_TABLE_LEAF;
}

uint32_t mir_leaf_size(MirLeaf leaf);
typedef struct MirMemLayout { uint32_t size, align; } MirMemLayout;
MirMemLayout mir_mem_layout(MsSpan leaves, uint32_t *offsets);

typedef enum MirAltRepr { MIR_ALT_NONE, MIR_ALT_INLINE, MIR_ALT_BOXED } MirAltRepr;
enum { MIR_NICHE_NONE, MIR_NICHE_WORD, MIR_NICHE_STR, MIR_NICHE_CELL };

typedef struct MirShape {
  MsSpan leaves;
  uint8_t alt, niche;
  const uint32_t *slot_start, *slots;
  MsSpan block;
  const uint32_t *offsets, *block_offsets;
  uint32_t end, align, block_end, block_align;
} MirShape;

typedef struct MirAltField { MirTy ty; const uint32_t *leaves; uint32_t nleaves; } MirAltField;
typedef struct MirAltFields { const uint32_t *case_start; const MirAltField *fields; uint32_t ncases; } MirAltFields;
typedef struct MirCaptureSlot { MirTy ty; uint32_t offset; MsSpan leaves; } MirCaptureSlot;
typedef struct MirClosureLayout { const MirCaptureSlot *captures; uint32_t ncaptures, size; } MirClosureLayout;

typedef struct MirLayouts {
  const MirModule *module;
  MsArena arena;
  MirBoxing boxing;
  MirShape *shapes;
  uint8_t *state;
  MirAltFields *alt_fields;
  uint8_t *alt_fields_state;
  uint32_t depth;
  bool failed;
} MirLayouts;

void mir_layouts_init(MirLayouts *layouts, const MirModule *module);
void mir_layouts_free(MirLayouts *layouts);
bool mir_layouts_alt_boxed(MirLayouts *layouts, uint32_t alt);
bool mir_layouts_opt_boxed(MirLayouts *layouts, MirTy inner);
const MirShape *mir_shape(MirLayouts *layouts, MirTy ty);
MsSpan mir_leaves(MirLayouts *layouts, MirTy ty);
MirMemLayout mir_type_mem(MirLayouts *layouts, MirTy ty);
MirMemLayout mir_type_layout(MirLayouts *layouts, MirTy ty, uint32_t *offsets);
const MirAltFields *mir_alt_fields(MirLayouts *layouts, uint32_t alt);
MS_NODISCARD MS_NONNULL bool mir_alt_slot_source(const MirAltFields *fields, uint32_t case_index, uint32_t slot, uint32_t *operand, uint32_t *leaf);
uint32_t mir_field_offset(MirLayouts *layouts, uint32_t type_id, uint32_t field);
uint32_t mir_nested_field_offset(MirLayouts *layouts, uint32_t type_id, uint32_t field, uint32_t inner);
uint32_t mir_list_elem_size(MirLayouts *layouts, MirTy list);
bool mir_type_field_boxed(const MirLayouts *layouts, MirTy field_ty);

typedef struct MirRecordBlock {
  const MirTypeDef *def; MsSpan leaves;
  const uint32_t *offsets, *starts; const bool *boxed; uint32_t size;
} MirRecordBlock;

MirRecordBlock mir_record_block(MirLayouts *layouts, uint32_t type_id);
bool mir_rt_direct(const MirModule *module, MirLayouts *layouts, MirTy ty);
bool mir_ty_is_map_or_set(const MirModule *module, MirTy ty);
MS_NODISCARD MS_NONNULL bool mir_boxed_block_size(MirLayouts *layouts, MirTy ty, uint32_t *size);
MirClosureLayout mir_closure_layout(MirLayouts *layouts, const MirFunc *func);
bool mir_opt_is_nullable(MirLayouts *layouts, MirTy inner);
bool mir_opt_has_flag(MirLayouts *layouts, MirTy opt);
bool mir_alt_is_zero_unit(MirLayouts *layouts, MirTy ty, uint32_t case_index);
bool mir_is_str_like(const MirLayouts *layouts, MirTy ty);
uint32_t mir_slot_bytes(MirLayouts *layouts, MirTy ty);
bool mir_rt_scalar_option(MirLayouts *layouts, MirTy ty);
bool mir_func_emit_ok(MirLayouts *layouts, const MirFunc *func, const char **why);
bool mir_record_field_span(MirLayouts *layouts, MirTy ty, uint32_t field, uint32_t *start, uint32_t *count);
uint32_t *mir_block_offsets(MsArena *arena, const MirShape *shape);
uint32_t mir_block_size(const MirShape *shape);
bool mir_alt_field_place(MirLayouts *layouts, uint32_t alt, uint32_t kase, uint32_t field, uint32_t *offset, bool *boxed);

static inline bool mir_is_indirect_record(const MirModule *m, MirTy type) {
  const MirTyData *d = mir_ty_data(m, type);
  return d->kind == MK_TYPE && m->type_defs.ptr[d->id].indirect;
}
static inline bool mir_is_float32(MirLayouts *layouts, MirTy type) {
  const MsSpan leaves = mir_leaves(layouts, type);
  return leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_F32;
}

#endif
