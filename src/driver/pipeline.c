/* driver/pipeline.c: install layout, cache root, link manifests, output stamps, and end-to-end build pipeline. */
#define _POSIX_C_SOURCE 200809L

#include "driver/driver_internal.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/alloc.h"
#include "base/arena.h"
#include "base/bytes.h"
#include "base/clock.h"
#include "base/dir.h"
#include "base/env.h"
#include "base/file.h"
#include "base/path.h"
#include "base/process.h"
#include "base/sort.h"
#include "compiler/link/link.h"
#include "compiler/llvm/llvm_inproc.h"
#include "compiler/opt/opt.h"
#include "compiler/project/manifest.h"
#include "ms_runtime_paths.h"

#ifndef MS_VERSION
#define MS_VERSION "unknown"
#endif

#ifdef _WIN32
#define TOOL_SUFFIX ".exe"
#define LLVM_LIBRARY "bin/LLVM-C.dll"
#define CRANELIFT_LIBRARY "bin/cranelift.dll"
#else
#define TOOL_SUFFIX ""
#ifdef __APPLE__
#define LLVM_LIBRARY "lib/libLLVM.dylib"
#define CRANELIFT_LIBRARY "lib/libcranelift.dylib"
#else
#define LLVM_LIBRARY "lib/libLLVM.so"
#define CRANELIFT_LIBRARY "lib/libcranelift.so"
#endif
#endif

enum { MAX_ANCESTOR_STEPS = 64, DEBUG_WIDE_LEAVES = 4, RELEASE_WIDE_LEAVES = 8, MIN_WIDE_LEAVES = 2, UNIT_BYTES = 64 << 10 };

typedef uint8_t CacheKeyBytes[MS_CACHE_KEY_LEN];

typedef struct LinkTools {
  MsStrBuild lld_text, files_text, runtime_text, llvm_text;
  MsSpan llvm, lld, files, runtime;
} LinkTools;

static MsString error_text = {.low_bits = 0, .tagged = UINT64_C(1) << MS_STRING_TAG_SHIFT};

static bool fail(MsSpan *error, const char *message, MsSpan detail) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, message);
  ms_strbuild_append(&text, detail);
  ms_string_release(&error_text);
  error_text = ms_strbuild_finish(&text);
  *error = ms_string_span(&error_text);
  return false;
}

/* ---- install layout & cache root ---- */

static bool install_root(MsStrBuild *root) {
  MsString exe = ms_string_empty(), real = ms_string_empty();
  bool found = ms_process_executable(&exe) && ms_file_real_path(ms_string_span(&exe), &real);
  if (found) {
    MsStrBuild cand = ms_strbuild_new(), files = ms_strbuild_new();
    ms_path_append_joined(&cand, ms_path_parent(ms_path_parent(ms_string_span(&real))), ms_span_of_text("lib/ms"));
    ms_path_append_joined(&files, ms_strbuild_span(&cand), ms_span_of_text("files"));
    found = ms_dir_exists(ms_strbuild_span(&files));
    if (found) ms_strbuild_append(root, ms_strbuild_span(&cand));
    ms_strbuild_free(&files);
    ms_strbuild_free(&cand);
  }
  ms_string_release(&real);
  ms_string_release(&exe);
  return found;
}

static bool install_runtime(MsSpan root, bool static_libc, MsStrBuild *out) {
  MsStrBuild dir = ms_strbuild_new(), list_path = ms_strbuild_new();
  ms_path_append_joined(&dir, root, ms_span_of_text(static_libc ? "runtime-static" : "runtime"));
  ms_path_append_joined(&list_path, ms_strbuild_span(&dir), ms_span_of_text("archives"));
  MsBytes list = {0};
  bool ok = ms_file_read(ms_strbuild_span(&list_path), &list);
  if (ok) {
    MsSpan text = ms_bytes_span(&list);
    for (size_t start = 0, at = 0; at <= text.len; at++) {
      if (at < text.len && text.ptr[at] != '\n') continue;
      size_t end = at > start && text.ptr[at - 1] == '\r' ? at - 1 : at;
      if (end > start) {
        if (ms_strbuild_span(out).len != 0) ms_strbuild_append_byte(out, MS_PATH_LIST_SEPARATOR);
        ms_path_append_joined(out, ms_strbuild_span(&dir), ms_span_of(text.ptr + start, end - start));
      }
      start = at + 1;
    }
  }
  ms_bytes_free(&list); ms_strbuild_free(&list_path); ms_strbuild_free(&dir);
  return ok;
}

static bool find_project_or_workspace_root(MsSpan start_dir, MsStrBuild *out) {
  MsString dir = ms_string_empty(), manifest = ms_string_empty();
  if (!ms_file_real_path(start_dir, &dir)) dir = ms_string_from_span(start_dir);
  bool found = false;
  for (int step = 0; step < MAX_ANCESTOR_STEPS; step++) {
    MsSpan cur = ms_string_span(&dir);
    if (cur.len == 0) break;
    MsStrBuild probe = ms_strbuild_new();
    ms_path_append_joined(&probe, cur, ms_span_of_text("ms.toml"));
    if (ms_file_is_regular(ms_strbuild_span(&probe))) { manifest = ms_strbuild_finish(&probe); found = true; break; }
    ms_strbuild_free(&probe);
    MsSpan parent = ms_path_parent(cur);
    if (parent.len == 0 || ms_span_equal(parent, cur)) break;
    MsString next = ms_string_from_span(parent);
    ms_string_release(&dir);
    dir = next;
  }
  ms_string_release(&dir);
  if (!found) return false;
  MsArena arena = ms_arena_new();
  MsWorkspace ws = {0};
  MsProjectError err = {0};
  bool in_ws = false;
  if (ms_workspace_find(&arena, ms_string_span(&manifest), &ws, &in_ws, &err) && in_ws && ws.root.len > 0) {
    ms_strbuild_append(out, ws.root);
    ms_workspace_free(&ws);
  } else {
    ms_strbuild_append(out, ms_path_parent(ms_string_span(&manifest)));
  }
  ms_arena_free(&arena);
  ms_string_release(&manifest);
  return true;
}

void ms_cli_cache_root(MsSpan target_path, MsStrBuild *out) {
  MsString cwd = ms_string_empty(), resolved = ms_string_empty();
  MsSpan start = target_path;
  if (start.len == 0) {
    start = ms_dir_current(&cwd) ? ms_string_span(&cwd) : ms_span_of_text(".");
  } else {
    if (ms_file_real_path(start, &resolved)) start = ms_string_span(&resolved);
    if (!ms_dir_exists(start)) {
      MsSpan parent = ms_path_parent(start);
      start = parent.len > 0 ? parent : (ms_dir_current(&cwd) ? ms_string_span(&cwd) : ms_span_of_text("."));
    }
  }
  MsStrBuild root = ms_strbuild_new();
  ms_cache_resolve_root(find_project_or_workspace_root(start, &root) ? ms_strbuild_span(&root) : ms_span_of(NULL, 0), out);
  ms_strbuild_free(&root); ms_string_release(&resolved); ms_string_release(&cwd);
}

/* ---- environment settings & toolchain resolution ---- */

static MsSpan setting(const char *name, MsStrBuild *value) {
  MsString named = ms_string_empty();
  if (ms_env_get(name, &named) && ms_string_span(&named).len != 0) {
    ms_strbuild_clear(value);
    ms_strbuild_append(value, ms_string_span(&named));
  }
  ms_string_release(&named);
  return ms_strbuild_span(value);
}

static bool env_number(const char *name, uint32_t *number) {
  MsString value = ms_string_empty();
  bool set = ms_env_get(name, &value) && ms_string_span(&value).len != 0;
  uint64_t parsed = 0;
  size_t at = 0;
  if (set && number != NULL) {
    bool read = ms_span_take_u64(ms_string_span(&value), &at, &parsed);
    *number = !read ? 0 : parsed > UINT32_MAX ? UINT32_MAX : (uint32_t)parsed;
  }
  ms_string_release(&value);
  return set;
}

static bool ops_from_env(void) {
  MsString v = ms_string_empty();
  bool set = ms_env_get("MS_COUNT_OPS", &v) && !ms_span_is_text(ms_string_span(&v), "0");
  ms_string_release(&v);
  return set;
}

static uint32_t wide_leaves(bool debug) {
  uint32_t n = debug ? DEBUG_WIDE_LEAVES : RELEASE_WIDE_LEAVES;
  (void)env_number("MS_WIDE_LEAVES", &n);
  return n != 0 && n < MIN_WIDE_LEAVES ? MIN_WIDE_LEAVES : n;
}

static void unit_limits(BackendOptions *b) {
  uint32_t forced = 0;
  bool set = env_number("MS_UNITS", &forced);
  b->units = !set ? 0 : forced < 1 ? 1 : forced;
  b->unit_bytes = set ? 0 : UNIT_BYTES;
}

static MsSpan cranelift_library(void) {
  static MsStrBuild chosen;
  static bool known;
  if (!known) {
    known = true;
    chosen = ms_strbuild_new();
    MsStrBuild root = ms_strbuild_new();
    if (install_root(&root)) ms_path_append_joined(&chosen, ms_strbuild_span(&root), ms_span_of_text(CRANELIFT_LIBRARY));
    else ms_strbuild_append_text(&chosen, MS_BUILD_CRANELIFT);
    ms_strbuild_free(&root);
    (void)setting("MS_CRANELIFT", &chosen);
  }
  return ms_strbuild_span(&chosen);
}

static bool resolve_cpu(MsSpan requested, MsSpan llvm, MsSpan *cpu, MsSpan *features) {
  static MsStrBuild name, list;
  static bool have;
  *cpu = requested; *features = (MsSpan){0};
  if (!ms_span_is_text(requested, "native")) return true;
  if (!have) {
    name = ms_strbuild_new(); list = ms_strbuild_new();
    MsStrBuild why = ms_strbuild_new();
    have = llvm_host_cpu(llvm, &name, &list, &why);
    ms_strbuild_free(&why);
    if (!have) return false;
  }
  *cpu = ms_strbuild_span(&name); *features = ms_strbuild_span(&list);
  return true;
}

BackendOptions ms_pipeline_backend_options(const MsLinkRequest *req) {
  uint32_t cl_threads = 0;
  (void)env_number("MS_CL_THREADS", &cl_threads);
  return (BackendOptions){.optimize = true, .unchecked = req->build_type == MS_BUILD_RELEASEFAST,
                          .verify_final = req->build_type == MS_BUILD_DEBUG, .tests = req->tests, .bench = req->bench,
                          .count_ops = req->count_ops || ops_from_env(),
                          .wide_leaves = wide_leaves(req->build_type == MS_BUILD_DEBUG),
                          .poison_slots = env_number("MS_POISON_SLOTS", NULL), .cl_threads = cl_threads,
                          .cranelift = req->build_type == MS_BUILD_DEBUG ? cranelift_library() : ms_span_of(NULL, 0)};
}

static void resolve_link_tools(bool static_libc, LinkTools *t) {
  *t = (LinkTools){ms_strbuild_new(), ms_strbuild_new(), ms_strbuild_new(), ms_strbuild_new(), {0}, {0}, {0}, {0}};
  MsStrBuild root = ms_strbuild_new();
  if (install_root(&root)) {
    ms_path_append_joined(&t->lld_text, ms_strbuild_span(&root), ms_span_of_text("bin/lld" TOOL_SUFFIX));
    ms_path_append_joined(&t->files_text, ms_strbuild_span(&root), ms_span_of_text("files"));
    (void)install_runtime(ms_strbuild_span(&root), static_libc, &t->runtime_text);
    ms_path_append_joined(&t->llvm_text, ms_strbuild_span(&root), ms_span_of_text(LLVM_LIBRARY));
  } else {
    ms_strbuild_append_text(&t->lld_text, "lld");
    ms_strbuild_append_text(&t->files_text, MS_BUILD_FILES);
    ms_strbuild_append_text(&t->runtime_text, static_libc ? MS_BUILD_RUNTIME_STATIC : MS_BUILD_RUNTIME);
    ms_strbuild_append_text(&t->llvm_text, MS_BUILD_LLVM);
  }
  ms_strbuild_free(&root);
  t->llvm = setting("MS_LLVM", &t->llvm_text); t->lld = setting("MS_LLD", &t->lld_text);
  t->files = setting("MS_FILES", &t->files_text); t->runtime = setting("MS_RUNTIME", &t->runtime_text);
}

static void free_link_tools(LinkTools *t) {
  ms_strbuild_free(&t->runtime_text); ms_strbuild_free(&t->files_text);
  ms_strbuild_free(&t->lld_text); ms_strbuild_free(&t->llvm_text);
}

/* ---- link manifests & output stamps ---- */

static const char LINK_MANIFEST_HEADER[] = "mslink-v2\n";

static void compute_link_key(const MsLinkCacheRequest *job, const MsCache *cache, const LinkTools *tools,
                             uint8_t out_key[MS_CACHE_KEY_LEN]) {
  const bool debug = job->build_type == MS_BUILD_DEBUG;
  BackendOptions limits = {0};
  unit_limits(&limits);
  if (!debug) (void)resolve_cpu(job->cpu, tools->llvm, &limits.cpu, &limits.features);
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-c-link-manifest-v3");
  hash_span(&ctx, ms_string_span(&cache->compiler_id));
  hash_bool(&ctx, debug);
  hash_span(&ctx, ms_cli_backend_binary_id(debug, debug ? cranelift_library() : tools->llvm));
  hash_span(&ctx, emit_host_triple());
  hash_u32(&ctx, (uint32_t)job->build_type);
  hash_bool(&ctx, job->tests); hash_bool(&ctx, job->bench);
  hash_bool(&ctx, job->count_ops || ops_from_env());
  hash_u32(&ctx, wide_leaves(debug));
  hash_bool(&ctx, env_number("MS_POISON_SLOTS", NULL));
  hash_u32(&ctx, limits.units); hash_u64(&ctx, (uint64_t)limits.unit_bytes);
  hash_span(&ctx, limits.cpu); hash_span(&ctx, limits.features);
  MsStrBuild opt_cfg = ms_strbuild_new();
  mir_optimize_config(&opt_cfg);
  hash_span(&ctx, ms_strbuild_span(&opt_cfg));
  ms_strbuild_free(&opt_cfg);
  const MsGraph *g = job->graph;
  hash_span(&ctx, g->entry); hash_span(&ctx, g->source_root); hash_bool(&ctx, g->library);
  hash_u64(&ctx, (uint64_t)g->count);
  for (size_t i = 0; i < g->count; i++) {
    const MsGraphModule *m = &g->modules[i];
    hash_span(&ctx, m->name); hash_span(&ctx, m->path); hash_span(&ctx, m->std_name); hash_bool(&ctx, m->missing);
    hash_span(&ctx, ms_span_of(ms_source_file_digest(m->file), MS_SHA256_HEX_LEN));
    hash_u32(&ctx, m->syntax.nimports);
    for (uint32_t j = 0; j < m->syntax.nimports; j++) hash_u32(&ctx, m->targets != NULL ? (uint32_t)m->targets[j] : (uint32_t)MS_NO_MODULE);
  }
  hash_u64(&ctx, (uint64_t)g->package_count);
  for (size_t i = 0; i < g->package_count; i++) {
    const MsGraphPackage *p = &g->packages[i];
    hash_span(&ctx, p->prefix); hash_span(&ctx, p->spec); hash_bool(&ctx, p->member);
    hash_u64(&ctx, (uint64_t)p->effect_count);
    for (size_t e = 0; e < p->effect_count; e++) hash_span(&ctx, p->effects[e]);
  }
  finish_key(&ctx, out_key);
}

static void encode_link_manifest(const BackendUnit *units, uint32_t count, const MsSpan *tests, size_t ntests, MsStrBuild *out) {
  ms_strbuild_append_text(out, LINK_MANIFEST_HEADER);
  ms_strbuild_printf(out, "%u\n", count);
  for (uint32_t i = 0; i < count; i++) { ms_strbuild_append(out, ms_span_of(units[i].cache_key, MS_CACHE_KEY_LEN)); ms_strbuild_append_byte(out, '\n'); }
  ms_strbuild_printf(out, "%zu\n", ntests);
  for (size_t i = 0; i < ntests; i++) { ms_strbuild_printf(out, "%zu ", tests[i].len); ms_strbuild_append(out, tests[i]); ms_strbuild_append_byte(out, '\n'); }
}

static bool parse_u64_until(MsSpan bytes, size_t *pos, uint8_t term, uint64_t *out) {
  if (!ms_span_take_u64(bytes, pos, out) || *pos >= bytes.len || bytes.ptr[*pos] != term) return false;
  (*pos)++;
  return true;
}

static bool decode_link_manifest(MsSpan bytes, CacheKeyBytes **out_keys, uint32_t *out_count, MsArena *arena, MsSpanList *out_tests) {
  *out_keys = NULL; *out_count = 0;
  const size_t hdr = sizeof(LINK_MANIFEST_HEADER) - 1, stride = MS_CACHE_KEY_LEN + 1;
  if (bytes.len <= hdr || !ms_span_equal(ms_span_of(bytes.ptr, hdr), ms_span_of((const uint8_t *)LINK_MANIFEST_HEADER, hdr))) return false;
  size_t pos = hdr;
  uint64_t count = 0, ntests = 0;
  if (!parse_u64_until(bytes, &pos, '\n', &count) || count == 0 || count > UINT32_MAX || count > (bytes.len - pos) / stride) return false;
  for (size_t i = 0; i < count; i++) {
    const uint8_t *ln = bytes.ptr + pos + i * stride;
    if (ln[MS_CACHE_KEY_LEN] != '\n') return false;
    for (size_t k = 0; k < MS_CACHE_KEY_LEN; k++) if (!((ln[k] >= '0' && ln[k] <= '9') || (ln[k] >= 'a' && ln[k] <= 'f'))) return false;
  }
  const size_t keys_start = pos;
  pos += (size_t)count * stride;
  if (!parse_u64_until(bytes, &pos, '\n', &ntests) || ntests > (bytes.len - pos) / 3) return false;
  for (uint64_t i = 0; i < ntests; i++) {
    uint64_t len = 0;
    if (!parse_u64_until(bytes, &pos, ' ', &len) || len >= bytes.len - pos || bytes.ptr[pos + (size_t)len] != '\n') return false;
    if (arena != NULL && out_tests != NULL) ms_span_list_push(out_tests, ms_arena_copy(arena, ms_span_of(bytes.ptr + pos, (size_t)len)));
    pos += (size_t)len + 1;
  }
  if (pos != bytes.len) return false;
  CacheKeyBytes *keys = ms_alloc((size_t)count * sizeof *keys);
  for (size_t i = 0; i < count; i++) __builtin_memcpy(keys[i], bytes.ptr + keys_start + i * stride, MS_CACHE_KEY_LEN);
  *out_keys = keys; *out_count = (uint32_t)count;
  return true;
}

static bool executable_at(MsStrBuild *path) {
  if (ms_file_is_regular(ms_strbuild_span(path))) return true;
#ifdef _WIN32
  ms_strbuild_append_text(path, ".exe");
  return ms_file_is_regular(ms_strbuild_span(path));
#else
  return false;
#endif
}

static bool resolve_executable_path(MsSpan cmd, MsStrBuild *out) {
  if (ms_span_has_byte(cmd, '/') || ms_span_has_byte(cmd, '\\')) { ms_strbuild_append(out, cmd); return executable_at(out); }
  MsString path_env = ms_string_empty();
  size_t at = 0;
  MsSpan dir;
  bool found = false, listed = cmd.len != 0 && ms_env_get("PATH", &path_env);
  while (!found && listed && ms_path_list_next(ms_string_span(&path_env), &at, &dir)) {
    ms_strbuild_clear(out); ms_path_append_joined(out, dir, cmd); found = executable_at(out);
  }
  ms_string_release(&path_env);
  return found;
}

static bool hash_file_stat(MsSha256 *ctx, MsSpan path) {
  uint64_t size = 0; int64_t mtime = 0;
  if (!ms_cache_stat_file(path, &size, &mtime)) return false;
  hash_span(ctx, path); hash_u64(ctx, size); hash_u64(ctx, (uint64_t)mtime);
  return true;
}

static int64_t cmp_span_entry(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  MsSpan l, r;
  __builtin_memcpy(&l, a, sizeof l); __builtin_memcpy(&r, b, sizeof r);
  return ms_span_compare(l, r);
}

static bool stamp_payload(const MsLinkCacheRequest *job, const LinkTools *tools, const uint8_t link_key[MS_CACHE_KEY_LEN], MsStrBuild *payload) {
  uint64_t size = 0; int64_t mtime = 0;
  if (!ms_cache_stat_file(job->output, &size, &mtime)) return false;
  MsStrBuild lld_res = ms_strbuild_new();
  uint8_t lld_id[MS_CACHE_ID_LEN], fp[MS_CACHE_KEY_LEN];
  bool have_lld = resolve_executable_path(tools->lld, &lld_res) && ms_cache_binary_id(ms_strbuild_span(&lld_res), lld_id);
  ms_strbuild_free(&lld_res);
  if (!have_lld) return false;
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-output-stamp-v1");
  hash_span(&ctx, ms_span_of(link_key, MS_CACHE_KEY_LEN));
  hash_span(&ctx, ms_span_of(lld_id, MS_CACHE_ID_LEN));
  hash_bool(&ctx, job->static_libc); hash_bool(&ctx, job->build_type == MS_BUILD_MINSIZEREL); hash_bool(&ctx, job->build_type == MS_BUILD_DEBUG);
  if (tools->files.len == 0) {
    hash_u64(&ctx, 0);
  } else {
    MsDirEntryList entries = {0};
    if (!ms_dir_list(tools->files, &entries)) return false;
    MsSpan *names = ms_alloc((entries.len + 1) * sizeof *names);
    size_t count = 0;
    for (size_t i = 0; i < entries.len; i++) if (entries.ptr[i].kind == MS_PATH_FILE) names[count++] = ms_string_span(&entries.ptr[i].name);
    if (count > 1) ms_sort((uint8_t *)names, count, sizeof *names, cmp_span_entry, NULL);
    hash_u64(&ctx, (uint64_t)count);
    bool ok = true;
    for (size_t i = 0; ok && i < count; i++) {
      MsStrBuild full = ms_strbuild_new();
      ms_path_append_joined(&full, tools->files, names[i]);
      ok = hash_file_stat(&ctx, ms_strbuild_span(&full));
      ms_strbuild_free(&full);
    }
    ms_free(names); ms_dir_entries_free(&entries);
    if (!ok) return false;
  }
  size_t at = 0; MsSpan arc;
  while (ms_path_list_next(tools->runtime, &at, &arc)) if (!hash_file_stat(&ctx, arc)) return false;
  for (size_t i = 0; job->graph != NULL && i < job->graph->link_count; i++) if (!hash_file_stat(&ctx, job->graph->link_files[i])) return false;
  for (size_t i = 0; i < job->link_count; i++) if (!hash_file_stat(&ctx, job->link[i])) return false;
  finish_key(&ctx, fp);
  bool has_dsym = false;
#ifdef __APPLE__
  MsStrBuild dsym = ms_strbuild_new();
  ms_strbuild_append(&dsym, job->output); ms_strbuild_append_text(&dsym, ".dSYM");
  has_dsym = ms_dir_exists(ms_strbuild_span(&dsym));
  ms_strbuild_free(&dsym);
#endif
  ms_strbuild_append_text(payload, "stamp-v1\n");
  ms_strbuild_append(payload, ms_span_of(fp, MS_CACHE_KEY_LEN));
  ms_strbuild_printf(payload, "\n%llu\n%lld\n%d\n", (unsigned long long)size, (long long)mtime, has_dsym ? 1 : 0);
  return true;
}

static void output_stamp_key(MsSpan output, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx); hash_text(&ctx, "ms-output-path-v1"); hash_span(&ctx, output); finish_key(&ctx, out_key);
}

static bool output_stamp_hit(const MsCache *cache, const MsLinkCacheRequest *job, const LinkTools *tools, const uint8_t link_key[MS_CACHE_KEY_LEN]) {
  if (cache->mode != MS_CACHE_ON || job->output.len == 0) return false;
  uint8_t key[MS_CACHE_KEY_LEN];
  output_stamp_key(job->output, key);
  MsStrBuild stored = ms_strbuild_new(), now = ms_strbuild_new();
  bool hit = ms_cache_stamp_lookup(cache, ms_span_of(key, MS_CACHE_KEY_LEN), &stored) &&
             stamp_payload(job, tools, link_key, &now) && ms_span_equal(ms_strbuild_span(&stored), ms_strbuild_span(&now));
  ms_strbuild_free(&stored); ms_strbuild_free(&now);
  return hit;
}

static bool output_stamp_save(MsCache *cache, const MsLinkCacheRequest *job, const LinkTools *tools, const uint8_t link_key[MS_CACHE_KEY_LEN], uint8_t out_key[MS_CACHE_KEY_LEN]) {
  if (cache->mode == MS_CACHE_OFF || !cache->writable || job->output.len == 0) return false;
  output_stamp_key(job->output, out_key);
  MsStrBuild now = ms_strbuild_new();
  bool stored = stamp_payload(job, tools, link_key, &now) &&
                ms_cache_stamp_store(cache, ms_span_of(out_key, MS_CACHE_KEY_LEN), ms_strbuild_span(&now));
  ms_strbuild_free(&now);
  return stored;
}

/* ---- pipeline entry points ---- */

static void open_cache_for_path(MsSpan entry_file, MsCacheMode mode, MsCache *cache) {
  if (mode == MS_CACHE_OFF) { *cache = (MsCache){.mode = MS_CACHE_OFF}; return; }
  MsStrBuild root = ms_strbuild_new();
  ms_cli_cache_root(entry_file, &root);
  ms_cache_open(cache, ms_strbuild_span(&root), ms_cache_compiler_id(ms_span_of_text(MS_VERSION)), mode, ms_cache_max_bytes_from_env());
  ms_strbuild_free(&root);
}

static bool link_objects(const MsLinkCacheRequest *job, const LinkTools *tools, MsSpanList *inputs, MsSpan *error) {
  size_t at = 0; MsSpan arc;
  while (ms_path_list_next(tools->runtime, &at, &arc)) ms_span_list_push(inputs, arc);
  for (size_t i = 0; job->graph != NULL && i < job->graph->link_count; i++) ms_span_list_push(inputs, job->graph->link_files[i]);
  for (size_t i = 0; i < job->link_count; i++) ms_span_list_push(inputs, job->link[i]);
  const LinkOptions link = {.lld = tools->lld, .files = tools->files, .strip = job->build_type == MS_BUILD_MINSIZEREL,
                            .quick = job->build_type == MS_BUILD_DEBUG, .musl = job->static_libc};
  const LinkRequest req = {.object = inputs->ptr[0], .inputs = inputs->ptr + 1, .input_count = inputs->len - 1,
                           .output = job->output, .temporary = job->temporary};
  MsStrBuild why = ms_strbuild_new();
  bool ok = link_executable(&link, &req, &why) || fail(error, "", ms_strbuild_span(&why));
  ms_strbuild_free(&why); ms_span_list_free(inputs);
  return ok;
}

static bool open_link_cache(const MsLinkCacheRequest *req, MsCache *cache, LinkTools *tools, uint8_t link_key[MS_CACHE_KEY_LEN]) {
  if (req->graph == NULL || env_number("MS_COPY_PROBE", NULL) || ms_cache_mode_from_env() != MS_CACHE_ON) return false;
  MsSpan src = req->source_path.len > 0 ? req->source_path : ms_pipeline_source_path(req->graph, ms_pipeline_graph_entry_index(req->graph));
  *cache = (MsCache){0};
  open_cache_for_path(src, MS_CACHE_ON, cache);
  if (cache->mode != MS_CACHE_ON) { ms_cache_close(cache); return false; }
  resolve_link_tools(req->static_libc, tools);
  compute_link_key(req, cache, tools, link_key);
  return true;
}

static void free_paths(MsStrBuild *paths, uint32_t count) {
  for (uint32_t u = 0; u < count; u++) ms_strbuild_free(&paths[u]);
  ms_free(paths);
}

static bool cached_link_objects(const MsCache *cache, const uint8_t link_key[MS_CACHE_KEY_LEN], MsArena *arena,
                                MsSpanList *out_tests, MsStrBuild **paths, uint32_t *count) {
  size_t saved = out_tests != NULL ? out_tests->len : 0;
  MsStrBuild manifest = ms_strbuild_new();
  CacheKeyBytes *keys = NULL;
  *count = 0;
  bool hit = ms_cache_link_lookup(cache, ms_span_of(link_key, MS_CACHE_KEY_LEN), &manifest) &&
             decode_link_manifest(ms_strbuild_span(&manifest), &keys, count, arena, out_tests);
  ms_strbuild_free(&manifest);
  *paths = hit ? ms_alloc((size_t)*count * sizeof **paths) : NULL;
  for (uint32_t u = 0; hit && u < *count; u++) (*paths)[u] = ms_strbuild_new();
  for (uint32_t u = 0; hit && u < *count; u++) hit = ms_cache_lookup(cache, ms_span_of(keys[u], MS_CACHE_KEY_LEN), &(*paths)[u]);
  ms_free(keys);
  if (!hit) { free_paths(*paths, *paths != NULL ? *count : 0); *paths = NULL; if (out_tests != NULL) out_tests->len = saved; }
  return hit;
}

bool ms_pipeline_probe_test_names(const MsLinkCacheRequest *req, MsArena *arena, MsSpanList *out_tests) {
  MsCache cache; LinkTools tools; uint8_t link_key[MS_CACHE_KEY_LEN];
  if (!open_link_cache(req, &cache, &tools, link_key)) return false;
  MsStrBuild *paths = NULL; uint32_t n = 0;
  bool hit = cached_link_objects(&cache, link_key, arena, out_tests, &paths, &n);
  free_paths(paths, hit ? n : 0); free_link_tools(&tools); ms_cache_close(&cache);
  return hit;
}

bool ms_pipeline_try_link_cached(const MsLinkCacheRequest *req, MsSpan *error) {
  *error = (MsSpan){0};
  bool report = ms_build_times_enabled(); int64_t mark = ms_clock_ns();
  MsCache cache; LinkTools tools; uint8_t link_key[MS_CACHE_KEY_LEN];
  if (!open_link_cache(req, &cache, &tools, link_key)) return false;
  MsStrBuild *paths = NULL; uint32_t n = 0;
  bool ok = true, hit = !req->temporary && output_stamp_hit(&cache, req, &tools, link_key);
  if (hit) {
    if (report) (void)fprintf(stderr, "link cache: hit (output up to date)\n");
    ms_build_time_step(report, "  link-cache", &mark);
  } else if (cached_link_objects(&cache, link_key, NULL, NULL, &paths, &n)) {
    hit = true;
    if (report) (void)fprintf(stderr, "link cache: hit (%u objs)\n", n);
    ms_build_time_step(report, "  link-cache", &mark);
    MsSpan parent = ms_path_parent(req->output);
    if (parent.len > 0 && !ms_dir_make_all(parent)) {
      MsStrBuild d = ms_strbuild_new();
      ms_strbuild_append(&d, parent); ms_strbuild_append_text(&d, "; check that its parent is writable");
      ok = fail(error, "cannot create the output directory ", ms_strbuild_span(&d));
      ms_strbuild_free(&d);
    }
    if (ok) {
      MsSpanList inputs = {0};
      for (uint32_t u = 0; u < n; u++) ms_span_list_push(&inputs, ms_strbuild_span(&paths[u]));
      ok = link_objects(req, &tools, &inputs, error);
      ms_build_time_step(report, "link", &mark);
      uint8_t stamp_key[MS_CACHE_KEY_LEN];
      if (ok && !req->temporary) (void)output_stamp_save(&cache, req, &tools, link_key, stamp_key);
    }
    free_paths(paths, n);
  }
  free_link_tools(&tools); ms_cache_close(&cache);
  return hit && ok;
}

bool ms_pipeline_link(const MsLinkRequest *req, MsSpan *error) {
  bool report = ms_build_times_enabled(); int64_t mark = ms_clock_ns();
  MsCache cache = {0};
  MsSpan entry_file = req->source_path;
  if (entry_file.len == 0 && req->program != NULL && req->entry < req->program->modules.len)
    entry_file = ms_names_span(req->program->names, req->program->modules.ptr[req->entry].file);
  open_cache_for_path(entry_file, ms_cache_mode_from_env(), &cache);
  LinkTools tools;
  resolve_link_tools(req->static_libc, &tools);
  MsStrBuild why = ms_strbuild_new();
  BackendOptions backend = ms_pipeline_backend_options(req);
  backend.cache = &cache; backend.llvm = tools.llvm; backend.output = req->output;
  backend.llvm_vectorize = req->build_type != MS_BUILD_DEBUG;
  bool cpu_ok = req->build_type == MS_BUILD_DEBUG || resolve_cpu(req->cpu, tools.llvm, &backend.cpu, &backend.features) ||
                (ms_strbuild_append_text(&why, "cannot read the CPU of this machine for --cpu native"), false);
  unit_limits(&backend);
  BackendProgram program;
  bool ok = (cpu_ok && ms_backend_compile(req->program, req->entry, &backend, &program, &why)) || fail(error, "", ms_strbuild_span(&why));
  ms_build_time_step(report, "codegen", &mark);
  uint32_t nobjects = ok ? program.nunits : 0u, hits = 0, misses = 0;
  MsSpanList keep = {0};
  uint8_t link_key[MS_CACHE_KEY_LEN], stamp_key[MS_CACHE_KEY_LEN];
  bool all_have_keys = cache.mode != MS_CACHE_OFF && nobjects > 0, any_stored = req->mod_any_stored;
  for (uint32_t u = 0; u < nobjects; u++) {
    const BackendUnit *unit = &program.units[u];
    all_have_keys = all_have_keys && unit->has_key;
    if (unit->cache_hit || unit->cache_stored) ms_span_list_push(&keep, ms_span_of(unit->cache_key, MS_CACHE_KEY_LEN));
    hits += unit->cache_hit ? 1u : 0u; misses += unit->cache_hit ? 0u : 1u;
    any_stored = any_stored || unit->cache_stored;
  }
  size_t cached_objects = keep.len;
  if (ok && report && cache.mode != MS_CACHE_OFF) (void)fprintf(stderr, "cache: %u hit, %u miss\n", hits, misses);
  ms_build_time_step(report, "object", &mark);
  const MsLinkCacheRequest job = {.graph = req->graph, .build_type = req->build_type, .output = req->output,
                                  .link = req->link, .link_count = req->link_count, .static_libc = req->static_libc,
                                  .cpu = req->cpu, .tests = req->tests, .bench = req->bench, .temporary = req->temporary, .count_ops = req->count_ops};
  if (ok && nobjects > 0) {
    MsSpanList inputs = {0};
    for (uint32_t u = 0; u < nobjects; u++) ms_span_list_push(&inputs, ms_strbuild_span(&program.units[u].path));
    ok = link_objects(&job, &tools, &inputs, error);
  }
  ms_build_time_step(report, "link", &mark);
  if (ok && cache.mode != MS_CACHE_OFF && req->graph != NULL && all_have_keys) {
    compute_link_key(&job, &cache, &tools, link_key);
    MsSpan lks = ms_span_of(link_key, MS_CACHE_KEY_LEN);
    MsStrBuild manifest = ms_strbuild_new();
    encode_link_manifest(program.units, nobjects, req->test_names, req->test_name_count, &manifest);
    if (cache.mode == MS_CACHE_VERIFY) {
      MsStrBuild vw = ms_strbuild_new();
      if (!ms_cache_link_verify_bytes(&cache, lks, ms_strbuild_span(&manifest), &vw)) ok = fail(error, "", ms_strbuild_span(&vw));
      ms_strbuild_free(&vw);
    }
    if (ok && cache.writable && cached_objects == nobjects) {
      if (ms_cache_link_store(&cache, lks, ms_strbuild_span(&manifest))) { ms_span_list_push(&keep, lks); any_stored = true; }
      if (!req->temporary && output_stamp_save(&cache, &job, &tools, link_key, stamp_key)) {
        ms_span_list_push(&keep, ms_span_of(stamp_key, MS_CACHE_KEY_LEN)); any_stored = true;
      }
    }
    ms_strbuild_free(&manifest);
  }
  for (size_t at = 0; at + MS_CACHE_KEY_LEN <= req->mod_keep_keys.len; at += MS_CACHE_KEY_LEN)
    ms_span_list_push(&keep, ms_span_of(req->mod_keep_keys.ptr + at, MS_CACHE_KEY_LEN));
  if (ok && any_stored && keep.len > 0) ms_cache_prune(&cache, keep.ptr, keep.len);
  ms_span_list_free(&keep); free_link_tools(&tools); if (cpu_ok) ms_backend_program_free(&program); ms_strbuild_free(&why); ms_cache_close(&cache);
  return ok;
}
