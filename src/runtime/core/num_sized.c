/* The receiver operations of the sized number types for hex/binary/radix formatting. Every integer type travels
 * as an int64 that holds its value sign-extended (UInt8, UInt16 and UInt32 zero-extended; UInt64 as its bit
 * pattern). */
#include "runtime/core/num.h"
#include "runtime/core/num_sized.h"

/* The text of `v` in `radix` when it is 2 through 36; none otherwise. `is_unsigned` reads `v` as a bit pattern. */
static uint8_t radix_text(int64_t v, int64_t radix, bool is_unsigned, MsString *out) {
  return is_unsigned ? msrt_uint_to_string_radix(v, radix, out) : msrt_int_to_string_radix(v, radix, out);
}

#define HEX_BIN_OPS(name, is_unsigned)                                                                           \
  void msrt_##name##_to_hex(int64_t v, MsString *out) {                                                        \
    (void)radix_text(v, 16, is_unsigned, out);                                                                 \
  }                                                                                                            \
  void msrt_##name##_to_binary(int64_t v, MsString *out) {                                                     \
    (void)radix_text(v, 2, is_unsigned, out);                                                                  \
  }

#define RADIX_OPS(name, is_unsigned)                                                                             \
  uint8_t msrt_##name##_to_string_radix(int64_t v, int64_t radix, MsString *out) {                             \
    return radix_text(v, radix, is_unsigned, out);                                                             \
  }                                                                                                            \
  HEX_BIN_OPS(name, is_unsigned)

/* Int has to_string_radix in num_text.c. */
HEX_BIN_OPS(int, false)
RADIX_OPS(int8, false)
RADIX_OPS(int16, false)
RADIX_OPS(int32, false)
RADIX_OPS(int64, false)
RADIX_OPS(uint8, false)
RADIX_OPS(uint16, false)
RADIX_OPS(uint32, false)
RADIX_OPS(uint64, true)
