/* compiler/check/program.h: the checked program: symbols, module scopes and diagnostics.
 *
 * A MsCheckProgram holds every module the check reaches (the user's files and the bundled standard
 * modules). Modules are indexed in load order. A symbol is a module-level name: a type, a function or
 * constant, or a type alias. Each module has a scope mapping names to symbol ids, built by the declare pass
 * and extended by the import pass; a symbol id is an index into `symbols` and never changes.
 *
 * Ownership: the program owns its tables, its arena and its diagnostics. The syntax trees and the name table
 * are borrowed from the loader and must outlive the program. */
#ifndef MS_COMPILER_CHECK_PROGRAM_H
#define MS_COMPILER_CHECK_PROGRAM_H

#include <stdarg.h>

#include "base/arena.h"
#include "base/intern.h"
#include "base/map.h"
#include "base/message.h"
#include "base/string.h"
#include "compiler/check/facts.h"
#include "compiler/check/methods.h"
#include "compiler/check/properties.h"
#include "compiler/check/types.h"
#include "compiler/syntax/diag_code.h"
#include "compiler/project/project.h"
#include "compiler/syntax/ast.h"
#include "compiler/syntax/lex.h"

typedef uint32_t MsSymbolId; /* 0 is "no symbol" */

typedef enum MsSymbolKind { MS_SYMBOL_TYPE, MS_SYMBOL_FN, MS_SYMBOL_ALIAS } MsSymbolKind;

/* What a declaration binds to. */
typedef enum MsNativeKind {
  MS_NATIVE_SOURCE,  /* a source body */
  MS_NATIVE_EXTERN,  /* an `extern fn`: a runtime symbol */
  MS_NATIVE_BUILTIN  /* a bodiless standard declaration the compiler lowers */
} MsNativeKind;

typedef struct MsSymbol {
  MsName name;
  MsName id; /* unique across the program */
  MsSymbolKind kind;
  MsNativeKind native;
  uint32_t module;
  bool exported;
  MsTy ty;       /* MS_TY_NONE until its signature resolves */
  uint32_t def;  /* MsDefs index of a nominal type, else 0 */
  uint32_t var_at;    /* the declared type variables: a range of the program's symbol_vars */
  uint32_t var_count;
  uint8_t alias_state; /* an alias target: 0 not yet resolved, 1 resolving, 2 resolved */
  const MsDecl *decl;
} MsSymbol;

MS_LIST_DEFINE(MsSymbolList, ms_symbol_list, MsSymbol)
MS_MAP_DEFINE(MsScope, ms_scope, uint32_t, MsSymbolId, ms_hash_u32_key, ms_equal_u32_key)

/* One loaded module: its tree, its file name and its scope of module-level names. */
typedef struct MsModuleInfo {
  MsName file; /* the name the file is reported under */
  MsName id;   /* the name the bundled library knows the module by: `file`, or `@std/<name>` for a checkout copy of a bundled file */
  const MsModule *tree;
  MsScope scope;      /* owned: name -> symbol id */
  MsScope imports;    /* owned: imported name -> symbol id (0 when the import did not resolve) */
  const int32_t *targets; /* borrowed from the graph: module index of each local import; NULL for std */
  MsFacts facts;
  MsFacts constant_scratch; /* node-indexed storage for typing module constants before the bodies run; allocated on first use, one per module */
  MsSpan source; /* the text the tree was parsed from; borrowed */
  struct MsSourceFile *source_file; /* borrowed from the graph, for the text's digest; NULL for a bundled module */
  bool missing;  /* a stand-in for a file that does not exist: its import is already reported */
  const MsSpan *package_effects; /* program-arena copy of a fetched package's manifest effects */
  size_t package_effect_count;
  bool from_package; /* true for a fetched external package module (not a workspace member) */
  uint32_t symbols_from, symbols_to; /* the symbol ids the declare pass gave this module's declarations */
  uint8_t mod_key[32]; /* check cache key populated by mod_cache.c (MS_CACHE_KEY_LEN) */
  bool has_mod_key;
} MsModuleInfo;

MS_LIST_DEFINE(MsModuleList, ms_module_list, MsModuleInfo)

/* Whether `name` is bound by an import of a file that does not exist (an editor keeps checking past it): the import
 * is reported once, and the uses of the name are not more mistakes. */
bool ms_check_imported_from_missing(const struct MsCheckProgram *program, uint32_t module, MsName name);

/* A local the checker declared, in declaration order: what `ms map --view inspect` lists. */
typedef struct MsLocalRecord {
  uint32_t module;
  MsName name;
  MsTy ty;
  MsPos pos;
} MsLocalRecord;

MS_LIST_DEFINE(MsLocalRecordList, ms_local_record_list, MsLocalRecord)

/* A written type of a user module, as the resolver read it: the node id of the reference and its checked type. The
 * written name's site (`offset`, `name`, `alias`) is kept for the tools that index names; a record restored from the
 * module cache has none, so they check without that cache. */
typedef struct MsTypeRefRecord {
  uint32_t module;
  MsNode node;
  MsTy ty;
  uint32_t offset;  /* where the type is written */
  MsName name;      /* the name written there; MS_NAME_EMPTY for a function or array type */
  MsSymbolId alias; /* the alias the name resolved through, else 0 */
} MsTypeRefRecord;

MS_LIST_DEFINE(MsTypeRefRecordList, ms_type_ref_record_list, MsTypeRefRecord)

/* A written generic type whose arguments await the bound check, which needs every method declared first. */
typedef struct MsPendingBound {
  uint32_t module;
  MsPos pos;
  MsTy ty;
} MsPendingBound;

MS_LIST_DEFINE(MsPendingBoundList, ms_pending_bound_list, MsPendingBound)

/* A type parameter's default awaiting the check that it meets the parameter's bounds. */
typedef struct MsPendingDefault {
  uint32_t module;
  MsPos pos;
  MsTy variable; /* the resolved default */
  MsTy owner;    /* the type parameter */
} MsPendingDefault;

MS_LIST_DEFINE(MsPendingDefaultList, ms_pending_default_list, MsPendingDefault)

typedef enum MsCheckPhase { MS_CHECK_RESOLUTION, MS_CHECK_TYPE } MsCheckPhase;

/* The phase a diagnostic code belongs to: the MS2xxx codes are resolution, the rest type. */
static inline MsCheckPhase ms_check_code_phase(MsDiagCode code) {
  return code >= MS_CODE_NAME && code <= MS_CODE_PRELUDE_IMPORT ? MS_CHECK_RESOLUTION : MS_CHECK_TYPE;
}

/* Where in the oracle's order a diagnostic is found: imports, then the declaration passes, then each body. The
 * whole-module passes that look into bodies (names, mutation, returns) are SIDE; the body walk is WALK, whose
 * order is the oracle's. */
typedef enum MsCheckStage { MS_STAGE_DECLARATIONS, MS_STAGE_IMPORTS, MS_STAGE_SIDE, MS_STAGE_WALK, MS_STAGE_FINAL } MsCheckStage;

typedef struct MsCheckDiag {
  uint32_t module;
  MsPos pos;
  MsCheckPhase phase;
  MsDiagCode code;  /* chosen where it was reported */
  MsString message; /* owned */
  bool has_end;     /* the diagnostic spans [pos, end) */
  MsPos end;
  uint8_t stage;    /* an MsCheckStage: imports, then declarations (each in the order found), then bodies */
  uint32_t anchor;  /* where the oracle's walk emits it among the body's diagnostics, when after its position; else 0 */
  bool ends_decl;   /* found once the declaration's body was walked: listed after the rest of its declaration */
  bool has_fix;     /* an edit that repairs the diagnostic: replace [fix_pos, fix_end) with `fix_text` */
  MsPos fix_pos, fix_end;
  MsString fix_text; /* owned; empty without a fix */
} MsCheckDiag;

MS_LIST_DEFINE(MsCheckDiagList, ms_check_diag_list, MsCheckDiag)

/* A standard function or method whose body check.c set aside, until something reaches it. A declaration that has
 * no body but default values (a native function, a record type) is listed too, so reaching it reaches what they call. */
typedef struct MsDeferredBody {
  uint32_t module;
  uint32_t node;      /* the function's or method's id */
  MsDecl *decl;       /* the function, or the impl that holds the method */
  MsMethod *method;   /* NULL for a function */
  MsStmts body;
  bool restored;
  bool defaults_only; /* a native function, or a type, whose parameter or field defaults call functions: nothing to restore */
} MsDeferredBody;

MS_LIST_DEFINE(MsDeferredBodyList, ms_deferred_body_list, MsDeferredBody)

/* Per name: the position + 1 of its innermost binding in a scope stack, 0 for none. A stack popped empty leaves every
 * entry 0 again, so the program keeps one such table for the next walk instead of clearing one the size of all names
 * per walk. */
typedef struct MsNameIndex { uint32_t *at; size_t len; } MsNameIndex;

typedef struct MsCheckProgram {
  MsArena arena;
  MsNames *names; /* borrowed */
  MsTyTable types;
  MsDefs defs;
  MsPropertyMemo properties; /* property queries in flight and answered */
  MsMethodList methods; /* every module's methods, in declaration order */
  MsMethodIndex method_index; /* methods by name and by declaring node, rebuilt as modules register theirs */
  MsSymbolList symbols; /* index 0 is unused */
  MsTyList symbol_vars; /* the type variables of every symbol, by range */
  MsModuleList modules;
  MsCheckDiagList diagnostics;
  MsLocalRecordList bindings; /* every local, parameter and loop or match variable the bodies declared */
  MsTypeRefRecordList type_refs; /* every written type of the user's modules, as resolved */
  MsPendingBoundList pending_bounds;
  MsCheckDiagList ownership; /* findings only the ownership pass reports, and only for a program that checked clean */
  MsCheckDiagList deferred; /* side-pass findings the body walk releases when it reaches their place */
  MsPendingDefaultList pending_defaults;
  uint8_t stage;       /* the MsCheckStage the driver is in; stamps what is reported next */
  uint32_t serial; /* counter behind unique symbol ids */
  const struct MsStdCache *std_cache; /* parsed bundled modules to reuse, or NULL: names then layer over its names */
  bool all_std;   /* load every bundled standard module, not only the imported ones (`ms check --std`) */
  bool lazy_std;  /* standard bodies are checked only once reached (check.c) */
  MsDeferredBodyList deferred_bodies;
  MsMethodKeyList deferred_index; /* the deferred bodies by (module, node), sorted */
  uint32_t user_modules; /* the first modules are the graph's; the rest are bundled standard modules */
  /* ms_check_decl_symbol's table: per declaration node of each module (from `decl_base[module]`), its first symbol */
  MsSymbolId *decl_symbols; /* owned */
  uint32_t *decl_base;      /* owned: modules.len + 1 offsets into `decl_symbols` */
  size_t decl_symbols_len, decl_modules_len; /* the symbol and module counts the table was built at */
  MsScope prelude_types;  /* owned: prelude type name -> symbol id */
  MsScope prelude_values; /* owned: prelude value/operator name (`print`, `ok_or`, `..`) -> symbol id */
  MsNameIndex spare_names; /* owned: an all-zero name index for the next scope stack (ms_name_index_take) */
  MsNameIndex case_names; /* owned: per name, 1 when an enum of the first `case_names_modules` modules has that case */
  size_t case_names_modules;
  /* owned by ms_own_check while it runs, else NULL: answers the ownership check asks again and again (own.c). The
   * declarations are final by then and type rows never change, so an answer holds for the whole check. */
  struct MsOwnMemo *own_memo;
} MsCheckProgram;

/* The program's spare all-zero index, or an empty one while it is in use (nested walks). */
MsNameIndex ms_name_index_take(MsCheckProgram *program);
/* Gives an index back once every name it holds is popped (all entries 0); frees it when the program holds one. */
void ms_name_index_give(MsCheckProgram *program, MsNameIndex *index);
/* The entry of `name`, growing the index with zeros to reach it. */
uint32_t *ms_name_index_slot(MsNameIndex *index, MsName name);

/* Whether `module` is the program's own source, held to the rules for user code. A bundled module, and the checkout
 * copy of one an editor opens, follow the standard library's rules instead. */
static inline bool ms_check_is_user_module(const MsCheckProgram *program, uint32_t module) {
  return module < program->user_modules && program->modules.ptr[module].id == program->modules.ptr[module].file;
}

/* Whether `decl` declares a C struct: an `extern type` with fields. It is a record whose fields C lays out in
 * declaration order, and it crosses an `extern fn` by value; an `extern type` without fields is an opaque C type. */
static inline bool ms_check_decl_is_c_struct(const MsDecl *decl) {
  return decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.external &&
         (decl->u.type.fields.len != 0 || decl->u.type.is_union);
}

void ms_check_program_init(MsCheckProgram *program, MsNames *names);
void ms_check_program_free(MsCheckProgram *program);

/* The first symbol declared by node `node` of `module`, or 0. One flat table by (module, node) answers it: symbols
 * added since the last call are indexed then, and a new module lays the table out again. One pass over the symbols,
 * not one per lookup. */
MsSymbolId ms_check_decl_symbol(MsCheckProgram *program, uint32_t module, uint32_t node);

/* Adds a module and returns its index. */
uint32_t ms_check_add_module(MsCheckProgram *program, MsName file, const MsModule *tree);

/* Records a diagnostic at `pos` of `module`. */
void ms_check_report_(MsCheckProgram *program, uint32_t module, MsPos pos, MsDiagCode code, MsString message);
extern const char *ms_site_file; extern int ms_site_line;
#define ms_check_report(...) (ms_site_file = __FILE__, ms_site_line = __LINE__, ms_check_report_(__VA_ARGS__))
typedef bool (*MsCheckFmtExt)(MsStrBuild *out, const MsCheckProgram *program, char verb, va_list *ap);
/* Appends formatted diagnostic text (%s, %S, %N, %T, %u, %d, %zu, %llu, %%). A %S argument is read by address:
 * ms_check_appendf and ms_check_reportf are macros over MS_FMT_ARGS (base/message.h), because clang on Windows arm64
 * miscompiles a 16-byte MsSpan passed through `...` (#6274). */
void ms_check_appendf_va(const MsCheckProgram *program, MsStrBuild *out, MsCheckFmtExt ext, const char *fmt,
                         va_list *ap);
void ms_check_appendf_(const MsCheckProgram *program, MsStrBuild *out, const char *fmt, ...);
#define ms_check_appendf(program, out, ...) ms_check_appendf_((program), (out), MS_FMT_ARGS(__VA_ARGS__))
void ms_check_reportf_(MsCheckProgram *program, uint32_t module, MsPos pos, MsDiagCode code,
                      const char *fmt, ...);
#define ms_check_reportf(program, module, pos, code, ...) \
  (ms_site_file = __FILE__, ms_site_line = __LINE__, ms_check_reportf_((program), (module), (pos), (code), MS_FMT_ARGS(__VA_ARGS__)))

/* Gives the last diagnostic the end of its range. */
void ms_check_attach_end(MsCheckProgram *program, MsPos end);

/* Attaches a repairing edit to the last diagnostic: replace [pos, end) with `replacement` (taken). */
void ms_check_attach_fix(MsCheckProgram *program, MsPos pos, MsPos end, MsString replacement);

/* Declares a module's own types, functions, constants and aliases in its scope (a duplicate name is a
 * resolution diagnostic). Impl and test declarations declare nothing. */
void ms_check_declare(MsCheckProgram *program, uint32_t module);

/* Indexes prelude types and core/collections functions once every module is declared. */
void ms_check_index_prelude(MsCheckProgram *program);

/* The type parameters a declaration writes (none for a constant, an impl or a test). */
MsTypeParams ms_check_decl_type_params(const MsDecl *decl);

/* A fresh name for a symbol or variable, unique across the program (`<prefix><serial>`). */
MsName ms_check_unique_id(MsCheckProgram *program, const char *prefix);

/* A fresh type variable for `param`, a type parameter written in `module`. */
MsTy ms_check_param_variable(MsCheckProgram *program, uint32_t module, const MsTypeParam *param);

/* Gives each type-like and generic declaration of `module` its type variables, and a nominal type that
 * carries them as arguments. */
void ms_check_type_variables(MsCheckProgram *program, uint32_t module);

/* Whether a type parameter may not take `name`: it is a primitive or one of the reserved prelude interfaces. */
bool ms_check_intrinsic_type_param(const MsCheckProgram *program, MsName name);

/* Reports a type parameter that repeats a name or takes an intrinsic one. */
void ms_check_report_type_param(MsCheckProgram *program, uint32_t module, const MsTypeParam *param);

/* Resolves the bounds and defaults of the module's type variables, then the signatures of its types and
 * functions into checked types. Unknown type names are reported for the program's own modules. */
/* Resolves the aliases `module` declares. Run it for every module before any module's signatures: a signature may name an
 * alias another module declares, whose target must be known by then. */
void ms_check_aliases(MsCheckProgram *program, uint32_t module);
void ms_check_signatures(MsCheckProgram *program, uint32_t module);

/* Loads every bundled standard module the program's modules import, transitively, as further modules. */
void ms_check_load_std(MsCheckProgram *program);

/* Whether `path` names a bundled module (`@std/<name>`); *name is what follows the prefix. */
bool ms_check_std_path(MsSpan path, MsSpan *name);

/* Rejects declarations whose recursive generic applications change their type arguments. */
void ms_check_finite_types(MsCheckProgram *program);
/* The same for generic functions and types followed through the calls in their bodies; runs after the bodies. */
void ms_check_finite_functions(MsCheckProgram *program);

/* Explains the imports of `module` that name nothing usable, and the redundant prelude imports. */
void ms_check_report_imports(MsCheckProgram *program, uint32_t module, MsSpan source);

/* The edit that deletes import `index` of `tree`: replace [pos, end) with `text` (comments the edit keeps; the caller
 * releases it). `removed`, when not NULL, marks the other imports the same fix deletes, so a clause or statement left
 * with no import is deleted whole. `tokens` are the lexed `source`. */
typedef struct MsImportFix { MsPos pos, end; MsString text; } MsImportFix;
bool ms_check_import_fix(const MsModule *tree, uint32_t index, MsSpan source, const MsToken *tokens, size_t count,
                         const bool *removed, MsImportFix *fix);

/* Binds each import of `module` to the exported symbol it names (declare must have run on every module). */

/* Whether `module` is one of the bundled modules whose prelude names every module sees without an import. */
bool ms_check_is_prelude_module(const MsCheckProgram *program, uint32_t module);

/* Whether `name` declared in the bundled module `file` (`@std/core.ms`) is a prelude name. */
bool ms_check_is_prelude_declaration(MsSpan file, MsSpan name);
/* Whether `symbol` is a prelude declaration, which every module sees under its own name. */
bool ms_check_is_prelude_symbol(const MsCheckProgram *program, const MsSymbol *symbol);

/* Moves the diagnostics from index `from` on aside until the body walk reaches the place they are about. */
void ms_check_defer(MsCheckProgram *program, size_t from);

/* Returns the deferred diagnostic of `module` at `offset` whose message starts with `prefix` to the list, in walk
 * order; false when there is none. */
bool ms_check_release(MsCheckProgram *program, uint32_t module, uint32_t offset, MsSpan prefix);

/* Returns whatever the walk did not reach, as the side pass found it. */
void ms_check_release_rest(MsCheckProgram *program);

void ms_check_bind_imports(MsCheckProgram *program, uint32_t module);



struct MsCache;

/* Options controlling how bundled standard modules are loaded and checked during ms_check_graph_with. */
typedef struct MsCheckOptions {
  bool lazy_std;                  /* defer checking bundled standard bodies not reached by user code */
  bool all_std;                   /* eagerly check every bundled standard module */
  const struct MsStdCache *cache; /* reuse parsed standard modules; names must be layered over cache's names */
  struct MsCache *mod_cache;      /* optional `.msmod` per-module body-check cache */
  bool no_mod_cache;              /* disable `.msmod` reads and writes (e.g. editor recovery mode) */
  bool defer_mod_prune;           /* skip mid-build prune so linking commands prune mod+obj+link together */
  MsStrBuild *mod_keep_keys;      /* optional: packed 32-hex active `.msmod` keys appended on end */
  bool *mod_any_stored;           /* optional: set true when at least one `.msmod` entry was stored */
} MsCheckOptions;

/* The entry point of the checker: checks every module of `graph` in order and leaves the diagnostics in
 * `program` (resolution and type phases, in the order the oracle reports them). `graph` and `names` must
 * outlive `program`. A program is accepted only when `program->diagnostics` is empty. */
void ms_check_graph_with(MsCheckProgram *program, MsNames *names, const MsGraph *graph,
                         const MsCheckOptions *options);

/* The built-in primitive type for `builtin`. */
MsTy resolver_primitive(MsCheckProgram *program, MsBuiltin builtin);

/* Shared incremental cache graph, sorted dependency hashing, and prune helpers (mod_cache.c). */
typedef struct MsModIdItem {
  uint32_t module;
  MsSpan id;
} MsModIdItem;

struct MsSha256;
void ms_check_build_mod_id_scope(const MsCheckProgram *program, MsScope *out);
MS_NODISCARD bool ms_check_find_module_by_id(const MsCheckProgram *program, const MsScope *by_id, MsSpan id_span,
                                            uint32_t *out_module);
void ms_check_hash_sorted_mods(struct MsSha256 *h, MsModIdItem *items, size_t n, const uint8_t (*hashes)[64]);
void ms_check_cache_finish(struct MsCache *store, const char *label, uint32_t hits, uint32_t misses,
                           const uint8_t (*keys)[32], const bool *eligible, uint32_t nuser, bool defer_prune,
                           MsStrBuild *keep_keys_out, bool *any_stored_out, bool stored_now);

/* How a statement leaves: control falls through to the next one, a `break` of the enclosing loop is reachable in it,
 * or (`unsure`, with `falls`) it holds a call that did not check, so it may not return. The fallthrough check and the
 * unreachable-statement lint both read this. */
typedef struct MsFlow { bool falls, breaks, unsure; } MsFlow;
MsFlow ms_check_stmt_flow(const MsCheckProgram *program, const MsFacts *facts, const MsStmt *stmt);

#endif
