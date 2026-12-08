/* runtime/std/regex_rt.c: PCRE2 compiled-pattern handle, limits, scratch cache, and match primitives. */
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "runtime/std/regex_rt.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/chars.h"
#include "base/desc.h"
#include "base/string.h"

enum { MS_RE_MATCH_LIMIT = 10000000u, MS_RE_DEPTH_LIMIT = 250000u, MS_RE_HEAP_KIB = 32768u };
struct MsRegex {
  MsObj header;
  pcre2_general_context *general;
  pcre2_code *code;
  pcre2_match_context *context;
  _Atomic uintptr_t cached;
  _Atomic uint32_t refs;
  uint32_t slots;
};

uint8_t msstd_regex_compile(const MsString *pattern, void **out, MsString *err);
int64_t ms_re_slots(const void *re);
void msstd_re_group_name(const void *re, int64_t group, MsString *out);
void *ms_re_scratch_borrow(const void *re, void **raw_out);
void ms_re_scratch_return(const void *re, void *data);
int32_t ms_re_has_match(const void *re, const uint8_t *ptr, int64_t len);
int32_t ms_re_step(const void *re, void *data, const uint8_t *ptr, int64_t len, int64_t *pos_io,
                   int64_t *prev_end_io, int64_t *s_out, int64_t *e_out);
void ms_re_copy_slots(const void *re, void *data, int64_t *slots);
void msstd_re_slice(const MsString *text, int64_t start, int64_t end, MsString *out);

static void *engine_alloc(PCRE2_SIZE size, void *u) { (void)u; return ms_alloc(size); }
static void engine_free(void *p, void *u) { (void)u; ms_free(p); }

static void cell_drop(MsObj *o) {
  MsRegex *c = (MsRegex *)o;
  if (atomic_fetch_sub(&c->refs, 1) != 1) return;
  pcre2_match_data *md = (pcre2_match_data *)atomic_load_explicit(&c->cached, memory_order_relaxed);
  if (md != NULL) pcre2_match_data_free(md);
  pcre2_match_context_free(c->context);
  pcre2_code_free(c->code);
  pcre2_general_context_free(c->general);
  ms_free(o);
}

static MsObj *cell_clone(MsObj *o) {
  atomic_fetch_add(&((MsRegex *)o)->refs, 1);
  return o;
}

static MsRegex *compile_cell(MsSpan pat, int *ce_out, PCRE2_SIZE *off_out, const char **fixed_err) {
  pcre2_general_context *gen = pcre2_general_context_create(engine_alloc, engine_free, NULL);
  pcre2_compile_context *opt = gen != NULL ? pcre2_compile_context_create(gen) : NULL;
  if (opt == NULL) {
    if (gen != NULL) pcre2_general_context_free(gen);
    *fixed_err = "out of memory at column 1";
    return NULL;
  }
  pcre2_set_newline(opt, PCRE2_NEWLINE_LF);
  const uint32_t fl = PCRE2_UTF | PCRE2_UCP | PCRE2_DOLLAR_ENDONLY | PCRE2_NEVER_BACKSLASH_C;
  PCRE2_SPTR ptr = (PCRE2_SPTR)(pat.ptr != NULL ? (const void *)pat.ptr : "");
  pcre2_code *code = pcre2_compile(ptr, pat.len, fl, ce_out, off_out, opt);
  pcre2_compile_context_free(opt);
  if (code == NULL) {
    pcre2_general_context_free(gen);
    *fixed_err = NULL;
    return NULL;
  }
  uint32_t backref = 0, captures = 0;
  pcre2_pattern_info(code, PCRE2_INFO_BACKREFMAX, &backref);
  pcre2_pattern_info(code, PCRE2_INFO_CAPTURECOUNT, &captures);
  pcre2_match_context *ctx = backref == 0 ? pcre2_match_context_create(gen) : NULL;
  if (ctx == NULL) {
    *fixed_err = backref != 0 ? "back-references and subroutine calls are not supported at column 1"
                              : "out of memory at column 1";
    pcre2_code_free(code);
    pcre2_general_context_free(gen);
    return NULL;
  }
  pcre2_set_match_limit(ctx, MS_RE_MATCH_LIMIT);
  pcre2_set_depth_limit(ctx, MS_RE_DEPTH_LIMIT);
  pcre2_set_heap_limit(ctx, MS_RE_HEAP_KIB);
  MsRegex *cell = ms_alloc(sizeof *cell);
  *cell = (MsRegex){.header = {.clone = cell_clone, .drop = cell_drop},
                    .general = gen, .code = code, .context = ctx, .refs = 1, .slots = captures + 1};
  atomic_init(&cell->cached, 0);
  return cell;
}

uint8_t msstd_regex_compile(const MsString *pattern, void **out, MsString *err) {
  const MsSpan pat = ms_string_span(pattern);
  int ce = 0; PCRE2_SIZE off = 0; const char *fixed = NULL;
  MsRegex *cell = compile_cell(pat, &ce, &off, &fixed);
  if (cell == NULL) {
    if (fixed != NULL) {
      *err = ms_string_from_span(ms_span_of_text(fixed));
    } else {
      PCRE2_UCHAR txt[160]; char buf[224];
      const char *m = pcre2_get_error_message(ce, txt, sizeof txt) >= 0 ? (const char *)txt : "invalid pattern";
      const int n = snprintf(buf, sizeof buf, "pcre2:%d:%zu:%s", ce, (size_t)off, m);
      *err = ms_string_from_span(ms_span_of((const uint8_t *)buf, n > 0 ? (size_t)n : 0));
    }
    return MS_STATUS_INVALID_DATA;
  }
  *out = cell;
  return MS_STATUS_OK;
}

MsRegex *ms_re_compile(MsSpan pattern, MsStrBuild *error) {
  int ce = 0; PCRE2_SIZE off = 0; const char *fixed = NULL;
  MsRegex *cell = compile_cell(pattern, &ce, &off, &fixed);
  if (cell == NULL && error != NULL) {
    if (fixed != NULL) {
      ms_strbuild_append_text(error, fixed);
    } else {
      PCRE2_UCHAR txt[160];
      const char *m = pcre2_get_error_message(ce, txt, sizeof txt) >= 0 ? (const char *)txt : "invalid pattern";
      size_t col = 1;
      for (size_t i = 0; i < (size_t)off && i < pattern.len; i++) {
        if (!ms_utf8_is_continuation(pattern.ptr[i])) col++;
      }
      ms_strbuild_printf(error, "%s at column %zu", m, col);
    }
  }
  return cell;
}

void ms_re_free(MsRegex *re) {
  if (re != NULL) cell_drop((MsObj *)re);
}

bool ms_re_match_span(const MsRegex *re, MsSpan text) {
  return re != NULL && ms_re_has_match(re, text.ptr, (int64_t)text.len) == 1;
}

int64_t ms_re_slots(const void *re) { return (int64_t)((const MsRegex *)re)->slots; }

void msstd_re_group_name(const void *re, int64_t group, MsString *out) {
  const MsRegex *c = re;
  uint32_t count = 0, size = 0; PCRE2_SPTR table = NULL;
  pcre2_pattern_info(c->code, PCRE2_INFO_NAMECOUNT, &count);
  pcre2_pattern_info(c->code, PCRE2_INFO_NAMEENTRYSIZE, &size);
  pcre2_pattern_info(c->code, PCRE2_INFO_NAMETABLE, &table);
  for (uint32_t k = 0; k < count; k++) {
    const uint8_t *e = table + (size_t)k * size;
    if ((int64_t)(e[0] << 8 | e[1]) == group) {
      *out = ms_string_from_span(ms_span_of_text((const char *)(e + 2)));
      return;
    }
  }
  *out = ms_string_empty();
}

void *ms_re_scratch_borrow(const void *re, void **raw_out) {
  MsRegex *c = (MsRegex *)(uintptr_t)re;
  if (raw_out != NULL) *raw_out = c;
  pcre2_match_data *md = (pcre2_match_data *)atomic_exchange_explicit(&c->cached, 0, memory_order_acquire);
  return md != NULL ? md : pcre2_match_data_create(c->slots, c->general);
}

void ms_re_scratch_return(const void *re, void *data) {
  if (re == NULL || data == NULL) return;
  MsRegex *c = (MsRegex *)(uintptr_t)re;
  uintptr_t expected = 0;
  if (!atomic_compare_exchange_strong_explicit(&c->cached, &expected, (uintptr_t)data, memory_order_release,
                                               memory_order_relaxed))
    pcre2_match_data_free((pcre2_match_data *)data);
}

static int32_t run_match(const MsRegex *c, pcre2_match_data *md, const uint8_t *ptr, size_t len, size_t start) {
  PCRE2_SPTR p = (PCRE2_SPTR)(ptr != NULL ? (const void *)ptr : "");
  const int rc = pcre2_match(c->code, p, len, start, PCRE2_NO_UTF_CHECK, md, c->context);
  if (rc >= 0) return 1;
  if (rc == PCRE2_ERROR_NOMATCH) return 0;
  return (rc == PCRE2_ERROR_MATCHLIMIT || rc == PCRE2_ERROR_DEPTHLIMIT || rc == PCRE2_ERROR_HEAPLIMIT ||
          rc == PCRE2_ERROR_NOMEMORY) ? -1 : -2;
}

int32_t ms_re_has_match(const void *re, const uint8_t *ptr, int64_t len) {
  void *md = ms_re_scratch_borrow(re, NULL);
  if (md == NULL) return -1;
  const int32_t rc = run_match((const MsRegex *)re, (pcre2_match_data *)md, ptr, (size_t)len, 0);
  ms_re_scratch_return(re, md);
  return rc;
}

int32_t ms_re_step(const void *re, void *data, const uint8_t *ptr, int64_t len, int64_t *pos_io,
                   int64_t *prev_end_io, int64_t *s_out, int64_t *e_out) {
  const MsRegex *c = re;
  pcre2_match_data *md = data;
  size_t pos = (size_t)*pos_io, ulen = (size_t)len;
  while (pos <= ulen) {
    const int32_t rc = run_match(c, md, ptr, ulen, pos);
    if (rc != 1) return rc;
    const PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
    const size_t s = ov[0], e = ov[1];
    const bool accept = e != pos || (int64_t)s != *prev_end_io;
    if (e == pos) {
      size_t step = 1;
      while (pos < ulen && pos + step < ulen && ms_utf8_is_continuation(ptr[pos + step])) step++;
      pos += step;
    } else {
      pos = e;
    }
    *prev_end_io = (int64_t)e;
    if (accept) { *pos_io = (int64_t)pos; *s_out = (int64_t)s; *e_out = (int64_t)e; return 1; }
  }
  *pos_io = (int64_t)pos;
  return 0;
}

void ms_re_copy_slots(const void *re, void *data, int64_t *slots) {
  const MsRegex *c = re;
  const PCRE2_SIZE *ov = pcre2_get_ovector_pointer((pcre2_match_data *)data);
  for (uint32_t i = 0; i < c->slots; i++) {
    const size_t k = (size_t)i * 2;
    const bool taken = ov[k] != PCRE2_UNSET;
    slots[k] = taken ? (int64_t)ov[k] : -1;
    slots[k + 1] = taken ? (int64_t)ov[k + 1] : -1;
  }
}

void msstd_re_slice(const MsString *text, int64_t start, int64_t end, MsString *out) {
  const MsSpan s = ms_string_span(text);
  *out = ms_string_from_span(ms_span_of(s.ptr + start, (size_t)(end - start)));
}
