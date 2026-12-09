/* runtime/core/string.h: string runtime natives, join frames, support constructors, and split/replace declarations. */
#ifndef MS_RUNTIME_CORE_STRING_H
#define MS_RUNTIME_CORE_STRING_H

#include "abi/layout.h"
#include "base/list.h"
#include "base/string.h"

#define MSRT_STRING_LIMIT ((size_t)1 << 30)

MS_LIST_DEFINE(MsStringList, ms_string_list, MsString)

typedef struct MsJoinFrame {
  MsString text;
  uint8_t *pending;
} MsJoinFrame;

void msrt_ucd_bytes(MsList *out);

void msrt_string_limit_post(void);
uint8_t *msrt_string_block_post(size_t length, MsString *out);
MsString msrt_string_make(MsSpan text);
MsString msrt_string_view_of(MsSpan text);
MsString msrt_string_join(const MsSpan *parts, size_t count);
uint8_t *msrt_string_block(size_t length, MsString *out);
MsString msrt_string_from_block(uint8_t *block, size_t length);

static inline bool msrt_string_owns(const MsString *string) {
  return (string->tagged >> MS_STRING_TAG_SHIFT) == 0;
}

static inline bool msrt_string_is_known_ascii(const MsString *string) {
  if (ms_string_is_inline(string)) {
    return ((string->low_bits & UINT64_C(0x8080808080808080)) |
            (string->tagged & UINT64_C(0x0080808080808080))) == 0;
  }
  return (string->tagged & MS_STRING_ASCII_FLAG) != 0;
}

static inline void msrt_string_mark_ascii(MsString *string) {
  if (!ms_string_is_inline(string)) string->tagged |= MS_STRING_ASCII_FLAG;
}

static inline MsSpan msrt_text(const MsString *string) { return ms_string_span(string); }

/* ms-sig: msrt_string_clone(s: *const StrVal, out: *mut StrVal) @op=clone
 */
void msrt_string_clone(const MsString *s, MsString *out);
void msrt_string_free(const MsString *s);
void msrt_string_concat(const MsString *a, const MsString *b, MsString *out);
void msrt_string_append(const MsString *a, const MsString *b, MsString *out);
void msrt_string_reserve(MsString *s, int64_t bytes);
void msrt_string_repeat(const MsString *s, int64_t count, MsString *out);

uint8_t *msrt_string_open(size_t total, MsString *out);
uint8_t *msrt_string_extend(MsJoinFrame *frame, size_t extra);
void msrt_string_close(MsJoinFrame *frame);
size_t msrt_int_format(int64_t v, uint8_t *buffer);

void msrt_string_trim(const MsString *s, MsString *out);
void msrt_string_trim_start(const MsString *s, MsString *out);
void msrt_string_trim_end(const MsString *s, MsString *out);
void msrt_string_slice(const MsString *s, int64_t start, int64_t end, MsString *out);
void msrt_string_view(const MsString *s, int64_t start, int64_t end, MsString *out);

int64_t msrt_string_hash(const MsString *s);
uint8_t msrt_string_eq(const MsString *a, const MsString *b);
int64_t msrt_string_compare(const MsString *a, const MsString *b);
uint8_t msrt_string_starts_with(const MsString *a, const MsString *v);
uint8_t msrt_string_ends_with(const MsString *a, const MsString *v);
int64_t msrt_string_scalar_length(const MsString *s);
uint8_t msrt_string_contains(const MsString *a, const MsString *v);
int64_t msrt_string_count(const MsString *a, const MsString *v);
uint8_t msrt_string_index_of(const MsString *a, const MsString *v, int64_t *out);
uint8_t msrt_string_last_index_of(const MsString *a, const MsString *v, int64_t *out);
void msrt_string_scalar_text(const MsString *s, int64_t at, MsString *out);
void msrt_string_chars(const MsString *s, MsList *out);
void msrt_string_lines(const MsString *s, MsList *out);
void msrt_string_fields(const MsString *s, MsList *out);
void msrt_string_to_bytes(const MsString *s, MsList *out);
/* ms-sig: msrt_string_into_bytes(s: *mut StrVal, out: *mut VecVal) @end */
void msrt_string_into_bytes(MsString *s, MsList *out);
void msrt_string_view_bytes(const MsString *s, MsList *out);
/* ms-sig: msrt_string_scalar_at(s: *const StrVal, offset: i64, has_default: HasRaw, default: i64) -> i64
 * @inline=scalar_at */
int64_t msrt_string_scalar_at(const MsString *s, int64_t offset, uint8_t has_default, int64_t fallback);

void msrt_string_upper(const MsString *s, MsString *out);
void msrt_string_lower(const MsString *s, MsString *out);
/* ms-sig: msrt_string_upper_take(s: *mut StrVal, out: *mut StrVal) @end */
void msrt_string_upper_take(MsString *s, MsString *out);
/* ms-sig: msrt_string_lower_take(s: *mut StrVal, out: *mut StrVal) @end */
void msrt_string_lower_take(MsString *s, MsString *out);
void msrt_string_quote(const MsString *s, MsString *out);

void msrt_string_split(const MsString *s, const MsString *sep, MsList *out);
/* ms-sig: msrt_string_split_view_into(s: *const StrVal, sep: *const StrVal, buf: *mut FrameBuf<StrVal, 8>,
 * out: *mut VecVal) @borrows @end */
void msrt_string_split_view_into(const MsString *s, const MsString *sep, MsString *buffer, MsList *out);
/* ms-sig: msrt_string_split_first(s: *const StrVal, sep: *const StrVal, out: *mut StrVal) @borrows */
void msrt_string_split_first(const MsString *s, const MsString *sep, MsString *out);
void msrt_string_split_at(const MsString *s, const MsString *sep, int64_t at, MsString *out);
void msrt_string_replace(const MsString *s, const MsString *old, const MsString *replacement, MsString *out);
/* ms-sig: msrt_string_replace_take(s: *mut StrVal, old: *const StrVal, new: *const StrVal, out: *mut StrVal)
 * @end */
void msrt_string_replace_take(MsString *s, const MsString *old, const MsString *replacement, MsString *out);

uint8_t msrt_float_to_float32(double v, float *out);
void msrt_float_to_precision(double v, int64_t digits, MsString *out);
void msrt_float_to_exponential(double v, int64_t digits, MsString *out);
void msrt_float_to_fixed(double v, int64_t digits, MsString *out);
uint8_t msrt_numbers_parse_float(const MsString *text, double *out);
uint8_t msrt_string_parse_int(const MsString *s, int64_t *out);
uint8_t msrt_string_parse_float(const MsString *s, double *out);
void msrt_int_to_string(int64_t v, MsString *out);
void msrt_uint_to_string(int64_t v, MsString *out);
uint8_t msrt_int_to_string_radix(int64_t v, int64_t radix, MsString *out);
uint8_t msrt_uint_to_string_radix(int64_t v, int64_t radix, MsString *out);
void msrt_float_to_string(double v, MsString *out);
void msrt_float32_to_string(double v, MsString *out);
void msrt_bool_to_string(uint8_t v, MsString *out);

#endif
