/* Owns message construction: joins parts and numbers into arena text. */
#include "base/message.h"

#include "base/chars.h"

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
  for (size_t index = 0; index < count; index++) {
    total += parts[index].len;
  }
  if (total == 0) {
    return ms_span_of(NULL, 0);
  }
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
  if (text.len == 0) {
    return ms_span_of(NULL, 0);
  }
  uint8_t *dst = ms_arena_alloc(arena, text.len, 1);
  for (size_t i = 0; i < text.len; i++) {
    dst[i] = ms_ascii_to_lower(text.ptr[i]);
  }
  return ms_span_of(dst, text.len);
}

static void append_conversion(MsStrBuild *builder, char conversion, va_list *arguments) {
  switch (conversion) {
  case 's':
    ms_strbuild_append_text(builder, va_arg(*arguments, const char *));
    return;
  case 'S':
    ms_strbuild_append(builder, *va_arg(*arguments, const MsSpan *));
    return;
  case 'z':
    ms_strbuild_append_u64(builder, va_arg(*arguments, size_t));
    return;
  case 'u':
    ms_strbuild_append_u64(builder, va_arg(*arguments, unsigned));
    return;
  case 'c':
    ms_strbuild_append_byte(builder, (uint8_t)va_arg(*arguments, int));
    return;
  default:
    ms_strbuild_append_byte(builder, (uint8_t)conversion);
    return;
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
