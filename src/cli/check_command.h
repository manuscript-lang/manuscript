/* cli/check_command.h: `ms check --only types` and `ms check --only lint`. */
#ifndef MS_CLI_CHECK_COMMAND_H
#define MS_CLI_CHECK_COMMAND_H

#include <stdbool.h>
#include <stdint.h>

#include "base/arena.h"
#include "base/intern.h"

/* Result of running a check phase in-process with JSON capture into `arena`. */
typedef struct MsCheckCaptured {
  int status;
  int64_t duration_ns;
  MsSpan out;
  MsSpan err;
} MsCheckCaptured;

/* Runs `ms check --only types <file.ms> [--json [--with-text]]`; `argv` holds the arguments after the command. Returns the
 * process status. */
int ms_check_types_command(int argc, char **argv);

/* Runs `ms check --only lint <targets> [--json] [--fix] [--deny-warnings]`: check, then the lint rules. */
int ms_lint_command(int argc, char **argv);

/* Runs types and (when `types_out->status == 0` and `lint_out != NULL`) lint in one shared module-graph pass. */
void ms_check_run_types_and_lint(MsArena *arena, MsSpan target, bool deny_warnings, MsCheckCaptured *types_out,
                                 MsCheckCaptured *lint_out);

#endif
