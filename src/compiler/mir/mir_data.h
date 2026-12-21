/* compiler/mirdata/mir_data.h: static data symbols, descriptors, vtables, shape tables, and constants. */
#ifndef MS_COMPILER_MIR_MIR_DATA_H
#define MS_COMPILER_MIR_MIR_DATA_H

#include "base/map.h"
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/mir/mir_layout.h"

typedef enum MirRefKind { MREF_DATA, MREF_FUNC, MREF_RUNTIME } MirRefKind;
typedef struct MirRef { MirRefKind kind; uint32_t index; MsSpan runtime; } MirRef;
typedef struct MirReloc { uint32_t offset; MirRef to; } MirReloc;
typedef struct MirDataSym { MsSpan name; uint32_t size, align; bool writable; MsSpan bytes; MirReloc *relocs; uint32_t nrelocs; } MirDataSym;
MS_LIST_DEFINE(MirDataSymList, mir_data_sym_list, MirDataSym)
typedef struct MirUnit { uint32_t alt, case_index, sym; } MirUnit;
MS_LIST_DEFINE(MirUnitList, mir_unit_list, MirUnit)
MS_MAP_DEFINE(MirDescMap, mir_desc_map, MirTy, MirRef, ms_hash_u32_key, ms_equal_u32_key)

typedef struct MirData {
  MirDataSymList syms;
  MirIdList vtables;
  MirUnitList units;
  MirIdList blobs, list_consts, strings;
  MirDescMap descs, shapes;
} MirData;

void mir_data_free(MirData *data);
void mir_data_name_symbols(MirModule *module, MirData *data);
uint32_t mir_data_unit(const MirData *data, uint32_t alt, uint32_t case_index);
static inline bool mir_has_static_ref(const MirInst *inst) { return inst->op == MOP_StaticAddr; }
static inline bool mir_static_is_shape(const MirInst *inst) { return inst->op == MOP_StaticAddr && inst->imm.tag == MI_TY && inst->imm.b != 0; }
static inline const char *mir_missing_static_ref(const MirInst *inst) {
  return mir_static_is_shape(inst) ? "shape of a type the data table did not see" : "typedesc of a type the data table did not see";
}
MirRef mir_static_ref(const MirData *data, const MirInst *inst);
void mir_str_lit_words(MsSpan text, bool *is_static, uint64_t *lo, uint64_t *hi);

enum { MIR_DESC_SHARED = 5, MIR_DESC_POD = 6, MIR_DESC_LIST = 7, MIR_DESC_MAP = 8, MIR_DESC_SET = 9, MIR_DESC_CUSTOM = 10 };
enum { MIR_DESC_BYTES = 64, MIR_DESC_INNER0 = 16, MIR_DESC_INNER1 = 24, MIR_DESC_DROP = 32, MIR_DESC_COPY = 40, MIR_DESC_EQ = 48, MIR_DESC_HASH = 56 };
#define MIR_FORGOTTEN_SCOPE ((UINT32_C(1) << (32 - MIR_SCOPE_SHIFT)) - 1)

typedef struct MirDescPlan { MsSpan runtime; uint32_t size, align, kind; MirTy inner[2], slot_glue; bool has_eq_hash; uint32_t eq, hash; } MirDescPlan;
MirDescPlan mir_desc_plan(const MirModule *module, MirLayouts *layouts, MirTy key);
void mir_data_build(MirModule *module, const MirGlue *glue, MirData *out);
void mir_shape_desc_types(const MirModule *module, MirLayouts *layouts, MirTy ty, MirIdList *out);

#endif
