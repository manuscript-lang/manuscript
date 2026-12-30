/* compiler/check/program.h: checked program, symbols, module scopes, and diagnostics. */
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
#include "compiler/project/project.h"
#include "compiler/syntax/ast.h"
#include "compiler/syntax/lex.h"

typedef uint32_t MsSymbolId;
typedef enum MsSymbolKind { MS_SYMBOL_TYPE, MS_SYMBOL_FN, MS_SYMBOL_ALIAS } MsSymbolKind;
typedef enum MsNativeKind { MS_NATIVE_SOURCE, MS_NATIVE_EXTERN } MsNativeKind;

typedef struct MsSymbol {
  MsName name, id;
  MsSymbolKind kind;
  MsNativeKind native;
  uint32_t module;
  bool exported;
  MsTy ty;
  uint32_t def, var_at, var_count;
  uint8_t alias_state;
  const MsDecl *decl;
} MsSymbol;
MS_LIST_DEFINE(MsSymbolList, ms_symbol_list, MsSymbol)
MS_MAP_DEFINE(MsScope, ms_scope, uint32_t, MsSymbolId, ms_hash_u32_key, ms_equal_u32_key)

typedef struct MsModuleInfo {
  MsName file, id;
  const MsModule *tree;
  MsScope scope, imports, namespaces;
  const int32_t *targets;
  MsFacts facts, constant_scratch;
  MsSpan source;
  struct MsSourceFile *source_file;
  bool generated, missing, from_package, from_dependency, has_package_cap;
  const MsSpan *package_effects;
  size_t package_effect_count;
  uint32_t symbols_from, symbols_to;
} MsModuleInfo;
MS_LIST_DEFINE(MsModuleList, ms_module_list, MsModuleInfo)

bool ms_check_imported_from_missing(const struct MsCheckProgram *program, uint32_t module, MsName name);

typedef struct MsLocalRecord { uint32_t module; MsName name; MsTy ty; MsPos pos; } MsLocalRecord;
MS_LIST_DEFINE(MsLocalRecordList, ms_local_record_list, MsLocalRecord)

typedef struct MsTypeRefRecord { uint32_t module; MsNode node; MsTy ty; uint32_t offset; MsName name; MsSymbolId alias; } MsTypeRefRecord;
MS_LIST_DEFINE(MsTypeRefRecordList, ms_type_ref_record_list, MsTypeRefRecord)

typedef struct MsPendingBound {
  uint32_t module;
  MsPos pos;
  MsTy ty;
  MsSymbolId alias;
  const MsTy *args;
  size_t arg_count;
} MsPendingBound;
MS_LIST_DEFINE(MsPendingBoundList, ms_pending_bound_list, MsPendingBound)

typedef struct MsPendingDefault { uint32_t module; MsPos pos; MsTy variable, owner; } MsPendingDefault;
MS_LIST_DEFINE(MsPendingDefaultList, ms_pending_default_list, MsPendingDefault)

typedef MsCode MsCheckPhase;
#define MS_CHECK_RESOLUTION MS_CODE(2001, 0)
#define MS_CHECK_TYPE MS_CODE(3000, 0)
static inline bool ms_check_is_resolution(MsCheckPhase code) { return code / 100000u == 2; }

typedef enum MsCheckStage { MS_STAGE_DECLARATIONS, MS_STAGE_IMPORTS, MS_STAGE_WALK, MS_STAGE_FINAL } MsCheckStage;

typedef struct MsCheckDiag {
  uint32_t module;
  MsPos pos;
  MsCheckPhase phase;
  MsString message;
  bool has_end;
  MsPos end;
  uint8_t stage;
  bool has_fix;
  MsPos fix_pos, fix_end;
  MsString fix_text;
} MsCheckDiag;
MS_LIST_DEFINE(MsCheckDiagList, ms_check_diag_list, MsCheckDiag)

typedef struct MsDeferredBody {
  uint32_t module, node;
  MsDecl *decl;
  MsMethod *method;
  MsStmts body;
  bool restored, defaults_only;
} MsDeferredBody;
MS_LIST_DEFINE(MsDeferredBodyList, ms_deferred_body_list, MsDeferredBody)

typedef struct MsNameIndex { uint32_t *at; size_t len; } MsNameIndex;

typedef struct MsCheckProgram {
  MsArena arena;
  MsNames *names;
  MsTyTable types;
  MsDefs defs;
  MsPropertyMemo properties;
  MsMethodList methods;
  MsMethodIndex method_index;
  MsSymbolList symbols;
  MsTyList symbol_vars;
  MsModuleList modules;
  MsCheckDiagList diagnostics, ownership;
  MsLocalRecordList bindings;
  MsTypeRefRecordList type_refs;
  MsPendingBoundList pending_bounds;
  MsPendingDefaultList pending_defaults;
  uint8_t stage;
  uint32_t serial, user_modules;
  const struct MsStdCache *std_cache;
  bool all_std, lazy_std;
  MsDeferredBodyList deferred_bodies;
  MsMethodKeyList deferred_index;
  MsSymbolId *decl_symbols;
  uint32_t *decl_base;
  size_t decl_symbols_len, decl_modules_len;
  MsScope prelude_types, prelude_values;
  MsNameIndex spare_names;
  void *hir;
  void (*hir_free)(void *);
} MsCheckProgram;

MsNameIndex ms_name_index_take(MsCheckProgram *program);
void ms_name_index_give(MsCheckProgram *program, MsNameIndex *index);
uint32_t *ms_name_index_slot(MsNameIndex *index, MsName name);

static inline bool ms_check_is_user_module(const MsCheckProgram *p, uint32_t m) {
  return m < p->user_modules && p->modules.ptr[m].id == p->modules.ptr[m].file;
}
static inline bool ms_check_decl_is_c_struct(const MsDecl *d) {
  return d != NULL && d->kind == MS_D_TYPE && d->u.type.external && (d->u.type.fields.len != 0 || d->u.type.is_union);
}
static inline bool ms_type_ref_has_ref(const MsTypeRef *t) {
  if (t == NULL) return false;
  if (t->is_ref) return true;
  for (uint32_t i = 0; t->kind == MS_TYPE_NAMED && i < t->args.len; i++) {
    if (ms_type_ref_has_ref(t->args.ptr[i])) return true;
  }
  return false;
}
bool ms_check_parse_u64_lit(MsSpan text, uint64_t *out);

void ms_check_program_init(MsCheckProgram *program, MsNames *names);
void ms_check_program_free(MsCheckProgram *program);
MsSymbolId ms_check_decl_symbol(MsCheckProgram *program, uint32_t module, uint32_t node);
uint32_t ms_check_add_module(MsCheckProgram *program, MsName file, const MsModule *tree);
void ms_check_report(MsCheckProgram *program, uint32_t module, MsPos pos, MsCheckPhase phase, MsString message);
typedef bool (*MsCheckFmtExt)(MsStrBuild *out, const MsCheckProgram *program, char verb, va_list *ap);
void ms_check_appendf_va(const MsCheckProgram *program, MsStrBuild *out, MsCheckFmtExt ext, const char *fmt, va_list *ap);
void ms_check_appendf_(const MsCheckProgram *program, MsStrBuild *out, const char *fmt, ...);
#define ms_check_appendf(program, out, ...) ms_check_appendf_((program), (out), MS_FMT_ARGS(__VA_ARGS__))
void ms_check_reportf_(MsCheckProgram *program, uint32_t module, MsPos pos, MsCheckPhase phase, const char *fmt, ...);
#define ms_check_reportf(program, module, pos, phase, ...) ms_check_reportf_((program), (module), (pos), (phase), MS_FMT_ARGS(__VA_ARGS__))
void ms_check_attach_end(MsCheckProgram *program, MsPos end);
void ms_check_attach_fix(MsCheckProgram *program, MsPos pos, MsPos end, MsString replacement);

typedef struct MsVarFix { MsPos pos, end; MsString replacement; } MsVarFix;
bool ms_var_fix(MsSpan source, MsPos decl, MsVarFix *fix);

void ms_check_declare(MsCheckProgram *program, uint32_t module);
void ms_check_index_prelude(MsCheckProgram *program);
MsTypeParams ms_check_decl_type_params(const MsDecl *decl);
MsName ms_check_unique_id(MsCheckProgram *program, const char *prefix);
MsTy ms_check_param_variable(MsCheckProgram *program, uint32_t module, const MsTypeParam *param);
void ms_check_type_variables(MsCheckProgram *program, uint32_t module);
bool ms_check_intrinsic_type_param(const MsCheckProgram *program, MsName name);
void ms_check_report_type_param(MsCheckProgram *program, uint32_t module, const MsTypeParam *param);
void ms_check_aliases(MsCheckProgram *program, uint32_t module);
void ms_check_signatures(MsCheckProgram *program, uint32_t module);
void ms_check_load_std(MsCheckProgram *program);
bool ms_check_std_path(MsSpan path, MsSpan *name);
void ms_check_finite_types(MsCheckProgram *program);
void ms_check_finite_functions(MsCheckProgram *program);
void ms_check_report_imports(MsCheckProgram *program, uint32_t module, MsSpan source);

typedef struct MsImportFix { MsPos pos, end; MsString text; } MsImportFix;
bool ms_check_import_fix(const MsModule *tree, uint32_t index, MsSpan source, const MsToken *tokens, size_t count, const bool *removed, MsImportFix *fix);
bool ms_check_is_prelude_module(const MsCheckProgram *program, uint32_t module);
bool ms_check_is_prelude_declaration(MsSpan file, MsSpan name);
bool ms_check_is_prelude_symbol(const MsCheckProgram *program, const MsSymbol *symbol);
void ms_check_bind_imports(MsCheckProgram *program, uint32_t module);
bool ms_check_namespace_target(const MsCheckProgram *program, uint32_t module, MsName local, uint32_t *target);
MsSymbolId ms_check_namespace_symbol(const MsCheckProgram *program, uint32_t target, MsName name);

typedef struct MsCheckOptions { bool lazy_std, all_std; const struct MsStdCache *cache; } MsCheckOptions;
void ms_check_graph_with(MsCheckProgram *program, MsNames *names, const MsGraph *graph, const MsCheckOptions *options);
MsTy resolver_primitive(MsCheckProgram *program, MsBuiltin builtin);

typedef struct MsFlow { bool falls, breaks, unsure; } MsFlow;
MsFlow ms_check_stmt_flow(const MsCheckProgram *program, const MsFacts *facts, const MsStmt *stmt);

typedef struct MsStdCache MsStdCache;
MS_NODISCARD MsStdCache *ms_std_cache_new(void);
void ms_std_cache_free(MsStdCache *cache);
const MsNames *ms_std_cache_names(const MsStdCache *cache);
const MsModule *ms_std_cache_tree(const MsStdCache *cache, MsName file);

typedef struct MsDirectiveBad { MsPos pos; MsSpan text; } MsDirectiveBad;
MS_LIST_DEFINE(MsDirectiveBadList, ms_directive_bad_list, MsDirectiveBad)
typedef struct MsDirectives { MsSpanList declared, allow; MsDirectiveBadList bad; bool has_allow; } MsDirectives;
void ms_directives_free(MsDirectives *directives);
MsDirectives ms_directives_header(MsSpan source);
uint32_t *ms_line_starts(MsArena *arena, MsSpan source, uint32_t *count);
MsDirectives ms_directives_above(MsSpan source, const uint32_t *line_starts, uint32_t line_count, uint32_t line);

#endif
