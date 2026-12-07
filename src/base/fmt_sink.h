/* base/fmt_sink.h: the output sink of the number formatters (fmt*.c; not for other callers).
 *
 * Bytes are appended until the caller's buffer is full. A write that does not fit sets `overflowed` and every
 * later write does nothing, so a formatter writes straight through and the entry point checks once at the
 * end. */
#ifndef MS_BASE_FMT_SINK_H
#define MS_BASE_FMT_SINK_H

#include "base/fmt.h"

typedef struct MsFmtSink {
  MsSpanMut buffer; /* borrowed from the caller */
  size_t length;    /* bytes written so far, at most buffer.len */
  bool overflowed;
} MsFmtSink;

static inline MsFmtSink ms_fmt_sink_new(uint8_t *out, size_t capacity) {
  return (MsFmtSink){.buffer = ms_span_mut_of(out, capacity), .length = 0, .overflowed = false};
}

static inline void ms_fmt_sink_put(MsFmtSink *sink, MsSpan bytes) {
  if (sink->overflowed || bytes.len > sink->buffer.len - sink->length) {
    sink->overflowed = true;
    return;
  }
  if (bytes.len != 0) {
    if (sink->buffer.ptr == NULL || bytes.ptr == NULL) {
      sink->overflowed = true;
      return;
    }
    __builtin_memcpy(sink->buffer.ptr + sink->length, bytes.ptr, bytes.len);
    sink->length += bytes.len;
  }
}

static inline void ms_fmt_sink_put_byte(MsFmtSink *sink, uint8_t byte) {
  if (sink->overflowed || sink->length >= sink->buffer.len || sink->buffer.ptr == NULL) {
    sink->overflowed = true;
    return;
  }
  sink->buffer.ptr[sink->length] = byte;
  sink->length++;
}

static inline void ms_fmt_sink_put_text(MsFmtSink *sink, const char *text) {
  ms_fmt_sink_put(sink, ms_span_of_text(text));
}

static inline void ms_fmt_sink_put_zeros(MsFmtSink *sink, size_t count) {
  if (sink->overflowed || count > sink->buffer.len - sink->length) {
    sink->overflowed = true;
    return;
  }
  if (count != 0) {
    if (sink->buffer.ptr == NULL) {
      sink->overflowed = true;
      return;
    }
    __builtin_memset(sink->buffer.ptr + sink->length, '0', count);
    sink->length += count;
  }
}

void ms_fmt_sink_put_unsigned(MsFmtSink *sink, uint64_t value);
void ms_fmt_sink_put_signed(MsFmtSink *sink, int64_t value);

/* Reports the sink as the entry points do: true with the length written, or false when anything overflowed.
 */
static inline MS_NODISCARD bool ms_fmt_sink_finish(const MsFmtSink *sink, size_t *length) {
  if (sink->overflowed) {
    return false;
  }
  *length = sink->length;
  return true;
}

/* Writes the decimal digits of `value` at the start of `room`; false when they do not fit. */
MS_NODISCARD bool ms_fmt_write_decimal(MsSpanMut room, uint64_t value, size_t *written);

/* Writes the decimal digits of `value` into `dst` (which must have room for at least
 * `ms_fmt_decimal_length(value)` bytes, up to 20), returning the number of bytes written (1..=20). */
size_t ms_fmt_write_decimal_unchecked(uint8_t *dst, uint64_t value);

/* How many decimal digits `value` has, 1..=20. */
size_t ms_fmt_decimal_length(uint64_t value);

/* The bits of a double. */
static inline uint64_t ms_fmt_double_bits(double value) {
  uint64_t bits = 0;
  __builtin_memcpy(&bits, &value, sizeof bits);
  return bits;
}

/* Plain notation: the digits with the decimal point placed by `exponent`, the exponent of the first digit. */
void ms_fmt_put_plain(MsFmtSink *sink, MsSpan digits, int exponent);

/* The shortest text of a Float (sign, NaN and the infinities included); false when the sink overflowed. */
bool ms_fmt_put_float(MsFmtSink *sink, double value);

/* Exponents written in plain notation by the float forms: -6 up to this one. */
#define MS_FMT_PLAIN_EXPONENT_MIN (-6)
#define MS_FMT_SIGN_BIT_64 (UINT64_C(1) << 63)

#endif
