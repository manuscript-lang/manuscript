/* tooling/diag_json.h: stable diagnostic codes (MS1000, MS3000.1, ...) and the JSON text of diagnostics, byte for byte stable:
 * two-space indent, members in the order code, subcode, phase, message, position, end, fix. */
#ifndef MS_TOOLING_DIAG_JSON_H
#define MS_TOOLING_DIAG_JSON_H

#include "base/strbuild.h"
#include "compiler/syntax/pos.h"

/* The family code ("MS3000") of a diagnostic of `phase` ("parse", "resolution", "type", "lowering", ...), written
 * to `out` and returned: the code its report site set, else the phase's default. */
enum { MS_CODE_TEXT = 8 };
const char *ms_code_family(const char *phase, const MsDiag *diag, char out[MS_CODE_TEXT]);

/* A JSON string it: `<`, `>`, `&`, U+2028 and U+2029 escaped as \u00XX. */
void ms_json_string(MsStrBuild *out, MsSpan text);

/* `{file, line, column, offset}` as an object whose members sit `depth` levels deep. */
void ms_json_position(MsStrBuild *out, MsSpan file, MsPos pos, size_t depth);

/* A diagnostic object of `phase` in `file` with its braces at four spaces of indent (the entry of the
 * top-level `diagnostics` array). `code` is the family code and `subcode` the
 * full code when the report site set a sub-code. */
void ms_json_diag(MsStrBuild *out, MsSpan file, const char *phase, const MsDiag *diag);

/* A lint finding of rule `code` with `severity` ("warning" or "error"), laid out as ms_json_diag lays out a
 * diagnostic: no phase, the severity after the code. */
void ms_json_lint(MsStrBuild *out, MsSpan file, const char *code, const char *severity, const MsDiag *diag);

#endif
