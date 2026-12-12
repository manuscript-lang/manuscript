/* driver/link_manifest.c: see link_manifest.h. */
#include "driver/link_manifest.h"

#include "base/alloc.h"
#include "base/dir.h"
#include "base/env.h"
#include "base/file.h"
#include "base/path.h"
#include "base/sort.h"
#include "driver/cache_keys.h"
#include "driver/key_hash.h"
#include "compiler/opt/opt.h"

void ms_cli_link_manifest_key(const MsLinkKeyOptions *opts, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-c-link-manifest-v3");
  hash_span(&ctx, opts->compiler_id);
  hash_bool(&ctx, opts->is_cranelift);
  hash_span(&ctx, ms_cli_backend_binary_id(opts->is_cranelift, opts->backend_path));
  hash_span(&ctx, opts->triple);
  hash_u32(&ctx, opts->build_type);
  hash_bool(&ctx, opts->tests);
  hash_bool(&ctx, opts->bench);
  hash_bool(&ctx, opts->count_ops);
  hash_u32(&ctx, opts->wide_leaves);
  hash_bool(&ctx, opts->poison_slots);
  hash_u32(&ctx, opts->units);
  hash_u64(&ctx, opts->unit_bytes);
  hash_span(&ctx, opts->cpu);
  hash_span(&ctx, opts->features);

  MsStrBuild opt_cfg = ms_strbuild_new();
  mir_optimize_config(&opt_cfg);
  hash_span(&ctx, ms_strbuild_span(&opt_cfg));
  ms_strbuild_free(&opt_cfg);

  const MsGraph *g = opts->graph;
  hash_span(&ctx, g->entry);
  hash_span(&ctx, g->source_root);
  hash_bool(&ctx, g->library);
  hash_u64(&ctx, (uint64_t)g->count);
  for (size_t i = 0; i < g->count; i++) {
    const MsGraphModule *m = &g->modules[i];
    hash_span(&ctx, m->name);
    hash_span(&ctx, m->path);
    hash_span(&ctx, m->std_name);
    hash_bool(&ctx, m->missing);
    /* The digest the module keys read too, so a source is hashed once per build. */
    hash_span(&ctx, ms_span_of(ms_source_file_digest(m->file), MS_SHA256_HEX_LEN));
    hash_u32(&ctx, m->syntax.nimports);
    for (uint32_t j = 0; j < m->syntax.nimports; j++) {
      hash_u32(&ctx, m->targets != NULL ? (uint32_t)m->targets[j] : (uint32_t)MS_NO_MODULE);
    }
  }
  hash_u64(&ctx, (uint64_t)g->package_count);
  for (size_t i = 0; i < g->package_count; i++) {
    const MsGraphPackage *p = &g->packages[i];
    hash_span(&ctx, p->prefix);
    hash_span(&ctx, p->spec);
    hash_bool(&ctx, p->member);
    hash_u64(&ctx, (uint64_t)p->effect_count);
    for (size_t e = 0; e < p->effect_count; e++) {
      hash_span(&ctx, p->effects[e]);
    }
  }
  finish_key(&ctx, out_key);
}

static const char LINK_MANIFEST_HEADER[] = "mslink-v2\n";

void ms_cli_encode_link_manifest(const BackendUnit *units, uint32_t count,
                                 const MsSpan *test_names, size_t test_count, MsStrBuild *out) {
  ms_strbuild_append_text(out, LINK_MANIFEST_HEADER);
  ms_strbuild_printf(out, "%u\n", count);
  for (uint32_t i = 0; i < count; i++) {
    ms_strbuild_append(out, ms_span_of(units[i].cache_key, MS_CACHE_KEY_LEN));
    ms_strbuild_append_byte(out, '\n');
  }
  ms_strbuild_printf(out, "%zu\n", test_count);
  for (size_t i = 0; i < test_count; i++) {
    ms_strbuild_printf(out, "%zu ", test_names[i].len);
    ms_strbuild_append(out, test_names[i]);
    ms_strbuild_append_byte(out, '\n');
  }
}

static bool is_lower_hex_key(const uint8_t *p) {
  for (size_t i = 0; i < MS_CACHE_KEY_LEN; i++) {
    const uint8_t c = p[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

/* Reads a number and the `term` byte that ends it. */
static bool parse_u64_until(MsSpan bytes, size_t *pos, uint8_t term, uint64_t *out) {
  if (!ms_span_take_u64(bytes, pos, out) || *pos >= bytes.len || bytes.ptr[*pos] != term) return false;
  (*pos)++;
  return true;
}

bool ms_cli_decode_link_manifest(MsSpan bytes, uint8_t (**out_keys)[MS_CACHE_KEY_LEN], uint32_t *out_count,
                                 MsArena *arena, MsSpanList *out_tests) {
  *out_keys = NULL;
  *out_count = 0;
  const size_t hdr_len = sizeof(LINK_MANIFEST_HEADER) - 1;
  if (bytes.len <= hdr_len) return false;
  if (!ms_span_equal(ms_span_of(bytes.ptr, hdr_len), ms_span_of((const uint8_t *)LINK_MANIFEST_HEADER, hdr_len))) {
    return false;
  }
  size_t pos = hdr_len;
  uint64_t count = 0;
  if (!parse_u64_until(bytes, &pos, '\n', &count) || count == 0 || count > UINT32_MAX) return false;
  const size_t stride = MS_CACHE_KEY_LEN + 1;
  if (count > (bytes.len - pos) / stride) return false;
  for (size_t i = 0; i < count; i++) {
    const uint8_t *line = bytes.ptr + pos + i * stride;
    if (line[MS_CACHE_KEY_LEN] != '\n' || !is_lower_hex_key(line)) return false;
  }
  const size_t keys_start = pos;
  pos += (size_t)count * stride;

  uint64_t ntests = 0;
  if (!parse_u64_until(bytes, &pos, '\n', &ntests) || ntests > (bytes.len - pos) / 3) return false;
  for (uint64_t i = 0; i < ntests; i++) {
    uint64_t len = 0;
    if (!parse_u64_until(bytes, &pos, ' ', &len)) return false;
    if (len >= bytes.len - pos || bytes.ptr[pos + (size_t)len] != '\n') return false;
    if (arena != NULL && out_tests != NULL) {
      ms_span_list_push(out_tests, ms_arena_copy(arena, ms_span_of(bytes.ptr + pos, (size_t)len)));
    }
    pos += (size_t)len + 1;
  }
  if (pos != bytes.len) return false;

  uint8_t (*keys)[MS_CACHE_KEY_LEN] = ms_alloc((size_t)count * sizeof *keys);
  for (size_t i = 0; i < count; i++) {
    __builtin_memcpy(keys[i], bytes.ptr + keys_start + i * stride, MS_CACHE_KEY_LEN);
  }
  *out_keys = keys;
  *out_count = (uint32_t)count;
  return true;
}

/* ---- sound output stamp for `ms build -o out` ---- */

/* Whether `path` names a regular file; on Windows also with `.exe` added, which then stays on it. */
static bool executable_at(MsStrBuild *path) {
  if (ms_file_is_regular(ms_strbuild_span(path))) return true;
#if defined(_WIN32)
  ms_strbuild_append_text(path, ".exe");
  return ms_file_is_regular(ms_strbuild_span(path));
#else
  return false;
#endif
}

/* Resolves a bare executable name (e.g. `"lld"`) via PATH so swapping the binary invalidates the stamp. `out` is the
 * file found; without one it is not a path to use. */
static bool resolve_executable_path(MsSpan cmd, MsStrBuild *out) {
  if (ms_span_has_byte(cmd, '/') || ms_span_has_byte(cmd, '\\')) {
    ms_strbuild_append(out, cmd);
    return executable_at(out);
  }
  MsString path_env = ms_string_empty();
  size_t at = 0;
  MsSpan dir;
  bool found = false;
  const bool listed = cmd.len != 0 && ms_env_get("PATH", &path_env);
  while (!found && listed && ms_path_list_next(ms_string_span(&path_env), &at, &dir)) {
    ms_strbuild_clear(out);
    ms_path_append_joined(out, dir, cmd);
    found = executable_at(out);
  }
  ms_string_release(&path_env);
  return found;
}

static bool hash_file_stat(MsSha256 *ctx, MsSpan path) {
  uint64_t size = 0;
  int64_t mtime_ns = 0;
  if (!ms_cache_stat_file(path, &size, &mtime_ns)) return false;
  hash_span(ctx, path);
  hash_u64(ctx, size);
  hash_u64(ctx, (uint64_t)mtime_ns);
  return true;
}

static int64_t cmp_span_entry(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  MsSpan left, right;
  __builtin_memcpy(&left, a, sizeof left);
  __builtin_memcpy(&right, b, sizeof right);
  return ms_span_compare(left, right);
}

static bool hash_files_dir(MsSha256 *ctx, MsSpan dir) {
  if (dir.len == 0) {
    hash_u64(ctx, 0);
    return true;
  }
  MsDirEntryList entries = {0};
  if (!ms_dir_list(dir, &entries)) return false;
  MsSpan *names = ms_alloc((entries.len + 1) * sizeof *names);
  size_t count = 0;
  for (size_t i = 0; i < entries.len; i++) {
    if (entries.ptr[i].kind == MS_PATH_FILE) {
      names[count++] = ms_string_span(&entries.ptr[i].name);
    }
  }
  if (count > 1) ms_sort((uint8_t *)names, count, sizeof *names, cmp_span_entry, NULL);
  hash_u64(ctx, (uint64_t)count);
  bool ok = true;
  for (size_t i = 0; ok && i < count; i++) {
    MsStrBuild full = ms_strbuild_new();
    ms_path_append_joined(&full, dir, names[i]);
    ok = hash_file_stat(ctx, ms_strbuild_span(&full));
    ms_strbuild_free(&full);
  }
  ms_free(names);
  ms_dir_entries_free(&entries);
  return ok;
}

static bool compute_output_fingerprint(const MsOutputStampInputs *in, uint8_t out_fp[MS_CACHE_KEY_LEN]) {
  MsStrBuild lld_resolved = ms_strbuild_new();
  if (!resolve_executable_path(in->lld, &lld_resolved)) {
    ms_strbuild_free(&lld_resolved);
    return false;
  }
  uint8_t lld_id[MS_CACHE_ID_LEN];
  const bool have_lld = ms_cache_binary_id(ms_strbuild_span(&lld_resolved), lld_id);
  ms_strbuild_free(&lld_resolved);
  if (!have_lld) return false;

  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-output-stamp-v1");
  hash_span(&ctx, ms_span_of(in->link_key, MS_CACHE_KEY_LEN));
  hash_span(&ctx, ms_span_of(lld_id, MS_CACHE_ID_LEN));
  hash_bool(&ctx, in->static_libc);
  hash_bool(&ctx, in->strip);
  hash_bool(&ctx, in->quick);

  if (!hash_files_dir(&ctx, in->files)) return false;

  size_t at = 0;
  MsSpan archive;
  while (ms_path_list_next(in->runtime, &at, &archive)) {
    if (!hash_file_stat(&ctx, archive)) return false;
  }
  for (size_t i = 0; in->graph != NULL && i < in->graph->link_count; i++) {
    if (!hash_file_stat(&ctx, in->graph->link_files[i])) return false;
  }
  for (size_t i = 0; i < in->extra_link_count; i++) {
    if (!hash_file_stat(&ctx, in->extra_link[i])) return false;
  }

  finish_key(&ctx, out_fp);
  return true;
}

/* What the stamp of `inputs->output` holds while the output is up to date: what it was linked from, and the size and
 * time of the file (on macOS also whether its `.dSYM` is there). False when any of that cannot be read. */
static bool stamp_payload(const MsOutputStampInputs *inputs, MsStrBuild *payload) {
  uint64_t size = 0;
  int64_t mtime_ns = 0;
  uint8_t fp[MS_CACHE_KEY_LEN];
  if (!ms_cache_stat_file(inputs->output, &size, &mtime_ns) || !compute_output_fingerprint(inputs, fp)) return false;
  bool has_dsym = false;
#if defined(__APPLE__)
  MsStrBuild dsym = ms_strbuild_new();
  ms_strbuild_append(&dsym, inputs->output);
  ms_strbuild_append_text(&dsym, ".dSYM");
  has_dsym = ms_dir_exists(ms_strbuild_span(&dsym));
  ms_strbuild_free(&dsym);
#endif
  ms_strbuild_append_text(payload, "stamp-v1\n");
  ms_strbuild_append(payload, ms_span_of(fp, MS_CACHE_KEY_LEN));
  ms_strbuild_printf(payload, "\n%llu\n%lld\n%d\n", (unsigned long long)size, (long long)mtime_ns, has_dsym ? 1 : 0);
  return true;
}

static void output_stamp_key(MsSpan output, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-output-path-v1");
  hash_span(&ctx, output);
  finish_key(&ctx, out_key);
}

bool ms_cli_output_stamp_hit(const MsCache *cache, const MsOutputStampInputs *inputs) {
  if (cache->mode != MS_CACHE_ON || inputs->output.len == 0) return false;
  uint8_t key[MS_CACHE_KEY_LEN];
  output_stamp_key(inputs->output, key);
  MsStrBuild stored = ms_strbuild_new(), now = ms_strbuild_new();
  const bool hit = ms_cache_stamp_lookup(cache, ms_span_of(key, MS_CACHE_KEY_LEN), &stored) &&
                   stamp_payload(inputs, &now) && ms_span_equal(ms_strbuild_span(&stored), ms_strbuild_span(&now));
  ms_strbuild_free(&stored);
  ms_strbuild_free(&now);
  return hit;
}

bool ms_cli_output_stamp_save(MsCache *cache, const MsOutputStampInputs *inputs, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  if (cache->mode == MS_CACHE_OFF || !cache->writable || inputs->output.len == 0) return false;
  output_stamp_key(inputs->output, out_key);
  MsStrBuild now = ms_strbuild_new();
  const bool stored = stamp_payload(inputs, &now) &&
                      ms_cache_stamp_store(cache, ms_span_of(out_key, MS_CACHE_KEY_LEN), ms_strbuild_span(&now));
  ms_strbuild_free(&now);
  return stored;
}
