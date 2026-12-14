/* cli/check_fix.h: `ms check` input selection and `--fix` edit application. */
#ifndef MS_CLI_CHECK_FIX_H
#define MS_CLI_CHECK_FIX_H

#include "base/arena.h"
#include "base/intern.h"
#include "base/list.h"
#include "compiler/syntax/pos.h"

/* ---- Input selection ---- */

typedef struct CheckInput {
  MsSpan path;    /* what the loader opens */
  MsSpan display; /* what diagnostics call it */
} CheckInput;

MS_LIST_DEFINE(CheckInputList, check_input_list, CheckInput)

typedef struct CheckProblem {
  MsSpan display;
  MsSpan message;
} CheckProblem;

MS_LIST_DEFINE(CheckProblemList, check_problem_list, CheckProblem)

typedef struct CheckSelection {
  CheckInputList inputs; /* ordered by display */
  CheckProblemList problems;
  bool collection; /* diagnostics carry paths relative to the working directory */
} CheckSelection;

void check_select_inputs(MsArena *arena, const MsSpan *targets, size_t count, CheckSelection *out);
void check_selection_free(CheckSelection *selection);

/* ---- `--fix` edit application ---- */

typedef struct CheckFix {
  MsSpan path; /* the file the edit is in, as the file system names it */
  uint32_t start, end;
  MsSpan replacement;
} CheckFix;

MS_LIST_DEFINE(CheckFixList, check_fix_list, CheckFix)

typedef struct CheckFixProblem {
  MsSpan path;
  MsSpan message;
} CheckFixProblem;

MS_LIST_DEFINE(CheckFixProblemList, check_fix_problem_list, CheckFixProblem)

typedef struct CheckFixSeen {
  uint64_t hash;
  MsSpan path;
} CheckFixSeen;

MS_LIST_DEFINE(CheckFixSeenList, check_fix_seen_list, CheckFixSeen)

typedef struct CheckFixRun {
  size_t fixes;
  CheckFixProblemList problems; /* files that are not tried again in this run */
  MsSpanList edited;            /* distinct files edited */
  CheckFixSeenList seen;        /* every text a file has had, so two fixes undoing each other stop */
} CheckFixRun;

size_t check_apply_fixes(MsArena *arena, CheckFixRun *run, CheckFixList *fixes);
void check_fix_run_free(CheckFixRun *run);

#endif
