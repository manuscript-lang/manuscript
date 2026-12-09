/* tooling/checked_input.h: the checked half of `ms build`, `ms run`, `ms test`, `ms check`, `ms fmt --drop-labels`,
 * and `ms lsp`: load, type-check, and ownership-check an input in one place. */
#ifndef MS_TOOLING_CHECKED_INPUT_H
#define MS_TOOLING_CHECKED_INPUT_H

#include "base/arena.h"
#include "compiler/check/program.h"
#include "compiler/project/project.h"
#include "tooling/findings.h"

typedef enum MsInputTarget {
  MS_INPUT_PROGRAM, /* an executable: it needs an entry `main` */
  MS_INPUT_TESTS,   /* the test executable: the project's test files too, and no entry */
  MS_INPUT_ANALYSIS /* a program or library read, not built: no entry needed (check, lint, inspect, diagram, review) */
} MsInputTarget;

typedef struct MsCheckedInput {
  const struct MsStdCache *std_cache; /* set before loading to reuse parsed standard modules; outlives this input */
  MsSources *sources; /* set before loading to share read, hashed and parsed files with other inputs: its names replace
                         `names`, so it must be built over the names of `std_cache` and outlive this input */
  bool all_std;   /* eagerly check every bundled standard module (`ms check --std`; ignores `std_cache`) */
  bool eager_std; /* check imported standard bodies eagerly without checking unused bundled modules */
  MsNames names; /* unused with `sources`: read `program.names` */
  MsGraph graph;
  MsCheckProgram program;
  FindingList findings; /* empty when the input compiles */
  uint32_t entry;       /* the program module that holds `main` */
  bool checked;         /* `program` is initialised */
  bool defer_cache_prune; /* set true by linking commands so mod+obj+link prune together once */
  bool mod_any_stored;    /* true when `.msmod` wrote at least one entry */
  MsStrBuild mod_keep_keys; /* packed 32-hex active `.msmod` keys when `defer_cache_prune` is set */
  int64_t load_start_ns;
} MsCheckedInput;

/* Reports an entry `main` the language cannot run; with `declared_only`, only when the entry declares one. */
void ms_require_main(MsArena *arena, const MsCheckProgram *program, uint32_t entry, bool declared_only,
                     FindingList *findings);

/* The module of `graph` that is the entry. */
uint32_t ms_entry_module(const MsCheckProgram *program, const MsGraph *graph);

/* Loads only the project graph for `filename` (step 1 of `ms_checked_input_load_with`), so `ms build` and `ms run`
 * can probe `.mslink` before running `ms_checked_input_finish_check`. */
MS_NODISCARD bool ms_checked_input_load_graph(MsArena *arena, MsCheckedInput *checked, MsSpan filename,
                                              MsInputTarget target, const MsLoadOptions *extra);

/* Runs type-checking, ownership checking, and entry validation on a graph loaded by `ms_checked_input_load_graph`. */
MS_NODISCARD bool ms_checked_input_finish_check(MsArena *arena, MsCheckedInput *checked, MsInputTarget target,
                                                const MsLoadOptions *extra);

/* Loads and checks `filename` for an executable. True when it can be lowered; false leaves the diagnostics in
 * `findings`. Texts live in `arena`; `ms_checked_input_free` releases the rest. */
MS_NODISCARD bool ms_checked_input_load(MsArena *arena, MsCheckedInput *checked, MsSpan filename, MsInputTarget target);

/* The same, with extra loader options (`project_sources`, an unsaved-contents `overlay`). */
MS_NODISCARD bool ms_checked_input_load_with(MsArena *arena, MsCheckedInput *checked, MsSpan filename, MsInputTarget target,
                                             const MsLoadOptions *extra);

/* The names of the tests of the checked program, `file::name`, in the order `lower_tests` numbers them: user modules in
 * program order, then declaration order. With `benches` the bench blocks are named instead of the tests. */
void ms_checked_input_test_names(MsArena *arena, const MsCheckedInput *checked, bool benches, MsSpanList *names);

/* The terminal report of the failure, with the count line, on stderr. Returns the status 1. */
int ms_checked_input_report(const MsCheckedInput *checked);

/* The same failure as the versioned `{format, diagnostics}` document on stdout, for `--json`. Returns the status 1. */
/* The diagnostics as the entries of a `diagnostics` array, joined by `,\n` (empty for none). */
MsSpan ms_checked_input_diagnostics_json(MsArena *arena, const MsCheckedInput *checked);

int ms_checked_input_report_json(const MsCheckedInput *checked);

/* The directory commands run the program in: the project root, else the directory of `filename`, else `.`. */
MsSpan ms_checked_input_working_directory(MsArena *arena, const MsCheckedInput *checked, MsSpan filename);

/* The absolute directory of the project, or of the file for a lone file. */
MsSpan ms_checked_input_source_root(MsArena *arena, const MsCheckedInput *checked, MsSpan input);

void ms_checked_input_free(MsCheckedInput *checked);

#endif
