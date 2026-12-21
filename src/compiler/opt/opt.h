/* The MIR optimiser: the passes that rewrite a module before it is emitted, and the pipeline that orders them. */
#ifndef MS_COMPILER_OPT_OPT_H
#define MS_COMPILER_OPT_OPT_H

#include "base/strbuild.h"
#include "compiler/mir/mir.h"

/* Optimises `module` in place with the one pipeline every build type runs; `module->inline_leaves` adds leaf inlining
 * for a back end that inlines nothing. With `verify`, the module is verified
 * once at the end; when that fails, `error` receives what is wrong and the call returns false. */
/* Appends the inputs of mir_optimize other than the module (switches read from the environment), for a cache key. */
void mir_optimize_prepare_env(void);
void mir_optimize_config(MsStrBuild *out);
bool mir_optimize(MirModule *module, bool verify, MsStrBuild *error);
/* Runs only intra-function simplification and copy elimination, preserving all functions and call boundaries. */
bool mir_optimize_local(MirModule *module, bool verify, MsStrBuild *error);

#endif
