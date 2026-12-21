/* Driver: the `ms` entry point, option routing (`check --only`, `build --emit`, `dev doc`), and lightweight
 * commands (`clean`, `build --emit`, `dev doc`). */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "base/arena.h"
#include "base/cache.h"
#include "base/cstr.h"
#include "base/dir.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/strbuild.h"
#include "cli/bench_command.h"
#include "cli/build_command.h"
#include "cli/check_all_command.h"
#include "cli/check_command.h"
#include "cli/files.h"
#include "cli/fmt_command.h"
#include "cli/help_command.h"
#include "cli/init_command.h"
#include "cli/invocation.h"
#include "cli/package_commands.h"
#include "cli/run_command.h"
#include "cli/search_symbol_command.h"
#include "cli/test_command.h"
#include "compiler/hir/hir.h"
#include "compiler/verify/verify.h"
#include "driver/pipeline.h"
#include "lsp/lsp_command.h"
#include "tooling/checked_input.h"
#include "tooling/diag_json.h"
#include "tooling/guide.h"

enum { EXIT_OK = 0, EXIT_FAILED = 1, EXIT_USAGE = 2, DOC_FORMAT = 2 };

/* ---- `ms build --emit` ---- */

static int emit_program(MsCheckedInput *checked, const MsInvocation *invocation, bool ir, bool hir_mode, bool optimize,
                        bool tests, bool faults, bool lean_mode, MsSpan only) {
  MsStrBuild out = ms_strbuild_new(), why = ms_strbuild_new();
  bool ok = false;
  if (hir_mode) {
    HirProgram *hir = ms_hir_attach(&checked->program);
    ok = hir != NULL && ms_hir_verify_program(hir, &why);
    if (ok) {
      for (size_t i = 0; i < hir->funcs.len; i++) ms_hir_print_func(&hir->funcs.ptr[i], checked->program.names, &out);
    }
  } else if (lean_mode) {
    ok = ms_backend_lean(&checked->program, checked->entry, only, &out, &why);
  } else {
    const MsLinkRequest release = {.build_type = MS_BUILD_RELEASE, .tests = tests};
    BackendOptions options = optimize ? ms_pipeline_backend_options(&release) : (BackendOptions){.tests = tests};
    options.verify = true;
    ok = faults ? ms_backend_faults(&checked->program, checked->entry, tests, only, &out, &why)
         : ir   ? ms_backend_ir(&checked->program, checked->entry, &options, &out, &why)
                : ms_backend_mir(&checked->program, checked->entry, optimize, tests, &out, &why);
  }
  int status = EXIT_FAILED;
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

static int emit_command(int argc, char **argv) {
  bool ir = false, hir_mode = false, optimize = false, tests = false, faults = false, lean_mode = false;
  MsSpan only = {0};
  int kept = 0;
  for (int i = 0; i < argc; i++) {
    if (ms_cstr_equal(argv[i], "--ir")) ir = true;
    else if (ms_cstr_equal(argv[i], "--hir")) hir_mode = true;
    else if (ms_cstr_equal(argv[i], "--tests")) tests = true;
    else if (ms_cstr_equal(argv[i], "--faults")) faults = true;
    else if (ms_cstr_equal(argv[i], "--lean")) lean_mode = true;
    else if (ms_cstr_equal(argv[i], "--opt")) optimize = true;
    else if (ms_cstr_equal(argv[i], "--in")) {
      if (i + 1 >= argc) {
        (void)fprintf(stderr, "ms build: --in needs the text a source path contains\n");
        return EXIT_USAGE;
      }
      only = ms_span_of_text(argv[++i]);
    } else {
      argv[kept++] = argv[i];
    }
  }
  MsArena arena = ms_arena_new();
  MsInvocation invocation = {0};
  int status = ms_invocation_parse(&arena, "emit", kept, argv, &invocation);
  if (status == 0) {
    MsCheckedInput checked = {0};
    const MsInputTarget target = lean_mode ? MS_INPUT_ANALYSIS : tests ? MS_INPUT_TESTS : MS_INPUT_PROGRAM;
    if (ms_checked_input_load(&arena, &checked, invocation.filename, target)) {
      status = emit_program(&checked, &invocation, ir, hir_mode, optimize, tests, faults, lean_mode, only);
    } else {
      status = invocation.json ? ms_checked_input_report_json(&checked) : ms_checked_input_report(&checked);
    }
    ms_checked_input_free(&checked);
  }
  ms_invocation_free(&invocation);
  ms_arena_free(&arena);
  return status;
}

static int verify_command(int argc, char **argv) {
  MsSpan only = {0};
  int kept = 0;
  for (int i = 0; i < argc; i++) {
    if (ms_cstr_equal(argv[i], "--in")) {
      if (i + 1 >= argc) {
        (void)fprintf(stderr, "ms check --only verify: --in needs the text a source path contains\n");
        return EXIT_USAGE;
      }
      only = ms_span_of_text(argv[++i]);
    } else {
      argv[kept++] = argv[i];
    }
  }
  MsArena arena = ms_arena_new();
  MsInvocation invocation = {0};
  int status = ms_invocation_parse(&arena, "check", kept, argv, &invocation);
  if (status == 0) {
    MsCheckedInput checked = {0};
    if (ms_checked_input_load(&arena, &checked, invocation.filename, MS_INPUT_ANALYSIS)) {
      MsVerifyResult res = {0};
      MsStrBuild report = ms_strbuild_new(), why = ms_strbuild_new();
      const bool ok = ms_verify_run_lean(&checked.program, checked.entry, only, &arena, &res, &report, &why);
      if (invocation.json) {
        MsStrBuild out = ms_strbuild_new();
        ms_strbuild_printf(&out, "{\"ok\":%s,\"lean_available\":%s,\"proven\":%u,\"assumed\":%u,\"unverified\":%u,\"findings\":[",
                           ok ? "true" : "false", res.lean_available ? "true" : "false",
                           res.proven_count, res.assumed_count, res.unverified_count);
        for (uint32_t i = 0; i < res.finding_count; i++) {
          const MsVerifyFinding *f = &res.findings[i];
          if (i > 0) ms_strbuild_append_byte(&out, ',');
          ms_strbuild_append_text(&out, "{\"code\":");
          ms_json_string(&out, ms_span_of_text(f->code != NULL ? f->code : ""));
          ms_strbuild_append_text(&out, ",\"file\":");
          ms_json_string(&out, f->file);
          ms_strbuild_printf(&out, ",\"line\":%u,\"column\":%u,\"message\":", f->pos.line, f->pos.column);
          ms_json_string(&out, f->message);
          ms_strbuild_append_byte(&out, '}');
        }
        ms_strbuild_append_text(&out, "]}\n");
        (void)fwrite(out.bytes.ptr, 1, out.bytes.len, stdout);
        ms_strbuild_free(&out);
      } else {
        for (uint32_t i = 0; i < res.finding_count; i++) {
          const MsVerifyFinding *f = &res.findings[i];
          if (f->file.len > 0) {
            (void)fprintf(stderr, "%.*s:%u:%u: error[%s]: %.*s\n", (int)f->file.len, (const char *)f->file.ptr,
                          f->pos.line, f->pos.column, f->code, (int)f->message.len, (const char *)f->message.ptr);
          } else {
            (void)fprintf(stderr, "error[%s]: %.*s\n", f->code, (int)f->message.len, (const char *)f->message.ptr);
          }
        }
        if (why.bytes.len > 0) (void)fwrite(why.bytes.ptr, 1, why.bytes.len, stderr);
        if (report.bytes.len > 0) (void)fwrite(report.bytes.ptr, 1, report.bytes.len, stdout);
      }
      status = ok ? EXIT_OK : EXIT_FAILED;
      ms_strbuild_free(&report);
      ms_strbuild_free(&why);
    } else {
      status = invocation.json ? ms_checked_input_report_json(&checked) : ms_checked_input_report(&checked);
    }
    ms_checked_input_free(&checked);
  }
  ms_invocation_free(&invocation);
  ms_arena_free(&arena);
  return status;
}

/* ---- `ms dev doc` ---- */

static void doc_field(MsStrBuild *out, const char *indent, const char *key, MsSpan value, bool always) {
  if (value.len == 0 && !always) return;
  ms_strbuild_append_text(out, ",\n");
  ms_strbuild_append_text(out, indent);
  ms_strbuild_append_byte(out, '"');
  ms_strbuild_append_text(out, key);
  ms_strbuild_append_text(out, "\": ");
  ms_json_string(out, value);
}

static void doc_decl_json(MsStrBuild *out, const MsApiDecl *d) {
  ms_strbuild_append_text(out, "        {\n          \"name\": ");
  ms_json_string(out, d->name);
  doc_field(out, "          ", "kind", d->kind, true);
  doc_field(out, "          ", "doc", d->doc, false);
  if (d->opaque) ms_strbuild_append_text(out, ",\n          \"opaque\": true");
  doc_field(out, "          ", "declaration", d->declaration, true);
  if (d->effects.len > 0) {
    ms_strbuild_append_text(out, ",\n          \"effects\": [");
    for (size_t i = 0; i < d->effects.len; i++) {
      ms_strbuild_append_text(out, i > 0 ? ", " : "");
      ms_json_string(out, d->effects.ptr[i]);
    }
    ms_strbuild_append_byte(out, ']');
  }
  if (d->members.len > 0) {
    ms_strbuild_append_text(out, ",\n          \"members\": [\n");
    for (size_t i = 0; i < d->members.len; i++) {
      const MsApiMember *m = &d->members.ptr[i];
      ms_strbuild_append_text(out, "          {\n            \"name\": ");
      ms_json_string(out, m->name);
      doc_field(out, "            ", "kind", m->kind, true);
      doc_field(out, "            ", "signature", m->signature, true);
      doc_field(out, "            ", "doc", m->doc, true);
      doc_field(out, "            ", "contract", m->contract, false);
      if (m->effects.len > 0) {
        ms_strbuild_append_text(out, ",\n            \"effects\": [");
        for (size_t e = 0; e < m->effects.len; e++) {
          ms_strbuild_append_text(out, e > 0 ? ", " : "");
          ms_json_string(out, m->effects.ptr[e]);
        }
        ms_strbuild_append_byte(out, ']');
      }
      ms_strbuild_append_text(out, i + 1 < d->members.len ? "\n          },\n" : "\n          }\n");
    }
    ms_strbuild_append_text(out, "          ]");
  }
  ms_strbuild_append_text(out, "\n        }");
}

static int doc_command(int argc, char **argv) {
  MsArena arena = ms_arena_new();
  if (argc > 0) {
    const int status = ms_usage_error(&arena, ms_message_format(&arena, "ms dev doc takes no arguments, got %S; run 'ms help dev'",
                                                                ms_span_of_text(argv[0]), (MsSpan){0}));
    ms_arena_free(&arena);
    return status;
  }
  MsNames names;
  ms_names_init(&names);
  MsGuide guide = {0};
  ms_guide_build(&arena, &names, &guide);
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append(&out, ms_message_format(&arena, "{\n  \"format\": %z,\n  \"modules\": [\n", (size_t)DOC_FORMAT));
  for (size_t m = 0; m < guide.count; m++) {
    const MsApiModule *module = &guide.modules[m];
    ms_strbuild_append_text(&out, "    {\n      \"path\": ");
    ms_json_string(&out, module->path);
    ms_strbuild_append_text(&out, ",\n      \"declarations\": [\n");
    for (size_t d = 0; d < module->decls.len; d++) {
      doc_decl_json(&out, &module->decls.ptr[d]);
      ms_strbuild_append_text(&out, d + 1 < module->decls.len ? ",\n" : "\n");
    }
    ms_strbuild_append_text(&out, m + 1 < guide.count ? "      ]\n    },\n" : "      ]\n    }\n");
  }
  ms_strbuild_append_text(&out, "  ]\n}\n");
  (void)fwrite(out.bytes.ptr, 1, out.bytes.len, stdout);
  ms_strbuild_free(&out);
  ms_names_free(&names);
  ms_arena_free(&arena);
  return EXIT_OK;
}

/* ---- `ms clean` ---- */

static int clean_command(int argc, char **argv) {
  bool user_cache = false;
  MsSpan target = {0};
  for (int i = 0; i < argc; i++) {
    if (ms_cstr_equal(argv[i], "--user")) {
      user_cache = true;
    } else if (argv[i][0] == '-') {
      (void)fprintf(stderr, "ms clean: unknown option %s; run 'ms help clean' for its options\n", argv[i]);
      return EXIT_USAGE;
    } else if (target.len == 0) {
      target = ms_span_of_text(argv[i]);
    } else {
      (void)fprintf(stderr, "ms clean: expected at most one target path; run 'ms help clean'\n");
      return EXIT_USAGE;
    }
  }
  if (user_cache && target.len > 0) {
    (void)fprintf(stderr, "ms clean: --user does not take a target path; remove the path or drop --user\n");
    return EXIT_USAGE;
  }
  if (target.len > 0 && ms_path_kind(target) == MS_PATH_MISSING) {
    (void)fprintf(stderr, "ms clean: path does not exist: %.*s\n", (int)target.len, (const char *)target.ptr);
    return EXIT_FAILED;
  }
  MsStrBuild root = ms_strbuild_new();
  if (user_cache) ms_cache_user_dir(&root);
  else ms_cli_cache_root(target, &root);
  const MsSpan path = ms_strbuild_span(&root);
  bool existed = false;
  const bool ok = ms_cache_clean(path, &existed);
  if (!ok) (void)fprintf(stderr, "ms clean: cannot remove cache directory %.*s\n", (int)path.len, (const char *)path.ptr);
  else if (existed) (void)printf("Cleaned %.*s\n", (int)path.len, (const char *)path.ptr);
  else (void)printf("Cache already clean (%.*s)\n", (int)path.len, (const char *)path.ptr);
  ms_strbuild_free(&root);
  return ok ? EXIT_OK : EXIT_FAILED;
}

/* ---- Option routing (`check --only`, `build --emit`, `dev doc`) ---- */

typedef enum { OPTION_ABSENT, OPTION_FOUND, OPTION_NEEDS_VALUE } OptionState;

static OptionState take_value(int *argc, char **argv, const char *name, char **value) {
  const MsSpan flag = ms_span_of_text(name);
  for (int i = 0; i < *argc; i++) {
    if (ms_cstr_equal(argv[i], "--")) break;
    const MsSpan arg = ms_span_of_text(argv[i]);
    const bool joined = arg.len > flag.len && ms_span_starts_with(arg, flag) && arg.ptr[flag.len] == '=';
    if (!joined && !ms_cstr_equal(argv[i], name)) continue;
    int used = 1;
    if (joined) *value = argv[i] + flag.len + 1;
    else if (i + 1 < *argc) {
      *value = argv[i + 1];
      used = 2;
    } else {
      return OPTION_NEEDS_VALUE;
    }
    for (int j = i + used; j < *argc; j++) argv[j - used] = argv[j];
    *argc -= used;
    return OPTION_FOUND;
  }
  return OPTION_ABSENT;
}

static void prepend_arg(int *argc, char **argv, char *text) {
  memmove(argv + 1, argv, (size_t)*argc * sizeof argv[0]);
  argv[0] = text;
  (*argc)++;
}

static int check_route(int argc, char **argv) {
  char *only = NULL;
  const OptionState state = take_value(&argc, argv, "--only", &only);
  if (state == OPTION_NEEDS_VALUE) {
    (void)fprintf(stderr, "ms check: --only needs types, lint, fmt or verify; run 'ms help check'\n");
    return EXIT_USAGE;
  }
  if (state == OPTION_ABSENT) return ms_check_all_command(argc, argv);
  if (ms_cstr_equal(only, "types")) return ms_check_types_command(argc, argv);
  if (ms_cstr_equal(only, "lint")) return ms_lint_command(argc, argv);
  if (ms_cstr_equal(only, "verify")) return verify_command(argc, argv);
  if (ms_cstr_equal(only, "fmt")) {
    prepend_arg(&argc, argv, "--check");
    return ms_fmt_command(argc, argv);
  }
  (void)fprintf(stderr, "ms check: unknown --only %s; use types, lint, fmt or verify, or leave it out to run types, fmt and lint\n", only);
  return EXIT_USAGE;
}

static int build_route(int argc, char **argv) {
  char *emit = NULL;
  const OptionState state = take_value(&argc, argv, "--emit", &emit);
  if (state == OPTION_NEEDS_VALUE) {
    (void)fprintf(stderr, "ms build: --emit needs mir, ir, faults or lean; run 'ms help build'\n");
    return EXIT_USAGE;
  }
  if (state == OPTION_ABSENT) return ms_build_command(argc, argv);
  if (ms_cstr_equal(emit, "mir")) return emit_command(argc, argv);
  if (ms_cstr_equal(emit, "hir")) {
    prepend_arg(&argc, argv, "--hir");
    return emit_command(argc, argv);
  }
  if (ms_cstr_equal(emit, "faults")) {
    prepend_arg(&argc, argv, "--faults");
    return emit_command(argc, argv);
  }
  if (ms_cstr_equal(emit, "lean")) {
    prepend_arg(&argc, argv, "--lean");
    return emit_command(argc, argv);
  }
  if (ms_cstr_equal(emit, "ir")) {
    prepend_arg(&argc, argv, "--ir");
    return emit_command(argc, argv);
  }
  (void)fprintf(stderr, "ms build: unknown --emit %s; use mir, ir, faults or lean\n", emit);
  return EXIT_USAGE;
}

static int dev_route(int argc, char **argv) {
  if (argc >= 1 && ms_cstr_equal(argv[0], "doc")) return doc_command(argc - 1, argv + 1);
  (void)fputs(ms_help_page(ms_span_of_text("dev")), argc == 0 ? stdout : stderr);
  return argc == 0 ? EXIT_OK : EXIT_USAGE;
}

/* ---- Entry point and command dispatch ---- */

typedef struct CommandEntry {
  const char *name;
  int (*fn)(int argc, char **argv);
} CommandEntry;

static const CommandEntry COMMANDS[] = {
    {"check", check_route},
    {"fmt", ms_fmt_command},
    {"build", build_route},
    {"run", ms_run_command},
    {"test", ms_test_command},
    {"bench", ms_bench_command},
    {"clean", clean_command},
    {"init", ms_init_command},
    {"install", ms_install_command},
    {"add", ms_add_command},
    {"remove", ms_remove_command},
    {"search", ms_search_symbol_command},
    {"lsp", ms_lsp_command},
    {"help", ms_help_command},
    {"dev", dev_route},
};

static int dispatch(int argc, char **argv) {
#ifdef _WIN32
  (void)_setmode(_fileno(stdin), _O_BINARY);
  (void)_setmode(_fileno(stdout), _O_BINARY);
  (void)_setmode(_fileno(stderr), _O_BINARY);
#endif
  if (argc < 2 || ms_cstr_equal(argv[1], "--help") || ms_cstr_equal(argv[1], "-h")) {
    ms_help_print_top();
    return EXIT_OK;
  }
  if (ms_cstr_equal(argv[1], "--version")) return ms_version_command(argc - 2, argv + 2);
  for (size_t i = 0; i < MS_COUNT_OF(COMMANDS); i++) {
    if (!ms_cstr_equal(argv[1], COMMANDS[i].name)) continue;
    if (ms_help_requested(argc - 2, argv + 2)) {
      (void)fputs(ms_help_page(ms_span_of_text(argv[1])), stdout);
      return EXIT_OK;
    }
    return COMMANDS[i].fn(argc - 2, argv + 2);
  }
  ms_help_unknown_command(ms_span_of_text(argv[1]));
  return EXIT_USAGE;
}

int main(int argc, char **argv) {
  const int status = dispatch(argc, argv);
  if (fflush(stdout) != 0 || ferror(stdout)) {
    (void)fprintf(stderr, "ms: cannot write to standard output; the output is incomplete\n");
    return status == 0 ? EXIT_FAILED : status;
  }
  return status;
}
