/* runtime/std/err_text.c: the failure text of a native that returns `T!` (abi/err_text.h). */
#include "abi/err_text.h"

#include <string.h>

#include "base/alloc.h"
#include "base/bytes.h"

void ms_err_set(MsErr *err, MsString text) {
  const MsSpan span = ms_string_span(&text);
  *err = (MsErr){0};
  if (span.len > 0) {
    err->text = ms_alloc(span.len);
    memcpy(err->text, span.ptr, span.len);
    err->len = span.len;
  }
  ms_string_release(&text);
}
void ms_err_release(MsErr *err) {
  ms_free(err->text);
  *err = (MsErr){0};
}
uint64_t ms_err_len(const MsErr *err) { return err->len; }
void ms_err_take(MsErr *err, uint8_t *dst) {
  if (err->len > 0) memcpy(dst, err->text, err->len);
  ms_free(err->text);
  *err = (MsErr){0};
}

/* tools/ms1 still reads the text through a string slot: a `MsErr` with the allocation first and the length second is
 * an owned string whose bytes are not known to be ASCII, so the two stay the same size. */
_Static_assert(sizeof(MsErr) == sizeof(MsString), "MsErr fills the slot a string used to");

extern const uint8_t ms_html_entities[];
extern const size_t ms_html_entities_size;
extern const uint8_t ms_ucd_props[];
extern const size_t ms_ucd_props_size;

void msrt_html_entities_bytes(MsList *out) {
  *out = ms_bytes_view(ms_span_of(ms_html_entities, ms_html_entities_size));
}
void msrt_ucd_props_bytes(MsList *out) { *out = ms_bytes_view(ms_span_of(ms_ucd_props, ms_ucd_props_size)); }
