/* Owns the sentinel rule of lint.h (MSL163): a checked conversion whose failure is swallowed into a negative number,
 * `n.to_int() or -1`. The value did not fit, and the `-1` reaches a caller that reads it as a real value or as "none". */
#include "base/message.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

typedef struct Scan {
  MsArena *arena;
  const MsCheckProgram *program;
  MsSpan file;
  MsLintFindingList *findings;
} Scan;

/* Whether the call is `x.to_int()`, `x.to_uint64()`, `s.parse_int()` and the like: a conversion that returns null when
 * the value does not fit. The `_wrapping` and `_saturating` forms cannot fail. */
static bool is_checked_conversion(const Scan *scan, const MsExpr *call) {
  if (call->kind != MS_E_CALL || call->u.call.callee->kind != MS_E_MEMBER) {
    return false;
  }
  const MsSpan name = ms_names_span(scan->program->names, call->u.call.callee->u.member.name);
  const bool converts = ms_span_starts_with_text(name, "to_") || ms_span_starts_with_text(name, "parse_");
  return converts && !ms_span_ends_with_text(name, "_wrapping") && !ms_span_ends_with_text(name, "_saturating");
}

/* Whether the expression is a negative number literal such as `-1`. */
static bool is_negative_literal(const MsExpr *expr) {
  return expr->kind == MS_E_UNARY && expr->op == MS_U_NEG && expr->u.bin.left->kind == MS_E_NUMBER;
}

static void expr_visit(void *ctx, const MsExpr *expr) {
  const Scan *scan = ctx;
  if (expr->kind != MS_E_BINARY || expr->op != MS_B_OR || !is_negative_literal(expr->u.bin.right) ||
      !is_checked_conversion(scan, expr->u.bin.left)) {
    return;
  }
  ms_lint_add(scan->findings, "MSL163", scan->file, expr->pos,
              ms_message_format(scan->arena, "%s",
                                "a conversion that fails becomes a negative number; return the failure or reject the value instead"));
}

void ms_lint_sentinels(MsArena *arena, const MsCheckProgram *program, uint32_t module_index,
                       MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) {
    return;
  }
  Scan scan = {arena, program, ms_names_span(program->names, module->file), findings};
  const MsVisitor visitor = {.ctx = &scan, .expr = expr_visit};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    ms_walk_decl(&visitor, module->tree->decls[i]);
  }
}
