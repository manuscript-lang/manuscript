/* runtime/core/list.c: consolidated List, sort, index fault, Bytes, and BytesBuilder natives. */
#include "runtime/core/list.h"

#include "abi/abi.h"
#include "abi/err_text.h"
#include "base/alloc.h"
#include "base/hash.h"
#include "base/index.h"
#include "base/search.h"
#include "base/strbuild.h"
#include "base/utf8.h"
#include "runtime/core/alloc.h"
#include "runtime/core/fault.h"
#include "runtime/core/string.h"
#include "runtime/core/unwind.h"

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "msrt_bytes_read_word assumes a little-endian host");

#define INLINE_COPY_BYTES 64
#define DISTINCT_HASH_THRESHOLD 16

static const MsList empty_list = {0};

/* ---- shared index and list faults ---- */

void msrt_post_index(int64_t index, int64_t length) {
  ms_fault_postf(MS_FAULT_KIND_INDEX_OUT_OF_RANGE,
                 "index %lld out of range for length %lld; use get_or(index, default) to avoid the fault",
                 (long long)index, (long long)length);
}

void msrt_post_collection_index(const char *op, int64_t length, int64_t index) {
  if (length == 0)
    ms_fault_postf(MS_FAULT_KIND_INDEX_OUT_OF_RANGE, "%s: index has no valid value for an empty collection, found %lld",
                   op, (long long)index);
  else
    ms_fault_postf(MS_FAULT_KIND_INDEX_OUT_OF_RANGE, "%s: index must be between 0 and %lld, found %lld", op,
                   (long long)(length - 1), (long long)index);
}

void msrt_post_list_index(int64_t op, int64_t index, int64_t length) {
  const char *name = op == 0   ? "List.insert"
                     : op == 1 ? "List.remove"
                     : op == 3 ? "List.swap"
                     : op == 4 ? "List.replace"
                               : "List.set";
  if (op != 0 && length == 0) {
    msrt_post_collection_index(name, 0, index);
    return;
  }
  ms_fault_postf(MS_FAULT_KIND_INDEX_OUT_OF_RANGE, "%s: index must be between 0 and %lld, found %lld", name,
                 (long long)(op == 0 ? length : length - 1), (long long)index);
}

void msrt_post_destructure(int64_t names, int64_t elements) {
  ms_fault_postf(MS_FAULT_KIND_FAULT,
                 "destructuring length mismatch; the pattern binds %lld names but the list has %lld elements",
                 (long long)names, (long long)elements);
}

static bool resolve_op(int64_t op, size_t length, int64_t index, bool allow_end, size_t *pos) {
  size_t dummy = 0, *out = pos != NULL ? pos : &dummy;
  const bool inside = allow_end ? ms_resolve_insert_index(length, index, out) : ms_resolve_index(length, index, out);
  if (!inside) msrt_post_list_index(op, index, (int64_t)length);
  return inside;
}

static void post_overflow(const char *msg) { ms_fault_post_text(MS_FAULT_KIND_OVERFLOW, msg); }

/* ---- list basics & mutators ---- */

void msrt_list_clone(const MsList *v, const MsTypeDesc *d, MsList *out) {
  if (v->len != 0) ms_stats_copy(0, v->len * d->size);
  ms_list_clone_desc(v, d, out);
}

int64_t msrt_list_length(const MsList *v) { return (int64_t)v->len; }
uint8_t msrt_list_is_empty(const MsList *v) { return v->len == 0; }
void msrt_list_append(MsList *v, const MsTypeDesc *d, const uint8_t *e) { ms_list_push(v, d->size, e); }
void msrt_list_set_check(int64_t length, int64_t index) { (void)resolve_op(2, (size_t)length, index, false, NULL); }
void msrt_list_replace_check(int64_t length, int64_t index) { (void)resolve_op(4, (size_t)length, index, false, NULL); }
void msrt_list_insert_check(int64_t length, int64_t index) { (void)resolve_op(0, (size_t)length, index, true, NULL); }

void msrt_list_insert(MsList *v, const MsTypeDesc *d, int64_t index, const uint8_t *e) {
  size_t pos = 0;
  if (!resolve_op(0, v->len, index, true, &pos)) return;
  ms_list_reserve(v, d->size, 1);
  uint8_t *slot = ms_list_slot(v, d, pos);
  __builtin_memmove(slot + d->size, slot, (v->len - pos) * d->size);
  ms_copy_slot(slot, e, d->size);
  v->len++;
}

uint8_t msrt_list_pop(MsList *v, const MsTypeDesc *d, uint8_t *out) {
  if (v->len == 0) return 0;
  ms_copy_slot(out, ms_list_slot(v, d, --v->len), d->size);
  return 1;
}

void msrt_list_set(MsList *v, const MsTypeDesc *d, int64_t index, const uint8_t *e) {
  size_t pos = 0;
  if (!resolve_op(2, v->len, index, false, &pos)) return;
  uint8_t *slot = ms_list_slot(v, d, pos);
  if (ms_desc_is_plain(d)) {
    ms_copy_slot(slot, e, d->size);
    return;
  }
  MsrtScratch old;
  msrt_scratch_open(&old, d->size);
  ms_copy_slot(old.ptr, slot, d->size);
  ms_copy_slot(slot, e, d->size);
  ms_slot_drop(d, old.ptr);
  msrt_scratch_close(&old);
}

void msrt_list_replace(MsList *v, const MsTypeDesc *d, int64_t index, uint8_t *e, uint8_t *out) {
  size_t pos = 0;
  if (!resolve_op(4, v->len, index, false, &pos)) {
    __builtin_memset(out, 0, d->size);
    return;
  }
  uint8_t *slot = ms_list_slot(v, d, pos);
  ms_copy_slot(out, slot, d->size);
  ms_copy_slot(slot, e, d->size);
}

void msrt_list_swap(MsList *v, const MsTypeDesc *d, int64_t i, int64_t j) {
  size_t first = 0, second = 0;
  if (!resolve_op(3, v->len, i, false, &first) || !resolve_op(3, v->len, j, false, &second) || first == second) return;
  uint8_t *a = ms_list_slot(v, d, first), *b = ms_list_slot(v, d, second), tmp[INLINE_COPY_BYTES];
  for (size_t sz = d->size; sz != 0;) {
    const size_t step = sz < sizeof tmp ? sz : sizeof tmp;
    __builtin_memcpy(tmp, a, step);
    __builtin_memcpy(a, b, step);
    __builtin_memcpy(b, tmp, step);
    a += step;
    b += step;
    sz -= step;
  }
}

static bool splice_inside(int64_t length, int64_t start, int64_t count) {
  if (start >= 0 && start <= length && count >= 0 && count <= length - start) return true;
  const bool bad_start = start < 0 || start > length;
  ms_fault_postf(MS_FAULT_KIND_FAULT, "List.splice: %s must be between 0 and %lld, found %lld",
                 bad_start ? "start" : "delete_count", (long long)(bad_start ? length : length - start),
                 (long long)(bad_start ? start : count));
  return false;
}

static void splice_raw(MsList *v, const MsTypeDesc *d, size_t from, size_t removed, MsList *rep, MsList *taken) {
  if (taken != NULL) {
    *taken = empty_list;
    if (removed != 0) {
      ms_list_reserve(taken, d->size, removed);
      __builtin_memcpy(taken->ptr, ms_list_slot(v, d, from), removed * d->size);
      taken->len = removed;
    }
  } else {
    for (size_t i = from; i < from + removed; i++) ms_slot_drop(d, ms_list_slot(v, d, i));
  }
  const size_t rep_len = rep != NULL ? rep->len : 0;
  size_t new_len = 0;
  if (!ms_size_add(v->len - removed, rep_len, &new_len)) {
    post_overflow("list size overflow");
    return;
  }
  if (new_len > v->cap) ms_list_reserve(v, d->size, new_len - v->len);
  const size_t tail = v->len - from - removed;
  if (tail != 0)
    __builtin_memmove(ms_list_slot(v, d, from + rep_len), ms_list_slot(v, d, from + removed), tail * d->size);
  if (rep_len != 0) __builtin_memcpy(ms_list_slot(v, d, from), rep->ptr, rep_len * d->size);
  v->len = new_len;
  if (rep != NULL) ms_list_free(rep);
}

void msrt_list_remove_take(MsList *v, const MsTypeDesc *d, int64_t index, MsList *taken) {
  size_t pos = 0;
  if (!resolve_op(1, v->len, index, false, &pos)) {
    *taken = empty_list;
    return;
  }
  splice_raw(v, d, pos, 1, NULL, taken);
}

void msrt_list_remove(MsList *v, const MsTypeDesc *d, int64_t index) {
  size_t pos = 0;
  if (resolve_op(1, v->len, index, false, &pos)) splice_raw(v, d, pos, 1, NULL, NULL);
}

void msrt_list_splice_check(int64_t length, int64_t start, int64_t count) { (void)splice_inside(length, start, count); }

void msrt_list_splice(MsList *v, const MsTypeDesc *d, int64_t start, int64_t count, MsList *rep) {
  if (splice_inside((int64_t)v->len, start, count)) splice_raw(v, d, (size_t)start, (size_t)count, rep, NULL);
}

void msrt_list_splice_take(MsList *v, const MsTypeDesc *d, int64_t start, int64_t count, MsList *rep, MsList *taken) {
  if (!splice_inside((int64_t)v->len, start, count)) {
    *taken = empty_list;
    return;
  }
  splice_raw(v, d, (size_t)start, (size_t)count, rep, taken);
}

void msrt_list_truncate(MsList *v, const MsTypeDesc *d, int64_t length) {
  if ((uint64_t)length >= v->len) return;
  if (!ms_desc_drop_is_noop(d))
    for (size_t i = (size_t)length; i < v->len; i++) ms_slot_drop(d, ms_list_slot(v, d, i));
  v->len = (size_t)length;
}

void msrt_list_drain(MsList *v, const MsTypeDesc *d, int64_t start, int64_t end, MsList *out) {
  if (start >= 0 && end >= start && (uint64_t)end <= v->len) {
    splice_raw(v, d, (size_t)start, (size_t)(end - start), NULL, out);
    return;
  }
  ms_fault_postf(MS_FAULT_KIND_FAULT,
                 "List.drain: start/end must satisfy 0 <= start <= end <= %zu; found start %llu and end %llu", v->len,
                 (unsigned long long)start, (unsigned long long)end);
  *out = empty_list;
}

/* ---- derived lists & string join fast path ---- */

static bool slice_bounds(const MsList *v, int64_t start, int64_t end, MsErr *err, size_t *from, size_t *to) {
  if (err != NULL) ms_err_set(err, ms_string_empty());
  if (ms_resolve_bounds(v->len, start, end, from, to)) return true;
  if (err != NULL) {
    MsStrBuild msg = ms_strbuild_new();
    ms_strbuild_printf(&msg,
                       "slice(%lld, %lld) of a list with %zu items: bounds must satisfy 0 <= start <= end <= length",
                       (long long)start, (long long)end, v->len);
    ms_err_set(err, ms_strbuild_finish(&msg));
  }
  return false;
}

uint8_t msrt_list_slice(const MsList *v, const MsTypeDesc *d, int64_t start, int64_t end, MsList *out, MsErr *err) {
  size_t from = 0, to = 0;
  if (!slice_bounds(v, start, end, err, &from, &to)) return MS_STATUS_OUT_OF_RANGE;
  const size_t n = to - from;
  const MsList range = {.ptr = n == 0 ? NULL : ms_list_slot(v, d, from), .len = n, .cap = n};
  ms_list_clone_desc(&range, d, out);
  return MS_STATUS_OK;
}

uint8_t msrt_list_slice_view(const MsList *v, const MsTypeDesc *d, int64_t start, int64_t end, MsList *out,
                             MsErr *err) {
  size_t from = 0, to = 0;
  if (!slice_bounds(v, start, end, err, &from, &to)) return MS_STATUS_OUT_OF_RANGE;
  const size_t n = to - from;
  *out = n == 0 ? empty_list : (MsList){.ptr = ms_list_slot(v, d, from), .len = n, .cap = 0};
  return MS_STATUS_OK;
}

static bool seen_before(MsMap *seen, const MsList *result, const MsTypeDesc *d, const uint8_t *elem) {
  if (seen != NULL) {
    if (ms_map_has(seen, d, NULL, elem)) return true;
    MsrtScratch copy;
    msrt_scratch_open(&copy, d->size);
    ms_slot_copy(d, elem, copy.ptr);
    ms_map_insert(seen, d, NULL, copy.ptr, NULL);
    msrt_scratch_close(&copy);
    return false;
  }
  for (size_t j = 0; j < result->len; j++)
    if (ms_slot_equal(d, ms_list_slot(result, d, j), elem)) return true;
  return false;
}

void msrt_list_distinct(const MsList *v, const MsTypeDesc *d, MsList *out) {
  MsList result = empty_list;
  MsMap seen = {0};
  const bool hashed = ms_desc_hashable(d) && v->len > DISTINCT_HASH_THRESHOLD;
  for (size_t i = 0; i < v->len; i++) {
    const uint8_t *elem = ms_list_slot(v, d, i);
    if (seen_before(hashed ? &seen : NULL, &result, d, elem)) continue;
    ms_list_reserve(&result, d->size, 1);
    ms_slot_copy(d, elem, ms_list_slot(&result, d, result.len));
    result.len++;
  }
  ms_map_drop(&seen, d, NULL);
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
  MsString res = ms_string_empty();
  const bool small = total <= MS_STRING_INLINE_MAX;
  uint8_t *cur = small ? res.inline_bytes : msrt_string_block(total, &res);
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
  if (small)
    res.tagged |= (uint64_t)total << MS_STRING_INLINE_SHIFT;
  else if (ascii)
    msrt_string_mark_ascii(&res);
  *out = res;
  return 1;
}

static inline int64_t load_i64(const uint8_t *p, size_t i) {
  int64_t v;
  __builtin_memcpy(&v, p + i * 8, 8);
  return v;
}

/* ---- Bytes and BytesBuilder natives ---- */

void msrt_bytes_copy(const MsBytes *b, MsBytes *out) { *out = ms_bytes_from_span(ms_bytes_span(b)); }
void msrt_bytes_borrow(const MsBytes *b, MsBytes *out) { *out = ms_bytes_view(ms_bytes_span(b)); }
const uint8_t *msrt_bytes_data(const MsBytes *b) { return b->ptr; }
void msrt_bytesbuilder_clear(MsBytes *b) { b->len = 0; }
void msrt_bytesbuilder_reserve(MsBytes *b, int64_t extra) {
  if (extra > 0) ms_list_reserve(b, 1, (size_t)extra);
}
void msrt_bytesbuilder_append(MsBytes *b, uint8_t value) { ms_list_push(b, 1, &value); }
void msrt_bytesbuilder_append_bytes(MsBytes *b, const MsBytes *vals) {
  if (vals->len != 0) __builtin_memcpy(ms_list_extend(b, 1, vals->len), vals->ptr, vals->len);
}
void msrt_bytes_builder_with_capacity(int64_t cap, MsBytes *out) {
  *out = empty_list;
  if (cap > 0) ms_list_reserve(out, 1, (size_t)cap);
}
void msrt_bytesbuilder_build(MsBytes *b, MsBytes *out) {
  *out = *b;
  *b = empty_list;
}
void msrt_bytesbuilder_drain(MsBytes *b, MsBytes *out) { msrt_bytesbuilder_build(b, out); }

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

static void bytes_view_of(const MsBytes *b, int64_t start, int64_t end, MsBytes *out) {
  size_t from = 0, to = 0;
  if (ms_resolve_bounds(b->len, start, end, &from, &to)) {
    *out = from == to ? empty_list : ms_bytes_view(ms_span_of(b->ptr + from, to - from));
    return;
  }
  ms_fault_postf(MS_FAULT_KIND_FAULT, "Bytes.view: bounds %lld..%lld are outside a length of %zu", (long long)start,
                 (long long)end, b->len);
}

void msrt_bytes_view(const MsBytes *b, int64_t start, int64_t end, MsBytes *out) { bytes_view_of(b, start, end, out); }
void msrt_bytesbuilder_view(const MsBytes *b, int64_t start, int64_t end, MsBytes *out) {
  bytes_view_of(b, start, end, out);
}

void msrt_bytesbuilder_set(MsBytes *b, int64_t index, int64_t value) {
  size_t pos = 0;
  if (!ms_resolve_index(b->len, index, &pos)) {
    msrt_post_collection_index("BytesBuilder.set", (int64_t)b->len, index);
    return;
  }
  if (value < 0 || value > UINT8_MAX) {
    ms_fault_postf(MS_FAULT_KIND_FAULT, "BytesBuilder.set: value must be between 0 and 255, found %lld",
                   (long long)value);
    return;
  }
  b->ptr[pos] = (uint8_t)value;
}

void msrt_bytes_concat(const MsBytes *a, const MsBytes *b, MsBytes *out) {
  size_t total = 0;
  if (!ms_size_add(a->len, b->len, &total)) {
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

uint8_t msrt_bytes_read_word(const MsBytes *b, int64_t at, int64_t width, uint8_t little, int64_t *out) {
  if (at < 0 || (uint64_t)at > b->len || (width != 1 && width != 2 && width != 4 && width != 8))
    return MS_STATUS_OUT_OF_RANGE;
  const size_t start = (size_t)at, count = (size_t)width;
  if (b->len - start < count) return MS_STATUS_OUT_OF_RANGE;
  uint64_t raw = 0;
  __builtin_memcpy(&raw, b->ptr + start, count);
  if (little == 0 && count != 1) raw = __builtin_bswap64(raw) >> (64 - 8 * count);
  *out = (int64_t)raw;
  return MS_STATUS_OK;
}

/* A `len`-byte list whose contents are unspecified until a plain C function fills them in place (`list_ptr`); the
 * caller keeps only the bytes C wrote (`truncate`) before the list is read. */
void msrt_bytes_buffer(int64_t len, MsList *out) {
  if (len <= 0) {
    *out = empty_list;
    return;
  }
  const size_t sz = (size_t)len;
  *out = (MsList){.ptr = ms_alloc(sz), .len = sz, .cap = sz};
}

/* The list's buffer as `Bytes`, without a copy: the two share one layout. */
void msrt_list_into_bytes(MsList *list, MsBytes *out) {
  *out = *list;
  *list = empty_list;
}

/* Adopts a native's buffer (abi/abi.h) as `Bytes`: the memory is the list's storage from now on. */
void msrt_bytes_adopt(int64_t ptr, int64_t len, int64_t cap, MsBytes *out) {
  *out = (MsBytes){.ptr = (uint8_t *)(uintptr_t)ptr, .len = (size_t)len, .cap = (size_t)cap};
}
void msrt_bytes_adopt_ptr(uint8_t *ptr, size_t len, size_t cap, MsBytes *out) {
  *out = (MsBytes){.ptr = ptr, .len = len, .cap = cap};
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
_Static_assert(sizeof(MsBuf) == sizeof(MsBytes), "a native buffer has the three words of a list");
