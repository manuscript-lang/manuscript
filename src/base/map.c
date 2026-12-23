/* Owns the erased tier of the map: probing, insertion, removal, copy and equality driven by type
 * descriptors (see map.h). The key-independent table work is in table.c. */
#include "base/map.h"

#include "base/alloc.h"

static uint64_t int_hash(const void *context, const uint8_t *key) {
  (void)context;
  return ms_hash_int(ms_load64(key));
}

static bool int_equal(const void *context, const uint8_t *stored, const uint8_t *key) {
  (void)context;
  return ms_load64(stored) == ms_load64(key);
}

static uint64_t string_hash(const void *context, const uint8_t *key) {
  (void)context;
  return ms_string_hash_inline((const MsString *)(const void *)key);
}

static bool string_equal(const void *context, const uint8_t *stored, const uint8_t *key) {
  (void)context;
  const MsString *a = (const MsString *)(const void *)stored;
  const MsString *b = (const MsString *)(const void *)key;
  if (a->low_bits == b->low_bits && a->tagged == b->tagged) return true;
  if (ms_string_is_inline(a) && ms_string_is_inline(b)) return false;
  return ms_string_equal(a, b);
}

/* Plain bits without padding: equal when the bytes are equal. */
static uint64_t blob_hash(const void *context, const uint8_t *key) {
  const MsTypeDesc *desc = context;
  return ms_hash_span(ms_span_of(key, desc->size));
}

static bool blob_equal(const void *context, const uint8_t *stored, const uint8_t *key) {
  const MsTypeDesc *desc = context;
  return __builtin_memcmp(stored, key, desc->size) == 0;
}

/* A user's hash is often the identity of a couple of small ints, whose runs of consecutive values would
 * cluster under linear probing, so the table sees a mixed hash. */
static uint64_t desc_hash(const void *context, const uint8_t *key) { return ms_hash_int(ms_slot_hash(context, key)); }

static bool desc_equal(const void *context, const uint8_t *stored, const uint8_t *key) {
  return ms_slot_equal(context, stored, key);
}

static const MsKeyOps int_keys = {.cheap_equal = true, .hash = int_hash, .equal = int_equal};
static const MsKeyOps string_keys = {.cheap_equal = false, .hash = string_hash, .equal = string_equal};
static const MsKeyOps blob_keys = {.cheap_equal = true, .hash = blob_hash, .equal = blob_equal};
static const MsKeyOps desc_keys = {.cheap_equal = false, .hash = desc_hash, .equal = desc_equal};

static bool (*map_unwinding)(void) = NULL;

void ms_map_set_unwinding(bool (*unwinding)(void)) { map_unwinding = unwinding; }

bool ms_map_is_unwinding(void) { return map_unwinding != NULL && map_unwinding(); }

static inline bool is_unwinding(void) { return ms_map_is_unwinding(); }

static inline MS_ALWAYS_INLINE MsMapProbe probe_inline(const MsMap *map, const MsTypeDesc *key,
                                                       const MsMapLayout *layout, const uint8_t *key_slot) {
  MsMapProbe probe = {0, MS_MAP_NO_ENTRY};
  if (key->kind == MS_KIND_INT) {
    probe.hash = ms_table_hash(&int_keys, key, key_slot);
    probe.entry = ms_table_find(&int_keys, key, map, layout, key_slot, probe.hash);
  } else if (key->kind == MS_KIND_STRING) {
    probe.hash = ms_table_hash(&string_keys, key, key_slot);
    probe.entry = ms_table_find(&string_keys, key, map, layout, key_slot, probe.hash);
  } else if (key->kind == MS_KIND_POD && key->eq == NULL && key->hash == NULL) {
    probe.hash = ms_table_hash(&blob_keys, key, key_slot);
    probe.entry = ms_table_find(&blob_keys, key, map, layout, key_slot, probe.hash);
  } else {
    probe.hash = ms_table_hash(&desc_keys, key, key_slot);
    if (is_unwinding()) return probe;
    probe.entry = ms_table_find(&desc_keys, key, map, layout, key_slot, probe.hash);
    if (is_unwinding()) probe.entry = MS_MAP_NO_ENTRY;
  }
  return probe;
}

static inline MS_ALWAYS_INLINE MsMapProbe probe_slot_inline(const MsMap *map, const MsTypeDesc *key,
                                                            const MsMapLayout *layout, const uint8_t *key_slot,
                                                            size_t *slot_out, bool *unwound) {
  MsMapProbe probe = {0, MS_MAP_NO_ENTRY};
  *slot_out = SIZE_MAX;
  *unwound = false;
  if (key->kind == MS_KIND_INT) {
    probe.hash = ms_table_hash(&int_keys, key, key_slot);
    probe.entry = ms_table_find_slot(&int_keys, key, map, layout, key_slot, probe.hash, slot_out);
  } else if (key->kind == MS_KIND_STRING) {
    probe.hash = ms_table_hash(&string_keys, key, key_slot);
    probe.entry = ms_table_find_slot(&string_keys, key, map, layout, key_slot, probe.hash, slot_out);
  } else if (key->kind == MS_KIND_POD && key->eq == NULL && key->hash == NULL) {
    probe.hash = ms_table_hash(&blob_keys, key, key_slot);
    probe.entry = ms_table_find_slot(&blob_keys, key, map, layout, key_slot, probe.hash, slot_out);
  } else {
    probe.hash = ms_table_hash(&desc_keys, key, key_slot);
    if (is_unwinding()) {
      *unwound = true;
      return probe;
    }
    probe.entry = ms_table_find_slot(&desc_keys, key, map, layout, key_slot, probe.hash, slot_out);
    if (is_unwinding()) {
      *unwound = true;
      probe.entry = MS_MAP_NO_ENTRY;
    }
  }
  return probe;
}

MsMapProbe ms_map_probe(const MsMap *map, const MsTypeDesc *key, const MsMapLayout *layout, const uint8_t *key_slot) {
  return probe_inline(map, key, layout, key_slot);
}

bool ms_map_has(const MsMap *map, const MsTypeDesc *key, const MsTypeDesc *value, const uint8_t *key_slot) {
  if (map->len == 0) return false;
  if (value == NULL) {
    if (key->kind == MS_KIND_INT) {
      const MsMapLayout layout = {.key_offset = 8, .value_offset = 16, .stride = 16, .key_size = 8, .value_size = 0};
      const uint64_t hash = ms_table_hash(&int_keys, NULL, key_slot);
      return ms_table_find(&int_keys, NULL, map, &layout, key_slot, hash) != MS_MAP_NO_ENTRY;
    }
    if (key->kind == MS_KIND_STRING) {
      const MsMapLayout layout = {.key_offset = 8, .value_offset = 24, .stride = 24, .key_size = 16, .value_size = 0};
      const uint64_t hash = ms_table_hash(&string_keys, NULL, key_slot);
      return ms_table_find(&string_keys, NULL, map, &layout, key_slot, hash) != MS_MAP_NO_ENTRY;
    }
  }
  const MsMapLayout layout = ms_map_layout(key, value);
  const MsMapProbe probe = probe_inline(map, key, &layout, key_slot);
  return probe.entry != MS_MAP_NO_ENTRY;
}

const uint8_t *ms_map_get(const MsMap *map, const MsTypeDesc *key, const MsTypeDesc *value, const uint8_t *key_slot) {
  if (map->len == 0 || value == NULL) return NULL;
  const MsMapLayout layout = ms_map_layout(key, value);
  const MsMapProbe probe = probe_inline(map, key, &layout, key_slot);
  if (probe.entry == MS_MAP_NO_ENTRY) return NULL;
  return ms_table_entry(map, &layout, probe.entry) + layout.value_offset;
}

void ms_map_reserve(MsMap *map, const MsTypeDesc *key, const MsTypeDesc *value, size_t count) {
  const MsMapLayout layout = ms_map_layout(key, value);
  size_t total = 0;
  if (ms_size_add(map->used, count, &total)) ms_table_reserve(map, &layout, total);
}

/* An `Int` key with a plain value of `size` bytes (a constant at each call, eight or one): the layout is constant, so the
 * probe, the copies and the publish compile to a few instructions with no descriptor reads. */
static inline MS_ALWAYS_INLINE void insert_int_plain(MsMap *map, const uint8_t *key_slot, const uint8_t *value_slot,
                                                     size_t size) {
  const MsMapLayout layout = {.key_offset = 8, .value_offset = 16, .stride = 24, .key_size = 8, .value_size = size};
  const uint64_t hash = ms_table_hash(&int_keys, NULL, key_slot);
  size_t slot = SIZE_MAX;
  const size_t found = ms_table_find_slot(&int_keys, NULL, map, &layout, key_slot, hash, &slot);
  if (found != MS_MAP_NO_ENTRY) {
    __builtin_memcpy(ms_table_entry(map, &layout, found) + layout.value_offset, value_slot, size);
    return;
  }
  uint8_t *entry = ms_table_next_entry_slot(map, &layout, &slot);
  ms_store64(entry, hash);
  ms_store64(entry + layout.key_offset, ms_load64(key_slot));
  __builtin_memcpy(entry + layout.value_offset, value_slot, size);
  ms_table_publish_at(map, hash, slot);
}

/* A `String` key with a plain value of `size` bytes: constant 32-byte stride, no descriptor reads, and no value drop. */
static inline MS_ALWAYS_INLINE void insert_str_plain(MsMap *map, uint8_t *key_slot, const uint8_t *value_slot,
                                                     size_t size) {
  const MsMapLayout layout = {.key_offset = 8, .value_offset = 24, .stride = 32, .key_size = 16, .value_size = size};
  const uint64_t hash = ms_table_hash(&string_keys, NULL, key_slot);
  size_t slot = SIZE_MAX;
  const size_t found = ms_table_find_slot(&string_keys, NULL, map, &layout, key_slot, hash, &slot);
  if (found != MS_MAP_NO_ENTRY) {
    MsString *incoming = (MsString *)(void *)key_slot;
    if ((incoming->tagged >> MS_STRING_TAG_SHIFT) == 0) ms_string_release(incoming);
    __builtin_memcpy(ms_table_entry(map, &layout, found) + layout.value_offset, value_slot, size);
    return;
  }
  uint8_t *entry = ms_table_next_entry_slot(map, &layout, &slot);
  ms_store64(entry, hash);
  __builtin_memcpy(entry + layout.key_offset, key_slot, 16);
  __builtin_memcpy(entry + layout.value_offset, value_slot, size);
  ms_table_publish_at(map, hash, slot);
}

void ms_map_insert(MsMap *map, const MsTypeDesc *key, const MsTypeDesc *value, uint8_t *key_slot, uint8_t *value_slot) {
  if (value != NULL && value->align <= 8 && (key->kind == MS_KIND_INT || key->kind == MS_KIND_STRING)) {
    const bool word = value->size == 8 && (value->kind == MS_KIND_INT || value->kind == MS_KIND_FLOAT);
    const bool flag = value->size == 1 && value->kind == MS_KIND_BOOL;
    if (key->kind == MS_KIND_INT && word) {
      insert_int_plain(map, key_slot, value_slot, 8);
      return;
    }
    if (key->kind == MS_KIND_INT && flag) {
      insert_int_plain(map, key_slot, value_slot, 1);
      return;
    }
    if (key->kind == MS_KIND_STRING && word) {
      insert_str_plain(map, key_slot, value_slot, 8);
      return;
    }
    if (key->kind == MS_KIND_STRING && flag) {
      insert_str_plain(map, key_slot, value_slot, 1);
      return;
    }
  }
  const MsMapLayout layout = ms_map_layout(key, value);
  size_t slot = SIZE_MAX;
  bool unwound = false;
  const MsMapProbe probe = probe_slot_inline(map, key, &layout, key_slot, &slot, &unwound);
  if (unwound) {
    ms_slot_drop(key, key_slot);
    if (value != NULL) ms_slot_drop(value, value_slot);
    return;
  }
  if (probe.entry != MS_MAP_NO_ENTRY) { /* the key exists: the new key is dropped and the value replaced */
    uint8_t *stored = ms_table_entry(map, &layout, probe.entry) + layout.value_offset;
    ms_slot_drop(key, key_slot);
    if (value != NULL) {
      ms_slot_drop(value, stored);
      __builtin_memcpy(stored, value_slot, layout.value_size);
    }
    return;
  }
  uint8_t *entry = ms_table_next_entry_slot(map, &layout, &slot);
  ms_store64(entry, probe.hash);
  ms_copy_slot(entry + layout.key_offset, key_slot, layout.key_size);
  if (value != NULL) ms_copy_slot(entry + layout.value_offset, value_slot, layout.value_size);
  ms_table_publish_at(map, probe.hash, slot);
}

static inline MS_ALWAYS_INLINE bool insert_if_absent_int_set(MsMap *map, const uint8_t *key_slot) {
  const MsMapLayout layout = {.key_offset = 8, .value_offset = 16, .stride = 16, .key_size = 8, .value_size = 0};
  const uint64_t hash = ms_table_hash(&int_keys, NULL, key_slot);
  size_t slot = SIZE_MAX;
  if (ms_table_find_slot(&int_keys, NULL, map, &layout, key_slot, hash, &slot) != MS_MAP_NO_ENTRY) return false;
  uint8_t *entry = ms_table_next_entry_slot(map, &layout, &slot);
  ms_store64(entry, hash);
  ms_store64(entry + layout.key_offset, ms_load64(key_slot));
  ms_table_publish_at(map, hash, slot);
  return true;
}

static inline MS_ALWAYS_INLINE bool insert_if_absent_str_set(MsMap *map, const uint8_t *key_slot) {
  const MsMapLayout layout = {.key_offset = 8, .value_offset = 24, .stride = 24, .key_size = 16, .value_size = 0};
  const uint64_t hash = ms_table_hash(&string_keys, NULL, key_slot);
  size_t slot = SIZE_MAX;
  if (ms_table_find_slot(&string_keys, NULL, map, &layout, key_slot, hash, &slot) != MS_MAP_NO_ENTRY) return false;
  uint8_t *entry = ms_table_next_entry_slot(map, &layout, &slot);
  ms_store64(entry, hash);
  __builtin_memcpy(entry + layout.key_offset, key_slot, 16);
  ms_table_publish_at(map, hash, slot);
  return true;
}

bool ms_map_insert_if_absent(MsMap *map, const MsTypeDesc *key, const MsTypeDesc *value, uint8_t *key_slot,
                             uint8_t *value_slot) {
  if (value == NULL) {
    if (key->kind == MS_KIND_INT) return insert_if_absent_int_set(map, key_slot);
    if (key->kind == MS_KIND_STRING) return insert_if_absent_str_set(map, key_slot);
  }
  const MsMapLayout layout = ms_map_layout(key, value);
  size_t slot = SIZE_MAX;
  bool unwound = false;
  const MsMapProbe probe = probe_slot_inline(map, key, &layout, key_slot, &slot, &unwound);
  if (unwound || probe.entry != MS_MAP_NO_ENTRY) return false;
  uint8_t *entry = ms_table_next_entry_slot(map, &layout, &slot);
  ms_store64(entry, probe.hash);
  ms_copy_slot(entry + layout.key_offset, key_slot, layout.key_size);
  if (value != NULL) ms_copy_slot(entry + layout.value_offset, value_slot, layout.value_size);
  ms_table_publish_at(map, probe.hash, slot);
  return true;
}

bool ms_map_remove(MsMap *map, const MsTypeDesc *key, const MsTypeDesc *value, const uint8_t *key_slot) {
  if (map->len == 0) return false;
  const MsMapLayout layout = ms_map_layout(key, value);
  const MsMapProbe probe = probe_inline(map, key, &layout, key_slot);
  if (probe.entry == MS_MAP_NO_ENTRY) return false;
  uint8_t *entry = ms_table_entry(map, &layout, probe.entry);
  ms_slot_drop(key, entry + layout.key_offset);
  if (value != NULL) ms_slot_drop(value, entry + layout.value_offset);
  ms_table_unlink(map, &layout, probe.hash, probe.entry);
  return true;
}

void ms_map_drop(MsMap *map, const MsTypeDesc *key, const MsTypeDesc *value) {
  if (map->slots == NULL) return;
  const MsMapLayout layout = ms_map_layout(key, value);
  if (!ms_desc_drop_is_noop(key) || (value != NULL && !ms_desc_drop_is_noop(value))) {
    for (size_t number = 0; number < map->used; number++) {
      uint8_t *entry = ms_table_entry(map, &layout, number);
      if (!ms_table_entry_is_live(entry)) continue;
      ms_slot_drop(key, entry + layout.key_offset);
      if (value != NULL) ms_slot_drop(value, entry + layout.value_offset);
    }
  }
  ms_table_free(map);
}

void ms_map_clone(const MsMap *source, const MsTypeDesc *key, const MsTypeDesc *value, MsMap *out) {
  const MsMapLayout layout = ms_map_layout(key, value);
  ms_table_copy_shape(source, &layout, out);
  if (ms_desc_is_plain(key) && (value == NULL || ms_desc_is_plain(value)))
    return; /* nothing is owned: the bitwise copy is the clone */
  /* The shape copy left each owned part shared with the source: deep-copy them, entry by entry in order. */
  size_t from_number = 0;
  for (size_t number = 0; number < out->used; number++) {
    while (!ms_table_entry_is_live(ms_table_entry(source, &layout, from_number))) from_number++;
    const uint8_t *from = ms_table_entry(source, &layout, from_number++);
    uint8_t *to = ms_table_entry(out, &layout, number);
    ms_slot_copy(key, from + layout.key_offset, to + layout.key_offset);
    if (is_unwinding()) {
      for (size_t prev = number; prev > 0; prev--) {
        uint8_t *pe = ms_table_entry(out, &layout, prev - 1);
        ms_slot_drop(key, pe + layout.key_offset);
        if (value != NULL) ms_slot_drop(value, pe + layout.value_offset);
      }
      ms_table_free(out);
      *out = (MsMap){0};
      return;
    }
    if (value != NULL) {
      ms_slot_copy(value, from + layout.value_offset, to + layout.value_offset);
      if (is_unwinding()) {
        ms_slot_drop(key, to + layout.key_offset);
        for (size_t prev = number; prev > 0; prev--) {
          uint8_t *pe = ms_table_entry(out, &layout, prev - 1);
          ms_slot_drop(key, pe + layout.key_offset);
          ms_slot_drop(value, pe + layout.value_offset);
        }
        ms_table_free(out);
        *out = (MsMap){0};
        return;
      }
    }
  }
}

bool ms_map_equal(const MsMap *a, const MsMap *b, const MsTypeDesc *key, const MsTypeDesc *value) {
  if (a->len != b->len) return false;
  const MsMapLayout layout = ms_map_layout(key, value);
  for (size_t number = 0; number < a->used; number++) {
    const uint8_t *entry = ms_table_entry(a, &layout, number);
    if (!ms_table_entry_is_live(entry)) continue;
    const MsMapProbe probe = probe_inline(b, key, &layout, entry + layout.key_offset);
    if (probe.entry == MS_MAP_NO_ENTRY) return false;
    const uint8_t *other = ms_table_entry(b, &layout, probe.entry);
    if (value != NULL && !ms_slot_equal(value, entry + layout.value_offset, other + layout.value_offset)) return false;
  }
  return true;
}

bool ms_map_next(const MsMap *map, const MsTypeDesc *key, const MsTypeDesc *value, size_t *cursor,
                 const uint8_t **key_slot, const uint8_t **value_slot) {
  const MsMapLayout layout = ms_map_layout(key, value);
  while (*cursor < map->used) {
    const uint8_t *entry = ms_table_entry(map, &layout, (*cursor)++);
    if (ms_table_entry_is_live(entry)) {
      *key_slot = entry + layout.key_offset;
      *value_slot = value != NULL ? entry + layout.value_offset : NULL;
      return true;
    }
  }
  return false;
}
