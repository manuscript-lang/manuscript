/* compiler/check/mod_cache.h: per-module `.msmod` frontend fact cache with early cutoff.
 *
 * Caches the post-body-check, pre-ownership facts of each user module (`MsFacts` body columns, calls,
 * conversions, inferred constant types, body bindings, body type_refs, pending bounds, and body
 * diagnostics) keyed by `compiler_id`, the module's own source, the public API hash of every module it imports
 * directly or through another (exported symbols, every type and constant, with signatures, defaults and constants, excluding
 * bodies), and a hash of the `impl`s and registered methods of all modules, which every module sees. A private
 * function or constant added anywhere changes no other module's key.
 *
 * Global passes after the body walk (`ms_check_restore_reached`, `ms_check_flush_pending_bounds`,
 * finiteness, fallthrough, diagnostic ordering, and `ms_own_check`) always run globally on the hydrated
 * program, keeping cross-module ownership and lazy-stdlib soundness exact. */
#ifndef MS_COMPILER_CHECK_MOD_CACHE_H
#define MS_COMPILER_CHECK_MOD_CACHE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/cache.h"
#include "base/strbuild.h"
#include "compiler/check/program.h"

enum {
  MS_MOD_VERSION = 1,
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
  MS_MOD_NREF_DEF_OP_PARAM = 10,
  MS_MOD_REF_KIND_MASK = 0x0Fu,
  MS_MOD_REF_HAS_DECL = 0x10u,
  MS_MOD_REF_HAS_LOCAL = 0x20u,
  MS_MOD_REF_HAS_INDEX = 0x40u,
  MS_MOD_REF_HAS_OWNER = 0x80u,
  MS_MOD_CALL_CONSTRUCTOR = 0x01u,
  MS_MOD_CALL_HAS_TARGS = 0x02u,
  MS_MOD_CALL_HAS_ARGS = 0x04u,
  MS_MOD_ARG_SOURCE_MASK = 0x07u,
  MS_MOD_ARG_HAS_LABEL = 0x08u,
  MS_MOD_ARG_HAS_FLAGS = 0x10u,
  MS_MOD_ARG_LOCAL_NODE = 0x20u
};

typedef enum MsVarOrigin {
  MS_VAR_NONE = 0,
  MS_VAR_SYMBOL = 1,   /* symbol_vars[sym->var_at + var_idx] */
  MS_VAR_IFACE_OP = 2, /* def->operations[sub].variables[var_idx] */
  MS_VAR_METHOD = 3    /* methods[mod_methods[module][sub]].variables[var_idx] */
} MsVarOrigin;

typedef struct MsVarAddr {
  uint8_t origin; /* MsVarOrigin */
  uint32_t module;
  MsName name;      /* symbol name for SYMBOL / IFACE_OP */
  uint32_t sub;     /* operation index for IFACE_OP; method ordinal in module for METHOD */
  uint32_t var_idx; /* index within the variable list */
} MsVarAddr;

typedef struct MsNodeTarget {
  uint64_t key; /* ((uint64_t)module << 32) | node */
  uint8_t tag;  /* MS_MOD_NREF_IFACE_OP or MS_MOD_NREF_DEF_* */
  MsName name;  /* symbol/decl name (0 for METHOD_PARAM) */
  uint32_t a;   /* op index / method ordinal / param index / field index / case index */
  uint32_t b;   /* param index / field index for 2-index kinds */
} MsNodeTarget;

typedef struct MsModIndex {
  uint32_t module_count;
  uint32_t method_count;
  MsScope mod_by_id;            /* owned: MsName (module.id) -> module index */
  uint32_t *method_ordinal;     /* [method_count]: ordinal within entry->module */
  uint32_t *mod_method_offsets; /* [module_count + 1]: CSR offsets into mod_methods */
  uint32_t *mod_methods;        /* [method_count]: global index in program->methods */
  MsVarAddr *var_addrs;         /* [var_addr_len]: indexed by MsTy */
  size_t var_addr_len;
  MsNodeTarget *node_targets; /* sorted by `key`: foreign interface ops & default expressions */
  size_t node_target_len;
  MsName fn_name;
  MsTy invalid_ty;
  MsTy primitives[MS_BUILTIN_COUNT];
} MsModIndex;

typedef struct MsModCache {
  MsCache *store;
  MsModIndex index;
  uint8_t (*keys)[MS_CACHE_KEY_LEN];
  bool *eligible;
  uint32_t user_modules;
  bool active;
  uint32_t hits;
  uint32_t misses;
} MsModCache;

/* Builds canonical indices and per-module `.msmod` keys after Phase 1 declarations/signatures finish. */
void ms_mod_cache_begin(MsModCache *mc, MsCheckProgram *program, MsCache *store, bool disabled);

/* Looks up and hydrates `.msmod` for `module` in `MS_CACHE_ON` mode. True when `ms_check_bodies` can be skipped. */
MS_NODISCARD bool ms_mod_cache_try_load(MsModCache *mc, MsCheckProgram *program, uint32_t module);

/* Encodes post-body-check facts of `module`, verifies byte-identity in `MS_CACHE_VERIFY`, and stores in `.ms-cache`. */
void ms_mod_cache_save(MsModCache *mc, MsCheckProgram *program, uint32_t module, size_t bindings_from,
                       size_t type_refs_from, size_t pending_bounds_from, size_t diags_from, size_t ownership_from);

/* Releases temporary tables, prunes cache when misses were written, and reports `mod cache` when timing is enabled. */
void ms_mod_cache_end(MsModCache *mc);

/* Resolves a module id string (`file` or `@std/...`) to its index in `program` in O(1), or false. */
MS_NODISCARD bool ms_mod_find_by_id(const MsModIndex *index, const MsCheckProgram *program, MsSpan id_span,
                                    uint32_t *out_module);

/* Finds a foreign interface op or default-expression target for `(module, node)` in O(log K), or NULL. */
const MsNodeTarget *ms_mod_find_node_target(const MsModIndex *index, uint32_t module, uint32_t node,
                                            bool allow_default);

/* Encodes/decodes one module's post-body-check `.msmod` payload (mod_encode.c / mod_decode.c). */
MS_NODISCARD bool ms_mod_encode(const MsModIndex *index, const MsCheckProgram *program, uint32_t module,
                                size_t bindings_from, size_t type_refs_from, size_t pending_bounds_from,
                                size_t diags_from, size_t ownership_from, MsStrBuild *out);
MS_NODISCARD bool ms_mod_decode(const MsModIndex *index, MsCheckProgram *program, uint32_t module, MsSpan bytes);

#endif
