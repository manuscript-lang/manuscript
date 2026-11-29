/* cli/test_command.h: `ms test <input>... [selection options] [--json] [-- program arguments]`. */
#ifndef MS_CLI_TEST_COMMAND_H
#define MS_CLI_TEST_COMMAND_H

#include "base/arena.h"
#include "base/intern.h"

/* `argv` holds the arguments after the command. Returns the process status. */
int ms_test_command(int argc, char **argv);

/* Runs `ms test <target> --json` in-process, writing output/error spans into `arena`. */
int ms_test_run_json(MsArena *arena, MsSpan target, MsSpan *out_json, MsSpan *err_text);

#endif
