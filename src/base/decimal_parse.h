/* base/decimal_parse.h: exact decimal text to a Decimal's parts (decimal_parse.c), shared by the compiler, which
 * folds `d` literals, and the runtime's parse_decimal and JSON reader. */
#ifndef MS_BASE_DECIMAL_PARSE_H
#define MS_BASE_DECIMAL_PARSE_H

#include "base/safe.h"

/* The Decimal layout: a 128-bit two's-complement coefficient (low word first) times ten to `exponent`. */
typedef struct MsDecimal {
  uint64_t low;
  int64_t high, exponent;
} MsDecimal;

/* Parses an optional sign, digits with an optional fraction, an optional exponent and an optional `d` suffix.
 * False when the text is malformed, has more than 34 significant digits or an exponent out of range; nothing is
 * rounded. `out` is written only on success. */
MS_NODISCARD bool ms_decimal_parse(MsSpan text, MsDecimal *out);

#endif
