/* Owns the unreachable-statement rule of lint.h: MSL103. A statement is unreachable when an earlier statement of
 * its block never falls through (`ms_check_stmt_flow`: return, break, continue, a call or value that never returns,
 * or a branch all of whose paths end). */
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

typedef struct Ctx {
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  MsSpan file;
  MsArena *arena;
  MsLintFindingList *findings;
} Ctx;

static void scan_block(void *context, MsStmts body) {
  const Ctx *ctx = context;
  bool reachable = true;
  for (uint32_t i = 0; i < body.len; i++) {
    const MsStmt *stmt = body.ptr[i];
    if (!reachable) {
      ms_lint_add(ctx->findings, "MSL103", ctx->file, stmt->pos, ms_span_of_text("Statement is unreachable"));
    }
    if (!ms_check_stmt_flow(ctx->program, &ctx->module->facts, stmt).falls) {
      reachable = false;
    }
  }
}

void ms_lint_unreachable(MsArena *arena, const MsCheckProgram *program, uint32_t module_index,
                         MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) {
    return;
  }
  Ctx ctx = {program, module, ms_names_span(program->names, module->file), arena, findings};
  const MsVisitor visitor = {.ctx = &ctx, .block = scan_block};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    ms_walk_decl(&visitor, module->tree->decls[i]);
  }
}
