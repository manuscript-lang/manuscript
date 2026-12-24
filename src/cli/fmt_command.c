/* Driver: `ms fmt <files> [--check] [--json] [--drop-labels]`. Formats each file in place, or with --check only reports
 * which files differ. With --json the report is `{format, files, diagnostics}` on stdout; without it
 * problems go to stderr. Status 0 is clean, 1 an error or a file needing formatting, 2 a usage error. */
#define _POSIX_C_SOURCE 200809L /* libuv's headers need the POSIX types under -std=c17 */

#include "cli/fmt_command.h"

#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <uv.h>

#include "base/arena.h"
#include "base/dir.h"
#include "base/file.h"
#include "base/list.h"
#include "base/message.h"
#include "base/path.h"
#include "base/sort.h"
#include "base/strbuild.h"
#include "cli/files.h"
#include "compiler/check/program.h"
#include "compiler/project/project.h"
#include "compiler/syntax/walk.h"
#include "tooling/checked_input.h"
#include "tooling/diag_json.h"
#include "tooling/format.h"

enum { STATUS_FAILED = 1, STATUS_USAGE = 2, MAX_LABEL_PARAMS = 64 };

typedef struct FmtFile {
  MsSpan path, display;
} FmtFile;
MS_LIST_DEFINE(FmtFileList, fmt_file_list, FmtFile)

typedef struct FmtProblem {
  MsSpan display, message;
  bool manifest;
  MsPos position;
  MsCode code;
} FmtProblem;
MS_LIST_DEFINE(FmtProblemList, fmt_problem_list, FmtProblem)

static void add_target_problem(MsArena *arena, FmtProblemList *problems, MsSpan target, const MsProjectError *error) {
  FmtProblem p = {.display = ms_display_of(arena, target)};
  if (error->kind == MS_PERR_MANIFEST) {
    p.manifest = true;
    p.position = error->position;
    p.code = error->code;
    p.message = error->message;
  } else if (error->kind == MS_PERR_PATH) {
    p.display = ms_display_of(arena, error->path);
    p.message = ms_display_path_message(arena, error, p.display);
  } else {
    p.message = ms_project_error_text(arena, error);
  }
  fmt_problem_list_push(problems, p);
}

static int64_t fmt_file_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  return ms_span_compare(((const FmtFile *)(const void *)a)->display, ((const FmtFile *)(const void *)b)->display);
}

static void add_target_files(MsArena *arena, MsSpan target, FmtFileList *files, FmtProblemList *problems) {
  MsSpanList paths = {0};
  MsProjectError error = {0};
  if (ms_project_format_files(arena, target, &paths, &error)) {
    for (size_t i = 0; i < paths.len; i++) {
      MsSpan canonical = {0};
      if (!ms_display_physical(arena, paths.ptr[i], &canonical)) {
        MsProjectError err = {.kind = MS_PERR_PATH, .op = ms_span_of_text("lstat"), .path = paths.ptr[i], .os_error = 2};
        add_target_problem(arena, problems, paths.ptr[i], &err);
        continue;
      }
      bool seen = false;
      for (size_t k = 0; k < files->len && !seen; k++) seen = ms_span_equal(files->ptr[k].path, canonical);
      if (!seen) fmt_file_list_push(files, (FmtFile){.path = canonical, .display = ms_display_of(arena, canonical)});
    }
  } else {
    add_target_problem(arena, problems, target, &error);
  }
  ms_span_list_free(&paths);
}

static void fmt_resolve_targets(MsArena *arena, const MsSpan *targets, size_t count, FmtFileList *files,
                                FmtProblemList *problems) {
  for (size_t i = 0; i < count; i++) {
    MsSpanList members = {0};
    MsProjectError error = {0};
    bool root = false;
    if (!ms_project_workspace_members(arena, targets[i], &members, &root, &error)) {
      add_target_problem(arena, problems, targets[i], &error);
    } else if (!root) {
      add_target_files(arena, targets[i], files, problems);
    }
    for (size_t m = 0; root && m < members.len; m++) add_target_files(arena, members.ptr[m], files, problems);
    ms_span_list_free(&members);
  }
  ms_sort((uint8_t *)files->ptr, files->len, sizeof(FmtFile), fmt_file_order, NULL);
}

typedef struct LabelCut {
  size_t from, to;
} LabelCut;
MS_LIST_DEFINE(CutList, cut_list, LabelCut)

typedef struct LabelScan {
  const MsCheckProgram *program;
  const MsFacts *facts;
  MsSpan source;
  CutList cuts;
} LabelScan;

static int64_t cut_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const LabelCut *x = (const void *)a, *y = (const void *)b;
  return x->from == y->from ? 0 : (x->from < y->from ? -1 : 1);
}

static void drop_label(LabelScan *scan, size_t from, size_t to, size_t name_len) {
  const MsSpan gap = ms_span_of(scan->source.ptr + from, to - from);
  bool commented = false;
  for (size_t i = 0; i + 1 < gap.len; i++) {
    commented = commented || (gap.ptr[i] == '/' && (gap.ptr[i + 1] == '/' || gap.ptr[i + 1] == '*'));
  }
  size_t colon = name_len;
  while (colon < gap.len && gap.ptr[colon] != ':') {
    if (gap.ptr[colon] == '/' && colon + 1 < gap.len && gap.ptr[colon + 1] == '/') {
      while (colon < gap.len && gap.ptr[colon] != '\n') colon++;
    } else if (gap.ptr[colon] == '/' && colon + 1 < gap.len && gap.ptr[colon + 1] == '*') {
      colon += 2;
      while (colon + 1 < gap.len && !(gap.ptr[colon] == '*' && gap.ptr[colon + 1] == '/')) colon++;
      colon += 2;
    } else {
      colon++;
    }
  }
  if (colon >= gap.len) return;
  if (!commented) {
    size_t cut_to = colon + 1;
    while (cut_to < gap.len && (gap.ptr[cut_to] == ' ' || gap.ptr[cut_to] == '\t' || gap.ptr[cut_to] == '\n' ||
                                gap.ptr[cut_to] == '\r')) {
      cut_to++;
    }
    cut_list_push(&scan->cuts, (LabelCut){from, from + cut_to});
    return;
  }
  size_t spaces = colon + 1;
  while (spaces < gap.len && (gap.ptr[spaces] == ' ' || gap.ptr[spaces] == '\t')) spaces++;
  cut_list_push(&scan->cuts, (LabelCut){from, from + name_len});
  cut_list_push(&scan->cuts, (LabelCut){from + colon, from + spaces});
}

static bool is_named_only_ctor(const MsCheckProgram *program, MsTy ty) {
  if (ty == MS_TY_NONE) return false;
  if (ms_ty_is(&program->types, ty, MS_BUILTIN_List) || ms_ty_is(&program->types, ty, MS_BUILTIN_Array) ||
      ms_ty_is(&program->types, ty, MS_BUILTIN_Simd)) {
    return true;
  }
  const MsTyRow *row = ms_ty_row(&program->types, ty);
  const MsDef *def = row != NULL && row->def != 0 ? ms_defs_get(&program->defs, row->def) : NULL;
  const MsDecl *decl = def != NULL && def->symbol != 0 ? program->symbols.ptr[def->symbol].decl : NULL;
  return decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union;
}

static void label_scan_expr(void *ctx, const MsExpr *expr) {
  LabelScan *scan = ctx;
  if (expr->kind != MS_E_CALL) return;
  const MsCall *call = ms_facts_call(scan->facts, expr->id);
  if (call == NULL || call->callee.kind == MS_REF_CASE || call->arg_count > MAX_LABEL_PARAMS) return;
  if ((call->callee.kind == MS_REF_TYPE || call->constructor) &&
      is_named_only_ctor(scan->program, ms_facts_type(scan->facts, expr->id))) {
    return;
  }
  bool supplied[MAX_LABEL_PARAMS] = {false};
  for (uint32_t p = 0; p < call->arg_count; p++) {
    bool written = false;
    for (uint32_t a = 0; a < expr->u.call.args.len; a++) {
      written = written || call->args[p].node.node == expr->u.call.args.ptr[a].value->id;
    }
    supplied[p] = call->args[p].source == MS_ARG_WRITTEN && !written;
  }
  for (uint32_t a = 0; a < expr->u.call.args.len; a++) {
    const MsArg *arg = &expr->u.call.args.ptr[a];
    int p = -1;
    for (uint32_t k = 0; k < call->arg_count; k++) {
      if (call->args[k].source == MS_ARG_WRITTEN && call->args[k].node.node == arg->value->id) {
        p = (int)k;
        break;
      }
    }
    if (p < 0) continue;
    uint32_t first = 0;
    while (first < call->arg_count && supplied[first]) first++;
    const MsSpan label = arg->has_name ? ms_names_span(scan->program->names, arg->name) : (MsSpan){0};
    if (arg->has_name && first == (uint32_t)p && arg->value->kind == MS_E_NAME && arg->value->u.sym == arg->name &&
        arg->pos.offset < arg->value->pos.offset && arg->value->pos.offset <= scan->source.len) {
      drop_label(scan, arg->pos.offset, arg->value->pos.offset, label.len);
    }
    supplied[p] = true;
  }
}

static bool fmt_drop_labels(MsArena *arena, MsSpan path, MsSpan display, MsSpan source, MsSpan *edited, MsSpan *error) {
  MsCheckedInput checked = {.eager_std = true};
  const bool clean = ms_checked_input_load(arena, &checked, path, MS_INPUT_ANALYSIS);
  *edited = source;
  if (!clean) {
    if (checked.findings.len == 0) {
      *error = ms_message_format(arena, "%S: --drop-labels needs source that checks", display);
    } else {
      const Finding *first = &checked.findings.ptr[0];
      *error = ms_message_format(arena,
                                 "%S:%u:%u: %s: %S\n--drop-labels needs source that checks (%z error(s)); fix them, "
                                 "then re-run ms fmt --drop-labels %S",
                                 display, first->diag.pos.line, first->diag.pos.column, first->phase,
                                 first->diag.message, checked.findings.len, display);
    }
  } else {
    for (uint32_t i = 0; i < checked.graph.count; i++) {
      if (!ms_span_equal(checked.graph.modules[i].source, source)) continue;
      const MsModuleInfo *info = &checked.program.modules.ptr[i];
      LabelScan scan = {.program = &checked.program, .facts = &info->facts, .source = source};
      const MsVisitor visitor = {.ctx = &scan, .expr = label_scan_expr};
      for (uint32_t d = 0; d < info->tree->ndecls; d++) ms_walk_decl(&visitor, info->tree->decls[d]);
      if (scan.cuts.len > 0) {
        ms_sort((uint8_t *)scan.cuts.ptr, scan.cuts.len, sizeof(LabelCut), cut_order, NULL);
        MsStrBuild out = ms_strbuild_new();
        size_t cursor = 0;
        for (size_t c = 0; c < scan.cuts.len; c++) {
          ms_strbuild_append(&out, ms_span_of(source.ptr + cursor, scan.cuts.ptr[c].from - cursor));
          cursor = scan.cuts.ptr[c].to;
        }
        ms_strbuild_append(&out, ms_span_of(source.ptr + cursor, source.len - cursor));
        *edited = ms_message_take_builder(arena, &out);
      }
      cut_list_free(&scan.cuts);
      break;
    }
  }
  ms_checked_input_free(&checked);
  return clean;
}

typedef struct FmtOptions {
  bool check, json, drop_labels;
} FmtOptions;

MS_LIST_DEFINE(TargetList, target_list, MsSpan)

/* One file's result: its display name and state, and the diagnostic text it adds to the report. */
typedef struct FmtOutcome {
  MsSpan display;
  const char *state;
  MsStrBuild diagnostic; /* JSON object, empty when there is none */
  MsStrBuild console;    /* terminal text, empty when there is none */
  bool listed;           /* a file of the report, not only a problem with a target */
} FmtOutcome;

static int64_t order_targets(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const MsSpan *x = (const void *)a;
  const MsSpan *y = (const void *)b;
  return ms_span_compare(*x, *y);
}

static bool is_option(const char *argument, const char *name) {
  return ms_span_is_text(ms_span_of_text(argument), name);
}

static int usage_error(const char *message) {
  (void)fprintf(stderr, "%s\n", message);
  return STATUS_USAGE;
}

/* Reads the arguments; returns 0 to go on or the status to exit with. */
static int parse_arguments(int argc, char **argv, FmtOptions *options, TargetList *targets) {
  bool positional = false;
  for (int index = 0; index < argc; index++) {
    const char *argument = argv[index];
    const MsSpan text = ms_span_of_text(argument);
    if (!positional && is_option(argument, "--")) {
      positional = true;
    } else if (!positional && is_option(argument, "--check")) {
      options->check = true;
    } else if (!positional && is_option(argument, "--json")) {
      options->json = true;
    } else if (!positional && is_option(argument, "--drop-labels")) {
      options->drop_labels = true;
    } else if (!positional && text.len > 0 && text.ptr[0] == '-') {
      (void)fprintf(stderr, "unknown option %s for ms fmt; run 'ms help fmt' for its options\n", argument);
      return STATUS_USAGE;
    } else if (text.len == 0) {
      return usage_error("ms fmt: an input argument is empty; pass a .ms file, directory, or ms.toml");
    } else {
      target_list_push(targets, text);
    }
  }
  if (targets->len == 0 && ms_path_kind(ms_span_of_text("ms.toml")) == MS_PATH_FILE) {
    target_list_push(targets, ms_span_of_text("ms.toml")); /* no target: the project in this directory */
  }
  if (targets->len == 0) {
    return usage_error("ms fmt: missing a target; pass .ms files, directories, or ms.toml");
  }
  if (options->json && !options->check) {
    return usage_error("--json requires ms fmt --check; remove --json to format files in place");
  }
  return 0;
}

/* The plain diagnostic `{code, phase: "format", message, position: file:1:1}`. */
static void plain_diagnostic(MsStrBuild *out, const char *code, MsSpan message, MsSpan display) {
  ms_strbuild_append_text(out, "    {\n      \"code\": ");
  ms_json_string(out, ms_span_of_text(code));
  ms_strbuild_append_text(out, ",\n      \"phase\": \"format\",\n      \"message\": ");
  ms_json_string(out, message);
  ms_strbuild_append_text(out, ",\n      \"position\": ");
  ms_json_position(out, display, (MsPos){.offset = 0, .line = 1, .column = 1}, 3);
  ms_strbuild_append_text(out, "\n    }");
}

static void report_plain(FmtOutcome *outcome, const char *code, MsSpan message) {
  outcome->state = "error";
  plain_diagnostic(&outcome->diagnostic, code, message, outcome->display);
  ms_strbuild_append(&outcome->console, message);
}

static void report_syntax(FmtOutcome *outcome, const MsDiag *diag) {
  outcome->state = "error";
  ms_json_diag(&outcome->diagnostic, outcome->display, "parse", diag);
  ms_strbuild_append(&outcome->console, outcome->display);
  ms_strbuild_append_text(&outcome->console, ":");
  ms_strbuild_append_u64(&outcome->console, diag->pos.line);
  ms_strbuild_append_text(&outcome->console, ":");
  ms_strbuild_append_u64(&outcome->console, diag->pos.column);
  ms_strbuild_append_text(&outcome->console, ": parse: ");
  ms_strbuild_append(&outcome->console, diag->message);
  ms_strbuild_append_text(
      &outcome->console,
      "\nfmt only formats source that parses; fix the syntax error above, then re-run ms fmt ");
  ms_strbuild_append(&outcome->console, outcome->display);
}

static void report_drift(FmtOutcome *outcome) {
  MsStrBuild message = ms_strbuild_new();
  ms_strbuild_append_text(&message, "Formatting needed: ");
  ms_strbuild_append(&message, outcome->display);
  ms_strbuild_append_text(&message, "; run ms fmt ");
  ms_strbuild_append(&message, outcome->display);
  ms_strbuild_append_text(&message, " to rewrite it");
  outcome->state = "needs_formatting";
  plain_diagnostic(&outcome->diagnostic, "MSF001", ms_strbuild_span(&message), outcome->display);
  ms_strbuild_append(&outcome->console, ms_strbuild_span(&message));
  ms_strbuild_free(&message);
}

/* Formats one file. The file is rewritten in place so it keeps its permissions. */
static void format_file(MsSpan path, const FmtOptions *options, FmtOutcome *outcome) {
  MsBytes bytes = {0};
  if (!ms_file_read(path, &bytes)) {
    MsStrBuild message = ms_strbuild_new();
    ms_strbuild_append_text(&message, "ms fmt: cannot read ");
    ms_strbuild_append(&message, outcome->display);
    report_plain(outcome, "MSF002", ms_strbuild_span(&message));
    ms_strbuild_free(&message);
    return;
  }
  MsArena arena = {0};
  MsStrBuild formatted = ms_strbuild_new();
  MsDiag diag = {0};
  const MsSpan source = ms_bytes_span(&bytes);
  MsSpan text = source;
  MsSpan problem = {0};
  if (options->drop_labels && !fmt_drop_labels(&arena, path, outcome->display, source, &text, &problem)) {
    report_plain(outcome, "MSF002", problem);
  } else if (!ms_format(&arena, text, &formatted, &diag)) {
    report_syntax(outcome, &diag);
  } else if (ms_span_equal(source, ms_strbuild_span(&formatted))) {
    outcome->state = "clean";
  } else if (options->check) {
    report_drift(outcome);
  } else if (ms_file_write(path, ms_strbuild_span(&formatted))) {
    outcome->state = "formatted";
  } else {
    MsStrBuild message = ms_strbuild_new();
    ms_strbuild_append_text(&message, "ms fmt: cannot write ");
    ms_strbuild_append(&message, outcome->display);
    report_plain(outcome, "MSF002", ms_strbuild_span(&message));
    ms_strbuild_free(&message);
  }
  ms_strbuild_free(&formatted);
  ms_arena_free(&arena);
  ms_bytes_free(&bytes);
}

/* Files are independent, so a few workers take them in turn; the console text is printed afterwards in file order. */
enum { MAX_WORKERS = 16 };

typedef struct FmtJob {
  const FmtFile *files;
  size_t count;
  const FmtOptions *options;
  FmtOutcome *outcomes;
  _Atomic size_t next;
} FmtJob;

static void format_worker(void *argument) {
  FmtJob *job = argument;
  for (size_t index = atomic_fetch_add(&job->next, 1); index < job->count; index = atomic_fetch_add(&job->next, 1)) {
    format_file(job->files[index].path, job->options, &job->outcomes[index]);
  }
}

static void format_files(const FmtFile *files, size_t count, const FmtOptions *options, FmtOutcome *outcomes) {
  FmtJob job = {.files = files, .count = count, .options = options, .outcomes = outcomes};
  atomic_init(&job.next, 0);
  size_t workers = uv_available_parallelism();
  workers = workers > MAX_WORKERS ? MAX_WORKERS : workers;
  workers = workers > count ? count : workers;
  /* `--drop-labels` type-checks the project for each file; rewriting siblings concurrently races with reads. */
  if (options->drop_labels && !options->check) workers = 1;
  uv_thread_t threads[MAX_WORKERS];
  size_t started = 0;
  /* The calling thread is a worker too; a thread that cannot start only leaves its share to the others. */
  for (; started + 1 < workers; started++) {
    if (uv_thread_create(&threads[started], format_worker, &job) != 0) {
      break;
    }
  }
  format_worker(&job);
  for (size_t index = 0; index < started; index++) {
    (void)uv_thread_join(&threads[index]);
  }
}

/* The `--json` document: the files with their states and every diagnostic. */
static void write_report(MsStrBuild *out, const FmtOutcome *outcomes, size_t count) {
  ms_strbuild_append_text(out, "{\n  \"format\": 1,\n  \"files\": [");
  size_t listed = 0;
  for (size_t index = 0; index < count; index++) {
    if (!outcomes[index].listed) {
      continue;
    }
    ms_strbuild_append_text(out, listed++ == 0 ? "\n    {\n      \"path\": " : ",\n    {\n      \"path\": ");
    ms_json_string(out, outcomes[index].display);
    ms_strbuild_append_text(out, ",\n      \"status\": ");
    ms_json_string(out, ms_span_of_text(outcomes[index].state));
    ms_strbuild_append_text(out, "\n    }");
  }
  ms_strbuild_append_text(out, listed > 0 ? "\n  ],\n  \"diagnostics\": [" : "],\n  \"diagnostics\": [");
  bool first = true;
  for (size_t index = 0; index < count; index++) {
    if (outcomes[index].diagnostic.bytes.len == 0) {
      continue;
    }
    ms_strbuild_append_text(out, first ? "\n" : ",\n");
    ms_strbuild_append(out, ms_strbuild_span(&outcomes[index].diagnostic));
    first = false;
  }
  ms_strbuild_append_text(out, first ? "]\n}\n" : "\n  ]\n}\n");
}

/* A problem with a target: it adds a diagnostic and no file. */
static void report_problem(FmtOutcome *outcome, const FmtProblem *problem) {
  outcome->display = problem->display;
  outcome->state = "error";
  if (!problem->manifest) {
    plain_diagnostic(&outcome->diagnostic, "MSF002", problem->message, problem->display);
    ms_strbuild_append(&outcome->console, problem->message);
    return;
  }
  const MsDiag diag = {.pos = problem->position, .code = problem->code, .message = problem->message};
  ms_json_diag(&outcome->diagnostic, problem->display, "resolution", &diag);
  ms_strbuild_append(&outcome->console, problem->display);
  ms_strbuild_printf(&outcome->console, ":%u:%u: ", problem->position.line, problem->position.column);
  ms_strbuild_append(&outcome->console, problem->message);
}

static int print_console(const FmtOutcome *outcome, const FmtOptions *options) {
  if (outcome->console.bytes.len == 0) {
    return 0;
  }
  if (!options->json) {
    ms_span_write(stderr, ms_strbuild_span(&outcome->console));
    (void)fputc('\n', stderr);
  }
  return STATUS_FAILED;
}

static int64_t outcome_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const FmtOutcome *x = (const void *)a;
  const FmtOutcome *y = (const void *)b;
  return order_targets(env, (const uint8_t *)&x->display, (const uint8_t *)&y->display);
}

static void free_outcomes(FmtOutcome *outcomes, size_t count) {
  for (size_t index = 0; index < count; index++) {
    ms_strbuild_free(&outcomes[index].diagnostic);
    ms_strbuild_free(&outcomes[index].console);
  }
  free(outcomes);
}

static int run_fmt(MsArena *arena, const FmtOptions *options, const TargetList *targets, MsStrBuild *json_out,
                   MsStrBuild *err_out) {
  int status = 0;
  FmtFileList files = {0};
  FmtProblemList problems = {0};
  fmt_resolve_targets(arena, targets->ptr, targets->len, &files, &problems);
  const size_t count = problems.len + files.len;
  FmtOutcome *outcomes = calloc(count == 0 ? 1 : count, sizeof *outcomes);
  if (outcomes == NULL) {
    if (err_out != NULL) {
      ms_strbuild_append_text(err_out, "ms fmt: out of memory\n");
    } else {
      (void)fprintf(stderr, "ms fmt: out of memory\n");
    }
    fmt_file_list_free(&files);
    fmt_problem_list_free(&problems);
    return STATUS_FAILED;
  }
  for (size_t index = 0; index < problems.len; index++) {
    report_problem(&outcomes[index], &problems.ptr[index]);
    status |= print_console(&outcomes[index], options);
  }
  for (size_t index = 0; index < files.len; index++) {
    outcomes[problems.len + index].display = files.ptr[index].display;
    outcomes[problems.len + index].listed = true;
  }
  format_files(files.ptr, files.len, options, outcomes + problems.len);
  for (size_t index = 0; index < files.len; index++) {
    status |= print_console(&outcomes[problems.len + index], options);
  }
  if (files.len == 0 && status == 0 && !options->json) {
    (void)fprintf(stderr, "ms fmt: no .ms files found in ");
    for (size_t index = 0; index < targets->len; index++) {
      (void)fprintf(stderr, "%s%.*s", index == 0 ? "" : ", ", (int)targets->ptr[index].len,
                    (const char *)targets->ptr[index].ptr);
    }
    if (targets->len == 1) {
      MsArena scratch = ms_arena_new();
      ms_span_write(stderr, ms_project_nested_hint(&scratch, targets->ptr[0]));
      ms_arena_free(&scratch);
    }
    (void)fputc('\n', stderr);
    status = 1;
  }
  ms_sort((uint8_t *)outcomes, count, sizeof *outcomes, outcome_order, NULL);
  if (options->json && json_out != NULL) {
    write_report(json_out, outcomes, count);
  }
  free_outcomes(outcomes, count);
  fmt_file_list_free(&files);
  fmt_problem_list_free(&problems);
  return status;
}

int ms_fmt_command(int argc, char **argv) {
  FmtOptions options = {0};
  TargetList targets = {0};
  int status = parse_arguments(argc, argv, &options, &targets);
  if (status != 0) {
    target_list_free(&targets);
    return status;
  }
  ms_sort((uint8_t *)targets.ptr, targets.len, sizeof targets.ptr[0], order_targets, NULL);
  MsArena arena = ms_arena_new();
  MsStrBuild report = ms_strbuild_new();
  status = run_fmt(&arena, &options, &targets, options.json ? &report : NULL, NULL);
  if (options.json) {
    ms_span_write(stdout, ms_strbuild_span(&report));
  }
  ms_strbuild_free(&report);
  ms_arena_free(&arena);
  target_list_free(&targets);
  return status;
}

int ms_fmt_run_check_json(MsArena *arena, MsSpan target, MsSpan *out_json, MsSpan *err_text) {
  const FmtOptions options = {.check = true, .json = true};
  MsSpan target_copy = ms_arena_copy(arena, target);
  const TargetList targets = {.ptr = &target_copy, .len = 1};
  MsArena scratch = ms_arena_new();
  MsStrBuild json = ms_strbuild_new();
  MsStrBuild err = ms_strbuild_new();
  const int status = run_fmt(&scratch, &options, &targets, &json, &err);
  *out_json = ms_arena_copy(arena, ms_strbuild_span(&json));
  *err_text = ms_arena_copy(arena, ms_strbuild_span(&err));
  ms_strbuild_free(&err);
  ms_strbuild_free(&json);
  ms_arena_free(&scratch);
  return status;
}
