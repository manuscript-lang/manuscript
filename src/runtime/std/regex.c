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
  pcre2_general_context *gen;
  pcre2_code *code;
  pcre2_match_context *ctx;
  int64_t slots;
  uint32_t name_count;
  uint32_t name_entry_size;
  const uint8_t *name_table;
  bool jit;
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

void *ms_regex_retain(void *o) {
  if (o == NULL) return NULL;
  atomic_fetch_add_explicit(&((ReState *)o)->refs, 1, memory_order_relaxed);
  return o;
}

void ms_regex_free(void *o) {
  if (o == NULL) return;
  ReState *s = (ReState *)o;
  if (atomic_fetch_sub_explicit(&s->refs, 1, memory_order_acq_rel) != 1) return;
  pcre2_match_data *cache = (pcre2_match_data *)atomic_load_explicit(&s->cache, memory_order_relaxed);
  if (cache != NULL) pcre2_match_data_free(cache);
  pcre2_match_context_free(s->ctx);
  pcre2_code_free(s->code);
  pcre2_general_context_free(s->gen);
  ms_free(s);
}

static MsString engine_message(int code) {
  PCRE2_UCHAR text[MESSAGE_MAX];
  if (pcre2_get_error_message(code, text, sizeof text) < 0) return ms_string_static(ms_span_of_text("invalid pattern"));
  const MsSpan span = ms_span_of_text((const char *)text);
  return ms_utf8_is_valid(span.ptr, span.len) ? ms_string_from_span(span)
                                              : ms_string_static(ms_span_of_text("invalid pattern"));
}

/* Compiles `pattern` and wraps it with its match limits. On failure fills `failure` and returns NULL. */
void *ms_regex_compile(const MsBytes *pattern, MsRegexFailure *failure) {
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
    return NULL;
  }
  uint32_t backrefs = 0, captures = 0;
  (void)pcre2_pattern_info(compiled, PCRE2_INFO_BACKREFMAX, &backrefs);
  (void)pcre2_pattern_info(compiled, PCRE2_INFO_CAPTURECOUNT, &captures);
  if (backrefs != 0) {
    pcre2_code_free(compiled);
    pcre2_general_context_free(gen);
    *failure = (MsRegexFailure){.code = BUILD_BACKREFERENCE, .offset = 0, .message = ms_string_empty()};
    return NULL;
  }
  pcre2_match_context *ctx = pcre2_match_context_create(gen);
  pcre2_set_match_limit(ctx, MATCH_LIMIT);
  pcre2_set_depth_limit(ctx, DEPTH_LIMIT);
  pcre2_set_heap_limit(ctx, HEAP_LIMIT);
  uint32_t name_count = 0, name_entry_size = 0;
  const uint8_t *name_table = NULL;
  (void)pcre2_pattern_info(compiled, PCRE2_INFO_NAMECOUNT, &name_count);
  (void)pcre2_pattern_info(compiled, PCRE2_INFO_NAMEENTRYSIZE, &name_entry_size);
  (void)pcre2_pattern_info(compiled, PCRE2_INFO_NAMETABLE, &name_table);
  const bool jit = pcre2_jit_compile(compiled, PCRE2_JIT_COMPLETE) == 0;
  ReState *state = ms_alloc(sizeof *state);
  *state = (ReState){.gen = gen,
                     .code = compiled,
                     .ctx = ctx,
                     .slots = (int64_t)captures + 1,
                     .name_count = name_count,
                     .name_entry_size = name_entry_size,
                     .name_table = name_table,
                     .jit = jit,
                     .refs = 1};
  atomic_init(&state->cache, 0);
  return state;
}

/* The number of capture slots, group 0 included. */
uint64_t ms_regex_slots(void *re) { return (uint64_t)((const ReState *)re)->slots; }

/* The name of capture group `group`, "" when it has none. */
void ms_regex_group_name(void *re, uint64_t group, MsString *out) {
  const ReState *s = (const ReState *)re;
  *out = ms_string_empty();
  if (s->name_count == 0 || s->name_entry_size <= 2 || s->name_table == NULL) return;
  for (uint32_t i = 0; i < s->name_count; i++) {
    const uint8_t *entry = s->name_table + (size_t)i * s->name_entry_size;
    if ((((uint64_t)entry[0] << 8) | entry[1]) != group) continue;
    const MsSpan name = ms_span_of_text((const char *)entry + 2);
    if (ms_utf8_is_valid(name.ptr, name.len)) *out = ms_string_from_span(name);
    return;
  }
}

/* Borrows the pattern's cached match buffer (or allocates one) with zero wrapper allocation. */
void *ms_regex_scratch_take(void *re) {
  ReState *s = (ReState *)re;
  pcre2_match_data *data = (pcre2_match_data *)atomic_exchange_explicit(&s->cache, 0, memory_order_acquire);
  if (data == NULL) data = pcre2_match_data_create((uint32_t)s->slots, s->gen);
  return data;
}

/* Returns a match buffer to the pattern's one-slot cache (or frees it when the slot is taken). */
void ms_regex_scratch_put(void *owner, void *data) {
  if (data == NULL) return;
  ReState *s = (ReState *)owner;
  uintptr_t expected = 0;
  if (!atomic_compare_exchange_strong_explicit(&s->cache, &expected, (uintptr_t)data, memory_order_release,
                                               memory_order_relaxed)) {
    pcre2_match_data_free((pcre2_match_data *)data);
  }
}

/* Searches `subject` from byte `start` into `data`: 1 match (writing group-0 bounds to `match_start`/`match_end`),
 * 0 none, -1 over the match budget, -2 engine failure. */
int64_t ms_regex_exec(void *re, void *data, const MsBytes *subject, uint64_t start, uint64_t *match_start,
                      uint64_t *match_end) {
  const ReState *s = (const ReState *)re;
  const MsSpan text = ms_bytes_span(subject);
  const int rc =
      s->jit && text.ptr != NULL && start <= text.len
          ? pcre2_jit_match(s->code, text.ptr, text.len, start, 0, (pcre2_match_data *)data, s->ctx)
          : pcre2_match(s->code, text.ptr, text.len, start, PCRE2_NO_UTF_CHECK, (pcre2_match_data *)data, s->ctx);
  if (rc >= 0) {
    const PCRE2_SIZE *v = pcre2_get_ovector_pointer((pcre2_match_data *)data);
    *match_start = v[0] == PCRE2_UNSET ? UINT64_MAX : (uint64_t)v[0];
    *match_end = v[1] == PCRE2_UNSET ? UINT64_MAX : (uint64_t)v[1];
    return EXEC_MATCH;
  }
  if (rc == PCRE2_ERROR_NOMATCH) return EXEC_NONE;
  const bool budget = rc == PCRE2_ERROR_MATCHLIMIT || rc == PCRE2_ERROR_DEPTHLIMIT || rc == PCRE2_ERROR_HEAPLIMIT ||
                      rc == PCRE2_ERROR_JIT_STACKLIMIT || rc == PCRE2_ERROR_NOMEMORY;
  return budget ? EXEC_BUDGET : EXEC_FAILED;
}

/* Fills `out` (a list of UInt) with the offsets of the last match, two per group, as many as it has room for. */
void ms_regex_copy_slots(void *data, MsList *out) {
  _Static_assert(sizeof(PCRE2_SIZE) == sizeof(uint64_t) && PCRE2_UNSET == UINT64_MAX,
                 "ms_regex_copy_slots assumes 64-bit PCRE2_SIZE");
  if (out->len == 0) return;
  const PCRE2_SIZE *vector = pcre2_get_ovector_pointer((pcre2_match_data *)data);
  memcpy(out->ptr, vector, out->len * sizeof(uint64_t));
}
