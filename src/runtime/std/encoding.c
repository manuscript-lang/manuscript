/* RFC 4648 Base64 (padded or not, both alphabets): the natives behind @std/data/encoding, and the Base64 the
 * runtime itself uses (the WebSocket handshake, JSON bytes, PEM). Hexadecimal, Base32 and ASCII85 are
 * Manuscript (src/stdlib/data/encoding.ms). The decoder is strict: no whitespace, canonical length, zero
 * trailing bits, padding only at the end. An optional byte budget `has_max`/`max` is checked in this order: a
 * negative one is InvalidInput, then the text's shape (InvalidData), then the decoded size against the budget
 * (LimitExceeded), then the symbols. Results are written through `out`: empty unless the call succeeds. */
#include <string.h>

#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/chars.h"
#include "runtime/core/string_support.h"
#include "runtime/std/encoding.h"
#include "base/strbuild.h"

static const char base64_symbols[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char base64_url_symbols[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

/* The shape of a Base-2^bits alphabet: `bits` per symbol, `group` symbols per padded block. */
typedef struct Alphabet {
  const char *symbols;
  unsigned bits;
  unsigned group;
} Alphabet;

static Alphabet base64_alphabet(bool url_safe) {
  return (Alphabet){url_safe ? base64_url_symbols : base64_symbols, 6, 4};
}

enum { NOT_A_SYMBOL = 0xFF };

/* ---- results
 * ----------------------------------------------------------------------------------------------------- */

/* A text built in place: short ones in `small`, which becomes an inline string, longer ones in the string's
 * allocation. */
typedef struct Text {
  uint8_t small[MS_STRING_INLINE_MAX + 1];
  uint8_t *heap; /* owned when the text does not fit `small` */
  uint8_t *bytes;
  size_t length;
} Text;

/* Room for `length` bytes of ASCII text, returned for the caller to fill. */
static uint8_t *text_begin(Text *text, size_t length) {
  text->length = length;
  text->heap = NULL;
  text->bytes = text->small;
  if (length > MS_STRING_INLINE_MAX) {
    text->heap = ms_alloc(length);
    text->bytes = text->heap;
  }
  return text->bytes;
}

static MsString text_finish(const Text *text) {
  return text->heap != NULL ? msrt_string_from_block(text->heap, text->length)
                            : ms_string_from_span(ms_span_of(text->bytes, text->length));
}

/* Bytes of exactly `length` bytes to fill (an empty value for none). */
static uint8_t *bytes_begin(MsBytes *out, size_t length) {
  *(out) = (MsBytes){0};
  if (length == 0) {
    return NULL;
  }
  out->ptr = ms_alloc(length);
  out->len = out->cap = length;
  return out->ptr;
}

static void bytes_discard(MsBytes *out) {
  ms_free(out->ptr);
  *(out) = (MsBytes){0};
}

/* The byte budget; false for a negative one. */
static bool budget_of(uint8_t has_max, int64_t max, size_t *budget) {
  if (!has_max) {
    *budget = SIZE_MAX;
    return true;
  }
  *budget = max < 0 ? 0 : (size_t)max;
  return max >= 0;
}

static MsSpan text_in(const MsString *text) {
  return ms_string_span(text);
}

/* ---- Base64 and Base32: groups of symbols
 * ------------------------------------------------------------------------ */

/* The encoded length of `bytes` bytes: whole symbols, then padding up to a block when `padded`. */
static size_t encoded_length(size_t bytes, Alphabet alphabet, bool padded) {
  const size_t symbols =
      (bytes / alphabet.bits) * 8 + ((bytes % alphabet.bits) * 8 + alphabet.bits - 1) / alphabet.bits;
  return padded ? (symbols + alphabet.group - 1) / alphabet.group * alphabet.group : symbols;
}

static MsString encode_symbols(const MsBytes *data, Alphabet alphabet, bool padded) {
  Text text;
  const size_t length = encoded_length(data->len, alphabet, padded);
  uint8_t *out = text_begin(&text, length);
  const uint8_t *in = data->ptr;
  const unsigned mask = (1u << alphabet.bits) - 1;
  uint32_t accumulator = 0;
  unsigned held = 0;
  size_t written = 0, i = 0;
  for (; alphabet.bits == 6 && i + 3 <= data->len; i += 3, written += 4) { /* base64: three bytes are four symbols */
    const uint32_t group = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8 | in[i + 2];
    out[written] = (uint8_t)alphabet.symbols[group >> 18];
    out[written + 1] = (uint8_t)alphabet.symbols[(group >> 12) & 63];
    out[written + 2] = (uint8_t)alphabet.symbols[(group >> 6) & 63];
    out[written + 3] = (uint8_t)alphabet.symbols[group & 63];
  }
  for (; i < data->len; i++) {
    accumulator = (accumulator << 8) | in[i];
    held += 8;
    while (held >= alphabet.bits) {
      held -= alphabet.bits;
      out[written++] = (uint8_t)alphabet.symbols[(accumulator >> held) & mask];
    }
    accumulator &= (1u << held) - 1;
  }
  if (held > 0) {
    out[written++] = (uint8_t)alphabet.symbols[(accumulator << (alphabet.bits - held)) & mask];
  }
  memset(out + written, '=', length - written);
  return text_finish(&text);
}

#define X NOT_A_SYMBOL
static const uint8_t base64_rev[256] = {
    X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X,
    X, X, X, X, X, X, X, X, X, X, X, 62, X, X, X, 63, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, X, X, X, X, X, X,
    X, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, X, X, X, X, X,
    X, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, X, X, X, X, X,
    X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X,
    X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X,
    X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X,
    X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X,
};

static const uint8_t base64_url_rev[256] = {
    X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X,
    X, X, X, X, X, X, X, X, X, X, X, X, X, 62, X, X, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, X, X, X, X, X, X,
    X, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, X, X, X, X, 63,
    X, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, X, X, X, X, X,
    X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X,
    X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X,
    X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X,
    X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X, X,
};
#undef X

/* Decodes the `count` Base64 symbols at `symbols` into `out`, which holds exactly their whole bytes. False
 * for a byte outside the alphabet or for leftover bits that are not zero. */
static bool decode_base64(const uint8_t *symbols, size_t count, const uint8_t table[256], uint8_t *out) {
  size_t i = 0;
  size_t written = 0;
  for (; i + 4 <= count; i += 4, written += 3) {
    const uint32_t a = table[symbols[i]];
    const uint32_t b = table[symbols[i + 1]];
    const uint32_t c = table[symbols[i + 2]];
    const uint32_t d = table[symbols[i + 3]];
    if (((a | b | c | d) & 0x80u) != 0) {
      return false;
    }
    const uint32_t group = (a << 18) | (b << 12) | (c << 6) | d;
    out[written] = (uint8_t)(group >> 16);
    out[written + 1] = (uint8_t)(group >> 8);
    out[written + 2] = (uint8_t)group;
  }
  const size_t rem = count - i;
  if (rem == 0) {
    return true;
  }
  if (rem == 2) {
    const uint32_t a = table[symbols[i]];
    const uint32_t b = table[symbols[i + 1]];
    if (((a | b) & 0x80u) != 0 || (b & 0x0Fu) != 0) {
      return false;
    }
    out[written] = (uint8_t)((a << 2) | (b >> 4));
    return true;
  }
  if (rem == 3) {
    const uint32_t a = table[symbols[i]];
    const uint32_t b = table[symbols[i + 1]];
    const uint32_t c = table[symbols[i + 2]];
    if (((a | b | c) & 0x80u) != 0 || (c & 0x03u) != 0) {
      return false;
    }
    out[written] = (uint8_t)((a << 2) | (b >> 4));
    out[written + 1] = (uint8_t)((b << 4) | (c >> 2));
    return true;
  }
  return false;
}

static size_t trailing_padding(MsSpan text) {
  size_t padding = 0;
  while (padding < text.len && text.ptr[text.len - 1 - padding] == '=') {
    padding++;
  }
  return padding;
}

static bool has_whitespace(MsSpan text) {
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '\r' || text.ptr[i] == '\n' || text.ptr[i] == '\t' || text.ptr[i] == ' ') {
      return true;
    }
  }
  return false;
}

/* The whole bytes `symbols` symbols hold. */
static size_t decoded_length(size_t symbols, Alphabet alphabet) {
  return symbols / 8 * alphabet.bits + symbols % 8 * alphabet.bits / 8;
}

/* Decodes `count` symbols of `text` once their count and the budget are settled. */
static uint8_t decode_into(MsSpan text, size_t count, bool url_safe, MsBytes *out) {
  uint8_t *bytes = bytes_begin(out, count / 4 * 3 + (count % 4) * 6 / 8);
  if (decode_base64(text.ptr, count, url_safe ? base64_url_rev : base64_rev, bytes)) {
    return MS_STATUS_OK;
  }
  bytes_discard(out);
  return MS_STATUS_INVALID_DATA;
}

uint8_t msstd_encoding_base64_decode(const MsString *text, uint8_t url_safe, uint8_t has_max, int64_t max,
                                     MsBytes *out) {
  *(out) = (MsBytes){0};
  size_t budget = 0;
  if (!budget_of(has_max, max, &budget)) {
    return MS_STATUS_INVALID_INPUT;
  }
  const MsSpan in = text_in(text);
  const size_t padding = trailing_padding(in);
  if (padding > 2 || in.len % 4 != 0) {
    return MS_STATUS_INVALID_DATA;
  }
  if (in.len / 4 * 3 - padding > budget) {
    return has_whitespace(in) ? MS_STATUS_INVALID_DATA : MS_STATUS_LIMIT_EXCEEDED;
  }
  return decode_into(in, in.len - padding, url_safe != 0, out);
}

uint8_t msstd_encoding_base64_decode_unpadded(const MsString *text, uint8_t url_safe, uint8_t has_max,
                                              int64_t max, MsBytes *out) {
  *(out) = (MsBytes){0};
  size_t budget = 0;
  if (!budget_of(has_max, max, &budget)) {
    return MS_STATUS_INVALID_INPUT;
  }
  const MsSpan in = text_in(text);
  const Alphabet alphabet = base64_alphabet(url_safe);
  if (in.len % 4 == 1) {
    return MS_STATUS_INVALID_DATA;
  }
  if (decoded_length(in.len, alphabet) > budget) {
    return MS_STATUS_LIMIT_EXCEEDED;
  }
  return decode_into(in, in.len, url_safe != 0, out);
}

void msstd_encoding_base64_encode(const MsBytes *data, uint8_t url_safe, uint8_t padded, MsString *out) {
  *out = encode_symbols(data, base64_alphabet(url_safe), padded);
}
