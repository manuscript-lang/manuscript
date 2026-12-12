/* compiler/mir/mir_layout.h: which recursive types live behind a pointer (boxing), and the machine layout of
 * every type.
 *
 * A value is flattened into scalar leaves that live in registers; the same leaves, laid out with natural
 * alignment, are its memory representation (list elements, boxed alternatives, stack slots handed to the
 * runtime). Both queries read a finished module and never change it. The types they are asked about must
 * already be in the module's type table, and the table must not grow while a MirBoxing or MirLayouts is in
 * use. Everything a MirLayouts returns is owned by it and valid until mir_layouts_free. */
#ifndef MS_COMPILER_MIR_MIR_LAYOUT_H
#define MS_COMPILER_MIR_MIR_LAYOUT_H

#include "compiler/mir/mir.h"

/* Types are followed this deep through the fields they hold by value. A type nested deeper is reported
 * through `failed` and answered as not boxed; real programs stay far below it. */
#define MIR_LAYOUT_MAX_DEPTH 2000

/* ---- boxing ---- */

/* An alternative or an optional that contains itself by value lives behind a pointer. One MirBoxing
 * remembers the answers for a module. An answer given while a cycle is still being explored is provisional, so
 * the result of a query can depend on which queries came before it in the same MirBoxing. */
typedef struct MirBoxing {
  const MirModule *module; /* borrowed from the caller, valid until mir_boxing_free */
  MsArena arena;           /* owned: the memo tables */
  uint8_t *alts;           /* owned: per alternative, 0 unknown, 1 not boxed, 2 boxed */
  uint32_t depth;
  bool failed;             /* some query went past MIR_LAYOUT_MAX_DEPTH */
} MirBoxing;

/* Whether `opt<inner>` is boxed, for a caller that holds no MirBoxing (the module's types must be complete for `inner`). */
bool mir_ty_opt_boxed(const MirModule *module, MirTy inner);

/* ---- leaves and memory layout ---- */

typedef uint8_t MirLeaf;

enum {
  MIR_LEAF_I64, /* 64-bit integer, or a handle the runtime owns */
  MIR_LEAF_F64,
  MIR_LEAF_I8,  /* booleans, presence flags */
  MIR_LEAF_N8,  /* Int8: an i64 register, one byte in memory */
  MIR_LEAF_N16,
  MIR_LEAF_N32,
  MIR_LEAF_U8,  /* UInt8: zero-extended in the register */
  MIR_LEAF_U16,
  MIR_LEAF_U32,
  MIR_LEAF_F32, /* Float32: an f64 register, four bytes in memory */
  MIR_LEAF_PTR, /* MIR `ptr`: an address, one word in memory */
  /* A SIMD register (`Simd[T, N]`): MIR_LEAF_VEC + lane kind * 8 + log2(lanes). Held in a vector register and in memory
   * as its lanes one after another; a lane's register type is its memory type (a bool lane is an i1 register, a byte in memory). */
  MIR_LEAF_VEC = 16,
  MIR_LEAF_COUNT = MIR_LEAF_VEC + 7 * 8
};

/* The lane kinds of a vector leaf, in the order of their memory width. */
typedef enum MirLaneKind { MIR_LANE_BOOL, MIR_LANE_I8, MIR_LANE_I16, MIR_LANE_I32, MIR_LANE_I64, MIR_LANE_F32, MIR_LANE_F64 } MirLaneKind;

static inline bool mir_leaf_is_vec(MirLeaf leaf) { return leaf >= MIR_LEAF_VEC && leaf < MIR_LEAF_COUNT; }
static inline MirLeaf mir_leaf_vec(MirLaneKind kind, uint32_t lanes) {
  return (MirLeaf)(MIR_LEAF_VEC + (uint32_t)kind * 8 + (uint32_t)__builtin_ctz(lanes));
}
static inline MirLaneKind mir_leaf_lane_kind(MirLeaf leaf) { return (MirLaneKind)((leaf - MIR_LEAF_VEC) / 8); }
static inline uint32_t mir_leaf_lanes(MirLeaf leaf) { return UINT32_C(1) << ((leaf - MIR_LEAF_VEC) % 8); }
/* The bytes of one lane in memory. */
static inline uint32_t mir_lane_bytes(MirLaneKind kind) {
  static const uint8_t BYTES[] = {1, 1, 2, 4, 8, 4, 8};
  return BYTES[kind];
}

/* Size and alignment of a leaf in memory. */
uint32_t mir_leaf_size(MirLeaf leaf);

typedef struct MirMemLayout {
  uint32_t size;  /* rounded up to the alignment */
  uint32_t align; /* the widest leaf, 1 for none */
} MirMemLayout;

/* Natural-alignment layout of the leaves. When `offsets` is not NULL it receives each leaf's byte offset. */
MirMemLayout mir_mem_layout(MsSpan leaves, uint32_t *offsets);

typedef enum MirAltRepr {
  MIR_ALT_NONE,   /* not an alternative */
  MIR_ALT_INLINE, /* tag and payload slots in registers */
  MIR_ALT_BOXED   /* a pointer to a block with the same memory layout */
} MirAltRepr;

/* How the payload of an optional tells the case without a tag leaf: MIR_NICHE_WORD, the payload is one pointer word
 * and 0 is none; MIR_NICHE_STR, the payload is a string and the none string is a word no string has; MIR_NICHE_CELL,
 * the value is a pointer to a block holding only the payload (no tag), null for none. Every other alternative has a
 * tag leaf: a byte when it has two cases, otherwise a word. */
enum { MIR_NICHE_NONE, MIR_NICHE_WORD, MIR_NICHE_STR, MIR_NICHE_CELL };

/* The flattened shape of a type. For an alternative, case `c` has the payload slots
 * `slots[slot_start[c] .. slot_start[c + 1]]`: for each of its payload leaves, the index into `leaves`
 * (inline; the tag is leaf 0) or into `block` (boxed). */
typedef struct MirShape {
  MsSpan leaves;
  uint8_t alt;                /* a MirAltRepr */
  uint8_t niche;              /* MIR_NICHE_*: the tag is carried by the payload */
  const uint32_t *slot_start; /* ncases + 1 entries; NULL unless an alternative */
  const uint32_t *slots;
  MsSpan block;               /* the heap block of a boxed alternative, tag first */
  /* The memory image. A nested value is laid out as its own type is, at an offset aligned for that type, so a
   * part of a value in memory is a value of the part's type at an address. Per leaf of `leaves` (and of `block`):
   * its byte offset; `end` is the offset past the last leaf and `align` the widest leaf. */
  const uint32_t *offsets, *block_offsets;
  uint32_t end, align, block_end, block_align;
} MirShape;

/* One field of one case: its type and the leaf indices (into the alternative's leaf or block list) of its
 * leaves. */
typedef struct MirAltField {
  MirTy ty;
  const uint32_t *leaves;
  uint32_t nleaves;
} MirAltField;

/* Per case, the fields of `fields[case_start[c] .. case_start[c + 1]]`. */
typedef struct MirAltFields {
  const uint32_t *case_start;
  const MirAltField *fields;
  uint32_t ncases;
} MirAltFields;

/* One capture of a closure object: its type, byte offset from the object start, and leaves. */
typedef struct MirCaptureSlot {
  MirTy ty;
  uint32_t offset;
  MsSpan leaves;
} MirCaptureSlot;

/* A closure object: the header, then each capture naturally aligned. */
typedef struct MirClosureLayout {
  const MirCaptureSlot *captures;
  uint32_t ncaptures;
  uint32_t size; /* a whole number of words */
} MirClosureLayout;

/* Where the closure's first capture starts and how many words a map or set holds. */
#define MIR_CLOSURE_CAPTURES_OFFSET 24
#define MIR_MAP_WORDS 7

/* A list or bytes value is three leaves: the element address, the length and the capacity. */
#define MIR_LIST_LEN_LEAF 1
#define MIR_LIST_CAP_LEAF 2
/* An interface value is two leaves: the data address and the table word. */
#define MIR_IFACE_DATA_LEAF 0
#define MIR_IFACE_TABLE_LEAF 1

/* The leaf of its operand that a `leaf` op of kind `kind` reads. */
static inline uint32_t mir_word_leaf(MirWord kind) {
  return kind == MWD_LEN ? MIR_LIST_LEN_LEAF : kind == MWD_CAP ? MIR_LIST_CAP_LEAF : kind == MWD_DATA ? MIR_IFACE_DATA_LEAF : MIR_IFACE_TABLE_LEAF;
}

/* A type with more leaves than this is a failure, not a layout. */
#define MIR_LAYOUT_MAX_LEAVES (1u << 20)

typedef struct MirLayouts {
  const MirModule *module;    /* borrowed from the caller, valid until mir_layouts_free */
  MsArena arena;              /* owned: every table below */
  MirBoxing boxing;
  MirShape *shapes;           /* owned: by type */
  uint8_t *state;             /* owned: by type, 0 not computed, 1 computed */
  MirAltFields *alt_fields;   /* owned: by alternative */
  uint8_t *alt_fields_state;
  uint32_t depth;
  bool failed; /* a type was nested too deep or had too many leaves; its shape is empty */
} MirLayouts;

void mir_layouts_init(MirLayouts *layouts, const MirModule *module);
void mir_layouts_free(MirLayouts *layouts);

/* Whether alternative `alt` lives behind a pointer; whether `inner?` does. */
bool mir_layouts_alt_boxed(MirLayouts *layouts, uint32_t alt);
bool mir_layouts_opt_boxed(MirLayouts *layouts, MirTy inner);

const MirShape *mir_shape(MirLayouts *layouts, MirTy ty);

/* The register leaves of `ty`. */
MsSpan mir_leaves(MirLayouts *layouts, MirTy ty);
MirMemLayout mir_type_mem(MirLayouts *layouts, MirTy ty);
/* The memory image of `ty`: its size and alignment, and each leaf's byte offset when `offsets` is not NULL. */
MirMemLayout mir_type_layout(MirLayouts *layouts, MirTy ty, uint32_t *offsets);
const MirAltFields *mir_alt_fields(MirLayouts *layouts, uint32_t alt);

/* The payload leaf of case `case_index` that fills slot `slot` of its alternative: operand `*operand` (a
 * field), leaf `*leaf` of it. False when the case leaves that slot unused. */
MS_NODISCARD MS_NONNULL bool mir_alt_slot_source(const MirAltFields *fields, uint32_t case_index, uint32_t slot,
                                                 uint32_t *operand, uint32_t *leaf);

/* The byte offset of field `field` of the inline record `type_id` in its memory image. */
uint32_t mir_field_offset(MirLayouts *layouts, uint32_t type_id, uint32_t field);

/* The byte offset of field `inner` of the record that field `field` of `type_id` holds, in the image of `type_id`: the
 * leaves of the inner records lie in one run, so it is not the field's offset plus the inner field's offset in its own
 * cell. */
uint32_t mir_nested_field_offset(MirLayouts *layouts, uint32_t type_id, uint32_t field, uint32_t inner);

/* The size in bytes of one element of list type `list`. */
uint32_t mir_list_elem_size(MirLayouts *layouts, MirTy list);

/* Whether a field of this type is held as a pointer to a header block (a map or set). */
bool mir_type_field_boxed(const MirLayouts *layouts, MirTy field_ty);

/* The heap block behind a record of an indirect type: the leaves of its fields in order (as mir_type_block),
 * their byte offsets, the index of each field's first leaf, and the block size. A map or set field is one
 * pointer word to a header block of MIR_MAP_WORDS words, NULL while the collection is empty. All arrays live
 * in the layouts' arena. */
typedef struct MirRecordBlock {
  const MirTypeDef *def;
  MsSpan leaves;
  const uint32_t *offsets; /* by leaf */
  const uint32_t *starts;  /* by field */
  const bool *boxed;       /* by field */
  uint32_t size;
} MirRecordBlock;

MirRecordBlock mir_record_block(MirLayouts *layouts, uint32_t type_id);

/* Whether the runtime takes a value of `ty` as its scalar leaves: scalars, pointers, handles and the small
 * optionals of them. Anything else crosses as the address of a copy. */
bool mir_rt_direct(const MirModule *module, MirLayouts *layouts, MirTy ty);

/* Whether `ty` is a map or set. */
bool mir_ty_is_map_or_set(const MirModule *module, MirTy ty);

/* The size of the heap block of the boxed alternative `ty`; false for any other type. */
MS_NODISCARD MS_NONNULL bool mir_boxed_block_size(MirLayouts *layouts, MirTy ty, uint32_t *size);

/* The object layout of function `func` (header only when it is not a closure). */
MirClosureLayout mir_closure_layout(MirLayouts *layouts, const MirFunc *func);

/* Whether `inner?` is a nullable pointer. */
bool mir_opt_is_nullable(MirLayouts *layouts, MirTy inner);

/* Whether the optional `opt` is held as a presence flag followed by its payload leaves. Not so for a nullable
 * pointer, for a boxed payload (a pointer) or for a string, whose none is the null pointer with the static
 * tag. */
bool mir_opt_has_flag(MirLayouts *layouts, MirTy opt);

/* Whether a value built as case `case_index` of `ty` is just the tag byte 0: a byte-tagged alternative's case 0 with no
 * payload, so its other leaves are never read. */
bool mir_alt_is_zero_unit(MirLayouts *layouts, MirTy ty, uint32_t case_index);

/* Whether values of `ty` have the string layout: `String`, and `String?`. */
bool mir_is_str_like(const MirLayouts *layouts, MirTy ty);

/* Layout queries shared by emit and emit_cl. */
uint32_t mir_slot_bytes(MirLayouts *layouts, MirTy ty);
bool mir_rt_scalar_option(MirLayouts *layouts, MirTy ty);
bool mir_func_emit_ok(MirLayouts *layouts, const MirFunc *func, const char **why);
bool mir_record_field_span(MirLayouts *layouts, MirTy ty, uint32_t field, uint32_t *start, uint32_t *count);
uint32_t *mir_block_offsets(MsArena *arena, const MirShape *shape);
/* The size in bytes of the heap block of a boxed alternative. */
uint32_t mir_block_size(const MirShape *shape);
/* Where field `field` of case `kase` sits in an alternative held in memory: its byte offset, and whether the block
 * is behind a pointer stored there. False when the field's words are not laid out as the field's own type is. */
bool mir_alt_field_place(MirLayouts *layouts, uint32_t alt, uint32_t kase, uint32_t field, uint32_t *offset, bool *boxed);

/* Whether `type` is a record held behind a pointer (a `type` declared indirect), and whether a value of `type` is one
 * Float32 leaf: the backends ask the same two questions of a value and answer them here once. */
static inline bool mir_is_indirect_record(const MirModule *module, MirTy type) {
  const MirTyData *data = mir_ty_data(module, type);
  return data->kind == MK_TYPE && module->type_defs.ptr[data->id].indirect;
}
static inline bool mir_is_float32(MirLayouts *layouts, MirTy type) {
  const MsSpan leaves = mir_leaves(layouts, type);
  return leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_F32;
}

#endif
