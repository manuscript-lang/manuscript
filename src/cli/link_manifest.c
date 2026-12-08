/* cli/link_manifest.c: see link_manifest.h. */
#include "cli/link_manifest.h"

#include "base/alloc.h"
#include "base/dir.h"
#include "base/env.h"
#include "base/file.h"
#include "base/path.h"
#include "base/sha256.h"
#include "base/sort.h"
#include "cli/cache_keys.h"
#include "compiler/opt/opt.h"

#if defined(_WIN32)
enum { LIST_SEP = ';' };
#else
enum { LIST_SEP = ':' };
#endif

static void hash_u8(MsSha256 *ctx, uint8_t value) {
  ms_sha256_update(ctx, ms_span_of(&value, 1));
}

static void hash_bool(MsSha256 *ctx, bool value) {
  hash_u8(ctx, value ? 1 : 0);
}

static void hash_u32(MsSha256 *ctx, uint32_t value) {
  uint8_t buf[4];
  for (unsigned i = 0; i < 4; i++) buf[i] = (uint8_t)(value >> (8 * i));
  ms_sha256_update(ctx, ms_span_of(buf, sizeof buf));
}

static void hash_u64(MsSha256 *ctx, uint64_t value) {
  uint8_t buf[8];
  for (unsigned i = 0; i < 8; i++) buf[i] = (uint8_t)(value >> (8 * i));
  ms_sha256_update(ctx, ms_span_of(buf, sizeof buf));
}

static void hash_span(MsSha256 *ctx, MsSpan span) {
  hash_u64(ctx, (uint64_t)span.len);
  if (span.len > 0) ms_sha256_update(ctx, span);
}

static void hash_text(MsSha256 *ctx, const char *text) {
  hash_span(ctx, ms_span_of_text(text));
}

static void finish_key(MsSha256 *ctx, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(ctx, full);
  __builtin_memcpy(out_key, full, MS_CACHE_KEY_LEN);
}

void ms_cli_link_manifest_key(const MsLinkKeyOptions *opts, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-c-link-manifest-v2");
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
    hash_span(&ctx, m->source);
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

void ms_cli_encode_link_manifest(const uint8_t (*obj_keys)[MS_CACHE_KEY_LEN], uint32_t count,
                                 const MsSpan *test_names, size_t test_count, MsStrBuild *out) {
  ms_strbuild_append_text(out, LINK_MANIFEST_HEADER);
  ms_strbuild_printf(out, "%u\n", count);
  for (uint32_t i = 0; i < count; i++) {
    ms_strbuild_append(out, ms_span_of(obj_keys[i], MS_CACHE_KEY_LEN));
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

static bool parse_u64_until(MsSpan bytes, size_t *pos, uint8_t term, uint64_t *out) {
  uint64_t val = 0;
  size_t digits = 0;
  while (*pos < bytes.len && bytes.ptr[*pos] != term) {
    const uint8_t c = bytes.ptr[*pos];
    if (c < '0' || c > '9') return false;
    if (val > (UINT64_MAX - 9) / 10) return false;
    val = val * 10 + (uint64_t)(c - '0');
    (*pos)++;
    digits++;
  }
  if (digits == 0 || *pos >= bytes.len || bytes.ptr[*pos] != term) return false;
  (*pos)++;
  *out = val;
  return true;
}

static bool parse_i64_until(MsSpan bytes, size_t *pos, uint8_t term, int64_t *out) {
  bool neg = false;
  if (*pos < bytes.len && bytes.ptr[*pos] == '-') {
    neg = true;
    (*pos)++;
  }
  uint64_t mag = 0;
  if (!parse_u64_until(bytes, pos, term, &mag)) return false;
  if (neg) {
    if (mag > (uint64_t)INT64_MAX + 1u) return false;
    *out = (int64_t)(0u - mag);
  } else {
    if (mag > (uint64_t)INT64_MAX) return false;
    *out = (int64_t)mag;
  }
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
  const size_t tests_start = pos;
  for (uint64_t i = 0; i < ntests; i++) {
    uint64_t len = 0;
    if (!parse_u64_until(bytes, &pos, ' ', &len)) return false;
    if (len >= bytes.len - pos || bytes.ptr[pos + (size_t)len] != '\n') return false;
    pos += (size_t)len + 1;
  }
  if (pos != bytes.len) return false;

  uint8_t (*keys)[MS_CACHE_KEY_LEN] = ms_alloc((size_t)count * sizeof *keys);
  for (size_t i = 0; i < count; i++) {
    __builtin_memcpy(keys[i], bytes.ptr + keys_start + i * stride, MS_CACHE_KEY_LEN);
  }
  if (arena != NULL && out_tests != NULL && ntests > 0) {
    pos = tests_start;
    for (uint64_t i = 0; i < ntests; i++) {
      uint64_t len = 0;
      (void)parse_u64_until(bytes, &pos, ' ', &len);
      ms_span_list_push(out_tests, ms_arena_copy(arena, ms_span_of(bytes.ptr + pos, (size_t)len)));
      pos += (size_t)len + 1;
    }
  }
  *out_keys = keys;
  *out_count = (uint32_t)count;
  return true;
}

/* ---- sound output stamp for `ms build -o out` ---- */

static bool has_path_sep(MsSpan p) {
  for (size_t i = 0; i < p.len; i++) {
    if (p.ptr[i] == '/' || p.ptr[i] == '\\') return true;
  }
  return false;
}

/* Resolves a bare executable name (e.g. `"lld"`) via PATH so swapping the binary invalidates the stamp. */
static bool resolve_executable_path(MsSpan cmd, MsStrBuild *out) {
  if (cmd.len == 0) return false;
  if (has_path_sep(cmd)) {
    if (ms_file_is_regular(cmd)) {
      ms_strbuild_append(out, cmd);
      return true;
    }
#if defined(_WIN32)
    MsStrBuild with_exe = ms_strbuild_new();
    ms_strbuild_append(&with_exe, cmd);
    ms_strbuild_append_text(&with_exe, ".exe");
    const bool ok = ms_file_is_regular(ms_strbuild_span(&with_exe));
    if (ok) ms_strbuild_append(out, ms_strbuild_span(&with_exe));
    ms_strbuild_free(&with_exe);
    return ok;
#else
    return false;
#endif
  }
  MsString path_env = ms_string_empty();
  if (!ms_env_get("PATH", &path_env)) {
    ms_string_release(&path_env);
    return false;
  }
  const MsSpan plist = ms_string_span(&path_env);
  size_t start = 0;
  bool found = false;
  for (size_t at = 0; !found && at <= plist.len; at++) {
    if (at == plist.len || plist.ptr[at] == LIST_SEP) {
      if (at > start) {
        MsStrBuild cand = ms_strbuild_new();
        ms_path_append_joined(&cand, ms_span_of(plist.ptr + start, at - start), cmd);
        if (ms_file_is_regular(ms_strbuild_span(&cand))) {
          ms_strbuild_append(out, ms_strbuild_span(&cand));
          found = true;
        }
#if defined(_WIN32)
        if (!found) {
          ms_strbuild_append_text(&cand, ".exe");
          if (ms_file_is_regular(ms_strbuild_span(&cand))) {
            ms_strbuild_append(out, ms_strbuild_span(&cand));
            found = true;
          }
        }
#endif
        ms_strbuild_free(&cand);
      }
      start = at + 1;
    }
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
    uint64_t sz = 0;
    int64_t mt = 0;
    if (!ms_cache_stat_file(ms_strbuild_span(&full), &sz, &mt)) {
      ok = false;
    } else {
      hash_span(ctx, names[i]);
      hash_u64(ctx, sz);
      hash_u64(ctx, (uint64_t)mt);
    }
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

  /* Runtime archives (`:` or `;` separated). */
  size_t start = 0;
  for (size_t at = 0; at <= in->runtime.len; at++) {
    if (at == in->runtime.len || in->runtime.ptr[at] == LIST_SEP) {
      if (at > start && !hash_file_stat(&ctx, ms_span_of(in->runtime.ptr + start, at - start))) return false;
      start = at + 1;
    }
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

static void output_stamp_key_for_path(MsSpan output, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-output-path-v1");
  hash_span(&ctx, output);
  finish_key(&ctx, out_key);
}

static const char STAMP_HEADER[] = "stamp-v1\n";

bool ms_cli_output_stamp_hit(const MsCache *cache, const MsOutputStampInputs *inputs,
                             uint8_t out_stamp_key[MS_CACHE_KEY_LEN]) {
  if (cache == NULL || cache->mode != MS_CACHE_ON || inputs->output.len == 0) return false;
  uint8_t stamp_key[MS_CACHE_KEY_LEN];
  output_stamp_key_for_path(inputs->output, stamp_key);
  if (out_stamp_key != NULL) __builtin_memcpy(out_stamp_key, stamp_key, MS_CACHE_KEY_LEN);

  MsStrBuild raw = ms_strbuild_new();
  if (!ms_cache_stamp_lookup(cache, ms_span_of(stamp_key, MS_CACHE_KEY_LEN), &raw)) {
    ms_strbuild_free(&raw);
    return false;
  }
  const MsSpan bytes = ms_strbuild_span(&raw);
  const size_t hdr_len = sizeof(STAMP_HEADER) - 1;
  bool ok = bytes.len > hdr_len + MS_CACHE_KEY_LEN + 1 &&
            ms_span_equal(ms_span_of(bytes.ptr, hdr_len), ms_span_of((const uint8_t *)STAMP_HEADER, hdr_len)) &&
            bytes.ptr[hdr_len + MS_CACHE_KEY_LEN] == '\n' && is_lower_hex_key(bytes.ptr + hdr_len);
  uint64_t expected_size = 0;
  int64_t expected_mtime = 0;
  uint64_t expected_dsym = 0;
  if (ok) {
    size_t pos = hdr_len + MS_CACHE_KEY_LEN + 1;
    ok = parse_u64_until(bytes, &pos, '\n', &expected_size) &&
         parse_i64_until(bytes, &pos, '\n', &expected_mtime) &&
         parse_u64_until(bytes, &pos, '\n', &expected_dsym) && pos == bytes.len;
  }
  uint8_t cur_fp[MS_CACHE_KEY_LEN];
  if (ok) {
    ok = compute_output_fingerprint(inputs, cur_fp) &&
         ms_span_equal(ms_span_of(bytes.ptr + hdr_len, MS_CACHE_KEY_LEN), ms_span_of(cur_fp, MS_CACHE_KEY_LEN));
  }
  ms_strbuild_free(&raw);
  if (!ok) return false;

  uint64_t cur_size = 0;
  int64_t cur_mtime = 0;
  if (!ms_cache_stat_file(inputs->output, &cur_size, &cur_mtime) || cur_size != expected_size ||
      cur_mtime != expected_mtime) {
    return false;
  }
#if defined(__APPLE__)
  if (expected_dsym != 0) {
    MsStrBuild dsym = ms_strbuild_new();
    ms_strbuild_append(&dsym, inputs->output);
    ms_strbuild_append_text(&dsym, ".dSYM");
    const bool exists = ms_dir_exists(ms_strbuild_span(&dsym));
    ms_strbuild_free(&dsym);
    if (!exists) return false;
  }
#else
  (void)expected_dsym;
#endif
  return true;
}

bool ms_cli_output_stamp_save(MsCache *cache, const MsOutputStampInputs *inputs,
                              uint8_t out_stamp_key[MS_CACHE_KEY_LEN]) {
  if (cache == NULL || cache->mode == MS_CACHE_OFF || !cache->writable || inputs->output.len == 0) return false;
  uint64_t size = 0;
  int64_t mtime_ns = 0;
  if (!ms_cache_stat_file(inputs->output, &size, &mtime_ns)) return false;
  uint8_t fp[MS_CACHE_KEY_LEN];
  if (!compute_output_fingerprint(inputs, fp)) return false;

  uint64_t has_dsym = 0;
#if defined(__APPLE__)
  MsStrBuild dsym = ms_strbuild_new();
  ms_strbuild_append(&dsym, inputs->output);
  ms_strbuild_append_text(&dsym, ".dSYM");
  has_dsym = ms_dir_exists(ms_strbuild_span(&dsym)) ? 1u : 0u;
  ms_strbuild_free(&dsym);
#endif

  uint8_t stamp_key[MS_CACHE_KEY_LEN];
  output_stamp_key_for_path(inputs->output, stamp_key);
  if (out_stamp_key != NULL) __builtin_memcpy(out_stamp_key, stamp_key, MS_CACHE_KEY_LEN);

  MsStrBuild payload = ms_strbuild_new();
  ms_strbuild_append_text(&payload, STAMP_HEADER);
  ms_strbuild_append(&payload, ms_span_of(fp, MS_CACHE_KEY_LEN));
  ms_strbuild_printf(&payload, "\n%llu\n%lld\n%llu\n", (unsigned long long)size, (long long)mtime_ns,
                     (unsigned long long)has_dsym);
  const bool stored = ms_cache_stamp_store(cache, ms_span_of(stamp_key, MS_CACHE_KEY_LEN), ms_strbuild_span(&payload));
  ms_strbuild_free(&payload);
  return stored;
}
