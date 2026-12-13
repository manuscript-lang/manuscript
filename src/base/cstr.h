/* Base: the only place that touches C strings.
 *
 * OS strings (argv, environment) enter the program as NUL-terminated pointers. This
 * header is the one wrapper around them; no other file calls the libc string functions.
 * It stays minimal until `base/value` lands and takes over (plan sections 6.2 and 7.1).
 * All pointers are borrowed from the caller. */
#ifndef MS_BASE_CSTR_H
#define MS_BASE_CSTR_H

#include <stdbool.h>

#include "base/alloc.h"
#include "base/safe.h"

/* True when both NUL-terminated strings hold the same bytes. */
bool ms_cstr_equal(const char *left, const char *right);
/* A NUL-terminated copy of `text`, owned by the caller (`ms_free`). */
char *ms_cstr_from_span(MsSpan text);

/* Stack-backed NUL-terminated copy of a span; spills to the heap only above 255 bytes. */
typedef struct MsStackCStr {
  char *ptr;
  char inline_buf[256];
} MsStackCStr;

static inline const char *ms_stack_cstr_init(MsStackCStr *buf, MsSpan text) {
  if (text.len < sizeof buf->inline_buf) {
    if (text.len > 0) __builtin_memcpy(buf->inline_buf, text.ptr, text.len);
    buf->inline_buf[text.len] = '\0';
    buf->ptr = buf->inline_buf;
    return buf->ptr;
  }
  buf->ptr = ms_cstr_from_span(text);
  return buf->ptr;
}

static inline void ms_stack_cstr_free(MsStackCStr *buf) {
  if (buf->ptr != NULL && buf->ptr != buf->inline_buf) ms_free(buf->ptr);
  buf->ptr = NULL;
}

#endif
