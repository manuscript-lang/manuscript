/* runtime/core/map.c: consolidated map, set, and descriptor slot natives. */
#include "runtime/core/map.h"

#include "base/alloc.h"
#include "base/hash.h"
#include "runtime/core/fault.h"
#include "runtime/core/scratch.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"

/* ---- slot and hash natives ---- */

typedef struct SlotCall {
  const MsTypeDesc *desc;
  const uint8_t *a;
  uint8_t *b;
  uint64_t result;
} SlotCall;

static void drop_call(void *argument) { SlotCall *c = argument; ms_slot_drop(c->desc, c->b); }
static void copy_call(void *argument) { SlotCall *c = argument; ms_slot_copy(c->desc, c->a, c->b); }
static void eq_call(void *argument) { SlotCall *c = argument; c->result = ms_slot_equal(c->desc, c->a, c->b); }
static void hash_call(void *argument) { SlotCall *c = argument; c->result = ms_slot_hash(c->desc, c->a); }

void msrt_slot_drop(const MsTypeDesc *d, uint8_t *slot) {
  if (ms_stack_low()) { SlotCall c = {.desc = d, .b = slot}; ms_stack_call(drop_call, &c); return; }
  ms_slot_drop(d, slot);
}

void msrt_slot_copy(const MsTypeDesc *d, const uint8_t *src, uint8_t *dst) {
  if (ms_stack_low()) { SlotCall c = {.desc = d, .a = src, .b = dst}; ms_stack_call(copy_call, &c); return; }
  ms_slot_copy(d, src, dst);
}

uint8_t msrt_slot_eq(const MsTypeDesc *d, const uint8_t *a, const uint8_t *b) {
  if (ms_stack_low()) {
    SlotCall c = {.desc = d, .a = a, .b = (uint8_t *)(uintptr_t)b};
    ms_stack_call(eq_call, &c);
    return (uint8_t)c.result;
  }
  return ms_slot_equal(d, a, b);
}

int64_t msrt_slot_hash(const MsTypeDesc *d, const uint8_t *slot) {
  if (ms_stack_low()) { SlotCall c = {.desc = d, .a = slot}; ms_stack_call(hash_call, &c); return (int64_t)c.result; }
  return (int64_t)ms_slot_hash(d, slot);
}

int64_t msrt_hash_combine(int64_t a, int64_t b) { return (int64_t)ms_hash_combine((uint64_t)a, (uint64_t)b); }

/* ---- map natives ---- */

void msrt_map_new(MsMap *out) { *out = (MsMap){0}; }
void msrt_map_stamp(MsMap *m, const MsTypeDesc *kd) { if (m->desc == NULL) m->desc = kd; }
void msrt_map_drop(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd) { ms_map_drop(m, ms_map_key_desc(m, kd), vd); }
void msrt_map_clear(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd) { ms_map_drop(m, ms_map_key_desc(m, kd), vd); }
/* The descriptors are part of the generic native call and unused here. */
int64_t msrt_map_length(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd) {
  (void)kd;
  (void)vd;
  return (int64_t)m->len;
}
int64_t msrt_map_slot_count(const MsMap *m) { return (int64_t)m->used; }

void msrt_map_reserve(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, int64_t n) {
  if (n > 0) ms_map_reserve(m, ms_map_key_desc(m, kd), vd, (size_t)n);
}

uint8_t msrt_map_entry_ptrs(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, int64_t i,
                            const uint8_t **key_out, const uint8_t **val_out) {
  if (i < 0 || (uint64_t)i >= m->used) return 0;
  const MsMapLayout layout = ms_map_layout(ms_map_key_desc(m, kd), vd);
  const uint8_t *entry = ms_table_entry(m, &layout, (size_t)i);
  if (!ms_table_entry_is_live(entry)) return 0;
  *key_out = entry + layout.key_offset;
  if (val_out != NULL) *val_out = entry + layout.value_offset;
  return 1;
}

void msrt_map_add(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint8_t *key, uint8_t *val) {
  ms_map_insert(m, ms_map_key_desc(m, kd), vd, key, val);
}

void msrt_map_add_default(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint8_t *key, uint8_t *val) {
  kd = ms_map_key_desc(m, kd);
  if (!ms_map_insert_if_absent(m, kd, vd, key, val)) { ms_slot_drop(kd, key); ms_slot_drop(vd, val); }
}

void msrt_map_remove(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key) {
  (void)ms_map_remove(m, ms_map_key_desc(m, kd), vd, key);
}

static MsTypeDesc moved_out(const MsTypeDesc *vd) {
  return (MsTypeDesc){.size = vd->size, .align = vd->align, .kind = MS_KIND_POD};
}

static void take_value(MsList *taken, const MsTypeDesc *vd, const uint8_t *value) {
  *taken = (MsList){0};
  ms_list_reserve(taken, vd->size, 1);
  ms_copy_slot(taken->ptr, value, vd->size);
  taken->len = 1;
}

void msrt_map_remove_take(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key, MsList *taken) {
  kd = ms_map_key_desc(m, kd);
  *taken = (MsList){0};
  const MsMapLayout layout = ms_map_layout(kd, vd);
  const MsMapProbe probe = m->len == 0 ? (MsMapProbe){.entry = MS_MAP_NO_ENTRY} : ms_map_probe(m, kd, &layout, key);
  if (ms_unwinding()) return;
  if (probe.entry != MS_MAP_NO_ENTRY) {
    take_value(taken, vd, ms_table_entry(m, &layout, probe.entry) + layout.value_offset);
    const MsTypeDesc plain = moved_out(vd);
    (void)ms_map_remove(m, kd, &plain, key);
  }
}

void msrt_map_add_take(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint8_t *key, uint8_t *val,
                       MsList *taken) {
  kd = ms_map_key_desc(m, kd);
  *taken = (MsList){0};
  const MsMapLayout layout = ms_map_layout(kd, vd);
  const MsMapProbe probe = ms_map_probe(m, kd, &layout, key);
  if (ms_unwinding()) { ms_slot_drop(kd, key); ms_slot_drop(vd, val); return; }
  if (probe.entry != MS_MAP_NO_ENTRY) {
    take_value(taken, vd, ms_table_entry(m, &layout, probe.entry) + layout.value_offset);
  }
  const MsTypeDesc plain = moved_out(vd);
  ms_map_insert(m, kd, &plain, key, val);
}

void msrt_map_clear_take(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, MsList *taken) {
  kd = ms_map_key_desc(m, kd);
  *taken = (MsList){0};
  const MsMapLayout layout = ms_map_layout(kd, vd);
  if (m->len != 0) ms_list_reserve(taken, vd->size, m->len);
  for (size_t number = 0; number < m->used; number++) {
    const uint8_t *entry = ms_table_entry(m, &layout, number);
    if (ms_table_entry_is_live(entry)) {
      ms_copy_slot(ms_list_slot(taken, vd, taken->len), entry + layout.value_offset, vd->size);
      taken->len++;
    }
  }
  const MsTypeDesc plain = moved_out(vd);
  ms_map_drop(m, kd, &plain);
}

void msrt_map_update(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key, uint8_t *initial,
                     MsUpdateFn step, uint8_t *env) {
  kd = ms_map_key_desc(m, kd);
  const MsMapLayout layout = ms_map_layout(kd, vd);
  const MsMapProbe probe = ms_map_probe(m, kd, &layout, key);
  if (ms_unwinding()) { ms_slot_drop(vd, initial); return; }
  uint8_t *entry = NULL;
  if (probe.entry == MS_MAP_NO_ENTRY) {
    entry = ms_table_next_entry(m, &layout);
    ms_store64(entry, probe.hash);
    ms_slot_copy(kd, key, entry + layout.key_offset);
    ms_copy_slot(entry + layout.value_offset, initial, layout.value_size);
    ms_table_publish(m, probe.hash);
  } else {
    entry = ms_table_entry(m, &layout, probe.entry);
    ms_slot_drop(vd, initial);
  }
  step(env, entry + layout.value_offset);
}

void msrt_map_merge(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const MsMap *other) {
  kd = ms_map_key_desc(m, kd);
  if (other->len == 0) return;
  const MsMapLayout layout = ms_map_layout(kd, vd);
  MsrtScratch key, value;
  msrt_scratch_open(&key, layout.key_size);
  msrt_scratch_open(&value, layout.value_size);
  size_t cursor = 0;
  const uint8_t *entry_key = NULL, *entry_value = NULL;
  while (ms_map_next(other, kd, vd, &cursor, &entry_key, &entry_value)) {
    ms_slot_copy(kd, entry_key, key.ptr);
    if (vd != NULL) ms_slot_copy(vd, entry_value, value.ptr);
    ms_map_insert(m, kd, vd, key.ptr, value.ptr);
    if (ms_unwinding()) break;
  }
  msrt_scratch_close(&key);
  msrt_scratch_close(&value);
}

uint8_t msrt_map_contains(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key) {
  return ms_map_has(m, ms_map_key_desc(m, kd), vd, key);
}

const uint8_t *msrt_map_get_ptr(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key) {
  return ms_map_get(m, ms_map_key_desc(m, kd), vd, key);
}

uint8_t msrt_map_get(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key, uint8_t *out) {
  const uint8_t *value = msrt_map_get_ptr(m, kd, vd, key);
  if (value == NULL) return 0;
  ms_slot_copy(vd, value, out);
  return 1;
}

static void collect(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, bool keys, MsList *out) {
  const MsTypeDesc *d = keys || vd == NULL ? kd : vd;
  if (m->len == 0) { *out = (MsList){0}; return; }
  const MsMapLayout layout = ms_map_layout(kd, vd);
  const size_t offset = keys ? layout.key_offset : layout.value_offset;
  MsList list = {.ptr = ms_alloc(m->len * d->size), .len = 0, .cap = m->len};
  for (size_t number = 0; number < m->used; number++) {
    const uint8_t *entry = ms_table_entry(m, &layout, number);
    if (ms_table_entry_is_live(entry)) {
      ms_slot_copy(d, entry + offset, list.ptr + list.len * d->size);
      list.len++;
    }
  }
  *out = list;
}

void msrt_map_keys(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, MsList *out) {
  collect(m, ms_map_key_desc(m, kd), vd, true, out);
}

void msrt_map_values(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, MsList *out) {
  collect(m, ms_map_key_desc(m, kd), vd, false, out);
}

/* ---- set natives ---- */

static void add_copy(MsMap *m, const MsTypeDesc *kd, const uint8_t *key, bool check) {
  if (check && (ms_map_has(m, kd, NULL, key) || ms_unwinding())) return;
  MsrtScratch copy;
  msrt_scratch_open(&copy, kd->size);
  ms_slot_copy(kd, key, copy.ptr);
  ms_map_insert(m, kd, NULL, copy.ptr, NULL);
  msrt_scratch_close(&copy);
}

void msrt_set_add_copy(MsMap *m, const MsTypeDesc *kd, const uint8_t *key) { add_copy(m, ms_map_key_desc(m, kd), key, true); }
int64_t msrt_set_length(const MsMap *m, const MsTypeDesc *kd) {
  (void)kd;
  return (int64_t)m->len;
}
uint8_t msrt_set_contains(const MsMap *m, const MsTypeDesc *kd, const uint8_t *key) { return msrt_map_contains(m, kd, NULL, key); }
void msrt_set_remove(MsMap *m, const MsTypeDesc *kd, const uint8_t *key) { msrt_map_remove(m, kd, NULL, key); }
void msrt_set_clear(MsMap *m, const MsTypeDesc *kd) { msrt_map_clear(m, kd, NULL); }
void msrt_set_reserve(MsMap *m, const MsTypeDesc *kd, int64_t n) { msrt_map_reserve(m, kd, NULL, n); }
void msrt_set_values(const MsMap *m, const MsTypeDesc *kd, MsList *out) { msrt_map_keys(m, kd, NULL, out); }

void msrt_set_add(MsMap *m, const MsTypeDesc *kd, uint8_t *key) {
  kd = ms_map_key_desc(m, kd);
  if (!ms_map_insert_if_absent(m, kd, NULL, key, NULL)) ms_slot_drop(kd, key);
}

typedef struct Membership {
  const MsMap *other;
  const MsTypeDesc *other_kd;
  bool wanted;
} Membership;

static bool has_membership(const Membership *test, const uint8_t *key) {
  return ms_map_has(test->other, test->other_kd, NULL, key) == test->wanted;
}

static void copy_matching(const MsMap *a, const MsTypeDesc *kd, const Membership *test, bool check, MsMap *out) {
  size_t cursor = 0;
  const uint8_t *key = NULL, *unused = NULL;
  while (ms_map_next(a, kd, NULL, &cursor, &key, &unused)) {
    if (has_membership(test, key)) add_copy(out, kd, key, check);
  }
}

static bool all_keys_have(const MsMap *a, const MsTypeDesc *a_kd, const Membership *test) {
  size_t cursor = 0;
  const uint8_t *key = NULL, *unused = NULL;
  while (ms_map_next(a, a_kd, NULL, &cursor, &key, &unused)) {
    if (!has_membership(test, key)) return false;
  }
  return true;
}

void msrt_set_union(const MsMap *a, const MsTypeDesc *kd, const MsMap *b, MsMap *out) {
  kd = ms_map_key_desc(a, kd);
  ms_map_clone(a, kd, NULL, out);
  size_t cursor = 0;
  const uint8_t *key = NULL, *unused = NULL;
  while (ms_map_next(b, kd, NULL, &cursor, &key, &unused)) add_copy(out, kd, key, true);
}

void msrt_set_intersection(const MsMap *a, const MsTypeDesc *kd, const MsMap *b, MsMap *out) {
  *out = (MsMap){.desc = a->desc};
  if (b->len == 0) return;
  const Membership test = {.other = b, .other_kd = ms_map_key_desc(b, kd), .wanted = true};
  copy_matching(a, ms_map_key_desc(a, kd), &test, false, out);
}

void msrt_set_difference(const MsMap *a, const MsTypeDesc *kd, const MsMap *b, MsMap *out) {
  *out = (MsMap){.desc = a->desc};
  const Membership test = {.other = b, .other_kd = ms_map_key_desc(b, kd), .wanted = false};
  copy_matching(a, ms_map_key_desc(a, kd), &test, false, out);
}

void msrt_set_symmetric_difference(const MsMap *a, const MsTypeDesc *kd, const MsMap *b, MsMap *out) {
  const MsTypeDesc *left_kd = ms_map_key_desc(a, kd);
  msrt_set_difference(a, kd, b, out);
  const Membership test = {.other = a, .other_kd = left_kd, .wanted = false};
  copy_matching(b, left_kd, &test, true, out);
}

uint8_t msrt_set_is_subset_of(const MsMap *a, const MsTypeDesc *kd, const MsMap *b) {
  if (a->len > b->len) return 0;
  const Membership test = {.other = b, .other_kd = ms_map_key_desc(b, kd), .wanted = true};
  return all_keys_have(a, ms_map_key_desc(a, kd), &test);
}

uint8_t msrt_set_is_superset_of(const MsMap *a, const MsTypeDesc *kd, const MsMap *b) {
  return msrt_set_is_subset_of(b, ms_map_key_desc(a, kd), a);
}

uint8_t msrt_set_is_disjoint_from(const MsMap *a, const MsTypeDesc *kd, const MsMap *b) {
  if (a->len == 0 || b->len == 0) return 1;
  const MsMap *small = a->len <= b->len ? a : b;
  const MsMap *large = a->len <= b->len ? b : a;
  const Membership test = {.other = large, .other_kd = ms_map_key_desc(large, kd), .wanted = false};
  return all_keys_have(small, ms_map_key_desc(small, kd), &test);
}
