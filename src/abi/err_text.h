/* abi/err_text.h: the failure text of a native that returns `T!`. The native fills one of these through its last
 * out parameter; the text is plain malloc'd bytes, never a Manuscript string. Manuscript reads the length,
 * copies the bytes into a `String` it builds itself, and the take frees the buffer. */
#ifndef MS_ABI_ERR_TEXT_H
#define MS_ABI_ERR_TEXT_H

#include <stdint.h>

#include "base/bytes.h"
#include "base/string.h"

typedef struct MsErr {
  uint8_t *text; /* NULL when there is no text */
  uint64_t len;
} MsErr;

/* Takes ownership of the failure text as `Bytes` without copying; the text is gone afterwards. */
void ms_err_take(MsErr *err, MsBytes *out);

/* Runtime side: stores `text` as the failure text of `err` (empty text stores none) and consumes `text`. */
void ms_err_set(MsErr *err, MsString text);
/* Runtime side: copies `span` into `err` (empty stores none). */
void ms_err_set_span(MsErr *err, MsSpan span);

/* Frees the text of an `MsErr` the runtime filled and nobody took. */
void ms_err_release(MsErr *err);

#endif
