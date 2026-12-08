/* runtime/core/list.c: consolidated list, sort, and index fault natives. */
#include "runtime/core/list.h"

#include "base/alloc.h"
#include "base/hash.h"
#include "base/index.h"
#include "base/sort.h"
#include "base/strbuild.h"
#include "runtime/core/fault.h"
#include "runtime/core/scratch.h"
#include "runtime/core/stats.h"
#include "runtime/core/string.h"
#include "runtime/core/unwind.h"

#define INLINE_COPY_BYTES 64
#define FIRST_CAPACITY 4
#define DISTINCT_HASH_THRESHOLD 16
#define RADIX_THRESHOLD 64
#define RADIX_BITS 8U
#define RADIX_BUCKETS ((size_t)1 << RADIX_BITS)
#define STACK_SPARE_ITEMS ((size_t)2048)
#define PARTITION_MIN ((size_t)1 << 13)

static const MsList empty_list = {0};

/* ---- shared index and list faults ---- */

void msrt_post_index(int64_t index, int64_t length) {
  MsStrBuild message = ms_strbuild_new();
  ms_strbuild_append_text(&message, "index ");
  ms_strbuild_append_i64(&message, index);
  ms_strbuild_append_text(&message, " out of range for length ");
  ms_strbuild_append_i64(&message, length);
  ms_strbuild_append_text(&message, "; use get_or(index, default) to avoid the fault");
  ms_fault_post_built(MS_FAULT_KIND_INDEX_OUT_OF_RANGE, &message);
}

void msrt_post_collection_index(const char *operation, int64_t length, int64_t index) {
  MsStrBuild message = ms_strbuild_new();
  ms_strbuild_append_text(&message, operation);
  if (length == 0) {
    ms_strbuild_append_text(&message, ": index has no valid value for an empty collection, found ");
  } else {
    ms_strbuild_append_text(&message, ": index must be between ");
    ms_strbuild_append_i64(&message, 0);
    ms_strbuild_append_text(&message, " and ");
    ms_strbuild_append_i64(&message, length - 1);
    ms_strbuild_append_text(&message, ", found ");
  }
  ms_strbuild_append_i64(&message, index);
  ms_fault_post_built(MS_FAULT_KIND_INDEX_OUT_OF_RANGE, &message);
}

static const char *mutator_name(int64_t operation, int64_t length, int64_t *highest) {
  *highest = length - 1;
  switch (operation) {
  case 0: *highest = length; return "List.insert";
  case 1: return "List.remove";
  case 3: return "List.swap";
  case 4: return "List.replace";
  default: return "List.set";
  }
}

void msrt_post_list_index(int64_t operation, int64_t index, int64_t length) {
  int64_t highest = 0;
  const char *name = mutator_name(operation, length, &highest);
  if (operation != 0 && length == 0) { msrt_post_collection_index(name, 0, index); return; }
  MsStrBuild message = ms_strbuild_new();
  ms_strbuild_append_text(&message, name);
  ms_strbuild_append_text(&message, ": index must be between 0 and ");
  ms_strbuild_append_i64(&message, highest);
  ms_strbuild_append_text(&message, ", found ");
  ms_strbuild_append_i64(&message, index);
  ms_fault_post_built(MS_FAULT_KIND_INDEX_OUT_OF_RANGE, &message);
}

static void post_list_overflow(void) { ms_fault_post_text(MS_FAULT_KIND_OVERFLOW, "list size overflow"); }

static bool list_checked_add(size_t a, size_t b, size_t *sum) {
  if (!ms_size_add(a, b, sum)) { post_list_overflow(); return false; }
  return true;
}

static MsList list_view_of(const MsList *list, const MsTypeDesc *d, size_t start, size_t count) {
  return (MsList){.ptr = count == 0 ? NULL : ms_list_slot(list, d, start), .len = count, .cap = count};
}

static void list_copy_range(const MsTypeDesc *d, const uint8_t *src, uint8_t *dst, size_t count) {
  if (count == 0) return;
  if (ms_desc_is_plain(d)) { __builtin_memcpy(dst, src, count * d->size); return; }
  for (size_t i = 0; i < count; i++) ms_slot_copy(d, src + i * d->size, dst + i * d->size);
}

static MsList list_with_slots(const MsTypeDesc *d, size_t count, size_t capacity) {
  size_t bytes = 0;
  if (!ms_size_mul(capacity, d->size == 0 ? 1 : d->size, &bytes)) {
    post_list_overflow();
    return empty_list;
  }
  return (MsList){.ptr = ms_alloc(bytes), .len = count, .cap = capacity};
}

static void post_splice(const char *what, int64_t found, size_t high) {
  MsStrBuild message = ms_strbuild_new();
  ms_strbuild_append_text(&message, "List.splice: ");
  ms_strbuild_append_text(&message, what);
  ms_strbuild_append_text(&message, " must be between 0 and ");
  ms_strbuild_append_i64(&message, (int64_t)high);
  ms_strbuild_append_text(&message, ", found ");
  ms_strbuild_append_i64(&message, found);
  ms_fault_post_built(MS_FAULT_KIND_FAULT, &message);
}

static bool check_bounds(const char *operation, size_t length, int64_t start, int64_t end) {
  if (start >= 0 && end >= start && (uint64_t)end <= length) return true;
  MsStrBuild message = ms_strbuild_new();
  ms_strbuild_append_text(&message, operation);
  ms_strbuild_append_text(&message, ": start/end must satisfy 0 <= start <= end <= ");
  ms_strbuild_append_i64(&message, (int64_t)length);
  ms_strbuild_append_text(&message, "; found start ");
  ms_strbuild_append_i64(&message, start);
  ms_strbuild_append_text(&message, " and end ");
  ms_strbuild_append_i64(&message, end);
  ms_fault_post_built(MS_FAULT_KIND_FAULT, &message);
  return false;
}

static MsString list_slice_error(int64_t start, int64_t end, size_t length) {
  MsStrBuild message = ms_strbuild_new();
  ms_strbuild_append_text(&message, "slice(");
  ms_strbuild_append_i64(&message, start);
  ms_strbuild_append_text(&message, ", ");
  ms_strbuild_append_i64(&message, end);
  ms_strbuild_append_text(&message, ") of a list with ");
  ms_strbuild_append_i64(&message, (int64_t)length);
  ms_strbuild_append_text(&message, " items: bounds must satisfy 0 <= start <= end <= length");
  return ms_strbuild_finish(&message);
}

void msrt_post_destructure(int64_t names, int64_t elements) {
  MsStrBuild message = ms_strbuild_new();
  ms_strbuild_append_text(&message, "destructuring length mismatch; the pattern binds ");
  ms_strbuild_append_i64(&message, names);
  ms_strbuild_append_text(&message, " names but the list has ");
  ms_strbuild_append_i64(&message, elements);
  ms_strbuild_append_text(&message, " elements");
  ms_fault_post_built(MS_FAULT_KIND_FAULT, &message);
}

/* ---- basics, sort shadow & element mutators ---- */

void msrt_list_copy(const MsList *v, const MsTypeDesc *d, MsList *out) {
  if (v->len != 0) ms_stats_copy(0, v->len * d->size);
  ms_list_clone_desc(v, d, out);
}

void msrt_list_shadow(const MsList *v, const MsTypeDesc *d, MsList *out) {
  if (v->len == 0) { *out = empty_list; return; }
  *out = list_with_slots(d, v->len, v->len);
  if (out->ptr != NULL) __builtin_memcpy(out->ptr, v->ptr, v->len * d->size);
}

void msrt_list_free_raw(MsList *v) {
  ms_free(v->ptr);
  *v = empty_list;
}

void msrt_list_sort_commit(MsList *v, MsList *items, const MsTypeDesc *d) {
  if (!ms_unwinding() && items->len == v->len && v->len != 0) {
    if (v->cap != 0 && items->cap != 0) {
      ms_free(v->ptr);
      v->ptr = items->ptr;
      v->cap = items->cap;
      *items = empty_list;
      return;
    }
    __builtin_memcpy(v->ptr, items->ptr, v->len * d->size);
  }
  msrt_list_free_raw(items);
}

int64_t msrt_list_length(const MsList *v) { return (int64_t)v->len; }
uint8_t msrt_list_is_empty(const MsList *v) { return v->len == 0; }
void msrt_list_append(MsList *v, const MsTypeDesc *d, const uint8_t *e) { ms_list_push(v, d->size, e); }

static bool check_index_op(int64_t op, int64_t length, int64_t index, bool allow_end) {
  size_t position = 0;
  const bool inside = allow_end ? ms_resolve_insert_index((size_t)length, index, &position)
                                : ms_resolve_index((size_t)length, index, &position);
  if (!inside) msrt_post_list_index(op, index, length);
  return inside;
}

void msrt_list_set_check(int64_t length, int64_t index) { (void)check_index_op(2, length, index, false); }
void msrt_list_replace_check(int64_t length, int64_t index) { (void)check_index_op(4, length, index, false); }
void msrt_list_insert_check(int64_t length, int64_t index) { (void)check_index_op(0, length, index, true); }

void msrt_list_insert(MsList *v, const MsTypeDesc *d, int64_t index, const uint8_t *e) {
  if (!check_index_op(0, (int64_t)v->len, index, true)) return;
  size_t position = 0;
  (void)ms_resolve_insert_index(v->len, index, &position);
  ms_list_reserve(v, d->size, 1);
  uint8_t *slot = ms_list_slot(v, d, position);
  __builtin_memmove(slot + d->size, slot, (v->len - position) * d->size);
  ms_copy_slot(slot, e, d->size);
  v->len++;
}

void msrt_list_prepend(MsList *v, const MsTypeDesc *d, const uint8_t *e) { msrt_list_insert(v, d, 0, e); }

uint8_t msrt_list_pop(MsList *v, const MsTypeDesc *d, uint8_t *out) {
  if (v->len == 0) return 0;
  v->len--;
  ms_copy_slot(out, ms_list_slot(v, d, v->len), d->size);
  return 1;
}

void msrt_list_set(MsList *v, const MsTypeDesc *d, int64_t index, const uint8_t *e) {
  if (!check_index_op(2, (int64_t)v->len, index, false)) return;
  size_t position = 0;
  (void)ms_resolve_index(v->len, index, &position);
  uint8_t *slot = ms_list_slot(v, d, position);
  if (ms_desc_is_plain(d)) { ms_copy_slot(slot, e, d->size); return; }
  MsrtScratch old;
  msrt_scratch_open(&old, d->size);
  ms_copy_slot(old.ptr, slot, d->size);
  ms_copy_slot(slot, e, d->size);
  ms_slot_drop(d, old.ptr);
  msrt_scratch_close(&old);
}

void msrt_list_replace(MsList *v, const MsTypeDesc *d, int64_t index, uint8_t *e, uint8_t *out) {
  if (!check_index_op(4, (int64_t)v->len, index, false)) {
    __builtin_memset(out, 0, d->size);
    return;
  }
  size_t position = 0;
  (void)ms_resolve_index(v->len, index, &position);
  uint8_t *slot = ms_list_slot(v, d, position);
  ms_copy_slot(out, slot, d->size);
  ms_copy_slot(slot, e, d->size);
}

static void swap_slots(uint8_t *a, uint8_t *b, size_t size) {
  uint8_t scratch[INLINE_COPY_BYTES];
  while (size != 0) {
    const size_t step = size < sizeof scratch ? size : sizeof scratch;
    __builtin_memcpy(scratch, a, step);
    __builtin_memcpy(a, b, step);
    __builtin_memcpy(b, scratch, step);
    a += step; b += step; size -= step;
  }
}

void msrt_list_swap(MsList *v, const MsTypeDesc *d, int64_t i, int64_t j) {
  size_t first = 0, second = 0;
  if (!ms_resolve_index(v->len, i, &first)) { msrt_post_list_index(3, i, (int64_t)v->len); return; }
  if (!ms_resolve_index(v->len, j, &second)) { msrt_post_list_index(3, j, (int64_t)v->len); return; }
  if (first != second) swap_slots(ms_list_slot(v, d, first), ms_list_slot(v, d, second), d->size);
}

void msrt_list_remove_take(MsList *v, const MsTypeDesc *d, int64_t index, MsList *taken) {
  size_t position = 0;
  if (!ms_resolve_index(v->len, index, &position)) {
    msrt_post_list_index(1, index, (int64_t)v->len);
    *taken = empty_list;
    return;
  }
  uint8_t *slot = ms_list_slot(v, d, position);
  *taken = empty_list;
  ms_list_reserve(taken, d->size, 1);
  ms_copy_slot(taken->ptr, slot, d->size);
  taken->len = 1;
  __builtin_memmove(slot, slot + d->size, (v->len - position - 1) * d->size);
  v->len--;
}

void msrt_list_remove(MsList *v, const MsTypeDesc *d, int64_t index) {
  size_t position = 0;
  if (!ms_resolve_index(v->len, index, &position)) {
    msrt_post_list_index(1, index, (int64_t)v->len);
    return;
  }
  uint8_t *slot = ms_list_slot(v, d, position);
  ms_slot_drop(d, slot);
  __builtin_memmove(slot, slot + d->size, (v->len - position - 1) * d->size);
  v->len--;
}

static inline void reverse_slots(uint8_t *items, size_t count, size_t size) {
  size_t front = 0, back = count;
  while (front + 1 < back) {
    back--;
    swap_slots(items + front * size, items + back * size, size);
    front++;
  }
}

void msrt_list_reverse(MsList *v, const MsTypeDesc *d) {
  if (v->len < 2) return;
  switch (d->size) {
  case 8: reverse_slots(v->ptr, v->len, 8); break;
  case 16: reverse_slots(v->ptr, v->len, 16); break;
  case 24: reverse_slots(v->ptr, v->len, 24); break;
  case 32: reverse_slots(v->ptr, v->len, 32); break;
  default: reverse_slots(v->ptr, v->len, d->size); break;
  }
}

/* ---- range edits ---- */

static bool splice_inside(int64_t length, int64_t start, int64_t count) {
  if (start < 0 || start > length) { post_splice("start", start, (size_t)length); return false; }
  if (count < 0 || count > length - start) {
    post_splice("delete_count", count, (size_t)(length - start));
    return false;
  }
  return true;
}

void msrt_list_splice_check(int64_t length, int64_t start, int64_t count) { (void)splice_inside(length, start, count); }

static void splice_into(MsList *v, const MsTypeDesc *d, int64_t start, int64_t count, MsList *replacement,
                        MsList *taken) {
  const size_t length = v->len;
  if (!splice_inside((int64_t)length, start, count)) {
    if (taken != NULL) *taken = empty_list;
    return;
  }
  const size_t from = (size_t)start, removed = (size_t)count;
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
  size_t new_len = 0;
  if (!list_checked_add(length - removed, replacement->len, &new_len)) return;
  if (new_len > v->cap) ms_list_reserve(v, d->size, new_len - length);
  const size_t tail = length - from - removed;
  if (tail != 0) {
    __builtin_memmove(ms_list_slot(v, d, from + replacement->len), ms_list_slot(v, d, from + removed), tail * d->size);
  }
  if (replacement->len != 0) __builtin_memcpy(ms_list_slot(v, d, from), replacement->ptr, replacement->len * d->size);
  v->len = new_len;
  ms_list_free(replacement);
}

void msrt_list_splice(MsList *v, const MsTypeDesc *d, int64_t start, int64_t count, MsList *replacement) {
  splice_into(v, d, start, count, replacement, NULL);
}

void msrt_list_splice_take(MsList *v, const MsTypeDesc *d, int64_t start, int64_t count, MsList *replacement,
                           MsList *taken) {
  splice_into(v, d, start, count, replacement, taken);
}

void msrt_list_truncate(MsList *v, const MsTypeDesc *d, int64_t length) {
  if (length < 0) {
    MsStrBuild message = ms_strbuild_new();
    ms_strbuild_append_text(&message, "List.truncate: length must be 0 or more, found ");
    ms_strbuild_append_i64(&message, length);
    ms_fault_post_built(MS_FAULT_KIND_FAULT, &message);
    return;
  }
  if ((uint64_t)length >= v->len) return;
  if (!ms_desc_drop_is_noop(d)) {
    for (size_t i = (size_t)length; i < v->len; i++) ms_slot_drop(d, ms_list_slot(v, d, i));
  }
  v->len = (size_t)length;
}

void msrt_list_drain(MsList *v, const MsTypeDesc *d, int64_t start, int64_t end, MsList *out) {
  if (!check_bounds("List.drain", v->len, start, end)) { *out = empty_list; return; }
  MsList none = empty_list;
  msrt_list_splice_take(v, d, start, end - start, &none, out);
}

void msrt_list_fill_check(int64_t length, int64_t start, int64_t end) {
  (void)check_bounds("List.fill", (size_t)length, start, end);
}

void msrt_list_fill(MsList *v, const MsTypeDesc *d, uint8_t *value, int64_t start, int64_t end) {
  if (!check_bounds("List.fill", v->len, start, end)) return;
  if (start == end) { ms_slot_drop(d, value); return; }
  for (size_t i = (size_t)start; i < (size_t)end; i++) {
    uint8_t *slot = ms_list_slot(v, d, i);
    ms_slot_drop(d, slot);
    if (i + 1 == (size_t)end) __builtin_memcpy(slot, value, d->size);
    else ms_slot_copy(d, value, slot);
  }
}

void msrt_list_copy_within(MsList *v, const MsTypeDesc *d, int64_t target, int64_t start, int64_t end) {
  const size_t length = v->len;
  if (!check_bounds("List.copy_within", length, start, end)) return;
  if (target < 0 || (uint64_t)target > length) {
    MsStrBuild message = ms_strbuild_new();
    ms_strbuild_append_text(&message, "List.copy_within: target must be between 0 and ");
    ms_strbuild_append_i64(&message, (int64_t)length);
    ms_strbuild_append_text(&message, ", found ");
    ms_strbuild_append_i64(&message, target);
    ms_fault_post_built(MS_FAULT_KIND_FAULT, &message);
    return;
  }
  const size_t to = (size_t)target;
  if (start == end || to == length) return;
  const size_t wanted = (size_t)(end - start);
  const size_t count = wanted < length - to ? wanted : length - to;
  if (ms_desc_is_plain(d)) {
    __builtin_memmove(ms_list_slot(v, d, to), ms_list_slot(v, d, (size_t)start), count * d->size);
    return;
  }
  const MsList source = list_view_of(v, d, (size_t)start, count);
  MsList scratch = empty_list;
  ms_list_clone_desc(&source, d, &scratch);
  for (size_t k = 0; k < count; k++) ms_slot_drop(d, ms_list_slot(v, d, to + k));
  __builtin_memcpy(ms_list_slot(v, d, to), scratch.ptr, count * d->size);
  ms_list_free(&scratch);
}

/* ---- derived lists & string join fast path ---- */

static bool slice_bounds(const MsList *v, int64_t start, int64_t end, MsString *err, size_t *from, size_t *to) {
  if (err != NULL) *err = ms_string_empty();
  if (ms_resolve_bounds(v->len, start, end, from, to)) return true;
  if (err != NULL) *err = list_slice_error(start, end, v->len);
  return false;
}

uint8_t msrt_list_slice(const MsList *v, const MsTypeDesc *d, int64_t start, int64_t end, MsList *out,
                        MsString *err) {
  size_t from = 0, to = 0;
  if (!slice_bounds(v, start, end, err, &from, &to)) return MS_STATUS_OUT_OF_RANGE;
  const MsList range = list_view_of(v, d, from, to - from);
  ms_list_clone_desc(&range, d, out);
  return MS_STATUS_OK;
}

uint8_t msrt_list_slice_view(const MsList *v, const MsTypeDesc *d, int64_t start, int64_t end, MsList *out,
                             MsString *err) {
  size_t from = 0, to = 0;
  if (!slice_bounds(v, start, end, err, &from, &to)) return MS_STATUS_OUT_OF_RANGE;
  const size_t count = to - from;
  *out = count == 0 ? empty_list : (MsList){.ptr = ms_list_slot(v, d, from), .len = count, .cap = 0};
  return MS_STATUS_OK;
}

static size_t concat_capacity(size_t a_len, size_t b_len, size_t total) {
  if (b_len == 0) return a_len;
  if (a_len == 0) return total > FIRST_CAPACITY ? total : FIRST_CAPACITY;
  size_t doubled = 0;
  if (!ms_size_mul(a_len, 2, &doubled)) return total;
  return doubled > total ? doubled : total;
}

void msrt_list_concat(const MsList *a, const MsTypeDesc *d, const MsList *b, MsList *out) {
  size_t total = 0;
  if (!list_checked_add(a->len, b->len, &total) || total == 0) { *out = empty_list; return; }
  *out = list_with_slots(d, total, concat_capacity(a->len, b->len, total));
  if (out->ptr == NULL) return;
  list_copy_range(d, a->ptr, out->ptr, a->len);
  list_copy_range(d, b->ptr, out->ptr + a->len * d->size, b->len);
}

void msrt_list_repeated(const MsList *v, const MsTypeDesc *d, int64_t count, MsList *out) {
  const size_t rounds = count > 0 ? (size_t)count : 0;
  size_t total = 0;
  if (!ms_size_mul(v->len, rounds, &total)) { post_list_overflow(); *out = empty_list; return; }
  if (total == 0) { *out = empty_list; return; }
  *out = list_with_slots(d, total, total);
  if (out->ptr == NULL) return;
  uint8_t *buffer = out->ptr;
  if (!ms_desc_is_plain(d)) {
    for (size_t r = 0; r < rounds; r++) list_copy_range(d, v->ptr, buffer + r * v->len * d->size, v->len);
    return;
  }
  list_copy_range(d, v->ptr, buffer, v->len);
  for (size_t done = v->len; done < total;) {
    const size_t step = done < total - done ? done : total - done;
    __builtin_memcpy(buffer + done * d->size, buffer, step * d->size);
    done += step;
  }
}

void msrt_list_extend(MsList *v, const MsTypeDesc *d, const MsList *other) {
  const size_t count = other->len;
  if (count == 0) return;
  if (v->cap == 0 || count > v->cap - v->len) ms_list_reserve(v, d->size, count);
  if (ms_desc_is_plain(d)) __builtin_memcpy(v->ptr + v->len * d->size, other->ptr, count * d->size);
  else list_copy_range(d, other->ptr, ms_list_slot(v, d, v->len), count);
  v->len += count;
}

static bool seen_before(MsMap *seen, const MsList *result, const MsTypeDesc *d, const uint8_t *element) {
  if (seen != NULL) {
    if (ms_map_has(seen, d, NULL, element)) return true;
    MsrtScratch copy;
    msrt_scratch_open(&copy, d->size);
    ms_slot_copy(d, element, copy.ptr);
    ms_map_insert(seen, d, NULL, copy.ptr, NULL);
    msrt_scratch_close(&copy);
    return false;
  }
  for (size_t j = 0; j < result->len; j++) {
    if (ms_slot_equal(d, ms_list_slot(result, d, j), element)) return true;
  }
  return false;
}

void msrt_list_distinct(const MsList *v, const MsTypeDesc *d, MsList *out) {
  MsList result = empty_list;
  MsMap seen = {0};
  const bool hashed = ms_desc_hashable(d) && v->len > DISTINCT_HASH_THRESHOLD;
  for (size_t i = 0; i < v->len; i++) {
    const uint8_t *element = ms_list_slot(v, d, i);
    if (seen_before(hashed ? &seen : NULL, &result, d, element)) continue;
    ms_list_reserve(&result, d->size, 1);
    ms_slot_copy(d, element, ms_list_slot(&result, d, result.len));
    result.len++;
  }
  ms_map_drop(&seen, d, NULL);
  *out = result;
}

uint8_t msrt_list_join_fast(const MsList *v, const MsTypeDesc *d, const MsString *sep, MsString *out) {
  if (d->kind != MS_KIND_STRING) return 0;
  if (v->len == 0) { *out = ms_string_empty(); return 1; }
  const MsString *items = (const MsString *)(const void *)v->ptr;
  if (v->len == 1) { *out = ms_string_clone(&items[0]); return 1; }
  const MsSpan sep_span = msrt_text(sep);
  size_t total = 0;
  if (sep_span.len != 0 && (!ms_size_mul(sep_span.len, v->len - 1, &total) || total > MSRT_STRING_LIMIT)) {
    msrt_string_limit_post(); *out = ms_string_empty(); return 1;
  }
  bool ascii = msrt_string_is_known_ascii(sep);
  for (size_t i = 0; i < v->len; i++) {
    ascii = ascii && msrt_string_is_known_ascii(&items[i]);
    if (!ms_size_add(total, ms_string_length(&items[i]), &total) || total > MSRT_STRING_LIMIT) {
      msrt_string_limit_post(); *out = ms_string_empty(); return 1;
    }
  }
  MsString result = ms_string_empty();
  const bool small = total <= MS_STRING_INLINE_MAX;
  uint8_t *cursor = small ? result.inline_bytes : msrt_string_block(total, &result);
  const MsSpan first = msrt_text(&items[0]);
  if (first.len != 0) { __builtin_memcpy(cursor, first.ptr, first.len); cursor += first.len; }
  for (size_t i = 1; i < v->len; i++) {
    if (sep_span.len == 1) *cursor++ = sep_span.ptr[0];
    else if (sep_span.len != 0) { __builtin_memcpy(cursor, sep_span.ptr, sep_span.len); cursor += sep_span.len; }
    const MsSpan part = msrt_text(&items[i]);
    if (part.len != 0) { __builtin_memcpy(cursor, part.ptr, part.len); cursor += part.len; }
  }
  if (small) result.tagged |= (uint64_t)total << MS_STRING_INLINE_SHIFT;
  else if (ascii) msrt_string_mark_ascii(&result);
  *out = result;
  return 1;
}

/* ---- sorting ---- */

void msrt_list_sort_in_place(MsList *v, const MsTypeDesc *d, MsCompareFn cmp, uint8_t *env) {
  if (v->len >= 2) ms_sort_checked(v->ptr, v->len, d->size, cmp, env, ms_unwinding);
}

void msrt_list_sorted(const MsList *v, const MsTypeDesc *d, MsCompareFn cmp, uint8_t *env, MsList *out) {
  ms_list_clone_desc(v, d, out);
  msrt_list_sort_in_place(out, d, cmp, env);
}

static bool differences_overflow(const MsList *list) {
  int64_t lowest = INT64_MAX, highest = INT64_MIN;
  for (size_t i = 0; i < list->len; i++) {
    int64_t value = 0;
    __builtin_memcpy(&value, list->ptr + i * sizeof value, sizeof value);
    if (value < lowest) lowest = value;
    if (value > highest) highest = value;
  }
  int64_t spread = 0;
  return __builtin_sub_overflow(highest, lowest, &spread);
}

void msrt_list_sorted_by_difference(const MsList *v, const MsTypeDesc *d, MsCompareFn cmp, uint8_t *env,
                                    int64_t desc, MsList *out) {
  ms_list_clone_desc(v, d, out);
  if (out->len >= 2 && differences_overflow(out)) msrt_list_sort_in_place(out, d, cmp, env);
  else msrt_list_sort_ints(out, desc);
}

static inline int64_t load_int(const uint8_t *items, size_t index) {
  int64_t value = 0;
  __builtin_memcpy(&value, items + index * sizeof value, sizeof value);
  return value;
}

static inline void store_int(uint8_t *items, size_t index, int64_t value) {
  __builtin_memcpy(items + index * sizeof value, &value, sizeof value);
}

static inline uint64_t order_key(int64_t value) { return (uint64_t)value ^ ((uint64_t)1 << 63); }

static int64_t *lsd_sort(int64_t *items, int64_t *spare, size_t count, unsigned low, unsigned high) {
  int64_t *from = items, *to = spare;
  for (unsigned shift = low; shift <= high; shift += RADIX_BITS) {
    const unsigned width = high - shift + 1 < RADIX_BITS ? high - shift + 1 : RADIX_BITS;
    const uint64_t mask = ((uint64_t)1 << width) - 1;
    size_t offsets[RADIX_BUCKETS] = {0};
    for (size_t i = 0; i < count; i++) offsets[(order_key(from[i]) >> shift) & mask]++;
    size_t running = 0;
    bool varies = true;
    for (size_t b = 0; b <= mask; b++) {
      varies = varies && offsets[b] != count;
      const size_t sz = offsets[b];
      offsets[b] = running;
      running += sz;
    }
    if (!varies) continue;
    for (size_t i = 0; i < count; i++) {
      const int64_t val = from[i];
      to[offsets[(order_key(val) >> shift) & mask]++] = val;
    }
    int64_t *swap = from; from = to; to = swap;
  }
  return from;
}

static bool varying_bits(const int64_t *items, size_t count, unsigned *low, unsigned *high) {
  uint64_t any = 0, all = ~(uint64_t)0;
  for (size_t i = 0; i < count; i++) { const uint64_t k = order_key(items[i]); any |= k; all &= k; }
  const uint64_t differ = any ^ all;
  if (differ == 0) return false;
  *low = (unsigned)__builtin_ctzll(differ);
  *high = 63U - (unsigned)__builtin_clzll(differ);
  return true;
}

static void partition_sort_ints(int64_t *items, int64_t *spare, size_t count, unsigned low, unsigned high) {
  const unsigned shift = high - (RADIX_BITS - 1);
  size_t starts[RADIX_BUCKETS + 1] = {0};
  for (size_t i = 0; i < count; i++) starts[((order_key(items[i]) >> shift) & (RADIX_BUCKETS - 1)) + 1]++;
  for (size_t b = 0; b < RADIX_BUCKETS; b++) starts[b + 1] += starts[b];
  size_t next[RADIX_BUCKETS];
  __builtin_memcpy(next, starts, sizeof next);
  for (size_t i = 0; i < count; i++) {
    const int64_t val = items[i];
    spare[next[(order_key(val) >> shift) & (RADIX_BUCKETS - 1)]++] = val;
  }
  for (size_t b = 0; b < RADIX_BUCKETS; b++) {
    const size_t start = starts[b], size = starts[b + 1] - start;
    int64_t *sorted = spare + start;
    if (size > 1 && shift > low) sorted = lsd_sort(spare + start, items + start, size, low, shift - 1);
    if (sorted != items + start) __builtin_memcpy(items + start, sorted, size * sizeof(int64_t));
  }
}

void msrt_list_sort_ints(MsList *v, int64_t desc) {
  if (v->len < 2) return;
  if (v->len <= RADIX_THRESHOLD) {
    for (size_t i = 1; i < v->len; i++) {
      const int64_t held = load_int(v->ptr, i);
      size_t j = i;
      while (j > 0 && load_int(v->ptr, j - 1) > held) { store_int(v->ptr, j, load_int(v->ptr, j - 1)); j--; }
      store_int(v->ptr, j, held);
    }
  } else {
    int64_t *items = (int64_t *)__builtin_assume_aligned(v->ptr, _Alignof(int64_t));
    unsigned low = 0, high = 0;
    if (varying_bits(items, v->len, &low, &high)) {
      int64_t stack_spare[STACK_SPARE_ITEMS];
      const bool on_stack = v->len <= STACK_SPARE_ITEMS;
      int64_t *spare = on_stack ? stack_spare
                                : (int64_t *)__builtin_assume_aligned(ms_alloc(v->len * sizeof(int64_t)),
                                                                      _Alignof(int64_t));
      if (v->len >= PARTITION_MIN && high - low >= RADIX_BITS * 2) partition_sort_ints(items, spare, v->len, low, high);
      else {
        int64_t *sorted = lsd_sort(items, spare, v->len, low, high);
        if (sorted != items) __builtin_memcpy(items, sorted, v->len * sizeof(int64_t));
      }
      if (!on_stack) ms_free(spare);
    }
  }
  if (desc != 0) {
    for (size_t front = 0, back = v->len; front + 1 < back; front++) {
      back--;
      const int64_t held = load_int(v->ptr, front);
      store_int(v->ptr, front, load_int(v->ptr, back));
      store_int(v->ptr, back, held);
    }
  }
}
