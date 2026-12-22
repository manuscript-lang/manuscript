/* Driver: `ms check` with no `--only` (see check_all_command.h). Each step (types, fmt --check, lint, and test with `--test`)
 * runs in-process with JSON output captured; it embeds each result in one document or summarizes them as text. Status 0
 * is every step passed or skipped, 1 a failed step, 2 a usage error. */
#include "cli/check_all_command.h"

#include <stdio.h>
#include <time.h>

#include "base/arena.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/progress.h"
#include "base/strbuild.h"
#include "cli/check_command.h"
#include "cli/fmt_command.h"
#include "cli/test_command.h"
#include "tooling/diag_json.h"
#include "tooling/json_value.h"

enum { STATUS_FAILED = 1, STATUS_USAGE = 2, FINDING_LIMIT = 8, MAX_STEPS = 4 };

typedef struct VerifyOptions {
  bool json, with_test, deny_warnings;
  const char *target;
} VerifyOptions;

typedef struct Step {
  const char *name;
  const char *status;
  int exit_code;
  int64_t duration_ns;
  MsSpan reason, error;
  const MsJson *result;
} Step;

static int refuse(const char *message, int status) {
  (void)fprintf(stderr, "%s\n", message);
  return status;
}

static int parse_arguments(int argc, char **argv, VerifyOptions *options) {
  bool positional = false;
  for (int index = 0; index < argc; index++) {
    const MsSpan argument = ms_span_of_text(argv[index]);
    if (!positional && ms_span_is_text(argument, "--")) {
      positional = true;
    } else if (!positional && ms_span_is_text(argument, "--test")) {
      options->with_test = true;
    } else if (!positional && ms_span_is_text(argument, "--deny-warnings")) {
      options->deny_warnings = true;
    } else if (!positional && ms_span_is_text(argument, "--json")) {
      options->json = true;
    } else if (!positional && argument.len != 0 && argument.ptr[0] == '-') {
      (void)fprintf(stderr, "unknown option %s for ms check; run 'ms help check'\n", argv[index]);
      return STATUS_USAGE;
    } else if (options->target != NULL) {
      return refuse("ms check takes one target; pass a .ms file, directory, or ms.toml", STATUS_USAGE);
    } else {
      options->target = argv[index];
    }
  }
  if (options->target == NULL) {
    options->target = "ms.toml";
  }
  if (options->target[0] == '\0') {
    return refuse("ms check: the target is empty; pass a .ms file, directory, or ms.toml", STATUS_USAGE);
  }
  return 0;
}

/* A directory names the ms.toml inside it; empty when it has none. */
static MsSpan resolve_target(MsArena *arena, const char *target) {
  const MsSpan path = ms_span_of_text(target);
  if (!ms_dir_exists(path)) {
    return path;
  }
  MsStrBuild joined = ms_strbuild_new();
  ms_path_append_joined(&joined, path, ms_span_of_text("ms.toml"));
  const MsSpan named = ms_message_take_builder(arena, &joined);
  MsBytes manifest = {0};
  const bool present = ms_file_read(named, &manifest);
  ms_bytes_free(&manifest);
  return present ? named : (MsSpan){0};
}

static int64_t now_ns(void) {
  struct timespec time = {0};
  (void)timespec_get(&time, TIME_UTC);
  return (int64_t)time.tv_sec * 1000000000 + time.tv_nsec;
}

static MsSpan trimmed(MsSpan text) {
  while (text.len > 0 && (text.ptr[text.len - 1] == '\n' || text.ptr[text.len - 1] == '\r' || text.ptr[text.len - 1] == ' ')) {
    text.len--;
  }
  size_t start = 0;
  while (start < text.len && (text.ptr[start] == '\n' || text.ptr[start] == ' ')) {
    start++;
  }
  return ms_span_of(text.ptr + start, text.len - start);
}

/* Turns a step's captured status, JSON stdout and stderr into a report entry. */
static Step step_from_capture(MsArena *arena, const char *name, int code, int64_t duration_ns, MsSpan out, MsSpan err) {
  Step step = {.name = name, .status = "failed", .exit_code = code, .duration_ns = duration_ns};
  step.result = ms_json_parse(arena, trimmed(out));
  if (code == 0) {
    step.status = "passed";
  } else if (step.result == NULL) {
    step.error = trimmed(err);
  }
  return step;
}

static Step skipped(const char *name, const char *reason) {
  return (Step){.name = name, .status = "skipped", .reason = ms_span_of_text(reason)};
}

static void write_step(MsStrBuild *out, const Step *step, bool last) {
  ms_strbuild_printf(out, "    {\n      \"name\": \"%s\",\n      \"status\": \"%s\",\n      \"exit_code\": %d,\n      "
                          "\"duration_ns\": %lld",
                     step->name, step->status, step->exit_code, (long long)step->duration_ns);
  if (step->reason.len > 0) {
    ms_strbuild_append_text(out, ",\n      \"reason\": ");
    ms_json_string(out, step->reason);
  }
  if (step->error.len > 0) {
    ms_strbuild_append_text(out, ",\n      \"error\": ");
    ms_json_string(out, step->error);
  }
  if (step->result != NULL) {
    ms_strbuild_append_text(out, ",\n      \"result\": ");
    ms_json_write(out, step->result, 3);
  }
  ms_strbuild_append_text(out, last ? "\n    }\n" : "\n    },\n");
}

static void print_document(MsSpan target, bool ok, const Step *steps, size_t count) {
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append_text(&out, "{\n  \"format\": 1,\n  \"target\": ");
  ms_json_string(&out, target);
  ms_strbuild_printf(&out, ",\n  \"ok\": %s,\n  \"steps\": [\n", ok ? "true" : "false");
  for (size_t i = 0; i < count; i++) {
    write_step(&out, &steps[i], i + 1 == count);
  }
  ms_strbuild_append_text(&out, "  ]\n}\n");
  const MsSpan text = ms_strbuild_span(&out);
  (void)fwrite(text.ptr, 1, text.len, stdout);
  ms_strbuild_free(&out);
}

static MsSpan string_member(const MsJson *object, const char *key) {
  const MsJson *member = ms_json_member(object, key);
  return member != NULL && member->kind == MS_JSON_STRING ? member->text : (MsSpan){0};
}

static MsSpan number_member(const MsJson *object, const char *key) {
  const MsJson *member = ms_json_member(object, key);
  return member != NULL && member->kind == MS_JSON_NUMBER ? member->text : ms_span_of_text("0");
}

/* One printed finding, capped at the limit with a "... N more" line. */
typedef struct Printer {
  size_t total;
} Printer;

static void print_finding(Printer *printer, const MsStrBuild *line) {
  if (printer->total < FINDING_LIMIT) {
    (void)fputs("  ", stderr);
    ms_span_write(stderr, ms_strbuild_span(line));
    (void)fputc('\n', stderr);
  }
  printer->total++;
}

/* The leading findings of a step, so the summary names the problem instead of only pointing at another command.
 * Errors come first: a capped list must not bury them under warnings. */
static size_t print_findings(const Step *step) {
  Printer printer = {0};
  MsStrBuild line = ms_strbuild_new();
  if (step->error.len > 0) {
    ms_strbuild_append(&line, step->error);
    print_finding(&printer, &line);
  }
  const MsJson *diagnostics = ms_json_member(step->result, "diagnostics");
  for (int pass = 0; diagnostics != NULL && diagnostics->kind == MS_JSON_ARRAY && pass < 2; pass++) {
    for (size_t i = 0; i < diagnostics->count; i++) {
      const MsJson *diag = diagnostics->items[i];
      const bool error = ms_span_is_text(string_member(diag, "severity"), "error");
      if (error != (pass == 0)) {
        continue;
      }
      const MsJson *position = ms_json_member(diag, "position");
      const MsSpan code = string_member(diag, "code");
      ms_strbuild_clear(&line);
      ms_strbuild_append(&line, string_member(position, "file"));
      ms_strbuild_append_byte(&line, ':');
      ms_strbuild_append(&line, number_member(position, "line"));
      ms_strbuild_append_byte(&line, ':');
      ms_strbuild_append(&line, number_member(position, "column"));
      ms_strbuild_append_text(&line, ": ");
      if (code.len > 0) {
        ms_strbuild_append(&line, code);
        ms_strbuild_append_text(&line, ": ");
      }
      ms_strbuild_append(&line, string_member(diag, "message"));
      print_finding(&printer, &line);
    }
  }
  const MsJson *tests = ms_json_member(step->result, "tests");
  for (size_t i = 0; tests != NULL && tests->kind == MS_JSON_ARRAY && i < tests->count; i++) {
    if (!ms_span_is_text(string_member(tests->items[i], "status"), "failed")) {
      continue;
    }
    const MsSpan failure = string_member(tests->items[i], "failure");
    size_t first = 0;
    while (first < failure.len && failure.ptr[first] != '\n') {
      first++;
    }
    ms_strbuild_clear(&line);
    ms_strbuild_append(&line, string_member(tests->items[i], "name"));
    ms_strbuild_append_text(&line, ": ");
    ms_strbuild_append(&line, ms_span_of(failure.ptr, first));
    print_finding(&printer, &line);
  }
  ms_strbuild_free(&line);
  if (printer.total > FINDING_LIMIT) {
    (void)fprintf(stderr, "  ... %zu more\n", printer.total - FINDING_LIMIT);
  }
  return printer.total;
}

static bool has_fixable(const Step *step) {
  const MsJson *diagnostics = ms_json_member(step->result, "diagnostics");
  for (size_t i = 0; diagnostics != NULL && diagnostics->kind == MS_JSON_ARRAY && i < diagnostics->count; i++) {
    if (ms_json_member(diagnostics->items[i], "fix") != NULL) {
      return true;
    }
  }
  return false;
}

/* The command that reports one step on its own. */
static const char *detail_command(const char *step) {
  const MsSpan name = ms_span_of_text(step);
  if (ms_span_is_text(name, "types")) return "check --only types";
  if (ms_span_is_text(name, "lint")) return "check --only lint";
  if (ms_span_is_text(name, "fmt")) return "fmt --check";
  return step;
}

static void print_summary(MsSpan target, const Step *steps, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (ms_span_is_text(ms_span_of_text(steps[i].name), "lint") && ms_span_is_text(ms_span_of_text(steps[i].status), "passed") &&
        print_findings(&steps[i]) > 0) {
      (void)fputs("lint warnings do not fail ms check; pass --deny-warnings to fail on them\n", stderr);
    }
  }
  for (size_t i = 0; i < count; i++) {
    if (ms_span_is_text(ms_span_of_text(steps[i].status), "failed")) {
      (void)print_findings(&steps[i]);
      if (ms_span_is_text(ms_span_of_text(steps[i].name), "fmt")) {
        (void)fprintf(stderr, "fmt failed; run ms fmt %.*s to format (or ms check %.*s --json for every step)\n",
                      (int)target.len, (const char *)target.ptr, (int)target.len, (const char *)target.ptr);
      } else if (has_fixable(&steps[i])) {
        (void)fprintf(stderr,
                      "%s failed; run ms %s --fix %.*s to apply fixes, or ms %s %.*s for details (or ms check %.*s --json for every step)\n",
                      steps[i].name, detail_command(steps[i].name), (int)target.len, (const char *)target.ptr,
                      detail_command(steps[i].name), (int)target.len, (const char *)target.ptr,
                      (int)target.len, (const char *)target.ptr);
      } else {
        (void)fprintf(stderr, "%s failed; run ms %s %.*s for details (or ms check %.*s --json for every step)\n",
                      steps[i].name, detail_command(steps[i].name), (int)target.len, (const char *)target.ptr,
                      (int)target.len, (const char *)target.ptr);
      }
    }
  }
}

int ms_check_all_command(int argc, char **argv) {
  VerifyOptions options = {0};
  const int status = parse_arguments(argc, argv, &options);
  if (status != 0) {
    return status;
  }
  MsArena arena = ms_arena_new();
  const MsSpan target = resolve_target(&arena, options.target);
  if (target.len == 0) {
    (void)fprintf(stderr,
                  "ms check: %s is a directory without an ms.toml; pass a .ms file or a project ms.toml, e.g. ms check ms.toml\n",
                  options.target);
    ms_arena_free(&arena);
    return STATUS_USAGE;
  }
  const MsSpan input = target.len > 0 && target.ptr[0] == '-' ? ms_message_format(&arena, "./%S", target, (MsSpan){0}) : target;
  Step steps[MAX_STEPS];
  MsCheckCaptured types_res = {0};
  MsCheckCaptured lint_res = {0};
  ms_progress_begin(options.json);
  ms_check_run_types_and_lint(&arena, input, options.deny_warnings, &types_res, &lint_res);
  steps[0] = step_from_capture(&arena, "types", types_res.status, types_res.duration_ns, types_res.out, types_res.err);
  const bool check_passed = ms_span_is_text(ms_span_of_text(steps[0].status), "passed");
  MsSpan fmt_out = {0}, fmt_err = {0};
  const int64_t fmt_start = now_ns();
  ms_progress_phase("Checking formatting");
  const int fmt_code = ms_fmt_run_check_json(&arena, input, &fmt_out, &fmt_err);
  steps[1] = step_from_capture(&arena, "fmt", fmt_code, now_ns() - fmt_start, fmt_out, fmt_err);
  steps[2] = check_passed
                 ? step_from_capture(&arena, "lint", lint_res.status, lint_res.duration_ns, lint_res.out, lint_res.err)
                 : skipped("lint", "types failed");
  if (options.with_test) {
    if (check_passed) {
      MsSpan test_out = {0}, test_err = {0};
      const int64_t test_start = now_ns();
      ms_progress_phase("Running tests");
      const int test_code = ms_test_run_json(&arena, input, &test_out, &test_err);
      steps[3] = step_from_capture(&arena, "test", test_code, now_ns() - test_start, test_out, test_err);
    } else {
      steps[3] = skipped("test", "types failed");
    }
  }
  ms_progress_end();
  const size_t count = options.with_test ? MAX_STEPS : MAX_STEPS - 1;
  bool ok = true;
  for (size_t i = 0; i < count; i++) {
    ok = ok && !ms_span_is_text(ms_span_of_text(steps[i].status), "failed");
    if (!options.json) {
      (void)printf("%-6s %s\n", steps[i].name, steps[i].status);
    }
  }
  if (options.json) {
    print_document(target, ok, steps, count);
  } else {
    print_summary(target, steps, count);
  }
  ms_arena_free(&arena);
  return ok ? 0 : STATUS_FAILED;
}
