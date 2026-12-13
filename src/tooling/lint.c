/* Owns the lint entry point of lint.h: runs each rule group and orders what they found. */
#include "tooling/lint.h"

#include "base/sort.h"

MsLintFinding *ms_lint_add(MsLintFindingList *findings, const char *code, MsSpan file, MsPos pos, MsSpan message) {
  const MsLintRule *rule = ms_lint_rule(ms_span_of_text(code));
  const MsLintFinding finding = {.code = code,
                                 .severity = rule == NULL ? MS_LINT_ERROR : rule->severity,
                                 .file = file,
                                 .pos = pos,
                                 .message = message};
  ms_lint_finding_list_push(findings, finding);
  return &findings->ptr[findings->len - 1];
}

MsPos ms_lint_pos_at(MsSpan source, size_t offset) {
  uint32_t line = 1;
  size_t line_start = 0;
  for (size_t i = 0; i < offset && i < source.len; i++) {
    if (source.ptr[i] == '\n') {
      line++;
      line_start = i + 1;
    }
  }
  return (MsPos){(uint32_t)offset, line, (uint32_t)(offset - line_start + 1)};
}

/* Semantic findings by file, offset and code, as the Rust rules sort them before the final merge. */
static int64_t compare_semantic(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsLintFinding *a = (const void *)left;
  const MsLintFinding *b = (const void *)right;
  int order = ms_span_compare(a->file, b->file);
  if (order == 0) {
    order = a->pos.offset == b->pos.offset ? 0 : (a->pos.offset < b->pos.offset ? -1 : 1);
  }
  if (order == 0) {
    order = __builtin_strcmp(a->code, b->code);
  }
  return order < 0 ? -1 : order > 0;
}

static int64_t compare_position(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsLintFinding *a = (const void *)left;
  const MsLintFinding *b = (const void *)right;
  int order = ms_span_compare(a->file, b->file);
  if (order == 0) {
    order = a->pos.line == b->pos.line ? 0 : (a->pos.line < b->pos.line ? -1 : 1);
  }
  if (order == 0) {
    order = a->pos.column == b->pos.column ? 0 : (a->pos.column < b->pos.column ? -1 : 1);
  }
  return order;
}

/* Standard-library modules are linted like any others, but only once every body of them is checked (`--std`): until
 * then the bodies no user code reaches carry no facts, and the rules that read facts would misreport them. */
static bool is_skipped(const MsCheckProgram *program, MsSpan file) {
  return !program->all_std && ms_span_starts_with_text(file, "@std/");
}

void ms_lint_modules(MsArena *arena, const MsCheckProgram *program, const MsLintConfig *given,
                     MsLintFindingList *findings) {
  const MsLintConfig defaults = ms_lint_config_default();
  const MsLintConfig *config = given != NULL ? given : &defaults;
  const size_t first = findings->len;
  for (size_t i = 0; i < program->modules.len; i++) {
    const MsModuleInfo *module = &program->modules.ptr[i];
    const MsSpan file = ms_names_span(program->names, module->file);
    if (!is_skipped(program, file)) {
      ms_lint_source(arena, file, module->source, findings);
    }
  }
  if (program->diagnostics.len == 0) {
    const size_t lexical = findings->len;
    for (uint32_t i = 0; i < program->modules.len; i++) {
      if (!is_skipped(program, ms_names_span(program->names, program->modules.ptr[i].file))) {
        ms_lint_imports(arena, program, i, findings);
        ms_lint_unreachable(arena, program, i, findings);
        ms_lint_matches(arena, program, i, findings);
        ms_lint_calls(arena, program, i, findings);
        ms_lint_promises(arena, program, i, findings);
        ms_lint_recursion(arena, program, i, findings);
        ms_lint_idioms(arena, program, i, findings);
        ms_lint_banned(arena, program, i, config, findings);
        ms_lint_terse(arena, program, i, findings);
        ms_lint_metrics(arena, program, i, config, findings);
        ms_lint_defaults(arena, program, i, findings);
        ms_lint_returns(arena, program, i, findings);
        ms_lint_bytes(arena, program, i, findings);
        ms_lint_sentinels(arena, program, i, findings);
      }
    }
    ms_lint_effects(arena, program, findings);
    ms_lint_project_size(arena, program, config, findings);
    /* No new findings leaves `ptr` null; adding zero to it is undefined. */
    if (findings->len - lexical > 1) {
      ms_sort((uint8_t *)(findings->ptr + lexical), findings->len - lexical, sizeof(MsLintFinding), compare_semantic,
              NULL);
    }
    size_t kept = lexical;
    for (size_t i = lexical; i < findings->len; i++) {
      if (!is_skipped(program, findings->ptr[i].file)) {
        findings->ptr[kept++] = findings->ptr[i];
      }
    }
    findings->len = kept;
  }
  ms_lint_apply_settings(arena, program, config, first, findings);
  ms_sort((uint8_t *)findings->ptr, findings->len, sizeof(MsLintFinding), compare_position, NULL);
}
