/* runtime/core/list.c: shared index faults, slot/hash natives, distinct/join_fast, and Bytes natives. */
#include "runtime/core/list.h"

#include "abi/abi.h"
#include "base/alloc.h"
#include "base/hash.h"
#include "base/search.h"
#include "base/strbuild.h"
#include "base/utf8.h"
#include "runtime/core/alloc.h"
#include "runtime/core/fault.h"
#include "runtime/core/string.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"

#define DISTINCT_HASH_THRESHOLD 16

static const MsList empty_list = {0};

/* ---- shared index faults & descriptor slot natives ---- */

void msrt_post_index(int64_t index, int64_t length) {
  ms_fault_postf(MS_FAULT_KIND_INDEX_OUT_OF_RANGE,
                 "index %lld out of range for length %lld; use get_or(index, default) to avoid the fault",
                 (long long)index, (long long)length);
}

static void post_overflow(const char *msg) { ms_fault_post_text(MS_FAULT_KIND_OVERFLOW, msg); }

typedef struct {
  const MsTypeDesc *desc;
  const uint8_t *a;
  uint8_t *b;
  uint64_t res;
} SlotCall;

static void drop_call(void *arg) {
  SlotCall *c = arg;
  ms_slot_drop(c->desc, c->b);
}
static void copy_call(void *arg) {
  SlotCall *c = arg;
  ms_slot_copy(c->desc, c->a, c->b);
}
static void eq_call(void *arg) {
  SlotCall *c = arg;
  c->res = ms_slot_equal(c->desc, c->a, c->b);
}
static void hash_call(void *arg) {
  SlotCall *c = arg;
  c->res = ms_slot_hash(c->desc, c->a);
}

void msrt_slot_drop(const MsTypeDesc *d, uint8_t *slot) {
  if (ms_stack_low()) {
    SlotCall c = {.desc = d, .b = slot};
    msrt_task_grow(drop_call, &c);
    return;
  }
  ms_slot_drop(d, slot);
}

void msrt_slot_copy(const MsTypeDesc *d, const uint8_t *src, uint8_t *dst) {
  if (ms_stack_low()) {
    SlotCall c = {.desc = d, .a = src, .b = dst};
    msrt_task_grow(copy_call, &c);
    return;
  }
  ms_slot_copy(d, src, dst);
}

uint8_t msrt_slot_eq(const MsTypeDesc *d, const uint8_t *a, const uint8_t *b) {
  if (!ms_stack_low()) return ms_slot_equal(d, a, b);
  SlotCall c = {.desc = d, .a = a, .b = (uint8_t *)(uintptr_t)b};
  msrt_task_grow(eq_call, &c);
  return (uint8_t)c.res;
}

int64_t msrt_slot_hash(const MsTypeDesc *d, const uint8_t *slot) {
  if (!ms_stack_low()) return (int64_t)ms_slot_hash(d, slot);
  SlotCall c = {.desc = d, .a = slot};
  msrt_task_grow(hash_call, &c);
  return (int64_t)c.res;
}

int64_t msrt_hash_combine(int64_t a, int64_t b) { return (int64_t)ms_hash_combine((uint64_t)a, (uint64_t)b); }

/* ---- distinct & string join fast path ---- */

static bool seen_before(MsMap *seen, const MsList *result, const MsTypeDesc *d, const uint8_t *elem) {
  if (seen != NULL) {
    if (ms_map_has(seen, d, NULL, elem) || ms_unwinding()) return true;
    MsrtScratch copy;
    msrt_scratch_open(&copy, d->size);
    ms_slot_copy(d, elem, copy.ptr);
    if (!ms_unwinding()) ms_map_insert(seen, d, NULL, copy.ptr, NULL);
    msrt_scratch_close(&copy);
    return ms_unwinding();
  }
  for (size_t j = 0; j < result->len; j++)
    if (ms_slot_equal(d, ms_list_slot(result, d, j), elem) || ms_unwinding()) return true;
  return false;
}

void msrt_list_distinct(const MsList *v, const MsTypeDesc *d, MsList *out) {
  MsList result = empty_list;
  MsMap seen = {0};
  const bool hashed = ms_desc_hashable(d) && v->len > DISTINCT_HASH_THRESHOLD;
  for (size_t i = 0; i < v->len; i++) {
    const uint8_t *elem = ms_list_slot(v, d, i);
    if (seen_before(hashed ? &seen : NULL, &result, d, elem)) {
      if (ms_unwinding()) break;
      continue;
    }
    ms_list_reserve(&result, d->size, 1);
    ms_slot_copy(d, elem, ms_list_slot(&result, d, result.len));
    if (ms_unwinding()) break;
    result.len++;
  }
  ms_map_drop(&seen, d, NULL);
  if (ms_unwinding()) {
    ms_list_drop_desc(&result, d);
    *out = empty_list;
    return;
  }
  *out = result;
}

uint8_t msrt_list_join_fast(const MsList *v, const MsTypeDesc *d, const MsString *sep, MsString *out) {
  if (d->kind != MS_KIND_STRING) return 0;
  if (v->len == 0) {
    *out = ms_string_empty();
    return 1;
  }
  const MsString *items = (const MsString *)(const void *)v->ptr;
  if (v->len == 1) {
    *out = ms_string_clone(&items[0]);
    return 1;
  }
  const MsSpan sp = msrt_text(sep);
  size_t total = 0;
  if (sp.len != 0 && (!ms_size_mul(sp.len, v->len - 1, &total) || total > MSRT_STRING_LIMIT)) {
    msrt_string_limit_post();
    *out = ms_string_empty();
    return 1;
  }
  bool ascii = msrt_string_is_known_ascii(sep);
  for (size_t i = 0; i < v->len; i++) {
    ascii = ascii && msrt_string_is_known_ascii(&items[i]);
    if (!ms_size_add(total, ms_string_length(&items[i]), &total) || total > MSRT_STRING_LIMIT) {
      msrt_string_limit_post();
      *out = ms_string_empty();
      return 1;
    }
  }
  MsString res;
  uint8_t *cur = msrt_string_open_checked(total, &res, false, ascii);
  const MsSpan first = msrt_text(&items[0]);
  if (first.len != 0) {
    __builtin_memcpy(cur, first.ptr, first.len);
    cur += first.len;
  }
  for (size_t i = 1; i < v->len; i++) {
    if (sp.len == 1)
      *cur++ = sp.ptr[0];
    else if (sp.len != 0) {
      __builtin_memcpy(cur, sp.ptr, sp.len);
      cur += sp.len;
    }
    const MsSpan p = msrt_text(&items[i]);
    if (p.len != 0) {
      __builtin_memcpy(cur, p.ptr, p.len);
      cur += p.len;
    }
  }
  *out = res;
  return 1;
}

static inline int64_t load_i64(const uint8_t *p, size_t i) {
  int64_t v;
  __builtin_memcpy(&v, p + i * 8, 8);
  return v;
}

/* ---- Bytes natives ---- */

void msrt_bytes_copy(const MsBytes *b, MsBytes *out) { *out = ms_bytes_from_span(ms_bytes_span(b)); }
void msrt_bytes_borrow(const MsBytes *b, MsBytes *out) { *out = ms_bytes_view(ms_bytes_span(b)); }
int64_t msrt_bytes_hash(const MsBytes *b) { return (int64_t)ms_hash_span(ms_bytes_span(b)); }

uint8_t msrt_bytes_index_of_byte(const MsBytes *b, int64_t val, int64_t start, int64_t *out) {
  const size_t from = start > 0 ? (size_t)start : 0;
  if (val < 0 || val > UINT8_MAX || from >= b->len) return 0;
  const uint8_t *hit = __builtin_memchr(b->ptr + from, (int)val, b->len - from);
  if (hit == NULL) return 0;
  *out = (int64_t)(hit - b->ptr);
  return 1;
}

int64_t msrt_bytes_rare(const MsBytes *needle) {
  return needle->len < 2 ? -1 : (int64_t)ms_rare_index(needle->ptr, needle->len);
}
/* The same prepared-needle scan used by native text operations. */
uint64_t msrt_bytes_count(const MsBytes *hay, const MsBytes *needle) {
  const MsSpan h = ms_bytes_span(hay), n = ms_bytes_span(needle);
  return (uint64_t)ms_count(h.ptr, h.len, n.ptr, n.len);
}

int64_t msrt_bytes_find_from(const MsBytes *b, const MsBytes *v, int64_t start, int64_t rare) {
  if (start < 0 || (uint64_t)start > b->len) return -1;
  const uint8_t *hay = b->ptr + start;
  const size_t n = b->len - (size_t)start;
  const size_t at = rare < 0 || v->len < 2 ? ms_find(hay, n, v->ptr, v->len)
                                           : ms_needle_find(&(MsNeedle){ms_span_of(v->ptr, v->len), (size_t)rare, true},
                                                            ms_span_of(hay, n));
  return at == SIZE_MAX ? -1 : start + (int64_t)at;
}
int64_t msrt_bytes_rfind(const MsBytes *b, const MsBytes *v) {
  const size_t at = ms_rfind(b->ptr, b->len, v->ptr, v->len);
  return at == SIZE_MAX ? -1 : (int64_t)at;
}

void msrt_bytes_concat(const MsBytes *a, const MsBytes *b, MsBytes *out) {
  size_t total = 0;
  if (!ms_size_add(a->len, b->len, &total)) {
    *out = empty_list;
    post_overflow("bytes size overflow");
    return;
  }
  if (total == 0) {
    *out = empty_list;
    return;
  }
  uint8_t *buf = ms_alloc(total);
  if (a->len != 0) __builtin_memcpy(buf, a->ptr, a->len);
  if (b->len != 0) __builtin_memcpy(buf + a->len, b->ptr, b->len);
  *out = (MsBytes){.ptr = buf, .len = total, .cap = total};
}

void msrt_bytes_concat_grow(MsBytes *a, const MsBytes *b, MsBytes *out) {
  if (b->len == 0) {
    *out = (a->cap != 0 || a->len == 0) ? *a : ms_bytes_from_span(ms_bytes_span(a));
    return;
  }
  size_t total = 0;
  if (!ms_size_add(a->len, b->len, &total)) {
    *out = empty_list;
    post_overflow("bytes size overflow");
    return;
  }
  const bool inside = a->cap != 0 && b->ptr >= a->ptr && b->ptr < a->ptr + a->cap;
  MsBytes held = {0};
  const MsBytes *piece = b;
  if (inside) {
    held = ms_bytes_from_span(ms_bytes_span(b));
    piece = &held;
  }
  __builtin_memcpy(ms_list_extend_grow(a, 1, piece->len), piece->ptr, piece->len);
  if (inside) ms_bytes_free(&held);
  *out = *a;
}

void msrt_bytes_from_ints(const MsList *vals, MsBytes *out) {
  if (vals->len == 0) {
    *out = empty_list;
    return;
  }
  uint8_t *dst = ms_alloc(vals->len);
  for (size_t i = 0; i < vals->len; i++) dst[i] = (uint8_t)load_i64(vals->ptr, i);
  *out = (MsBytes){.ptr = dst, .len = vals->len, .cap = vals->len};
}

void msrt_bytes_from_ptr(const uint8_t *src, int64_t len, MsBytes *out) {
  if (len <= 0 || src == NULL) {
    *out = empty_list;
    return;
  }
  const size_t sz = (size_t)len;
  uint8_t *buf = ms_alloc(sz);
  __builtin_memcpy(buf, src, sz);
  *out = (MsBytes){.ptr = buf, .len = sz, .cap = sz};
}

uint8_t msrt_bytes_decode_utf8(const MsBytes *b, MsString *out) {
  if (!ms_utf8_is_valid(b->ptr, b->len)) return 0;
  *out = msrt_string_make(ms_bytes_span(b));
  return 1;
}

uint8_t msrt_bytes_decode_utf8_take(MsBytes *b, MsString *out) {
  if (!ms_utf8_is_valid(b->ptr, b->len)) {
    ms_bytes_free(b);
    return 0;
  }
  if (b->cap == 0 || b->len <= MS_STRING_INLINE_MAX) {
    *out = msrt_string_make(ms_bytes_span(b));
    ms_bytes_free(b);
  } else {
    *out = msrt_string_from_block(b->ptr, b->len);
    *b = empty_list;
  }
  return 1;
}
