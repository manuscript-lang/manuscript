/* syntax/diag.h: stable diagnostic codes (MS1000, MS3000.1, ...). */
#ifndef MS_SYNTAX_DIAG_H
#define MS_SYNTAX_DIAG_H

#include "compiler/syntax/pos.h"

/* The rule family for a diagnostic of `phase` ("parse", "resolution", "type", "lowering", ...). */
const char *ms_code_for(const char *phase, MsSpan message);

#endif
