/* runtime/std/regex.c: the regular-expression engine of @std/regex, the only code that calls PCRE2. The standard library
 * holds a compiled pattern as a `Regex` and a match buffer as a `RegexScratch`, both opaque handles, and reads offsets as
 * plain numbers, so it never names a PCRE2 function, type or constant. */
#ifndef PCRE2_CODE_UNIT_WIDTH
#define PCRE2_CODE_UNIT_WIDTH 8
#endif
#include <pcre2.h>
#include <stdatomic.h>
#include <string.h>
#include "abi/abi.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/string.h"
#include "base/utf8.h"
#include "runtime/std/fail.h"

enum {
  COMPILE_OPTIONS = PCRE2_UTF | PCRE2_UCP | PCRE2_DOLLAR_ENDONLY | PCRE2_NEVER_BACKSLASH_C,
  MATCH_LIMIT = 10000000,
  DEPTH_LIMIT = 250000,
  HEAP_LIMIT = 32768,
  MESSAGE_MAX = 160,
  /* `code` of an MsRegexFailure when the failure is not a PCRE2 error code. */
  BUILD_BACKREFERENCE = -2,
  /* The `ms_regex_exec` results. */
  EXEC_NONE = 0,
  EXEC_MATCH = 1,
  EXEC_BUDGET = -1,
  EXEC_FAILED = -2
};

typedef struct ReState {
  MsObj header;
  pcre2_general_context *gen;
  pcre2_code *code;
  pcre2_match_context *ctx;
  int64_t slots;
  _Atomic uintptr_t cache;
  _Atomic uint32_t refs;
} ReState;

static void *re_alloc(PCRE2_SIZE n, void *unused) {
  (void)unused;
  return ms_alloc(n);
}

static void re_free(void *p, void *unused) {
  (void)unused;
  ms_free(p);
}

static MsObj *re_clone(MsObj *o) {
  atomic_fetch_add_explicit(&((ReState *)o)->refs, 1, memory_order_relaxed);
  return o;
}

static void re_drop(MsObj *o) {
  ReState *s = (ReState *)o;
  if (atomic_fetch_sub_explicit(&s->refs, 1, memory_order_acq_rel) != 1) return;
  pcre2_match_data *cache = (pcre2_match_data *)atomic_load_explicit(&s->cache, memory_order_relaxed);
  if (cache != NULL) pcre2_match_data_free(cache);
  pcre2_match_context_free(s->ctx);
  pcre2_code_free(s->code);
  pcre2_general_context_free(s->gen);
  ms_free(s);
}

static ReState *state_of(const MsObj *re) { return (ReState *)(uintptr_t)re; }

static MsString engine_message(int code) {
  PCRE2_UCHAR text[MESSAGE_MAX];
  if (pcre2_get_error_message(code, text, sizeof text) < 0) return ms_string_static(ms_span_of_text("invalid pattern"));
  const MsSpan span = ms_span_of_text((const char *)text);
  return ms_utf8_is_valid(span.ptr, span.len) ? ms_string_from_span(span)
                                              : ms_string_static(ms_span_of_text("invalid pattern"));
}

/* Compiles `pattern` and wraps it with its match limits. On failure `failure` holds PCRE2's code, the byte offset of the
 * cause and its message (or a BUILD_* code), and the status is MS_STATUS_INVALID_DATA. */
uint8_t ms_regex_compile(const MsBytes *pattern, MsRegexFailure *failure, MsObj **out, MsErr *err) {
  pcre2_general_context *gen = pcre2_general_context_create(re_alloc, re_free, NULL);
  pcre2_compile_context *options = pcre2_compile_context_create(gen);
  pcre2_set_newline(options, PCRE2_NEWLINE_LF);
  int code = 0;
  PCRE2_SIZE offset = 0;
  const MsSpan text = ms_bytes_span(pattern);
  pcre2_code *compiled = pcre2_compile(text.ptr, text.len, COMPILE_OPTIONS, &code, &offset, options);
  pcre2_compile_context_free(options);
  if (compiled == NULL) {
    pcre2_general_context_free(gen);
    *failure = (MsRegexFailure){.code = code, .offset = (int64_t)offset, .message = engine_message(code)};
    return ms_fail_status_finish(MS_STATUS_INVALID_DATA, err);
  }
  uint32_t backrefs = 0, captures = 0;
  (void)pcre2_pattern_info(compiled, PCRE2_INFO_BACKREFMAX, &backrefs);
  (void)pcre2_pattern_info(compiled, PCRE2_INFO_CAPTURECOUNT, &captures);
  if (backrefs != 0) {
    pcre2_code_free(compiled);
    pcre2_general_context_free(gen);
    *failure = (MsRegexFailure){.code = BUILD_BACKREFERENCE, .offset = 0, .message = ms_string_empty()};
    return ms_fail_status_finish(MS_STATUS_INVALID_DATA, err);
  }
  pcre2_match_context *ctx = pcre2_match_context_create(gen);
  pcre2_set_match_limit(ctx, MATCH_LIMIT);
  pcre2_set_depth_limit(ctx, DEPTH_LIMIT);
  pcre2_set_heap_limit(ctx, HEAP_LIMIT);
  ReState *state = ms_alloc(sizeof *state);
  *state = (ReState){.header = {.clone = re_clone, .drop = re_drop},
                     .gen = gen,
                     .code = compiled,
                     .ctx = ctx,
                     .slots = (int64_t)captures + 1,
                     .refs = 1};
  atomic_init(&state->cache, 0);
  *out = &state->header;
  return MS_STATUS_OK;
}

/* The number of capture slots, group 0 included. */
uint64_t ms_regex_slots(const MsObj *re) { return (uint64_t)state_of(re)->slots; }

/* The name of capture group `group`, "" when it has none. */
void ms_regex_group_name(const MsObj *re, uint64_t group, MsString *out) {
  const ReState *s = state_of(re);
  uint32_t count = 0, size = 0;
  const uint8_t *table = NULL;
  (void)pcre2_pattern_info(s->code, PCRE2_INFO_NAMECOUNT, &count);
  (void)pcre2_pattern_info(s->code, PCRE2_INFO_NAMEENTRYSIZE, &size);
  (void)pcre2_pattern_info(s->code, PCRE2_INFO_NAMETABLE, &table);
  *out = ms_string_empty();
  if (count == 0 || size <= 2 || table == NULL) return;
  for (uint32_t i = 0; i < count; i++) {
    const uint8_t *entry = table + (size_t)i * size;
    if ((((uint64_t)entry[0] << 8) | entry[1]) != group) continue;
    const MsSpan name = ms_span_of_text((const char *)entry + 2);
    if (ms_utf8_is_valid(name.ptr, name.len)) *out = ms_string_from_span(name);
    return;
  }
}

/* A match buffer of one pattern. It holds a reference to the pattern and, when dropped, parks its buffer in the
 * pattern's one-slot cache for the next scan (or frees it when the slot is taken). */
typedef struct Scratch {
  MsObj header;
  MsObj *re;
  pcre2_match_data *data;
} Scratch;

static void scratch_drop(MsObj *o) {
  Scratch *scratch = (Scratch *)o;
  ReState *s = state_of(scratch->re);
  uintptr_t expected = 0;
  if (!atomic_compare_exchange_strong_explicit(&s->cache, &expected, (uintptr_t)scratch->data, memory_order_release,
                                               memory_order_relaxed)) {
    pcre2_match_data_free(scratch->data);
  }
  scratch->re->drop(scratch->re);
  ms_free(scratch);
}

MsObj *ms_regex_scratch(const MsObj *re) {
  ReState *s = state_of(re);
  pcre2_match_data *data = (pcre2_match_data *)atomic_exchange_explicit(&s->cache, 0, memory_order_acquire);
  if (data == NULL) data = pcre2_match_data_create((uint32_t)s->slots, s->gen);
  Scratch *scratch = ms_alloc_zeroed(sizeof *scratch);
  scratch->header.drop = scratch_drop;
  scratch->re = ((MsObj *)(uintptr_t)re)->clone((MsObj *)(uintptr_t)re);
  scratch->data = data;
  return &scratch->header;
}

/* Searches `subject` from byte `start` into `scratch`: 1 match, 0 none, -1 over the match budget, -2 engine failure. */
int64_t ms_regex_exec(const MsObj *re, const MsObj *scratch, const MsBytes *subject, uint64_t start) {
  const ReState *s = state_of(re);
  const MsSpan text = ms_bytes_span(subject);
  const int rc =
      pcre2_match(s->code, text.ptr, text.len, start, PCRE2_NO_UTF_CHECK, ((const Scratch *)scratch)->data, s->ctx);
  if (rc >= 0) return EXEC_MATCH;
  if (rc == PCRE2_ERROR_NOMATCH) return EXEC_NONE;
  const bool budget = rc == PCRE2_ERROR_MATCHLIMIT || rc == PCRE2_ERROR_DEPTHLIMIT || rc == PCRE2_ERROR_HEAPLIMIT ||
                      rc == PCRE2_ERROR_NOMEMORY;
  return budget ? EXEC_BUDGET : EXEC_FAILED;
}

/* Offset `slot` of the last match (start of group n at 2n, end at 2n+1), or UINT64_MAX when the group did not take part. */
uint64_t ms_regex_offset(const MsObj *scratch, uint64_t slot) {
  const PCRE2_SIZE offset = pcre2_get_ovector_pointer(((const Scratch *)scratch)->data)[slot];
  return offset == PCRE2_UNSET ? UINT64_MAX : (uint64_t)offset;
}

/* Fills `out` (a list of UInt) with the offsets of the last match, two per group, as many as it has room for. */
void ms_regex_copy_slots(const MsObj *scratch, MsList *out) {
  const PCRE2_SIZE *vector = pcre2_get_ovector_pointer(((const Scratch *)scratch)->data);
  for (size_t i = 0; i < out->len; i++) {
    const uint64_t offset = vector[i] == PCRE2_UNSET ? UINT64_MAX : (uint64_t)vector[i];
    memcpy(out->ptr + i * sizeof offset, &offset, sizeof offset);
  }
}
