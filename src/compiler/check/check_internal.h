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

/* ---- bounds.h ---- */
/* compiler/check/bounds.h: whether a type argument meets the bounds of its type variable.
 *
 * A variable's bounds are interfaces, standard properties (Equal, Hashable, Clonable, Data), or a type set. A
 * bound may name other variables of the same list (`T: Comparable[U]`); ms_check_bounds_hold_with reads them
 * as their arguments. */


/* The same, reading the bounds with each `vars[i]` replaced by `args[i]` (`count` entries). */
MS_NODISCARD bool ms_check_bounds_hold_with(MsCheckProgram *program, MsTy variable, MsTy arg, const MsTy *vars,
                                            const MsTy *args, size_t count, const char *alternative,
                                            MsString *why);

/* Appends why `ty` does not satisfy `bound`, ending with `alternative` (what to do instead). */
void ms_check_unsatisfied_message(MsCheckProgram *program, MsTy ty, MsTy bound, const char *alternative,
                                  MsStrBuild *out);

/* ---- constants.h ---- */
/* compiler/check/constants.h: the rules for module-level constants that need no types.
 *
 * A constant takes literals, operators, collections and other constants only; anything else needs a function.
 * One diagnostic per constant (a failed part stops the walk), and a constant that reaches itself through
 * other constants is reported once. */


void ms_check_constants(MsCheckProgram *program, uint32_t module);

/* ---- effects_graph.h ---- */
/* compiler/check/effects_graph.h: the dense graph behind effect propagation, shared by effects_reach.c and
 * effects_paths.c. */


#define MS_REACH_NONE UINT32_MAX

MS_MAP_DEFINE(MsReachIndex, ms_reach_index, uint32_t, uint32_t, ms_hash_u32_key, ms_equal_u32_key)

/* A matrix of bits: one row per node, `words` 64-bit words each. Arena-owned. */
typedef struct MsBitRows {
  uint64_t *data;
  uint32_t words;
} MsBitRows;

static inline bool ms_bits_has(const MsBitRows *rows, uint32_t row, uint32_t bit) {
  return (rows->data[(size_t)row * rows->words + bit / 64] >> (bit % 64)) & 1;
}

static inline void ms_bits_set(MsBitRows *rows, uint32_t row, uint32_t bit) {
  rows->data[(size_t)row * rows->words + bit / 64] |= UINT64_C(1) << (bit % 64);
}

typedef struct MsReachGraph {
  const MsReachNode *nodes;
  uint32_t count;
  const MsSpan *names; /* the distinct declared effect names, sorted: a name's position is its bit */
  uint32_t name_count;
  uint32_t ffi_bit;    /* index of `"ffi"` in `names`, or MS_REACH_NONE when absent */
  MsReachIndex index;  /* owned: callable id -> node */
  MsBitRows declared;  /* the effects each node declares */
  MsBitRows inner;     /* the effects reaching each node from its callees */
  MsBitRows out;       /* the effects callers see */
} MsReachGraph;

/* The node a reference to `callee` names, or MS_REACH_NONE. */
static inline uint32_t ms_reach_target(const MsReachGraph *graph, MsName callee) {
  const uint32_t *found = ms_reach_index_get(&graph->index, callee);
  return found == NULL ? MS_REACH_NONE : *found;
}

/* The shortest chain of references from `start` to a node that declares effect `bit`, as node indices from
 * `start` to that node, ties broken by label; a lone `start` when none is found. Allocated in `arena`. */
uint32_t ms_reach_path(MsReachGraph *graph, uint32_t start, uint32_t bit, MsArena *arena,
                       const uint32_t **path);

/* ---- exports.h ---- */
/* compiler/check/exports.h: a public declaration may not expose a private type of its own module. */


void ms_check_exports(MsCheckProgram *program, uint32_t module);

/* ---- facts_build.h ---- */
/* compiler/check/facts_build.h: filling a module's MsFacts (facts.h) while its bodies are checked. */


/* Allocates the node columns of `facts` (all zero) from `arena` for a tree of `node_count` nodes. */
void ms_facts_init(MsFacts *facts, MsArena *arena, uint32_t module, uint32_t node_count);

/* Records one sparse fact; a later record for the same node replaces the earlier one at ms_facts_finish. */
void ms_facts_add_call(MsFacts *facts, const MsCall *call);
void ms_facts_add_conversion(MsFacts *facts, const MsConversion *conversion);

/* Sorts the sparse tables by node so the lookups can search them. */
void ms_facts_finish(MsFacts *facts);

/* ---- fallthrough.h ---- */
/* compiler/check/fallthrough.h: the reachable-fallthrough pass.
 *
 * A function whose result is not Void (or Void!) must end every path with `return`. The walk follows the
 * statement rules of the oracle: return, break and continue do not fall through; an `if` falls through when
 * either branch does; a `while true` only when its body breaks; a match when an arm does. A call statement may
 * be a call that never returns, which the pass cannot tell before call resolution, so a path through one is
 * "maybe" and is not reported. */


/* Reports `decl` when it is a function of a user module whose body can fall off its end, in the type phase. Runs
 * right after the declaration's body is checked, so the diagnostics come in the oracle's order. */
void ms_check_fallthrough(MsCheckProgram *program, uint32_t module, const MsDecl *decl);

/* Printing of a written result type (fallthrough_type.c); false when its display is not certain yet. */
bool ms_fall_type_text(const MsCheckProgram *program, uint32_t module, const MsFunc *func, const MsTypeRef *type,
                       MsStrBuild *out);

/* True for `Void` and `Void!`, which may end without a `return`. */
bool ms_fall_is_unit(const MsCheckProgram *program, const MsTypeRef *type);

/* ---- import_fix.h ---- */
/* compiler/check/import_fix.h: the edit that removes one redundant binding from an import statement.
 *
 * The edit is exact source surgery that keeps comments, neighbouring bindings and line endings; it does not
 * reformat the file. */


typedef struct MsImportFix {
  MsPos pos, end;
  MsString text; /* owned; usually empty, or the comments the removal keeps */
} MsImportFix;

/* The edit removing `tree->imports[index]` from `source`, or false when the statement cannot be edited. */
bool ms_import_fix(MsArena *arena, const MsModule *tree, uint32_t index, MsSpan source, MsImportFix *fix);

/* ---- instantiate.h ---- */
/* compiler/check/instantiate.h: the type arguments of a generic call and the callee's signature under them.
 *
 * Explicit arguments come first, then each call argument is matched against its parameter type, then the
 * expected result type fills what is still open, then defaults. Every variable must end bound and meet its
 * bounds. The caller (expression typing) checks that each argument is assignable to the instantiated
 * parameter; this module only decides the type arguments. */


typedef struct MsInstance {
  MsTy ty;         /* the callee's function type with the arguments substituted */
  MsTyList args;   /* owned: one type per variable, in declaration order */
  MsString message; /* owned: the diagnostic when instantiation failed, else empty */
  MsTyList unbound; /* owned: the variables no argument or expected type determined, when that is why it failed */
  size_t conflict;  /* the parameter whose argument disagreed with the others, or SIZE_MAX; `args` then holds the types so far */
} MsInstance;

void ms_instance_free(MsInstance *instance);

/* Instantiates `callee` (a function type) whose type variables are `variables[0..nvars)`, named `name` in
 * diagnostics. `explicit_args` are the written type arguments (none, or a prefix of the variables).
 * `arg_tys[i]` is the type of the argument for parameter i (MS_TY_NONE when unknown or erroneous, which
 * constrains nothing); `order` lists the parameters in the order their arguments are written (NULL: parameter
 * order); `expected_result` is the type the call is used as, or MS_TY_NONE. Returns false with
 * `out->message` set when no consistent instantiation exists. */
MS_NODISCARD bool ms_check_instantiate(MsCheckProgram *program, MsTy callee, const MsTy *variables, size_t nvars,
                                       MsSpan name, const MsTy *explicit_args, size_t nexplicit,
                                       const MsTy *arg_tys, size_t nargs, const size_t *order, MsTy expected_result,
                                       MsInstance *out);

/* Fills `out->message` (and `out->unbound`) with the "cannot infer type argument" diagnostic for each `bound[i]` that
 * is MS_TY_NONE. */
void ms_check_missing_message(MsCheckProgram *program, MsSpan name, const MsTy *vars, size_t count, const MsTy *bound,
                              MsInstance *out);

/* ---- lazy_std.h ---- */
/* compiler/check/lazy_std.h: bundled standard bodies checked on demand (see lazy_std.c). */


/* A copy of a parsed standard module whose functions and methods are the program's own, so deferring and restoring
 * their bodies leaves the shared tree (a parse cache's) whole for the next program. Nodes below them are shared. */
const MsModule *ms_check_clone_for_deferral(MsCheckProgram *program, const MsModule *tree);

/* Sets the bodies of the bundled standard functions and methods aside. Runs once the standard modules are loaded. */
void ms_check_defer_std_bodies(MsCheckProgram *program);

/* Gives back and checks the body of every standard function or method a checked body names, transitively. */
void ms_check_restore_reached(MsCheckProgram *program);

void ms_check_lazy_std_free(MsCheckProgram *program);

/* ---- message_fixes.h ---- */
/* compiler/check/message_fixes.h: machine-applicable fixes named by a diagnostic's own message.
 *
 * A diagnostic that ends in `; did you mean 'x'?` also carries the edit that replaces the word at its position
 * with `x`, unless a pass already attached a fix; an import diagnostic carries none. */


void ms_check_attach_message_fixes(MsCheckProgram *program);

/* ---- mod_cache.h ---- */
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

/* ---- mod_cache_hash.h ---- */
/* compiler/check/mod_cache_hash.h: streaming SHA-256 helpers and AST hashing for the `.msmod` cache keys. */



static inline void hash_u8(MsSha256 *h, uint8_t v) { ms_sha256_update(h, ms_span_of(&v, 1)); }

static inline void hash_u32(MsSha256 *h, uint32_t v) {
  const uint8_t raw[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  ms_sha256_update(h, ms_span_of(raw, 4));
}

static inline void hash_span(MsSha256 *h, MsSpan s) {
  hash_u32(h, (uint32_t)s.len);
  if (s.len > 0) ms_sha256_update(h, s);
}

static inline void hash_name(MsSha256 *h, const MsNames *names, MsName n) {
  if (n == MS_NAME_EMPTY) {
    hash_u32(h, 0);
    return;
  }
  hash_span(h, ms_names_span(names, n));
}


/* Hashes the default-value expressions of `params` (never fn bodies); `*overflow` is set when the tree is too deep. */
void ms_mod_hash_params_defaults(MsSha256 *h, const MsNames *names, MsParams params, bool *overflow);

void ms_mod_hash_type_ref_ast(MsSha256 *h, const MsNames *names, const MsTypeRef *tr, uint32_t depth, bool *overflow);
void ms_mod_hash_expr_ast(MsSha256 *h, const MsNames *names, const MsExpr *e, uint32_t depth, bool *overflow);

/* ---- mutate.h ---- */
/* compiler/check/mutate.h: the mutability pass, assignments to names that cannot be assigned.
 *
 * A syntax-only walk with lexical scopes: an assignment to a binding declared without `var` reports "cannot
 * assign immutable binding" with an edit that rewrites the declaration to `var`; an assignment to a
 * declaration of the module (a constant, function or type) reports that it is not a binding. A name found
 * nowhere is left to the name checker. */


/* Checks module `module`, whose source text is `source`, and reports through ms_check_report in the type
 * phase. */
void ms_check_mutation(MsCheckProgram *program, uint32_t module, MsSpan source);

/* ---- names_habit.h ---- */
/* compiler/check/names_habit.h: hints for names borrowed from other languages. */


/* When `name` is a known habit, appends its hint (without the leading "; ") and sets `*edit` to the spelling
 * that replaces it, or NULL. */
bool ms_name_habit(MsSpan name, MsStrBuild *hint, const char **edit);

/* ---- names_hint.h ---- */
/* compiler/check/names_hint.h: the diagnostic for a name that means nothing.
 *
 * "unknown binding NAME" followed by the hint the oracle gives: a habit from another language, a field of the
 * receiver, a standard module to import, a near spelling, or the generic declare-it advice. The diagnostic
 * carries the one edit the hint names, when it names exactly one. */


/* Reports that the name read at `pos` is unknown, in the resolution phase. */
void ms_unknown_name_report(MsCheckProgram *program, uint32_t module, MsPos pos, MsName name,
                            const MsBindingList *scope, const MsScopeSite *site);

/* ---- order.h ---- */
/* compiler/check/order.h: the order diagnostics are listed in.
 *
 * The oracle checks one declaration at a time, so its diagnostics come declaration by declaration: what precedes
 * the first declaration (imports), then each declaration's in the order found. The C checker runs whole-module
 * passes (imports, names, bodies), so the list is sorted afterwards: imports, the declaration passes, then each
 * declaration's body diagnostics, which keep the order the body walk found them in with the other passes' slipped
 * in by position, and what is found at the end of a body last. */


void ms_check_order_diagnostics(MsCheckProgram *program);

/* ---- returns.h ---- */
/* compiler/check/returns.h: the return-statement pass.
 *
 * A bare `return` ends a function whose result is Void or Void!; in any other function it is an error that
 * names the result type. Lambdas return to their own result type and are not entered. */


void ms_check_returns(MsCheckProgram *program, uint32_t module);

/* ---- shadow.h ---- */
/* compiler/check/shadow.h: a binding that hides one of an enclosing scope.
 *
 * A `:=` or `var` binding, loop variable, narrowed name, match payload or lambda parameter named like a binding
 * of an enclosing block of the same function (a parameter included) is reported: "binding x shadows an outer
 * binding of the same name". Names starting with `_` and `self` may be reused. Bindings of one scope and the
 * parameters among themselves are not compared. */


void ms_check_shadowing(MsCheckProgram *program, uint32_t module);

/* ---- std_exports.h ---- */
/* compiler/check/std_exports.h: which bundled standard module exports a name.
 *
 * Backs the "add: import NAME from MODULE" hint of an unknown name. The first exporter in name order wins
 * (internal ones excluded); the first call parses them all and indexes their exports for the process. */


/* The first module, as `@std/<file>`, that exports `name` (a type, when `types_only`); appended to `out`. False when none does. */
bool ms_std_exporter(MsCheckProgram *program, MsSpan name, bool types_only, MsStrBuild *out);

/* ---- suggest.h ---- */
/* compiler/check/suggest.h: near-miss suggestions and name lists for diagnostics.
 *
 * The same rules as the oracle: a name is a near miss of a candidate when the edit distance is at most a
 * third of its length (rounded down), or rounded up when one name extends or truncates the other. */


/* The candidate most similar to `name`, or false when none is near enough to be a plausible misspelling. */
bool ms_suggest_closest(MsSpan name, const MsSpanList *candidates, MsSpan *best);

/* Appends `; did you mean 'x'?` for a near miss; false (nothing appended) when there is none. */
bool ms_suggest_did_you_mean(MsStrBuild *out, MsSpan name, const MsSpanList *candidates);

/* Appends the names sorted and de-duplicated, at most `limit` of them, then `, ...` when more were left out. */
void ms_suggest_list(MsStrBuild *out, const MsSpanList *names, size_t limit);

/* ---- symbol_text.h ---- */
/* compiler/check/symbol_text.h: how diagnostics name a module-level symbol. */


/* `constant`, `function`, `type` or `declaration`, with `imported ` before the first three when the symbol
 * belongs to a module other than `module`. */
const char *ms_symbol_description(uint32_t module, const MsSymbol *symbol);

/* Whether the symbol is a module-level `let` constant. */
bool ms_symbol_is_constant(const MsSymbol *symbol);

#endif
