/* Owns how `ms.toml` and source comments adjust lint findings (lint.h): a rule set "off" reports nothing, a level
 * replaces its severity, and `// ms: allow <code> <reason>` in the comment block above a line drops that line's
 * finding of that rule. A reason is required; a comment without one, and a code that is no rule, are MSL155. */
#include "base/chars.h"
#include "base/message.h"
#include "tooling/lint.h"

static const char ALLOW[] = "// ms: allow ";

/* The line of `source` that starts at `at`, without its newline or carriage return. */
static MsSpan line_at(MsSpan source, size_t at) {
  size_t end = at;
  while (end < source.len && source.ptr[end] != '\n') {
    end++;
  }
  while (end > at && source.ptr[end - 1] == '\r') {
    end--;
  }
  return ms_span_of(source.ptr + at, end - at);
}

typedef enum Allowance { ALLOW_NONE, ALLOW_NO_REASON, ALLOW_GIVEN } Allowance;

/* Whether the comment `text` allows `code`. */
static Allowance allows(MsSpan text, MsSpan code) {
  text = ms_span_trim(text);
  if (!ms_span_starts_with_text(text, ALLOW)) {
    return ALLOW_NONE;
  }
  MsSpan rest = ms_span_trim(ms_span_of(text.ptr + sizeof ALLOW - 1, text.len - (sizeof ALLOW - 1)));
  size_t word = 0;
  while (word < rest.len && rest.ptr[word] != ' ' && rest.ptr[word] != '\t') {
    word++;
  }
  if (!ms_ascii_equal_fold(ms_span_of(rest.ptr, word), code)) {
    return ALLOW_NONE;
  }
  return ms_span_trim(ms_span_of(rest.ptr + word, rest.len - word)).len == 0 ? ALLOW_NO_REASON : ALLOW_GIVEN;
}

/* The offset where line `line` (1-based) of `source` starts. */
static size_t line_start(MsSpan source, size_t line) {
  size_t at = 0;
  for (size_t number = 1; number < line && at < source.len; number++) {
    while (at < source.len && source.ptr[at] != '\n') {
      at++;
    }
    at++;
  }
  return at < source.len ? at : source.len;
}

/* The comment lines directly above `line` (1-based) of `source` allow `code`; `*at_line` is the comment's line. */
static Allowance allowed_above(MsSpan source, size_t line, MsSpan code, uint32_t *at_line) {
  Allowance found = ALLOW_NONE;
  size_t end = line_start(source, line);
  for (size_t above = line; above > 1 && end > 0; above--) {
    size_t start = end - 1;
    while (start > 0 && source.ptr[start - 1] != '\n') {
      start--;
    }
    const MsSpan text = line_at(source, start);
    if (!ms_span_starts_with_text(ms_span_trim(text), "//")) {
      break;
    }
    const Allowance one = allows(text, code);
    if (one > found) {
      found = one;
      *at_line = (uint32_t)(above - 1);
    }
    end = start;
  }
  return found;
}

static MsSpan source_of(const MsCheckProgram *program, MsSpan file) {
  for (uint32_t i = 0; i < program->modules.len; i++) {
    if (ms_span_equal(ms_names_span(program->names, program->modules.ptr[i].file), file)) {
      return program->modules.ptr[i].source;
    }
  }
  return (MsSpan){0};
}

void ms_lint_apply_settings(MsArena *arena, const MsCheckProgram *program, const MsLintConfig *config,
                            size_t from, MsLintFindingList *findings) {
  for (size_t i = 0; i < config->rule_count; i++) {
    const MsLintSetting *setting = &config->rules[i];
    if (ms_lint_rule(setting->code) == NULL) {
      ms_lint_add(findings, "MSL155", ms_span_of_text("ms.toml"), setting->at,
                  ms_message_format(arena, "[lint.rules] sets %S, which is not a known MSL<code> lint rule; remove it or fix the code",
                                    setting->code));
    }
  }
  const size_t count = findings->len;
  size_t kept = from;
  for (size_t i = from; i < count; i++) {
    MsLintFinding finding = findings->ptr[i];
    MsLintLevel level = MS_LEVEL_OFF;
    const bool listed = ms_lint_config_level(config, ms_span_of_text(finding.code), &level);
    if (listed && level == MS_LEVEL_OFF) {
      continue;
    }
    if (listed) {
      finding.severity = level == MS_LEVEL_ERROR ? MS_LINT_ERROR : MS_LINT_WARNING;
    }
    uint32_t at_line = 0;
    const Allowance allowance =
        allowed_above(source_of(program, finding.file), finding.pos.line, ms_span_of_text(finding.code), &at_line);
    if (allowance == ALLOW_GIVEN) {
      continue;
    }
    findings->ptr[kept++] = finding;
    if (allowance == ALLOW_NO_REASON) {
      ms_lint_add(findings, "MSL155", finding.file, (MsPos){.offset = (uint32_t)line_start(source_of(program, finding.file), at_line), .line = at_line, .column = 1},
                  ms_message_format(arena, "`// ms: allow %s` needs a reason after the code", finding.code));
    }
  }
  /* Findings added above sit after `count`; move them down behind the kept ones. */
  for (size_t i = count; i < findings->len; i++) {
    findings->ptr[kept++] = findings->ptr[i];
  }
  findings->len = kept;
}
