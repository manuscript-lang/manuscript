/* The MIR optimiser: the passes that rewrite a module before it is emitted, and the pipeline that orders them. */
#ifndef MS_COMPILER_OPT_OPT_H
#define MS_COMPILER_OPT_OPT_H

#include "base/strbuild.h"
#include "compiler/mir/mir.h"

/* Optimises `module` in place with the one pipeline every build type runs. With `verify`, the module is verified
 * once at the end; `compact` inlines only callees of at most 15 instructions, not 60 (Debug); when that fails, `error` receives what is wrong and the call returns false. */
/* Appends the inputs of mir_optimize other than the module (switches read from the environment), for a cache key. */
void mir_optimize_prepare_env(void);
void mir_optimize_config(MsStrBuild *out);
bool mir_optimize(MirModule *module, bool compact, bool verify, MsStrBuild *error);

#endif
