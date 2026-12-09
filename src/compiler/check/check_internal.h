/* compiler/check/check_internal.h: package-internal declarations for checker passes. */
#ifndef MS_COMPILER_CHECK_CHECK_INTERNAL_H
#define MS_COMPILER_CHECK_CHECK_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "compiler/check/properties.h"
#include "compiler/check/program.h"
#include "base/map.h"
#include "compiler/check/effects_reach.h"
#include "base/arena.h"
#include "compiler/check/facts.h"
#include "base/string.h"
#include "compiler/syntax/ast.h"
#include "base/cache.h"
#include "base/strbuild.h"
#include "base/sha256.h"
#include "base/safe.h"
#include "compiler/check/scope_walk.h"
#include "base/intern.h"
#include "compiler/check/methods.h"

MsTy ms_ty_function(MsTyTable *table, MsNames *names, const MsTyParam *params, uint32_t param_count, MsTy result,
                    bool result_ref);

static inline size_t ms_method_key_lower_bound(const MsMethodKeyList *keys, uint64_t key) {
  size_t low = 0, high = keys->len;
  while (low < high) {
    const size_t mid = low + (high - low) / 2;
    if (keys->ptr[mid].key < key) low = mid + 1;
    else high = mid;
  }
  return low;
}

/* ---- implements.c ---- */
MS_NODISCARD bool ms_check_bounds_hold_with(MsCheckProgram *program, MsTy variable, MsTy arg, const MsTy *vars,
                                            const MsTy *args, size_t count, const char *alternative, MsString *why);
void ms_check_unsatisfied_message(MsCheckProgram *program, MsTy ty, MsTy bound, const char *alternative, MsStrBuild *out);

/* ---- declare.c ---- */
void ms_check_constants(MsCheckProgram *program, uint32_t module);
void ms_check_exports(MsCheckProgram *program, uint32_t module);
const char *ms_symbol_description(uint32_t module, const MsSymbol *symbol);

/* ---- effects.c ---- */
typedef void (*MsTargetFn)(void *ctx, uint32_t module, uint32_t node);
void ms_check_method_targets(const MsCheckProgram *program, MsTy ty, MsName name, MsTargetFn visit, void *ctx);
/* ---- methods.c: the method index by name and receiver head ---- */
/* A receiver's head for method dispatch: its declaration for a nominal type, else its kind and builtin; a type
 * variable is MS_METHOD_HEAD_ANY, the head of a method any receiver reaches. */
enum { MS_METHOD_HEAD_ANY = 0 };
uint32_t ms_check_method_head(const MsCheckProgram *program, MsTy ty);
/* Visits the declared methods named `name` whose receiver has `head`, and with `any_head` those on any receiver,
 * in declaration order. */
void ms_check_head_methods(const MsCheckProgram *program, MsName name, uint32_t head, bool any_head, MsTargetFn visit, void *ctx);
void ms_check_view_targets(const MsCheckProgram *program, const MsConversion *conversion, MsTargetFn visit, void *ctx);
void ms_check_instantiation_targets(const MsCheckProgram *program, const MsCall *call, MsTargetFn visit, void *ctx);

/* ---- resolve.c ---- */
MS_LIST_DEFINE(MsNameList, ms_name_list, MsName)

typedef struct Resolver {
  MsCheckProgram *program;
  uint32_t module;
  bool report, allow_type_set, allow_c_array;
  MsNameList names;
  MsTyList types;
  MsTy self;
} Resolver;

void resolver_init(Resolver *resolver, MsCheckProgram *program, uint32_t module);
void resolver_free(Resolver *resolver);
void resolver_enter_symbol(Resolver *resolver, const MsSymbol *symbol);
MsTy resolver_type(Resolver *resolver, const MsTypeRef *type);
MsTy resolver_bound(Resolver *resolver, const MsTypeRef *bound);
void resolver_params(Resolver *resolver, MsParams params, MsTyParamList *out);
MsTy resolver_function(Resolver *resolver, MsParams params, const MsTypeRef *result);
MsSymbolId resolver_prelude_symbol(const MsCheckProgram *program, MsName name);
MsTy resolver_apply(MsCheckProgram *program, MsTy base, const MsTy *args, size_t count);
void ms_check_flush_pending_bounds(MsCheckProgram *program);

/* ---- check.c ---- */
void ms_facts_init(MsFacts *facts, MsArena *arena, uint32_t module, uint32_t node_count);
void ms_facts_add_call(MsFacts *facts, const MsCall *call);
void ms_facts_add_conversion(MsFacts *facts, const MsConversion *conversion);
void ms_facts_finish(MsFacts *facts);
const MsModule *ms_check_clone_for_deferral(MsCheckProgram *program, const MsModule *tree);
void ms_check_lazy_std_free(MsCheckProgram *program);

/* ---- scope_walk.c ---- */
void ms_check_fallthrough(MsCheckProgram *program, uint32_t module, const MsDecl *decl);
void ms_check_mutation(MsCheckProgram *program, uint32_t module, MsSpan source);
void ms_check_returns(MsCheckProgram *program, uint32_t module);
void ms_check_shadowing(MsCheckProgram *program, uint32_t module);

/* ---- mod_cache.c / mod_codec.c ---- */
enum {
  MS_MOD_VERSION = 2,
  MS_MOD_TY_NONE = 0,
  MS_MOD_TY_INVALID = 1,
  MS_MOD_TY_PRIMITIVE = 2,
  MS_MOD_TY_VARIABLE = 3,
  MS_MOD_TY_NOMINAL = 4,
  MS_MOD_TY_STRUCTURAL = 5,
  MS_MOD_TY_FUNCTION = 6,
  MS_MOD_NREF_NONE = 0,
  MS_MOD_NREF_LOCAL_NODE = 1,
  MS_MOD_NREF_MODULE_ONLY = 2,
  MS_MOD_NREF_SYMBOL = 3,
  MS_MOD_NREF_METHOD = 4,
  MS_MOD_NREF_IFACE_OP = 5,
  MS_MOD_NREF_DEF_FN_PARAM = 6,
  MS_MOD_NREF_DEF_METHOD_PARAM = 7,
  MS_MOD_NREF_DEF_TYPE_FIELD = 8,
  MS_MOD_NREF_DEF_CASE_FIELD = 9,
  MS_MOD_NREF_DEF_OP_PARAM = 10
};

typedef enum MsVarOrigin {
  MS_VAR_NONE = 0,
  MS_VAR_SYMBOL = 1,
  MS_VAR_IFACE_OP = 2,
  MS_VAR_METHOD = 3
} MsVarOrigin;

typedef struct MsVarAddr {
  uint8_t origin;
  uint32_t module;
  MsName name;
  uint32_t sub, var_idx;
} MsVarAddr;

typedef struct MsNodeTarget {
  uint64_t key;
  uint8_t tag;
  MsName name;
  uint32_t a, b;
} MsNodeTarget;

typedef struct MsModIndex {
  uint32_t module_count, method_count;
  MsScope mod_by_id;
  uint32_t *method_ordinal, *mod_method_offsets, *mod_methods;
  MsVarAddr *var_addrs;
  size_t var_addr_len;
  MsNodeTarget *node_targets;
  size_t node_target_len;
  MsName fn_name;
  MsTy invalid_ty, primitives[MS_BUILTIN_COUNT];
} MsModIndex;

typedef struct MsModCache {
  MsCache *store;
  MsModIndex index;
  uint8_t (*keys)[MS_CACHE_KEY_LEN];
  bool *eligible;
  uint32_t user_modules, hits, misses;
  bool active;
} MsModCache;

void ms_mod_cache_begin(MsModCache *mc, MsCheckProgram *program, MsCache *store, bool disabled);
MS_NODISCARD bool ms_mod_cache_try_load(MsModCache *mc, MsCheckProgram *program, uint32_t module);
void ms_mod_cache_save(MsModCache *mc, MsCheckProgram *program, uint32_t module, size_t bindings_from,
                       size_t type_refs_from, size_t pending_bounds_from, size_t diags_from, size_t ownership_from);
void ms_mod_cache_end(MsModCache *mc, bool defer_prune, MsStrBuild *keep_keys_out, bool *any_stored_out);
MS_NODISCARD bool ms_mod_find_by_id(const MsModIndex *index, const MsCheckProgram *program, MsSpan id_span, uint32_t *out_module);
const MsNodeTarget *ms_mod_find_node_target(const MsModIndex *index, uint32_t module, uint32_t node, bool allow_default);
MS_NODISCARD bool ms_mod_encode(const MsModIndex *index, const MsCheckProgram *program, uint32_t module,
                                size_t bindings_from, size_t type_refs_from, size_t pending_bounds_from,
                                size_t diags_from, size_t ownership_from, MsStrBuild *out);
MS_NODISCARD bool ms_mod_decode(const MsModIndex *index, MsCheckProgram *program, uint32_t module, MsSpan bytes);

/* ---- imports.c ---- */
bool ms_std_exporter(MsCheckProgram *program, MsSpan name, bool types_only, MsStrBuild *out);

/* ---- diagnose.c ---- */
bool ms_suggest_closest(MsSpan name, const MsSpanList *candidates, MsSpan *best);
bool ms_suggest_did_you_mean(MsStrBuild *out, MsSpan name, const MsSpanList *candidates);
void ms_suggest_list(MsStrBuild *out, const MsSpanList *names, size_t limit);

#endif
