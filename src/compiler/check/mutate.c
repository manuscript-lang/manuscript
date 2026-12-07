/* compiler/check/mutate.c: the mutability pass.
 *
 * Walks every body with lexical scopes of bindings (parameters, `:=` and `var` bindings, pattern names, loop
 * variables, match payloads, lambda parameters) and checks the target of each assignment to a name. */
#include "compiler/check/check_internal.h"
#include "compiler/check/mutate_fix.h"
#include "compiler/check/scope_walk.h"

typedef struct Mutate {
  MsCheckProgram *program;
  uint32_t module;
  MsSpan source;
} Mutate;

/* "cannot assign immutable binding NAME; declare it with 'var NAME = ...' instead of 'NAME := ...'" */
static void report_immutable(Mutate *pass, const MsStmt *stmt, const MsBinding *binding) {
  MsVarFix fix = {0};
  const bool has_fix = ms_var_fix(pass->source, binding->decl, &fix);
  ms_check_reportf(pass->program, pass->module, stmt->pos, MS_CHECK_TYPE,
                   "cannot assign immutable binding %N; declare it with 'var %N = ...' instead of '%N := ...'",
                   binding->name, binding->name, binding->name);
  if (has_fix) {
    ms_check_attach_fix(pass->program, fix.pos, fix.end, fix.replacement);
  }
}

static void report_not_a_binding(Mutate *pass, const MsStmt *stmt, const MsSymbol *symbol) {
  ms_check_reportf(pass->program, pass->module, stmt->pos, MS_CHECK_TYPE,
                   "cannot assign to %s %N; assignment targets are 'var' bindings and type fields",
                   ms_symbol_description(pass->module, symbol), stmt->u.assign.name);
}

static void check_assign(void *context, const MsStmt *stmt, const MsBindingList *scope, const MsScopeSite *site) {
  (void)site;
  Mutate *pass = context;
  const MsName name = stmt->u.assign.name;
  const MsBinding *binding = ms_scope_lookup(scope, name);
  if (binding != NULL) {
    if (!binding->mutable_) {
      report_immutable(pass, stmt, binding);
    }
    return;
  }
  const MsSymbolId *id = ms_scope_get(&pass->program->modules.ptr[pass->module].scope, name);
  if (id == NULL) {
    id = ms_scope_get(&pass->program->modules.ptr[pass->module].imports, name);
  }
  if (id != NULL && *id != 0) {
    report_not_a_binding(pass, stmt, &pass->program->symbols.ptr[*id]);
  }
}

void ms_check_mutation(MsCheckProgram *program, uint32_t module, MsSpan source) {
  Mutate pass = {.program = program, .module = module, .source = source};
  const MsScopeVisitor visitor = {.context = &pass, .assign = check_assign};
  ms_scope_walk_module(program->modules.ptr[module].tree, &visitor, program->names);
}
