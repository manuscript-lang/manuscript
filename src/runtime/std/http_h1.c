/* runtime/std/http_h1.c: request heads (RFC 9112 section 3 and 5, strict) and the framing decisions of the server. */
#include "runtime/std/http_h1.h"

#include "base/alloc.h"
#include "base/chars.h"

enum { FIELDS_INLINE = 32 }; /* fields parsed without an allocation */

/* A byte a field value may hold: VCHAR, obs-text, SP and HTAB. */
static bool is_value_byte(uint8_t b) {
  return b == '\t' || (b >= 0x20 && b != 0x7f);
}

/* Whether every byte is a value byte: eight at a time while none is below SP or DEL, then one at a time. */
static bool value_bytes(const uint8_t *bytes, size_t count) {
  const uint64_t ones = UINT64_C(0x0101010101010101);
  size_t k = 0;
  for (; k + 8 <= count; k += 8) {
    uint64_t word;
    __builtin_memcpy(&word, bytes + k, sizeof word);
    const uint64_t del = word ^ (ones * 0x7f);
    if ((((word - ones * 0x20) & ~word) | ((del - ones) & ~del)) & (ones * 0x80)) {
      break; /* a control byte, DEL or a tab in this word */
    }
  }
  for (; k < count; k++) {
    if (!is_value_byte(bytes[k])) {
      return false;
    }
  }
  return true;
}

static MsH1Parse refuse(MsH1Bad *bad, uint16_t status, const char *reason) {
  *bad = (MsH1Bad){.status = status, .reason = reason};
  return MS_H1_BAD;
}

static MsH1Parse bad_request(MsH1Bad *bad) {
  return refuse(bad, 400, "Bad Request");
}

/* The line that starts at `at`: its bytes before CRLF in *line and the offset after the LF in *next. PARTIAL when
 * the line has not ended yet; BAD for a line feed without a carriage return before it. */
static MsH1Parse take_line(MsSpan buf, size_t at, MsSpan *line, size_t *next) {
  const uint8_t *lf = __builtin_memchr(buf.ptr + at, '\n', buf.len - at);
  if (lf == NULL) {
    return MS_H1_PARTIAL;
  }
  const size_t end = (size_t)(lf - buf.ptr);
  if (end == at || buf.ptr[end - 1] != '\r') {
    return MS_H1_BAD;
  }
  *line = ms_span_of(buf.ptr + at, end - 1 - at);
  *next = end + 1;
  return MS_H1_COMPLETE;
}

/* The forms of RFC 9112 3.2: origin (`/p`), absolute (`scheme://...`), asterisk, and authority for CONNECT. */
static bool target_form(MsSpan method, MsSpan target) {
  if (target.ptr[0] == '/' || (target.len == 1 && target.ptr[0] == '*') || ms_span_is_text(method, "CONNECT")) {
    return true;
  }
  size_t i = 0;
  while (i < target.len && (ms_ascii_is_alnum(target.ptr[i]) || target.ptr[i] == '+' || target.ptr[i] == '-' ||
                            target.ptr[i] == '.')) {
    i++;
  }
  return i > 0 && ms_ascii_is_alpha(target.ptr[0]) &&
         ms_span_starts_with_text(ms_span_of(target.ptr + i, target.len - i), "://");
}

/* Skips the spaces at `*i`; false when there were none. */
static bool spaces(MsSpan line, size_t *i) {
  const size_t start = *i;
  while (*i < line.len && line.ptr[*i] == ' ') {
    (*i)++;
  }
  return *i > start;
}

/* `method SP target SP HTTP/x.y`, spaces between them allowed to repeat: a version that is HTTP but not 1.0 or 1.1
 * is the only case 505 describes. The target is ASCII (RFC 3986). */
static MsH1Parse request_line(MsSpan line, MsSpan *method, MsSpan *target, uint8_t *minor, MsH1Bad *bad) {
  size_t i = 0;
  while (i < line.len && ms_header_token_byte(line.ptr[i])) {
    i++;
  }
  *method = ms_span_of(line.ptr, i);
  if (i == 0 || !spaces(line, &i)) {
    return bad_request(bad);
  }
  const size_t start = i;
  while (i < line.len && line.ptr[i] > ' ' && line.ptr[i] < 0x7f) {
    i++;
  }
  *target = ms_span_of(line.ptr + start, i - start);
  if (i == start || !spaces(line, &i) || !target_form(*method, *target)) {
    return bad_request(bad);
  }
  const MsSpan version = ms_span_of(line.ptr + i, line.len - i);
  if (!ms_span_starts_with_text(version, "HTTP/") || ms_span_has_byte(version, ' ')) {
    return bad_request(bad);
  }
  const bool digits = version.len == 8 && ms_ascii_is_digit(version.ptr[5]) && version.ptr[6] == '.' &&
                      ms_ascii_is_digit(version.ptr[7]);
  if (digits && version.ptr[5] == '0') {
    return bad_request(bad);
  }
  if (!digits || version.ptr[5] != '1' || version.ptr[7] > '1') {
    return refuse(bad, 505, "HTTP Version Not Supported");
  }
  *minor = (uint8_t)(version.ptr[7] - '0');
  return MS_H1_COMPLETE;
}

/* `name: value` with optional blanks around the value; obsolete line folding and a blank before the colon are
 * refused (RFC 9112 5.1, 5.2). */
static bool field_line(MsSpan line, MsHeaderField *field) {
  size_t i = 0;
  while (i < line.len && ms_header_token_byte(line.ptr[i])) {
    i++;
  }
  if (i == 0 || i == line.len || line.ptr[i] != ':') {
    return false;
  }
  size_t start = i + 1;
  size_t end = line.len;
  while (start < end && (line.ptr[start] == ' ' || line.ptr[start] == '\t')) {
    start++;
  }
  while (end > start && (line.ptr[end - 1] == ' ' || line.ptr[end - 1] == '\t')) {
    end--;
  }
  if (!value_bytes(line.ptr + start, end - start)) {
    return false;
  }
  *field = (MsHeaderField){.name = ms_span_of(line.ptr, i), .value = ms_span_of(line.ptr + start, end - start)};
  return true;
}

typedef struct Fields {
  MsHeaderField inline_fields[FIELDS_INLINE];
  MsHeaderField *ptr;
  size_t len;
  size_t cap;
} Fields;

static void fields_push(Fields *fields, MsHeaderField field) {
  if (fields->len == fields->cap) {
    MsHeaderField *grown = ms_alloc(fields->cap * 2 * sizeof *grown);
    __builtin_memcpy(grown, fields->ptr, fields->len * sizeof *grown);
    if (fields->ptr != fields->inline_fields) {
      ms_free(fields->ptr);
    }
    fields->ptr = grown;
    fields->cap *= 2;
  }
  fields->ptr[fields->len++] = field;
}

/* The head, line by line; `fields` collects the field lines. */
static MsH1Parse parse_head(MsSpan buf, size_t limit, MsSpan *method, MsSpan *target, uint8_t *minor,
                            Fields *fields, size_t *length, MsH1Bad *bad) {
  MsSpan line = {0};
  size_t at = 0;
  while (at < buf.len && (buf.ptr[at] == '\r' || buf.ptr[at] == '\n')) {
    at++; /* empty lines before the request line are ignored (RFC 9112 2.2) */
  }
  MsH1Parse step = take_line(buf, at, &line, &at);
  if (step != MS_H1_COMPLETE) {
    return step == MS_H1_BAD ? bad_request(bad) : MS_H1_PARTIAL;
  }
  if (request_line(line, method, target, minor, bad) == MS_H1_BAD) {
    return MS_H1_BAD;
  }
  for (;;) {
    step = take_line(buf, at, &line, &at);
    if (step != MS_H1_COMPLETE) {
      return step == MS_H1_BAD ? bad_request(bad) : MS_H1_PARTIAL;
    }
    if (at > limit) {
      return refuse(bad, 431, "Request Header Fields Too Large");
    }
    if (line.len == 0) {
      *length = at;
      return MS_H1_COMPLETE;
    }
    MsHeaderField field;
    if (!field_line(line, &field)) {
      return bad_request(bad);
    }
    fields_push(fields, field);
  }
}

MsH1Parse ms_h1_parse_request(MsSpan buf, size_t limit, MsH1Request *out, MsH1Bad *bad) {
  Fields fields; /* the inline array is written before it is read */
  fields.ptr = fields.inline_fields;
  fields.len = 0;
  fields.cap = FIELDS_INLINE;
  MsSpan method = {0};
  MsSpan target = {0};
  uint8_t minor = 0;
  size_t length = 0;
  MsH1Parse result = parse_head(buf, limit, &method, &target, &minor, &fields, &length, bad);
  if (result == MS_H1_PARTIAL && buf.len > limit) {
    result = refuse(bad, 431, "Request Header Fields Too Large");
  }
  if (result == MS_H1_COMPLETE) {
    *out = (MsH1Request){.method = ms_string_from_span(method),
                         .target = ms_string_from_span(target),
                         .minor = minor,
                         .fields = ms_headers_from_received(fields.ptr, fields.len),
                         .length = length};
  }
  if (fields.ptr != fields.inline_fields) {
    ms_free(fields.ptr);
  }
  return result;
}

void ms_h1_request_release(MsH1Request *request) {
  ms_string_release(&request->method);
  ms_string_release(&request->target);
  ms_headers_free(request->fields);
  request->fields = NULL;
}
