/* compiler/project/lint_config.h: `[lint]` tables of ms.toml. */
#ifndef MS_PROJECT_LINT_CONFIG_H
#define MS_PROJECT_LINT_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#include "base/safe.h"
#include "compiler/syntax/pos.h"

typedef enum MsLintLimit {
  MS_LIMIT_PROJECT_LINES, MS_LIMIT_FILE_LINES, MS_LIMIT_FUNCTION_LINES, MS_LIMIT_PARAMETERS,
  MS_LIMIT_NESTING_DEPTH, MS_LIMIT_CYCLOMATIC, MS_LIMIT_COGNITIVE, MS_LIMIT_COUNT
} MsLintLimit;

typedef struct MsLintLimitInfo { const char *name; uint32_t fallback; } MsLintLimitInfo;
extern const MsLintLimitInfo MS_LINT_LIMITS[MS_LIMIT_COUNT];

typedef enum MsLintLevel { MS_LEVEL_OFF, MS_LEVEL_WARNING, MS_LEVEL_ERROR } MsLintLevel;
typedef struct MsLintSetting { MsSpan code; MsLintLevel level; MsPos at; } MsLintSetting;
typedef struct MsLintBanned { const MsSpan *words; size_t word_count; MsSpan message; MsPos at; } MsLintBanned;

typedef struct MsLintConfig {
  bool deny_warnings;
  uint32_t limits[MS_LIMIT_COUNT];
  const MsLintSetting *rules; size_t rule_count;
  const MsLintBanned *banned; size_t banned_count;
} MsLintConfig;

MsLintConfig ms_lint_config_default(void);
bool ms_lint_config_level(const MsLintConfig *config, MsSpan code, MsLintLevel *level);

#endif
