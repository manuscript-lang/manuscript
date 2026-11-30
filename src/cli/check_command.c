/* Driver: `ms check <targets> [--json [--with-text [--each]]]` and `ms check --only lint <targets> [--json] [--fix]
 * [--deny-warnings]`; lint is check followed by the lint rules over each input that checks. Loads the module graph of each input, checks it
 * and reports the diagnostics as terminal text or as the versioned JSON document. Several targets, a
 * directory without ms.toml and --each check each input on its own; --fix applies fixes and --watch reruns after each
 * saved change. Status 0 is accepted, 1 a diagnostic, 2 a usage error. */
#include "cli/check_command.h"

#include <stdio.h>
#include <time.h>

#include "base/dir.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/sort.h"
#include "compiler/check/program.h"
#include "compiler/check/std_cache.h"
#include "compiler/project/project.h"
#include "compiler/syntax/diag.h"
#include "compiler/syntax/diag_json.h"
#include "cli/check_fix.h"
#include "cli/check_selection.h"
#include "tooling/checked_input.h"
#include "cli/display.h"
#include "tooling/findings.h"
#include "tooling/snippet.h"
#include "cli/watch.h"
#include "tooling/lint.h"

enum { STATUS_FAILED = 1, STATUS_USAGE = 2 };

MS_LIST_DEFINE(TargetList, target_list, MsSpan)

typedef struct CheckOptions {
  bool json, with_text, each, fix, watch;
  bool std; /* `ms check --std`: check every bundled standard body */
  bool lint, deny_warnings, syntax; /* `ms check --only lint` */
  const char *name;         /* "check" or "lint" */
  TargetList targets;
} CheckOptions;


/* What checking the inputs found: their diagnostics, and the `Checked` lines of the inputs that passed. */
typedef struct Analysis {
  FindingList findings;
  MsStrBuild summaries;
  CheckFixList fixes;
  MsSpan root;       /* a lone file: the directory its diagnostics are relative to */
  bool no_inputs;
  MsSpanList watched; /* the files and directories a rerun depends on */
} Analysis;

static bool is_option(const char *argument, const char *name) {
  return ms_span_is_text(ms_span_of_text(argument), name);
}

static int refuse(const char *message, int status) {
  (void)fprintf(stderr, "%s\n", message);
  return status;
}

static int parse_arguments(int argc, char **argv, CheckOptions *options) {
  bool options_done = false; /* after `--`, every argument is an input, even one that starts with '-' */
  for (int index = 0; index < argc; index++) {
    const char *argument = argv[index];
    if (!options_done && is_option(argument, "--")) {
      options_done = true;
    } else if (options_done && argument[0] != '\0') {
      target_list_push(&options->targets, ms_span_of_text(argument));
    } else if (is_option(argument, "--json")) {
      options->json = true;
    } else if (is_option(argument, "--with-text")) {
      options->with_text = true;
    } else if (is_option(argument, "--each")) {
      options->each = true;
    } else if (is_option(argument, "--fix")) {
      options->fix = true;
    } else if (is_option(argument, "--watch")) {
      options->watch = true;
    } else if (is_option(argument, "--std")) {
      if (options->lint) {
        return refuse("--std needs --only types; use ms check <file> --only types --std", STATUS_USAGE);
      }
      options->std = true;
    } else if (is_option(argument, "--syntax")) {
      if (!options->lint) {
        return refuse("--syntax needs --only lint; use ms check <file> --only lint --syntax", STATUS_USAGE);
      }
      options->syntax = true;
    } else if (is_option(argument, "--deny-warnings")) {
      if (!options->lint) {
        return refuse("--deny-warnings needs --only lint, or no --only; use ms check <file> --deny-warnings", STATUS_USAGE);
      }
      options->deny_warnings = true;
    } else if (argument[0] == '-') {
      (void)fprintf(stderr, "unknown option %s for ms %s; run 'ms help check' for its options (put -- before a file name that starts with '-')\n",
                    argument, options->name);
      return STATUS_USAGE;
    } else if (argument[0] == '\0') {
      (void)fprintf(stderr, "ms %s: an input argument is empty; pass a .ms file, directory, or ms.toml\n", options->name);
      return STATUS_USAGE;
    } else {
      target_list_push(&options->targets, ms_span_of_text(argument));
    }
  }
  if (options->targets.len == 0 && ms_path_kind(ms_span_of_text("ms.toml")) == MS_PATH_FILE) {
    target_list_push(&options->targets, ms_span_of_text("ms.toml")); /* no target: the project in this directory */
  }
  if (options->targets.len == 0) {
    (void)fprintf(stderr, "ms %s: missing a target; pass .ms files, directories, or ms.toml\n", options->name);
    return STATUS_USAGE;
  }
  if (options->syntax && (options->fix || options->watch || options->each)) {
    return refuse("--syntax cannot be combined with --fix or --watch; use ms check <file> --only lint --syntax", STATUS_USAGE);
  }
  if (options->with_text && options->lint) {
    return refuse("--with-text needs --only types; use ms check <file> --only types --json --with-text", STATUS_USAGE);
  }
  if (options->with_text && !options->json) {
    return refuse("ms check: --with-text requires --json", STATUS_USAGE);
  }
  if (options->each && (options->lint || !(options->json && options->with_text) || options->fix || options->watch)) {
    return refuse("--each requires --only types --json --with-text without --watch or --fix; use ms check a.ms b.ms "
                  "--only types --json --with-text --each",
                  STATUS_USAGE);
  }
  return 0;
}

/* Modules of the program that are the project's own, not the bundled standard library. */
static size_t project_modules(const MsCheckProgram *program, const MsNames *names) {
  size_t count = 0;
  for (size_t i = 0; i < program->modules.len; i++) {
    const MsSpan file = ms_names_span(names, program->modules.ptr[i].file);
    count += ms_span_starts_with_text(file, "@std/") ? 0 : 1;
  }
  return count;
}

static void write_text_member(MsStrBuild *out, MsStrBuild *std_out, MsStrBuild *std_err) {
  ms_strbuild_append_text(out, ",\n  \"text\": {\n    \"stdout\": ");
  ms_json_string(out, ms_strbuild_span(std_out));
  ms_strbuild_append_text(out, ",\n    \"stderr\": ");
  ms_json_string(out, ms_strbuild_span(std_err));
  ms_strbuild_append_text(out, "\n  }");
}

static void write_document(MsStrBuild *out, const FindingList *findings, const CheckOptions *options,
                           MsStrBuild *std_out, MsStrBuild *std_err) {
  ms_strbuild_append_text(out, "{\n  \"format\": 1,\n  \"diagnostics\": [");
  for (size_t i = 0; i < findings->len; i++) {
    ms_strbuild_append_text(out, i == 0 ? "\n" : ",\n");
    const Finding *finding = &findings->ptr[i];
    if (finding->lint_code != NULL) {
      ms_json_lint(out, finding->file, finding->lint_code, finding->warning ? "warning" : "error", &finding->diag);
    } else {
      ms_json_diag(out, finding->file, finding->phase, &finding->diag);
    }
  }
  ms_strbuild_append_text(out, findings->len == 0 ? "]" : "\n  ]");
  if (options->with_text) {
    write_text_member(out, std_out, std_err);
  }
  ms_strbuild_append_text(out, "\n}\n");
}


/* `finding` copied out of the checker's memory, which the input's run frees. */
static Finding kept(MsArena *arena, Finding finding, MsSpan file) {
  finding.file = file;
  finding.diag.message = ms_arena_copy(arena, finding.diag.message);
  finding.diag.replacement = ms_arena_copy(arena, finding.diag.replacement);
  return finding;
}

/* A collection shows a file relative to the working directory. */
static MsSpan shown(MsArena *arena, const CheckSelection *selection, MsSpan root, MsSpan file) {
  if (!selection->collection || ms_span_starts_with_text(file, "@std/") || finding_is_package_file(file)) {
    return ms_arena_copy(arena, file);
  }
  if (root.len != 0 && !ms_path_is_absolute(file)) {
    MsStrBuild joined = ms_strbuild_new();
    ms_path_append_joined(&joined, root, file);
    const MsSpan path = ms_message_from_builder(arena, &joined);
    ms_strbuild_free(&joined);
    return ms_display_of(arena, path);
  }
  return ms_display_of(arena, file);
}

static bool failed_import(MsSpan message) {
  return ms_span_starts_with_text(message, "module does not export") ||
         ms_span_starts_with_text(message, "unknown standard module");
}

/* The fixable diagnostics of one input with the path of the file each edits. A failed import leaves its names
 * unbound, so every other diagnostic in that file may only follow from it; only the import's own fix is trusted. */
static void collect_fixes(MsArena *arena, MsSpan root, const FindingList *found, CheckFixList *fixes) {
  for (size_t i = 0; i < found->len; i++) {
    const Finding *finding = &found->ptr[i];
    if (!finding->diag.has_fix || ms_span_starts_with_text(finding->file, "@std/")) {
      continue;
    }
    bool broken = false;
    for (size_t j = 0; j < found->len; j++) {
      broken = broken || (ms_span_equal(found->ptr[j].file, finding->file) && failed_import(found->ptr[j].diag.message));
    }
    if (broken && !failed_import(finding->diag.message)) {
      continue;
    }
    MsStrBuild path = ms_strbuild_new();
    if (root.len == 0 || ms_path_is_absolute(finding->file)) {
      ms_strbuild_append(&path, finding->file);
    } else {
      ms_path_append_joined(&path, root, finding->file);
    }
    check_fix_list_push(fixes, (CheckFix){.path = ms_message_from_builder(arena, &path),
                                          .start = finding->diag.fix_pos.offset, .end = finding->diag.fix_end.offset,
                                          .replacement = ms_arena_copy(arena, finding->diag.replacement)});
    ms_strbuild_free(&path);
  }
}

/* Checks one input and adds what it found to `analysis`; returns whether checking passed with no diagnostics. When
 * `split_lint` is non-NULL, lint findings run into `split_lint` on the already-checked `program` unless `*lint_ns < 0`. */
static bool check_input(MsArena *arena, const CheckSelection *selection, const CheckInput *input, bool std, bool fix,
                        bool watching, bool lint_findings, const MsStdCache *std_cache, Analysis *analysis,
                        Analysis *split_lint, int64_t *lint_ns) {
  MsCheckedInput input_checked = {.std_cache = std ? NULL : std_cache, .all_std = std};
  const MsLoadOptions load = {.project_sources = true};
  (void)ms_checked_input_load_with(arena, &input_checked, input->path, MS_INPUT_ANALYSIS, &load);
  const MsGraph *graph = &input_checked.graph;
  if (input_checked.checked && input_checked.findings.len == 0 && !graph->library && graph->project_root.len == 0) {
    ms_require_main(arena, &input_checked.program, input_checked.entry, true, &input_checked.findings);
  }
  const bool checked = input_checked.findings.len == 0;
  MsLintFindingList lint = {0};
  FindingList lint_found = {0};
  if (lint_findings && checked) {
    ms_lint_modules(arena, &input_checked.program, &lint);
    finding_add_lint(&lint, &input_checked.findings);
  } else if (split_lint != NULL && checked && lint_ns != NULL && *lint_ns >= 0) {
    struct timespec l0 = {0}, l1 = {0};
    (void)timespec_get(&l0, TIME_UTC);
    ms_lint_modules(arena, &input_checked.program, &lint);
    finding_add_lint(&lint, &lint_found);
    (void)timespec_get(&l1, TIME_UTC);
    *lint_ns += (int64_t)(l1.tv_sec - l0.tv_sec) * 1000000000 + (l1.tv_nsec - l0.tv_nsec);
  }
  if (!selection->collection) {
    analysis->root = ms_arena_copy(arena, graph->source_root);
    if (split_lint != NULL) {
      split_lint->root = analysis->root;
    }
  }
  if (watching) {
    watch_add_inputs(arena, input->path, graph, &analysis->watched);
  }
  if (fix) {
    collect_fixes(arena, graph->source_root, &input_checked.findings, &analysis->fixes);
  }
  for (size_t i = 0; i < input_checked.findings.len; i++) {
    finding_list_push(&analysis->findings,
                      kept(arena, input_checked.findings.ptr[i],
                           shown(arena, selection, graph->source_root, input_checked.findings.ptr[i].file)));
  }
  for (size_t i = 0; i < lint_found.len; i++) {
    finding_list_push(&split_lint->findings,
                      kept(arena, lint_found.ptr[i], shown(arena, selection, graph->source_root, lint_found.ptr[i].file)));
  }
  if (checked && !lint_findings) {
    const size_t modules = !input_checked.checked ? 0 : project_modules(&input_checked.program, &input_checked.names);
    ms_strbuild_printf(&analysis->summaries, "Checked %.*s", (int)input->display.len, (const char *)input->display.ptr);
    if (graph->project_root.len != 0) {
      ms_strbuild_printf(&analysis->summaries, " (%zu %s)", modules, modules == 1 ? "module" : "modules");
    }
    ms_strbuild_append_byte(&analysis->summaries, '\n');
  }
  finding_list_free(&lint_found);
  ms_lint_finding_list_free(&lint);
  ms_checked_input_free(&input_checked);
  return checked;
}

/* A collection drops repeats, then orders by position, code and message. */
static int64_t compare_collected(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  const int64_t order = finding_compare(env, left, right);
  if (order != 0) {
    return order;
  }
  const Finding *a = (const void *)left;
  const Finding *b = (const void *)right;
  const int code = __builtin_strcmp(finding_code(a), finding_code(b));
  if (code != 0) {
    return code < 0 ? -1 : 1;
  }
  return ms_span_compare(a->diag.message, b->diag.message);
}

static bool same_finding(const Finding *a, const Finding *b) {
  return ms_span_equal(a->file, b->file) && a->diag.pos.line == b->diag.pos.line &&
         a->diag.pos.column == b->diag.pos.column && __builtin_strcmp(finding_code(a), finding_code(b)) == 0 &&
         __builtin_strcmp(a->phase, b->phase) == 0 &&
         ms_span_equal(a->diag.message, b->diag.message);
}

static void collect_findings(FindingList *findings) {
  ms_sort((uint8_t *)findings->ptr, findings->len, sizeof(Finding), compare_collected, NULL);
  size_t kept_count = 0;
  for (size_t i = 0; i < findings->len; i++) {
    if (kept_count == 0 || !same_finding(&findings->ptr[kept_count - 1], &findings->ptr[i])) {
      findings->ptr[kept_count++] = findings->ptr[i];
    }
  }
  findings->len = kept_count;
}

static void analyze(MsArena *arena, const MsSpan *targets, size_t count, bool std, bool fix, bool watching, bool lint,
                    const MsStdCache *std_cache, Analysis *analysis, Analysis *split_lint, int64_t *lint_ns) {
  CheckSelection selection;
  check_select_inputs(arena, targets, count, &selection);
  for (size_t i = 0; i < selection.problems.len; i++) {
    finding_list_push(&analysis->findings,
                      (Finding){.file = selection.problems.ptr[i].display, .phase = "resolution",
                                .diag = {.pos = {.offset = 0, .line = 1, .column = 1},
                                         .message = selection.problems.ptr[i].message}});
    if (lint_ns != NULL) {
      *lint_ns = -1; /* types failed on resolution: skip lint work on inputs */
    }
  }
  analysis->no_inputs = selection.inputs.len == 0 && selection.problems.len == 0;
  if (split_lint != NULL) {
    split_lint->no_inputs = analysis->no_inputs;
  }
  MsStdCache *local_cache = (std_cache == NULL && !std && selection.inputs.len > 1) ? ms_std_cache_new() : NULL;
  const MsStdCache *active_cache = std_cache != NULL ? std_cache : local_cache;
  for (size_t i = 0; i < selection.inputs.len; i++) {
    const bool ok = check_input(arena, &selection, &selection.inputs.ptr[i], std, fix, watching, lint, active_cache,
                                analysis, split_lint, lint_ns);
    if (!ok && lint_ns != NULL) {
      *lint_ns = -1;
    }
  }
  if (local_cache != NULL) {
    ms_std_cache_free(local_cache);
  }
  if (selection.collection) {
    collect_findings(&analysis->findings);
    if (split_lint != NULL && lint_ns != NULL && *lint_ns >= 0) {
      collect_findings(&split_lint->findings);
    }
  }
  check_selection_free(&selection);
}

/* `--syntax`: the rules that need a parse and nothing else over each file target, and over the code fences of each
 * Markdown one. Code that does not parse is skipped; `ms check` owns it. */
static void analyze_syntax(MsArena *arena, const MsSpan *targets, size_t count, Analysis *analysis) {
  for (size_t i = 0; i < count; i++) {
    MsBytes bytes = {0};
    if (!ms_file_read(targets[i], &bytes)) {
      finding_list_push(&analysis->findings,
                        (Finding){.file = ms_arena_copy(arena, targets[i]), .phase = "resolution",
                                  .diag = {.pos = {.offset = 0, .line = 1, .column = 1},
                                           .message = ms_span_of_text("cannot read the file")}});
      continue;
    }
    MsLintFindingList lint = {0};
    const MsSpan file = ms_arena_copy(arena, targets[i]);
    ms_lint_syntax(arena, file, ms_arena_copy(arena, ms_bytes_span(&bytes)), &lint);
    finding_add_lint(&lint, &analysis->findings);
    ms_lint_finding_list_free(&lint);
    ms_bytes_free(&bytes);
  }
}

/* The `ms check` text and document of an analysis: what it prints, and the status. */
static int render(const Analysis *analysis, const CheckOptions *options, const MsSpan *targets, size_t count,
                  MsStrBuild *out, MsStrBuild *err, MsStrBuild *document) {
  ms_strbuild_append(out, ms_strbuild_span(&analysis->summaries));
  if (analysis->no_inputs) {
    ms_strbuild_printf(err, "ms %s: no .ms files found in ", options->name);
    for (size_t i = 0; i < count; i++) {
      ms_strbuild_append_text(err, i == 0 ? "" : ", ");
      ms_strbuild_append(err, targets[i]);
    }
    if (count == 1) {
      MsArena scratch = ms_arena_new();
      ms_strbuild_append(err, ms_project_nested_hint(&scratch, targets[0]));
      ms_arena_free(&scratch);
    }
    ms_strbuild_append_byte(err, '\n');
  }
  finding_terminal_text(err, analysis->root, &analysis->findings, options->deny_warnings);
  if (options->json) {
    write_document(document, &analysis->findings, options, out, err);
  }
  return analysis->no_inputs || finding_fails(&analysis->findings, options->deny_warnings) ? STATUS_FAILED : 0;
}

static void free_analysis(Analysis *analysis) {
  finding_list_free(&analysis->findings);
  check_fix_list_free(&analysis->fixes);
  ms_span_list_free(&analysis->watched);
  ms_strbuild_free(&analysis->summaries);
}

/* `--each`: every target is its own run, so its document, text and status match a separate
 * `ms check <target> --json --with-text`. */
static int check_each(MsArena *arena, const CheckOptions *options, const MsStdCache *std_cache) {
  MsStrBuild result = ms_strbuild_new();
  ms_strbuild_append_text(&result, "{\n  \"results\": [");
  for (size_t i = 0; i < options->targets.len; i++) {
    Analysis analysis = {.summaries = ms_strbuild_new()};
    MsStrBuild out = ms_strbuild_new();
    MsStrBuild err = ms_strbuild_new();
    MsStrBuild document = ms_strbuild_new();
    analyze(arena, &options->targets.ptr[i], 1, options->std, false, false, options->lint, std_cache, &analysis, NULL,
            NULL);
    const int status = render(&analysis, options, &options->targets.ptr[i], 1, &out, &err, &document);
    ms_strbuild_append_text(&result, i == 0 ? "\n    {\n      \"target\": " : ",\n    {\n      \"target\": ");
    ms_json_string(&result, options->targets.ptr[i]);
    ms_strbuild_printf(&result, ",\n      \"exit_code\": %d,\n      \"document\": ", status);
    const MsSpan text = ms_strbuild_span(&document);
    for (size_t at = 0; at + 1 < text.len; at++) {
      ms_strbuild_append_byte(&result, text.ptr[at]);
      if (text.ptr[at] == '\n') {
        ms_strbuild_append_text(&result, "      ");
      }
    }
    ms_strbuild_append_text(&result, ",\n      \"stderr\": \"\"\n    }");
    ms_strbuild_free(&document);
    ms_strbuild_free(&err);
    ms_strbuild_free(&out);
    free_analysis(&analysis);
  }
  ms_strbuild_append_text(&result, "\n  ]\n}\n");
  ms_span_write(stdout, ms_strbuild_span(&result));
  ms_strbuild_free(&result);
  return 0;
}

/* One run of the command: with --fix, rounds of fixing until no fix applies. */
static int check_targets(MsArena *arena, const CheckOptions *options, const MsStdCache *std_cache,
                         MsSpanList *watched) {
  CheckFixRun run = {0};
  Analysis analysis = {.summaries = ms_strbuild_new()};
  const size_t passes = 64;
  for (size_t pass = 0; pass < passes; pass++) {
    free_analysis(&analysis);
    analysis = (Analysis){.summaries = ms_strbuild_new()};
    const bool fixing = options->fix && pass + 1 < passes;
    if (options->syntax) {
      analyze_syntax(arena, options->targets.ptr, options->targets.len, &analysis);
      break;
    }
    analyze(arena, options->targets.ptr, options->targets.len, options->std, fixing, options->watch, options->lint,
            std_cache, &analysis, NULL, NULL);
    if (!fixing || check_apply_fixes(arena, &run, &analysis.fixes) == 0) {
      break;
    }
  }
  for (size_t i = 0; i < run.problems.len; i++) {
    finding_list_push(&analysis.findings,
                      (Finding){.file = ms_display_of(arena, run.problems.ptr[i].path), .phase = "resolution",
                                .diag = {.pos = {.offset = 0, .line = 1, .column = 1},
                                         .message = run.problems.ptr[i].message}});
  }
  MsStrBuild out = ms_strbuild_new();
  MsStrBuild err = ms_strbuild_new();
  MsStrBuild document = ms_strbuild_new();
  const int result = render(&analysis, options, options->targets.ptr, options->targets.len, &out, &err, &document);
  if (options->json) {
    ms_span_write(stdout, ms_strbuild_span(&document));
  } else {
    ms_span_write(stdout, ms_strbuild_span(&out));
    ms_span_write(stderr, ms_strbuild_span(&err));
  }
  if (run.fixes > 0) {
    (void)fprintf(stderr, "ms: applied %zu %s in %zu %s\n", run.fixes, run.fixes == 1 ? "fix" : "fixes",
                  run.edited_count, run.edited_count == 1 ? "file" : "files");
  }
  ms_strbuild_free(&document);
  ms_strbuild_free(&err);
  ms_strbuild_free(&out);
  *watched = analysis.watched;
  analysis.watched = (MsSpanList){0};
  free_analysis(&analysis);
  check_fix_run_free(&run);
  return result;
}

/* A workspace root without a [project] stands for its members, as for fmt and test. */
static int expand_workspaces(MsArena *arena, CheckOptions *options) {
  TargetList expanded = {0};
  for (size_t i = 0; i < options->targets.len; i++) {
    MsSpanList members = {0};
    MsProjectError error = {0};
    bool root = false;
    if (!ms_project_workspace_members(arena, options->targets.ptr[i], &members, &root, &error)) {
      (void)fprintf(stderr, "ms %s: %s\n", options->name, (const char *)ms_project_error_text(arena, &error).ptr);
      target_list_free(&expanded);
      return STATUS_FAILED;
    }
    if (!root) {
      target_list_push(&expanded, options->targets.ptr[i]);
    }
    for (size_t m = 0; root && m < members.len; m++) {
      target_list_push(&expanded, members.ptr[m]);
    }
    ms_span_list_free(&members);
  }
  target_list_free(&options->targets);
  options->targets = expanded;
  return 0;
}

static int run_command(const char *name, bool lint, int argc, char **argv) {
  CheckOptions options = {.name = name, .lint = lint};
  const int status = parse_arguments(argc, argv, &options);
  if (status != 0) {
    target_list_free(&options.targets);
    return status;
  }
  MsArena arena = ms_arena_new();
  int result = 0;
  MsSpanList watched = {0};
  if (expand_workspaces(&arena, &options) != 0) {
    target_list_free(&options.targets);
    ms_arena_free(&arena);
    return STATUS_FAILED;
  }
  const bool cache_needed = !options.std && !options.syntax &&
                            (options.watch || options.fix || (options.each && options.targets.len > 1));
  MsStdCache *std_cache = cache_needed ? ms_std_cache_new() : NULL;
  if (options.each) {
    result = check_each(&arena, &options, std_cache);
  }
  while (!options.each) {
    const uint64_t started = watch_now_ms();
    result = check_targets(&arena, &options, std_cache, &watched);
    if (!options.watch) {
      break;
    }
    (void)fprintf(stderr, "ms: waiting for changes\n");
    (void)fflush(stdout);
    watch_wait(&watched, started);
    ms_span_list_free(&watched);
    ms_arena_free(&arena);
    arena = ms_arena_new();
  }
  if (std_cache != NULL) {
    ms_std_cache_free(std_cache);
  }
  ms_span_list_free(&watched);
  target_list_free(&options.targets);
  ms_arena_free(&arena);
  return result;
}

int ms_check_types_command(int argc, char **argv) {
  return run_command("check --only types", false, argc, argv);
}

int ms_lint_command(int argc, char **argv) {
  return run_command("check --only lint", true, argc, argv);
}

static int64_t check_now_ns(void) {
  struct timespec t = {0};
  (void)timespec_get(&t, TIME_UTC);
  return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

void ms_check_run_types_and_lint(MsArena *arena, MsSpan target, bool deny_warnings, MsCheckCaptured *types_out,
                                 MsCheckCaptured *lint_out) {
  *types_out = (MsCheckCaptured){.status = STATUS_FAILED};
  if (lint_out != NULL) {
    *lint_out = (MsCheckCaptured){.status = STATUS_FAILED};
  }
  const int64_t started = check_now_ns();
  MsArena scratch = ms_arena_new();
  const MsSpan target_copy = ms_arena_copy(&scratch, target);
  MsSpanList members = {0};
  MsProjectError error = {0};
  bool root = false;
  if (!ms_project_workspace_members(&scratch, target_copy, &members, &root, &error)) {
    const MsSpan msg = ms_project_error_text(&scratch, &error);
    MsStrBuild err = ms_strbuild_new();
    ms_strbuild_printf(&err, "ms check --only types: %.*s\n", (int)msg.len, (const char *)msg.ptr);
    types_out->err = ms_arena_copy(arena, ms_strbuild_span(&err));
    types_out->duration_ns = check_now_ns() - started;
    ms_strbuild_free(&err);
    ms_span_list_free(&members);
    ms_arena_free(&scratch);
    return;
  }
  TargetList targets = {0};
  if (root) {
    for (size_t i = 0; i < members.len; i++) {
      target_list_push(&targets, members.ptr[i]);
    }
  } else {
    target_list_push(&targets, target_copy);
  }
  ms_span_list_free(&members);
  Analysis types_analysis = {.summaries = ms_strbuild_new()};
  Analysis lint_analysis = {.summaries = ms_strbuild_new()};
  int64_t lint_ns = lint_out != NULL ? 0 : -1;
  analyze(&scratch, targets.ptr, targets.len, false, false, false, false, NULL, &types_analysis,
          lint_out != NULL ? &lint_analysis : NULL, &lint_ns);
  const int64_t accounted_lint = lint_ns > 0 ? lint_ns : 0;
  const CheckOptions types_opts = {.json = true, .name = "check --only types"};
  MsStrBuild out = ms_strbuild_new(), err = ms_strbuild_new(), doc = ms_strbuild_new();
  types_out->status = render(&types_analysis, &types_opts, targets.ptr, targets.len, &out, &err, &doc);
  types_out->out = ms_arena_copy(arena, ms_strbuild_span(&doc));
  types_out->duration_ns = check_now_ns() - started - accounted_lint;
  if (types_out->duration_ns < 0) {
    types_out->duration_ns = 0;
  }
  ms_strbuild_free(&doc);
  ms_strbuild_free(&err);
  ms_strbuild_free(&out);
  if (lint_out != NULL && types_out->status == 0) {
    const int64_t lint_render_start = check_now_ns();
    const CheckOptions lint_opts = {.json = true, .lint = true, .deny_warnings = deny_warnings, .name = "check --only lint"};
    MsStrBuild lout = ms_strbuild_new(), lerr = ms_strbuild_new(), ldoc = ms_strbuild_new();
    lint_out->status = render(&lint_analysis, &lint_opts, targets.ptr, targets.len, &lout, &lerr, &ldoc);
    lint_out->out = ms_arena_copy(arena, ms_strbuild_span(&ldoc));
    lint_out->duration_ns = accounted_lint + (check_now_ns() - lint_render_start);
    ms_strbuild_free(&ldoc);
    ms_strbuild_free(&lerr);
    ms_strbuild_free(&lout);
  }
  free_analysis(&lint_analysis);
  free_analysis(&types_analysis);
  target_list_free(&targets);
  ms_arena_free(&scratch);
}
