/* runtime/std/err_text.c: the failure text of a native that returns `T!` (abi/err_text.h). */
#include "abi/err_text.h"

#include <string.h>

#include "base/alloc.h"

void ms_err_set_span(MsErr *err, MsSpan span) {
  if (err == NULL) return;
  *err = (MsErr){0};
  if (span.len > 0) {
    err->text = ms_alloc(span.len);
    memcpy(err->text, span.ptr, span.len);
    err->len = span.len;
  }
}
void ms_err_set(MsErr *err, MsString text) {
  if (err == NULL) {
    ms_string_release(&text);
    return;
  }
  *err = (MsErr){0};
  if ((text.tagged >> MS_STRING_TAG_SHIFT) == 0) {
    const size_t len = ms_string_length(&text);
    if (len > 0) {
      err->text = text.owned;
      err->len = len;
      return;
    }
    ms_string_release(&text);
    return;
  }
  ms_err_set_span(err, ms_string_span(&text));
  ms_string_release(&text);
}
void ms_err_release(MsErr *err) {
  if (err == NULL) return;
  ms_free(err->text);
  *err = (MsErr){0};
}
void ms_err_take(MsErr *err, MsBytes *out) {
  if (err == NULL) {
    *out = (MsBytes){0};
    return;
  }
  if (err->len > 0)
    *out = (MsBytes){.ptr = err->text, .len = err->len, .cap = err->len};
  else
    *out = (MsBytes){0};
  *err = (MsErr){0};
}

/* tools/ms1 still reads the text through a string slot: a `MsErr` with the allocation first and the length second is
 * an owned string whose bytes are not known to be ASCII, so the two stay the same size. */
_Static_assert(sizeof(MsErr) == sizeof(MsString), "MsErr fills the slot a string used to");
