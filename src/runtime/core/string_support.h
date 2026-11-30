/* runtime/core/string_support.h: what the string natives share. Every native that makes a string uses these
 * constructors, so the rules of a result are written once: an empty result and a one-character ASCII result
 * are static, up to 15 bytes are inline, anything longer is one owned allocation, and a view never points
 * into an inline string (it would point into a local copy). Strings past MSRT_STRING_LIMIT bytes fault. */
#ifndef MS_RUNTIME_CORE_STRING_SUPPORT_H
#define MS_RUNTIME_CORE_STRING_SUPPORT_H

#include "abi/layout.h"
#include "base/list.h"
#include "base/string.h"

#define MSRT_STRING_LIMIT ((size_t)1 << 30)

/* The one-byte ASCII strings, two bytes per entry (the byte and a zero). Generated code reads it by name. */
extern const uint8_t msrt_ascii_chars[128][2];

/* A growable list of strings (the layout of every List[String]). */
MS_LIST_DEFINE(MsStringList, ms_string_list, MsString)

/* Posts the same fault and returns: the caller releases what it owns and returns at once. */
void msrt_string_limit_post(void);

/* msrt_string_block that posts the limit fault instead: returns NULL with *out empty. */
uint8_t *msrt_string_block_post(size_t length, MsString *out);

/* A new string holding a copy of `text`; past the limit it posts the fault and gives the empty string. */
MsString msrt_string_make(MsSpan text);

/* The bytes of a live string as a string: an inline copy when they fit, otherwise a view that borrows them.
 */
MsString msrt_string_view_of(MsSpan text);

/* The parts joined with one allocation (inline when they fit). */
MsString msrt_string_join(const MsSpan *parts, size_t count);

/* An owned string of `length` bytes, more than 15; returns the writable bytes, which the caller fills. */
uint8_t *msrt_string_block(size_t length, MsString *out);

/* The string made of the first `length` bytes of `block`, an allocation of ms_alloc whose ownership passes
 * here: kept as the owned string when long, copied and freed when it fits inline. */
MsString msrt_string_from_block(uint8_t *block, size_t length);

/* Whether the string owns an allocation. */
static inline bool msrt_string_owns(const MsString *string) {
  return (string->tagged >> MS_STRING_TAG_SHIFT) == 0;
}

/* Whether every byte of `string` is known to be ASCII (inline strings are checked in two word masks;
 * owned, static and view strings carry MS_STRING_ASCII_FLAG when known). */
static inline bool msrt_string_is_known_ascii(const MsString *string) {
  if (ms_string_is_inline(string)) {
    return ((string->low_bits & UINT64_C(0x8080808080808080)) |
            (string->tagged & UINT64_C(0x0080808080808080))) == 0;
  }
  return (string->tagged & MS_STRING_ASCII_FLAG) != 0;
}

/* Marks a non-inline string as known ASCII. */
static inline void msrt_string_mark_ascii(MsString *string) {
  if (!ms_string_is_inline(string)) {
    string->tagged |= MS_STRING_ASCII_FLAG;
  }
}

/* The string as a span, for the natives' `*const StrVal` arguments. */
static inline MsSpan msrt_text(const MsString *string) {
  return ms_string_span(string);
}

#endif
