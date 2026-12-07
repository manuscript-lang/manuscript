/* base/fmt_sink.c: the output sink and the decimal digit writer behind every number formatter. */
#include "base/fmt_sink.h"

/* ---- decimal digits ---- */

#define MS_U64_DIGITS 20

static const char decimal_pairs[] = "0001020304050607080910111213141516171819"
                                    "2021222324252627282930313233343536373839"
                                    "4041424344454647484950515253545556575859"
                                    "6061626364656667686970717273747576777879"
                                    "8081828384858687888990919293949596979899";
_Static_assert(sizeof decimal_pairs == 201, "two digits for each of 0..99 and the terminator");

static const uint64_t powers_of_ten[MS_U64_DIGITS] = {
    UINT64_C(1),
    UINT64_C(10),
    UINT64_C(100),
    UINT64_C(1000),
    UINT64_C(10000),
    UINT64_C(100000),
    UINT64_C(1000000),
    UINT64_C(10000000),
    UINT64_C(100000000),
    UINT64_C(1000000000),
    UINT64_C(10000000000),
    UINT64_C(100000000000),
    UINT64_C(1000000000000),
    UINT64_C(10000000000000),
    UINT64_C(100000000000000),
    UINT64_C(1000000000000000),
    UINT64_C(10000000000000000),
    UINT64_C(100000000000000000),
    UINT64_C(1000000000000000000),
    UINT64_C(10000000000000000000),
};

/* How many decimal digits `value` has, 1..=20. A value with `bits` significant bits has about bits * log10(2)
 * digits; `estimate` is that rounded down, so it is the digit count minus one, or equal to it when the value
 * is below 10^estimate (Hacker's Delight, "Integer Log"). `estimate` is at most 19 for 64 bits, inside the
 * table. */
size_t ms_fmt_decimal_length(uint64_t value) {
  const uint64_t nonzero =
      value | 1; /* clz of 0 is undefined; 0 and 1 both have one digit, and the powers are even */
  const unsigned bits = 64 - (unsigned)__builtin_clzll(nonzero);
  const size_t estimate = ((size_t)bits * 1233) >> 12;
  return estimate + (nonzero >= powers_of_ten[estimate] ? 1 : 0);
}

static inline void write_pair(uint8_t *dst, uint32_t value) {
  __builtin_memcpy(dst, &decimal_pairs[(size_t)value * 2], 2);
}

/* Writes 8 zero-padded decimal digits for `value` (< 10^8) using 32-bit arithmetic. */
static inline void write_8_digits(uint8_t *dst, uint32_t value) {
  const uint32_t hi = value / 10000u;
  const uint32_t lo = value - hi * 10000u;
  const uint32_t h1 = hi / 100u;
  const uint32_t h2 = hi - h1 * 100u;
  const uint32_t l1 = lo / 100u;
  const uint32_t l2 = lo - l1 * 100u;
  write_pair(dst, h1);
  write_pair(dst + 2, h2);
  write_pair(dst + 4, l1);
  write_pair(dst + 6, l2);
}

/* Writes `value` (< 10^8) from the end into `dst` with exact known length `pos` (1..=8), using 32-bit math. */
static inline void write_u32_backwards(uint8_t *dst, size_t pos, uint32_t value) {
  while (value >= 100u) {
    const uint32_t q = value / 100u;
    const uint32_t r = value - q * 100u;
    value = q;
    pos -= 2;
    write_pair(dst + pos, r);
  }
  if (value >= 10u) {
    write_pair(dst, value);
  } else {
    dst[0] = (uint8_t)('0' + value);
  }
}

size_t ms_fmt_write_decimal_unchecked(uint8_t *dst, uint64_t value) {
  const size_t length = ms_fmt_decimal_length(value);
  size_t pos = length;
  while (value >= UINT64_C(100000000)) {
    const uint64_t q = value / UINT64_C(100000000);
    const uint32_t r = (uint32_t)(value - q * UINT64_C(100000000));
    value = q;
    pos -= 8;
    write_8_digits(dst + pos, r);
  }
  write_u32_backwards(dst, pos, (uint32_t)value);
  return length;
}

/* Writes the decimal digits of `value` at the start of `room`, two digits at a time from the end, and returns
 * how many. The length is checked against the room once; `position` then stays inside it because it starts at
 * the digit count and each step removes the digits it writes. */
MS_NODISCARD bool ms_fmt_write_decimal(MsSpanMut room, uint64_t value, size_t *written) {
  const size_t length = ms_fmt_decimal_length(value);
  if (room.ptr == NULL || length > room.len) {
    return false;
  }
  size_t pos = length;
  while (value >= UINT64_C(100000000)) {
    const uint64_t q = value / UINT64_C(100000000);
    const uint32_t r = (uint32_t)(value - q * UINT64_C(100000000));
    value = q;
    pos -= 8;
    write_8_digits(room.ptr + pos, r);
  }
  write_u32_backwards(room.ptr, pos, (uint32_t)value);
  *written = length;
  return true;
}

/* The room left in the sink's buffer. */
static MsSpanMut sink_room(const MsFmtSink *sink) {
  MsSpanMut room = {0};
  if (!ms_span_mut_slice(sink->buffer, sink->length, sink->buffer.len, &room)) {
    return ms_span_mut_of(NULL, 0);
  }
  return room;
}

void ms_fmt_sink_put_unsigned(MsFmtSink *sink, uint64_t value) {
  size_t written = 0;
  if (sink->overflowed || !ms_fmt_write_decimal(sink_room(sink), value, &written)) {
    sink->overflowed = true;
    return;
  }
  sink->length += written; /* ms_fmt_write_decimal stayed within the room */
}

void ms_fmt_sink_put_signed(MsFmtSink *sink, int64_t value) {
  if (value < 0) {
    ms_fmt_sink_put_byte(sink, '-');
  }
  /* The magnitude of INT64_MIN is 2^63, which only the unsigned negation represents. */
  ms_fmt_sink_put_unsigned(sink, value < 0 ? UINT64_C(0) - (uint64_t)value : (uint64_t)value);
}
