/* cli/emit_command.c: `ms build --emit mir <file.ms> [-o file] [--ir]`. A single file or a project entry: loaded, checked,
 * lowered, and printed as MIR text or as LLVM IR. Status 0 is printed, 1 a diagnostic or a back-end failure, 2 usage. */
#include "cli/files.h"
#include "cli/emit_command.h"

#include <stdio.h>

#include "base/cstr.h"
#include "base/file.h"
#include "cli/backend.h"
#include "tooling/checked_input.h"
#include "cli/invocation.h"
#include "cli/pipeline.h"

enum { STATUS_FAILED = 1 };

static int emit_program(MsCheckedInput *checked, const MsInvocation *invocation, bool ir, bool optimize, bool tests,
                        bool faults, bool lean, MsSpan only) {
  MsStrBuild out = ms_strbuild_new();
  MsStrBuild why = ms_strbuild_new();
  /* With --opt the options are a Release build's, so the IR shown is what `opt` receives. */
  const MsLinkRequest release = {.build_type = MS_BUILD_RELEASE, .tests = tests};
  BackendOptions options = optimize ? ms_pipeline_backend_options(&release)
                                    : (BackendOptions){.tests = tests};
  options.verify = true; /* `ms build --emit mir` shows what the passes make, so it checks each step */
  const bool ok = lean ? ms_backend_lean(&checked->program, checked->entry, tests, only, &out, &why)
                  : faults ? ms_backend_faults(&checked->program, checked->entry, tests, only, &out, &why)
                  : ir ? ms_backend_ir(&checked->program, checked->entry, &options, &out, &why)
                     : ms_backend_mir(&checked->program, checked->entry, optimize, tests, &out, &why);
  int status = STATUS_FAILED;
  if (ok) {
    status = ms_cli_write_output(invocation->output, ms_strbuild_span(&out));
  } else {
    const MsSpan text = ms_strbuild_span(&why);
    (void)fwrite(text.ptr, 1, text.len, stderr);
  }
  ms_strbuild_free(&out);
  ms_strbuild_free(&why);
  return status;
}

int ms_emit_command(int argc, char **argv) {
  bool ir = false;
  bool optimize = false;
  bool tests = false;
  bool faults = false;
  bool lean = false;
  MsSpan only = {0};
  int kept = 0;
  for (int index = 0; index < argc; index++) {
    if (ms_cstr_equal(argv[index], "--ir")) {
      ir = true;
    } else if (ms_cstr_equal(argv[index], "--tests")) {
      tests = true;
    } else if (ms_cstr_equal(argv[index], "--faults")) {
      faults = true;
    } else if (ms_cstr_equal(argv[index], "--lean")) {
      lean = true;
    } else if (ms_cstr_equal(argv[index], "--in")) {
      if (index + 1 >= argc) {
        (void)fprintf(stderr, "ms build: --in needs the text a source path contains\n");
        return 2;
      }
      only = ms_span_of_text(argv[++index]);
    } else if (ms_cstr_equal(argv[index], "--opt")) {
      optimize = true;
    } else {
      argv[kept++] = argv[index];
    }
  }
  MsArena arena = ms_arena_new();
  MsInvocation invocation = {0};
  int status = ms_invocation_parse(&arena, "emit", kept, argv, &invocation);
  if (status == 0) {
    MsCheckedInput checked = {0};
    if (ms_checked_input_load(&arena, &checked, invocation.filename, tests ? MS_INPUT_TESTS : MS_INPUT_PROGRAM)) {
      status = emit_program(&checked, &invocation, ir, optimize, tests, faults, lean, only);
    } else {
      status = invocation.json ? ms_checked_input_report_json(&checked) : ms_checked_input_report(&checked);
    }
    ms_checked_input_free(&checked);
  }
  ms_invocation_free(&invocation);
  ms_arena_free(&arena);
  return status;
}
