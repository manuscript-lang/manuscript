/* compiler/check/effects_directives.h: effect directives in comments.
 *
 * `// ms: effect NAME` declares an effect a function performs; `// ms: allow_effect PATTERN` permits effects
 * a function (or, in a file's header comment, every function of the file) may reach. `// ms: words NUMBER TEXT`
 * in a file header words a runtime status for the externs that file declares. A pattern is `*`, a
 * prefix `a.b.*`, a last segment `*.write`, or an exact name.
 *
 * Ownership: directive texts are views into the source they were read from; the lists are owned by the
 * Directives value (ms_directives_free). */
#ifndef MS_COMPILER_CHECK_EFFECTS_DIRECTIVES_H
#define MS_COMPILER_CHECK_EFFECTS_DIRECTIVES_H

#include "base/intern.h"
#include "compiler/syntax/pos.h"

typedef struct MsDirectiveBad {
  MsPos pos;
  MsSpan text;
} MsDirectiveBad;

MS_LIST_DEFINE(MsDirectiveBadList, ms_directive_bad_list, MsDirectiveBad)

typedef struct MsDirectives {
  MsSpanList declared;      /* `effect NAME` lines */
  MsSpanList allow;         /* `allow_effect PATTERN` lines */
  MsSpanList words;         /* `words NUMBER TEXT` lines: how this file words a runtime status */
  MsDirectiveBadList bad;   /* malformed or unknown `// ms:` lines */
  bool has_allow;           /* at least one allow line: an absent scope is distinct from an empty one */
} MsDirectives;

void ms_directives_free(MsDirectives *directives);

/* The directives of the file header: `//` lines at the top of the file ended by a blank line. A comment block
 * that runs straight into code belongs to that declaration, not to the file. */
MsDirectives ms_directives_header(MsSpan source);

/* The byte offset where each line of `source` starts, `*count` of them: built once per file, so finding a
 * declaration's line costs nothing per declaration. */
uint32_t *ms_line_starts(MsArena *arena, MsSpan source, uint32_t *count);

/* The directives in the `//` lines directly above the 1-based `line`, up to a blank or code line; `line_starts` is
 * `ms_line_starts` of `source`. */
MsDirectives ms_directives_above(MsSpan source, const uint32_t *line_starts, uint32_t line_count, uint32_t line);

/* Whether `effect` matches `pattern`. */
bool ms_effect_matches(MsSpan pattern, MsSpan effect);

#endif
