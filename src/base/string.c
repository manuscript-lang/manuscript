/* Owns MsString construction, release, comparison and hashing (see string.h). */
#include "base/string.h"
#include "base/bytes.h"
#include "base/cstr.h"
#include <string.h>
#include "base/strbuild.h"
#include "base/chars.h"
#include "base/fmt.h"
#include <stdarg.h>
#include "base/message.h"

#include "base/alloc.h"
#include "base/fatal.h"
#include "base/hash.h"

static uint64_t tagged_view(uint64_t tag, size_t length) { return (tag << MS_STRING_TAG_SHIFT) | length; }

static size_t checked_length(size_t length) {
  if (length > MS_STRING_MAX_LENGTH) ms_fatal(MS_FATAL_OUT_OF_RANGE, "string too long");
  return length;
}

MsString ms_string_from_span(MsSpan span) {
  if (span.len <= MS_STRING_INLINE_MAX) return ms_string_make_inline(span);
  uint8_t *copy = ms_alloc(checked_length(span.len));
  __builtin_memcpy(copy, span.ptr, span.len);
  return (MsString){.owned = copy, .tagged = tagged_view(0, span.len)};
}

MsString ms_string_static(MsSpan span) {
  return (MsString){.borrow = span.ptr, .tagged = tagged_view(2, checked_length(span.len))};
}

MsString ms_string_view(MsSpan span) {
  return (MsString){.borrow = span.ptr, .tagged = tagged_view(3, checked_length(span.len))};
}

MsString ms_string_clone(const MsString *string) {
  /* inline bytes are the value, and static bytes live forever: both copy as they are */
  if (ms_string_is_inline(string) || (string->tagged >> MS_STRING_TAG_SHIFT) == 2) return *string;
  return ms_string_from_span(ms_string_span(string));
}

void ms_string_release(MsString *string) {
  if ((string->tagged >> MS_STRING_TAG_SHIFT) == 0) ms_free(string->owned);
  *string = ms_string_empty();
}

bool ms_string_equal(const MsString *a, const MsString *b) {
  if (a->low_bits == b->low_bits && a->tagged == b->tagged) return true;
  if (ms_string_is_inline(a) && ms_string_is_inline(b)) return false;
  const size_t length = ms_string_length(a);
  if (length != ms_string_length(b)) return false;
  const uint8_t *left = ms_string_is_inline(a) ? a->inline_bytes : a->borrow;
  const uint8_t *right = ms_string_is_inline(b) ? b->inline_bytes : b->borrow;
  return length == 0 || __builtin_memcmp(left, right, length) == 0;
}

int ms_string_compare(const MsString *a, const MsString *b) {
  const MsSpan left = ms_string_span(a);
  const MsSpan right = ms_string_span(b);
  return ms_span_compare(left, right);
}

uint64_t ms_string_hash(const MsString *string) { return ms_string_hash_inline(string); }

/* ---- Merged from src/base/bytes.c ---- */
/* Owns Bytes construction (see bytes.h). */

MsBytes ms_bytes_from_span(MsSpan span) {
  MsBytes bytes = {0};
  if (span.len != 0) { /* an exact fit: a copy is not grown by doubling */
    bytes.ptr = ms_alloc(span.len);
    bytes.len = span.len;
    bytes.cap = span.len;
    __builtin_memcpy(bytes.ptr, span.ptr, span.len);
  }
  return bytes;
}

/* ---- Merged from src/base/cstr.c ---- */
/* Owns the libc string calls (see cstr.h). */

bool ms_cstr_equal(const char *left, const char *right) { return __builtin_strcmp(left, right) == 0; }
char *ms_cstr_from_span(MsSpan text) {
  char *copy = ms_alloc(text.len + 1);
  if (text.len > 0) memcpy(copy, text.ptr, text.len);
  copy[text.len] = '\0';
  return copy;
}

/* ---- Merged from src/base/strbuild.c ---- */
/* Owns text building (see strbuild.h). */

static inline void sb_push_bytes(MsStrBuild *b, const void *src, size_t n) {
  if (n == 0) return;
  if (b->bytes.len + n <= b->bytes.cap) {
    __builtin_memcpy(b->bytes.ptr + b->bytes.len, src, n);
    b->bytes.len += n;
  } else {
    __builtin_memcpy(ms_list_extend(&b->bytes, 1, n), src, n);
  }
}

static inline void sb_push_byte(MsStrBuild *b, uint8_t c) {
  if (b->bytes.len < b->bytes.cap)
    b->bytes.ptr[b->bytes.len++] = c;
  else
    ms_list_push(&b->bytes, 1, &c);
}

static void append_u64_dec(MsStrBuild *builder, uint64_t value) {
  static const char DIGITS[201] =
      "0001020304050607080910111213141516171819202122232425262728293031323334353637383940414243444546474849"
      "5051525354555657585960616263646566676869707172737475767778798081828384858687888990919293949596979899";
  uint8_t buf[24];
  size_t pos = sizeof buf;
  while (value >= 100) {
    const size_t q = (size_t)(value % 100) * 2;
    value /= 100;
    buf[--pos] = (uint8_t)DIGITS[q + 1];
    buf[--pos] = (uint8_t)DIGITS[q];
  }
  if (value >= 10) {
    const size_t q = (size_t)value * 2;
    buf[--pos] = (uint8_t)DIGITS[q + 1];
    buf[--pos] = (uint8_t)DIGITS[q];
  } else {
    buf[--pos] = (uint8_t)('0' + value);
  }
  sb_push_bytes(builder, buf + pos, sizeof buf - pos);
}

void ms_strbuild_append(MsStrBuild *builder, MsSpan text) { sb_push_bytes(builder, text.ptr, text.len); }

void ms_strbuild_append_byte(MsStrBuild *builder, uint8_t byte) { sb_push_byte(builder, byte); }

void ms_strbuild_append_string(MsStrBuild *builder, const MsString *string) {
  const MsSpan s = ms_string_span(string);
  sb_push_bytes(builder, s.ptr, s.len);
}

void ms_strbuild_append_u64_radix(MsStrBuild *builder, uint64_t value, unsigned radix) {
  if (radix < 2 || radix > 16) ms_fatal(MS_FATAL_INVARIANT, "radix out of range");
  if (radix == 10) {
    append_u64_dec(builder, value);
    return;
  }
  uint8_t digits[64];
  size_t count = 0;
  do {
    digits[count++] = (uint8_t) "0123456789abcdef"[value % radix];
    value /= radix;
  } while (value != 0);
  uint8_t *destination = ms_list_extend(&builder->bytes, 1, count);
  for (size_t i = 0; i < count; i++) destination[i] = digits[count - 1 - i];
}

void ms_strbuild_append_indent(MsStrBuild *builder, size_t depth) {
  if (depth != 0) __builtin_memset(ms_list_extend(&builder->bytes, 1, depth * 2), ' ', depth * 2);
}

void ms_strbuild_append_u64(MsStrBuild *builder, uint64_t value) { append_u64_dec(builder, value); }

void ms_strbuild_append_i64(MsStrBuild *builder, int64_t value) {
  if (value < 0) {
    sb_push_byte(builder, '-');
    append_u64_dec(builder, (uint64_t)(-(value + 1)) + 1u);
  } else {
    append_u64_dec(builder, (uint64_t)value);
  }
}

void ms_strbuild_append_utf8(MsStrBuild *builder, uint32_t scalar) {
  uint8_t bytes[4];
  const size_t count = ms_utf8_encode(scalar, bytes);
  sb_push_bytes(builder, bytes, count);
}

MsString ms_strbuild_finish(MsStrBuild *builder) {
  const size_t len = builder->bytes.len;
  if (len <= MS_STRING_INLINE_MAX) {
    const MsString text = ms_string_make_inline(ms_strbuild_span(builder));
    ms_strbuild_free(builder);
    return text;
  }
  if (len > MS_STRING_MAX_LENGTH) ms_fatal(MS_FATAL_OUT_OF_RANGE, "string too long");
  uint8_t *owned = builder->bytes.ptr;
  builder->bytes = (MsList){0};
  return (MsString){.owned = owned, .tagged = len};
}

void ms_strbuild_free(MsStrBuild *builder) { ms_list_free(&builder->bytes); }

/* ---- Merged from src/base/strformat.c ---- */
/* Owns ms_strbuild_printf, the small formatter for IR and diagnostics text (see strbuild.h). */

typedef enum Length { LENGTH_INT, LENGTH_LONG, LENGTH_SIZE, LENGTH_LONG_LONG } Length;

static void append_padded(MsStrBuild *builder, bool neg, const uint8_t *digits, size_t len, size_t width, bool zero) {
  const size_t total = len + (neg ? 1u : 0u);
  const size_t pad = width > total ? width - total : 0u;
  if (!zero)
    for (size_t i = 0; i < pad; i++) sb_push_byte(builder, ' ');
  if (neg) sb_push_byte(builder, '-');
  if (zero)
    for (size_t i = 0; i < pad; i++) sb_push_byte(builder, '0');
  sb_push_bytes(builder, digits, len);
}

static void append_u64_fmt(MsStrBuild *builder, uint64_t value, unsigned base, bool upper, bool neg, size_t width,
                           bool zero) {
  if (base == 10 && width == 0 && !neg) {
    append_u64_dec(builder, value);
    return;
  }
  static const uint8_t LOWER[] = "0123456789abcdef";
  static const uint8_t UPPER[] = "0123456789ABCDEF";
  const uint8_t *alphabet = upper ? UPPER : LOWER;
  uint8_t digits[24];
  size_t len = 0;
  do {
    digits[len++] = alphabet[value % base];
    value /= base;
  } while (value != 0);
  for (size_t l = 0, r = len - 1; l < r; l++, r--) {
    const uint8_t t = digits[l];
    digits[l] = digits[r];
    digits[r] = t;
  }
  append_padded(builder, neg, digits, len, width, zero);
}

static void append_signed(MsStrBuild *builder, va_list *args, Length length, size_t width, bool zero) {
  int64_t v = 0;
  switch (length) {
    case LENGTH_LONG_LONG: v = (int64_t)va_arg(*args, long long); break;
    case LENGTH_LONG: v = (int64_t)va_arg(*args, long); break;
    case LENGTH_SIZE: v = (int64_t)va_arg(*args, ptrdiff_t); break;
    case LENGTH_INT: v = (int64_t)va_arg(*args, int); break;
  }
  const bool neg = v < 0;
  const uint64_t mag = neg ? (uint64_t)(-(v + 1)) + 1u : (uint64_t)v;
  append_u64_fmt(builder, mag, 10, false, neg, width, zero);
}

static void append_unsigned(MsStrBuild *builder, va_list *args, Length length, unsigned base, bool upper, size_t width,
                            bool zero) {
  uint64_t v = 0;
  switch (length) {
    case LENGTH_LONG_LONG: v = (uint64_t)va_arg(*args, unsigned long long); break;
    case LENGTH_LONG: v = (uint64_t)va_arg(*args, unsigned long); break;
    case LENGTH_SIZE: v = (uint64_t)va_arg(*args, size_t); break;
    case LENGTH_INT: v = (uint64_t)va_arg(*args, unsigned); break;
  }
  append_u64_fmt(builder, v, base, upper, false, width, zero);
}

static void append_counted(MsStrBuild *builder, va_list *args) {
  int length = va_arg(*args, int);
  const char *text = va_arg(*args, const char *);
  if (length > 0) ms_strbuild_append(builder, ms_span_of((const uint8_t *)text, (size_t)length));
}

/* Formats the verb at `format` (just past the `%`); returns the characters it used. */
static size_t append_verb(MsStrBuild *builder, const char *format, va_list *args) {
  if (format[0] == '.' && format[1] == '*' && format[2] == 's') {
    append_counted(builder, args);
    return 3;
  }
  size_t used = 0;
  bool zero = false;
  size_t width = 0;
  if (format[used] == '0') {
    zero = true;
    used++;
  }
  while (format[used] >= '0' && format[used] <= '9') {
    if (width < 1024) width = width * 10 + (size_t)(format[used] - '0');
    used++;
  }
  Length length = LENGTH_INT;
  if (format[used] == 'z') {
    length = LENGTH_SIZE;
    used++;
  } else if (format[used] == 'l' && format[used + 1] == 'l') {
    length = LENGTH_LONG_LONG;
    used += 2;
  } else if (format[used] == 'l') {
    length = LENGTH_LONG;
    used++;
  }
  switch (format[used]) {
    case 'u': append_unsigned(builder, args, length, 10, false, width, zero); break;
    case 'x': append_unsigned(builder, args, length, 16, false, width, zero); break;
    case 'X': append_unsigned(builder, args, length, 16, true, width, zero); break;
    case 'd':
    case 'i': append_signed(builder, args, length, width, zero); break;
    case 'c': ms_strbuild_append_byte(builder, (uint8_t)va_arg(*args, int)); break;
    case 's': ms_strbuild_append_text(builder, va_arg(*args, const char *)); break;
    default: ms_strbuild_append_byte(builder, '%'); return 0;
  }
  return used + 1;
}

void ms_strbuild_printf(MsStrBuild *builder, const char *format, ...) {
  va_list args;
  va_start(args, format);
  ms_strbuild_vprintf(builder, format, args);
  va_end(args);
}

void ms_strbuild_vprintf(MsStrBuild *builder, const char *format, va_list args) {
  va_list copy;
  va_copy(copy, args);
  while (*format != '\0') {
    if (*format != '%') {
      const char *run = format;
      while (*format != '\0' && *format != '%') format++;
      sb_push_bytes(builder, run, (size_t)(format - run));
      continue;
    }
    format++;
    switch (*format) {
      case '%':
        sb_push_byte(builder, '%');
        format++;
        continue;
      case 's': {
        const char *s = va_arg(copy, const char *);
        sb_push_bytes(builder, s, __builtin_strlen(s));
        format++;
        continue;
      }
      case 'u':
        append_u64_dec(builder, (uint64_t)va_arg(copy, unsigned));
        format++;
        continue;
      case 'd': {
        const int64_t v = (int64_t)va_arg(copy, int);
        if (v < 0) {
          sb_push_byte(builder, '-');
          append_u64_dec(builder, (uint64_t)(-(v + 1)) + 1u);
        } else {
          append_u64_dec(builder, (uint64_t)v);
        }
        format++;
        continue;
      }
      case 'c':
        sb_push_byte(builder, (uint8_t)va_arg(copy, int));
        format++;
        continue;
      default: break;
    }
    format += append_verb(builder, format, &copy);
  }
  va_end(copy);
}

/* ---- Merged from src/base/message.c ---- */
/* Owns message construction: joins parts and numbers into arena text. */

MsSpan ms_message_from_builder(MsArena *arena, const MsStrBuild *builder) {
  return ms_arena_copy(arena, ms_strbuild_span(builder));
}

MsSpan ms_message_take_builder(MsArena *arena, MsStrBuild *builder) {
  const MsSpan text = ms_message_from_builder(arena, builder);
  ms_strbuild_free(builder);
  return text;
}

MsSpan ms_message_join(MsArena *arena, const MsSpan *parts, size_t count) {
  size_t total = 0;
  for (size_t index = 0; index < count; index++) total += parts[index].len;
  if (total == 0) return ms_span_of(NULL, 0);
  uint8_t *dst = ms_arena_alloc(arena, total, 1);
  size_t at = 0;
  for (size_t index = 0; index < count; index++) {
    if (parts[index].len != 0) {
      __builtin_memcpy(dst + at, parts[index].ptr, parts[index].len);
      at += parts[index].len;
    }
  }
  return ms_span_of(dst, total);
}

MsSpan ms_message_lowered(MsArena *arena, MsSpan text) {
  if (text.len == 0) return ms_span_of(NULL, 0);
  uint8_t *dst = ms_arena_alloc(arena, text.len, 1);
  for (size_t i = 0; i < text.len; i++) dst[i] = ms_ascii_to_lower(text.ptr[i]);
  return ms_span_of(dst, text.len);
}

static void append_conversion(MsStrBuild *builder, char conversion, va_list *arguments) {
  switch (conversion) {
    case 's': ms_strbuild_append_text(builder, va_arg(*arguments, const char *)); return;
    case 'S': ms_strbuild_append(builder, *va_arg(*arguments, const MsSpan *)); return;
    case 'd': ms_strbuild_append_i64(builder, va_arg(*arguments, int64_t)); return;
    case 'z': ms_strbuild_append_u64(builder, va_arg(*arguments, size_t)); return;
    case 'u': ms_strbuild_append_u64(builder, va_arg(*arguments, unsigned)); return;
    case 'c': ms_strbuild_append_byte(builder, (uint8_t)va_arg(*arguments, int)); return;
    default: ms_strbuild_append_byte(builder, (uint8_t)conversion); return;
  }
}

MsSpan ms_message_vformat(MsArena *arena, const char *format, va_list arguments) {
  MsStrBuild builder = ms_strbuild_new();
  va_list cursor;
  va_copy(cursor, arguments);
  MsSpan text = ms_span_of_text(format);
  size_t index = 0;
  while (index < text.len) {
    size_t percent = 0;
    if (!ms_span_find_byte(ms_span_of(text.ptr + index, text.len - index), '%', &percent)) {
      ms_strbuild_append(&builder, ms_span_of(text.ptr + index, text.len - index));
      break;
    }
    if (percent > 0) {
      ms_strbuild_append(&builder, ms_span_of(text.ptr + index, percent));
      index += percent;
    }
    if (index + 1 == text.len) {
      ms_strbuild_append_byte(&builder, '%');
      break;
    }
    append_conversion(&builder, (char)text.ptr[index + 1], &cursor);
    index += 2;
  }
  va_end(cursor);
  return ms_message_take_builder(arena, &builder);
}

MsSpan ms_message_format_(MsArena *arena, const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  MsSpan message = ms_message_vformat(arena, format, arguments);
  va_end(arguments);
  return message;
}
