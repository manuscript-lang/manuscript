/* Owns the lint entry point of lint.h: runs each rule group, banned-word/Internal-comment scans (MSL159/MSL160),
 * effect reachability checks (MSL116/MSL136), and orders what they found. */
#include "tooling/lint.h"

#include "base/chars.h"
#include "base/message.h"
#include "base/sort.h"
#include "base/strbuild.h"
#include "tooling/effects_reach.h"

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

/* ---- MSL159 (banned words) & MSL160 (`// Internal:` comments) ---- */

static bool is_upper(uint8_t c) { return c >= 'A' && c <= 'Z'; }
static bool is_lower(uint8_t c) { return c >= 'a' && c <= 'z'; }

static size_t banned_word_at(MsSpan source, size_t at, MsSpan word) {
  const bool starts = at == 0 || !ms_ascii_is_alnum(source.ptr[at - 1]) ||
                      (is_lower(source.ptr[at - 1]) && is_upper(source.ptr[at]));
  if (at + word.len > source.len || !starts || !ms_ascii_equal_fold(ms_span_of(source.ptr + at, word.len), word)) {
    return 0;
  }
  const size_t end = at + word.len;
  static const char *const PLURALS[] = {"", "s", "es"};
  for (size_t i = 0; i < MS_COUNT_OF(PLURALS); i++) {
    const size_t suffix = __builtin_strlen(PLURALS[i]);
    if (end + suffix <= source.len &&
        ms_ascii_equal_fold(ms_span_of(source.ptr + end, suffix), ms_span_of_text(PLURALS[i])) &&
        (end + suffix >= source.len || !ms_ascii_is_alnum(source.ptr[end + suffix]) ||
         is_upper(source.ptr[end + suffix]))) {
      return word.len + suffix;
    }
  }
  return 0;
}

static void lint_banned(MsArena *arena, const MsCheckProgram *program, uint32_t module_index,
                        const MsLintConfig *config, MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  const MsSpan file = ms_names_span(program->names, module->file), source = module->source;
  for (size_t at = 0; at < source.len;) {
    size_t end = at;
    while (end < source.len && source.ptr[end] != '\n') end++;
    size_t indent = at;
    while (indent < end && (source.ptr[indent] == ' ' || source.ptr[indent] == '\t')) indent++;
    if (ms_span_starts_with_text(ms_span_of(source.ptr + indent, end - indent), "// Internal:")) {
      ms_lint_add(findings, "MSL160", file, ms_lint_pos_at(source, indent),
                  ms_span_of_text("an `Internal:` comment marks a helper that callers should not use; "
                                  "write it as an unexported function and describe what it does"));
    }
    at = end + 1;
  }
  for (size_t at = 0; at < source.len; at++) {
    for (size_t i = 0; i < config->banned_count; i++) {
      const MsLintBanned *banned = &config->banned[i];
      for (size_t k = 0; k < banned->word_count; k++) {
        const size_t length = banned_word_at(source, at, banned->words[k]);
        if (length == 0) continue;
        ms_lint_add(findings, "MSL159", file, ms_lint_pos_at(source, at),
                    ms_message_format(arena, "`%S` is banned in this project (lint.banned in ms.toml); %S",
                                      ms_span_of(source.ptr + at, length), banned->message));
      }
    }
  }
}

/* ---- MSL116 & MSL136: effects ---- */

static void attach_allow_fix(MsArena *arena, MsLintFinding *finding, MsSpan source, const MsReachViolation *violation) {
  if (violation->package_cap || source.len == 0 || violation->decl_pos.offset > source.len) return;
  size_t line_start = violation->decl_pos.offset;
  while (line_start > 0 && source.ptr[line_start - 1] != '\n') line_start--;
  size_t indent_end = line_start;
  while (indent_end < source.len && (source.ptr[indent_end] == ' ' || source.ptr[indent_end] == '\t')) indent_end++;
  bool crlf = false;
  for (size_t i = 0; i + 1 < source.len && source.ptr[i] != '\n'; i++) {
    if (source.ptr[i] == '\r' && source.ptr[i + 1] == '\n') {
      crlf = true;
      break;
    }
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, ms_span_of(source.ptr + line_start, indent_end - line_start));
  ms_strbuild_append_text(&text, "// ms: allow_effect ");
  ms_strbuild_append(&text, violation->effect);
  ms_strbuild_append_text(&text, crlf ? "\r\n" : "\n");
  finding->has_fix = true;
  finding->fix_pos = finding->fix_end = ms_lint_pos_at(source, line_start);
  finding->replacement = ms_message_take_builder(arena, &text);
}

static void lint_effects(MsArena *arena, const MsCheckProgram *program, MsLintFindingList *findings) {
  const MsReach reach = ms_check_effects(program, arena);
  for (uint32_t i = 0; i < reach.directive_issue_count; i++) {
    const MsEffectDirectiveIssue *issue = &reach.directive_issues[i];
    ms_lint_add(findings, "MSL136", ms_names_span(program->names, issue->file), issue->pos, issue->message);
  }
  for (uint32_t i = 0; i < reach.violation_count; i++) {
    const MsReachViolation *v = &reach.violations[i];
    MsStrBuild message = ms_strbuild_new();
    ms_effect_message(&message, v->path_count > 0 ? v->path[0] : ms_span_of_text("this function"), v);
    MsLintFinding *finding = ms_lint_add(findings, "MSL116", ms_names_span(program->names, v->file), v->pos,
                                         ms_message_take_builder(arena, &message));
    MsSpan src = {0};
    for (uint32_t m = 0; m < program->user_modules; m++) {
      if (program->modules.ptr[m].file == v->file) {
        src = program->modules.ptr[m].source;
        break;
      }
    }
    attach_allow_fix(arena, finding, src, v);
  }
}

/* ---- Ordering and entry point ---- */

static int64_t compare_semantic(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsLintFinding *a = (const void *)left, *b = (const void *)right;
  int order = ms_span_compare(a->file, b->file);
  if (order == 0) order = a->pos.offset == b->pos.offset ? 0 : (a->pos.offset < b->pos.offset ? -1 : 1);
  if (order == 0) order = __builtin_strcmp(a->code, b->code);
  return order < 0 ? -1 : order > 0;
}

static int64_t compare_position(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsLintFinding *a = (const void *)left, *b = (const void *)right;
  int order = ms_span_compare(a->file, b->file);
  if (order == 0) order = a->pos.line == b->pos.line ? 0 : (a->pos.line < b->pos.line ? -1 : 1);
  if (order == 0) order = a->pos.column == b->pos.column ? 0 : (a->pos.column < b->pos.column ? -1 : 1);
  return order;
}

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
    if (!is_skipped(program, file)) ms_lint_source(arena, file, module->source, findings);
  }
  if (program->diagnostics.len == 0) {
    const size_t lexical = findings->len;
    for (uint32_t i = 0; i < program->modules.len; i++) {
      if (!is_skipped(program, ms_names_span(program->names, program->modules.ptr[i].file))) {
        ms_lint_imports(arena, program, i, findings);
        ms_lint_checks(arena, program, i, findings);
        ms_lint_matches(arena, program, i, findings);
        ms_lint_recursion(arena, program, i, findings);
        ms_lint_idioms(arena, program, i, findings);
        lint_banned(arena, program, i, config, findings);
        ms_lint_terse(arena, program, i, findings);
        ms_lint_metrics(arena, program, i, config, findings);
      }
    }
    lint_effects(arena, program, findings);
    ms_lint_project_size(arena, program, config, findings);
    if (findings->len - lexical > 1) {
      ms_sort((uint8_t *)(findings->ptr + lexical), findings->len - lexical, sizeof(MsLintFinding), compare_semantic,
              NULL);
    }
    size_t kept = lexical;
    for (size_t i = lexical; i < findings->len; i++) {
      if (!is_skipped(program, findings->ptr[i].file)) findings->ptr[kept++] = findings->ptr[i];
    }
    findings->len = kept;
  }
  ms_lint_apply_settings(arena, program, config, first, findings);
  ms_sort((uint8_t *)findings->ptr, findings->len, sizeof(MsLintFinding), compare_position, NULL);
}
