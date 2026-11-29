/* Driver: `ms fmt`, the source formatter command. */
#ifndef MS_CLI_FMT_COMMAND_H
#define MS_CLI_FMT_COMMAND_H

#include "base/arena.h"
#include "base/intern.h"

/* Runs `ms fmt` over the arguments after the command name; returns the process exit status. Targets are
 * .ms files; directories and ms.toml are not supported yet. */
int ms_fmt_command(int argc, char **argv);

/* Runs `ms fmt <target> --check --json` in-process, writing output/error spans into `arena`. */
int ms_fmt_run_check_json(MsArena *arena, MsSpan target, MsSpan *out_json, MsSpan *err_text);

#endif
