/* Owns the defaults and lookups of lint_config.h. */
#include "compiler/project/lint_config.h"

#include "base/chars.h"

const MsLintLimitInfo MS_LINT_LIMITS[MS_LIMIT_COUNT] = {
    [MS_LIMIT_PROJECT_LINES] = {"project_lines", 50000},
    [MS_LIMIT_FILE_LINES] = {"file_lines", 600},
    [MS_LIMIT_FUNCTION_LINES] = {"function_lines", 60},
    [MS_LIMIT_PARAMETERS] = {"parameters", 5},
    [MS_LIMIT_NESTING_DEPTH] = {"nesting_depth", 3},
    [MS_LIMIT_CYCLOMATIC] = {"cyclomatic", 10},
    [MS_LIMIT_COGNITIVE] = {"cognitive", 15},
};

MsLintConfig ms_lint_config_default(void) {
  MsLintConfig config = {0};
  for (size_t i = 0; i < MS_LIMIT_COUNT; i++) {
    config.limits[i] = MS_LINT_LIMITS[i].fallback;
  }
  return config;
}

bool ms_lint_config_level(const MsLintConfig *config, MsSpan code, MsLintLevel *level) {
  for (size_t i = 0; i < config->rule_count; i++) {
    if (ms_ascii_equal_fold(config->rules[i].code, code)) {
      *level = config->rules[i].level;
      return true;
    }
  }
  return false;
}
