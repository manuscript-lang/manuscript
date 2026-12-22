/* Owns `ms run` (run_command.h): builds a temporary executable and runs it, with the program's own standard streams
 * or, with --json, captured into one document. */
#include "cli/files.h"
#include "cli/run_command.h"

#include <stdio.h>

#include "base/cache.h"
#include "base/dir.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/process.h"
#include "base/progress.h"
#include "tooling/diag_json.h"
#include "tooling/checked_input.h"
#include "cli/fault_record.h"
#include "cli/invocation.h"
#include "driver/pipeline.h"

enum { STATUS_FAILED = 1 };

typedef struct RunContext {
  MsArena *arena;
  const MsInvocation *invocation;
  MsSpan source_root;
} RunContext;

/* The head of the document: format, source root, status and the captured output. */
static void begin_document(MsStrBuild *out, const RunContext *context, int status, MsSpan stdout_text, MsSpan stderr_text) {
  ms_strbuild_append_text(out, "{\n  \"format\": 1,\n  \"source_root\": ");
  ms_json_string(out, context->source_root);
  ms_strbuild_printf(out, ",\n  \"exit_code\": %d,\n  \"stdout\": ", status);
  ms_json_string(out, stdout_text);
  ms_strbuild_append_text(out, ",\n  \"stderr\": ");
  ms_json_string(out, stderr_text);
}

static int print_compile_failure(const RunContext *context, const MsCheckedInput *checked) {
  if (!context->invocation->json) {
    return ms_checked_input_report(checked);
  }
  MsStrBuild out = ms_strbuild_new();
  begin_document(&out, context, STATUS_FAILED, (MsSpan){0}, (MsSpan){0});
  ms_strbuild_append_text(&out, ",\n  \"reason\": \"compile_error\",\n  \"diagnostics\": [");
  for (size_t i = 0; i < checked->findings.len; i++) {
    ms_strbuild_append_text(&out, i == 0 ? "\n" : ",\n");
    ms_json_diag(&out, checked->findings.ptr[i].file, checked->findings.ptr[i].phase, &checked->findings.ptr[i].diag);
  }
  ms_strbuild_append_text(&out, checked->findings.len == 0 ? "]\n}\n" : "\n  ]\n}\n");
  ms_span_write(stdout, ms_strbuild_span(&out));
  ms_strbuild_free(&out);
  return STATUS_FAILED;
}

/* A failure of the run itself (building the executable, starting it): code MSN001 at the input's first byte. */
static int report_error(const RunContext *context, const char *phase, MsSpan message) {
  if (!context->invocation->json) {
    ms_span_write(stderr, ms_message_format(context->arena, "%S\n", message));
    return STATUS_FAILED;
  }
  MsStrBuild out = ms_strbuild_new();
  begin_document(&out, context, STATUS_FAILED, (MsSpan){0}, (MsSpan){0});
  ms_strbuild_printf(&out, ",\n  \"reason\": \"%s_error\",\n  \"diagnostics\": [\n    {\n      \"code\": \"MSN001\",\n"
                           "      \"phase\": \"%s\",\n      \"message\": ",
                     phase, phase);
  ms_json_string(&out, message);
  ms_strbuild_append_text(&out, ",\n      \"position\": ");
  ms_json_position(&out, context->invocation->filename, (MsPos){.line = 1, .column = 1}, 3);
  ms_strbuild_append_text(&out, "\n    }\n  ]\n}\n");
  ms_span_write(stdout, ms_strbuild_span(&out));
  ms_strbuild_free(&out);
  return STATUS_FAILED;
}

/* Appends `,\n  "fault": {...}` for the record at `path`, moving the object from the six-space nesting of
 * fault_record_json to two; nothing when the process left no record. */
static void append_fault(MsStrBuild *out, MsArena *arena, MsSpan path) {
  const MsSpan json = fault_record_json(arena, ms_cli_read_text(arena, path));
  if (json.len == 0) {
    return;
  }
  ms_strbuild_append_text(out, ",\n  \"fault\": ");
  for (size_t i = 0; i < json.len; i++) {
    ms_strbuild_append(out, (MsSpan){json.ptr + i, 1});
    if (json.ptr[i] != '\n') {
      continue;
    }
    size_t spaces = 0;
    while (spaces < 4 && i + 1 < json.len && json.ptr[i + 1] == ' ') {
      i++;
      spaces++;
    }
  }
}

/* Starts the executable with the program's arguments; the process status is its own. */
static int execute(const RunContext *context, MsSpan executable, MsSpan directory) {
  const MsInvocation *invocation = context->invocation;
  MsSpanList argv = {0};
  ms_span_list_push(&argv, executable);
  for (size_t i = 0; i < invocation->arguments.len; i++) {
    ms_span_list_push(&argv, invocation->arguments.ptr[i]);
  }
  const MsSpan out_path = ms_message_format(context->arena, "%S/stdout", directory, (MsSpan){0});
  const MsSpan err_path = ms_message_format(context->arena, "%S/stderr", directory, (MsSpan){0});
  const MsSpan record_path = ms_message_format(context->arena, "%S/fault", directory, (MsSpan){0});
  const MsSpan record_env = ms_message_format(context->arena, "MS_FAULT_RECORD=%S", record_path, (MsSpan){0});
  const MsProcessSpec spec = {.argv = argv.ptr, .argc = argv.len, .log_path = out_path, .error_path = err_path,
                              .env = invocation->json ? &record_env : NULL, .envc = invocation->json ? 1 : 0,
                              .inherit = !invocation->json};
  MsStrBuild why = ms_strbuild_new();
  int status = 0;
  (void)fflush(stdout);
  const bool started = ms_process_run(&spec, &status, &why);
  if (!started) {
    status = report_error(context, "execution", ms_arena_copy(context->arena, ms_strbuild_span(&why)));
  } else if (invocation->json) {
    MsStrBuild out = ms_strbuild_new();
    begin_document(&out, context, status, ms_cli_read_text(context->arena, out_path), ms_cli_read_text(context->arena, err_path));
    append_fault(&out, context->arena, record_path);
    ms_strbuild_append_text(&out, ",\n  \"diagnostics\": []\n}\n");
    ms_span_write(stdout, ms_strbuild_span(&out));
    ms_strbuild_free(&out);
  }
  ms_strbuild_free(&why);
  ms_span_list_free(&argv);
  return status;
}

static int build_and_run(MsArena *arena, const MsInvocation *invocation, MsCheckedInput *checked) {
  RunContext context = {.arena = arena, .invocation = invocation};
  ms_progress_begin(invocation->json);
  const MsLoadOptions load = {.imports_only = ms_cache_mode_from_env() == MS_CACHE_ON};
  const bool loaded = ms_checked_input_load_graph(arena, checked, invocation->filename, MS_INPUT_PROGRAM, &load);
  context.source_root = checked->graph.source_root;
  if (!loaded) {
    ms_progress_end();
    return print_compile_failure(&context, checked);
  }
  MsString temp = ms_temp_dir();
  MsString directory = ms_string_empty();
  const bool made = ms_dir_make_temp(ms_string_span(&temp), ms_span_of_text("manuscript-run-"), &directory);
  ms_string_release(&temp);
  if (!made) {
    ms_progress_end();
    return report_error(&context, "execution", ms_span_of_text("cannot create a temporary directory"));
  }
  const MsSpan folder = ms_arena_copy(arena, ms_string_span(&directory));
  const MsSpan executable = ms_message_format(arena, MS_TEMP_PROGRAM, folder, (MsSpan){0});
  MsSpan error = {0};
  const MsLinkCacheRequest cache_req = {.graph = &checked->graph,
                                        .source_path = ms_pipeline_source_path(&checked->graph, ms_pipeline_graph_entry_index(&checked->graph)),
                                        .build_type = invocation->build_type, .output = executable,
                                        .link = invocation->link.ptr, .link_count = invocation->link.len,
                                        .static_libc = invocation->static_libc, .cpu = invocation->cpu, .temporary = true};
  int status = 0;
  if (ms_pipeline_try_link_cached(&cache_req, &error)) {
    ms_progress_end();
    status = execute(&context, executable, folder);
  } else if (error.len > 0) {
    ms_progress_end();
    status = report_error(&context, "build", error);
  } else if (!ms_checked_input_finish_check(arena, checked, MS_INPUT_PROGRAM, NULL)) {
    ms_progress_end();
    status = print_compile_failure(&context, checked);
  } else {
    const MsLinkRequest request = {.program = &checked->program, .entry = checked->entry,
                                   .source_path = ms_pipeline_source_path(&checked->graph, checked->entry),
                                   .graph = &checked->graph,
                                   .build_type = invocation->build_type, .output = executable,
                                   .link = invocation->link.ptr, .link_count = invocation->link.len,
                                   .static_libc = invocation->static_libc, .cpu = invocation->cpu, .temporary = true};
    const bool linked = ms_pipeline_link(&request, &error);
    ms_progress_end();
    status = linked ? execute(&context, executable, folder) : report_error(&context, "build", error);
  }
  ms_path_remove_tree(folder);
  ms_string_release(&directory);
  return status;
}

int ms_run_command(int argc, char **argv) {
  MsArena arena = ms_arena_new();
  MsInvocation invocation = {0};
  int status = ms_invocation_parse(&arena, "run", argc, argv, &invocation);
  if (status == 0) {
    MsCheckedInput checked = {0};
    status = build_and_run(&arena, &invocation, &checked);
    ms_checked_input_free(&checked);
  }
  ms_invocation_free(&invocation);
  ms_arena_free(&arena);
  return status;
}
