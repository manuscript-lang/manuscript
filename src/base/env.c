/* Owns reading the process environment (see env.h). */
#define _POSIX_C_SOURCE 200809L /* libuv's headers need the POSIX types under -std=c17 */

#include "base/env.h"

#include <uv.h>

#include "base/alloc.h"

/* Reads through libuv, as the runtime's `env` module sets and reads: on Windows `getenv` answers from the C library's
 * copy of the environment taken at start, which a later `SetEnvironmentVariable` (what `uv_os_setenv` calls) never
 * reaches, so the compiler and the program it runs would disagree about a variable set in the process. */
bool ms_env_get(const char *name, MsString *out) {
  char stack[512];
  size_t size = sizeof stack;
  int code = uv_os_getenv(name, stack, &size);
  if (code == 0) {
    *out = ms_string_from_span(ms_span_of((const uint8_t *)stack, size));
    return true;
  }
  if (code != UV_ENOBUFS) {
    return false;
  }
  char *heap = ms_alloc(size);
  code = uv_os_getenv(name, heap, &size);
  const bool found = code == 0;
  if (found) {
    *out = ms_string_from_span(ms_span_of((const uint8_t *)heap, size));
  }
  ms_free(heap);
  return found;
}
