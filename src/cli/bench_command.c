/* Owns `ms bench` (bench_command.h): reads the arguments, checks the input with its bench files, selects and plans the
 * bench blocks, builds the executable and runs each bench in its own process. */
#include "cli/files.h"
#include "cli/bench_command.h"

#include <stdio.h>

#include "base/file.h"
#include "base/float_parse.h"
#include "base/message.h"
#include "base/path.h"
#include "base/process.h"
#include "tooling/checked_input.h"
#include "cli/fault_record.h"
#include "cli/invocation.h"
#include "cli/test_run.h"
#include "tooling/json_value.h"
#include "driver/pipeline.h"
#include "cli/test_command.h"
#include "cli/test_document.h"
#include "cli/invocation.h"
#include "cli/test_records.h"
#include "cli/files.h"

enum { STATUS_FAILED = 1, STATUS_USAGE = 2, DEFAULT_BENCH_TIMEOUT_MS = 600000, NANOS_PER_MS = 1000000 };

/* The counters a baseline compares: work done, not time, so a loaded machine does not flake. */
static const char *const WORK_COUNTERS[] = {"mir_ops", "allocations", "allocated_bytes"};

static void print_line(MsArena *arena, const char *format, MsSpan a, MsSpan b) {
  test_print(stdout, ms_message_format(arena, format, a, b));
}

/* The number at `key` of an object, or NaN. */
static double number_of(const MsJson *object, const char *key) {
  const MsJson *member = ms_json_member(object, key);
  double value = 0;
  if (member != NULL && member->kind == MS_JSON_NUMBER && ms_parse_float(member->text, &value) == MS_PARSE_FLOAT_OK) {
    return value;
  }
  return __builtin_nan("");
}

static bool is_whole_double(double value) {
  return value == value && value >= -9223372036854775808.0 && value < 9223372036854775808.0 &&
         value == (double)(int64_t)value;
}

/* A whole-number member, or 0. */
static int64_t whole_of(const MsJson *object, const char *key) {
  const double value = number_of(object, key);
  return is_whole_double(value) ? (int64_t)value : 0;
}

/* A duration given in nanoseconds with a fitting unit: `12.3 ns`, `4.56 µs`, `7.89 ms`, `1.23 s`. */
static void format_ns(MsStrBuild *out, double nanos) {
  const char *unit = "s";
  double value = nanos / 1e9;
  if (nanos != nanos) {
    ms_strbuild_append_text(out, "NaN s");
    return;
  }
  if (nanos < 1e3) {
    value = nanos;
    unit = "ns";
  } else if (nanos < 1e6) {
    value = nanos / 1e3;
    unit = "\xC2\xB5s";
  } else if (nanos < 1e9) {
    value = nanos / 1e6;
    unit = "ms";
  }
  char text[64];
  (void)snprintf(text, sizeof text, "%.3f %s", value, unit);
  ms_strbuild_append_text(out, text);
}

/* A per-operation count: whole numbers print as integers, fractions with two decimals. */
static void count_text(MsStrBuild *out, double value) {
  char text[64];
  (void)snprintf(text, sizeof text, is_whole_double(value) ? "%.0f" : "%.2f", value);
  ms_strbuild_append_text(out, text);
}

/* The one-line summary of a bench's statistics. */
static MsSpan describe_stats(MsArena *arena, const MsJson *stats) {
  MsStrBuild out = ms_strbuild_new();
  format_ns(&out, number_of(stats, "median_ns"));
  ms_strbuild_append_text(&out, "/op median (min ");
  format_ns(&out, number_of(stats, "min_ns"));
  ms_strbuild_append_text(&out, ", mean ");
  format_ns(&out, number_of(stats, "mean_ns"));
  ms_strbuild_append_text(&out, ", max ");
  format_ns(&out, number_of(stats, "max_ns"));
  ms_strbuild_append_text(&out, ", stddev ");
  format_ns(&out, number_of(stats, "stddev_ns"));
  ms_strbuild_printf(&out, "; %lld iterations x %lld samples; cpu ", (long long)whole_of(stats, "iterations"),
                     (long long)whole_of(stats, "samples"));
  format_ns(&out, number_of(stats, "cpu_ns"));
  ms_strbuild_append_text(&out, "/op");
  const double ops = number_of(stats, "mir_ops");
  if (ops > 0) {
    ms_strbuild_append_text(&out, "; ");
    count_text(&out, ops);
    ms_strbuild_append_text(&out, " MIR ops");
  }
  if (ms_json_member(stats, "allocations") != NULL) {
    ms_strbuild_append_text(&out, "; ");
    count_text(&out, number_of(stats, "allocations"));
    ms_strbuild_append_text(&out, " allocs, ");
    count_text(&out, number_of(stats, "allocated_bytes"));
    ms_strbuild_append_text(&out, " bytes per op");
  }
  ms_strbuild_append_byte(&out, ')');
  const MsSpan text = ms_message_take_builder(arena, &out);
  return text;
}

/* The statistics object of the last `MSBENCH` line, or NULL. */
static const MsJson *measurement(MsArena *arena, MsSpan printed) {
  MsSpan found = {0};
  size_t at = 0;
  while (at < printed.len) {
    size_t end = at;
    while (end < printed.len && printed.ptr[end] != '\n') {
      end++;
    }
    const MsSpan line = ms_span_of(printed.ptr + at, end - at);
    if (ms_span_starts_with_text(line, "MSBENCH ")) {
      found = ms_span_of(line.ptr + 8, line.len - 8);
    }
    at = end + 1;
  }
  return found.len == 0 ? NULL : ms_json_parse(arena, found);
}

static MsSpan trim_end(MsSpan text) {
  while (text.len > 0 && (text.ptr[text.len - 1] == '\n' || text.ptr[text.len - 1] == '\r')) {
    text.len--;
  }
  return text;
}

/* A limit a `Duration`: `600s`, `100ms`, `1.5s`. */
static MsSpan describe_limit(MsArena *arena, int64_t ms) {
  if (ms < 1000) {
    return ms_message_format(arena, "%zms", (size_t)ms);
  }
  char text[32];
  int length = snprintf(text, sizeof text, "%lld.%03lld", (long long)(ms / 1000), (long long)(ms % 1000));
  while (text[length - 1] == '0') {
    length--;
  }
  if (text[length - 1] == '.') {
    length--;
  }
  text[length++] = 's';
  return ms_arena_copy(arena, ms_span_of((const uint8_t *)text, (size_t)length));
}

/* What one bench's process did. */
typedef struct Outcome {
  bool measured;
  MsSpan message;
  MsSpan fault; /* the `fault` object of a bench that faulted, or empty */
  const MsJson *stats;
} Outcome;

typedef struct Limit {
  uint64_t began_ms, limit_ms;
  bool expired;
} Limit;

static bool past_limit(void *context) {
  Limit *limit = context;
  limit->expired = limit->expired || (limit->limit_ms > 0 && clock_now_ms() - limit->began_ms >= limit->limit_ms);
  return limit->expired;
}

/* Runs bench `index` in its own process: only its statistics are kept, since its own output would repeat once per
 * iteration. */
static Outcome run_one(MsArena *arena, MsSpan executable, MsSpan working, const MsTestOptions *options, size_t index,
                       size_t total, MsSpan folder, size_t round) {
  const MsSpan printed = ms_message_format(arena, "%S/bench-stdout-%z", folder, round);
  const MsSpan errors = ms_message_format(arena, "%S/bench-stderr-%z", folder, round);
  const MsSpan results = ms_message_format(arena, "%S/bench-results-%z", folder, round);
  MsSpanList env = {0};
  ms_span_list_push(&env, ms_message_format(arena, "MS_TEST_SELECT=%z", index));
  ms_span_list_push(&env, ms_message_format(arena, "MS_TEST_RESULTS=%S", results, (MsSpan){0}));
  test_options_env(arena, options, &env);
  MsSpanList argv = {0};
  ms_span_list_push(&argv, executable);
  for (size_t i = 0; i < options->program.len; i++) {
    ms_span_list_push(&argv, options->program.ptr[i]);
  }
  Limit limit = {.began_ms = clock_now_ms(), .limit_ms = (uint64_t)options->timeout_ms};
  const MsProcessSpec spec = {.argv = argv.ptr, .argc = argv.len, .directory = working, .env = env.ptr, .envc = env.len,
                              .log_path = printed, .error_path = errors, .supervise = past_limit,
                              .supervise_context = &limit};
  MsStrBuild why = ms_strbuild_new();
  int status = 0;
  (void)fflush(stdout);
  Outcome outcome = {0};
  const bool started = ms_process_run(&spec, &status, &why);
  const MsSpan text = trim_end(ms_cli_read_text(arena, errors));
  if (!started) {
    outcome.message = ms_arena_copy(arena, ms_strbuild_span(&why));
  } else if (limit.expired) {
    outcome.message = ms_message_format(arena, "timed out after %S; the test was cancelled (use --timeout to change the "
                                               "limit, 0 disables it)", describe_limit(arena, options->timeout_ms));
  } else if (status == 0) {
    if (text.len > 0) {
      test_print(stderr, ms_message_format(arena, "%S\n", text));
    }
    const MsSpan written = ms_cli_read_text(arena, results);
    outcome.stats = measurement(arena, written);
    outcome.measured = outcome.stats != NULL;
    if (!outcome.measured) {
      outcome.message = ms_span_of_text("the bench reported no statistics");
      /* A faulting bench is caught by the test runner, which reports the fault in the results. */
      TestRecords records;
      test_records_init(&records, arena, total, total);
      test_records_read(&records, written);
      for (size_t file = 0; file < total; file++) {
        if (records.faulted[file]) {
          outcome.message = records.fault_message[file];
          outcome.fault = records.fault_object[file];
          break;
        }
      }
      test_entry_list_free(&records.results);
    }
  } else if (text.len > 0) {
    outcome.message = text;
  } else {
    outcome.message = status < 0 ? ms_span_of_text("test process was terminated by a signal")
                                 : ms_message_format(arena, "test process exited with status %z", (size_t)status);
  }
  ms_strbuild_free(&why);
  ms_span_list_free(&env);
  ms_span_list_free(&argv);
  return outcome;
}

/* The `benches` array of the `--baseline` result at `path`, or NULL with the reason on stderr. */
static const MsJson *read_baseline(MsArena *arena, MsSpan path) {
  MsBytes bytes = {0};
  if (!ms_file_read(path, &bytes)) {
    test_print(stderr, ms_message_format(arena, "cannot read --baseline %S; check that the file exists and can be read\n", path,
                                         (MsSpan){0}));
    return NULL;
  }
  const MsJson *baseline = ms_json_parse(arena, ms_arena_copy(arena, ms_bytes_span(&bytes)));
  ms_bytes_free(&bytes);
  if (baseline == NULL) {
    test_print(stderr, ms_message_format(arena, "--baseline %S is not the JSON that `ms bench --json` writes\n", path,
                                         (MsSpan){0}));
    return NULL;
  }
  const MsJson *earlier = ms_json_member(baseline, "benches");
  if (earlier == NULL || earlier->kind != MS_JSON_ARRAY) {
    test_print(stderr, ms_message_format(arena, "--baseline %S has no benches; save `ms bench --json` output\n", path,
                                         (MsSpan){0}));
    return NULL;
  }
  return earlier;
}

/* Compares the work counters of every measured bench with the `--baseline` result and reports each one that rose by
 * more than `--fail-over` percent. `*regressed` says whether any did; false when the baseline cannot be read. */
static bool check_baseline(MsArena *arena, const MsTestOptions *options, const DocumentCase *cases, size_t count,
                           bool *regressed) {
  const MsJson *earlier = read_baseline(arena, options->baseline);
  if (earlier == NULL) {
    return false;
  }
  const double bound = options->fail_over;
  for (size_t c = 0; c < count; c++) {
    const DocumentCase *now = &cases[c];
    if (now->stats == NULL) {
      continue;
    }
    const MsJson *before = NULL;
    for (size_t i = 0; i < earlier->count && before == NULL; i++) {
      const MsJson *name = ms_json_member(earlier->items[i], "name");
      if (name != NULL && name->kind == MS_JSON_STRING && ms_span_equal(name->text, now->name)) {
        before = ms_json_member(earlier->items[i], "stats");
      }
    }
    if (before == NULL) {
      print_line(arena, "NEW %S: not in the baseline\n", now->name, (MsSpan){0});
      continue;
    }
    for (size_t k = 0; k < sizeof WORK_COUNTERS / sizeof WORK_COUNTERS[0]; k++) {
      const double was = number_of(before, WORK_COUNTERS[k]);
      const double is = number_of(now->stats, WORK_COUNTERS[k]);
      if (was != was || is != is) {
        continue;
      }
      /* A counter that was zero may rise by up to one before it counts. */
      const double allowed = was * (1.0 + bound / 100.0) + (was == 0.0 ? 1.0 : 0.0);
      if (is > allowed) {
        *regressed = true;
        MsStrBuild line = ms_strbuild_new();
        ms_strbuild_printf(&line, "REGRESSED %.*s: %s ", (int)now->name.len, (const char *)now->name.ptr, WORK_COUNTERS[k]);
        count_text(&line, was);
        ms_strbuild_append_text(&line, " -> ");
        count_text(&line, is);
        char shown[64];
        (void)snprintf(shown, sizeof shown, bound == (double)(long long)bound ? " (over the %.0f%% bound)\n"
                                                                              : " (over the %g%% bound)\n", bound);
        ms_strbuild_append_text(&line, shown);
        test_print(stdout, ms_strbuild_span(&line));
        ms_strbuild_free(&line);
      }
    }
  }
  return true;
}

typedef struct Run {
  const TestInput *in;
  TestDocument *document;
  MsSpan working;
} Run;

static void append_padded(MsStrBuild *out, MsSpan text, size_t width, bool left_align) {
  if (left_align) ms_strbuild_append(out, text);
  for (size_t pad = text.len; pad < width; pad++) ms_strbuild_append_byte(out, ' ');
  if (!left_align) ms_strbuild_append(out, text);
}

/* Prints the per-function profile breakdown when `--profile` produced one. */
static void print_profile_table(const MsJson *stats) {
  const MsJson *profile = ms_json_member(stats, "profile");
  if (profile == NULL || profile->kind != MS_JSON_ARRAY || profile->count == 0) return;
  size_t name_width = 8; /* "function" */
  for (size_t i = 0; i < profile->count; i++) {
    const MsJson *nm = ms_json_member(profile->items[i], "name");
    if (nm != NULL && nm->kind == MS_JSON_STRING && nm->text.len > name_width) name_width = nm->text.len;
  }
  if (name_width > 48) name_width = 48;
  static const char *const HEADERS[5] = {"calls", "mir_ops", "allocs", "bytes", "clones"};
  static const char *const KEYS[5] = {"calls", "mir_ops", "allocations", "allocated_bytes", "clones"};
  static const size_t WIDTHS[5] = {10, 12, 10, 12, 10};
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append_text(&out, "  ");
  append_padded(&out, ms_span_of_text("function"), name_width, true);
  for (size_t k = 0; k < 5; k++) {
    ms_strbuild_append_byte(&out, ' ');
    append_padded(&out, ms_span_of_text(HEADERS[k]), WIDTHS[k], false);
  }
  ms_strbuild_append_byte(&out, '\n');
  for (size_t i = 0; i < profile->count; i++) {
    const MsJson *row = profile->items[i];
    const MsJson *nm = ms_json_member(row, "name");
    const MsSpan name = nm != NULL && nm->kind == MS_JSON_STRING ? nm->text : ms_span_of_text("<unknown>");
    ms_strbuild_append_text(&out, "  ");
    append_padded(&out, name, name_width, true);
    for (size_t k = 0; k < 5; k++) {
      MsStrBuild cell = ms_strbuild_new();
      count_text(&cell, number_of(row, KEYS[k]));
      ms_strbuild_append_byte(&out, ' ');
      append_padded(&out, ms_strbuild_span(&cell), WIDTHS[k], false);
      ms_strbuild_free(&cell);
    }
    ms_strbuild_append_byte(&out, '\n');
  }
  test_print(stdout, ms_strbuild_span(&out));
  ms_strbuild_free(&out);
}

/* Runs each planned bench in turn and prints its result; returns how many failed. */
static size_t run_plan(const Run *run, const MsTestOptions *options, size_t repeat, const char **reason) {
  size_t failed = 0;
  MsArena *arena = run->in->arena;
  for (size_t p = 0; p < run->in->plan.count * repeat; p++) {
    const size_t index = run->in->plan.selected[p % run->in->plan.count];
    const MsSpan name = run->in->names.ptr[index];
    DocumentCase *row = &run->document->cases[p];
    print_line(arena, "RUN %S\n", name, (MsSpan){0});
    const uint64_t began = clock_now_ms();
    const Outcome outcome = run_one(arena, run->in->executable, run->working, options, index, run->in->names.len, run->in->folder, p);
    row->nanos = (int64_t)(clock_now_ms() - began) * NANOS_PER_MS;
    if (outcome.measured) {
      print_line(arena, "BENCH %S: ", name, (MsSpan){0});
      print_line(arena, "%S\n", describe_stats(arena, outcome.stats), (MsSpan){0});
      print_profile_table(outcome.stats);
      row->status = "passed";
      row->stats = outcome.stats;
    } else {
      failed++;
      print_line(arena, "FAIL %S: ", name, (MsSpan){0});
      print_line(arena, "%S\n", outcome.message, (MsSpan){0});
      row->status = "failed";
      row->failure = outcome.message;
      row->fault = outcome.fault;
    }
    if (failed > 0 && options->fail_fast) {
      *reason = "fail_fast";
      break;
    }
  }
  return failed;
}

/* The summary line: how many benches ran, failed and did not run. */
static void print_summary(const TestDocument *document) {
  size_t failed = 0;
  size_t not_run = 0;
  size_t skipped = 0;
  for (size_t i = 0; i < document->count; i++) {
    const char *status = document->cases[i].status;
    failed += ms_span_is_text(ms_span_of_text(status), "failed");
    skipped += ms_span_is_text(ms_span_of_text(status), "skipped");
    not_run += ms_span_is_text(ms_span_of_text(status), "not_run");
  }
  test_print_summary("benches", document->count - not_run, failed, skipped, not_run);
}

static int bench_input(MsArena *arena, const MsInvocation *invocation) {
  const MsSpan input = invocation->filename;
  MsTestOptions options = invocation->test;
  if (options.ops || options.profile) {
    /* Instrumentation slows the program, so run once: the work counts do not need more. */
    options.bench_iterations = options.bench_iterations > 0 ? options.bench_iterations : 1;
    options.bench_samples = options.bench_samples > 0 ? options.bench_samples : 1;
  }
  if (!options.timeout_set) {
    options.timeout_ms = DEFAULT_BENCH_TIMEOUT_MS;
  }
  TestInput in = {.arena = arena, .invocation = invocation, .options = &options, .input = input, .bench = true};
  int status = STATUS_FAILED;
  if (test_input_open(&in, &status)) {
    const MsSpan root = in.source_root;
    const MsSpanList names = in.names;
    const TestPlan plan = in.plan;
    if (options.shuffled) {
      test_plan_shuffle(&in.plan, options.shuffle_seed);
      test_print(stdout, ms_message_format(arena, "shuffle seed: %d\n", options.shuffle_seed));
    }
    const size_t repeat = options.list ? 1 : options.repeat;
    TestDocument document = {.bench = true, .repeat = repeat, .has_shuffle = options.shuffled,
                             .shuffle_seed = options.shuffle_seed, .source_root = root, .available = names.len,
                             .count = plan.count * repeat, .exit_code = STATUS_FAILED, .listed = options.list};
    document.cases = MS_ARENA_NEW_ARRAY(arena, DocumentCase, document.count + 1);
    for (size_t p = 0; p < document.count; p++) {
      document.cases[p] = (DocumentCase){.name = names.ptr[plan.selected[p % plan.count]], .status = "not_run"};
    }
    const bool filtered = options.filter.len > 0 || options.names.len > 0 || options.matching.len > 0 || options.exclude.len > 0;
    if (plan.count == 0 && filtered) {
      test_print(stdout, ms_message_format(arena, "no benches match selection (%z benches available); use --list to find "
                                                  "full module::name identities\n", names.len));
      document.reason = ms_span_of_text("no_match");
      document.completed = true;
      test_document_finish(&document);
    } else if (options.list) {
      for (size_t p = 0; p < document.count; p++) {
        print_line(arena, "%S\n", document.cases[p].name, (MsSpan){0});
      }
      document.reason = ms_span_of_text("listed");
      document.completed = true;
      document.exit_code = 0;
      test_document_finish(&document);
      status = 0;
    } else {
      const Run run = {.in = &in, .document = &document, .working = ms_checked_input_working_directory(arena, &in.checked, input)};
      const bool built = plan.count > 0 && test_input_build(&in, &status);
      if (built) {
        const char *reason = "";
        const uint64_t began = clock_now_ms();
        status = run_plan(&run, &options, options.repeat, &reason) > 0 ? STATUS_FAILED : 0;
        document.nanos = (int64_t)(clock_now_ms() - began) * NANOS_PER_MS;
        document.reason = ms_span_of_text(reason);
      }
      if (plan.count == 0 || built) {
        if (plan.count == 0) {
          test_print(stdout, ms_span_of_text("no bench blocks found: add bench blocks to bench.ms or *_bench.ms files in "
                                             "the project, or pass a .ms file\n"));
          document.reason = ms_span_of_text("no_benches");
          status = 0;
        }
        print_summary(&document);
        bool regressed = false;
        if (status == 0 && options.baseline.len > 0 && !check_baseline(arena, &options, document.cases, document.count, &regressed)) {
          status = 2;
        } else if (regressed) {
          status = STATUS_FAILED;
        }
        document.exit_code = status;
        document.completed = true;
        test_document_finish(&document);
      }
    }
  }
  test_input_close(&in);
  return status;
}

int ms_bench_command(int argc, char **argv) {
  MsArena arena = ms_arena_new();
  MsInvocation invocation = {0};
  int status = ms_invocation_parse(&arena, "bench", argc, argv, &invocation);
  const MsTestOptions options = invocation.test;
  MsStrBuild captured = ms_strbuild_new();
  if (status == 0 && !test_selection_valid(&arena, &options)) {
    status = STATUS_USAGE;
  } else if (status == 0 && options.baseline.len > 0 && read_baseline(&arena, options.baseline) == NULL) {
    status = STATUS_USAGE; /* before the build and the run, which can take minutes */
  } else if (status == 0) {
    test_output_capture(invocation.json ? &captured : NULL);
    status = bench_input(&arena, &invocation);
    test_output_capture(NULL);
  }
  ms_strbuild_free(&captured);
  ms_invocation_free(&invocation);
  ms_arena_free(&arena);
  return status;
}
