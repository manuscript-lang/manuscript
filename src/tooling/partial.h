/* tooling/partial.h: the recovering parser editors and `ms check` use on a source the strict parser rejects. */
#ifndef MS_TOOLING_PARTIAL_H
#define MS_TOOLING_PARTIAL_H

#include "compiler/syntax/parse.h"

/* Parses `source` declaration by declaration: `module` keeps what parses, `*diags` lists each problem. True when the
 * whole source parses. An MsParsePartialFn. */
bool ms_parse_partial(MsArena *arena, MsNames *names, MsSpan source, MsModule *module, MsDiag **diags,
                      size_t *ndiags);

#endif
