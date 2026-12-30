/* compiler/check/types.h: interned checked types and nominal definitions. */
#ifndef MS_COMPILER_CHECK_TYPES_H
#define MS_COMPILER_CHECK_TYPES_H

#include <stdatomic.h>

#include "base/arena.h"
#include "base/intern.h"
#include "base/list.h"
#include "base/safe.h"
#include "base/strbuild.h"

typedef uint32_t MsTy;
#define MS_TY_NONE ((MsTy)0)

typedef enum MsTyKind {
  MS_TY_PRIMITIVE, MS_TY_INVALID, MS_TY_VARIABLE, MS_TY_TYPE,
  MS_TY_ALTERNATIVE, MS_TY_CONTRACT, MS_TY_FUNCTION, MS_TY_NATIVE
} MsTyKind;
const char *ms_ty_kind_name(MsTyKind kind);

typedef enum MsBuiltin {
  MS_BUILTIN_NONE = 0,
#define MS_BUILTIN(id, origin, module, text) MS_BUILTIN_##id,
#include "compiler/check/builtins.def"
#undef MS_BUILTIN
  MS_BUILTIN_COUNT
} MsBuiltin;

const char *ms_builtin_name(MsBuiltin builtin);
MsBuiltin ms_builtin_primitive(MsSpan name);
MsBuiltin ms_builtin_marker(MsSpan name);
MsBuiltin ms_builtin_from_id(MsSpan id);
MsBuiltin ms_builtin_source(MsSpan module, MsSpan name);
bool ms_builtin_is_int(MsBuiltin builtin);
bool ms_builtin_is_float(MsBuiltin builtin);
static inline bool ms_builtin_is_meta_comptime(MsBuiltin b) {
  return b == MS_BUILTIN_TypeInfo || b == MS_BUILTIN_TypeArg || b == MS_BUILTIN_IntInfo || b == MS_BUILTIN_FloatInfo ||
         b == MS_BUILTIN_RecordInfo || b == MS_BUILTIN_Field || b == MS_BUILTIN_Fields || b == MS_BUILTIN_EnumInfo ||
         b == MS_BUILTIN_Case || b == MS_BUILTIN_Cases;
}
static inline bool ms_builtin_is_meta_partial(MsBuiltin b) {
  return b == MS_BUILTIN_Partial || b == MS_BUILTIN_CasePartial;
}

enum { MS_PARAM_VAR = 1, MS_PARAM_MOVE = 2, MS_PARAM_POSITIONAL = 4, MS_PARAM_LIFTED = 8, MS_PARAM_HOLD = 16 };
typedef struct MsTyParam { MsName name; MsTy ty; uint8_t flags; } MsTyParam;
MS_LIST_DEFINE(MsTyList, ms_ty_list, MsTy)
MS_LIST_DEFINE(MsTyParamList, ms_ty_param_list, MsTyParam)
MS_LIST_DEFINE(MsWordList, ms_word_list, uint32_t)

typedef struct MsTyDesc {
  MsName name, id; MsTyKind kind; MsBuiltin builtin; uint32_t def;
  const MsTy *args; uint32_t arg_count;
  const MsTyParam *params; uint32_t param_count;
  MsTy result; bool result_ref;
} MsTyDesc;

typedef struct MsTyRow {
  MsName name, id; uint8_t kind, builtin;
  bool open, has_invalid, result_ref;
  uint32_t def, args_at, arg_count, params_at, param_count;
  MsTy result;
} MsTyRow;
MS_LIST_DEFINE(MsTyRowList, ms_ty_row_list, MsTyRow)

typedef struct MsTyVariable { MsTyList bounds; MsTy default_ty, meta_owner; uint32_t module, offset; } MsTyVariable;
MS_LIST_DEFINE(MsTyVariableList, ms_ty_variable_list, MsTyVariable)

typedef struct MsTyTable {
  MsNames keys; MsTyRowList rows; MsTyList args_pool; MsTyParamList params_pool;
  MsTyVariableList variables; MsWordList key_words; MsTyList scratch; MsTyParamList param_scratch;
} MsTyTable;

void ms_tys_init(MsTyTable *table);
void ms_tys_free(MsTyTable *table);
MsTy ms_ty_intern(MsTyTable *table, const MsTyDesc *desc);
MsTy ms_ty_shape(MsTyTable *table, MsTy ty);
MsTy ms_ty_variable_new(MsTyTable *table, MsName name, MsName id);

static inline const MsTyRow *ms_ty_row(const MsTyTable *t, MsTy ty) { return &t->rows.ptr[ty < t->rows.len ? ty : 0]; }
static inline MsTyKind ms_ty_kind(const MsTyTable *t, MsTy ty) { return (MsTyKind)ms_ty_row(t, ty)->kind; }
static inline MsBuiltin ms_ty_builtin(const MsTyTable *t, MsTy ty) { return (MsBuiltin)ms_ty_row(t, ty)->builtin; }
static inline bool ms_ty_is(const MsTyTable *t, MsTy ty, MsBuiltin b) { return ms_ty_row(t, ty)->builtin == (uint8_t)b; }
static inline bool ms_ty_is_invalid(const MsTyTable *t, MsTy ty) { return ms_ty_kind(t, ty) == MS_TY_INVALID; }
static inline bool ms_ty_has_invalid(const MsTyTable *t, MsTy ty) { return ms_ty_row(t, ty)->has_invalid; }
static inline bool ms_ty_has_variable(const MsTyTable *t, MsTy ty) { return ms_ty_row(t, ty)->open; }
static inline size_t ms_ty_arg_count(const MsTyTable *t, MsTy ty) { return ms_ty_row(t, ty)->arg_count; }
static inline const MsTy *ms_ty_args(const MsTyTable *t, MsTy ty) { return t->args_pool.ptr + ms_ty_row(t, ty)->args_at; }
static inline size_t ms_ty_param_count(const MsTyTable *t, MsTy ty) { return ms_ty_row(t, ty)->param_count; }
static inline const MsTyParam *ms_ty_params(const MsTyTable *t, MsTy ty) { return t->params_pool.ptr + ms_ty_row(t, ty)->params_at; }
static inline MsTy ms_ty_result(const MsTyTable *t, MsTy ty) { return ms_ty_row(t, ty)->result; }
static inline bool ms_ty_result_ref(const MsTyTable *t, MsTy ty) { return ms_ty_row(t, ty)->result_ref; }

bool ms_ty_is_plain_scalar(const MsTyTable *table, MsTy ty);
uint8_t ms_ty_param_flags(const MsTyTable *table, uint8_t flags, MsTy ty);
void ms_ty_show_param_mode(MsStrBuild *out, const MsTyTable *table, uint8_t flags, MsTy ty);
bool ms_ty_param_borrows(const MsTyTable *table, uint8_t flags, MsTy ty);
MsTy ms_ty_ref(MsTyTable *table, MsNames *names, MsTy of);

static inline bool ms_ty_ref_is_itself(const MsTyTable *t, MsTy ty) {
  if (ty == MS_TY_NONE) return true;
  const MsTyRow *of = ms_ty_row(t, ty);
  return of->builtin == (uint8_t)MS_BUILTIN_Ref || of->builtin == (uint8_t)MS_BUILTIN_String ||
         of->builtin == (uint8_t)MS_BUILTIN_Bytes || of->kind == (uint8_t)MS_TY_CONTRACT || of->kind == (uint8_t)MS_TY_INVALID;
}
static inline MsTy ms_ty_unref(const MsTyTable *t, MsTy ty) {
  return ty != MS_TY_NONE && ms_ty_is(t, ty, MS_BUILTIN_Ref) && ms_ty_arg_count(t, ty) == 1 ? ms_ty_args(t, ty)[0] : ty;
}
static inline bool ms_ty_array(const MsTyTable *t, MsTy ty, uint32_t *len, MsTy *elem) {
  if (!ms_ty_is(t, ty, MS_BUILTIN_Array) || ms_ty_arg_count(t, ty) != 2) return false;
  const MsTy *a = ms_ty_args(t, ty);
  if (elem != NULL) *elem = a[0];
  if (len != NULL) *len = ms_ty_row(t, a[1])->kind == MS_TY_PRIMITIVE ? ms_ty_row(t, a[1])->def : 0;
  return true;
}
static inline MsTy ms_ty_unwrap_nullable(const MsTyTable *t, MsTy ty) {
  return ms_ty_is(t, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(t, ty) == 1 ? ms_ty_args(t, ty)[0] : MS_TY_NONE;
}
static inline MsTy ms_ty_unwrap_result(const MsTyTable *t, MsTy ty) {
  return ms_ty_is(t, ty, MS_BUILTIN_Result) && ms_ty_arg_count(t, ty) == 1 ? ms_ty_args(t, ty)[0] : MS_TY_NONE;
}

MsTyVariable *ms_ty_variable(MsTyTable *table, MsTy ty);
void ms_ty_show(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy ty);
void ms_ty_show_canonical(MsStrBuild *out, const MsNames *names, const MsTyTable *table, MsTy ty);
MsTy ms_ty_subst(MsTyTable *table, MsTy ty, const MsTy *vars, const MsTy *args, size_t count);
MsTy ms_ty_replace(MsTyTable *table, MsTy ty, MsTy from, MsTy to);
bool ms_ty_mentions(const MsTyTable *table, MsTy ty, MsTy target);
bool ms_ty_holds_kind(const MsTyTable *table, MsTy ty, MsTyKind kind);

typedef struct MsTyCase { MsName name; MsTyParamList fields; } MsTyCase;
MS_LIST_DEFINE(MsTyCaseList, ms_ty_case_list, MsTyCase)
typedef struct MsDeclRef { uint32_t file, node; } MsDeclRef;
typedef struct MsOperation { MsName name; MsTy ty; MsDeclRef decl; MsTyList variables; } MsOperation;
MS_LIST_DEFINE(MsOperationList, ms_operation_list, MsOperation)
typedef struct MsDef {
  MsTyKind kind; _Atomic uint8_t look_record_cache; uint32_t symbol;
  MsTyList variables; MsTyParamList fields; MsTyCaseList cases; MsOperationList operations;
} MsDef;
typedef struct MsDefs { MsArena arena; MsDef **by_index; size_t count, capacity; } MsDefs;

void ms_defs_init(MsDefs *defs);
void ms_defs_free(MsDefs *defs);
uint32_t ms_defs_add(MsDefs *defs, MsTyKind kind, uint32_t symbol);
MsDef *ms_defs_get(const MsDefs *defs, uint32_t index);
MS_NODISCARD MS_NONNULL bool ms_def_find_case(const MsDef *def, MsName name, size_t *index);

#endif
