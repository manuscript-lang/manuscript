/* runtime/std/http_h1_write.c: the writers of response heads and chunked bodies. */
#include "runtime/std/http_h1.h"

typedef struct StatusName {
  uint16_t code;
  const char *text;
} StatusName;

static const StatusName STATUS_NAMES[] = {
    {100, "Continue"},
    {101, "Switching Protocols"},
    {102, "Processing"},
    {103, "Early Hints"},
    {200, "OK"},
    {201, "Created"},
    {202, "Accepted"},
    {203, "Non-Authoritative Information"},
    {204, "No Content"},
    {205, "Reset Content"},
    {206, "Partial Content"},
    {207, "Multi-Status"},
    {208, "Already Reported"},
    {226, "IM Used"},
    {300, "Multiple Choices"},
    {301, "Moved Permanently"},
    {302, "Found"},
    {303, "See Other"},
    {304, "Not Modified"},
    {305, "Use Proxy"},
    {307, "Temporary Redirect"},
    {308, "Permanent Redirect"},
    {400, "Bad Request"},
    {401, "Unauthorized"},
    {402, "Payment Required"},
    {403, "Forbidden"},
    {404, "Not Found"},
    {405, "Method Not Allowed"},
    {406, "Not Acceptable"},
    {407, "Proxy Authentication Required"},
    {408, "Request Timeout"},
    {409, "Conflict"},
    {410, "Gone"},
    {411, "Length Required"},
    {412, "Precondition Failed"},
    {413, "Request Entity Too Large"},
    {414, "Request URI Too Long"},
    {415, "Unsupported Media Type"},
    {416, "Requested Range Not Satisfiable"},
    {417, "Expectation Failed"},
    {418, "I'm a teapot"},
    {421, "Misdirected Request"},
    {422, "Unprocessable Entity"},
    {423, "Locked"},
    {424, "Failed Dependency"},
    {425, "Too Early"},
    {426, "Upgrade Required"},
    {428, "Precondition Required"},
    {429, "Too Many Requests"},
    {431, "Request Header Fields Too Large"},
    {451, "Unavailable For Legal Reasons"},
    {500, "Internal Server Error"},
    {501, "Not Implemented"},
    {502, "Bad Gateway"},
    {503, "Service Unavailable"},
    {504, "Gateway Timeout"},
    {505, "HTTP Version Not Supported"},
    {506, "Variant Also Negotiates"},
    {507, "Insufficient Storage"},
    {508, "Loop Detected"},
    {510, "Not Extended"},
    {511, "Network Authentication Required"},
};

const char *ms_h1_status_text(uint16_t code) {
  for (size_t i = 0; i < sizeof STATUS_NAMES / sizeof STATUS_NAMES[0]; i++) {
    if (STATUS_NAMES[i].code == code) {
      return STATUS_NAMES[i].text;
    }
  }
  return "";
}

void ms_h1_status_line(MsStrBuild *out, uint16_t status) {
  const char *text = ms_h1_status_text(status);
  ms_strbuild_append_text(out, "HTTP/1.1 ");
  ms_strbuild_append_u64(out, status);
  ms_strbuild_append_byte(out, ' ');
  if (text[0] == '\0') {
    ms_strbuild_append_text(out, "status code ");
    ms_strbuild_append_u64(out, status);
  } else {
    ms_strbuild_append_text(out, text);
  }
  ms_strbuild_append_text(out, "\r\n");
}

void ms_h1_header_line(MsStrBuild *out, MsSpan name, MsSpan value) {
  ms_strbuild_append(out, name);
  ms_strbuild_append_text(out, ": ");
  ms_strbuild_append(out, value);
  ms_strbuild_append_text(out, "\r\n");
}

void ms_h1_header_number(MsStrBuild *out, MsSpan name, uint64_t n) {
  ms_strbuild_append(out, name);
  ms_strbuild_append_text(out, ": ");
  ms_strbuild_append_u64(out, n);
  ms_strbuild_append_text(out, "\r\n");
}

void ms_h1_chunk(MsStrBuild *out, MsSpan data) {
  if (data.len == 0) {
    return;
  }
  ms_strbuild_append_u64_radix(out, data.len, 16);
  ms_strbuild_append_text(out, "\r\n");
  ms_strbuild_append(out, data);
  ms_strbuild_append_text(out, "\r\n");
}

static void append_two_digits(MsStrBuild *out, int64_t value) {
  ms_strbuild_append_byte(out, (uint8_t)('0' + value / 10 % 10));
  ms_strbuild_append_byte(out, (uint8_t)('0' + value % 10));
}

static int64_t floor_div(int64_t a, int64_t b) {
  const int64_t quotient = a / b;
  return (a % b != 0 && (a < 0) != (b < 0)) ? quotient - 1 : quotient;
}

static int64_t floor_mod(int64_t a, int64_t b) { return a - floor_div(a, b) * b; }

static void format_http_date(MsStrBuild *out, int64_t unix_seconds) {
  static const char *const DAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char *const MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                       "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  const int64_t days = floor_div(unix_seconds, 86400);
  const int64_t rest = floor_mod(unix_seconds, 86400);
  const int64_t z = days + 719468;
  const int64_t era = floor_div(z, 146097);
  const int64_t doe = z - era * 146097;
  const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const int64_t mp = (5 * doy + 2) / 153;
  const int64_t day = doy - (153 * mp + 2) / 5 + 1;
  const int64_t month = mp < 10 ? mp + 3 : mp - 9;
  const int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);
  ms_strbuild_append_text(out, DAYS[floor_mod(days + 4, 7)]);
  ms_strbuild_append_text(out, ", ");
  append_two_digits(out, day);
  ms_strbuild_append_byte(out, ' ');
  ms_strbuild_append_text(out, MONTHS[month - 1]);
  ms_strbuild_append_byte(out, ' ');
  ms_strbuild_append_i64(out, year);
  ms_strbuild_append_byte(out, ' ');
  append_two_digits(out, rest / 3600);
  ms_strbuild_append_byte(out, ':');
  append_two_digits(out, rest % 3600 / 60);
  ms_strbuild_append_byte(out, ':');
  append_two_digits(out, rest % 60);
  ms_strbuild_append_text(out, " GMT");
}

/* Every response carries the date, and it changes once a second: the last text a thread formatted answers the
 * requests of the same second. */
void ms_h1_http_date(MsStrBuild *out, int64_t unix_seconds) {
  enum { DATE_MAX = 48 };
  static _Thread_local int64_t cached_seconds = -1;
  static _Thread_local size_t cached_length;
  static _Thread_local char cached_text[DATE_MAX];
  if (cached_seconds != unix_seconds) {
    MsStrBuild text = ms_strbuild_new();
    format_http_date(&text, unix_seconds);
    const MsSpan span = ms_strbuild_span(&text);
    cached_length = span.len < DATE_MAX ? span.len : 0;
    if (cached_length != 0) {
      __builtin_memcpy(cached_text, span.ptr, cached_length);
      cached_seconds = unix_seconds;
    }
    ms_strbuild_append(out, span);
    ms_strbuild_free(&text);
    return;
  }
  ms_strbuild_append(out, ms_span_of((const uint8_t *)cached_text, cached_length));
}
