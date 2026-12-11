/* cli/test_run.h: running the test executable and reading its records. The protocol is documented in
 * src/stdlib/internal/test/runner.ms. */
#ifndef MS_CLI_TEST_RUN_H
#define MS_CLI_TEST_RUN_H

#include "base/arena.h"
#include "base/intern.h"
#include "base/list.h"
#include "cli/invocation.h"

typedef enum TestKind { TEST_PASSED, TEST_NOT_RUN, TEST_SKIPPED, TEST_FAILED } TestKind;

/* How one test ended, what it printed and how long it took. */
typedef struct TestOutcome {
  TestKind kind;
  MsSpan message; /* the failure (with its site), the skip reason, or why it did not run */
  MsSpan output;
  MsSpan fault; /* the `fault` object of a faulted test, or empty */
  int64_t nanos;
} TestOutcome;

/* What to run: the executable, where, and which tests (`indices`) of the `names` (`file::name`). */
typedef struct TestJob {
  MsArena *arena;
  MsSpan executable, working;
  MsSpan source_root; /* the directory the `--json` document names */
  const MsSpanList *names;
  const MsTestOptions *options;
} TestJob;

typedef struct TestEntry {
  size_t index;
  TestOutcome outcome;
  bool taken;
} TestEntry;

MS_LIST_DEFINE(TestEntryList, test_entry_list, TestEntry)

/* The outcomes of running `indices`, one run of the executable after another until each test has one. The standard
 * output the program wrote outside the tests goes to stdout. */
/* The `MS_TEST_*` and `MS_BENCH_*` variables the test executable reads for the options that are set: the one place the
 * protocol (src/stdlib/internal/test/runner.ms) meets the command line. */
void test_options_env(MsArena *arena, const MsTestOptions *options, MsSpanList *env);

void test_run_all(const TestJob *job, const size_t *indices, size_t count, TestEntryList *results);

/* The first outcome of test `index` not yet taken, or NULL. */
TestEntry *test_entry_take(TestEntryList *results, size_t index);

#endif
