/* base/cache.c: lock-free, generation-scoped content-addressed object cache (see cache.h). */
#define _POSIX_C_SOURCE 200809L

#include "base/cache.h"

#include <stdatomic.h>
#include <stdio.h>
#include <uv.h>

#include "base/alloc.h"
#include "base/clock.h"
#include "base/cstr.h"
#include "base/dir.h"
#include "base/env.h"
#include "base/file.h"
#include "base/hash.h"
#include "base/path.h"
#include "base/process.h"
#include "base/sha256.h"
#include "base/sort.h"

enum {
  HEADER_READ = 65536,
  NOTE_READ_CAP = 65536,
  HEX_SHARD = 2,
  PRUNE_TARGET_NUM = 4,
  PRUNE_TARGET_DEN = 5,
};

static uint16_t read_u16_le(const uint8_t *p) { return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }

static uint32_t read_u32_le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *p) {
  return (uint64_t)read_u32_le(p) | ((uint64_t)read_u32_le(p + 4) << 32);
}

static uint32_t read_u32_be(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static size_t read_at(int fd, int64_t offset, uint8_t *buf, size_t cap) {
  uv_buf_t ubuf = uv_buf_init((char *)buf, (unsigned int)cap);
  uv_fs_t req;
  const ssize_t n = uv_fs_read(NULL, &req, fd, &ubuf, 1, offset, NULL);
  uv_fs_req_cleanup(&req);
  return n > 0 ? (size_t)n : 0;
}

static int open_readonly(MsSpan path) {
  MsStackCStr name;
  uv_fs_t req;
  const int fd = uv_fs_open(NULL, &req, ms_stack_cstr_init(&name, path), UV_FS_O_RDONLY, 0, NULL);
  uv_fs_req_cleanup(&req);
  ms_stack_cstr_free(&name);
  return fd;
}

static bool stat_info(MsSpan path, uint64_t *size_out, int64_t *mtime_ns_out, bool *is_dir_out) {
  MsStackCStr name;
  uv_fs_t req;
  const bool ok = uv_fs_stat(NULL, &req, ms_stack_cstr_init(&name, path), NULL) == 0;
  if (ok) {
    if (size_out != NULL) *size_out = (uint64_t)req.statbuf.st_size;
    if (mtime_ns_out != NULL)
      *mtime_ns_out = (int64_t)req.statbuf.st_mtim.tv_sec * INT64_C(1000000000) + (int64_t)req.statbuf.st_mtim.tv_nsec;
    if (is_dir_out != NULL) *is_dir_out = (req.statbuf.st_mode & S_IFMT) == S_IFDIR;
  }
  uv_fs_req_cleanup(&req);
  ms_stack_cstr_free(&name);
  return ok;
}

static const int64_t TOUCH_INTERVAL_NS = INT64_C(60) * INT64_C(1000000000);

static void touch_if_stale(MsSpan path, int64_t mtime_ns) {
  uv_timespec64_t now;
  if (uv_clock_gettime(UV_CLOCK_REALTIME, &now) != 0) return;
  const int64_t now_ns = (int64_t)now.tv_sec * INT64_C(1000000000) + (int64_t)now.tv_nsec;
  if (mtime_ns <= now_ns && (uint64_t)now_ns - (uint64_t)mtime_ns < (uint64_t)TOUCH_INTERVAL_NS) return;
  const double sec = (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
  MsStackCStr name;
  uv_fs_t req;
  (void)uv_fs_utime(NULL, &req, ms_stack_cstr_init(&name, path), sec, sec, NULL);
  uv_fs_req_cleanup(&req);
  ms_stack_cstr_free(&name);
}

static void hash_to_id(MsSpan data, uint8_t out[MS_CACHE_ID_LEN]) {
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_hex(data, full);
  for (size_t i = 0; i < MS_CACHE_ID_LEN; i++) out[i] = full[i];
}

/* Extracts ELF64 PT_NOTE NT_GNU_BUILD_ID (type 3, name "GNU\0"). */
static bool elf64_build_id(int fd, const uint8_t *hdr, size_t n, uint8_t out[MS_CACHE_ID_LEN]) {
  if (n < 64 || hdr[0] != 0x7f || hdr[1] != 'E' || hdr[2] != 'L' || hdr[3] != 'F' || hdr[4] != 2 || hdr[5] != 1)
    return false;
  const uint64_t phoff = read_u64_le(hdr + 32);
  const uint16_t phentsize = read_u16_le(hdr + 54);
  const uint16_t phnum = read_u16_le(hdr + 56);
  if (phentsize < 56 || phnum == 0 || phnum > 256) return false;
  const size_t ph_bytes = (size_t)phentsize * (size_t)phnum;
  uint8_t *pht = ms_alloc(ph_bytes);
  bool found = false;
  if (read_at(fd, (int64_t)phoff, pht, ph_bytes) == ph_bytes) {
    for (uint16_t i = 0; i < phnum && !found; i++) {
      const uint8_t *ph = pht + (size_t)i * phentsize;
      if (read_u32_le(ph) != 4) continue; /* PT_NOTE */
      const uint64_t off = read_u64_le(ph + 8);
      const uint64_t fsz = read_u64_le(ph + 32);
      if (fsz == 0 || fsz > NOTE_READ_CAP) continue;
      uint8_t *note = ms_alloc((size_t)fsz);
      const size_t got = read_at(fd, (int64_t)off, note, (size_t)fsz);
      size_t pos = 0;
      while (pos + 12 <= got) {
        const uint32_t namesz = read_u32_le(note + pos);
        const uint32_t descsz = read_u32_le(note + pos + 4);
        const uint32_t type = read_u32_le(note + pos + 8);
        const size_t name_off = pos + 12;
        const size_t desc_off = name_off + ((namesz + 3u) & ~3u);
        const size_t next = desc_off + ((descsz + 3u) & ~3u);
        if (next > got || next <= pos) break;
        if (type == 3 && namesz == 4 && note[name_off] == 'G' && note[name_off + 1] == 'N' &&
            note[name_off + 2] == 'U' && note[name_off + 3] == '\0' && descsz > 0) {
          hash_to_id(ms_span_of(note + desc_off, descsz), out);
          found = true;
          break;
        }
        pos = next;
      }
      ms_free(note);
    }
  }
  ms_free(pht);
  return found;
}

/* Extracts Mach-O 64 LC_UUID (cmd 0x1b) at `base` into `uuid_out`. */
static bool macho_uuid_bytes(int fd, int64_t base, uint8_t uuid_out[16]) {
  uint8_t *buf = ms_alloc(HEADER_READ);
  const size_t got = read_at(fd, base, buf, HEADER_READ);
  bool found = false;
  if (got >= 32 && read_u32_le(buf) == 0xfeedfacfu) {
    const uint32_t ncmds = read_u32_le(buf + 16);
    size_t pos = 32;
    for (uint32_t i = 0; i < ncmds && pos + 8 <= got; i++) {
      const uint32_t cmd = read_u32_le(buf + pos);
      const uint32_t cmdsize = read_u32_le(buf + pos + 4);
      if (cmdsize < 8 || pos + cmdsize > got) break;
      if (cmd == 0x1bu && cmdsize >= 24) {
        __builtin_memcpy(uuid_out, buf + pos + 8, 16);
        found = true;
        break;
      }
      pos += cmdsize;
    }
  }
  ms_free(buf);
  return found;
}

static bool macho_build_id(int fd, const uint8_t *hdr, size_t n, uint8_t out[MS_CACHE_ID_LEN]) {
  if (n < 32) return false;
  if (read_u32_le(hdr) == 0xfeedfacfu) {
    uint8_t uuid[16];
    if (!macho_uuid_bytes(fd, 0, uuid)) return false;
    hash_to_id(ms_span_of(uuid, sizeof uuid), out);
    return true;
  }
  if (read_u32_be(hdr) == 0xcafebabeu && n >= 28) {
    const uint32_t nfat = read_u32_be(hdr + 4);
    if (nfat > 0 && nfat <= 16 && (size_t)8 + (size_t)nfat * 20 <= n) {
      uint8_t all_uuids[16 * 16];
      size_t count = 0;
      for (uint32_t i = 0; i < nfat; i++) {
        const uint32_t slice_off = read_u32_be(hdr + 8 + (size_t)i * 20 + 8);
        if (!macho_uuid_bytes(fd, (int64_t)slice_off, all_uuids + count * 16)) return false;
        count++;
      }
      hash_to_id(ms_span_of(all_uuids, count * 16), out);
      return true;
    }
  }
  return false;
}

/* Extracts PE32+ CodeView RSDS GUID+Age when present. */
static bool pe_build_id(int fd, const uint8_t *hdr, size_t n, uint8_t out[MS_CACHE_ID_LEN]) {
  if (n < 64 || hdr[0] != 'M' || hdr[1] != 'Z') return false;
  const uint64_t pe_off = (uint64_t)read_u32_le(hdr + 0x3c);
  uint8_t pe[512];
  const size_t got = read_at(fd, (int64_t)pe_off, pe, sizeof pe);
  if (got < 24 + 168 || pe[0] != 'P' || pe[1] != 'E' || pe[2] != 0 || pe[3] != 0) return false;
  const uint16_t nsec = read_u16_le(pe + 6);
  const uint16_t opt_size = read_u16_le(pe + 20);
  if (read_u16_le(pe + 24) != 0x20bu || opt_size < 168 || nsec == 0 || nsec > 128) return false;
  const uint64_t dbg_rva = (uint64_t)read_u32_le(pe + 24 + 112 + 6 * 8);
  const uint64_t dbg_size = (uint64_t)read_u32_le(pe + 24 + 112 + 6 * 8 + 4);
  if (dbg_rva == 0 || dbg_size < 28) return false;
  const size_t sec_bytes = (size_t)nsec * 40;
  uint8_t *secs = ms_alloc(sec_bytes);
  bool found = false;
  if (read_at(fd, (int64_t)(pe_off + 24u + (uint64_t)opt_size), secs, sec_bytes) == sec_bytes) {
    for (uint16_t i = 0; i < nsec && !found; i++) {
      const uint8_t *s = secs + (size_t)i * 40;
      const uint64_t va = (uint64_t)read_u32_le(s + 12);
      const uint64_t raw_sz = (uint64_t)read_u32_le(s + 16);
      const uint64_t raw_off = (uint64_t)read_u32_le(s + 20);
      if (dbg_rva < va || dbg_rva - va + 28u > raw_sz) continue;
      const uint64_t avail = raw_sz - (dbg_rva - va);
      const uint64_t limit = dbg_size < avail ? dbg_size : avail;
      for (uint64_t off = 0; off + 28u <= limit && off < 28u * 16u && !found; off += 28u) {
        uint8_t dir[28];
        if (read_at(fd, (int64_t)(raw_off + (dbg_rva - va) + off), dir, sizeof dir) != sizeof dir) break;
        const uint32_t dtype = read_u32_le(dir + 12);
        const uint32_t data_sz = read_u32_le(dir + 16);
        const uint64_t data_off = (uint64_t)read_u32_le(dir + 24);
        if (dtype == 2 && data_sz >= 24 && data_off > 0) {
          uint8_t cv[24];
          if (read_at(fd, (int64_t)data_off, cv, sizeof cv) == sizeof cv && cv[0] == 'R' && cv[1] == 'S' &&
              cv[2] == 'D' && cv[3] == 'S') {
            hash_to_id(ms_span_of(cv + 4, 20), out);
            found = true;
          }
        }
      }
    }
  }
  ms_free(secs);
  return found;
}

bool ms_cache_binary_id(MsSpan path, uint8_t out[MS_CACHE_ID_LEN]) {
  const int fd = open_readonly(path);
  if (fd < 0) return false;
  uint8_t hdr[256];
  const size_t n = read_at(fd, 0, hdr, sizeof hdr);
  const bool embedded =
      elf64_build_id(fd, hdr, n, out) || macho_build_id(fd, hdr, n, out) || pe_build_id(fd, hdr, n, out);
  (void)ms_file_close_fd(fd);
  if (embedded) return true;
  MsBytes full = {0};
  if (!ms_file_read(path, &full)) return false;
  hash_to_id(ms_bytes_span(&full), out);
  ms_bytes_free(&full);
  return true;
}

MsSpan ms_cache_compiler_id(MsSpan version_fallback) {
  static uint8_t id[MS_CACHE_ID_LEN];
  static bool ready;
  if (!ready) {
    MsString exe = ms_string_empty();
    if (!ms_process_executable(&exe) || !ms_cache_binary_id(ms_string_span(&exe), id)) hash_to_id(version_fallback, id);
    ms_string_release(&exe);
    ready = true;
  }
  return ms_span_of(id, MS_CACHE_ID_LEN);
}

MsCacheMode ms_cache_mode_from_env(void) {
  MsString value = ms_string_empty();
  MsCacheMode mode = MS_CACHE_ON;
  if (ms_env_get("MS_CACHE", &value)) {
    const MsSpan span = ms_string_span(&value);
    if (ms_span_is_text(span, "off") || ms_span_is_text(span, "0") || ms_span_is_text(span, "false"))
      mode = MS_CACHE_OFF;
    else if (ms_span_is_text(span, "verify"))
      mode = MS_CACHE_VERIFY;
  }
  ms_string_release(&value);
  return mode;
}

uint64_t ms_cache_max_bytes_from_env(void) {
  MsString value = ms_string_empty();
  uint64_t mb = MS_CACHE_DEFAULT_MAX_MB;
  const uint64_t max_mb = UINT64_MAX / UINT64_C(1048576);
  if (ms_env_get("MS_CACHE_MAX_MB", &value) && ms_string_span(&value).len > 0) {
    const MsSpan span = ms_string_span(&value);
    uint64_t parsed = 0;
    bool valid = true;
    for (size_t i = 0; i < span.len; i++) {
      if (span.ptr[i] < '0' || span.ptr[i] > '9') {
        valid = false;
        break;
      }
      const uint64_t digit = (uint64_t)(span.ptr[i] - '0');
      parsed = parsed > (max_mb - digit) / 10 ? max_mb : parsed * 10 + digit;
    }
    if (valid && parsed > 0) mb = parsed;
  }
  ms_string_release(&value);
  return mb * UINT64_C(1048576);
}

static void append_normalized_path(MsStrBuild *out, MsSpan path) {
  for (size_t i = 0; i < path.len; i++) ms_strbuild_append_byte(out, path.ptr[i] == '\\' ? '/' : path.ptr[i]);
}

void ms_cache_user_dir(MsStrBuild *out) {
  MsString env = ms_string_empty();
  if (ms_env_get("MANUSCRIPT_CACHE_DIR", &env) && ms_string_span(&env).len > 0) {
    append_normalized_path(out, ms_string_span(&env));
    ms_string_release(&env);
    return;
  }
  ms_string_release(&env);
#if defined(_WIN32)
  if (ms_env_get("LOCALAPPDATA", &env) && ms_string_span(&env).len > 0) {
    MsStrBuild base = ms_strbuild_new();
    append_normalized_path(&base, ms_string_span(&env));
    ms_path_append_joined(out, ms_strbuild_span(&base), ms_span_of_text("manuscript/cache"));
    ms_strbuild_free(&base);
    ms_string_release(&env);
    return;
  }
  ms_string_release(&env);
#elif defined(__APPLE__)
  if (ms_env_get("HOME", &env) && ms_string_span(&env).len > 0) {
    ms_path_append_joined(out, ms_string_span(&env), ms_span_of_text("Library/Caches/manuscript/cache"));
    ms_string_release(&env);
    return;
  }
  ms_string_release(&env);
#else
  if (ms_env_get("XDG_CACHE_HOME", &env) && ms_string_span(&env).len > 0) {
    ms_path_append_joined(out, ms_string_span(&env), ms_span_of_text("manuscript/cache"));
    ms_string_release(&env);
    return;
  }
  ms_string_release(&env);
  if (ms_env_get("HOME", &env) && ms_string_span(&env).len > 0) {
    ms_path_append_joined(out, ms_string_span(&env), ms_span_of_text(".cache/manuscript/cache"));
    ms_string_release(&env);
    return;
  }
  ms_string_release(&env);
#endif
  MsString tmp = ms_temp_dir();
  MsStrBuild base = ms_strbuild_new();
  append_normalized_path(&base, ms_string_span(&tmp));
  ms_path_append_joined(out, ms_strbuild_span(&base), ms_span_of_text("manuscript-cache"));
  ms_strbuild_free(&base);
  ms_string_release(&tmp);
}

void ms_cache_resolve_root(MsSpan project_root, MsStrBuild *out) {
  MsString env = ms_string_empty();
  if (ms_env_get("MANUSCRIPT_CACHE_DIR", &env) && ms_string_span(&env).len > 0) {
    append_normalized_path(out, ms_string_span(&env));
    ms_string_release(&env);
    return;
  }
  ms_string_release(&env);
  if (project_root.len > 0) {
    ms_path_append_joined(out, project_root, ms_span_of_text(".ms-cache"));
    return;
  }
  ms_cache_user_dir(out);
}

void ms_cache_key_hex(MsSpan data, uint8_t out[MS_CACHE_KEY_LEN]) {
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_hex(data, full);
  for (size_t i = 0; i < MS_CACHE_KEY_LEN; i++) out[i] = full[i];
}

/* Takes the lock file of the generation directory `gen`: shared by every compiler using it, exclusive for the one
 * removing it. False when the lock is held otherwise or cannot be made. */
static bool lock_generation(MsSpan gen, bool exclusive, int *fd) {
  MsStrBuild path = ms_strbuild_new();
  ms_path_append_joined(&path, gen, ms_span_of_text(".lock"));
  const bool taken = ms_file_try_lock(ms_strbuild_span(&path), exclusive, fd);
  ms_strbuild_free(&path);
  return taken;
}

/* Pin directories are `<gen_dir>/pin/<id>`, each beside its lock `<id>.lock`. The owner takes the lock before it makes
 * the directory and holds it until close, so a prune never sees a live directory unlocked. */
static void pin_lock_path(MsSpan pin_dir, MsStrBuild *out) {
  ms_strbuild_append(out, pin_dir);
  ms_strbuild_append_text(out, ".lock");
}

static void open_pins(MsCache *cache) {
  static atomic_uint_fast64_t seq;
  uv_timespec64_t now = {0};
  (void)uv_clock_gettime(UV_CLOCK_REALTIME, &now);
  MsStrBuild dir = ms_strbuild_new(), lock = ms_strbuild_new();
  ms_path_append_joined(&dir, ms_string_span(&cache->gen_dir), ms_span_of_text("pin"));
  const bool parent = ms_dir_make_all(ms_strbuild_span(&dir));
  ms_strbuild_printf(&dir, "/%d-%lld-%09d-%llu", (int)uv_os_getpid(), (long long)now.tv_sec, (int)now.tv_nsec,
                     (unsigned long long)atomic_fetch_add(&seq, 1));
  pin_lock_path(ms_strbuild_span(&dir), &lock);
  if (parent && ms_file_try_lock(ms_strbuild_span(&lock), true, &cache->pin_fd)) {
    if (ms_dir_make_all(ms_strbuild_span(&dir))) {
      cache->pin_dir = ms_strbuild_finish(&dir);
    } else {
      (void)ms_file_close_fd(cache->pin_fd);
      ms_path_remove(ms_strbuild_span(&lock));
    }
  }
  ms_strbuild_free(&dir);
  ms_strbuild_free(&lock);
}

/* Removes a pin directory and then its lock, whose descriptor `fd` the caller holds. */
static void close_pins(MsSpan pin_dir, int fd) {
  MsStrBuild lock = ms_strbuild_new();
  pin_lock_path(pin_dir, &lock);
  ms_path_remove_tree(pin_dir);
  (void)ms_file_close_fd(fd);
  ms_path_remove(ms_strbuild_span(&lock));
  ms_strbuild_free(&lock);
}

/* Removes the pin directories whose compiler has exited: the ones whose lock anyone can take. */
static void prune_pins(const MsCache *cache) {
  MsStrBuild parent = ms_strbuild_new();
  ms_path_append_joined(&parent, ms_string_span(&cache->gen_dir), ms_span_of_text("pin"));
  MsDirEntryList entries = {0};
  if (ms_dir_list(ms_strbuild_span(&parent), &entries)) {
    for (size_t i = 0; i < entries.len; i++) {
      const MsSpan name = ms_string_span(&entries.ptr[i].name);
      if (entries.ptr[i].kind != MS_PATH_FILE || !ms_span_ends_with(name, ms_span_of_text(".lock"))) continue;
      MsStrBuild lock = ms_strbuild_new();
      ms_path_append_joined(&lock, ms_strbuild_span(&parent), name);
      int fd = -1;
      if (ms_file_try_lock(ms_strbuild_span(&lock), true, &fd)) {
        const MsSpan path = ms_strbuild_span(&lock);
        close_pins(ms_span_of(path.ptr, path.len - 5), fd);
      }
      ms_strbuild_free(&lock);
    }
    ms_dir_entries_free(&entries);
  }
  ms_strbuild_free(&parent);
}

void ms_cache_open(MsCache *cache, MsSpan root, MsSpan compiler_id, MsCacheMode mode, uint64_t max_bytes) {
  *cache = (MsCache){.mode = mode,
                     .root = ms_string_from_span(root),
                     .gen_dir = ms_string_empty(),
                     .obj_dir = ms_string_empty(),
                     .mod_dir = ms_string_empty(),
                     .link_dir = ms_string_empty(),
                     .pin_dir = ms_string_empty(),
                     .compiler_id = ms_string_from_span(compiler_id),
                     .max_bytes = max_bytes,
                     .writable = false};
  if (mode == MS_CACHE_OFF || root.len == 0 || compiler_id.len == 0) return;
  MsStrBuild gen = ms_strbuild_new();
  ms_path_append_joined(&gen, root, compiler_id);
  cache->gen_dir = ms_strbuild_finish(&gen);
  MsStrBuild obj = ms_strbuild_new();
  ms_path_append_joined(&obj, ms_string_span(&cache->gen_dir), ms_span_of_text("obj"));
  cache->obj_dir = ms_strbuild_finish(&obj);
  MsStrBuild mod = ms_strbuild_new();
  ms_path_append_joined(&mod, ms_string_span(&cache->gen_dir), ms_span_of_text("mod"));
  cache->mod_dir = ms_strbuild_finish(&mod);
  MsStrBuild link = ms_strbuild_new();
  ms_path_append_joined(&link, ms_string_span(&cache->gen_dir), ms_span_of_text("link"));
  cache->link_dir = ms_strbuild_finish(&link);
  cache->writable = ms_dir_make_all(ms_string_span(&cache->gen_dir));
  if (cache->writable) {
    cache->locked = lock_generation(ms_string_span(&cache->gen_dir), false, &cache->lock_fd);
    open_pins(cache);
    int64_t mtime_ns = 0;
    if (stat_info(ms_string_span(&cache->gen_dir), NULL, &mtime_ns, NULL))
      touch_if_stale(ms_string_span(&cache->gen_dir), mtime_ns);
  }
}

void ms_cache_close(MsCache *cache) {
  if (!ms_string_is_empty(&cache->pin_dir)) close_pins(ms_string_span(&cache->pin_dir), cache->pin_fd);
  ms_string_release(&cache->pin_dir);
  if (cache->locked) (void)ms_file_close_fd(cache->lock_fd);
  cache->locked = false;
  ms_string_release(&cache->root);
  ms_string_release(&cache->gen_dir);
  ms_string_release(&cache->obj_dir);
  ms_string_release(&cache->mod_dir);
  ms_string_release(&cache->link_dir);
  ms_string_release(&cache->compiler_id);
  cache->writable = false;
}

static void bucket_path(MsSpan dir, MsSpan key, const char *ext, MsStrBuild *out) {
  const size_t shard_len = key.len >= HEX_SHARD ? HEX_SHARD : key.len;
  ms_path_append_joined(out, dir, ms_span_of(key.ptr, shard_len));
  ms_strbuild_append_byte(out, '/');
  ms_strbuild_append(out, key);
  ms_strbuild_append_text(out, ext);
}

void ms_cache_obj_path(const MsCache *cache, MsSpan key, MsStrBuild *out) {
  bucket_path(ms_string_span(&cache->obj_dir), key, ".o", out);
}

void ms_cache_mod_path(const MsCache *cache, MsSpan key, MsStrBuild *out) {
  bucket_path(ms_string_span(&cache->mod_dir), key, ".msmod", out);
}

void ms_cache_link_path(const MsCache *cache, MsSpan key, MsStrBuild *out) {
  bucket_path(ms_string_span(&cache->link_dir), key, ".mslink", out);
}

/* Appends to `out` a name of the object `entry` that lives until the handle closes: a hard link in the pin directory,
 * or a copy (of `bytes`, else of the entry) where the file system has no hard links. Without a pin directory it is
 * `entry` itself. False when the entry is gone. */
static bool pin_object(const MsCache *cache, MsSpan entry, MsSpan key, MsSpan bytes, MsStrBuild *out) {
  if (ms_string_is_empty(&cache->pin_dir)) {
    ms_strbuild_append(out, entry);
    return true;
  }
  MsStrBuild pin = ms_strbuild_new();
  ms_path_append_joined(&pin, ms_string_span(&cache->pin_dir), key);
  ms_strbuild_append_text(&pin, ".o");
  const MsSpan pin_path = ms_strbuild_span(&pin);
  /* A pin of the same key made a moment ago by another thread of this handle is as good as ours. */
  bool ok = ms_file_is_regular(pin_path) || ms_file_hard_link(entry, pin_path) || ms_file_is_regular(pin_path);
  if (!ok) { /* no hard links here: a private copy, published whole by a rename */
    static atomic_uint_fast64_t seq;
    MsBytes copy = {0};
    MsStrBuild tmp = ms_strbuild_new();
    ms_strbuild_append(&tmp, pin_path);
    ms_strbuild_printf(&tmp, ".tmp.%llu", (unsigned long long)atomic_fetch_add(&seq, 1));
    ok = (bytes.len > 0 || (ms_file_read(entry, &copy) && copy.len > 0)) &&
         ms_file_write(ms_strbuild_span(&tmp), bytes.len > 0 ? bytes : ms_bytes_span(&copy)) &&
         ms_file_rename(ms_strbuild_span(&tmp), pin_path);
    if (!ok) ms_path_remove(ms_strbuild_span(&tmp));
    ms_strbuild_free(&tmp);
    ms_bytes_free(&copy);
  }
  if (ok) ms_strbuild_append(out, pin_path);
  ms_strbuild_free(&pin);
  return ok;
}

bool ms_cache_lookup(const MsCache *cache, MsSpan key, MsStrBuild *path_out) {
  if (cache->mode == MS_CACHE_OFF || ms_string_is_empty(&cache->obj_dir)) return false;
  MsStrBuild candidate = ms_strbuild_new();
  ms_cache_obj_path(cache, key, &candidate);
  const MsSpan path = ms_strbuild_span(&candidate);
  uint64_t size = 0;
  int64_t mtime_ns = 0;
  bool is_dir = false;
  bool hit = stat_info(path, &size, &mtime_ns, &is_dir) && !is_dir && size > 0;
  if (hit) {
    touch_if_stale(path, mtime_ns);
    hit = pin_object(cache, path, key, (MsSpan){0}, path_out);
  }
  ms_strbuild_free(&candidate);
  return hit;
}

static bool bucket_store(MsCache *cache, MsSpan dir, MsSpan key, const char *ext, MsSpan bytes, MsStrBuild *path_out) {
  if (cache->mode == MS_CACHE_OFF || !cache->writable || bytes.len == 0 || dir.len == 0) return false;
  static atomic_uint_fast64_t seq;
  const uint64_t id = atomic_fetch_add(&seq, 1);
  const size_t shard_len = key.len >= HEX_SHARD ? HEX_SHARD : key.len;
  MsStrBuild shard = ms_strbuild_new();
  ms_path_append_joined(&shard, dir, ms_span_of(key.ptr, shard_len));
  if (!ms_dir_make_all(ms_strbuild_span(&shard))) {
    cache->writable = false;
    ms_strbuild_free(&shard);
    return false;
  }
  MsStrBuild final_path = ms_strbuild_new();
  bucket_path(dir, key, ext, &final_path);
  MsStrBuild tmp_path = ms_strbuild_new();
  ms_strbuild_append(&tmp_path, ms_strbuild_span(&shard));
  ms_strbuild_printf(&tmp_path, "/.tmp.%d.%llu.", (int)uv_os_getpid(), (unsigned long long)id);
  ms_strbuild_append(&tmp_path, key);
  bool ok = ms_file_write(ms_strbuild_span(&tmp_path), bytes);
  /* Pin the private temporary before publishing it: a published entry may already be pruned by the time it is read. */
  if (ok && path_out != NULL && !pin_object(cache, ms_strbuild_span(&tmp_path), key, bytes, path_out)) {
    ms_path_remove(ms_strbuild_span(&tmp_path));
    ok = false;
  } else if (ok) {
    if (!ms_file_rename(ms_strbuild_span(&tmp_path), ms_strbuild_span(&final_path))) {
      ms_path_remove(ms_strbuild_span(&tmp_path));
      /* Another concurrent build may have placed the identical content-addressed entry first. */
      uint64_t existing = 0;
      bool is_dir = false;
      ok = stat_info(ms_strbuild_span(&final_path), &existing, NULL, &is_dir) && !is_dir && existing == bytes.len;
    }
  } else {
    ms_path_remove(ms_strbuild_span(&tmp_path));
    cache->writable = false;
  }
  if (ok) (void)__atomic_fetch_add(&cache->stored_bytes, (uint64_t)bytes.len, __ATOMIC_RELAXED);
  ms_strbuild_free(&tmp_path);
  ms_strbuild_free(&final_path);
  ms_strbuild_free(&shard);
  return ok;
}

bool ms_cache_store(MsCache *cache, MsSpan key, MsSpan bytes, MsStrBuild *path_out) {
  return bucket_store(cache, ms_string_span(&cache->obj_dir), key, ".o", bytes, path_out);
}

static bool bucket_verify_bytes(const MsCache *cache, MsSpan dir, MsSpan key, const char *ext, MsSpan fresh_bytes,
                                MsStrBuild *why) {
  if (cache->mode != MS_CACHE_VERIFY || dir.len == 0) return true;
  MsStrBuild path = ms_strbuild_new();
  bucket_path(dir, key, ext, &path);
  MsBytes cached = {0};
  const bool existed = ms_file_read(ms_strbuild_span(&path), &cached);
  ms_strbuild_free(&path);
  if (!existed) return true;
  const bool same = ms_span_equal(ms_bytes_span(&cached), fresh_bytes);
  if (!same) {
    ms_strbuild_append_text(why, "MS_CACHE=verify mismatch for key ");
    ms_strbuild_append(why, key);
    ms_strbuild_printf(why, ": cached %zu bytes != fresh %zu bytes", cached.len, fresh_bytes.len);
  }
  ms_bytes_free(&cached);
  return same;
}

bool ms_cache_verify_bytes(const MsCache *cache, MsSpan key, MsSpan fresh_bytes, MsStrBuild *why) {
  return bucket_verify_bytes(cache, ms_string_span(&cache->obj_dir), key, ".o", fresh_bytes, why);
}

static bool bucket_read_lookup(MsSpan dir, MsSpan key, const char *ext, MsStrBuild *bytes_out) {
  MsStrBuild candidate = ms_strbuild_new();
  bucket_path(dir, key, ext, &candidate);
  const MsSpan path = ms_strbuild_span(&candidate);
  uint64_t size = 0;
  int64_t mtime_ns = 0;
  bool is_dir = false;
  if (!stat_info(path, &size, &mtime_ns, &is_dir) || is_dir || size == 0) {
    ms_strbuild_free(&candidate);
    return false;
  }
  MsBytes data = {0};
  const bool hit = ms_file_read(path, &data) && data.len > 0;
  if (hit) {
    touch_if_stale(path, mtime_ns);
    ms_strbuild_append(bytes_out, ms_bytes_span(&data));
  }
  ms_bytes_free(&data);
  ms_strbuild_free(&candidate);
  return hit;
}

bool ms_cache_mod_lookup(const MsCache *cache, MsSpan key, MsStrBuild *bytes_out) {
  if (cache->mode == MS_CACHE_OFF || ms_string_is_empty(&cache->mod_dir)) return false;
  return bucket_read_lookup(ms_string_span(&cache->mod_dir), key, ".msmod", bytes_out);
}

bool ms_cache_mod_store(MsCache *cache, MsSpan key, MsSpan bytes) {
  if (cache->mode == MS_CACHE_OFF || !cache->writable || bytes.len == 0) return false;
  return bucket_store(cache, ms_string_span(&cache->mod_dir), key, ".msmod", bytes, NULL);
}

bool ms_cache_mod_verify_bytes(const MsCache *cache, MsSpan key, MsSpan fresh_bytes, MsStrBuild *why) {
  if (cache->mode != MS_CACHE_VERIFY || ms_string_is_empty(&cache->mod_dir)) return true;
  MsStrBuild path = ms_strbuild_new();
  bucket_path(ms_string_span(&cache->mod_dir), key, ".msmod", &path);
  MsBytes raw = {0};
  const bool existed = ms_file_read(ms_strbuild_span(&path), &raw);
  ms_strbuild_free(&path);
  if (!existed) return true;
  const MsSpan rspan = ms_bytes_span(&raw);
  const bool same = ms_span_equal(rspan, fresh_bytes);
  if (!same) {
    ms_strbuild_append_text(why, "MS_CACHE=verify mismatch for key ");
    ms_strbuild_append(why, key);
    ms_strbuild_printf(why, ": cached %zu bytes != fresh %zu bytes", rspan.len, fresh_bytes.len);
  }
  ms_bytes_free(&raw);
  return same;
}

bool ms_cache_link_lookup(const MsCache *cache, MsSpan key, MsStrBuild *bytes_out) {
  if (cache->mode != MS_CACHE_ON || ms_string_is_empty(&cache->link_dir)) return false;
  return bucket_read_lookup(ms_string_span(&cache->link_dir), key, ".mslink", bytes_out);
}

bool ms_cache_link_store(MsCache *cache, MsSpan key, MsSpan bytes) {
  return bucket_store(cache, ms_string_span(&cache->link_dir), key, ".mslink", bytes, NULL);
}

bool ms_cache_link_verify_bytes(const MsCache *cache, MsSpan key, MsSpan fresh_bytes, MsStrBuild *why) {
  return bucket_verify_bytes(cache, ms_string_span(&cache->link_dir), key, ".mslink", fresh_bytes, why);
}

bool ms_cache_stamp_lookup(const MsCache *cache, MsSpan key, MsStrBuild *bytes_out) {
  if (cache->mode != MS_CACHE_ON || ms_string_is_empty(&cache->link_dir)) return false;
  return bucket_read_lookup(ms_string_span(&cache->link_dir), key, ".stamp", bytes_out);
}

bool ms_cache_stamp_store(MsCache *cache, MsSpan key, MsSpan bytes) {
  return bucket_store(cache, ms_string_span(&cache->link_dir), key, ".stamp", bytes, NULL);
}

bool ms_cache_stat_file(MsSpan path, uint64_t *size_out, int64_t *mtime_ns_out) {
  bool is_dir = false;
  return stat_info(path, size_out, mtime_ns_out, &is_dir) && !is_dir;
}

typedef struct CacheItem {
  MsString path;
  MsString key;
  uint64_t size;
  int64_t mtime_ns;
} CacheItem;

static int64_t compare_oldest_first(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  CacheItem left, right;
  __builtin_memcpy(&left, a, sizeof left);
  __builtin_memcpy(&right, b, sizeof right);
  if (left.mtime_ns < right.mtime_ns) return -1;
  if (left.mtime_ns > right.mtime_ns) return 1;
  return 0;
}

static bool is_hex_id(MsSpan name) {
  if (name.len != MS_CACHE_ID_LEN) return false;
  for (size_t i = 0; i < name.len; i++) {
    const uint8_t c = name.ptr[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

static void prune_generations(const MsCache *cache) {
  MsDirEntryList entries = {0};
  if (!ms_dir_list(ms_string_span(&cache->root), &entries)) return;
  CacheItem *gens = ms_alloc((entries.len + 1) * sizeof *gens);
  size_t count = 0;
  for (size_t i = 0; i < entries.len; i++) {
    if (entries.ptr[i].kind != MS_PATH_DIRECTORY) continue;
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    if (!is_hex_id(name) || ms_span_equal(name, ms_string_span(&cache->compiler_id))) continue;
    MsStrBuild full = ms_strbuild_new();
    ms_path_append_joined(&full, ms_string_span(&cache->root), name);
    int64_t mtime = 0;
    (void)stat_info(ms_strbuild_span(&full), NULL, &mtime, NULL);
    gens[count++] = (CacheItem){.path = ms_strbuild_finish(&full), .key = ms_string_empty(), .mtime_ns = mtime};
  }
  ms_dir_entries_free(&entries);
  const size_t keep_others = MS_CACHE_KEEP_GENERATIONS > 1 ? MS_CACHE_KEEP_GENERATIONS - 1 : 0;
  if (count > keep_others) {
    ms_sort((uint8_t *)gens, count, sizeof *gens, compare_oldest_first, NULL);
    for (size_t i = 0; i < count - keep_others; i++) {
      /* A generation some compiler holds open is live: its processes are still storing and linking objects there, and
       * removing it under them fails their link. Only a generation nobody holds a lock on goes. */
      int fd = -1;
      if (!lock_generation(ms_string_span(&gens[i].path), true, &fd)) continue;
      ms_path_remove_tree(ms_string_span(&gens[i].path));
      (void)ms_file_close_fd(fd);
    }
  }
  for (size_t i = 0; i < count; i++) ms_string_release(&gens[i].path);
  ms_free(gens);
}

typedef struct KeepSet {
  MsSpan *table;
  size_t mask;
} KeepSet;

static void keep_set_init(KeepSet *set, const MsSpan *keys, size_t count) {
  *set = (KeepSet){0};
  if (count == 0) return;
  size_t cap = 16;
  while (cap < count * 2) cap <<= 1;
  set->table = ms_alloc_zeroed(cap * sizeof *set->table);
  set->mask = cap - 1;
  for (size_t i = 0; i < count; i++) {
    if (keys[i].len == 0) continue;
    size_t slot = (size_t)ms_hash_span(keys[i]) & set->mask;
    while (set->table[slot].len != 0) {
      if (ms_span_equal(set->table[slot], keys[i])) break;
      slot = (slot + 1) & set->mask;
    }
    set->table[slot] = keys[i];
  }
}

static bool keep_set_has(const KeepSet *set, MsSpan key) {
  if (set->table == NULL || key.len == 0) return false;
  size_t slot = (size_t)ms_hash_span(key) & set->mask;
  while (set->table[slot].len != 0) {
    if (ms_span_equal(set->table[slot], key)) return true;
    slot = (slot + 1) & set->mask;
  }
  return false;
}

static const int64_t STALE_TMP_NS = INT64_C(3600) * INT64_C(1000000000);

static void collect_bucket_items(MsSpan bucket_dir, MsSpan ext, MsSpan ext2, int64_t now_ns, CacheItem **items,
                                 size_t *count, size_t *cap, uint64_t *total) {
  MsDirEntryList shards = {0};
  if (bucket_dir.len == 0 || !ms_dir_list(bucket_dir, &shards)) return;
  for (size_t si = 0; si < shards.len; si++) {
    if (shards.ptr[si].kind != MS_PATH_DIRECTORY) continue;
    MsStrBuild shard_dir = ms_strbuild_new();
    ms_path_append_joined(&shard_dir, bucket_dir, ms_string_span(&shards.ptr[si].name));
    MsDirEntryList files = {0};
    if (ms_dir_list(ms_strbuild_span(&shard_dir), &files)) {
      for (size_t fi = 0; fi < files.len; fi++) {
        if (files.ptr[fi].kind != MS_PATH_FILE) continue;
        const MsSpan fname = ms_string_span(&files.ptr[fi].name);
        if (ms_span_starts_with_text(fname, ".tmp.")) {
          MsStrBuild fpath = ms_strbuild_new();
          ms_path_append_joined(&fpath, ms_strbuild_span(&shard_dir), fname);
          int64_t mt = 0;
          if (now_ns > 0 && stat_info(ms_strbuild_span(&fpath), NULL, &mt, NULL) && mt < now_ns &&
              (uint64_t)now_ns - (uint64_t)mt >= (uint64_t)STALE_TMP_NS) {
            ms_path_remove(ms_strbuild_span(&fpath));
          }
          ms_strbuild_free(&fpath);
          continue;
        }
        size_t match_ext = 0;
        if (fname.len > ext.len && fname.ptr[0] != '.' && ms_span_ends_with(fname, ext))
          match_ext = ext.len;
        else if (ext2.len > 0 && fname.len > ext2.len && fname.ptr[0] != '.' && ms_span_ends_with(fname, ext2))
          match_ext = ext2.len;
        else
          continue;
        MsStrBuild fpath = ms_strbuild_new();
        ms_path_append_joined(&fpath, ms_strbuild_span(&shard_dir), fname);
        uint64_t sz = 0;
        int64_t mt = 0;
        if (stat_info(ms_strbuild_span(&fpath), &sz, &mt, NULL)) {
          *total += sz;
          if (*count == *cap) {
            *cap = *cap == 0 ? 64 : *cap * 2;
            *items = ms_realloc(*items, *cap * sizeof **items);
          }
          (*items)[(*count)++] = (CacheItem){.path = ms_strbuild_finish(&fpath),
                                             .key = ms_string_from_span(ms_span_of(fname.ptr, fname.len - match_ext)),
                                             .size = sz,
                                             .mtime_ns = mt};
        } else {
          ms_strbuild_free(&fpath);
        }
      }
      ms_dir_entries_free(&files);
    }
    ms_strbuild_free(&shard_dir);
  }
  ms_dir_entries_free(&shards);
}

/* The size ledger of the generation: `<gen_dir>/size` holds the bytes the generation held at its last full measure plus
 * what handles stored since, and `<gen_dir>/size.lock` serializes updates to it. Entries only ever arrive through
 * stores, so while the ledger is below the limit the generation is too, and the measure (a stat of every entry, which
 * made each build pay for the whole cache) can wait. Takes the lock and returns the ledger; false when it cannot. */
static bool ledger_open(const MsCache *cache, MsStrBuild *file, int *lock_fd, uint64_t *bytes, bool *known) {
  MsStrBuild lock = ms_strbuild_new();
  ms_path_append_joined(file, ms_string_span(&cache->gen_dir), ms_span_of_text("size"));
  ms_path_append_joined(&lock, ms_string_span(&cache->gen_dir), ms_span_of_text("size.lock"));
  const bool taken = ms_file_try_lock(ms_strbuild_span(&lock), true, lock_fd);
  ms_strbuild_free(&lock);
  if (!taken) return false;
  MsBytes text = {0};
  *bytes = 0;
  *known = ms_file_read(ms_strbuild_span(file), &text) && text.len > 0;
  for (size_t i = 0; *known && i < text.len; i++) {
    const uint8_t c = text.ptr[i];
    if (c < '0' || c > '9')
      *known = false;
    else
      *bytes = *bytes * 10 + (uint64_t)(c - '0');
  }
  ms_bytes_free(&text);
  return true;
}

static void ledger_write(MsSpan file, uint64_t bytes) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "%llu", (unsigned long long)bytes);
  (void)ms_file_write(file, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
}

/* Adds what this handle stored to the ledger and says whether the generation may now be over its limit: true when the
 * ledger is missing, unreadable or busy (the measure then settles it), or above `max_bytes`. */
static bool ledger_may_exceed(MsCache *cache) {
  MsStrBuild file = ms_strbuild_new();
  int fd = -1;
  uint64_t bytes = 0;
  bool known = false;
  bool over = true;
  if (ledger_open(cache, &file, &fd, &bytes, &known) && known) {
    bytes += __atomic_exchange_n(&cache->stored_bytes, 0, __ATOMIC_RELAXED);
    over = bytes > cache->max_bytes;
    ledger_write(ms_strbuild_span(&file), bytes);
  }
  if (fd >= 0) (void)ms_file_close_fd(fd);
  ms_strbuild_free(&file);
  return over;
}

/* Records `total`, the measured size of the generation, in the ledger when no one else is updating it. */
static void ledger_reset(MsCache *cache, uint64_t total) {
  MsStrBuild file = ms_strbuild_new();
  int fd = -1;
  uint64_t bytes = 0;
  bool known = false;
  if (ledger_open(cache, &file, &fd, &bytes, &known)) {
    (void)__atomic_exchange_n(&cache->stored_bytes, 0, __ATOMIC_RELAXED);
    ledger_write(ms_strbuild_span(&file), total);
  }
  if (fd >= 0) (void)ms_file_close_fd(fd);
  ms_strbuild_free(&file);
}

void ms_cache_prune(MsCache *cache, const MsSpan *keep_keys, size_t keep_count) {
  if (cache->mode == MS_CACHE_OFF || !cache->writable || cache->max_bytes == 0) return;
  prune_generations(cache);
  prune_pins(cache);
  if (!ledger_may_exceed(cache)) return;
  int64_t now_ns = 0;
  uv_timespec64_t now;
  if (uv_clock_gettime(UV_CLOCK_REALTIME, &now) == 0)
    now_ns = (int64_t)now.tv_sec * INT64_C(1000000000) + (int64_t)now.tv_nsec;
  CacheItem *items = NULL;
  size_t count = 0;
  size_t cap = 0;
  uint64_t total = 0;
  collect_bucket_items(ms_string_span(&cache->obj_dir), ms_span_of_text(".o"), (MsSpan){0}, now_ns, &items, &count,
                       &cap, &total);
  collect_bucket_items(ms_string_span(&cache->mod_dir), ms_span_of_text(".msmod"), (MsSpan){0}, now_ns, &items, &count,
                       &cap, &total);
  collect_bucket_items(ms_string_span(&cache->link_dir), ms_span_of_text(".mslink"), ms_span_of_text(".stamp"), now_ns,
                       &items, &count, &cap, &total);
  if (total > cache->max_bytes && count > 0) {
    KeepSet kept;
    keep_set_init(&kept, keep_keys, keep_count);
    const uint64_t target = (cache->max_bytes / PRUNE_TARGET_DEN) * PRUNE_TARGET_NUM;
    ms_sort((uint8_t *)items, count, sizeof *items, compare_oldest_first, NULL);
    for (size_t i = 0; i < count && total > target; i++) {
      if (keep_set_has(&kept, ms_string_span(&items[i].key))) continue;
      ms_path_remove(ms_string_span(&items[i].path));
      if (total >= items[i].size) total -= items[i].size;
    }
    ms_free(kept.table);
  }
  ledger_reset(cache, total);
  for (size_t i = 0; i < count; i++) {
    ms_string_release(&items[i].path);
    ms_string_release(&items[i].key);
  }
  ms_free(items);
}

bool ms_cache_clean(MsSpan root, bool *existed) {
  const MsPathKind kind = ms_path_kind(root);
  const bool present = kind != MS_PATH_MISSING;
  if (existed != NULL) *existed = present;
  if (!present) return true;
  if (kind == MS_PATH_DIRECTORY)
    ms_path_remove_tree(root);
  else
    ms_path_remove(root);
  return ms_path_kind(root) == MS_PATH_MISSING;
}
