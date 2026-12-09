/* compiler/check/targets.c: the methods a dynamic call, an interface view or a bounded instantiation can reach. */
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"

static const MsDef *contract_def(const MsCheckProgram *program, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&program->types, ty);
  return row->kind == MS_TY_CONTRACT && row->def != 0 ? ms_defs_get(&program->defs, row->def) : NULL;
}

typedef struct TargetVisit { MsTargetFn visit; void *ctx; } TargetVisit;
static void visit_target(void *ctx, const MsMethodEntry *entry) {
  const TargetVisit *target = ctx;
  target->visit(target->ctx, entry->module, entry->source->id);
}

void ms_check_method_targets(const MsCheckProgram *program, MsTy ty, MsName name, MsTargetFn visit, void *ctx) {
  if (ty == MS_TY_NONE || ms_ty_kind(&program->types, ty) == MS_TY_VARIABLE) return;
  ms_check_head_methods(program, name, ms_check_method_head(program, ty), true, visit_target, &(TargetVisit){visit, ctx});
}

static void implementors(const MsCheckProgram *program, const MsDef *contract, MsTy concrete, MsTargetFn visit, void *ctx) {
  for (size_t i = 0; contract != NULL && i < contract->operations.len; i++) {
    ms_check_method_targets(program, concrete, contract->operations.ptr[i].name, visit, ctx);
  }
}

void ms_check_view_targets(const MsCheckProgram *program, const MsConversion *conversion, MsTargetFn visit, void *ctx) {
  implementors(program, contract_def(program, conversion->to), conversion->from, visit, ctx);
}

static const MsSymbol *function_symbol(const MsCheckProgram *program, const MsRef *ref) {
  if (ref->decl.module >= program->modules.len) return NULL;
  const MsModuleInfo *info = &program->modules.ptr[ref->decl.module];
  for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
    const MsSymbol *sym = &program->symbols.ptr[id];
    if (sym->decl != NULL && sym->decl->id == ref->decl.node) return sym;
  }
  return NULL;
}

static void closes(const MsCheckProgram *program, MsTy ty, uint32_t depth, MsTargetFn visit, void *ctx) {
  MsName close = MS_NAME_EMPTY;
  if (ms_names_find(program->names, ms_span_of_text("close"), &close)) ms_check_method_targets(program, ty, close, visit, ctx);
  const size_t count = ms_ty_arg_count(&program->types, ty);
  for (size_t i = 0; depth < 4 && i < count; i++) closes(program, ms_ty_args(&program->types, ty)[i], depth + 1, visit, ctx);
}

static void visit_bound_implementors(const MsCheckProgram *program, const MsCall *call, const MsTy *vars,
                                     size_t var_count, MsTargetFn visit, void *ctx) {
  for (uint32_t i = 0; i < call->type_arg_count && i < var_count; i++) {
    const MsTyRow *row = ms_ty_row(&program->types, vars[i]);
    const MsTy concrete = call->type_args[i];
    if (row->kind != MS_TY_VARIABLE || concrete == MS_TY_NONE) continue;
    const MsTyList *bounds = &program->types.variables.ptr[row->def].bounds;
    for (size_t b = 0; b < bounds->len; b++) implementors(program, contract_def(program, bounds->ptr[b]), concrete, visit, ctx);
  }
}

void ms_check_instantiation_targets(const MsCheckProgram *program, const MsCall *call, MsTargetFn visit, void *ctx) {
  if ((call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) || call->type_arg_count == 0) return;
  for (uint32_t i = 0; i < call->type_arg_count; i++) closes(program, call->type_args[i], 0, visit, ctx);
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbol *sym = function_symbol(program, &call->callee);
    if (sym != NULL) visit_bound_implementors(program, call, program->symbol_vars.ptr + sym->var_at, sym->var_count, visit, ctx);
    return;
  }
  const MsMethodEntry *method = ms_check_method_at(program, call->callee.decl.module, call->callee.decl.node);
  if (method != NULL) visit_bound_implementors(program, call, method->variables.ptr, method->variables.len, visit, ctx);
}
