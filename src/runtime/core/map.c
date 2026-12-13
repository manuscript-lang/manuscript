/* runtime/core/map.c: consolidated map, set, and descriptor slot natives. */
#include "runtime/core/map.h"

#include "base/alloc.h"
#include "base/hash.h"
#include "runtime/core/alloc.h"
#include "runtime/core/fault.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"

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
    ms_stack_call(drop_call, &c);
    return;
  }
  ms_slot_drop(d, slot);
}

void msrt_slot_copy(const MsTypeDesc *d, const uint8_t *src, uint8_t *dst) {
  if (ms_stack_low()) {
    SlotCall c = {.desc = d, .a = src, .b = dst};
    ms_stack_call(copy_call, &c);
    return;
  }
  ms_slot_copy(d, src, dst);
}

uint8_t msrt_slot_eq(const MsTypeDesc *d, const uint8_t *a, const uint8_t *b) {
  if (!ms_stack_low()) return ms_slot_equal(d, a, b);
  SlotCall c = {.desc = d, .a = a, .b = (uint8_t *)(uintptr_t)b};
  ms_stack_call(eq_call, &c);
  return (uint8_t)c.res;
}

int64_t msrt_slot_hash(const MsTypeDesc *d, const uint8_t *slot) {
  if (!ms_stack_low()) return (int64_t)ms_slot_hash(d, slot);
  SlotCall c = {.desc = d, .a = slot};
  ms_stack_call(hash_call, &c);
  return (int64_t)c.res;
}

int64_t msrt_hash_combine(int64_t a, int64_t b) { return (int64_t)ms_hash_combine((uint64_t)a, (uint64_t)b); }

void msrt_map_new(MsMap *out) { *out = (MsMap){0}; }
void msrt_map_stamp(MsMap *m, const MsTypeDesc *kd) {
  if (m->desc == NULL) m->desc = kd;
}
void msrt_map_drop(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd) { ms_map_drop(m, ms_map_key_desc(m, kd), vd); }
void msrt_map_clear(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd) {
  ms_map_drop(m, ms_map_key_desc(m, kd), vd);
}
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

uint64_t msrt_map_slots(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd) {
  (void)kd, (void)vd;
  return m->used;
}

uint8_t msrt_map_key_at(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint64_t slot,
                        const uint8_t **out) {
  return slot <= INT64_MAX && msrt_map_entry_ptrs(m, kd, vd, (int64_t)slot, out, NULL);
}
uint8_t msrt_map_value_at(const MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint64_t slot,
                          const uint8_t **out) {
  const uint8_t *key = NULL;
  return slot <= INT64_MAX && msrt_map_entry_ptrs(m, kd, vd, (int64_t)slot, &key, out);
}

void msrt_map_add(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint8_t *key, uint8_t *val) {
  ms_map_insert(m, ms_map_key_desc(m, kd), vd, key, val);
}

void msrt_map_add_default(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint8_t *key, uint8_t *val) {
  kd = ms_map_key_desc(m, kd);
  if (!ms_map_insert_if_absent(m, kd, vd, key, val)) {
    ms_slot_drop(kd, key);
    ms_slot_drop(vd, val);
  }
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
  if (m->len == 0) return;
  const MsMapLayout layout = ms_map_layout(kd, vd);
  const MsMapProbe probe = ms_map_probe(m, kd, &layout, key);
  if (ms_unwinding() || probe.entry == MS_MAP_NO_ENTRY) return;
  uint8_t *const entry = ms_table_entry(m, &layout, probe.entry);
  take_value(taken, vd, entry + layout.value_offset);
  ms_slot_drop(kd, entry + layout.key_offset);
  ms_table_unlink(m, &layout, probe.hash, probe.entry);
}

void msrt_map_add_take(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, uint8_t *key, uint8_t *val,
                       MsList *taken) {
  kd = ms_map_key_desc(m, kd);
  *taken = (MsList){0};
  const MsMapLayout layout = ms_map_layout(kd, vd);
  const MsMapProbe probe = ms_map_probe(m, kd, &layout, key);
  if (ms_unwinding()) {
    ms_slot_drop(kd, key);
    ms_slot_drop(vd, val);
    return;
  }
  if (probe.entry != MS_MAP_NO_ENTRY) {
    uint8_t *const slot = ms_table_entry(m, &layout, probe.entry) + layout.value_offset;
    take_value(taken, vd, slot);
    ms_copy_slot(slot, val, vd->size);
    ms_slot_drop(kd, key);
    return;
  }
  uint8_t *const entry = ms_table_next_entry(m, &layout);
  ms_store64(entry, probe.hash);
  ms_copy_slot(entry + layout.key_offset, key, layout.key_size);
  ms_copy_slot(entry + layout.value_offset, val, layout.value_size);
  ms_table_publish(m, probe.hash);
}

void msrt_map_clear_take(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, MsList *taken) {
  kd = ms_map_key_desc(m, kd);
  *taken = (MsList){0};
  const MsMapLayout layout = ms_map_layout(kd, vd);
  if (m->len != 0) ms_list_reserve(taken, vd->size, m->len);
  for (size_t i = 0; i < m->used; i++) {
    const uint8_t *entry = ms_table_entry(m, &layout, i);
    if (ms_table_entry_is_live(entry))
      ms_copy_slot(ms_list_slot(taken, vd, taken->len++), entry + layout.value_offset, vd->size);
  }
  const MsTypeDesc plain = moved_out(vd);
  ms_map_drop(m, kd, &plain);
}

void msrt_map_update(MsMap *m, const MsTypeDesc *kd, const MsTypeDesc *vd, const uint8_t *key, uint8_t *initial,
                     MsUpdateFn step, uint8_t *env) {
  kd = ms_map_key_desc(m, kd);
  const MsMapLayout layout = ms_map_layout(kd, vd);
  const MsMapProbe probe = ms_map_probe(m, kd, &layout, key);
  if (ms_unwinding()) {
    ms_slot_drop(vd, initial);
    return;
  }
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
  const uint8_t *ek = NULL, *ev = NULL;
  while (ms_map_next(other, kd, vd, &cursor, &ek, &ev)) {
    ms_slot_copy(kd, ek, key.ptr);
    if (vd != NULL) ms_slot_copy(vd, ev, value.ptr);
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

/* The live keys in insertion order, each a copy. */
static void collect_keys(const MsMap *m, const MsTypeDesc *kd, MsList *out) {
  if (m->len == 0) {
    *out = (MsList){0};
    return;
  }
  const MsMapLayout layout = ms_map_layout(kd, NULL);
  MsList list = {.ptr = ms_alloc(m->len * kd->size), .len = 0, .cap = m->len};
  for (size_t i = 0; i < m->used; i++) {
    const uint8_t *entry = ms_table_entry(m, &layout, i);
    if (ms_table_entry_is_live(entry)) ms_slot_copy(kd, entry + layout.key_offset, list.ptr + list.len++ * kd->size);
  }
  *out = list;
}

/* ---- set natives ---- */

void msrt_set_add_copy(MsMap *m, const MsTypeDesc *kd, const uint8_t *key) {
  kd = ms_map_key_desc(m, kd);
  const MsMapLayout layout = ms_map_layout(kd, NULL);
  const MsMapProbe probe = ms_map_probe(m, kd, &layout, key);
  if (ms_unwinding() || probe.entry != MS_MAP_NO_ENTRY) return;
  uint8_t *const entry = ms_table_next_entry(m, &layout);
  ms_store64(entry, probe.hash);
  ms_slot_copy(kd, key, entry + layout.key_offset);
  ms_table_publish(m, probe.hash);
}

int64_t msrt_set_length(const MsMap *m, const MsTypeDesc *kd) {
  (void)kd;
  return (int64_t)m->len;
}
uint8_t msrt_set_contains(const MsMap *m, const MsTypeDesc *kd, const uint8_t *key) {
  return msrt_map_contains(m, kd, NULL, key);
}
void msrt_set_remove(MsMap *m, const MsTypeDesc *kd, const uint8_t *key) { msrt_map_remove(m, kd, NULL, key); }
void msrt_set_clear(MsMap *m, const MsTypeDesc *kd) { msrt_map_clear(m, kd, NULL); }
void msrt_set_reserve(MsMap *m, const MsTypeDesc *kd, int64_t n) { msrt_map_reserve(m, kd, NULL, n); }
void msrt_set_values(const MsMap *m, const MsTypeDesc *kd, MsList *out) {
  collect_keys(m, ms_map_key_desc(m, kd), out);
}

void msrt_set_add(MsMap *m, const MsTypeDesc *kd, uint8_t *key) {
  kd = ms_map_key_desc(m, kd);
  if (!ms_map_insert_if_absent(m, kd, NULL, key, NULL)) ms_slot_drop(kd, key);
}
