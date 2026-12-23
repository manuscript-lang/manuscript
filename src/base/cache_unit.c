/* Unit tests for base/cache.h: key hashing, build IDs, store/lookup, verify, corrupt entries,
 * generation pruning, and LRU budget eviction. */
#define _POSIX_C_SOURCE 200809L

#include "base/cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <uv.h>

#include "base/alloc.h"
#include "base/file.h"
#include "base/path.h"
#include "base/process.h"

static void check(bool condition, const char *what) {
  if (!condition) {
    (void)fprintf(stderr, "cache_unit failed: %s\n", what);
    exit(1);
  }
}

static void set_mtime(MsSpan path, double sec) {
  MsString copy = ms_string_from_span(path);
  char *cstr = ms_alloc(path.len + 1);
  for (size_t i = 0; i < path.len; i++) cstr[i] = (char)path.ptr[i];
  cstr[path.len] = '\0';
  uv_fs_t req;
  (void)uv_fs_utime(NULL, &req, cstr, sec, sec, NULL);
  uv_fs_req_cleanup(&req);
  ms_free(cstr);
  ms_string_release(&copy);
}

static void test_binary_id_and_keys(MsSpan tmp) {
  MsString exe = ms_string_empty();
  check(ms_process_executable(&exe), "process executable");
  uint8_t id1[MS_CACHE_ID_LEN];
  uint8_t id2[MS_CACHE_ID_LEN];
  check(ms_cache_binary_id(ms_string_span(&exe), id1), "binary_id on self");
  check(ms_cache_binary_id(ms_string_span(&exe), id2), "binary_id repeat");
  check(ms_span_equal(ms_span_of(id1, MS_CACHE_ID_LEN), ms_span_of(id2, MS_CACHE_ID_LEN)), "binary_id deterministic");
  ms_string_release(&exe);

  /* Plain non-binary file falls back to SHA-256. */
  MsStrBuild plain = ms_strbuild_new();
  ms_path_append_joined(&plain, tmp, ms_span_of_text("plain.bin"));
  check(ms_file_write(ms_strbuild_span(&plain), ms_span_of_text("hello-cache")), "write plain");
  uint8_t pid[MS_CACHE_ID_LEN];
  check(ms_cache_binary_id(ms_strbuild_span(&plain), pid), "binary_id fallback");
  ms_strbuild_free(&plain);

  /* Crafted ELF64 with PT_NOTE descsz=0xFFFFFFFF must not wrap and over-read; falls back cleanly to SHA-256. */
  uint8_t bad_elf[64 + 56 + 16] = {0};
  bad_elf[0] = 0x7f;
  bad_elf[1] = 'E';
  bad_elf[2] = 'L';
  bad_elf[3] = 'F';
  bad_elf[4] = 2;
  bad_elf[5] = 1; /* ELF64 LE */
  bad_elf[32] = 64; /* e_phoff = 64 */
  bad_elf[54] = 56; /* e_phentsize = 56 */
  bad_elf[56] = 1; /* e_phnum = 1 */
  bad_elf[64] = 4; /* p_type = PT_NOTE */
  bad_elf[64 + 8] = 120; /* p_offset = 120 */
  bad_elf[64 + 32] = 16; /* p_filesz = 16 */
  bad_elf[120] = 4; /* namesz = 4 */
  bad_elf[124] = 0xff;
  bad_elf[125] = 0xff;
  bad_elf[126] = 0xff;
  bad_elf[127] = 0xff; /* descsz = UINT32_MAX */
  bad_elf[128] = 3; /* NT_GNU_BUILD_ID */
  bad_elf[132] = 'G';
  bad_elf[133] = 'N';
  bad_elf[134] = 'U';
  bad_elf[135] = '\0';
  MsStrBuild bad_elf_path = ms_strbuild_new();
  ms_path_append_joined(&bad_elf_path, tmp, ms_span_of_text("bad-note.elf"));
  check(ms_file_write(ms_strbuild_span(&bad_elf_path), ms_span_of(bad_elf, sizeof bad_elf)), "write bad elf");
  uint8_t bad_id[MS_CACHE_ID_LEN];
  check(ms_cache_binary_id(ms_strbuild_span(&bad_elf_path), bad_id), "binary_id bad elf fallback");
  ms_strbuild_free(&bad_elf_path);

  uint8_t k1[MS_CACHE_KEY_LEN], k2[MS_CACHE_KEY_LEN];
  ms_cache_key_hex(ms_span_of_text("input-a"), k1);
  ms_cache_key_hex(ms_span_of_text("input-b"), k2);
  check(!ms_span_equal(ms_span_of(k1, MS_CACHE_KEY_LEN), ms_span_of(k2, MS_CACHE_KEY_LEN)), "distinct keys");
}

static void test_store_lookup_verify_corrupt(MsSpan tmp) {
  MsStrBuild root = ms_strbuild_new();
  ms_path_append_joined(&root, tmp, ms_span_of_text("store-test"));
  MsCache cache;
  ms_cache_open(&cache, ms_strbuild_span(&root), ms_span_of_text("0123456789abcdef"), MS_CACHE_ON, 1024 * 1024);
  check(cache.writable, "cache writable");

  uint8_t key[MS_CACHE_KEY_LEN];
  ms_cache_key_hex(ms_span_of_text("unit-1"), key);
  const MsSpan key_span = ms_span_of(key, MS_CACHE_KEY_LEN);

  MsStrBuild out = ms_strbuild_new();
  check(!ms_cache_lookup(&cache, key_span, &out), "miss before store");
  check(ms_cache_store(&cache, key_span, ms_span_of_text("OBJBYTES1234"), &out), "store ok");
  MsStrBuild found = ms_strbuild_new();
  check(ms_cache_lookup(&cache, key_span, &found), "hit after store");
  check(ms_span_equal(ms_strbuild_span(&out), ms_strbuild_span(&found)), "stored path equals lookup path");

  /* Verify mode: match passes, mismatch fails. */
  MsCache vcache;
  ms_cache_open(&vcache, ms_strbuild_span(&root), ms_span_of_text("0123456789abcdef"), MS_CACHE_VERIFY, 1024 * 1024);
  MsStrBuild why = ms_strbuild_new();
  check(ms_cache_verify_bytes(&vcache, key_span, ms_span_of_text("OBJBYTES1234"), &why), "verify match");
  check(!ms_cache_verify_bytes(&vcache, key_span, ms_span_of_text("DIFFERENT"), &why), "verify mismatch fails");
  check(ms_strbuild_length(&why) > 0, "verify mismatch explains why");
  ms_strbuild_free(&why);
  ms_cache_close(&vcache);

  /* Truncated (0-byte) entry counts as miss. */
  check(ms_file_write(ms_strbuild_span(&found), ms_span_of(NULL, 0)), "truncate entry");
  MsStrBuild again = ms_strbuild_new();
  check(!ms_cache_lookup(&cache, key_span, &again), "empty entry is a miss");
  ms_strbuild_free(&again);
  ms_strbuild_free(&found);
  ms_strbuild_free(&out);
  ms_cache_close(&cache);

  bool existed = false;
  check(ms_cache_clean(ms_strbuild_span(&root), &existed) && existed, "clean removes root");
  check(ms_cache_clean(ms_strbuild_span(&root), &existed) && !existed, "second clean reports absent");
  ms_strbuild_free(&root);
}

/* A borrowed view injects the state where creating pins failed. The owner retains its
 * ordinary generation and pin locks; only the owner is closed. */
static void test_store_without_pins(MsSpan tmp) {
  MsStrBuild root = ms_strbuild_new();
  ms_path_append_joined(&root, tmp, ms_span_of_text("no-pin-test"));
  MsCache owner;
  ms_cache_open(&owner, ms_strbuild_span(&root), ms_span_of_text("1010101010101010"), MS_CACHE_ON, 1024 * 1024);
  check(owner.writable, "no-pin owner writable");
  MsCache no_pin = owner;
  no_pin.pin_dir = ms_string_empty();

  uint8_t key[MS_CACHE_KEY_LEN];
  ms_cache_key_hex(ms_span_of_text("no-pin-object"), key);
  const MsSpan key_span = ms_span_of(key, MS_CACHE_KEY_LEN);
  const MsSpan bytes = ms_span_of_text("NO-PIN-OBJECT");
  MsStrBuild returned = ms_strbuild_new();
  for (unsigned mode = MS_CACHE_ON; mode <= MS_CACHE_VERIFY; mode++) {
    no_pin.mode = (MsCacheMode)mode;
    const bool stored = ms_cache_store(&no_pin, key_span, bytes, &returned);
    check(!stored || ms_file_is_regular(ms_strbuild_span(&returned)),
          "successful no-pin store returns an existing file");
    check(!stored, "no-pin object store requests caller fallback");
    check(ms_strbuild_length(&returned) == 0, "no-pin fallback leaves returned path empty");
  }
  /* A store that hands no path to a linker does not need a private pin. */
  check(ms_cache_store(&no_pin, key_span, bytes, NULL), "pathless store still works without pins");
  MsStrBuild found = ms_strbuild_new();
  check(ms_cache_lookup(&owner, key_span, &found), "owner can look up the pathless store");
  MsBytes read = {0};
  check(ms_file_read(ms_strbuild_span(&found), &read) && ms_span_equal(ms_bytes_span(&read), bytes),
        "pathless bytes unchanged");
  ms_bytes_free(&read);
  ms_strbuild_free(&found);
  ms_strbuild_free(&returned);
  ms_cache_close(&owner);
  ms_strbuild_free(&root);
}

/* Replaces `path` with the cache entry of `key`. */
static void entry_path(const MsCache *cache, const uint8_t key[MS_CACHE_KEY_LEN], MsStrBuild *path) {
  ms_strbuild_clear(path);
  ms_cache_obj_path(cache, ms_span_of(key, MS_CACHE_KEY_LEN), path);
}

/* Concurrent compilers share a generation, and one's prune evicts entries the other has looked up but not linked yet;
 * the object path a lookup or store returns is a pin that outlives the entry until its handle closes. */
static void test_pin_outlives_concurrent_prune(MsSpan tmp) {
  MsStrBuild root = ms_strbuild_new();
  ms_path_append_joined(&root, tmp, ms_span_of_text("pin-test"));
  MsCache linker, pruner;
  ms_cache_open(&linker, ms_strbuild_span(&root), ms_span_of_text("ffffffffffffffff"), MS_CACHE_ON, 1);
  ms_cache_open(&pruner, ms_strbuild_span(&root), ms_span_of_text("ffffffffffffffff"), MS_CACHE_ON, 1);
  uint8_t key[MS_CACHE_KEY_LEN];
  ms_cache_key_hex(ms_span_of_text("pinned"), key);
  const MsSpan key_span = ms_span_of(key, MS_CACHE_KEY_LEN);
  MsStrBuild stored = ms_strbuild_new(), found = ms_strbuild_new(), entry = ms_strbuild_new();
  check(ms_cache_store(&pruner, key_span, ms_span_of_text("OBJBYTES"), &stored), "store before lookup");
  check(ms_cache_lookup(&linker, key_span, &found), "lookup by the linking compiler");
  ms_cache_prune(&pruner, NULL, 0); /* over its 1-byte limit: evicts the unkept entry */
  entry_path(&linker, key, &entry);
  check(!ms_file_is_regular(ms_strbuild_span(&entry)), "the concurrent prune evicted the entry");
  MsBytes bytes = {0};
  check(ms_file_read(ms_strbuild_span(&found), &bytes), "the looked-up object is still readable");
  check(ms_span_equal(ms_bytes_span(&bytes), ms_span_of_text("OBJBYTES")), "with its bytes");
  ms_bytes_free(&bytes);
  /* A pin directory whose lock nobody holds belongs to a compiler that exited: the next prune removes it. */
  MsStrBuild dead = ms_strbuild_new(), dead_lock = ms_strbuild_new();
  ms_path_append_joined(&dead, ms_string_span(&pruner.gen_dir), ms_span_of_text("pin/dead"));
  ms_strbuild_append(&dead_lock, ms_strbuild_span(&dead));
  ms_strbuild_append_text(&dead_lock, ".lock");
  check(ms_dir_make_all(ms_strbuild_span(&dead)) && ms_file_write(ms_strbuild_span(&dead_lock), ms_span_of(NULL, 0)),
        "make a dead pin directory");
  ms_cache_prune(&pruner, NULL, 0);
  check(!ms_dir_exists(ms_strbuild_span(&dead)) && !ms_file_is_regular(ms_strbuild_span(&dead_lock)),
        "a prune removes a dead pin directory and its lock");
  check(ms_dir_exists(ms_string_span(&linker.pin_dir)), "and leaves a live one");
  ms_strbuild_free(&dead);
  ms_strbuild_free(&dead_lock);
  ms_cache_close(&pruner);
  MsString pins = ms_string_from_span(ms_string_span(&linker.pin_dir));
  ms_cache_close(&linker);
  check(!ms_dir_exists(ms_string_span(&pins)), "closing the handle removes its pins");
  ms_string_release(&pins);
  ms_strbuild_free(&stored);
  ms_strbuild_free(&found);
  ms_strbuild_free(&entry);
  ms_strbuild_free(&root);
}

static void test_generation_and_lru_prune(MsSpan tmp) {
  MsStrBuild root = ms_strbuild_new();
  ms_path_append_joined(&root, tmp, ms_span_of_text("prune-test"));
  const char *const old_gens[] = {"aaaaaaaaaaaaaaaa", "bbbbbbbbbbbbbbbb", "cccccccccccccccc"};
  for (size_t i = 0; i < 3; i++) {
    MsStrBuild gdir = ms_strbuild_new();
    ms_path_append_joined(&gdir, ms_strbuild_span(&root), ms_span_of_text(old_gens[i]));
    check(ms_dir_make_all(ms_strbuild_span(&gdir)), "mkdir old gen");
    set_mtime(ms_strbuild_span(&gdir), 1700000000.0 + (double)i * 100.0);
    ms_strbuild_free(&gdir);
  }

  MsCache cache;
  ms_cache_open(&cache, ms_strbuild_span(&root), ms_span_of_text("dddddddddddddddd"), MS_CACHE_ON, 100);
  uint8_t k1[MS_CACHE_KEY_LEN], k2[MS_CACHE_KEY_LEN], k3[MS_CACHE_KEY_LEN];
  ms_cache_key_hex(ms_span_of_text("old"), k1);
  ms_cache_key_hex(ms_span_of_text("mid"), k2);
  ms_cache_key_hex(ms_span_of_text("keep"), k3);
  const MsSpan blob = ms_span_of_text("01234567890123456789012345678901234567890123456789"); /* 50 bytes */
  MsStrBuild p1 = ms_strbuild_new(), p2 = ms_strbuild_new(), p3 = ms_strbuild_new();
  check(ms_cache_store(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), blob, &p1), "store k1");
  check(ms_cache_store(&cache, ms_span_of(k2, MS_CACHE_KEY_LEN), blob, &p2), "store k2");
  check(ms_cache_store(&cache, ms_span_of(k3, MS_CACHE_KEY_LEN), blob, &p3), "store k3");
  entry_path(&cache, k1, &p1); /* the stores returned pins; eviction acts on the entries */
  entry_path(&cache, k2, &p2);
  entry_path(&cache, k3, &p3);
  set_mtime(ms_strbuild_span(&p1), 1700000100.0);
  set_mtime(ms_strbuild_span(&p2), 1700000200.0);
  set_mtime(ms_strbuild_span(&p3), 1700000050.0); /* oldest mtime, but kept as active key */

  const MsSpan keep[] = {ms_span_of(k3, MS_CACHE_KEY_LEN)};
  ms_cache_prune(&cache, keep, 1);

  /* Generations: oldest two (a, b) pruned; newest other (c) + active (d) kept. */
  MsStrBuild ga = ms_strbuild_new(), gb = ms_strbuild_new(), gc = ms_strbuild_new();
  ms_path_append_joined(&gb, ms_strbuild_span(&root), ms_span_of_text("bbbbbbbbbbbbbbbb"));
  ms_path_append_joined(&ga, ms_strbuild_span(&root), ms_span_of_text("aaaaaaaaaaaaaaaa"));
  ms_path_append_joined(&gc, ms_strbuild_span(&root), ms_span_of_text("cccccccccccccccc"));
  check(!ms_dir_exists(ms_strbuild_span(&ga)), "oldest gen pruned");
  check(!ms_dir_exists(ms_strbuild_span(&gb)), "idle gen beyond the kept count pruned");
  check(ms_dir_exists(ms_strbuild_span(&gc)), "latest prior gen kept");
  ms_strbuild_free(&ga);
  ms_strbuild_free(&gb);
  ms_strbuild_free(&gc);

  /* LRU: total 150 > 100 -> target 80 -> k1 and k2 evicted, active k3 survives. */
  check(!ms_file_is_regular(ms_strbuild_span(&p1)), "oldest unkept evicted");
  check(!ms_file_is_regular(ms_strbuild_span(&p2)), "second unkept evicted down to 80%");
  check(ms_file_is_regular(ms_strbuild_span(&p3)), "active kept key survives");

  ms_strbuild_free(&p1);
  ms_strbuild_free(&p2);
  ms_strbuild_free(&p3);
  ms_cache_close(&cache);
  ms_strbuild_free(&root);
}

/* A generation another compiler touched a moment ago is in use by a running process: pruning keeps it even past the
 * kept count, because removing it fails that process's link with a missing object file. */
static void test_live_generation_survives_prune(MsSpan tmp) {
  MsStrBuild root = ms_strbuild_new();
  ms_path_append_joined(&root, tmp, ms_span_of_text("live-gen-test"));
  const char *const others[] = {"aaaaaaaaaaaaaaaa", "bbbbbbbbbbbbbbbb"};
  MsStrBuild dirs[2];
  for (size_t i = 0; i < 2; i++) {
    dirs[i] = ms_strbuild_new();
    ms_path_append_joined(&dirs[i], ms_strbuild_span(&root), ms_span_of_text(others[i]));
    check(ms_dir_make_all(ms_strbuild_span(&dirs[i])), "mkdir live gen");
  }
  /* Two compilers hold the other generations open, as `ms build` does while it stores and links. */
  MsCache holders[2];
  for (size_t i = 0; i < 2; i++)
    ms_cache_open(&holders[i], ms_strbuild_span(&root), ms_span_of_text(others[i]), MS_CACHE_ON, 100);
  MsCache cache;
  ms_cache_open(&cache, ms_strbuild_span(&root), ms_span_of_text("dddddddddddddddd"), MS_CACHE_ON, 100);
  ms_cache_prune(&cache, NULL, 0);
  check(ms_dir_exists(ms_strbuild_span(&dirs[0])) && ms_dir_exists(ms_strbuild_span(&dirs[1])),
        "generations a compiler holds open survive prune");
  /* Once nobody holds them, the excess one goes. */
  ms_cache_close(&holders[0]);
  ms_cache_close(&holders[1]);
  ms_cache_prune(&cache, NULL, 0);
  check(ms_dir_exists(ms_strbuild_span(&dirs[0])) != ms_dir_exists(ms_strbuild_span(&dirs[1])),
        "an unheld generation beyond the kept ones is removed");
  ms_strbuild_free(&dirs[0]);
  ms_strbuild_free(&dirs[1]);
  ms_cache_close(&cache);
  ms_strbuild_free(&root);
}

static void test_mod_bucket_and_lru_prune(MsSpan tmp) {
  MsStrBuild root = ms_strbuild_new();
  ms_path_append_joined(&root, tmp, ms_span_of_text("mod-cache"));
  MsCache cache;
  ms_cache_open(&cache, ms_strbuild_span(&root), ms_span_of_text("0123456789abcdef"), MS_CACHE_ON, 100);

  uint8_t k1[MS_CACHE_KEY_LEN], k2[MS_CACHE_KEY_LEN], k3[MS_CACHE_KEY_LEN];
  ms_cache_key_hex(ms_span_of_text("mod-1"), k1);
  ms_cache_key_hex(ms_span_of_text("mod-2"), k2);
  ms_cache_key_hex(ms_span_of_text("mod-3"), k3);

  /* Non-repeating 50-byte blob (~59 bytes with MSZ1 header) so 3 entries exceed max_bytes=100. */
  const MsSpan blob = ms_span_of_text("MSMDabcdefghijklmnopqrstuvwxyz0123456789!@#$%^&*()");
  MsStrBuild got = ms_strbuild_new();
  check(!ms_cache_mod_lookup(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), &got), "mod miss before store");
  check(ms_cache_mod_store(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), blob), "mod store k1");
  check(ms_cache_mod_lookup(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), &got), "mod hit after store");
  check(ms_span_equal(ms_strbuild_span(&got), blob), "mod bytes roundtrip");
  ms_strbuild_free(&got);

  /* VERIFY mode matches identical bytes and flags mismatch on changed bytes. */
  MsCache verify_cache;
  ms_cache_open(&verify_cache, ms_strbuild_span(&root), ms_span_of_text("0123456789abcdef"), MS_CACHE_VERIFY, 100);
  MsStrBuild why = ms_strbuild_new();
  check(ms_cache_mod_verify_bytes(&verify_cache, ms_span_of(k1, MS_CACHE_KEY_LEN), blob, &why), "mod verify match");
  check(!ms_cache_mod_verify_bytes(&verify_cache, ms_span_of(k1, MS_CACHE_KEY_LEN), ms_span_of_text("other"), &why),
        "mod verify mismatch");
  check(ms_strbuild_length(&why) > 0, "mod verify mismatch explains why");
  ms_strbuild_free(&why);
  ms_cache_close(&verify_cache);

  /* LRU prune sweeps mod/ bucket down to 80% while preserving kept keys, and removes stale .tmp.* files. */
  check(ms_cache_mod_store(&cache, ms_span_of(k2, MS_CACHE_KEY_LEN), blob), "mod store k2");
  check(ms_cache_mod_store(&cache, ms_span_of(k3, MS_CACHE_KEY_LEN), blob), "mod store k3");
  MsStrBuild p1 = ms_strbuild_new(), p2 = ms_strbuild_new(), p3 = ms_strbuild_new();
  ms_cache_mod_path(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), &p1);
  ms_cache_mod_path(&cache, ms_span_of(k2, MS_CACHE_KEY_LEN), &p2);
  ms_cache_mod_path(&cache, ms_span_of(k3, MS_CACHE_KEY_LEN), &p3);
  set_mtime(ms_strbuild_span(&p1), 1700000100.0);
  set_mtime(ms_strbuild_span(&p2), 1700000200.0);
  set_mtime(ms_strbuild_span(&p3), 1700000050.0);
  MsStrBuild stale_tmp = ms_strbuild_new();
  ms_path_append_joined(&stale_tmp, ms_path_parent(ms_strbuild_span(&p1)), ms_span_of_text(".tmp.99999.0.orphan"));
  check(ms_file_write(ms_strbuild_span(&stale_tmp), ms_span_of_text("partial")), "write stale tmp");
  set_mtime(ms_strbuild_span(&stale_tmp), 1700000000.0);

  const MsSpan keep[] = {ms_span_of(k3, MS_CACHE_KEY_LEN)};
  ms_cache_prune(&cache, keep, 1);
  check(!ms_file_is_regular(ms_strbuild_span(&p1)), "mod oldest unkept evicted");
  check(!ms_file_is_regular(ms_strbuild_span(&p2)), "mod second unkept evicted");
  check(ms_file_is_regular(ms_strbuild_span(&p3)), "mod kept survives");
  check(!ms_file_is_regular(ms_strbuild_span(&stale_tmp)), "stale .tmp removed by prune");
  ms_strbuild_free(&stale_tmp);

  /* Stamp store/lookup roundtrip. */
  MsStrBuild stamp_out = ms_strbuild_new();
  check(!ms_cache_stamp_lookup(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), &stamp_out), "stamp miss before store");
  check(ms_cache_stamp_store(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), ms_span_of_text("stamp-v1\n")), "stamp store");
  check(ms_cache_stamp_lookup(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), &stamp_out), "stamp hit after store");
  check(ms_span_equal(ms_strbuild_span(&stamp_out), ms_span_of_text("stamp-v1\n")), "stamp roundtrip");
  ms_strbuild_free(&stamp_out);

  ms_strbuild_free(&p1);
  ms_strbuild_free(&p2);
  ms_strbuild_free(&p3);
  ms_cache_close(&cache);
  ms_strbuild_free(&root);
}

static void test_resolve_root_override(MsSpan tmp) {
  MsStrBuild override_dir = ms_strbuild_new();
  ms_path_append_joined(&override_dir, tmp, ms_span_of_text("shared-ci-cache"));
  const MsSpan ov_span = ms_strbuild_span(&override_dir);
  char *cstr = ms_alloc(ov_span.len + 1);
  for (size_t i = 0; i < ov_span.len; i++) cstr[i] = (char)ov_span.ptr[i];
  cstr[ov_span.len] = '\0';

  check(uv_os_setenv("MANUSCRIPT_CACHE_DIR", cstr) == 0, "setenv MANUSCRIPT_CACHE_DIR");
  MsStrBuild resolved = ms_strbuild_new();
  ms_cache_resolve_root(tmp, &resolved);
  /* The override comes back with `\\` turned into `/`, so compare against that form on Windows. */
  MsStrBuild expected_override = ms_strbuild_new();
  for (size_t i = 0; i < ov_span.len; i++)
    ms_strbuild_append_byte(&expected_override, ov_span.ptr[i] == '\\' ? '/' : ov_span.ptr[i]);
  check(ms_span_equal(ms_strbuild_span(&resolved), ms_strbuild_span(&expected_override)),
        "MANUSCRIPT_CACHE_DIR overrides project_root");
  ms_strbuild_free(&expected_override);
  ms_strbuild_free(&resolved);

  check(uv_os_unsetenv("MANUSCRIPT_CACHE_DIR") == 0, "unsetenv MANUSCRIPT_CACHE_DIR");
  MsStrBuild local = ms_strbuild_new();
  ms_cache_resolve_root(tmp, &local);
  MsStrBuild expected_local = ms_strbuild_new();
  ms_path_append_joined(&expected_local, tmp, ms_span_of_text(".ms-cache"));
  check(ms_span_equal(ms_strbuild_span(&local), ms_strbuild_span(&expected_local)), "unset restores project .ms-cache");
  ms_strbuild_free(&expected_local);
  ms_strbuild_free(&local);
  ms_free(cstr);
  ms_strbuild_free(&override_dir);
}

/* `MS_CACHE_MAX_MB` is read whole: a long number saturates instead of dropping digits, and a bad one means the default. */
static uint64_t max_bytes_with(const char *value) {
  check(uv_os_setenv("MS_CACHE_MAX_MB", value) == 0, "setenv MS_CACHE_MAX_MB");
  const uint64_t bytes = ms_cache_max_bytes_from_env();
  check(uv_os_unsetenv("MS_CACHE_MAX_MB") == 0, "unsetenv MS_CACHE_MAX_MB");
  return bytes;
}

static void test_max_mb_from_env(void) {
  const uint64_t mib = UINT64_C(1048576);
  check(ms_cache_max_bytes_from_env() == MS_CACHE_DEFAULT_MAX_MB * mib, "unset MS_CACHE_MAX_MB is the default");
  check(max_bytes_with("64") == 64 * mib, "small value");
  check(max_bytes_with("12345678") == UINT64_C(12345678) * mib, "an eight digit value keeps every digit");
  check(max_bytes_with("99999999999999999999") == UINT64_MAX / mib * mib, "an overflowing value saturates");
  check(max_bytes_with("0") == MS_CACHE_DEFAULT_MAX_MB * mib, "zero is the default");
  check(max_bytes_with("12x") == MS_CACHE_DEFAULT_MAX_MB * mib, "junk is the default");
}

static int64_t get_mtime_sec(MsSpan path) {
  char *cstr = ms_alloc(path.len + 1);
  for (size_t i = 0; i < path.len; i++) cstr[i] = (char)path.ptr[i];
  cstr[path.len] = '\0';
  uv_fs_t req;
  const int rc = uv_fs_stat(NULL, &req, cstr, NULL);
  const int64_t sec = rc == 0 ? (int64_t)req.statbuf.st_mtim.tv_sec : 0;
  uv_fs_req_cleanup(&req);
  ms_free(cstr);
  return sec;
}

static void test_link_bucket_and_lru_prune(MsSpan tmp) {
  MsStrBuild root = ms_strbuild_new();
  ms_path_append_joined(&root, tmp, ms_span_of_text("link-cache"));
  MsCache cache;
  ms_cache_open(&cache, ms_strbuild_span(&root), ms_span_of_text("0123456789abcdef"), MS_CACHE_ON, 100);

  uint8_t k1[MS_CACHE_KEY_LEN], k2[MS_CACHE_KEY_LEN], k3[MS_CACHE_KEY_LEN];
  ms_cache_key_hex(ms_span_of_text("link-1"), k1);
  ms_cache_key_hex(ms_span_of_text("link-2"), k2);
  ms_cache_key_hex(ms_span_of_text("link-3"), k3);

  const MsSpan blob = ms_span_of_text("mslink-v1\n0123456789abcdef0123456789abcdef\n1234567"); /* 50 bytes */
  MsStrBuild got = ms_strbuild_new();
  check(!ms_cache_link_lookup(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), &got), "link miss before store");
  check(ms_cache_link_store(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), blob), "link store k1");
  check(ms_cache_link_lookup(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), &got), "link hit after store");
  check(ms_span_equal(ms_strbuild_span(&got), blob), "link bytes roundtrip");
  ms_strbuild_free(&got);

  /* VERIFY mode refuses cached link lookups and verifies byte equality. */
  MsCache verify_cache;
  ms_cache_open(&verify_cache, ms_strbuild_span(&root), ms_span_of_text("0123456789abcdef"), MS_CACHE_VERIFY, 100);
  MsStrBuild vgot = ms_strbuild_new();
  check(!ms_cache_link_lookup(&verify_cache, ms_span_of(k1, MS_CACHE_KEY_LEN), &vgot),
        "link lookup disabled in VERIFY mode");
  ms_strbuild_free(&vgot);
  MsStrBuild why = ms_strbuild_new();
  check(ms_cache_link_verify_bytes(&verify_cache, ms_span_of(k1, MS_CACHE_KEY_LEN), blob, &why), "link verify match");
  check(!ms_cache_link_verify_bytes(&verify_cache, ms_span_of(k1, MS_CACHE_KEY_LEN), ms_span_of_text("other"), &why),
        "link verify mismatch");
  check(ms_strbuild_length(&why) > 0, "link verify mismatch explains why");
  ms_strbuild_free(&why);
  ms_cache_close(&verify_cache);

  /* LRU prune sweeps link/ bucket down to 80% while preserving kept keys. */
  check(ms_cache_link_store(&cache, ms_span_of(k2, MS_CACHE_KEY_LEN), blob), "link store k2");
  check(ms_cache_link_store(&cache, ms_span_of(k3, MS_CACHE_KEY_LEN), blob), "link store k3");
  MsStrBuild p1 = ms_strbuild_new(), p2 = ms_strbuild_new(), p3 = ms_strbuild_new();
  ms_cache_link_path(&cache, ms_span_of(k1, MS_CACHE_KEY_LEN), &p1);
  ms_cache_link_path(&cache, ms_span_of(k2, MS_CACHE_KEY_LEN), &p2);
  ms_cache_link_path(&cache, ms_span_of(k3, MS_CACHE_KEY_LEN), &p3);
  set_mtime(ms_strbuild_span(&p1), 1700000100.0);
  set_mtime(ms_strbuild_span(&p2), 1700000200.0);
  set_mtime(ms_strbuild_span(&p3), 1700000050.0);
  const MsSpan keep[] = {ms_span_of(k3, MS_CACHE_KEY_LEN)};
  ms_cache_prune(&cache, keep, 1);
  check(!ms_file_is_regular(ms_strbuild_span(&p1)), "link oldest unkept evicted");
  check(!ms_file_is_regular(ms_strbuild_span(&p2)), "link second unkept evicted");
  check(ms_file_is_regular(ms_strbuild_span(&p3)), "link kept survives");
  ms_strbuild_free(&p1);
  ms_strbuild_free(&p2);
  ms_strbuild_free(&p3);
  ms_cache_close(&cache);
  ms_strbuild_free(&root);
}

static void test_touch_throttling(MsSpan tmp) {
  MsStrBuild root = ms_strbuild_new();
  ms_path_append_joined(&root, tmp, ms_span_of_text("touch-throttle"));
  MsCache cache;
  ms_cache_open(&cache, ms_strbuild_span(&root), ms_span_of_text("0123456789abcdef"), MS_CACHE_ON, 1024 * 1024);
  uint8_t key[MS_CACHE_KEY_LEN];
  ms_cache_key_hex(ms_span_of_text("throttle-1"), key);
  const MsSpan key_span = ms_span_of(key, MS_CACHE_KEY_LEN);
  MsStrBuild stored = ms_strbuild_new();
  check(ms_cache_store(&cache, key_span, ms_span_of_text("OBJBYTES"), &stored), "store for throttle");

  uv_timespec64_t now;
  check(uv_clock_gettime(UV_CLOCK_REALTIME, &now) == 0, "clock gettime");
  const int64_t recent = now.tv_sec - 10;
  set_mtime(ms_strbuild_span(&stored), (double)recent);
  MsStrBuild out = ms_strbuild_new();
  check(ms_cache_lookup(&cache, key_span, &out), "lookup recent hit");
  check(get_mtime_sec(ms_strbuild_span(&stored)) == recent, "recent mtime not touched within 60s");
  ms_strbuild_free(&out);

  const int64_t stale = now.tv_sec - 120;
  set_mtime(ms_strbuild_span(&stored), (double)stale);
  MsStrBuild out2 = ms_strbuild_new();
  check(ms_cache_lookup(&cache, key_span, &out2), "lookup stale hit");
  check(get_mtime_sec(ms_strbuild_span(&stored)) >= now.tv_sec - 2, "stale mtime refreshed after 60s");
  ms_strbuild_free(&out2);

  ms_strbuild_free(&stored);
  ms_cache_close(&cache);
  ms_strbuild_free(&root);
}

/* The size ledger lets a prune skip the measure while the generation cannot be over its limit, and measures once it
 * could be: stores of 50 bytes under a 100-byte limit are kept until the recorded total passes it. */
static void test_ledger_defers_measure(MsSpan tmp) {
  MsStrBuild root = ms_strbuild_new();
  ms_path_append_joined(&root, tmp, ms_span_of_text("ledger-test"));
  MsCache cache;
  ms_cache_open(&cache, ms_strbuild_span(&root), ms_span_of_text("eeeeeeeeeeeeeeee"), MS_CACHE_ON, 100);
  const MsSpan blob = ms_span_of_text("01234567890123456789012345678901234567890123456789"); /* 50 bytes */
  MsStrBuild path[3];
  for (size_t i = 0; i < 3; i++) {
    uint8_t key[MS_CACHE_KEY_LEN];
    const char name[2] = {(char)('a' + i), '\0'};
    ms_cache_key_hex(ms_span_of_text(name), key);
    path[i] = ms_strbuild_new();
    check(ms_cache_store(&cache, ms_span_of(key, MS_CACHE_KEY_LEN), blob, &path[i]), "ledger store");
    entry_path(&cache, key, &path[i]);
    set_mtime(ms_strbuild_span(&path[i]), 1700000000.0 + (double)i * 100.0);
    if (i == 1) {
      ms_cache_prune(&cache, NULL, 0); /* no ledger yet: measures 100 bytes, within the limit */
      check(ms_file_is_regular(ms_strbuild_span(&path[0])), "a cache at its limit keeps its entries");
    }
  }
  ms_cache_prune(&cache, NULL, 0); /* the ledger says 150 > 100: measures and evicts down to 80 */
  check(!ms_file_is_regular(ms_strbuild_span(&path[0])), "past the limit the oldest entry goes");
  check(!ms_file_is_regular(ms_strbuild_span(&path[1])), "and the next, down to 80%");
  check(ms_file_is_regular(ms_strbuild_span(&path[2])), "the newest stays");
  MsStrBuild size = ms_strbuild_new();
  MsBytes text = {0};
  ms_path_append_joined(&size, ms_string_span(&cache.gen_dir), ms_span_of_text("size"));
  check(ms_file_read(ms_strbuild_span(&size), &text), "ledger written");
  check(ms_span_equal(ms_bytes_span(&text), ms_span_of_text("50")), "ledger holds the measured size");
  ms_bytes_free(&text);
  ms_strbuild_free(&size);
  for (size_t i = 0; i < 3; i++) ms_strbuild_free(&path[i]);
  ms_cache_close(&cache);
  ms_strbuild_free(&root);
}

static void test_process_find_skips_dir(MsSpan tmp) {
  MsStrBuild bin_dir = ms_strbuild_new();
  ms_path_append_joined(&bin_dir, tmp, ms_span_of_text("path-bin"));
  check(ms_dir_make_all(ms_strbuild_span(&bin_dir)), "create path-bin dir");

  MsStrBuild sub_dir = ms_strbuild_new();
#ifdef _WIN32
  ms_path_append_joined(&sub_dir, ms_strbuild_span(&bin_dir), ms_span_of_text("dir_tool.exe"));
#else
  ms_path_append_joined(&sub_dir, ms_strbuild_span(&bin_dir), ms_span_of_text("dir_tool"));
#endif
  check(ms_dir_make_all(ms_strbuild_span(&sub_dir)), "create dir matching tool name");

  MsStrBuild exe_file = ms_strbuild_new();
#ifdef _WIN32
  ms_path_append_joined(&exe_file, ms_strbuild_span(&bin_dir), ms_span_of_text("real_tool.exe"));
#else
  ms_path_append_joined(&exe_file, ms_strbuild_span(&bin_dir), ms_span_of_text("real_tool"));
#endif
  check(ms_file_write(ms_strbuild_span(&exe_file), ms_span_of_text("#!/bin/sh\n")), "write real_tool");
#ifndef _WIN32
  {
    MsStrBuild cpath = ms_strbuild_new();
    ms_strbuild_append(&cpath, ms_strbuild_span(&exe_file));
    ms_strbuild_append_byte(&cpath, '\0');
    uv_fs_t req;
    check(uv_fs_chmod(NULL, &req, (const char *)ms_strbuild_span(&cpath).ptr, 0755, NULL) == 0, "chmod real_tool");
    uv_fs_req_cleanup(&req);
    ms_strbuild_free(&cpath);
  }
#endif

  char saved[4096] = {0};
  size_t saved_len = sizeof saved;
  const bool had_path = uv_os_getenv("PATH", saved, &saved_len) == 0;
  MsStrBuild new_path = ms_strbuild_new();
  ms_strbuild_append(&new_path, ms_strbuild_span(&bin_dir));
  ms_strbuild_append_byte(&new_path, '\0');
  check(uv_os_setenv("PATH", (const char *)ms_strbuild_span(&new_path).ptr) == 0, "set PATH");

  check(!ms_process_find(ms_span_of_text("dir_tool")), "directory on PATH is not executable");
  check(ms_process_find(ms_span_of_text("real_tool")), "regular file on PATH is found");
#ifdef _WIN32
  check(!ms_process_find(ms_span_of_text("dir_tool.exe")), "dir with .exe is not executable");
  check(ms_process_find(ms_span_of_text("real_tool.exe")), "real_tool.exe does not double-append .exe");
#endif

  if (had_path)
    (void)uv_os_setenv("PATH", saved);
  else
    (void)uv_os_unsetenv("PATH");
  ms_strbuild_free(&new_path);
  ms_strbuild_free(&exe_file);
  ms_strbuild_free(&sub_dir);
  ms_strbuild_free(&bin_dir);
}

int main(void) {
  MsString base = ms_temp_dir();
  MsString tmp = ms_string_empty();
  check(ms_dir_make_temp(ms_string_span(&base), ms_span_of_text("ms-cache-unit-"), &tmp), "make temp dir");
  ms_string_release(&base);

  test_binary_id_and_keys(ms_string_span(&tmp));
  test_store_lookup_verify_corrupt(ms_string_span(&tmp));
  test_store_without_pins(ms_string_span(&tmp));
  test_generation_and_lru_prune(ms_string_span(&tmp));
  test_pin_outlives_concurrent_prune(ms_string_span(&tmp));
  test_live_generation_survives_prune(ms_string_span(&tmp));
  test_ledger_defers_measure(ms_string_span(&tmp));
  test_mod_bucket_and_lru_prune(ms_string_span(&tmp));
  test_link_bucket_and_lru_prune(ms_string_span(&tmp));
  test_touch_throttling(ms_string_span(&tmp));
  test_resolve_root_override(ms_string_span(&tmp));
  test_max_mb_from_env();
  test_process_find_skips_dir(ms_string_span(&tmp));

  ms_path_remove_tree(ms_string_span(&tmp));
  ms_string_release(&tmp);
  return 0;
}
