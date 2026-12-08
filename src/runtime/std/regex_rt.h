/* runtime/std/regex_rt.h: Host regex filter API used by CLI test selection. */
#ifndef MS_RUNTIME_STD_REGEX_RT_H
#define MS_RUNTIME_STD_REGEX_RT_H

#include <stdbool.h>
#include "base/strbuild.h"

typedef struct MsRegex MsRegex;

MsRegex *ms_re_compile(MsSpan pattern, MsStrBuild *error);
void ms_re_free(MsRegex *re);
bool ms_re_match_span(const MsRegex *re, MsSpan text);

#endif
