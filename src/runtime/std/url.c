/* runtime/std/url.c: the URL handle of the HTTP client (parse, resolve, clone, read a part), the only code that calls
 * libcurl's URL API. The standard library holds the handle as an `extern type` and passes parts as plain integers, so it
 * never names a curl function, type or constant. */
#include <curl/curl.h>
#include <string.h>
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/string.h"
#include "base/utf8.h"
#include "runtime/std/fail.h"

/* The parts a caller may ask for, in the order of `UrlPart` in internal/http/url.ms. */
enum { PART_URL, PART_SCHEME, PART_HOST, PART_PORT, PART_PATH, PART_QUERY, PART_COUNT };

typedef struct UrlHandle {
  MsObj header;
  CURLU *url;
} UrlHandle;

static CURLU *url_of(const MsObj *h) { return ((const UrlHandle *)h)->url; }

static void url_drop(MsObj *o) {
  UrlHandle *h = (UrlHandle *)o;
  curl_url_cleanup(h->url);
  ms_free(h);
}

static MsObj *url_new(CURLU *url);

static MsObj *url_clone(MsObj *o) { return url_new(curl_url_dup(((UrlHandle *)o)->url)); }

static MsObj *url_new(CURLU *url) {
  UrlHandle *h = ms_alloc_zeroed(sizeof *h);
  h->header.clone = url_clone;
  h->header.drop = url_drop;
  h->url = url;
  return &h->header;
}

static CURLUPart curl_part(int64_t part) {
  switch (part) {
    case PART_SCHEME: return CURLUPART_SCHEME;
    case PART_HOST: return CURLUPART_HOST;
    case PART_PORT: return CURLUPART_PORT;
    case PART_PATH: return CURLUPART_PATH;
    case PART_QUERY: return CURLUPART_QUERY;
    default: return CURLUPART_URL;
  }
}

/* The text of `part`, or "" when absent or not UTF-8. */
static MsString part_text(CURLU *url, int64_t part, bool default_port) {
  char *text = NULL;
  const unsigned flags = default_port ? CURLU_DEFAULT_PORT : 0;
  if (curl_url_get(url, curl_part(part), &text, flags) != CURLUE_OK || text == NULL) return ms_string_empty();
  const MsSpan span = ms_span_of_text(text);
  const MsString out = ms_utf8_is_valid(span.ptr, span.len) ? ms_string_from_span(span) : ms_string_empty();
  curl_free(text);
  return out;
}

/* The handle when `url` is http or https, else NULL; takes ownership of `url`. */
static MsObj *http_handle(CURLU *url) {
  MsString scheme = part_text(url, PART_SCHEME, false);
  const bool http =
      ms_span_is_text(ms_string_span(&scheme), "http") || ms_span_is_text(ms_string_span(&scheme), "https");
  ms_string_release(&scheme);
  if (http) return url_new(url);
  curl_url_cleanup(url);
  return NULL;
}

/* Sets the whole URL of `url` from `text` with `flags`; false on a NUL byte or a malformed text. */
static bool set_text(CURLU *url, MsSpan text, unsigned flags) {
  if (ms_span_has_byte(text, 0)) return false;
  char *copy = ms_alloc(text.len + 1);
  memcpy(copy, text.ptr, text.len);
  copy[text.len] = '\0';
  const bool ok = curl_url_set(url, CURLUPART_URL, copy, flags) == CURLUE_OK;
  ms_free(copy);
  return ok;
}

static uint8_t finish(MsObj *handle, MsObj **out, MsErr *err) {
  if (handle == NULL) return ms_fail_status_finish(MS_STATUS_INVALID_INPUT, err);
  *out = handle;
  return MS_STATUS_OK;
}

uint8_t ms_url_parse(const MsString *text, MsObj **out, MsErr *err) {
  CURLU *url = curl_url();
  if (url == NULL || ms_string_span(text).len == 0) {
    curl_url_cleanup(url);
    return finish(NULL, out, err);
  }
  if (!set_text(url, ms_string_span(text), CURLU_PATH_AS_IS)) {
    curl_url_cleanup(url);
    return finish(NULL, out, err);
  }
  return finish(http_handle(url), out, err);
}

uint8_t ms_url_resolve(const MsObj *base, const MsBytes *location, MsObj **out, MsErr *err) {
  CURLU *url = curl_url_dup(url_of(base));
  if (url == NULL) return finish(NULL, out, err);
  if (!set_text(url, ms_bytes_span(location), 0)) {
    curl_url_cleanup(url);
    return finish(NULL, out, err);
  }
  return finish(http_handle(url), out, err);
}

MsObj *ms_url_clone(const MsObj *url) { return url_new(curl_url_dup(url_of(url))); }

void ms_url_part(const MsObj *url, int64_t part, uint8_t default_port, MsString *out) {
  *out = part_text(url_of(url), part, default_port != 0);
}
