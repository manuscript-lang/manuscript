/* base/progress.h: transient build progress on stderr for interactive terminals (and MS_PROGRESS=1). */
#ifndef MS_BASE_PROGRESS_H
#define MS_BASE_PROGRESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Starts a build progress session. Enabled by default when stderr is an interactive TTY, `json` is false,
 * `MS_BUILD_TIMES` is unset, and `TERM` is not `dumb`. Override with `MS_PROGRESS=1` (always on) or `MS_PROGRESS=0`. */
void ms_progress_begin(bool json);

/* Updates the active phase label (e.g. "Checking", "Lowering", "Optimizing", "Linking"). Thread-safe. */
void ms_progress_phase(const char *label);

/* Updates a counted phase (e.g. "Compiling", "units", done=12, total=32, cached=4). Thread-safe. */
void ms_progress_items(const char *label, const char *noun, uint32_t done, uint32_t total, uint32_t cached);

/* Convenience wrapper for CGU compilation units. */
void ms_progress_units(const char *label, uint32_t done, uint32_t total, uint32_t cached);

/* Clears any transient progress line on stderr and ends the session. Safe to call when inactive. */
void ms_progress_end(void);

/* Formats a progress status message into `buf` (NUL-terminated). Exposed for unit tests. */
size_t ms_progress_format_items(char *buf, size_t cap, const char *label, const char *noun, uint32_t done,
                                uint32_t total, uint32_t cached);
size_t ms_progress_format(char *buf, size_t cap, const char *label, uint32_t done, uint32_t total, uint32_t cached);

#endif
