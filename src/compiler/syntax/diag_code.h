/* compiler/syntax/diag_code.h: the stable codes of diagnostics (MS3000.1, ...). The report site names the code, so
 * rewording a message never changes it. A code belongs to one phase, given by its first digit: 1 parse, 2 resolution,
 * 3 type, 4 lowering. A code with a dot is a sub-code of the family before the dot. */
#ifndef MS_SYNTAX_DIAG_CODE_H
#define MS_SYNTAX_DIAG_CODE_H

#include <stdint.h>

/* X(name, text, family) in the order of the text. MS_CODE_NONE (0) is a diagnostic whose site did not choose: the code of its
 * phase's catch-all family. */
#define MS_DIAG_CODES(X)                                                                                                \
  X(MS_CODE_PARSE, "MS1000", "MS1000")                                                                                            \
  X(MS_CODE_LEXICAL, "MS1001", "MS1001")                                                                                          \
  X(MS_CODE_INDENT, "MS1002", "MS1002")                                                                                           \
  X(MS_CODE_NAME, "MS2001", "MS2001")                                                                                             \
  X(MS_CODE_UNKNOWN_BINDING, "MS2001.1", "MS2001")                                                                                \
  X(MS_CODE_UNKNOWN_TYPE, "MS2001.2", "MS2001")                                                                                   \
  X(MS_CODE_UNKNOWN_MEMBER, "MS2001.3", "MS2001")                                                                                 \
  X(MS_CODE_UNKNOWN_CASE, "MS2001.4", "MS2001")                                                                                   \
  X(MS_CODE_PRELUDE_NAME, "MS2001.5", "MS2001")                                                                                   \
  X(MS_CODE_FIXTURE_ONLY, "MS2001.6", "MS2001")                                                                                   \
  X(MS_CODE_MODULE, "MS2002", "MS2002")                                                                                           \
  X(MS_CODE_UNKNOWN_STD_MODULE, "MS2002.1", "MS2002")                                                                             \
  X(MS_CODE_PRELUDE_IMPORT, "MS2003", "MS2003")                                                                                   \
  X(MS_CODE_TYPE, "MS3000", "MS3000")                                                                                             \
  X(MS_CODE_UNUSED, "MS3000.1", "MS3000")                                                                                         \
  X(MS_CODE_MOVED_USED, "MS3000.2", "MS3000")                                                                                     \
  X(MS_CODE_SHADOWS, "MS3000.4", "MS3000")                                                                                        \
  X(MS_CODE_DISCARDS, "MS3000.5", "MS3000")                                                                                       \
  X(MS_CODE_FALLTHROUGH, "MS3000.6", "MS3000")                                                                                    \
  X(MS_CODE_DIV_ZERO, "MS3000.7", "MS3000")                                                                                       \
  X(MS_CODE_UNSATISFIED, "MS3000.8", "MS3000")                                                                                    \
  X(MS_CODE_UNCONSTRUCTIBLE, "MS3000.9", "MS3000")                                                                                \
  X(MS_CODE_CANNOT_MOVE, "MS3000.11", "MS3000")                                                                                   \
  X(MS_CODE_TYPE_FIELD, "MS3000.12", "MS3000")                                                                                    \
  X(MS_CODE_PARAMETER, "MS3000.18", "MS3000")                                                                                     \
  X(MS_CODE_RECEIVER_UNCHANGED, "MS3000.19", "MS3000")                                                                            \
  X(MS_CODE_TYPE_ARGUMENTS, "MS3000.20", "MS3000")                                                                                \
  X(MS_CODE_MISMATCH, "MS3001", "MS3001")                                                                                         \
  X(MS_CODE_EXPECTED, "MS3001.1", "MS3001")                                                                                       \
  X(MS_CODE_DUPLICATE_ARGUMENT, "MS3002", "MS3002")                                                                               \
  X(MS_CODE_MISSING_ARGUMENT, "MS3003", "MS3003")                                                                                 \
  X(MS_CODE_UNKNOWN_ARGUMENT, "MS3004", "MS3004")                                                                                 \
  X(MS_CODE_OVERLAP, "MS3010", "MS3010")                                                                                          \
  X(MS_CODE_OVERLAPPING_IMPL, "MS3010.1", "MS3010")                                                                               \
  X(MS_CODE_NOMINAL, "MS3012", "MS3012")                                                                                          \
  X(MS_CODE_NOMINAL_RECEIVER, "MS3012.1", "MS3012")                                                                               \
  X(MS_CODE_HASHABLE, "MS3021", "MS3021")                                                                                         \
  X(MS_CODE_CAPTURED, "MS3030", "MS3030")                                                                                         \
  X(MS_CODE_RECURSIVE, "MS3040", "MS3040")                                                                                        \
  X(MS_CODE_EXHAUSTIVE, "MS3050", "MS3050")                                                                                       \
  X(MS_CODE_NONEXHAUSTIVE, "MS3050.1", "MS3050")                                                                                  \
  X(MS_CODE_IMMUTABLE, "MS3060", "MS3060")                                                                                        \
  X(MS_CODE_IMMUTABLE_BINDING, "MS3060.2", "MS3060")                                                                              \
  X(MS_CODE_LITERAL, "MS3070", "MS3070")                                                                                          \
  X(MS_CODE_INFER, "MS3080", "MS3080")                                                                                            \
  X(MS_CODE_CANNOT_INFER, "MS3080.1", "MS3080")                                                                                   \
  X(MS_CODE_LOWERING, "MS4000", "MS4000")

typedef enum MsDiagCode {
  MS_CODE_NONE = 0,
#define X(name, text, family) name,
  MS_DIAG_CODES(X)
#undef X
  MS_CODE_COUNT
} MsDiagCode;

/* The family of `code` ("MS3000" for MS3000.1) and its full text ("MS3000.1", the family for a family code). Both
 * are NULL for MS_CODE_NONE. */
static inline const char *ms_diag_code_family(MsDiagCode code) {
  static const char *const families[] = {NULL,
#define X(name, text, family) family,
                                         MS_DIAG_CODES(X)
#undef X
  };
  return families[code];
}

static inline const char *ms_diag_code_text(MsDiagCode code) {
  static const char *const texts[] = {NULL,
#define X(name, text, family) text,
                                      MS_DIAG_CODES(X)
#undef X
  };
  return texts[code];
}

#endif
