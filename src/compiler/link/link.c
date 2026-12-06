/* Owns the steps every host's link shares: prepare, run lld, finish (see link.h). What differs per host is
 * in link_linux.c, link_macos.c and link_windows.c. */
#include "compiler/link/link.h"

#include "base/alloc.h"
#include "base/clock.h"
#include "base/fatal.h"
#include "base/file.h"
#include "base/process.h"
#include "compiler/link/link_job.h"

static void job_free(LinkJob *job) {
  for (size_t index = 0; index < job->args.len; index++) {
    ms_string_release(&job->args.ptr[index]);
  }
  link_arg_list_free(&job->args);
  ms_string_release(&job->scratch);
}

enum { RSP_ARG_THRESHOLD = 64, RSP_BYTE_THRESHOLD = 8192 };

/* Appends one argument quoted for lld's response-file parser (Windows vs POSIX rules). */
static void append_rsp_arg(MsStrBuild *out, MsSpan arg) {
  ms_strbuild_append_byte(out, '"');
#ifdef _WIN32
  size_t backslashes = 0;
  for (size_t i = 0; i < arg.len; i++) {
    const uint8_t c = arg.ptr[i];
    if (c == '\\') {
      backslashes++;
    } else if (c == '"') {
      for (size_t k = 0; k < backslashes * 2 + 1; k++) ms_strbuild_append_byte(out, '\\');
      ms_strbuild_append_byte(out, '"');
      backslashes = 0;
    } else {
      for (size_t k = 0; k < backslashes; k++) ms_strbuild_append_byte(out, '\\');
      ms_strbuild_append_byte(out, c);
      backslashes = 0;
    }
  }
  for (size_t k = 0; k < backslashes * 2; k++) ms_strbuild_append_byte(out, '\\');
#else
  for (size_t i = 0; i < arg.len; i++) {
    const uint8_t c = arg.ptr[i];
    if (c == '"' || c == '\\') {
      ms_strbuild_append_byte(out, '\\');
    }
    ms_strbuild_append_byte(out, c);
  }
#endif
  ms_strbuild_append_text(out, "\"\n");
}

static bool run_lld(LinkJob *job, MsStrBuild *why) {
  size_t total_bytes = 0;
  for (size_t index = 1; index < job->args.len; index++) {
    total_bytes += ms_string_span(&job->args.ptr[index]).len + 1;
  }
  const bool use_rsp = job->args.len > RSP_ARG_THRESHOLD || total_bytes > RSP_BYTE_THRESHOLD;
  MsString rsp_path = ms_string_empty();
  MsString rsp_arg = ms_string_empty();
  MsSpan rsp_argv[4];
  MsSpan *argv = NULL;
  size_t argc = 0;

  if (use_rsp && job->args.len >= 4) {
    /* lld's top-level dispatcher inspects `-flavor <kind>` before handing `@file` to the flavor driver. */
    const size_t prefix = ms_span_is_text(ms_string_span(&job->args.ptr[1]), "-flavor") ? 3 : 1;
    MsStrBuild path = ms_strbuild_new();
    ms_strbuild_append(&path, job->request->output);
    ms_strbuild_append_text(&path, ".link.rsp");
    rsp_path = ms_strbuild_finish(&path);
    MsStrBuild body = ms_strbuild_new();
    for (size_t index = prefix; index < job->args.len; index++) {
      append_rsp_arg(&body, ms_string_span(&job->args.ptr[index]));
    }
    const bool wrote = ms_file_write(ms_string_span(&rsp_path), ms_strbuild_span(&body));
    ms_strbuild_free(&body);
    if (!wrote) {
      ms_strbuild_append_text(why, "cannot write linker response file ");
      ms_strbuild_append(why, ms_string_span(&rsp_path));
      ms_string_release(&rsp_path);
      return false;
    }
    MsStrBuild at = ms_strbuild_new();
    ms_strbuild_append_byte(&at, '@');
    ms_strbuild_append(&at, ms_string_span(&rsp_path));
    rsp_arg = ms_strbuild_finish(&at);
    for (size_t i = 0; i < prefix; i++) {
      rsp_argv[i] = ms_string_span(&job->args.ptr[i]);
    }
    rsp_argv[prefix] = ms_string_span(&rsp_arg);
    argv = rsp_argv;
    argc = prefix + 1;
  } else {
    size_t argv_bytes = 0;
    if (!ms_size_mul(job->args.len, sizeof(MsSpan), &argv_bytes)) {
      ms_fatal(MS_FATAL_OVERFLOW, "argument count");
    }
    argv = ms_alloc(argv_bytes);
    for (size_t index = 0; index < job->args.len; index++) {
      argv[index] = ms_string_span(&job->args.ptr[index]);
    }
    argc = job->args.len;
  }

  MsStrBuild log_path = ms_strbuild_new();
  ms_strbuild_append(&log_path, job->request->output);
  ms_strbuild_append_text(&log_path, ".link.log");
  MsString log = ms_strbuild_finish(&log_path);
  MsProcessSpec spec = {.argv = argv, .argc = argc, .directory = ms_span_of(NULL, 0),
                        .log_path = ms_string_span(&log)};
  MsStrBuild detail = ms_strbuild_new();
  bool ok = ms_process_run_logged(ms_span_of_text("the bundled linker"), &spec, &detail);
  if (!ok) {
    ms_strbuild_append_text(why, "linking failed; the linker output follows. ");
    link_host_advice(ms_strbuild_span(&detail), job->options->musl, why);
    ms_strbuild_append_text(why, ":\n");
    ms_strbuild_append(why, ms_strbuild_span(&detail));
  }
  ms_strbuild_free(&detail);
  ms_path_remove(ms_string_span(&log));
  ms_string_release(&log);
  if (use_rsp && job->args.len >= 4) {
    ms_path_remove(ms_string_span(&rsp_path));
    ms_string_release(&rsp_path);
    ms_string_release(&rsp_arg);
  } else {
    ms_free(argv);
  }
  return ok;
}

bool link_executable(const LinkOptions *options, const LinkRequest *request, MsStrBuild *why) {
  LinkJob job = {.options = options, .request = request, .scratch = ms_string_empty()};
  const bool report = ms_build_times_enabled();
  int64_t mark = ms_clock_ns();
  bool ok = link_host_prepare(&job, why);
  ms_build_time_step(report, "  prepare", &mark);
  if (ok) {
    ok = run_lld(&job, why);
  }
  ms_build_time_step(report, "  lld", &mark);
  ok = link_host_finish(&job, ok, why) && ok;
  ms_build_time_step(report, "  finish", &mark);
  job_free(&job);
  return ok;
}
