/* compiler/check/properties.h: structural type properties (Equal, Hashable, Clonable, Data, Closeable). */
#ifndef MS_COMPILER_CHECK_PROPERTIES_H
#define MS_COMPILER_CHECK_PROPERTIES_H

#include "base/map.h"
#include "compiler/check/methods.h"

typedef enum MsProperty { MS_PROPERTY_EQUAL, MS_PROPERTY_HASHABLE, MS_PROPERTY_CLONABLE, MS_PROPERTY_DATA } MsProperty;
MS_NODISCARD bool ms_property_of_builtin(MsBuiltin builtin, MsProperty *out);

typedef struct MsPropertyKey { MsTy ty; uint8_t property; } MsPropertyKey;
MS_LIST_DEFINE(MsPropertyKeyList, ms_property_key_list, MsPropertyKey)
typedef struct MsHeld { uint32_t stamp; bool result; } MsHeld;
MS_LIST_DEFINE(MsHeldList, ms_held_list, MsHeld)
MS_MAP_DEFINE(MsPropertyAnswers, ms_property_answers, uint64_t, MsHeld, ms_hash_u64_key, ms_equal_u64_key)
MS_MAP_DEFINE(MsShapeMap, ms_shape_map, uint64_t, uint8_t, ms_hash_u64_key, ms_equal_u64_key)

typedef struct MsPropertyMemo {
  MsShapeMap shapes; uint32_t shape_stamp; MsHeldList held;
  MsTyList shared_sets; MsWordList std_types; size_t shared_stamp;
  MsPropertyKeyList active; MsPropertyAnswers done; MsTy closeable;
} MsPropertyMemo;

void ms_property_memo_free(MsPropertyMemo *memo);
MS_NODISCARD bool ms_check_property(MsCheckProgram *program, MsTy ty, MsProperty property);
MS_NODISCARD bool ms_check_close_shape(const MsCheckProgram *program, MsTy sig);
MS_NODISCARD bool ms_check_closeable(MsCheckProgram *program, MsTy ty);
MS_NODISCARD bool ms_check_drops(MsCheckProgram *program, MsTy ty);
MS_NODISCARD bool ms_check_decided_by_method(MsCheckProgram *program, MsTy ty, MsProperty property);
MS_NODISCARD bool ms_check_holds_resource(MsCheckProgram *program, MsTy ty);
MS_NODISCARD bool ms_check_owned_array(const MsCheckProgram *program, MsTy ty);
const MsDef *ms_check_def_of(const MsCheckProgram *program, MsTy ty);
MsTy ms_check_part_type(MsCheckProgram *program, MsTy ty, const MsDef *def, MsTy field);

typedef enum MsDataReason {
  MS_DATA_RESOURCE, MS_DATA_FUNCTION, MS_DATA_INTERFACE, MS_DATA_HANDLE,
  MS_DATA_UNBOUNDED, MS_DATA_COLLECTION, MS_DATA_NEVER, MS_DATA_OPAQUE
} MsDataReason;

MS_NODISCARD bool ms_check_data_blocker(MsCheckProgram *program, MsTy ty, MsStrBuild *path, MsDataReason *reason, MsTy *part);
void ms_check_data_message(const MsCheckProgram *program, MsTy ty, MsDataReason reason, MsTy part, MsSpan path, MsStrBuild *out);
bool ms_check_def_opaque(const MsCheckProgram *program, const MsDef *def);
bool ms_check_look_record(const MsCheckProgram *program, MsTy ty);
bool ms_check_can_borrow_fn(MsCheckProgram *program, MsTy ty);

#endif
