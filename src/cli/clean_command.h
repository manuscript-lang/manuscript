/* cli/clean_command.h: `ms clean [path] [--user]` and shared cache-root resolution. */
#ifndef MS_CLI_CLEAN_COMMAND_H
#define MS_CLI_CLEAN_COMMAND_H

#include "base/strbuild.h"

/* Resolves the cache root for `target_path` (workspace root `.ms-cache`, else project `.ms-cache`,
 * else standalone user cache dir) and appends it to `out`. */
void ms_cli_cache_root(MsSpan target_path, MsStrBuild *out);

int ms_clean_command(int argc, char **argv);

#endif
