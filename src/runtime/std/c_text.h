/* Plain C ABI text results: C copies bytes into a caller buffer, Manuscript builds the String. */
#ifndef MS_RUNTIME_STD_C_TEXT_H
#define MS_RUNTIME_STD_C_TEXT_H

#include <stdint.h>

#include "base/string.h"

/* Plain C ABI copy-out: writes the bytes to `buf` when they fit in `cap` and always returns their length. */
static inline uint64_t ms_string_copy_out(const MsString *string, uint8_t *buf, uint64_t cap) {
  const MsSpan span = ms_string_span(string);
  if (span.len <= cap) __builtin_memcpy(buf, span.ptr, span.len);
  return span.len;
}

#endif
