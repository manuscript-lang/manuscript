/* Owns the banned-word rule of lint.h (MSL147): a whole word that `[lint.banned]` in ms.toml lists, found in any
 * source text or comment of the project. Without the table the rule reports nothing. */
#include "base/chars.h"
#include "base/message.h"
#include "tooling/lint.h"

static bool word_at(MsSpan source, size_t at, MsSpan word) {
  if (at + word.len > source.len || !ms_span_equal(ms_span_of(source.ptr + at, word.len), word)) {
    return false;
  }
  const bool before = at > 0 && ms_ascii_is_ident(source.ptr[at - 1]);
  const bool after = at + word.len < source.len && ms_ascii_is_ident(source.ptr[at + word.len]);
  return !before && !after;
}

void ms_lint_banned(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, const MsLintConfig *config,
                    MsLintFindingList *findings) {
  if (config->banned_count == 0) {
    return;
  }
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  const MsSpan file = ms_names_span(program->names, module->file);
  for (size_t at = 0; at < module->source.len; at++) {
    if (at > 0 && ms_ascii_is_ident(module->source.ptr[at - 1])) {
      continue;
    }
    for (size_t i = 0; i < config->banned_count; i++) {
      const MsLintBanned *banned = &config->banned[i];
      if (word_at(module->source, at, banned->word)) {
        ms_lint_add(findings, "MSL147", file, ms_lint_pos_at(module->source, at),
                    ms_message_format(arena, "`%S` is banned in this project (lint.banned in ms.toml); %S", banned->word,
                                      banned->advice));
      }
    }
  }
}
