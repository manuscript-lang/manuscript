/* cli/test_command.h: `ms test <input>... [selection options] [--json] [-- program arguments]`. */
#ifndef MS_CLI_TEST_COMMAND_H
#define MS_CLI_TEST_COMMAND_H

#include "base/arena.h"
#include "base/intern.h"
#include "cli/invocation.h"
#include "cli/test_document.h"
#include "tooling/checked_input.h"

/* `argv` holds the arguments after the command. Returns the process status. */
int ms_test_command(int argc, char **argv);

/* One input of `ms test` or `ms bench`: the caller fills the first group, `test_input_open` the second and
 * `test_input_build` the third. */
typedef struct TestInput {
  MsArena *arena;
  const MsInvocation *invocation;
  const MsTestOptions *options;
  MsSpan input;
  bool bench;
  MsLoadOptions load; /* the extra files; `imports_only` is set by `test_input_open` */

  MsCheckedInput checked;
  MsSpanList names; /* every test (or bench) block, `file::name` */
  bool cache_hit;   /* the names came from the link cache, so the bodies are not checked yet */
  MsSpan source_root;
  TestPlan plan;

  MsSpan folder, executable;
} TestInput;

/* Checks the input, lists its blocks and selects the plan. False when it cannot, with the failure reported (and the
 * `--json` document written) and its exit status in `*status`. Always followed by `test_input_close`. */
bool test_input_open(TestInput *in, int *status);

/* Builds the executable into a new temporary folder, from the link cache when it can. False as `test_input_open`. */
bool test_input_build(TestInput *in, int *status);

/* Removes the temporary folder and frees the input. */
void test_input_close(TestInput *in);

/* Runs `ms test <target> --json` in-process, writing output/error spans into `arena`. */
int ms_test_run_json(MsArena *arena, MsSpan target, MsSpan *out_json, MsSpan *err_text);

#endif
