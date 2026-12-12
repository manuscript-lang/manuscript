/* Owns invocation.h: the option loop. The rules that combine options are in invocation_rules.c. */
#include "cli/invocation.h"

#include <stdio.h>

#include "base/dir.h"
#include "base/message.h"
#include "base/path.h"
#include "compiler/project/project.h"
#include "base/duration.h"
#include "base/float_parse.h"
#include "cli/invocation_rules.h"

enum { STATUS_FAILED = 1, STATUS_USAGE = 2 };

typedef struct Parser {
  MsArena *arena;
  MsInvocation *out;
  MsSpan command;
  const MsSpan *args;
  size_t count;
  size_t at;
  uint8_t runner; /* FOR_TEST, FOR_BENCH, or 0 for a command that takes no selection options */
  MsRawOptions raw;
} Parser;

int ms_usage_error(MsArena *arena, MsSpan message) {
  (void)fwrite(message.ptr, 1, message.len, stderr);
  (void)fputc('\n', stderr);
  (void)arena;
  return STATUS_USAGE;
}

typedef enum Kind { K_FLAG, K_TEXT, K_NAME, K_COUNT, K_POSITIVE, K_SEED, K_DURATION, K_PERCENT } Kind;
enum { FOR_TEST = 1, FOR_BENCH = 2, FOR_BOTH = 3, NANOS_PER_MS = 1000000 };

/* One selection option of `ms test` and `ms bench`: where its value goes in MsTestOptions and what it must be. */
typedef struct Selection {
  const char *name;
  Kind kind;
  uint8_t commands;
  size_t at;           /* offset of the value */
  size_t set;          /* offset of the bool the option sets beside its value, or 0 */
  int64_t least;       /* K_DURATION: the smallest value, in nanoseconds */
  const char *invalid; /* K_DURATION: the message for a bad value, which it quotes */
  const char *example; /* shown when the value is missing; NULL points at the help page */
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
};
#undef AT

static const Selection *selection_named(MsSpan flag) {
  for (size_t i = 0; i < sizeof SELECTIONS / sizeof SELECTIONS[0]; i++) {
    if (ms_span_is_text(flag, SELECTIONS[i].name)) {
      return &SELECTIONS[i];
    }
  }
  return NULL;
}

/* Whether `flag` is an option that consumes the next argument as its value. */
static bool ms_invocation_takes_value(MsSpan flag) {
  const Selection *selection = selection_named(flag);
  return selection != NULL ? selection->kind != K_FLAG
                           : ms_span_is_text(flag, "-o") || ms_span_is_text(flag, "--output") ||
                                 ms_span_is_text(flag, "--build-type") || ms_span_is_text(flag, "--link") ||
                                 ms_span_is_text(flag, "--cpu");
}

bool ms_invocation_skips_value(MsSpan flag) {
  return ms_invocation_takes_value(flag) || ms_span_is_text(flag, "--limit");
}

/* `--name=value` for a long option that takes a value; any other token stays whole. */
static bool split_inline(MsSpan arg, MsSpan *flag, MsSpan *value) {
  *flag = arg;
  *value = (MsSpan){0};
  if (arg.len < 2 || arg.ptr[0] != '-' || arg.ptr[1] != '-') {
    return false;
  }
  for (size_t i = 0; i < arg.len; i++) {
    if (arg.ptr[i] == '=') {
      const MsSpan name = ms_span_of(arg.ptr, i);
      if (!ms_invocation_takes_value(name)) {
        return false;
      }
      *flag = name;
      *value = ms_span_of(arg.ptr + i + 1, arg.len - i - 1);
      return true;
    }
  }
  return false;
}

/* The value of an option: inline, or the next argument. Empty is refused. */
static bool required_value(Parser *p, bool inline_value, MsSpan inline_text, MsSpan *value) {
  if (inline_value) {
    *value = inline_text;
  } else if (p->at + 1 < p->count) {
    p->at++;
    *value = p->args[p->at];
  } else {
    return false;
  }
  return value->len > 0;
}

static int usage(Parser *p, const char *format, MsSpan a, MsSpan b) {
  return ms_usage_error(p->arena, ms_message_format(p->arena, format, a, b));
}

/* Reads the value of a selection option into its field of the test options. */
static int selection_option(Parser *p, const Selection *s, bool inline_value, MsSpan inline_text) {
  MsTestOptions *test = &p->out->test;
  uint8_t *fields = (uint8_t *)test;
  const MsSpan flag = ms_span_of_text(s->name);
  MsSpan value = {0};
  p->raw.selected = true;
  if (p->raw.misplaced.len == 0 && (s->commands & p->runner) == 0) {
    p->raw.misplaced = flag;
  }
  if (s->set != 0) {
    *(bool *)(fields + s->set) = true;
  }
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
    const MsSpan digits = ms_span_of(value.ptr, value.len - (value.ptr[value.len - 1] == '%' ? 1 : 0));
    if (ms_parse_float(digits, &percent) != MS_PARSE_FLOAT_OK) {
      percent = 0;
    }
    __builtin_memcpy(fields + s->at, &percent, sizeof percent);
  } else if (s->kind == K_DURATION) {
    if (!ms_duration_parse(value, &number) || number < s->least) {
      return usage(p, s->invalid, ms_invocation_quote(p->arena, value), (MsSpan){0});
    }
    number /= NANOS_PER_MS;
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

static int build_type_option(Parser *p, bool inline_value, MsSpan inline_text) {
  MsSpan value = {0};
  if (!required_value(p, inline_value, inline_text, &value)) {
    return usage(p, "--build-type requires a build type; use Debug, Release, MinSizeRel, or ReleaseFast", (MsSpan){0}, (MsSpan){0});
  }
  if (p->raw.build_type_name.len > 0) {
    return usage(p, "--build-type may only be specified once; remove the duplicate flag", (MsSpan){0}, (MsSpan){0});
  }
  p->raw.build_type_name = value;
  return 0;
}

static int path_option(Parser *p, MsSpan flag, bool inline_value, MsSpan inline_text) {
  MsSpan value = {0};
  if (!required_value(p, inline_value, inline_text, &value)) {
    return ms_usage_error(p->arena, ms_message_format(p->arena, "%S requires a path argument, e.g. %S out.txt", flag, flag));
  }
  p->out->output = value;
  return 0;
}

/* An argument that is no known option: another test input, or a usage error. */
static int other_argument(Parser *p, MsSpan arg) {
  const bool program_args = ms_span_is_text(p->command, "run") || ms_span_is_text(p->command, "test") ||
                            ms_span_is_text(p->command, "bench");
  if (arg.len == 0 || arg.ptr[0] != '-') {
    if (ms_span_is_text(p->command, "test")) {
      if (arg.len == 0) {
        return usage(p, "ms %S: an input argument is empty; pass a .ms file, directory, or ms.toml", ms_command_shown(p->command),
                     (MsSpan){0});
      }
      ms_span_list_push(&p->out->targets, arg);
      return 0;
    }
    return ms_usage_error(p->arena, ms_message_format(p->arena, "unexpected extra argument %S (ms %S takes one file; %s)", arg,
                                                      ms_command_shown(p->command),
                                                      program_args ? "arguments for the program go after --"
                                                                   : "remove the extra argument"));
  }
  return ms_usage_error(p->arena, ms_message_format(p->arena, "unknown option %S for ms %S; run 'ms help %S' for its options%s",
                                                    arg, ms_command_shown(p->command), ms_command_help_page(p->command),
                                                    program_args ? " (arguments for the program go after --)" : ""));
}

static int flag_option(Parser *p, MsSpan flag, bool inline_value, MsSpan value) {
  MsInvocation *out = p->out;
  if (ms_span_is_text(flag, "--static")) {
    out->static_libc = true;
  } else if (ms_span_is_text(flag, "--json")) {
    out->json = true;
  } else if (ms_span_is_text(flag, "--build-type")) {
    return build_type_option(p, inline_value, value);
  } else if (ms_span_is_text(flag, "--cpu")) {
    if (!required_value(p, inline_value, value, &out->cpu) || out->cpu.len == 0) {
      return usage(p, "--cpu requires a CPU name, e.g. --cpu native or --cpu haswell", (MsSpan){0}, (MsSpan){0});
    }
  } else if (ms_span_is_text(flag, "--link")) {
    MsSpan path = {0};
    if (!required_value(p, inline_value, value, &path)) {
      return usage(p, "--link requires a path argument, e.g. --link native/libgreet.a", (MsSpan){0}, (MsSpan){0});
    }
    ms_span_list_push(&out->link, path);
  } else {
    return -1;
  }
  return 0;
}

/* One argument at `p->at`. Returns 0, or a status; `*done` is set at `--`. */
static int one_option(Parser *p, bool *done) {
  MsSpan flag = {0};
  MsSpan value = {0};
  const MsSpan arg = p->args[p->at];
  const bool inline_value = split_inline(arg, &flag, &value);
  if (ms_span_is_text(flag, "--")) {
    for (size_t i = p->at + 1; i < p->count; i++) {
      ms_span_list_push(&p->out->arguments, p->args[i]);
    }
    *done = true;
    return 0;
  }
  const int flagged = flag_option(p, flag, inline_value, value);
  if (flagged >= 0) {
    return flagged;
  }
  const Selection *selection = selection_named(flag);
  if (selection != NULL) {
    return selection_option(p, selection, inline_value, value);
  }
  if (ms_span_is_text(flag, "-o") || ms_span_is_text(flag, "--output")) {
    return path_option(p, flag, inline_value, value);
  }
  return other_argument(p, arg);
}

static int parse_options(Parser *p) {
  bool done = false;
  for (p->at = 1; p->at < p->count && !done; p->at++) {
    const int status = one_option(p, &done);
    if (status != 0) {
      return status;
    }
  }
  return 0;
}

int ms_invocation_parse(MsArena *arena, const char *command, int argc, char **argv, MsInvocation *out) {
  MsSpanList args = {0};
  const int normalized = ms_invocation_arguments(arena, command, argc, argv, &args);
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
  if (status == 0) {
    status = ms_invocation_expand_workspaces(arena, out);
  }
  if (status == 0) {
    status = ms_invocation_validate(arena, out, &p.raw);
  }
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
