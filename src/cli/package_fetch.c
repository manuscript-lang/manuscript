/* Owns the git-backed remote (package_fetch.h): running git, validating downloaded packages, managing cache
 * permissions, listing tags, downloading into a temporary directory, hashing, and storing in the cache. */
#define _POSIX_C_SOURCE 200809L /* libuv's headers need the POSIX types under -std=c17 */

#include "cli/package_fetch.h"

#include <uv.h>

#include "base/alloc.h"
#include "base/bytes.h"
#include "base/dir.h"
#include "base/file.h"
#include "base/message.h"
#include "base/ostext.h"
#include "base/path.h"
#include "base/process.h"
#include "cli/files.h"
#include "compiler/project/manifest.h"
#include "compiler/project/project.h"

/* ---- Cache permissions ---- */

enum { MODE_READ_EXECUTE = 0555, MODE_OWNER_WRITE = 0200, MODE_DIRECTORY_LOCKED = 0555, MODE_DIRECTORY_OPEN = 0755 };

static void cache_change_mode(MsSpan path, bool locked, bool directory) {
  MsOsText name = ms_os_text_new(path);
  uv_fs_t request;
  int mode = directory ? (locked ? MODE_DIRECTORY_LOCKED : MODE_DIRECTORY_OPEN) : 0;
  if (!directory && uv_fs_stat(NULL, &request, name.ptr, NULL) == 0) {
    const int current = (int)uv_fs_get_statbuf(&request)->st_mode;
    mode = locked ? (current & MODE_READ_EXECUTE) : (current | MODE_OWNER_WRITE);
  }
  if (!directory) uv_fs_req_cleanup(&request);
#ifdef _WIN32
  if (!directory) {
    (void)uv_fs_chmod(NULL, &request, name.ptr, mode, NULL);
    uv_fs_req_cleanup(&request);
  }
#else
  (void)uv_fs_chmod(NULL, &request, name.ptr, mode, NULL);
  uv_fs_req_cleanup(&request);
#endif
  ms_os_text_free(&name);
}

static void cache_walk_mode(MsSpan dir, bool locked) {
  if (!locked) cache_change_mode(dir, false, true);
  MsDirEntryList entries = {0};
  if (ms_dir_list(dir, &entries)) {
    for (size_t i = 0; i < entries.len; i++) {
      MsStrBuild child = ms_strbuild_new();
      ms_strbuild_append(&child, dir);
      ms_strbuild_append_byte(&child, '/');
      ms_strbuild_append(&child, ms_string_span(&entries.ptr[i].name));
      if (entries.ptr[i].kind == MS_PATH_DIRECTORY) cache_walk_mode(ms_strbuild_span(&child), locked);
      else if (entries.ptr[i].kind == MS_PATH_FILE) cache_change_mode(ms_strbuild_span(&child), locked, false);
      ms_strbuild_free(&child);
    }
  }
  ms_dir_entries_free(&entries);
  if (locked) cache_change_mode(dir, true, true);
}

static void ms_cache_protect(MsSpan dir) { cache_walk_mode(dir, true); }
static void ms_cache_unprotect(MsSpan dir) { cache_walk_mode(dir, false); }

/* ---- Git runner ---- */

static bool ms_git_open(MsGit *git, MsArena *arena, MsSpan *error) {
  git->arena = arena;
  MsString temp = ms_temp_dir();
  const bool made = ms_dir_make_temp(ms_string_span(&temp), ms_span_of_text("ms-git-"), &git->directory);
  ms_string_release(&temp);
  if (!made) {
    *error = ms_span_of_text("cannot make a temporary directory for git");
    return false;
  }
  git->log = ms_cli_joined(arena, ms_string_span(&git->directory), ms_span_of_text("git.log"));
  return true;
}

static void ms_git_close(MsGit *git) {
  ms_path_remove_tree(ms_string_span(&git->directory));
  ms_string_release(&git->directory);
}

static MsSpan ms_git_redact(MsArena *arena, MsSpan text) {
  MsStrBuild out = ms_strbuild_new();
  for (size_t at = 0; at < text.len;) {
    if (!(text.ptr[at] == ':' && at + 2 < text.len && text.ptr[at + 1] == '/' && text.ptr[at + 2] == '/')) {
      ms_strbuild_append_byte(&out, text.ptr[at++]);
      continue;
    }
    ms_strbuild_append_text(&out, "://");
    at += 3;
    size_t end = at;
    while (end < text.len && text.ptr[end] > ' ' && text.ptr[end] != '/' && text.ptr[end] != '\'' && text.ptr[end] != '"') {
      end++;
    }
    size_t start = at;
    for (size_t i = at; i < end; i++) {
      if (text.ptr[i] == '@') start = i + 1;
    }
    ms_strbuild_append(&out, ms_span_of(text.ptr + start, end - start));
    at = end;
  }
  return ms_message_take_builder(arena, &out);
}

static bool ms_git_run(MsGit *git, MsSpan directory, const char *protocols, const char *const *args, size_t count,
                       MsSpan *output, MsSpan *error) {
  static const char *const fixed[] = {"git", "-c", "core.autocrlf=false", "-c", "core.safecrlf=false", "-c",
                                      "advice.detachedHead=false", "-c", "http.lowSpeedLimit=1000", "-c",
                                      "http.lowSpeedTime=30"};
  const size_t fixed_count = MS_COUNT_OF(fixed);
  MsSpan *argv = MS_ARENA_NEW_ARRAY(git->arena, MsSpan, fixed_count + count);
  for (size_t i = 0; i < fixed_count; i++) argv[i] = ms_span_of_text(fixed[i]);
  for (size_t i = 0; i < count; i++) argv[fixed_count + i] = ms_span_of_text(args[i]);
  const MsSpan env[3] = {ms_span_of_text("GIT_TERMINAL_PROMPT=0"), ms_span_of_text("LC_ALL=C"),
                         ms_message_format(git->arena, "GIT_ALLOW_PROTOCOL=%s", protocols)};
  const MsProcessSpec spec = {.argv = argv, .argc = fixed_count + count, .directory = directory, .env = env, .envc = 3,
                              .log_path = git->log};
  int status = 0;
  MsStrBuild why = ms_strbuild_new();
  const bool ran = ms_process_run(&spec, &status, &why);
  ms_strbuild_free(&why);
  if (!ran) {
    *error = ms_span_of_text("cannot run git; install git and put it on PATH");
    return false;
  }
  const MsSpan said = ms_cli_read_text(git->arena, git->log);
  if (status != 0) {
    MsStrBuild line = ms_strbuild_new();
    for (size_t i = 0; i < count; i++) {
      if (i > 0) ms_strbuild_append_byte(&line, ' ');
      ms_strbuild_append_text(&line, args[i]);
    }
    MsSpan trimmed = said;
    while (trimmed.len > 0 && trimmed.ptr[trimmed.len - 1] <= ' ') trimmed.len--;
    while (trimmed.len > 0 && trimmed.ptr[0] <= ' ') trimmed = ms_span_of(trimmed.ptr + 1, trimmed.len - 1);
    *error = ms_message_format(git->arena, "git %S failed: %S",
                               ms_git_redact(git->arena, ms_message_take_builder(git->arena, &line)),
                               ms_git_redact(git->arena, trimmed));
    return false;
  }
  *output = said;
  return true;
}

/* ---- Package validation ---- */

static bool is_reserved_name(MsSpan name) {
  static const char *const reserved[] = {"con",  "prn",  "aux",  "nul",  "com1", "com2", "com3", "com4",
                                         "com5", "com6", "com7", "com8", "com9", "lpt1", "lpt2", "lpt3",
                                         "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"};
  size_t stem = 0;
  while (stem < name.len && name.ptr[stem] != '.') stem++;
  if (stem < 3 || stem > 4) return false;
  uint8_t lower[4];
  for (size_t i = 0; i < stem; i++) {
    const uint8_t b = name.ptr[i];
    lower[i] = b >= 'A' && b <= 'Z' ? (uint8_t)(b + 32) : b;
  }
  const MsSpan s = ms_span_of(lower, stem);
  for (size_t i = 0; i < MS_COUNT_OF(reserved); i++) {
    if (ms_span_is_text(s, reserved[i])) return true;
  }
  return false;
}

static bool portable_name(MsSpan name) {
  if (name.len > 0 && (name.ptr[name.len - 1] == '.' || name.ptr[name.len - 1] == ' ')) return false;
  for (size_t i = 0; i < name.len; i++) {
    const uint8_t b = name.ptr[i];
    if (b < 0x20 || b == 0x7f || b == '<' || b == '>' || b == ':' || b == '"' || b == '\\' || b == '|' || b == '?' ||
        b == '*') {
      return false;
    }
  }
  return !is_reserved_name(name);
}

typedef struct SeenPath {
  MsSpan lower, path;
} SeenPath;

MS_LIST_DEFINE(SeenPathList, seen_path_list, SeenPath)

static bool ms_package_reject_unportable(MsGit *git, MsSpan key, MsSpan directory, const char *protocols, MsSpan *error) {
  static const char *const args[] = {"ls-files", "-z", "--stage"};
  MsSpan listing = {0};
  if (!ms_git_run(git, directory, protocols, args, 3, &listing, error)) return false;
  SeenPathList seen = {0};
  bool ok = true;
  for (size_t i = 0, start = 0; ok && i <= listing.len; i++) {
    if (i < listing.len && listing.ptr[i] != 0) continue;
    const MsSpan entry = ms_span_of(listing.ptr + start, i - start);
    start = i + 1;
    size_t tab = 0;
    while (tab < entry.len && entry.ptr[tab] != '\t') tab++;
    if (tab == entry.len) continue;
    const MsSpan meta = ms_span_of(entry.ptr, tab);
    const MsSpan path = ms_span_of(entry.ptr + tab + 1, entry.len - tab - 1);
    if (ms_span_starts_with_text(meta, "120000 ")) {
      *error = ms_message_format(git->arena,
                                 "package %S: package contains the symbolic link %S; a package holds regular files only",
                                 key, path);
      ok = false;
      break;
    }
    for (size_t p = 0, pstart = 0; p <= path.len; p++) {
      if (p < path.len && path.ptr[p] != '/') continue;
      const MsSpan part = ms_span_of(path.ptr + pstart, p - pstart);
      pstart = p + 1;
      if (!portable_name(part)) {
        *error = ms_message_format(git->arena, "package %S: %S has the name \"%S\", which Windows cannot create; rename it",
                                   key, path, part);
        ok = false;
        break;
      }
    }
    if (!ok) break;
    const MsSpan lower = ms_message_lowered(git->arena, path);
    for (size_t s = 0; s < seen.len; s++) {
      if (ms_span_equal(seen.ptr[s].lower, lower)) {
        *error = ms_message_format(git->arena,
                                   "package %S: %S and %S differ only by letter case, so one overwrites the other on "
                                   "macOS and Windows; rename one",
                                   key, seen.ptr[s].path, path);
        ok = false;
        break;
      }
    }
    if (ok) seen_path_list_push(&seen, (SeenPath){.lower = lower, .path = path});
  }
  seen_path_list_free(&seen);
  return ok;
}

static MsSpan without_directory(MsArena *arena, MsSpan message, MsSpan directory) {
  const MsSpan prefix = ms_message_format(arena, "%S/", directory);
  MsStrBuild out = ms_strbuild_new();
  for (size_t at = 0; at < message.len;) {
    if (ms_span_starts_with(ms_span_of(message.ptr + at, message.len - at), prefix)) at += prefix.len;
    else ms_strbuild_append_byte(&out, message.ptr[at++]);
  }
  return ms_message_take_builder(arena, &out);
}

static bool ms_package_validate(MsArena *arena, MsSpan key, MsSpan directory, MsSpan *error) {
  const MsSpan manifest_path = ms_cli_joined(arena, directory, ms_span_of_text("ms.toml"));
  if (ms_path_kind(manifest_path) != MS_PATH_FILE) {
    *error = ms_message_format(arena, "package %S has no ms.toml at its root", key);
    return false;
  }
  MsManifest manifest = {0};
  MsProjectError problem = {0};
  if (!ms_manifest_read(arena, manifest_path, &manifest, &problem)) {
    *error = ms_message_format(arena, "package %S: %S", key,
                               without_directory(arena, ms_project_error_text(arena, &problem), directory));
    ms_manifest_free(&manifest);
    return false;
  }
  const bool has_entry = manifest.entry.len != 0;
  const bool has_embeds = manifest.embeds.len != 0;
  const bool has_link = manifest.has_link;
  const bool has_local = manifest.path_dependencies.len != 0 || manifest.is_workspace;
  ms_manifest_free(&manifest);
  if (has_entry) {
    *error = ms_message_format(arena, "package %S has an entry; a package is a library, so remove entry", key);
    return false;
  }
  if (has_embeds) {
    *error = ms_message_format(arena, "package %S declares [embed]; a package holds source only", key);
    return false;
  }
  if (has_link) {
    *error = ms_message_format(arena, "package %S declares [link]; a package holds source only", key);
    return false;
  }
  if (has_local) {
    *error = ms_message_format(arena, "package %S uses a path dependency or [workspace]; a fetched package depends on urls only", key);
    return false;
  }
  MsDirEntryList entries = {0};
  if (!ms_dir_list(directory, &entries)) {
    *error = ms_message_format(arena, "cannot read directory %S; check that it exists and is readable", directory);
    return false;
  }
  bool ok = true;
  for (size_t i = 0; ok && i < entries.len; i++) {
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    if (name.len > 0 && name.ptr[0] == '@') {
      *error = ms_message_format(arena,
                                 "package %S has a top-level \"%S\"; rename it, names starting with @ are reserved for packages",
                                 key, name);
      ok = false;
    }
  }
  ms_dir_entries_free(&entries);
  return ok;
}

static const char *protocols_for(MsSpan url, bool nested) {
  if (nested || ms_span_starts_with_text(url, "https://")) {
    return "https";
  }
  return "https:file";
}

/* A C string of `text` in the arena. */
static const char *c_text(MsArena *arena, MsSpan text) {
  uint8_t *bytes = MS_ARENA_NEW_ARRAY(arena, uint8_t, text.len + 1);
  for (size_t i = 0; i < text.len; i++) {
    bytes[i] = text.ptr[i];
  }
  return (const char *)bytes;
}

static bool remote_tags(void *self, MsArena *arena, MsSpan url, MsSpan **tags, size_t *count, MsSpan *error) {
  MsGitRemote *remote = self;
  const char *const args[] = {"ls-remote", "--tags", "--refs", "--", c_text(arena, url)};
  MsSpan listing = {0};
  const bool plain = ms_span_starts_with_text(url, "https://");
  if (!ms_git_run(&remote->git, (MsSpan){0}, plain ? "https" : "https:file", args, 5, &listing, error)) {
    return false;
  }
  *tags = MS_ARENA_NEW_ARRAY(arena, MsSpan, listing.len / 2 + 1);
  *count = 0;
  const MsSpan marker = ms_span_of_text("\trefs/tags/");
  size_t start = 0;
  for (size_t i = 0; i <= listing.len; i++) {
    if (i < listing.len && listing.ptr[i] != '\n') {
      continue;
    }
    const MsSpan line = ms_span_of(listing.ptr + start, i - start);
    size_t at = 0;
    if (ms_span_find(line, marker, &at)) {
      (*tags)[(*count)++] = ms_span_of(line.ptr + at + marker.len, line.len - at - marker.len);
    }
    start = i + 1;
  }
  return true;
}

/* ---- the cache ---- */

/* Whether the cache holds the package with `hash` exactly as it was stored: its index is the one the hash names and
 * its files are the ones the index lists. */
static bool cached_intact(MsArena *arena, MsSpan cache, MsSpan hash) {
  MsBytes stored = {0};
  if (!ms_file_read(ms_lock_index_path(arena, cache, hash), &stored)) {
    return false;
  }
  const MsSpan index = ms_arena_copy(arena, ms_bytes_span(&stored));
  ms_bytes_free(&stored);
  MsSpan found = {0};
  MsSpan error = {0};
  return ms_span_equal(ms_lock_hash_index(arena, index), hash) &&
         ms_lock_index_tree(arena, ms_cli_joined(arena, cache, hash), &found, &error) && ms_span_equal(found, index);
}

static bool store(MsArena *arena, MsSpan cache, MsSpan hash, MsSpan index, MsSpan temporary, MsSpan *error) {
  if (cached_intact(arena, cache, hash)) {
    return true;
  }
  /* The index goes first and atomically, so a directory that exists is complete beside its index. */
  const MsSpan index_file = ms_lock_index_path(arena, cache, hash);
  MsStrBuild staged_buf = ms_strbuild_new();
  ms_strbuild_printf(&staged_buf, "%.*s.staged.%llu.%llu", (int)index_file.len, (const char *)index_file.ptr,
                     (unsigned long long)uv_os_getpid(), (unsigned long long)uv_hrtime());
  const MsSpan staged = ms_arena_copy(arena, ms_strbuild_span(&staged_buf));
  ms_strbuild_free(&staged_buf);
  const MsSpan destination = ms_cli_joined(arena, cache, hash);
  if (!ms_file_write(staged, index) || !ms_file_rename(staged, index_file)) {
    ms_path_remove(staged);
    *error = ms_message_format(arena, "cannot write %S; check that the cache directory is writable", index_file);
    return false;
  }
  if (ms_path_kind(destination) != MS_PATH_MISSING) {
    if (cached_intact(arena, cache, hash)) return true;
    ms_cache_unprotect(destination);
    ms_path_remove_tree(destination);
  }
  if (!ms_file_rename(temporary, destination) && !cached_intact(arena, cache, hash)) {
    *error = ms_message_format(arena, "store %S: cannot move the package into the cache", destination);
    return false;
  }
  ms_cache_protect(destination);
  return true;
}

/* ---- downloading ---- */

typedef struct Download {
  MsGitRemote *remote;
  MsArena *arena;
  MsSpan key, url, reference, temporary, cache;
  const MsLockEntry *locked;
  const char *protocols;
} Download;

static bool git_in(const Download *d, const char *const *args, size_t count, MsSpan *error) {
  MsSpan output = {0};
  return ms_git_run(&d->remote->git, d->temporary, d->protocols, args, count, &output, error);
}

static bool fetch_revision(Download *d, MsSpan *error) {
  const char *revision = d->locked != NULL ? c_text(d->arena, d->locked->revision) : c_text(d->arena, d->reference);
  const bool commit = d->locked != NULL || ms_package_is_hex(d->reference, 40);
  const char *refspec = c_text(d->arena, ms_message_format(d->arena, "refs/tags/%S:refs/tags/%S", d->reference,
                                                           d->reference));
  const char *const by_commit[] = {"fetch", "--quiet", "--depth", "1", "--", "origin", revision};
  const char *const by_tag[] = {"fetch", "--quiet", "--depth", "1", "--", "origin", refspec};
  MsSpan said = {0};
  if (git_in(d, commit ? by_commit : by_tag, 7, &said)) {
    return true;
  }
  const bool missing = !commit && ms_span_find(said, ms_span_of_text("couldn't find remote ref"), &(size_t){0});
  *error = missing ? ms_message_format(d->arena, "package %S: %S is not a tag of %S: %S", d->key, d->reference,
                                       d->url, said)
                   : ms_message_format(d->arena, "package %S: %S", d->key, said);
  return false;
}

/* The commit the checkout is at: the first 40-digit line git printed. */
static bool resolve_commit(Download *d, MsSpan *commit, MsSpan *error) {
  const bool head = d->locked != NULL || ms_package_is_hex(d->reference, 40);
  const char *name = head ? "FETCH_HEAD" : c_text(d->arena, ms_message_format(d->arena, "refs/tags/%S^{commit}",
                                                                              d->reference));
  const char *const args[] = {"rev-parse", "--verify", name};
  MsSpan output = {0};
  if (!ms_git_run(&d->remote->git, d->temporary, d->protocols, args, 3, &output,
                  error)) {
    return false;
  }
  size_t start = 0;
  for (size_t i = 0; i <= output.len; i++) {
    if (i == output.len || output.ptr[i] == '\n') {
      const MsSpan line = ms_span_of(output.ptr + start, i - start);
      if (ms_package_is_hex(line, 40)) {
        *commit = line;
        return true;
      }
      start = i + 1;
    }
  }
  *error = ms_span_of_text("git rev-parse printed no commit");
  return false;
}

static bool prepare(Download *d, MsSpan *error) {
  const char *const init[] = {"init", "--quiet"};
  const char *const add[] = {"remote", "add", "--", "origin", c_text(d->arena, d->url)};
  return git_in(d, init, 2, error) && git_in(d, add, 5, error) && fetch_revision(d, error);
}

static bool checkout(Download *d, MsSpan commit, MsSpan *error) {
  const char *const args[] = {"checkout", "--quiet", "--force", c_text(d->arena, commit), "--"};
  return git_in(d, args, 5, error) &&
         ms_package_reject_unportable(&d->remote->git, d->key, d->temporary, d->protocols, error);
}

/* Downloads into `d->temporary`, checks it and stores it in the cache. */
static bool download_into(Download *d, MsLockEntry *entry, MsSpan *error) {
  MsSpan commit = {0};
  MsSpan index = {0};
  if (!prepare(d, error) || !resolve_commit(d, &commit, error) || !checkout(d, commit, error)) {
    return false;
  }
  ms_path_remove_tree(ms_cli_joined(d->arena, d->temporary, ms_span_of_text(".git")));
  MsSpan problem = {0};
  if (!ms_lock_index_tree(d->arena, d->temporary, &index, &problem)) {
    *error = ms_message_format(d->arena, "package %S: %S", d->key, problem);
    return false;
  }
  const MsSpan hash = ms_lock_hash_index(d->arena, index);
  if (d->locked != NULL && !ms_span_equal(d->locked->sha256, hash)) {
    *error = ms_message_format(d->arena,
                               "package %S at %S no longer matches ms.lock (locked %S, got %S); the source changed, "
                               "so review it and run `ms install --update %S` if you trust it",
                               d->key, d->locked->revision, d->locked->sha256, hash, d->key);
    return false;
  }
  if (!ms_package_validate(d->arena, d->key, d->temporary, error) ||
      !store(d->arena, d->cache, hash, index, d->temporary, error)) {
    return false;
  }
  *entry = (MsLockEntry){.revision = commit, .sha256 = hash};
  return true;
}

static bool download(MsGitRemote *remote, MsArena *arena, Download *d, MsLockEntry *entry, MsSpan *error) {
  d->remote = remote;
  d->arena = arena;
  d->cache = ms_lock_cache_dir(arena);
  if (!ms_dir_make_all(d->cache)) {
    *error = ms_message_format(arena, "cannot create the cache directory %S; check that its parent is writable", d->cache);
    return false;
  }
  MsString temporary = ms_string_empty();
  if (!ms_dir_make_temp(d->cache, ms_span_of_text(".tmp-"), &temporary)) {
    *error = ms_message_format(arena, "create %S: cannot make a temporary directory", d->cache);
    return false;
  }
  d->temporary = ms_arena_copy(arena, ms_string_span(&temporary));
  ms_string_release(&temporary);
  const bool ok = download_into(d, entry, error);
  ms_path_remove_tree(d->temporary);
  return ok;
}

static bool remote_fetch(void *self, MsArena *arena, MsSpan url, MsSpan reference, const MsLockEntry *locked,
                         bool nested, MsFetched *out, MsSpan *error) {
  MsGitRemote *remote = self;
  const MsSpan cache = ms_lock_cache_dir(arena);
  MsLockEntry entry = {0};
  if (locked != NULL && cached_intact(arena, cache, locked->sha256)) {
    entry = *locked;
  } else {
    Download d = {.key = url, .url = url, .reference = reference, .locked = locked,
                  .protocols = protocols_for(url, nested)};
    if (!download(remote, arena, &d, &entry, error)) {
      return false;
    }
  }
  entry.spec = ms_message_format(arena, "%S#%S", url, reference);
  const MsSpan manifest_path = ms_cli_joined(arena, ms_cli_joined(arena, cache, entry.sha256), ms_span_of_text("ms.toml"));
  MsManifest *manifest = MS_ARENA_NEW(arena, MsManifest);
  MsProjectError problem = {0};
  if (!ms_manifest_read(arena, manifest_path, manifest, &problem)) {
    ms_manifest_free(manifest);
    *error = ms_message_format(arena, "package %S: %S", url, ms_project_error_text(arena, &problem));
    return false;
  }
  if (remote->manifest_len == remote->manifest_cap) {
    const size_t cap = remote->manifest_cap == 0 ? 8 : remote->manifest_cap * 2;
    remote->manifests = ms_realloc(remote->manifests, cap * sizeof *remote->manifests);
    remote->manifest_cap = cap;
  }
  remote->manifests[remote->manifest_len++] = manifest;
  *out = (MsFetched){.entry = entry, .manifest = manifest};
  return true;
}

bool ms_git_remote_open(MsGitRemote *remote, MsArena *arena, MsSpan *error) {
  *remote = (MsGitRemote){0};
  if (!ms_git_open(&remote->git, arena, error)) {
    return false;
  }
  remote->remote = (MsRemote){.self = remote, .tags = remote_tags, .fetch = remote_fetch};
  return true;
}

void ms_git_remote_close(MsGitRemote *remote) {
  for (size_t i = 0; i < remote->manifest_len; i++) {
    ms_manifest_free(remote->manifests[i]);
  }
  ms_free(remote->manifests);
  remote->manifests = NULL;
  remote->manifest_len = 0;
  remote->manifest_cap = 0;
  ms_git_close(&remote->git);
}
