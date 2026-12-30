/* Owns invocation.h and build_type.h: option parsing, default targets, workspace expansion, and validation. */
#include "cli/invocation.h"

#include <stdint.h>
#include <stdio.h>

#include "base/chars.h"
#include "base/dir.h"
#include "base/duration.h"
#include "base/float_parse.h"
#include "base/message.h"
#include "base/path.h"
#include "base/strbuild.h"
#include "cli/help_command.h"
#include "compiler/project/project.h"

enum { STATUS_FAILED = 1, STATUS_USAGE = 2, FOR_TEST = 1, FOR_BENCH = 2, FOR_BOTH = 3, NANOS_PER_MS = 1000000 };

/* ---- build_type.h ---- */

static const char *const BUILD_TYPE_NAMES[] = {"Debug", "Release", "MinSizeRel", "ReleaseFast"};

const char *ms_build_type_name(MsBuildType type) { return BUILD_TYPE_NAMES[type]; }

bool ms_build_type_parse(MsSpan name, MsBuildType fallback, MsBuildType *out) {
  if (name.len == 0) {
    *out = fallback;
    return true;
  }
  for (int type = MS_BUILD_DEBUG; type <= MS_BUILD_RELEASEFAST; type++) {
    if (ms_ascii_equal_fold(name, ms_span_of_text(BUILD_TYPE_NAMES[type]))) {
      *out = (MsBuildType)type;
      return true;
    }
  }
  return false;
}

/* ---- shared CLI text/error helpers ---- */

int ms_usage_error(MsArena *arena, MsSpan message) {
  (void)fwrite(message.ptr, 1, message.len, stderr);
  (void)fputc('\n', stderr);
  (void)arena;
  return STATUS_USAGE;
}

MsSpan ms_invocation_quote(MsArena *arena, MsSpan text) {
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append_byte(&out, '"');
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '"' || text.ptr[i] == '\\') ms_strbuild_append_byte(&out, '\\');
    ms_strbuild_append_byte(&out, text.ptr[i]);
  }
  ms_strbuild_append_byte(&out, '"');
  return ms_message_take_builder(arena, &out);
}

bool ms_invocation_parse_int(MsSpan text, int64_t *out) {
  const bool neg = text.len > 0 && text.ptr[0] == '-';
  size_t at = text.len > 0 && (neg || text.ptr[0] == '+') ? 1 : 0;
  if (at >= text.len) return false;
  const uint64_t limit = (uint64_t)INT64_MAX + (neg ? 1u : 0u);
  uint64_t value = 0;
  for (; at < text.len; at++) {
    if (text.ptr[at] < '0' || text.ptr[at] > '9') return false;
    const uint64_t digit = (uint64_t)(text.ptr[at] - '0');
    if (value > (limit - digit) / 10u) return false;
    value = value * 10u + digit;
  }
  *out = neg ? (int64_t)(0u - value) : (int64_t)value;
  return true;
}

static bool is_one_of(MsSpan command, const char *const *names, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (ms_span_is_text(command, names[i])) return true;
  }
  return false;
}

/* ---- option table ---- */

typedef enum Kind { K_FLAG, K_TEXT, K_NAME, K_COUNT, K_POSITIVE, K_SEED, K_DURATION, K_PERCENT } Kind;

typedef struct Selection {
  const char *name;
  Kind kind;
  uint8_t commands;
  size_t at, set;
  int64_t least;
  const char *invalid, *example;
} Selection;

#define AT(field) offsetof(MsTestOptions, field)
static const Selection SELECTIONS[] = {
    {"--test", K_NAME, FOR_BOTH, AT(names), 0, 0, NULL, NULL},
    {"--bench", K_NAME, FOR_BOTH, AT(names), 0, 0, NULL, NULL},
    {"--match", K_TEXT, FOR_BOTH, AT(matching), 0, 0, NULL, NULL},
    {"--exclude", K_TEXT, FOR_BOTH, AT(exclude), 0, 0, NULL, NULL},
    {"--filter", K_TEXT, FOR_BOTH, AT(filter), 0, 0, NULL, "--filter \"test name\""},
    {"--repeat", K_COUNT, FOR_BOTH, AT(repeat), 0, 0, NULL, NULL},
    {"--shuffle", K_SEED, FOR_TEST, AT(shuffle_seed), AT(shuffled), 0, NULL, NULL},
    {"--runs", K_POSITIVE, FOR_TEST, AT(runs), 0, 0, NULL, NULL},
    {"--seed", K_SEED, FOR_TEST, AT(seed), AT(has_seed), 0, NULL, NULL},
    {"--fuzz", K_DURATION, FOR_TEST, AT(fuzz_ms), 0, 1, "invalid --fuzz %S; use a positive duration such as 30s or 5m", NULL},
    {"--time", K_DURATION, FOR_BENCH, AT(bench_time_ms), 0, NANOS_PER_MS,
     "invalid --time %S; use a duration of at least 1ms such as 200ms or 1s", NULL},
    {"--samples", K_POSITIVE, FOR_BENCH, AT(bench_samples), 0, 0, NULL, NULL},
    {"--iterations", K_POSITIVE, FOR_BENCH, AT(bench_iterations), 0, 0, NULL, NULL},
    {"--baseline", K_TEXT, FOR_BENCH, AT(baseline), 0, 0, NULL, NULL},
    {"--fail-over", K_PERCENT, FOR_BENCH, AT(fail_over), AT(has_fail_over), 0, NULL, NULL},
    {"--timeout", K_DURATION, FOR_BOTH, AT(timeout_ms), AT(timeout_set), 0,
     "invalid --timeout %S; use a duration such as 30s or 2m, or 0 to disable", "--timeout 30s"},
    {"--list", K_FLAG, FOR_BOTH, AT(list), 0, 0, NULL, NULL},
    {"--fail-fast", K_FLAG, FOR_BOTH, AT(fail_fast), 0, 0, NULL, NULL},
    {"--verbose", K_FLAG, FOR_BOTH, AT(verbose), 0, 0, NULL, NULL},
    {"--ops", K_FLAG, FOR_BENCH, AT(ops), 0, 0, NULL, NULL},
    {"--profile", K_FLAG, FOR_BENCH, AT(profile), 0, 0, NULL, NULL},
};
#undef AT

static const Selection *selection_named(MsSpan flag) {
  for (size_t i = 0; i < MS_COUNT_OF(SELECTIONS); i++) {
    if (ms_span_is_text(flag, SELECTIONS[i].name)) return &SELECTIONS[i];
  }
  return NULL;
}

static bool takes_value(MsSpan flag) {
  const Selection *s = selection_named(flag);
  return s != NULL ? s->kind != K_FLAG
                   : ms_span_is_text(flag, "-o") || ms_span_is_text(flag, "--output") ||
                         ms_span_is_text(flag, "--build-type") || ms_span_is_text(flag, "--link") ||
                         ms_span_is_text(flag, "--cpu");
}

bool ms_invocation_skips_value(MsSpan flag) { return takes_value(flag) || ms_span_is_text(flag, "--limit"); }

typedef struct Parser {
  MsArena *arena;
  MsInvocation *out;
  MsSpan command;
  const MsSpan *args;
  size_t count, at;
  uint8_t runner;
  MsSpan build_type_name, misplaced;
  bool selected;
} Parser;

static bool split_inline(MsSpan arg, MsSpan *flag, MsSpan *value) {
  *flag = arg;
  *value = (MsSpan){0};
  if (arg.len < 2 || arg.ptr[0] != '-' || arg.ptr[1] != '-') return false;
  for (size_t i = 0; i < arg.len; i++) {
    if (arg.ptr[i] == '=') {
      const MsSpan name = ms_span_of(arg.ptr, i);
      if (!takes_value(name)) return false;
      *flag = name;
      *value = ms_span_of(arg.ptr + i + 1, arg.len - i - 1);
      return true;
    }
  }
  return false;
}

static bool required_value(Parser *p, bool inline_value, MsSpan inline_text, MsSpan *value) {
  if (inline_value) *value = inline_text;
  else if (p->at + 1 < p->count) *value = p->args[++p->at];
  else return false;
  return value->len > 0;
}

static int usage(Parser *p, const char *format, MsSpan a, MsSpan b) {
  return ms_usage_error(p->arena, ms_message_format(p->arena, format, a, b));
}

static int selection_option(Parser *p, const Selection *s, bool inline_value, MsSpan inline_text) {
  MsTestOptions *test = &p->out->test;
  uint8_t *fields = (uint8_t *)test;
  const MsSpan flag = ms_span_of_text(s->name);
  MsSpan value = {0};
  p->selected = true;
  if (p->misplaced.len == 0 && (s->commands & p->runner) == 0) p->misplaced = flag;
  if (s->set != 0) *(bool *)(fields + s->set) = true;
  if (s->kind == K_FLAG) {
    *(bool *)(fields + s->at) = true;
    return 0;
  }
  if (!required_value(p, inline_value, inline_text, &value)) {
    return s->example != NULL ? usage(p, "%S requires a value, e.g. %S", flag, ms_span_of_text(s->example))
                              : usage(p, "%S requires a value; run 'ms help test' for examples", flag, (MsSpan){0});
  }
  int64_t number = 0;
  if (s->kind == K_NAME) {
    ms_span_list_push(&test->names, value);
  } else if (s->kind == K_TEXT) {
    __builtin_memcpy(fields + s->at, &value, sizeof value);
  } else if (s->kind == K_PERCENT) {
    double percent = 0;
    if (value.len == 0) return usage(p, "invalid %S; use a non-negative percentage", flag, (MsSpan){0});
    const MsSpan digits = ms_span_of(value.ptr, value.len - (value.ptr[value.len - 1] == '%' ? 1 : 0));
    if (digits.len == 0 || ms_parse_float(digits, &percent) != MS_PARSE_FLOAT_OK || percent < 0 || percent != percent) {
      return usage(p, "invalid %S; use a non-negative percentage", flag, (MsSpan){0});
    }
    __builtin_memcpy(fields + s->at, &percent, sizeof percent);
  } else if (s->kind == K_DURATION) {
    if (!ms_duration_parse(value, &number) || number < s->least) {
      return usage(p, s->invalid, ms_invocation_quote(p->arena, value), (MsSpan){0});
    }
    number = number > 0 && number < NANOS_PER_MS ? 1 : number / NANOS_PER_MS;
    __builtin_memcpy(fields + s->at, &number, sizeof number);
  } else if (!ms_invocation_parse_int(value, &number) || (s->kind != K_SEED && number <= 0)) {
    return usage(p, s->kind == K_SEED ? "invalid %S; use an integer seed" : "invalid %S; use a positive integer", flag,
                 (MsSpan){0});
  } else if (s->kind == K_COUNT) {
    const size_t count = (size_t)number;
    __builtin_memcpy(fields + s->at, &count, sizeof count);
  } else {
    __builtin_memcpy(fields + s->at, &number, sizeof number);
  }
  return 0;
}

static int resolve_directory_target(MsArena *arena, MsSpan command, MsSpan arg, MsSpan *out) {
  if (ms_path_kind(arg) != MS_PATH_DIRECTORY) {
    *out = arg;
    return 0;
  }
  MsStrBuild manifest = ms_strbuild_new();
  ms_path_append_joined(&manifest, arg, ms_span_of_text("ms.toml"));
  const MsSpan path = ms_message_take_builder(arena, &manifest);
  if (ms_path_kind(path) == MS_PATH_MISSING) {
    return ms_usage_error(arena, ms_message_format(arena,
                                                   "ms %S: %S is a directory without an ms.toml; pass a .ms file or "
                                                   "a project ms.toml, e.g. ms %S ms.toml",
                                                   ms_command_shown(command), arg, ms_command_shown(command)));
  }
  *out = path;
  return 0;
}

static int other_argument(Parser *p, MsSpan arg) {
  static const char *const PROG[] = {"run", "test", "bench"};
  const bool program_args = is_one_of(p->command, PROG, MS_COUNT_OF(PROG));
  if (arg.len == 0 || arg.ptr[0] != '-') {
    if (ms_span_is_text(p->command, "test")) {
      if (arg.len == 0) {
        return usage(p, "ms %S: an input argument is empty; pass a .ms file, directory, or ms.toml",
                     ms_command_shown(p->command), (MsSpan){0});
      }
      MsSpan target = {0};
      const int status = resolve_directory_target(p->arena, p->command, arg, &target);
      if (status != 0) return status;
      ms_span_list_push(&p->out->targets, target);
      return 0;
    }
    return ms_usage_error(p->arena,
                          ms_message_format(p->arena, "unexpected extra argument %S (ms %S takes one file; %s)", arg,
                                            ms_command_shown(p->command),
                                            program_args ? "arguments for the program go after --"
                                                         : "remove the extra argument"));
  }
  return ms_usage_error(p->arena,
                        ms_message_format(p->arena, "unknown option %S for ms %S; run 'ms help %S' for its options%s",
                                          arg, ms_command_shown(p->command), ms_command_help_page(p->command),
                                          program_args ? " (arguments for the program go after --)" : ""));
}

static int parse_options(Parser *p) {
  for (p->at = 1; p->at < p->count; p->at++) {
    MsSpan flag = {0}, value = {0};
    const MsSpan arg = p->args[p->at];
    const bool inline_value = split_inline(arg, &flag, &value);
    if (ms_span_is_text(flag, "--")) {
      for (size_t i = p->at + 1; i < p->count; i++) ms_span_list_push(&p->out->arguments, p->args[i]);
      return 0;
    }
    if (ms_span_is_text(flag, "--static")) {
      p->out->static_libc = true;
    } else if (ms_span_is_text(flag, "--json")) {
      p->out->json = true;
    } else if (ms_span_is_text(flag, "--build-type")) {
      MsSpan v = {0};
      if (!required_value(p, inline_value, value, &v)) {
        return usage(p, "--build-type requires a build type; use Debug, Release, MinSizeRel, or ReleaseFast",
                     (MsSpan){0}, (MsSpan){0});
      }
      if (p->build_type_name.len > 0) {
        return usage(p, "--build-type may only be specified once; remove the duplicate flag", (MsSpan){0}, (MsSpan){0});
      }
      p->build_type_name = v;
    } else if (ms_span_is_text(flag, "--cpu")) {
      if (!required_value(p, inline_value, value, &p->out->cpu) || p->out->cpu.len == 0) {
        return usage(p, "--cpu requires a CPU name, e.g. --cpu native or --cpu haswell", (MsSpan){0}, (MsSpan){0});
      }
    } else if (ms_span_is_text(flag, "--link")) {
      MsSpan path = {0};
      if (!required_value(p, inline_value, value, &path)) {
        return usage(p, "--link requires a path argument, e.g. --link native/libgreet.a", (MsSpan){0}, (MsSpan){0});
      }
      ms_span_list_push(&p->out->link, path);
    } else if (ms_span_is_text(flag, "-o") || ms_span_is_text(flag, "--output")) {
      if (!required_value(p, inline_value, value, &p->out->output)) {
        return usage(p, "%S requires a path argument, e.g. %S out.txt", flag, flag);
      }
    } else {
      const Selection *s = selection_named(flag);
      const int status = s != NULL ? selection_option(p, s, inline_value, value) : other_argument(p, arg);
      if (status != 0) return status;
    }
  }
  return 0;
}

/* ---- target normalization, workspace expansion, validation ---- */

static bool manifest_exists(void) { return ms_path_kind(ms_span_of_text("ms.toml")) == MS_PATH_FILE; }

static int normalize_arguments(MsArena *arena, const char *command, int argc, char **argv, MsSpanList *out) {
  if (argc == 0 || argv[0][0] == '-' || ms_span_is_text(ms_span_of_text(argv[0]), "--")) {
    size_t first = SIZE_MAX;
    for (int i = 0; i < argc && first == SIZE_MAX; i++) {
      const MsSpan arg = ms_span_of_text(argv[i]);
      if (ms_span_is_text(arg, "--")) break;
      if (arg.len > 0 && arg.ptr[0] == '-') i += ms_invocation_skips_value(arg) ? 1 : 0;
      else first = (size_t)i;
    }
    if (first != SIZE_MAX) ms_span_list_push(out, ms_span_of_text(argv[first]));
    else if (manifest_exists()) ms_span_list_push(out, ms_span_of_text("ms.toml"));
    for (int i = 0; i < argc; i++) {
      if ((size_t)i != first) ms_span_list_push(out, ms_span_of_text(argv[i]));
    }
  } else {
    for (int i = 0; i < argc; i++) ms_span_list_push(out, ms_span_of_text(argv[i]));
  }
  const MsSpan name = ms_span_of_text(command);
  if (out->len == 0) {
    const MsSpan shown = ms_command_shown(name);
    (void)fprintf(stderr, "ms %.*s: missing the file argument; pass a .ms file or a project ms.toml, e.g. ms %.*s ms.toml\n\n%s",
                  (int)shown.len, (const char *)shown.ptr, (int)shown.len, (const char *)shown.ptr,
                  ms_help_page(ms_command_help_page(name)));
    return STATUS_USAGE;
  }
  MsSpan filename = out->ptr[0];
  if (filename.len == 0) {
    return ms_usage_error(arena, ms_message_format(arena, "ms %s: the file argument is empty; pass a .ms file, "
                                                          "directory, or ms.toml",
                                                   command));
  }
  if (filename.ptr[0] == '-' && !ms_span_is_text(filename, "--")) {
    const char *hint = manifest_exists() ? ""
                                         : "; with no file, ms uses ./ms.toml, which does not exist here, so pass a "
                                           ".ms file or a project ms.toml";
    return ms_usage_error(arena, ms_message_format(arena, "unknown option %S for ms %S; run 'ms help %S' for its options "
                                                          "(put the file first, then options%s)",
                                                   filename, name, name, hint));
  }
  return resolve_directory_target(arena, name, filename, &out->ptr[0]);
}

static int expand_workspaces(MsArena *arena, MsInvocation *invocation) {
  MsSpanList targets = {0};
  bool expanded = false;
  for (size_t i = 0; i < invocation->targets.len; i++) {
    MsSpanList members = {0};
    MsProjectError error = {0};
    bool root = false;
    if (!ms_project_workspace_members(arena, invocation->targets.ptr[i], &members, &root, &error)) {
      const MsSpan msg = ms_project_error_text(arena, &error);
      (void)fprintf(stderr, "ms %.*s: %.*s\n", (int)invocation->command.len, (const char *)invocation->command.ptr,
                    (int)msg.len, (const char *)msg.ptr);
      ms_span_list_free(&members);
      ms_span_list_free(&targets);
      return STATUS_FAILED;
    }
    if (root && !ms_span_is_text(invocation->command, "test")) {
      const MsSpan first = members.len > 0 ? members.ptr[0] : ms_span_of_text("app/ms.toml");
      ms_span_list_free(&targets);
      ms_span_list_free(&members);
      return ms_usage_error(arena, ms_message_format(arena, "ms %S: %S is a workspace root; name one member's ms.toml "
                                                            "instead, such as %S",
                                                     invocation->command, invocation->targets.ptr[i], first));
    }
    for (size_t m = 0; root && m < members.len; m++) ms_span_list_push(&targets, members.ptr[m]);
    if (!root) ms_span_list_push(&targets, invocation->targets.ptr[i]);
    expanded = expanded || root;
    ms_span_list_free(&members);
  }
  ms_span_list_free(&invocation->targets);
  invocation->targets = targets;
  if (expanded && targets.len > 0) invocation->filename = targets.ptr[0];
  return 0;
}

static int validate(MsArena *arena, MsInvocation *inv, const Parser *p) {
  const MsSpan cmd = inv->command, shown = ms_command_shown(cmd);
  static const char *const PROGRAMS[] = {"run", "test", "bench"};
  if (inv->arguments.len > 0 && !is_one_of(cmd, PROGRAMS, MS_COUNT_OF(PROGRAMS))) {
    return ms_usage_error(arena, ms_message_format(arena, "ms %S does not run a program; remove the arguments after --",
                                                   shown, (MsSpan){0}));
  }
  static const char *const WRITERS[] = {"build", "emit"};
  if (inv->output.len > 0 && !is_one_of(cmd, WRITERS, MS_COUNT_OF(WRITERS))) {
    return ms_usage_error(arena, ms_message_format(arena, "-o and --output are valid only for ms build, not ms %S; run "
                                                          "'ms help %S' for its options",
                                                   shown, ms_command_help_page(cmd)));
  }
  const bool test = ms_span_is_text(cmd, "test"), bench = ms_span_is_text(cmd, "bench");
  if (!test && !bench) {
    if (p->selected) {
      return ms_usage_error(arena, ms_message_format(arena, "test selection options are valid only for ms test and ms "
                                                            "bench, not ms %S; run 'ms help %S' for the options this "
                                                            "command accepts",
                                                     cmd, cmd));
    }
  } else {
    if (p->misplaced.len > 0) {
      return ms_usage_error(arena, ms_message_format(arena, "%S is valid only for ms %s; run 'ms help %S' for the "
                                                            "options this command accepts",
                                                     p->misplaced, test ? "bench" : "test", cmd));
    }
    inv->test.program = inv->arguments;
    inv->arguments = (MsSpanList){0};
    if (inv->test.fuzz_ms > 0 && !inv->test.timeout_set) inv->test.timeout_ms = 0;
  }
  static const char *const EXECUTING[] = {"build", "run", "test", "bench"};
  if (!is_one_of(cmd, EXECUTING, MS_COUNT_OF(EXECUTING))) {
    const struct {
      bool set;
      const char *flag;
    } build_flags[] = {{inv->static_libc, "--static"},
                       {inv->link.len > 0, "--link"},
                       {p->build_type_name.len > 0, "--build-type"},
                       {inv->cpu.len > 0, "--cpu"}};
    for (size_t i = 0; i < MS_COUNT_OF(build_flags); i++) {
      if (build_flags[i].set) {
        return ms_usage_error(arena, ms_message_format(arena, "%s requires build, run, test, or bench, not %S; remove "
                                                              "the flag",
                                                       build_flags[i].flag, shown));
      }
    }
  }
  const MsBuildType fallback =
      ms_span_is_text(cmd, "run") || test ? MS_BUILD_DEBUG : MS_BUILD_RELEASE;
  if (!ms_build_type_parse(p->build_type_name, fallback, &inv->build_type)) {
    return ms_usage_error(arena, ms_message_format(arena, "unknown build type %S; expected Debug, Release, MinSizeRel, "
                                                          "or ReleaseFast",
                                                   ms_invocation_quote(arena, p->build_type_name), (MsSpan){0}));
  }
  if (inv->cpu.len > 0 && inv->build_type == MS_BUILD_DEBUG) {
    return ms_usage_error(arena, ms_message_format(arena, "--cpu only affects optimized LLVM builds, and Debug writes "
                                                          "Cranelift code; add --build-type Release or remove the flag",
                                                   (MsSpan){0}, (MsSpan){0}));
  }
#ifndef __linux__
  if (inv->static_libc) {
    return ms_usage_error(arena, ms_message_format(arena, "--static links static musl, which only Linux has; remove the "
                                                          "flag",
                                                   (MsSpan){0}, (MsSpan){0}));
  }
#endif
  return 0;
}

int ms_invocation_parse(MsArena *arena, const char *command, int argc, char **argv, MsInvocation *out) {
  MsSpanList args = {0};
  const int normalized = normalize_arguments(arena, command, argc, argv, &args);
  if (normalized != 0) {
    ms_span_list_free(&args);
    return normalized;
  }
  Parser p = {.arena = arena, .out = out, .command = ms_span_of_text(command), .args = args.ptr, .count = args.len};
  p.runner = ms_span_is_text(p.command, "test") ? FOR_TEST : ms_span_is_text(p.command, "bench") ? FOR_BENCH : 0;
  out->test = (MsTestOptions){.repeat = 1, .timeout_ms = MS_TEST_DEFAULT_TIMEOUT_MS, .fail_over = 3.0};
  out->command = p.command;
  out->filename = args.ptr[0];
  ms_span_list_push(&out->targets, out->filename);
  int status = parse_options(&p);
  if (status == 0) status = expand_workspaces(arena, out);
  if (status == 0) status = validate(arena, out, &p);
  ms_span_list_free(&args);
  return status;
}

void ms_invocation_free(MsInvocation *invocation) {
  ms_span_list_free(&invocation->targets);
  ms_span_list_free(&invocation->link);
  ms_span_list_free(&invocation->arguments);
  ms_span_list_free(&invocation->test.names);
  ms_span_list_free(&invocation->test.program);
}

MsSpan ms_command_shown(MsSpan command) {
  return ms_span_is_text(command, "emit") ? ms_span_of_text("build --emit") : command;
}

MsSpan ms_command_help_page(MsSpan command) {
  return ms_span_is_text(command, "emit") ? ms_span_of_text("build") : command;
}
