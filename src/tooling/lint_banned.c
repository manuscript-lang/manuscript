/* Owns the banned-word rule of lint.h (MSL152): a word that a `[[lint.banned]]` table of ms.toml lists, found in any
 * source text or comment of the project, whatever its case, alone or as a plural, and inside `snake_case` and
 * `CamelCase` names. Without the tables the rule reports nothing. */
#include "base/chars.h"
#include "base/message.h"
#include "tooling/lint.h"

static bool is_upper(uint8_t c) { return c >= 'A' && c <= 'Z'; }
static bool is_lower(uint8_t c) { return c >= 'a' && c <= 'z'; }

/* Whether a word may start at `at`: after a non-letter, or at a capital that follows a lowercase letter (`MyGoroutine`). */
static bool starts_word(MsSpan source, size_t at) {
  return at == 0 || !ms_ascii_is_alnum(source.ptr[at - 1]) || (is_lower(source.ptr[at - 1]) && is_upper(source.ptr[at]));
}

/* Whether a word may end before `at`: at a non-letter or the next word's capital. */
static bool ends_word(MsSpan source, size_t at) {
  return at >= source.len || !ms_ascii_is_alnum(source.ptr[at]) || is_upper(source.ptr[at]);
}

/* The length of the banned `word` written at `at`, a plural (`s`, `es`) included, or 0. Case is ignored. */
static size_t word_at(MsSpan source, size_t at, MsSpan word) {
  if (at + word.len > source.len || !starts_word(source, at) ||
      !ms_ascii_equal_fold(ms_span_of(source.ptr + at, word.len), word)) {
    return 0;
  }
  const size_t end = at + word.len;
  static const char *const PLURALS[] = {"", "s", "es"};
  for (size_t i = 0; i < MS_COUNT_OF(PLURALS); i++) {
    const size_t suffix = __builtin_strlen(PLURALS[i]);
    if (end + suffix <= source.len && ms_ascii_equal_fold(ms_span_of(source.ptr + end, suffix), ms_span_of_text(PLURALS[i])) &&
        ends_word(source, end + suffix)) {
      return word.len + suffix;
    }
  }
  return 0;
}

/* A `// Internal:` comment line: code that is not for callers is written unexported, not labelled. */
static void internal_comments(MsArena *arena, MsSpan source, MsSpan file, MsLintFindingList *findings) {
  static const char MARK[] = "// Internal:";
  for (size_t at = 0; at < source.len;) {
    size_t end = at;
    while (end < source.len && source.ptr[end] != '\n') {
      end++;
    }
    MsSpan line = ms_span_of(source.ptr + at, end - at);
    size_t indent = 0;
    while (indent < line.len && (line.ptr[indent] == ' ' || line.ptr[indent] == '\t')) {
      indent++;
    }
    if (ms_span_starts_with_text(ms_span_of(line.ptr + indent, line.len - indent), MARK)) {
      ms_lint_add(findings, "MSL153", file, ms_lint_pos_at(source, at + indent),
                  ms_message_format(arena, "an `Internal:` comment marks a helper that callers should not use; "
                                           "write it as an unexported function and describe what it does"));
    }
    at = end + 1;
  }
}

void ms_lint_banned(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, const MsLintConfig *config,
                    MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  const MsSpan file = ms_names_span(program->names, module->file);
  internal_comments(arena, module->source, file, findings);
  for (size_t at = 0; at < module->source.len; at++) {
    for (size_t i = 0; i < config->banned_count; i++) {
      const MsLintBanned *banned = &config->banned[i];
      for (size_t k = 0; k < banned->word_count; k++) {
        const size_t length = word_at(module->source, at, banned->words[k]);
        if (length == 0) {
          continue;
        }
        const MsSpan written = ms_span_of(module->source.ptr + at, length);
        ms_lint_add(findings, "MSL152", file, ms_lint_pos_at(module->source, at),
                    ms_message_format(arena, "`%S` is banned in this project (lint.banned in ms.toml); %S", written,
                                      banned->message));
      }
    }
  }
}
