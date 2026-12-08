/* Owns the shared link workflow (`link_executable`), command-line builder helpers, and symbol advice
 * (see link.h). Host-specific logic lives in link_hosts.c. */
#include "compiler/link/link.h"

#include "base/alloc.h"
#include "base/clock.h"
#include "base/fatal.h"
#include "base/file.h"
#include "base/path.h"
#include "base/process.h"
#include "base/search.h"
#include "compiler/link/link_job.h"

void link_job_push(LinkJob *job, MsSpan argument) {
  link_arg_list_push(&job->args, ms_string_from_span(argument));
}

void link_job_push_text(LinkJob *job, const char *literal) {
  link_job_push(job, ms_span_of_text(literal));
}

void link_job_push_all(LinkJob *job, const char *const *literals, size_t count) {
  for (size_t index = 0; index < count; index++) {
    link_job_push_text(job, literals[index]);
  }
}

void link_job_push_in(LinkJob *job, MsSpan directory, const char *name) {
  MsStrBuild path = ms_strbuild_new();
  ms_path_append_joined(&path, directory, ms_span_of_text(name));
  link_job_push(job, ms_strbuild_span(&path));
  ms_strbuild_free(&path);
}

MsString link_suffix(MsSpan base, const char *suffix) {
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append(&out, base);
  ms_strbuild_append_text(&out, suffix);
  return ms_strbuild_finish(&out);
}

static bool is_runtime_symbol(MsSpan name) {
  return ms_span_starts_with_text(name, "msrt_") || ms_span_starts_with_text(name, "msstd_");
}

/* The text after each `undefined symbol: ` marker, up to the end of its line without trailing spaces. */
static bool next_undefined(MsSpan *rest, MsSpan *name) {
  const MsSpan marker = ms_span_of_text("undefined symbol: ");
  size_t at = ms_find(rest->ptr, rest->len, marker.ptr, marker.len);
  if (at == SIZE_MAX) {
    return false;
  }
  size_t start = at + marker.len;
  size_t end = start;
  while (end < rest->len && rest->ptr[end] != '\n' && rest->ptr[end] != '\r') {
    end++;
  }
  *name = ms_span_of(rest->ptr + start, end - start);
  while (name->len > 0 && name->ptr[name->len - 1] == ' ') {
    name->len--;
  }
  *rest = ms_span_of(rest->ptr + end, rest->len - end);
  return true;
}

static void link_foreign_advice(MsSpan detail, MsStrBuild *out) {
  MsSpan rest = detail;
  MsSpan name = ms_span_of(NULL, 0);
  while (next_undefined(&rest, &name)) {
    if (is_runtime_symbol(name)) {
      continue;
    }
    ms_strbuild_append(out, name);
    ms_strbuild_append_text(out, " is not part of the Manuscript runtime; if an extern fn declares it, pass the "
                                "object or static library that defines it with --link <file>");
    return;
  }
  ms_strbuild_append_text(out, "A missing symbol or library usually means the Manuscript runtime does not match this "
                              "compiler, not a mistake in your source; reinstall ms");
}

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
    const size_t prefix = ms_span_is_text(ms_string_span(&job->args.ptr[1]), "-flavor") ? 3 : 1;
    rsp_path = link_suffix(job->request->output, ".link.rsp");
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

  MsString log = link_suffix(job->request->output, ".link.log");
  MsProcessSpec spec = {.argv = argv, .argc = argc, .directory = ms_span_of(NULL, 0),
                        .log_path = ms_string_span(&log)};
  MsStrBuild detail = ms_strbuild_new();
  bool ok = ms_process_run_logged(ms_span_of_text("the bundled linker"), &spec, &detail);
  if (!ok) {
    ms_strbuild_append_text(why, "linking failed; the linker output follows. ");
    link_foreign_advice(ms_strbuild_span(&detail), why);
    link_host_advice(job->options->musl, why);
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
