/* Unit test of base/map.h and base/desc.h: the erased and specialized tiers of maps and sets. */
#include <stdio.h>

#include "base/map.h"
#include "base/strbuild.h"

static int failures = 0;

#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      (void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
      failures++;                                                           \
    }                                                                       \
  } while (0)

MS_MAP_DEFINE(IdMap, id_map, uint32_t, uint64_t, ms_hash_u32_key, ms_equal_u32_key)
MS_SET_DEFINE(IdSet, id_set, uint32_t, ms_hash_u32_key, ms_equal_u32_key)

static MsString number_text(uint64_t value) {
  MsStrBuild builder = ms_strbuild_new();
  ms_strbuild_append_text(&builder, "key-number-");
  ms_strbuild_append_u64(&builder, value);
  const MsString text = ms_strbuild_finish(&builder);
  ms_strbuild_free(&builder);
  return text;
}

static void test_erased_string_map(void) {
  MsMap map = {0};
  for (int64_t i = 0; i < 200; i++) {
    MsString key = number_text((uint64_t)i);
    int64_t value = i * 10;
    ms_map_insert(&map, &ms_desc_string, &ms_desc_int, (uint8_t *)&key, (uint8_t *)&value);
  }
  CHECK(map.len == 200);
  MsString probe = number_text(77);
  const uint8_t *found = ms_map_get(&map, &ms_desc_string, &ms_desc_int, (const uint8_t *)&probe);
  CHECK(found != NULL && ms_load64(found) == 770);

  /* replacing an existing key drops the new key and keeps one entry */
  MsString again = number_text(77);
  int64_t replacement = 1;
  ms_map_insert(&map, &ms_desc_string, &ms_desc_int, (uint8_t *)&again, (uint8_t *)&replacement);
  CHECK(map.len == 200 && ms_load64(ms_map_get(&map, &ms_desc_string, &ms_desc_int, (uint8_t *)&probe)) == 1);

  for (uint64_t i = 0; i < 150; i++) {
    MsString key = number_text(i);
    CHECK(ms_map_remove(&map, &ms_desc_string, &ms_desc_int, (uint8_t *)&key));
    ms_string_release(&key);
  }
  CHECK(map.len == 50 && !ms_map_has(&map, &ms_desc_string, &ms_desc_int, (uint8_t *)&probe));

  MsMap copy = {0};
  ms_map_clone(&map, &ms_desc_string, &ms_desc_int, &copy);
  CHECK(ms_map_equal(&map, &copy, &ms_desc_string, &ms_desc_int));
  MsString last = number_text(199);
  CHECK(ms_map_remove(&copy, &ms_desc_string, &ms_desc_int, (uint8_t *)&last));
  CHECK(!ms_map_equal(&map, &copy, &ms_desc_string, &ms_desc_int));

  size_t cursor = 0;
  const uint8_t *key = NULL;
  const uint8_t *value = NULL;
  size_t seen = 0;
  int64_t first = -1;
  while (ms_map_next(&map, &ms_desc_string, &ms_desc_int, &cursor, &key, &value)) {
    first = seen == 0 ? (int64_t)ms_load64(value) : first;
    seen++;
  }
  CHECK(seen == 50 && first == 1500); /* insertion order survives removals */

  ms_string_release(&probe);
  ms_string_release(&last);
  ms_map_drop(&map, &ms_desc_string, &ms_desc_int);
  ms_map_drop(&copy, &ms_desc_string, &ms_desc_int);
  CHECK(map.len == 0 && map.slots == NULL);
}

static void test_erased_set_of_lists(void) {
  /* a set of strings: the set layout has no value */
  MsMap set = {0};
  for (uint64_t i = 0; i < 20; i++) {
    MsString key = number_text(i % 10);
    const bool added = ms_map_insert_if_absent(&set, &ms_desc_string, NULL, (uint8_t *)&key, NULL);
    CHECK(added == (i < 10));
    if (!added) ms_string_release(&key);
  }
  CHECK(set.len == 10);
  ms_map_drop(&set, &ms_desc_string, NULL);
}

static void test_specialized(void) {
  IdMap map = {0};
  IdSet set = {0};
  for (uint32_t i = 0; i < 5000; i++) {
    id_map_put(&map, i, (uint64_t)i * 2);
    CHECK(id_set_add(&set, i % 100) == (i < 100));
  }
  CHECK(map.table.len == 5000 && set.table.len == 100);
  CHECK(*id_map_get(&map, 4999) == 9998 && id_map_get(&map, 5000) == NULL);
  for (uint32_t i = 0; i < 5000; i += 2) CHECK(id_map_remove(&map, i));
  CHECK(map.table.len == 2500 && !id_map_has(&map, 4) && id_map_has(&map, 5));
  size_t cursor = 0;
  uint32_t key = 0;
  uint64_t *value = NULL;
  CHECK(id_map_next(&map, &cursor, &key, &value) && key == 1 && *value == 2);
  id_map_free(&map);
  id_set_free(&set);
}

static void test_erased_int_set_tombstones(void) {
  MsMap set = {0};
  ms_map_reserve(&set, &ms_desc_int, NULL, 64);
  CHECK(set.cap == 64 && set.len == 0);
  for (int64_t i = 0; i < 40; i++) {
    int64_t key = i;
    CHECK(ms_map_insert_if_absent(&set, &ms_desc_int, NULL, (uint8_t *)&key, NULL));
    CHECK(!ms_map_insert_if_absent(&set, &ms_desc_int, NULL, (uint8_t *)&key, NULL));
  }
  CHECK(set.len == 40 && set.used == 40 && set.cap == 64);
  for (int64_t i = 0; i < 15; i++) CHECK(ms_map_remove(&set, &ms_desc_int, NULL, (const uint8_t *)&i));
  CHECK(set.len == 25 && set.used == 40 && set.cap == 64);
  for (int64_t i = 0; i < 15; i++) {
    CHECK(!ms_map_has(&set, &ms_desc_int, NULL, (const uint8_t *)&i));
    int64_t key = i;
    CHECK(ms_map_insert_if_absent(&set, &ms_desc_int, NULL, (uint8_t *)&key, NULL));
    CHECK(!ms_map_insert_if_absent(&set, &ms_desc_int, NULL, (uint8_t *)&key, NULL));
    CHECK(ms_map_has(&set, &ms_desc_int, NULL, (const uint8_t *)&key));
  }
  CHECK(set.len == 40 && set.cap == 64); /* reused tombstone slots without growing */
  for (int64_t i = 0; i < 40; i++) CHECK(ms_map_has(&set, &ms_desc_int, NULL, (const uint8_t *)&i));
  ms_map_drop(&set, &ms_desc_int, NULL);

  MsMap str_set = {0};
  for (uint64_t i = 0; i < 40; i++) {
    MsString key = number_text(i);
    CHECK(ms_map_insert_if_absent(&str_set, &ms_desc_string, NULL, (uint8_t *)&key, NULL));
  }
  CHECK(str_set.cap == 64 && str_set.used == 40);
  for (uint64_t i = 0; i < 15; i++) {
    MsString key = number_text(i);
    CHECK(ms_map_remove(&str_set, &ms_desc_string, NULL, (const uint8_t *)&key));
    ms_string_release(&key);
  }
  for (uint64_t i = 0; i < 15; i++) {
    MsString key = number_text(i);
    CHECK(!ms_map_has(&str_set, &ms_desc_string, NULL, (const uint8_t *)&key));
    CHECK(ms_map_insert_if_absent(&str_set, &ms_desc_string, NULL, (uint8_t *)&key, NULL));
    MsString dup = number_text(i);
    CHECK(!ms_map_insert_if_absent(&str_set, &ms_desc_string, NULL, (uint8_t *)&dup, NULL));
    ms_string_release(&dup);
    MsString probe = number_text(i);
    CHECK(ms_map_has(&str_set, &ms_desc_string, NULL, (const uint8_t *)&probe));
    ms_string_release(&probe);
  }
  CHECK(str_set.len == 40 && str_set.cap == 64);
  ms_map_drop(&str_set, &ms_desc_string, NULL);
}

static bool test_unwinding = false;
static int test_live_items = 0;
static int64_t test_fail_id = -1;

static bool test_is_unwinding(void) { return test_unwinding; }

static void tracked_drop(uint8_t *slot) {
  int64_t id = 0;
  __builtin_memcpy(&id, slot, sizeof id);
  if (id > 0) test_live_items--;
}

static void tracked_copy(const uint8_t *src, uint8_t *dst) {
  int64_t id = 0;
  __builtin_memcpy(&id, src, sizeof id);
  if (id == test_fail_id) {
    test_unwinding = true;
    int64_t zero = 0;
    __builtin_memcpy(dst, &zero, sizeof zero);
    return;
  }
  __builtin_memcpy(dst, &id, sizeof id);
  if (id > 0) test_live_items++;
}

static uint8_t tracked_eq(const uint8_t *a, const uint8_t *b) {
  int64_t ia = 0, ib = 0;
  __builtin_memcpy(&ia, a, sizeof ia);
  __builtin_memcpy(&ib, b, sizeof ib);
  return ia == ib ? 1 : 0;
}

static int64_t tracked_hash(const uint8_t *slot) {
  int64_t id = 0;
  __builtin_memcpy(&id, slot, sizeof id);
  return (int64_t)ms_hash_int((uint64_t)id);
}

static const MsTypeDesc tracked_desc = {
    .size = sizeof(int64_t),
    .align = _Alignof(int64_t),
    .kind = MS_KIND_CUSTOM,
    .drop = tracked_drop,
    .copy = tracked_copy,
    .eq = tracked_eq,
    .hash = tracked_hash,
};

static void test_erased_clone_unwind(void) {
  ms_map_set_unwinding(test_is_unwinding);
  test_live_items = 0;

  MsMap map = {0};
  for (int64_t i = 1; i <= 4; i++) {
    int64_t k = i;
    int64_t v = 100 + i;
    test_live_items += 2;
    ms_map_insert(&map, &tracked_desc, &tracked_desc, (uint8_t *)&k, (uint8_t *)&v);
  }
  CHECK(test_live_items == 8);

  /* Key copy unwinds on entry 3: entries 1..2 keys+values must be dropped. */
  test_unwinding = false;
  test_fail_id = 3;
  MsMap copy1 = {0};
  ms_map_clone(&map, &tracked_desc, &tracked_desc, &copy1);
  CHECK(test_unwinding && copy1.len == 0 && copy1.slots == NULL && test_live_items == 8);

  /* Value copy unwinds on entry 3: entry 3's already-cloned key and entries 1..2 must be dropped. */
  test_unwinding = false;
  test_fail_id = 103;
  MsMap copy2 = {0};
  ms_map_clone(&map, &tracked_desc, &tracked_desc, &copy2);
  CHECK(test_unwinding && copy2.len == 0 && copy2.slots == NULL && test_live_items == 8);

  test_unwinding = false;
  test_fail_id = -1;
  ms_map_drop(&map, &tracked_desc, &tracked_desc);
  CHECK(test_live_items == 0);

  /* List clone unwinds on element 3: elements 1..2 must be dropped and output zeroed. */
  MsList list = {0};
  ms_list_reserve(&list, sizeof(int64_t), 4);
  for (int64_t i = 1; i <= 4; i++) {
    int64_t v = i;
    test_live_items++;
    ms_list_push(&list, sizeof(int64_t), &v);
  }
  CHECK(test_live_items == 4);
  test_unwinding = false;
  test_fail_id = 3;
  MsList list_copy = {0};
  ms_list_clone_desc(&list, &tracked_desc, &list_copy);
  CHECK(test_unwinding && list_copy.len == 0 && list_copy.ptr == NULL && test_live_items == 4);

  test_unwinding = false;
  test_fail_id = -1;
  ms_list_drop_desc(&list, &tracked_desc);
  CHECK(test_live_items == 0);
  ms_map_set_unwinding(NULL);
}

int main(void) {
  test_erased_string_map();
  test_erased_set_of_lists();
  test_erased_int_set_tombstones();
  test_specialized();
  test_erased_clone_unwind();
  return failures == 0 ? 0 : 1;
}
