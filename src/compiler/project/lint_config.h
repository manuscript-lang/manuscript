/* compiler/project/lint_config.h: the `[lint]` tables of ms.toml, read once and passed to the lint rules. */
#ifndef MS_PROJECT_LINT_CONFIG_H
#define MS_PROJECT_LINT_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#include "base/safe.h"
#include "compiler/syntax/pos.h"

/* The measures `[lint.limits]` bounds, in the order of MS_LINT_LIMITS. */
typedef enum MsLintLimit {
  MS_LIMIT_PROJECT_LINES,
  MS_LIMIT_FILE_LINES,
  MS_LIMIT_FUNCTION_LINES,
  MS_LIMIT_PARAMETERS,
  MS_LIMIT_NESTING_DEPTH,
  MS_LIMIT_CYCLOMATIC,
  MS_LIMIT_COGNITIVE,
  MS_LIMIT_COUNT
} MsLintLimit;

typedef struct MsLintLimitInfo {
  const char *name; /* the key in `[lint.limits]` */
  uint32_t fallback; /* the limit without `[lint.limits]` */
} MsLintLimitInfo;

extern const MsLintLimitInfo MS_LINT_LIMITS[MS_LIMIT_COUNT];

typedef enum MsLintLevel { MS_LEVEL_OFF, MS_LEVEL_WARNING, MS_LEVEL_ERROR } MsLintLevel;

/* `CODE = "level"` of `[lint.rules]`. */
typedef struct MsLintSetting {
  MsSpan code;
  MsLintLevel level;
  MsPos at;
} MsLintSetting;

/* One `[[lint.banned]]` table: words no source or comment of the project may contain, and the advice for them
 * (MSL159). A word matches without regard to case, as a whole word or a plural of one. */
typedef struct MsLintBanned {
  const MsSpan *words;
  size_t word_count;
  MsSpan message;
  MsPos at;
} MsLintBanned;

typedef struct MsLintConfig {
  bool deny_warnings;
  uint32_t limits[MS_LIMIT_COUNT];
  const MsLintSetting *rules;
  size_t rule_count;
  const MsLintBanned *banned;
  size_t banned_count;
} MsLintConfig;

/* The configuration of a project with no `[lint]` tables. */
MsLintConfig ms_lint_config_default(void);

/* The level `config` sets for `code` (matched case-insensitively), or false when it sets none. */
bool ms_lint_config_level(const MsLintConfig *config, MsSpan code, MsLintLevel *level);

#endif
