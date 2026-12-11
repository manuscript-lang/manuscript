/* compiler/modcache/modcache_internal.h: the module-cache index and codec entry points shared by mod_cache.c and mod_codec.c. */
#ifndef MS_COMPILER_MODCACHE_MODCACHE_INTERNAL_H
#define MS_COMPILER_MODCACHE_MODCACHE_INTERNAL_H

#include "base/cache.h"
#include "base/map.h"
#include "base/sha256.h"
#include "base/strbuild.h"
#include "compiler/check/facts.h"
#include "compiler/check/methods.h"
#include "compiler/check/program.h"
#include "compiler/check/properties.h"
#include "compiler/check/scope_walk.h"
#include "compiler/syntax/ast.h"

/* ---- mod_cache.c / mod_codec.c ---- */
enum {
  MS_MOD_VERSION = 3,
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

void ms_mod_cache_begin(MsModCache *mc, MsCheckProgram *program, MsCache *store);
MS_NODISCARD bool ms_mod_cache_try_load(MsModCache *mc, MsCheckProgram *program, uint32_t module);
void ms_mod_cache_save(MsModCache *mc, MsCheckProgram *program, uint32_t module, size_t bindings_from,
                       size_t type_refs_from, size_t pending_bounds_from, size_t diags_from, size_t ownership_from);
/* Ends the run. The entries are pruned later, with the objects and link entries of the same build. */
void ms_mod_cache_end(MsModCache *mc, MsStrBuild *keep_keys_out, bool *any_stored_out);
const MsNodeTarget *ms_mod_find_node_target(const MsModIndex *index, uint32_t module, uint32_t node, bool allow_default);
MS_NODISCARD bool ms_mod_encode(const MsModIndex *index, const MsCheckProgram *program, uint32_t module,
                                size_t bindings_from, size_t type_refs_from, size_t pending_bounds_from,
                                size_t diags_from, size_t ownership_from, MsStrBuild *out);
MS_NODISCARD bool ms_mod_decode(const MsModIndex *index, MsCheckProgram *program, uint32_t module, MsSpan bytes);

#endif
