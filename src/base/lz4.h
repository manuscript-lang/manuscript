/* base/lz4.h: self-contained, bounds-checked LZ4 block framing (`MSZ1`) for compact cache storage. */
#ifndef MS_BASE_LZ4_H
#define MS_BASE_LZ4_H

#include <stdbool.h>

#include "base/safe.h"
#include "base/strbuild.h"
#include "base/string.h"

/* Appends a framed `MSZ1` block encoding `src` to `out` (falls back to raw when compression does not shrink). */
void ms_lz4_compress(MsSpan src, MsStrBuild *out);

/* Decodes a framed `MSZ1` block from `src` and appends the uncompressed bytes to `out`.
 * Strictly bounds-checked: returns false (leaving `out` unchanged) on any corrupt, truncated, or malformed input. */
MS_NODISCARD bool ms_lz4_decompress(MsSpan src, MsStrBuild *out);

/* True when `src` begins with the `MSZ1` frame magic. */
bool ms_lz4_is_framed(MsSpan src);

#endif
