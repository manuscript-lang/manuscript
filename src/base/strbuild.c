/* Owns text building (see strbuild.h). */
#include "base/strbuild.h"

#include "base/chars.h"
#include "base/fatal.h"
#include "base/fmt.h"

void ms_strbuild_append(MsStrBuild *builder, MsSpan text) {
  if (text.len != 0) {
    __builtin_memcpy(ms_list_extend(&builder->bytes, 1, text.len), text.ptr, text.len);
  }
}

void ms_strbuild_append_byte(MsStrBuild *builder, uint8_t byte) {
  ms_list_push(&builder->bytes, 1, &byte);
}

void ms_strbuild_append_string(MsStrBuild *builder, const MsString *string) {
  ms_strbuild_append(builder, ms_string_span(string));
}

void ms_strbuild_append_u64_radix(MsStrBuild *builder, uint64_t value, unsigned radix) {
  if (radix < 2 || radix > 16) {
    ms_fatal(MS_FATAL_INVARIANT, "radix out of range");
  }
  uint8_t digits[64];
  size_t count = 0;
  do {
    digits[count++] = (uint8_t) "0123456789abcdef"[value % radix];
    value /= radix;
  } while (value != 0);
  uint8_t *destination = ms_list_extend(&builder->bytes, 1, count);
  for (size_t i = 0; i < count; i++) {
    destination[i] = digits[count - 1 - i];
  }
}

void ms_strbuild_append_indent(MsStrBuild *builder, size_t depth) {
  if (depth != 0) {
    __builtin_memset(ms_list_extend(&builder->bytes, 1, depth * 2), ' ', depth * 2);
  }
}

void ms_strbuild_append_u64(MsStrBuild *builder, uint64_t value) {
  uint8_t digits[24];
  size_t count = 0;
  (void)ms_fmt_u64(value, digits, sizeof digits, &count);
  ms_strbuild_append(builder, ms_span_of(digits, count));
}

void ms_strbuild_append_i64(MsStrBuild *builder, int64_t value) {
  uint8_t digits[24];
  size_t count = 0;
  (void)ms_fmt_i64(value, digits, sizeof digits, &count);
  ms_strbuild_append(builder, ms_span_of(digits, count));
}

void ms_strbuild_append_utf8(MsStrBuild *builder, uint32_t scalar) {
  uint8_t bytes[4];
  const size_t count = ms_utf8_encode(scalar, bytes);
  ms_strbuild_append(builder, ms_span_of(bytes, count));
}

MsString ms_strbuild_finish(MsStrBuild *builder) {
  const size_t len = builder->bytes.len;
  if (len <= MS_STRING_INLINE_MAX) {
    const MsString text = ms_string_make_inline(ms_strbuild_span(builder));
    ms_strbuild_free(builder);
    return text;
  }
  if (len > MS_STRING_MAX_LENGTH) {
    ms_fatal(MS_FATAL_OUT_OF_RANGE, "string too long");
  }
  uint8_t *owned = builder->bytes.ptr;
  builder->bytes = (MsList){0};
  return (MsString){.owned = owned, .tagged = len};
}

void ms_strbuild_free(MsStrBuild *builder) {
  ms_list_free(&builder->bytes);
}
