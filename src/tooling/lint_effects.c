/* Owns the effects rules of lint.h: MSL116 (a project function reaches an effect no `// ms: allow_effect` line
 * permits, with mechanical `--fix`) and MSL136 (malformed, reserved, or widening `// ms:` directives). */
#include "base/strbuild.h"
#include "compiler/check/effects_reach.h"
#include "compiler/check/program.h"
#include "tooling/lint.h"

/* The source of `file` in `program`, or an empty span when not found. */
static MsSpan module_source(const MsCheckProgram *program, MsName file) {
  for (uint32_t i = 0; i < program->user_modules; i++) {
    if (program->modules.ptr[i].file == file) {
      return program->modules.ptr[i].source;
    }
  }
  return (MsSpan){0};
}

/* Attaches a mechanical `--fix` inserting `// ms: allow_effect <effect>` directly above the declaration line,
 * preserving the file's line ending (LF or CRLF) and leading indentation. */
static void attach_allow_fix(MsArena *arena, MsLintFinding *finding, MsSpan source, const MsReachViolation *violation) {
  if (violation->package_cap || source.len == 0 || violation->decl_pos.offset > source.len) {
    return;
  }
  size_t line_start = violation->decl_pos.offset;
  while (line_start > 0 && source.ptr[line_start - 1] != '\n') {
    line_start--;
  }
  size_t indent_end = line_start;
  while (indent_end < source.len && (source.ptr[indent_end] == ' ' || source.ptr[indent_end] == '\t')) {
    indent_end++;
  }
  bool crlf = false;
  for (size_t i = 0; i + 1 < source.len; i++) {
    if (source.ptr[i] == '\r' && source.ptr[i + 1] == '\n') {
      crlf = true;
      break;
    }
    if (source.ptr[i] == '\n') {
      break;
    }
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, ms_span_of(source.ptr + line_start, indent_end - line_start));
  ms_strbuild_append_text(&text, "// ms: allow_effect ");
  ms_strbuild_append(&text, violation->effect);
  ms_strbuild_append_text(&text, crlf ? "\r\n" : "\n");
  const MsPos insert_at = ms_lint_pos_at(source, line_start);
  finding->has_fix = true;
  finding->fix_pos = insert_at;
  finding->fix_end = insert_at;
  finding->replacement = ms_arena_copy(arena, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
}

void ms_lint_effects(MsArena *arena, const MsCheckProgram *program, MsLintFindingList *findings) {
  const MsReach reach = ms_check_effects(program, arena);
  for (uint32_t i = 0; i < reach.directive_issue_count; i++) {
    const MsEffectDirectiveIssue *issue = &reach.directive_issues[i];
    ms_lint_add(findings, "MSL136", ms_names_span(program->names, issue->file), issue->pos, issue->message);
  }
  for (uint32_t i = 0; i < reach.violation_count; i++) {
    const MsReachViolation *violation = &reach.violations[i];
    MsStrBuild message = ms_strbuild_new();
    ms_effect_message(&message, violation->path_count > 0 ? violation->path[0] : ms_span_of_text("this function"),
                      violation);
    MsLintFinding *finding =
        ms_lint_add(findings, "MSL116", ms_names_span(program->names, violation->file), violation->pos,
                    ms_arena_copy(arena, ms_strbuild_span(&message)));
    ms_strbuild_free(&message);
    attach_allow_fix(arena, finding, module_source(program, violation->file), violation);
  }
}
