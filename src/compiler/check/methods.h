/* compiler/check/methods.h: method table, interface conformance, and compiler hook names. */
#ifndef MS_COMPILER_CHECK_METHODS_H
#define MS_COMPILER_CHECK_METHODS_H

#include "base/strbuild.h"
#include "compiler/check/types.h"
#include "compiler/syntax/ast.h"

typedef struct MsCheckProgram MsCheckProgram;

typedef struct MsMethodEntry {
  MsName name; MsTy receiver, ty; MsTyList variables;
  uint32_t shared, module; const MsMethod *source; uint32_t default_iface;
} MsMethodEntry;
MS_LIST_DEFINE(MsMethodList, ms_method_list, MsMethodEntry)

typedef struct MsMethodKey { uint64_t key; uint32_t entry; } MsMethodKey;
MS_LIST_DEFINE(MsMethodKeyList, ms_method_key_list, MsMethodKey)

typedef struct MsMethodIndex {
  MsMethodKeyList by_name; uint32_t **by_decl; size_t decl_modules;
  MsMethodKeyList by_head; size_t indexed;
} MsMethodIndex;

enum { MS_METHOD_HEAD_ANY = 0 };
uint32_t ms_check_method_head(const MsCheckProgram *program, MsTy ty);
typedef void (*MsMethodFn)(void *ctx, const MsMethodEntry *entry);
void ms_check_head_methods(const MsCheckProgram *program, MsName name, uint32_t head, bool any_head, MsMethodFn visit, void *ctx);

typedef struct MsMethodMatch {
  MsTy ty, contract; const MsMethodEntry *entry; const MsOperation *operation; bool native;
} MsMethodMatch;
MS_LIST_DEFINE(MsMethodMatchList, ms_method_match_list, MsMethodMatch)

void ms_check_methods(MsCheckProgram *program, uint32_t module);
void ms_methods_free(MsMethodList *methods);
const MsMethodEntry *ms_check_method_at(const MsCheckProgram *program, uint32_t module, uint32_t node);
void ms_check_find_source_method(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out);
void ms_check_find_method(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out);
MS_NODISCARD bool ms_check_infer_default_args(MsCheckProgram *program, const MsMethodEntry *entry, MsTy receiver, MsTy *bound);
MS_NODISCARD bool ms_check_bounds_satisfied(MsCheckProgram *program, const MsTy *variables, size_t count, const MsTy *bound);
void ms_check_find_native(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out);
bool ms_check_standard_operation(MsCheckProgram *program, MsName name, MsTy receiver);
void ms_check_native_names(MsCheckProgram *program, MsTy receiver, MsSpanList *out);

MS_NODISCARD bool ms_check_unify_ext(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count, MsTy *bound, bool tolerant);
static inline MS_NODISCARD bool ms_check_unify(const MsTyTable *t, MsTy p, MsTy a, const MsTy *v, size_t n, MsTy *b) {
  return ms_check_unify_ext(t, p, a, v, n, b, false);
}
bool ms_check_contract_only_reads(MsCheckProgram *program, MsTy contract);
MS_NODISCARD bool ms_check_unify_receiver(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count, MsTy *bound);
MS_NODISCARD bool ms_check_implements(MsCheckProgram *program, MsTy receiver, MsTy contract);
MS_NODISCARD bool ms_check_shape_gap(MsCheckProgram *program, MsTy receiver, MsTy contract, MsStrBuild *why);
MS_NODISCARD bool ms_check_shape_optional(MsCheckProgram *program, MsTy receiver, MsTy contract);
const MsOperation *ms_check_find_operation(const MsCheckProgram *program, MsTy contract, MsName name);
const MsMethod *ms_check_operation_declaration(const MsCheckProgram *program, MsTy contract, const MsOperation *operation);
MsTy ms_check_operation_type(MsCheckProgram *program, MsTy contract, const MsOperation *operation, MsTy implementor);

typedef struct MsConversion MsConversion;
typedef struct MsCall MsCall;
typedef void (*MsTargetFn)(void *ctx, uint32_t module, uint32_t node);
void ms_check_method_targets(const MsCheckProgram *program, MsTy ty, MsName name, MsTargetFn visit, void *ctx);
bool ms_check_structural_method_targets(const MsCheckProgram *program, MsTy ty, MsName name, MsTargetFn visit, void *ctx);
void ms_check_cleanup_targets(const MsCheckProgram *program, MsTy ty, MsTargetFn visit, void *ctx);
void ms_check_iter_targets(const MsCheckProgram *program, MsTy ty, MsTargetFn visit, void *ctx, MsTargetFn cleanup_visit, void *cleanup_ctx);
void ms_check_view_targets(const MsCheckProgram *program, const MsConversion *conversion, MsTargetFn visit, void *ctx);
void ms_check_instantiation_targets(const MsCheckProgram *program, const MsCall *call, MsTargetFn visit, void *ctx);

const char *ms_simd_binary_method(MsBinaryOp op);
const char *ms_simd_unary_method(MsUnaryOp op);

#define MS_HOOK_METHODS(X) \
  X(CLOSE, "close") X(DROP, "drop") X(CLONE, "clone") X(EQUALS, "equals") X(HASH, "hash") X(COMPARE, "compare") \
  X(TO_STRING, "to_string") X(TO_JSON, "to_json") X(ENTRIES, "entries") X(VALUES, "values") X(NEXT, "next") \
  X(AT, "at") X(SET, "set") X(SLOT, "slot") X(ITERATE, "iterate") \
  X(ADD, "add") X(SUBTRACT, "subtract") X(MULTIPLY, "multiply") X(DIVIDE, "divide") X(REMAINDER, "remainder") \
  X(QUOTIENT, "quotient") X(MODULO, "modulo") X(EQUAL, "equal") X(NEGATE, "negate") \
  X(BEFORE_ALL, "before_all") X(BEFORE_EACH, "before_each") X(AFTER_EACH, "after_each") X(AFTER_ALL, "after_all")

typedef enum MsHook {
#define MS_HOOK_ENUM(id, text) MS_HOOK_##id,
  MS_HOOK_METHODS(MS_HOOK_ENUM)
#undef MS_HOOK_ENUM
  MS_HOOK_COUNT
} MsHook;

static inline const char *ms_hook_name(MsHook hook) {
  static const char *const names[MS_HOOK_COUNT] = {
#define MS_HOOK_TEXT(id, text) text,
      MS_HOOK_METHODS(MS_HOOK_TEXT)
#undef MS_HOOK_TEXT
  };
  return names[hook];
}

#define MS_ROOT_FUNCTIONS(X) \
  X("msstd_status_error") X("status_error_text") X("run_fixture_file") X("run_plain_file") X("run_test_files") \
  X("run_bench_block") X("run_bench_fixture") X("map_entry_ptr")

#endif
