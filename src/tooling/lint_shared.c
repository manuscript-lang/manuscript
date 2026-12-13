/* Owns the Shared[Scalar] rule of lint.h (MSL163): wrapping a plain scalar (such as Int, Bool, Float) in
 * `Shared[T]` allocates a heap block for a value that already copies in registers. */
#include "base/message.h"
#include "base/strbuild.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

typedef struct Scan {
  MsArena *arena;
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  MsSpan file;
  MsLintFindingList *findings;
} Scan;

static bool is_shared_call(const Scan *scan, const MsExpr *expr) {
  const MsCall *fact = ms_facts_call(&scan->module->facts, expr->id);
  if (fact == NULL || fact->callee.kind != MS_REF_FUNCTION) return false;
  if (fact->callee.decl.module >= scan->program->modules.len) return false;
  const MsSpan mod = ms_names_span(scan->program->names, scan->program->modules.ptr[fact->callee.decl.module].file);
  if (!ms_span_is_text(mod, "@std/shared.ms")) return false;
  const MsExpr *callee = expr->u.call.callee;
  const MsName name = callee->kind == MS_E_NAME ? callee->u.sym : callee->kind == MS_E_MEMBER ? callee->u.member.name : 0;
  return name != 0 && ms_span_is_text(ms_names_span(scan->program->names, name), "shared");
}

static void visit_expr(void *context, const MsExpr *expr) {
  const Scan *scan = context;
  if (expr->kind != MS_E_CALL || !is_shared_call(scan, expr)) return;
  const MsTy ty = ms_facts_type(&scan->module->facts, expr->id);
  if (ty == MS_TY_NONE || !ms_ty_is(&scan->program->types, ty, MS_BUILTIN_Shared) ||
      ms_ty_arg_count(&scan->program->types, ty) != 1)
    return;
  const MsTy inner = ms_ty_args(&scan->program->types, ty)[0];
  if (!ms_ty_is_plain_scalar(&scan->program->types, inner)) return;
  MsStrBuild name = ms_strbuild_new();
  ms_ty_show(&name, scan->program->names, &scan->program->types, inner);
  const MsSpan shown = ms_message_take_builder(scan->arena, &name);
  ms_lint_add(scan->findings, "MSL163", scan->file, expr->pos,
              ms_message_format(scan->arena,
                                "Shared[%S] wraps a scalar that already copies in registers; use `%S` directly",
                                shown, shown));
}

void ms_lint_shared(MsArena *arena, const MsCheckProgram *program, uint32_t module_index,
                    MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) return;
  Scan scan = {.arena = arena,
               .program = program,
               .module = module,
               .file = ms_names_span(program->names, module->file),
               .findings = findings};
  const MsVisitor visitor = {.ctx = &scan, .expr = visit_expr};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    ms_walk_decl(&visitor, module->tree->decls[i]);
  }
}
