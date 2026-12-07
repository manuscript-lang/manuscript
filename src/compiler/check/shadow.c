/* compiler/check/shadow.c: see shadow.h. */
#include "compiler/check/check_internal.h"

#include "compiler/check/scope_walk.h"

typedef struct Shadow {
  MsCheckProgram *program;
  uint32_t module;
} Shadow;

static bool may_reuse(MsSpan text) {
  return (text.len != 0 && text.ptr[0] == '_') || ms_span_is_text(text, "self");
}

static void declared(void *context, const MsBinding *binding, const MsBindingList *scope) {
  Shadow *pass = context;
  const MsSpan name = ms_names_span(pass->program->names, binding->name);
  if (may_reuse(name)) {
    return;
  }
  bool outer = false;
  /* The earlier bindings of this name, innermost first (the one just declared is last in the scope). */
  for (uint32_t at = scope->ptr[scope->len - 1].shadowed; at != 0 && !outer; at = scope->ptr[at - 1].shadowed) {
    outer = scope->ptr[at - 1].depth < binding->depth;
  }
  if (!outer) {
    return;
  }
  ms_check_reportf(pass->program, pass->module, binding->decl, MS_CHECK_TYPE,
                   "binding %S shadows an outer binding of the same name; rename one of them, or assign to the outer 'var'",
                   name);
  pass->program->diagnostics.ptr[pass->program->diagnostics.len - 1].anchor = binding->anchor;
}

/* The lone name of an arm may be a variant: some declared enum has a variant of that name. */
static bool variant_name(void *context, MsName name) {
  const Shadow *pass = context;
  const MsDefs *defs = &pass->program->defs;
  for (size_t index = 1; index < defs->count; index++) {
    const MsDef *def = ms_defs_get(defs, (uint32_t)index);
    for (size_t at = 0; at < def->cases.len; at++) {
      if (def->cases.ptr[at].name == name) {
        return true;
      }
    }
  }
  return false;
}

void ms_check_shadowing(MsCheckProgram *program, uint32_t module) {
  Shadow pass = {.program = program, .module = module};
  const MsScopeVisitor visitor = {.context = &pass, .declared = declared, .variant_name = variant_name};
  ms_scope_walk_module(program->modules.ptr[module].tree, &visitor, program->names);
}
