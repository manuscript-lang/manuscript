/* runtime/std/encoding.c: minimal RFC 4648 standard Base64 helpers for shape_json_{read,write}.c. */
#include "runtime/std/encoding.h"
#include <string.h>
#include "base/alloc.h"
#include "runtime/core/string_support.h"

static const char b64_alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_val(uint8_t c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

bool ms_encoding_b64_decode_std(const MsString *text, MsBytes *out) {
  *out = (MsBytes){0};
  const MsSpan in = ms_string_span(text);
  size_t pad = 0;
  while (pad < in.len && in.ptr[in.len - 1 - pad] == '=') pad++;
  if (pad > 2 || in.len % 4 != 0) return false;
  const size_t n = in.len - pad, dlen = (in.len / 4) * 3 - pad;
  if (dlen == 0) return true;
  uint8_t *dst = ms_alloc(dlen);
  size_t i = 0, w = 0;
  for (; i + 4 <= n; i += 4, w += 3) {
    const int a = b64_val(in.ptr[i]), b = b64_val(in.ptr[i + 1]), c = b64_val(in.ptr[i + 2]),
              d = b64_val(in.ptr[i + 3]);
    if (a < 0 || b < 0 || c < 0 || d < 0) { ms_free(dst); return false; }
    const uint32_t g = ((uint32_t)a << 18) | ((uint32_t)b << 12) | ((uint32_t)c << 6) | (uint32_t)d;
    dst[w] = (uint8_t)(g >> 16);
    dst[w + 1] = (uint8_t)(g >> 8);
    dst[w + 2] = (uint8_t)g;
  }
  const size_t rem = n - i;
  if (rem == 2) {
    const int a = b64_val(in.ptr[i]), b = b64_val(in.ptr[i + 1]);
    if (a < 0 || b < 0 || (b & 0x0f) != 0) { ms_free(dst); return false; }
    dst[w] = (uint8_t)((a << 2) | (b >> 4));
  } else if (rem == 3) {
    const int a = b64_val(in.ptr[i]), b = b64_val(in.ptr[i + 1]), c = b64_val(in.ptr[i + 2]);
    if (a < 0 || b < 0 || c < 0 || (c & 0x03) != 0) { ms_free(dst); return false; }
    dst[w] = (uint8_t)((a << 2) | (b >> 4));
    dst[w + 1] = (uint8_t)((b << 4) | (c >> 2));
  }
  out->ptr = dst; out->len = out->cap = dlen;
  return true;
}

void ms_encoding_b64_encode_std(const MsBytes *data, MsString *out) {
  if (data->len == 0) { *out = ms_string_empty(); return; }
  const size_t len = ((data->len + 2) / 3) * 4;
  uint8_t *dst = msrt_string_block(len, out);
  const uint8_t *in = data->ptr;
  size_t i = 0, w = 0;
  for (; i + 3 <= data->len; i += 3, w += 4) {
    const uint32_t g = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
    dst[w] = (uint8_t)b64_alpha[g >> 18];
    dst[w + 1] = (uint8_t)b64_alpha[(g >> 12) & 63];
    dst[w + 2] = (uint8_t)b64_alpha[(g >> 6) & 63];
    dst[w + 3] = (uint8_t)b64_alpha[g & 63];
  }
  const size_t rem = data->len - i;
  if (rem == 1) {
    dst[w++] = (uint8_t)b64_alpha[in[i] >> 2];
    dst[w++] = (uint8_t)b64_alpha[(in[i] & 3u) << 4];
    dst[w++] = '='; dst[w++] = '=';
  } else if (rem == 2) {
    dst[w++] = (uint8_t)b64_alpha[in[i] >> 2];
    dst[w++] = (uint8_t)b64_alpha[((in[i] & 3u) << 4) | (in[i + 1] >> 4)];
    dst[w++] = (uint8_t)b64_alpha[(in[i + 1] & 15u) << 2];
    dst[w++] = '=';
  }
  msrt_string_mark_ascii(out);
}
