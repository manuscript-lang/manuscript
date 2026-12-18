/* Exercise round barriers, deterministic failure selection and cache materialization. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include "base/file.h"
#include "base/path.h"
#include "driver/driver_internal.h"

enum { UNIT_COUNT = 3 };
typedef struct Probe {
  atomic_uint completed;
  bool fail, writes_files;
  unsigned begins;
} Probe;

static void check(bool condition) {
  if (!condition) {
    (void)fprintf(stderr, "object lifecycle check failed\n");
    exit(1);
  }
}

static void key(void *context, size_t worker, uint32_t index, uint8_t out[MS_CACHE_KEY_LEN]) {
  (void)context;
  (void)worker;
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "unit-%u", index);
  ms_cache_key_hex(ms_strbuild_span(&text), out);
  ms_strbuild_free(&text);
}

static bool begin(void *context, MsStrBuild *why) {
  (void)why;
  Probe *probe = context;
  probe->begins++;
  return true;
}

static bool generate(void *context, uint32_t index, BackendUnit *unit, MsStrBuild *why) {
  (void)unit;
  Probe *probe = context;
  atomic_fetch_add(&probe->completed, 1);
  if (!probe->fail) return true;
  ms_strbuild_printf(why, "failed unit %u", index);
  return false;
}

static bool finish(void *context, uint32_t index, BackendUnit *unit, MsStrBuild *why) {
  (void)why;
  Probe *probe = context;
  check(atomic_load(&probe->completed) == UNIT_COUNT);
  ms_strbuild_printf(&unit->object, "object %u", index);
  if (!probe->writes_files) return true;
  bool ok = ms_file_write(ms_strbuild_span(&unit->path), ms_strbuild_span(&unit->object));
  ms_strbuild_clear(&unit->object);
  return ok;
}

static void build(MsCache *cache, bool files, bool fail, bool expect_hits, bool expect_store) {
  Probe probe = {.fail = fail, .writes_files = files};
  ObjectBackend backend = {
      .ctx = &probe, .key = key, .begin = begin, .steps = {generate, finish}, .writes_files = files};
  BackendUnit units[UNIT_COUNT] = {0};
  for (uint32_t index = 0; index < UNIT_COUNT; index++) {
    units[index].ir = ms_strbuild_new();
    units[index].object = ms_strbuild_new();
    units[index].path = ms_strbuild_new();
  }
  ObjectScratch scratch = {.output = ms_span_of_text("objects-unit.out"), .dir = ms_string_empty()};
  MsStrBuild why = ms_strbuild_new();
  check(ms_objects_make(&backend, cache, &scratch, units, UNIT_COUNT, &why) == !fail);
  check(probe.begins == (expect_hits ? 0u : 1u));
  if (fail) {
    check(ms_span_equal(ms_strbuild_span(&why), ms_span_of_text("failed unit 0")));
    check(atomic_load(&probe.completed) == UNIT_COUNT);
  }
  for (uint32_t index = 0; index < UNIT_COUNT; index++) {
    BackendUnit *unit = &units[index];
    check(unit->cache_hit == expect_hits);
    check(unit->cache_stored == expect_store);
    if (!fail) {
      MsBytes bytes = {0};
      check(ms_file_read(ms_strbuild_span(&unit->path), &bytes));
      MsStrBuild expected = ms_strbuild_new();
      ms_strbuild_printf(&expected, "object %u", index);
      check(ms_span_equal(ms_bytes_span(&bytes), ms_strbuild_span(&expected)));
      ms_strbuild_free(&expected);
      ms_bytes_free(&bytes);
    }
    ms_strbuild_free(&unit->ir);
    ms_strbuild_free(&unit->object);
    ms_strbuild_free(&unit->path);
  }
  ms_objects_scratch_free(&scratch);
  ms_strbuild_free(&why);
}

int main(void) {
  build(NULL, false, false, false, false);
  build(NULL, true, false, false, false);
  build(NULL, false, true, false, false);
  MsString directory = ms_string_empty();
  check(ms_dir_make_temp(ms_span_of_text("."), ms_span_of_text(".objects-unit-"), &directory));
  MsCache cache;
  ms_cache_open(&cache, ms_string_span(&directory), ms_span_of_text("0123456789abcdef"), MS_CACHE_ON, 1048576);
  build(&cache, false, false, false, true);
  build(&cache, false, false, true, false);
  cache.writable = false;
  build(&cache, true, false, true, false);
  cache.mode = MS_CACHE_VERIFY;
  build(&cache, false, false, false, false);
  build(&cache, true, false, false, false);
  cache.mode = MS_CACHE_OFF;
  build(&cache, false, false, false, false);
  ms_cache_close(&cache);
  ms_path_remove_tree(ms_string_span(&directory));
  ms_string_release(&directory);
  return 0;
}
