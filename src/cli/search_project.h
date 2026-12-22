/* cli/search_project.h: the project half of `ms search`: the declarations of the project in the working
 * directory whose names match, with their type, documentation, effects and uses. */
#ifndef MS_CLI_SEARCH_PROJECT_H
#define MS_CLI_SEARCH_PROJECT_H

#include "base/arena.h"
#include "base/safe.h"
#include "tooling/avec.h"

typedef struct MsSymbolMatch {
  MsSpan name, kind, definition, type, doc, effects;
  MsSpans uses; /* `file:line:column` of each use, the definition left out; only a project match has them */
  size_t rank;
  int64_t score;
  size_t candidate_index;
  bool project;
  bool is_member;
} MsSymbolMatch;

MS_AVEC(MsSymbolMatches, ms_symbol_matches, MsSymbolMatch)

typedef struct MsProjectScan {
  MsSpan cwd;
  void *candidates;
  size_t count;
} MsProjectScan;

/* How well `name` fits `query`: 0 exact, 1 prefix/all-words, 2 substring, 3 ordered subsequence, 4 near miss; -1 for no match. */
int ms_symbol_name_rank(MsArena *arena, MsSpan name, MsSpan query);

/* Phase 1: fast parallel syntactic scan of project declarations. Returns up to `limit` lightweight matches (rank/name/kind)
 * and sets `*total` to every match found. Does not typecheck or load the standard library. */
MsSymbolMatches ms_search_project_scan(MsArena *arena, MsSpan query, size_t limit, MsProjectScan *scan, size_t *total);

/* Phase 2: fills definition, type, doc, effects, and uses for only the `project == true` entries in `matches[0..count)`. */
void ms_search_project_describe(MsArena *arena, const MsProjectScan *scan, MsSymbolMatch *matches, size_t count);

#endif
