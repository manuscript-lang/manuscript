/* compiler/check/facts.h: per-module checker and ownership facts consumed by lowering. */
#ifndef MS_COMPILER_CHECK_FACTS_H
#define MS_COMPILER_CHECK_FACTS_H

#include "base/intern.h"
#include "base/safe.h"
#include "compiler/check/types.h"

typedef uint32_t MsNode;
typedef struct MsNodeRef { uint32_t module; MsNode node; } MsNodeRef;

typedef enum MsRefKind {
  MS_REF_NONE, MS_REF_LOCAL, MS_REF_PARAM, MS_REF_FUNCTION, MS_REF_METHOD, MS_REF_CONSTANT,
  MS_REF_TYPE, MS_REF_CASE, MS_REF_FIELD, MS_REF_OPERATION, MS_REF_NATIVE, MS_REF_MODULE
} MsRefKind;

typedef struct MsRef { MsRefKind kind; MsNodeRef decl; uint32_t local, index; MsTy owner; } MsRef;

static inline bool ms_ref_is_namespace_target(const MsRef *ref) {
  return ref != NULL && (ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_CONSTANT ||
                         ref->kind == MS_REF_TYPE || (ref->kind == MS_REF_NATIVE && ref->owner == MS_TY_NONE));
}

typedef enum MsArgSource { MS_ARG_WRITTEN, MS_ARG_DEFAULT, MS_ARG_OMITTED, MS_ARG_MISSING_VALUE } MsArgSource;
typedef struct MsCallArg { MsArgSource source; MsNodeRef node; MsName label; uint8_t flags; } MsCallArg;
typedef struct MsCall {
  MsNode node; MsRef callee; MsTy callee_ty;
  const MsTy *type_args; uint32_t type_arg_count;
  const MsCallArg *args; uint32_t arg_count;
  bool constructor;
} MsCall;

typedef enum MsConversionKind {
  MS_CONV_INTERFACE_VIEW, MS_CONV_OPTIONAL_WRAP, MS_CONV_FUNCTION_VALUE, MS_CONV_NARROW,
  MS_CONV_UINT_INDEX, MS_CONV_DEREF, MS_CONV_REF, MS_CONV_SHARED_BORROW
} MsConversionKind;
typedef struct MsConversion { MsNode node; MsConversionKind kind; MsTy from, to; } MsConversion;

typedef enum MsUse { MS_USE_NONE, MS_USE_BORROW, MS_USE_MOVE, MS_USE_CLONE } MsUse;

typedef enum MsCloserFlags {
  MS_CLOSER_CONSUMES = 2, MS_CLOSER_WRITES_BACK = 4, MS_CLOSER_MOVED = 16, MS_CLOSER_PARTIAL = 32,
  MS_CLOSER_GENERIC = 64, MS_CLOSER_PARTS = 128, MS_CLOSER_TAKEN = 256, MS_CLOSER_DROP = 1024,
  MS_CLOSER_MUTATED = 2048, MS_CLOSER_VAR = 8192, MS_CLOSER_FIELDS = 16384
} MsCloserFlags;

typedef struct MsCloser { MsNode node; MsRefKind ref_kind; uint32_t local; MsNodeRef method; uint16_t flags; } MsCloser;

MS_LIST_DEFINE(MsCallList, ms_call_list, MsCall)
MS_LIST_DEFINE(MsConversionList, ms_conversion_list, MsConversion)
MS_LIST_DEFINE(MsCloserList, ms_closer_list, MsCloser)

typedef struct MsFacts {
  uint32_t module, node_count;
  MsTy *types;
  MsRef *refs;
  uint8_t *uses, *last;
  MsCallList calls;
  uint32_t *call_at;
  size_t calls_indexed;
  MsConversionList conversions;
  uint64_t *conversion_bits;
  size_t conversions_indexed;
  MsCloserList closers;
  uint64_t *result_borrows;
  uint32_t *local_counts;
} MsFacts;

static inline MsTy ms_facts_type(const MsFacts *f, MsNode n) { return n < f->node_count ? f->types[n] : MS_TY_NONE; }
static inline const MsRef *ms_facts_ref(const MsFacts *f, MsNode n) { return n < f->node_count ? &f->refs[n] : NULL; }
static inline MsUse ms_facts_use(const MsFacts *f, MsNode n) { return n < f->node_count ? (MsUse)f->uses[n] : MS_USE_NONE; }

const MsCall *ms_facts_call(const MsFacts *facts, MsNode node);
const MsConversion *ms_facts_conversion(const MsFacts *facts, MsNode node);
const MsConversion *ms_facts_conversion_of(const MsFacts *facts, MsNode node, MsConversionKind kind);
const MsCloser *ms_facts_closer(const MsFacts *facts, MsNode node);

void ms_facts_init(MsFacts *facts, MsArena *arena, uint32_t module, uint32_t node_count);
void ms_facts_add_call(MsFacts *facts, const MsCall *call);
void ms_facts_add_conversion(MsFacts *facts, const MsConversion *conversion);
void ms_facts_finish(MsFacts *facts);
void ms_facts_index_calls(MsFacts *facts);
void ms_facts_index_conversions(MsFacts *facts);

#endif
