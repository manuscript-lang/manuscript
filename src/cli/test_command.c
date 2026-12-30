/* Owns `ms test` (test_command.h): reads and validates the arguments, checks each input with its test files, builds
 * the test executable, plans which tests run and prints their results. */
#include "cli/test_command.h"

#include <stdio.h>

#include "base/cache.h"
#include "base/dir.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/progress.h"
#include "tooling/checked_input.h"
#include "compiler/project/project.h"
#include "tooling/diag_json.h"
#include "cli/invocation.h"
#include "driver/pipeline.h"
#include "cli/test_document.h"
#include "cli/invocation.h"
#include "cli/test_run.h"

enum { STATUS_FAILED = 1, STATUS_USAGE = 2 };

typedef TestPlan Plan;

static void print_line(MsArena *arena, const char *format, MsSpan a, MsSpan b) {
  test_print(stdout, ms_message_format(arena, format, a, b));
}

static void print_outcome(MsArena *arena, MsSpan name, const TestOutcome *outcome, bool verbose) {
  test_print(stdout, outcome->output);
  switch (outcome->kind) {
  case TEST_PASSED:
    if (verbose) {
      print_line(arena, "PASS %S\n", name, (MsSpan){0});
    }
    break;
  case TEST_SKIPPED:
    print_line(arena, "SKIP %S: %S\n", name, outcome->message);
    break;
  case TEST_NOT_RUN:
    print_line(arena, "NOT RUN %S: %S\n", name, outcome->message);
    break;
  case TEST_FAILED:
    print_line(arena, "FAIL %S: %S\n", name, outcome->message);
    break;
  }
}

typedef struct Totals {
  size_t failed, skipped, not_run, planned, passed;
  DocumentCase *rows; /* each planned test, in plan order, one run after another for `--repeat` */
  size_t available;
  int64_t nanos;
} Totals;

static const char *status_name(TestKind kind) {
  switch (kind) {
  case TEST_PASSED: return "passed";
  case TEST_SKIPPED: return "skipped";
  case TEST_NOT_RUN: return "not_run";
  case TEST_FAILED: return "failed";
  }
  return "failed";
}

static void print_summary(MsArena *arena, const Totals *t, bool filtered) {
  if (t->planned == 0 && !filtered) {
    print_line(arena, "no test blocks found: add test blocks to test.ms or *_test.ms files in the project, or pass a "
                      ".ms file\n",
               (MsSpan){0}, (MsSpan){0});
  }
  test_print_summary("tests", t->planned - t->not_run, t->failed, t->skipped, t->not_run);
}

/* Prints each planned test in order with its outcome; `--fail-fast` stops at the first failure. */
static Totals report(MsArena *arena, const MsSpanList *names, const Plan *plan, size_t repeat, bool fail_fast, bool verbose,
                     TestEntryList *results) {
  Totals totals = {.planned = plan->count * repeat, .available = names->len};
  totals.rows = MS_ARENA_NEW_ARRAY(arena, DocumentCase, plan->count * repeat + 1);
  for (size_t p = 0; p < plan->count * repeat; p++) {
    totals.rows[p] = (DocumentCase){.name = names->ptr[plan->selected[p % plan->count]], .status = "not_run"};
  }
  for (size_t round = 0; round < repeat; round++) {
    for (size_t p = 0; p < plan->count; p++) {
      const size_t index = plan->selected[p];
      if (verbose) {
        print_line(arena, "RUN %S\n", names->ptr[index], (MsSpan){0});
      }
      TestEntry *entry = test_entry_take(results, index);
      const TestOutcome missing = {.kind = TEST_FAILED, .message = ms_span_of_text("the test reported no result")};
      const TestOutcome *outcome = entry != NULL ? &entry->outcome : &missing;
      print_outcome(arena, names->ptr[index], outcome, verbose);
      totals.passed += outcome->kind == TEST_PASSED;
      totals.nanos += outcome->nanos;
      totals.rows[round * plan->count + p] = (DocumentCase){.name = names->ptr[index], .failure = outcome->message, .fault = outcome->fault,
                                                            .status = status_name(outcome->kind), .nanos = outcome->nanos};
      totals.failed += outcome->kind == TEST_FAILED;
      totals.skipped += outcome->kind == TEST_SKIPPED;
      totals.not_run += outcome->kind == TEST_NOT_RUN;
      if (totals.failed > 0 && fail_fast) {
        totals.not_run += (plan->count - p - 1) + (repeat - round - 1) * plan->count;
        return totals;
      }
    }
  }
  return totals;
}

/* The document of a run that did not execute anything: the cases are listed or none were selected. */
static void finish_unrun(const TestJob *job, const Plan *plan, const char *reason, int status) {
  DocumentCase *rows = MS_ARENA_NEW_ARRAY(job->arena, DocumentCase, plan->count + 1);
  for (size_t p = 0; p < plan->count; p++) {
    rows[p] = (DocumentCase){.name = job->names->ptr[plan->selected[p]], .status = "not_run"};
  }
  TestDocument document = {.listed = job->options->list, .repeat = 1, .has_shuffle = job->options->shuffled,
                           .shuffle_seed = job->options->shuffle_seed, .source_root = job->source_root, .cases = rows,
                           .count = plan->count, .available = job->names->len, .reason = ms_span_of_text(reason),
                           .exit_code = status, .completed = true};
  test_document_finish(&document);
}

static int run_plan(MsArena *arena, const TestJob *job, Plan *plan) {
  const MsTestOptions *options = job->options;
  if (options->shuffled) {
    test_plan_shuffle(plan, options->shuffle_seed);
    test_print(stdout, ms_message_format(arena, "shuffle seed: %d\n", options->shuffle_seed));
  }
  const bool filtered = options->filter.len > 0 || options->names.len > 0 || options->matching.len > 0 || options->exclude.len > 0;
  if (plan->count == 0 && filtered) {
    test_print(stdout, ms_message_format(arena, "no tests match selection (%z tests available); use --list to find full "
                                                "module::name identities\n",
                                         (size_t)job->names->len));
    finish_unrun(job, plan, "no_match", STATUS_FAILED);
    return STATUS_FAILED;
  }
  if (options->list) {
    for (size_t p = 0; p < plan->count; p++) {
      print_line(arena, "%S\n", job->names->ptr[plan->selected[p]], (MsSpan){0});
    }
    finish_unrun(job, plan, "listed", 0);
    return 0;
  }
  TestEntryList results = {0};
  for (size_t round = 0; round < options->repeat && plan->count > 0; round++) {
    test_run_all(job, plan->selected, plan->count, &results);
  }
  const Totals totals = report(arena, job->names, plan, options->repeat, options->fail_fast, options->verbose, &results);
  print_summary(arena, &totals, filtered);
  test_entry_list_free(&results);
  const int status = totals.failed > 0 ? STATUS_FAILED : 0;
  const char *reason = totals.planned == 0 ? "no_tests" : totals.failed > 0 && options->fail_fast ? "fail_fast" : "";
  TestDocument document = {.repeat = options->repeat, .has_shuffle = options->shuffled,
                           .shuffle_seed = options->shuffle_seed, .source_root = job->source_root, .cases = totals.rows,
                           .count = plan->count * options->repeat, .available = totals.available, .exit_code = status,
                           .reason = ms_span_of_text(reason), .nanos = totals.nanos, .completed = true};
  test_document_finish(&document);
  return status;
}

static int fail_compile(const TestInput *in) {
  if (!test_capturing()) {
    return ms_checked_input_report(&in->checked);
  }
  TestDocument document = {.bench = in->bench, .source_root = ms_checked_input_source_root(in->arena, &in->checked, in->input),
                           .exit_code = STATUS_FAILED, .reason = ms_span_of_text("compile_error"),
                           .diagnostics = ms_checked_input_diagnostics_json(in->arena, &in->checked)};
  test_document_finish(&document);
  return STATUS_FAILED;
}

/* The link-cache request of the input's executable; `output` is empty to only probe. */
static MsLinkCacheRequest cache_request(const TestInput *in, MsSpan output) {
  const MsInvocation *invocation = in->invocation;
  return (MsLinkCacheRequest){
      .graph = &in->checked.graph,
      .source_path = ms_pipeline_source_path(&in->checked.graph, ms_pipeline_graph_entry_index(&in->checked.graph)),
      .build_type = invocation->build_type, .output = output,
      .link = invocation->link.ptr, .link_count = invocation->link.len,
      .static_libc = invocation->static_libc, .cpu = invocation->cpu, .tests = true, .temporary = true, .bench = in->bench,
      .count_ops = in->bench && in->options->ops, .profile = in->bench && in->options->profile};
}

bool test_input_open(TestInput *in, int *status) {
  MsArena *arena = in->arena;
  in->checked = (MsCheckedInput){0};
  ms_progress_begin(in->invocation->json);
  in->load.imports_only = ms_cache_mode_from_env() == MS_CACHE_ON;
  if (!ms_checked_input_load_graph(arena, &in->checked, in->input, MS_INPUT_TESTS, &in->load)) {
    ms_progress_end();
    *status = fail_compile(in);
    return false;
  }
  const MsLinkCacheRequest probe = cache_request(in, (MsSpan){0});
  in->cache_hit = ms_pipeline_probe_test_names(&probe, arena, &in->names);
  if (!in->cache_hit) {
    if (!ms_checked_input_finish_check(arena, &in->checked, MS_INPUT_TESTS, &in->load)) {
      ms_progress_end();
      *status = fail_compile(in);
      return false;
    }
    ms_checked_input_test_names(arena, &in->checked, in->bench, &in->names);
  }
  in->source_root = ms_checked_input_source_root(arena, &in->checked, in->input);
  MsSpan error = {0};
  if (test_plan_select(arena, &in->names, in->options, in->bench ? "bench" : "test", &in->plan, &error)) {
    return true;
  }
  ms_progress_end();
  test_print(stderr, ms_message_format(arena, "%S\n", error));
  if (test_capturing()) {
    MsStrBuild entry = ms_strbuild_new();
    test_document_diagnostic(&entry, "execution", error, ms_span_of_text(""), 0);
    TestDocument document = {.bench = in->bench, .source_root = in->source_root, .exit_code = STATUS_FAILED,
                             .reason = ms_span_of_text("no_match"),
                             .diagnostics = ms_arena_copy(arena, ms_strbuild_span(&entry))};
    ms_strbuild_free(&entry);
    test_document_finish(&document);
  }
  *status = STATUS_FAILED;
  return false;
}

bool test_input_build(TestInput *in, int *status) {
  MsArena *arena = in->arena;
  const MsInvocation *invocation = in->invocation;
  MsString temp = ms_temp_dir();
  MsString directory = ms_string_empty();
  const bool made = ms_dir_make_temp(ms_string_span(&temp), ms_span_of_text(in->bench ? "manuscript-bench-" : "manuscript-test-"),
                                     &directory);
  in->folder = made ? ms_arena_copy(arena, ms_string_span(&directory)) : (MsSpan){0};
  ms_string_release(&directory);
  ms_string_release(&temp);
  if (!made) {
    ms_progress_end();
    *status = test_fail_early(arena, in->source_root, in->input, in->bench, "execution",
                              ms_span_of_text("cannot create a temporary directory"));
    return false;
  }
  in->executable = ms_message_format(arena, MS_TEMP_PROGRAM, in->folder, (MsSpan){0});
  MsSpan error = {0};
  bool built = false;
  if (in->cache_hit) {
    const MsLinkCacheRequest cached = cache_request(in, in->executable);
    built = ms_pipeline_try_link_cached(&cached, &error);
    if (!built && error.len == 0) {
      /* The cached objects are gone: check the bodies and build in full. */
      if (!ms_checked_input_finish_check(arena, &in->checked, MS_INPUT_TESTS, &in->load)) {
        ms_progress_end();
        *status = fail_compile(in);
        return false;
      }
      in->cache_hit = false;
    }
  }
  if (!built && error.len == 0) {
    const MsLinkRequest request = {.program = &in->checked.program, .entry = in->checked.entry,
                                   .source_path = ms_pipeline_source_path(&in->checked.graph, in->checked.entry),
                                   .graph = &in->checked.graph,
                                   .build_type = invocation->build_type, .output = in->executable,
                                   .link = invocation->link.ptr, .link_count = invocation->link.len,
                                   .static_libc = invocation->static_libc, .cpu = invocation->cpu, .temporary = true, .tests = true,
                                   .bench = in->bench, .count_ops = in->bench && in->options->ops,
                                   .profile = in->bench && in->options->profile,
                                   .test_names = in->names.ptr, .test_name_count = in->names.len};
    built = ms_pipeline_link(&request, &error);
  }
  ms_progress_end();
  if (!built) {
    *status = test_fail_early(arena, in->source_root, in->input, in->bench, "build", error);
  }
  return built;
}

void test_input_close(TestInput *in) {
  ms_progress_end();
  if (in->folder.len > 0) {
    ms_path_remove_tree(in->folder);
  }
  ms_span_list_free(&in->names);
  ms_checked_input_free(&in->checked);
}

/* Checks `input`, builds its tests and runs the plan. */
static int test_input(MsArena *arena, const MsInvocation *invocation, MsSpan input, const MsSpanList *extras) {
  const MsTestOptions options = invocation->test;
  TestInput in = {.arena = arena, .invocation = invocation, .options = &options, .input = input,
                  .load = {.extra_files = extras == NULL ? NULL : extras->ptr, .extra_count = extras == NULL ? 0 : extras->len}};
  int status = 0;
  if (test_input_open(&in, &status)) {
    TestJob job = {.arena = arena, .names = &in.names, .options = &options, .source_root = in.source_root};
    if (options.list || in.plan.count == 0) {
      status = run_plan(arena, &job, &in.plan);
    } else if (test_input_build(&in, &status)) {
      job.executable = in.executable;
      job.working = ms_checked_input_working_directory(arena, &in.checked, input);
      status = run_plan(arena, &job, &in.plan);
    }
  }
  test_input_close(&in);
  return status;
}

static bool is_manifest(MsSpan path) {
  return ms_span_is_text(ms_path_file_name(path), "ms.toml");
}

static int test_targets(MsArena *arena, const MsInvocation *invocation) {
  const MsSpanList *targets = &invocation->targets;
  bool members = targets->len > 1;
  for (size_t i = 0; i < targets->len; i++) {
    members = members && is_manifest(targets->ptr[i]);
  }
  if (targets->len > 1 && !members) {
    /* Several files: the first is the input, and the rest are built into the same executable. */
    const MsSpanList more = {.ptr = targets->ptr + 1, .len = targets->len - 1};
    return test_input(arena, invocation, targets->ptr[0], &more);
  }
  const bool batch = members && test_capturing();
  if (batch) {
    test_document_batch_begin();
  }
  int status = 0;
  for (size_t i = 0; i < targets->len; i++) {
    if (members) {
      test_print(stderr, ms_message_format(arena, "ms: testing %S\n", targets->ptr[i], (MsSpan){0}));
    }
    const int result = test_input(arena, invocation, targets->ptr[i], NULL);
    status = result > status ? result : status;
  }
  if (batch) {
    test_document_batch_end();
  }
  return status;
}

int ms_test_command(int argc, char **argv) {
  MsArena arena = ms_arena_new();
  MsInvocation invocation = {0};
  int status = ms_invocation_parse(&arena, "test", argc, argv, &invocation);
  MsStrBuild captured = ms_strbuild_new();
  if (status == 0 && !test_selection_valid(&arena, &invocation.test)) {
    status = STATUS_USAGE;
  } else if (status == 0) {
    test_output_capture(invocation.json ? &captured : NULL);
    status = test_targets(&arena, &invocation);
    test_output_capture(NULL);
  }
  ms_strbuild_free(&captured);
  ms_invocation_free(&invocation);
  ms_arena_free(&arena);
  return status;
}

int ms_test_run_json(MsArena *arena, MsSpan target, MsSpan *out_json, MsSpan *err_text) {
  MsArena scratch = ms_arena_new();
  const MsSpan resolved = ms_arena_copy(&scratch, target);
  MsInvocation invocation = {.command = ms_span_of_text("test"),
                             .filename = resolved,
                             .json = true,
                             .test = {.repeat = 1, .timeout_ms = MS_TEST_DEFAULT_TIMEOUT_MS, .fail_over = 3.0}};
  MsSpanList members = {0};
  MsProjectError error = {0};
  bool root = false;
  int status = 0;
  MsStrBuild doc = ms_strbuild_new();
  MsStrBuild err = ms_strbuild_new();
  MsStrBuild captured = ms_strbuild_new();
  if (!ms_project_workspace_members(&scratch, resolved, &members, &root, &error)) {
    const MsSpan msg = ms_project_error_text(&scratch, &error);
    ms_strbuild_printf(&err, "ms test: %.*s\n", (int)msg.len, (const char *)msg.ptr);
    status = STATUS_FAILED;
  } else {
    if (root) {
      for (size_t i = 0; i < members.len; i++) {
        ms_span_list_push(&invocation.targets, members.ptr[i]);
      }
      if (members.len > 0) {
        invocation.filename = members.ptr[0];
      }
    } else {
      ms_span_list_push(&invocation.targets, resolved);
    }
    test_output_capture(&captured);
    test_document_capture(&doc);
    test_error_capture(&err);
    status = test_targets(&scratch, &invocation);
    test_error_capture(NULL);
    test_document_capture(NULL);
    test_output_capture(NULL);
  }
  *out_json = ms_arena_copy(arena, ms_strbuild_span(&doc));
  *err_text = ms_arena_copy(arena, ms_strbuild_span(&err));
  ms_span_list_free(&members);
  ms_strbuild_free(&captured);
  ms_strbuild_free(&err);
  ms_strbuild_free(&doc);
  ms_invocation_free(&invocation);
  ms_arena_free(&scratch);
  return status;
}
