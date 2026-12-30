/* cli/invocation.h: the arguments of `ms build`, `ms run` and `ms test`, read and validated. Every text lives in the arena. */
#ifndef MS_CLI_INVOCATION_H
#define MS_CLI_INVOCATION_H

#include "base/arena.h"
#include "base/intern.h"
#include "driver/pipeline.h"

/* "Debug", "Release", "MinSizeRel" or "ReleaseFast". */
const char *ms_build_type_name(MsBuildType type);

/* The level `name` spells, ignoring case; an empty name is `fallback`. False for any other name. */
MS_NODISCARD bool ms_build_type_parse(MsSpan name, MsBuildType fallback, MsBuildType *out);

/* The selection options of `ms test` and `ms bench`. */
enum { MS_TEST_DEFAULT_TIMEOUT_MS = 60000 };

typedef struct MsTestOptions {
  MsSpanList names;      /* --test: exact identities */
  MsSpan matching, exclude, filter;
  bool list, fail_fast, verbose; /* verbose: print RUN and PASS lines */
  size_t repeat;         /* at least 1 */
  bool shuffled;
  int64_t shuffle_seed;
  int64_t timeout_ms;    /* 0 disables */
  bool timeout_set;
  int64_t runs, seed, fuzz_ms; /* 0 when unset (a seed of 0 is set when `has_seed`) */
  bool has_seed;
  int64_t bench_time_ms, bench_samples, bench_iterations; /* `ms bench`; 0 when unset */
  MsSpan baseline;
  bool ops, profile, has_fail_over;
  double fail_over;      /* percent a work counter may rise over the baseline (3 unless set) */
  MsSpanList program;    /* the program's own arguments */
} MsTestOptions;

typedef struct MsInvocation {
  MsSpan command;
  MsSpan filename;     /* the input, a directory already replaced by its ms.toml */
  MsSpanList targets;  /* `ms test` inputs; the first is `filename` */
  MsSpan output;       /* -o; empty for the default */
  MsSpanList link;     /* --link: extra objects and static libraries */
  MsSpanList arguments; /* for the program (`ms run`); `ms test` and `ms bench` keep theirs in `test.program` */
  MsTestOptions test;
  MsBuildType build_type;
  MsSpan cpu;          /* --cpu: the target CPU name, or `native`; empty for the portable baseline */
  bool json, static_libc;
} MsInvocation;

/* Reads `argv` (the arguments after the command name) for `command`: a command that takes a source input. Returns 0, or the exit
 * status after printing the problem. The lists are freed with `ms_invocation_free`. */
int ms_invocation_parse(MsArena *arena, const char *command, int argc, char **argv, MsInvocation *out);

void ms_invocation_free(MsInvocation *invocation);

/* Whether a flag is followed by a value that is not an input: the options above plus `--limit`, which only
 * `ms search` parses. */
bool ms_invocation_skips_value(MsSpan flag);

/* How the user spells an internal command: `emit` is `build --emit`. Messages say "ms <shown>"; the help page is the one
 * that documents it. */
MsSpan ms_command_shown(MsSpan command);
MsSpan ms_command_help_page(MsSpan command);

/* Prints `message` and returns the usage status 2. */
int ms_usage_error(MsArena *arena, MsSpan message);

/* Reads a decimal integer. */
MS_NODISCARD bool ms_invocation_parse_int(MsSpan text, int64_t *out);

/* `text` in double quotes with `"` and `\` escaped. */
MsSpan ms_invocation_quote(MsArena *arena, MsSpan text);

#endif
