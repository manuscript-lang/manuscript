/* driver/cache_root.h: where the build cache lives for a path. */
#ifndef MS_DRIVER_CACHE_ROOT_H
#define MS_DRIVER_CACHE_ROOT_H

#include "base/strbuild.h"

/* Resolves the cache root for `target_path` (workspace root `.ms-cache`, else project `.ms-cache`,
 * else standalone user cache dir) and appends it to `out`. */
void ms_cli_cache_root(MsSpan target_path, MsStrBuild *out);

#endif
