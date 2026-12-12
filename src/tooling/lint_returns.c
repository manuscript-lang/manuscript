/* Owns the returning match of lint.h (MSL161): a `match` statement whose every arm is `return value` is
 * `return match ... { A => value }`. */
#include "base/message.h"
#include "base/strbuild.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

typedef struct Scan {
  MsArena *arena;
  MsSpan file;
  MsSpan source;
  MsLintFindingList *findings;
} Scan;

/* The `return` an arm is only made of: written right after `=>`, with a value. */
static const MsStmt *arm_return(const Scan *scan, const MsArm *arm) {
  if (arm->value != NULL || arm->body.len != 1 || arm->body.ptr[0]->kind != MS_S_RETURN || arm->body.ptr[0]->u.expr == NULL) {
    return NULL;
  }
  const MsStmt *stmt = arm->body.ptr[0];
  size_t at = stmt->pos.offset;
  while (at > 0 && (scan->source.ptr[at - 1] == ' ' || scan->source.ptr[at - 1] == '\t')) {
    at--;
  }
  return at >= 2 && scan->source.ptr[at - 1] == '>' && scan->source.ptr[at - 2] == '=' ? stmt : NULL;
}

static void check_match(const Scan *scan, const MsExpr *match) {
  if (match->u.match.arms.len < 2 || match->u.match.arms.ptr[0]->from_if) {
    return;
  }
  for (uint32_t i = 0; i < match->u.match.arms.len; i++) {
    if (arm_return(scan, match->u.match.arms.ptr[i]) == NULL) {
      return;
    }
  }
  const size_t from = match->pos.offset, to = match->end.offset;
  if (to <= from || to > scan->source.len) {
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "return ");
  size_t at = from;
  for (uint32_t i = 0; i < match->u.match.arms.len; i++) {
    const MsStmt *stmt = arm_return(scan, match->u.match.arms.ptr[i]);
    const size_t keyword = stmt->pos.offset;
    size_t value = keyword + 6; /* past `return`, to the first thing written after it: a parenthesis is not part of the value's span */
    while (value < to && (scan->source.ptr[value] == ' ' || scan->source.ptr[value] == '\t')) value++;
    ms_strbuild_append(&text, ms_span_of(scan->source.ptr + at, keyword - at));
    at = value;
  }
  ms_strbuild_append(&text, ms_span_of(scan->source.ptr + at, to - at));
  MsLintFinding *found = ms_lint_add(scan->findings, "MSL161", scan->file, match->pos,
                                     ms_span_of_text("every arm returns: write `return match ... { A => value }`"));
  found->has_fix = true;
  found->fix_pos = ms_lint_pos_at(scan->source, from);
  found->fix_end = ms_lint_pos_at(scan->source, to);
  found->replacement = ms_message_take_builder(scan->arena, &text);
}

static void stmt_enter(void *ctx, const MsStmt *stmt) {
  const Scan *scan = ctx;
  if (stmt->kind == MS_S_CALL && stmt->u.expr != NULL && stmt->u.expr->kind == MS_E_MATCH) {
    check_match(scan, stmt->u.expr);
  }
}

void ms_lint_returns(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) {
    return;
  }
  Scan scan = {arena, ms_names_span(program->names, module->file), module->source, findings};
  const MsVisitor visitor = {.ctx = &scan, .stmt = stmt_enter};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    ms_walk_decl(&visitor, module->tree->decls[i]);
  }
}
