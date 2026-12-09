/* Owns the libc string calls (see cstr.h). */
#include "base/cstr.h"

#include <string.h>

#include "base/alloc.h"

bool ms_cstr_equal(const char *left, const char *right) { return strcmp(left, right) == 0; }
char *ms_cstr_from_span(MsSpan text) {
  char *copy = ms_alloc(text.len + 1);
  if (text.len > 0) memcpy(copy, text.ptr, text.len);
  copy[text.len] = '\0';
  return copy;
}
