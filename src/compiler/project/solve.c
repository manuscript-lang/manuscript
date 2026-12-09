/* compiler/project/solve.c: package specs, semver requirements, ms.lock, package cache, and dependency solver. */
#include "compiler/project/project_internal.h"

#include "base/chars.h"
#include "base/env.h"
#include "base/file.h"
#include "base/path.h"
#include "base/sha256.h"

enum { kMaxPackageBytes = 64 << 20, kMaxRounds = 64 };

/* ---- package specs ---- */

bool ms_package_is_hex(MsSpan text, size_t len) {
  if (text.len != len) return false;
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    if (!((b >= '0' && b <= '9') || (b >= 'a' && b <= 'f'))) return false;
  }
  return true;
}

bool ms_package_check_spec(MsArena *arena, MsSpan spec, MsSpan *why) {
  MsSpan url = {0}, tag = {0};
  if (!ms_project_split_byte(spec, '#', &url, &tag) || url.len == 0 || tag.len == 0 ||
      ms_project_has_control(spec, true)) {
    return ms_project_fail_spanf(arena, why,
                                 "invalid dependency %S; write \"<git url>#<tag or commit>\", for example "
                                 "\"https://github.com/acme/pg.git#v1.0.0\"",
                                 ms_project_quote(arena, spec));
  }
  if (!ms_span_starts_with_text(url, "https://") && !ms_span_starts_with_text(url, "file://")) {
    return ms_project_fail_spanf(arena, why,
                                 "dependency URL %S must start with https:// (or file:// for a local repository); other "
                                 "git transports are not supported",
                                 ms_project_quote(arena, url));
  }
  size_t unused = 0;
  bool bad = tag.ptr[0] == '-' || tag.ptr[0] == '/' || tag.ptr[tag.len - 1] == '/' ||
             ms_span_find(tag, ms_span_of_text(".."), &unused);
  for (size_t i = 0; !bad && i < tag.len; i++) bad = ms_span_has_byte(ms_span_of_text("~^:?*[\\"), tag.ptr[i]);
  return !bad || ms_project_fail_spanf(arena, why, "dependency tag %S is not a plain tag name or full commit",
                                       ms_project_quote(arena, tag));
}

/* ---- semver & requirements ---- */

static bool parse_uint(MsSpan part, uint64_t *out) {
  if (part.len == 0 || (part.len > 1 && part.ptr[0] == '0')) return false;
  uint64_t value = 0;
  for (size_t i = 0; i < part.len; i++) {
    if (!ms_ascii_is_digit(part.ptr[i])) return false;
    const uint64_t d = (uint64_t)(part.ptr[i] - '0');
    if (value > (UINT64_MAX - d) / 10) return false;
    value = value * 10 + d;
  }
  *out = value;
  return true;
}

static bool parse_pre(MsArena *arena, MsSpan text, const MsSpan **ids, size_t *count) {
  size_t n = 1;
  for (size_t i = 0; i < text.len; i++) n += text.ptr[i] == '.';
  MsSpan *pieces = MS_ARENA_NEW_ARRAY(arena, MsSpan, n);
  for (size_t i = 0, start = 0, at = 0; i <= text.len; i++) {
    if (i < text.len && text.ptr[i] != '.') continue;
    const MsSpan id = ms_span_of(text.ptr + start, i - start);
    bool digits = id.len > 0;
    for (size_t j = 0; j < id.len; j++) {
      if (!ms_ascii_is_alnum(id.ptr[j]) && id.ptr[j] != '-') return false;
      digits = digits && ms_ascii_is_digit(id.ptr[j]);
    }
    if (id.len == 0 || (digits && id.len > 1 && id.ptr[0] == '0')) return false;
    pieces[at++] = id;
    start = i + 1;
  }
  *ids = pieces;
  *count = n;
  return true;
}

static bool parse_ver_nums(MsSpan numbers, uint64_t val[3], uint8_t *parts, uint8_t min_parts) {
  uint8_t n = 0;
  for (size_t start = 0, i = 0; i <= numbers.len; i++) {
    if (i < numbers.len && numbers.ptr[i] != '.') continue;
    if (n == 3 || !parse_uint(ms_span_of(numbers.ptr + start, i - start), &val[n])) return false;
    n++;
    start = i + 1;
  }
  *parts = n;
  return n >= min_parts;
}

bool ms_version_parse(MsArena *arena, MsSpan text, MsVersion *out, MsSpan *why) {
  MsSpan numbers = text, pre = {0};
  const bool has_pre = ms_project_split_byte(text, '-', &numbers, &pre);
  uint64_t val[3] = {0};
  uint8_t parts = 0;
  MsVersion v = {0};
  if (!parse_ver_nums(numbers, val, &parts, 3) || (has_pre && !parse_pre(arena, pre, &v.pre, &v.npre))) {
    return ms_project_fail_spanf(arena, why,
                                 "%S is not a version; write three numbers such as 1.2.3 (a suffix such as -rc.1 is allowed)",
                                 ms_project_quote(arena, text));
  }
  v.major = val[0];
  v.minor = val[1];
  v.patch = val[2];
  *out = v;
  return true;
}

bool ms_version_of_tag(MsArena *arena, MsSpan tag, MsVersion *out) {
  MsSpan unused = {0};
  if (tag.len != 0 && tag.ptr[0] == 'v') tag = ms_span_of(tag.ptr + 1, tag.len - 1);
  return ms_version_parse(arena, tag, out, &unused);
}

MsBucket ms_version_bucket(const MsVersion *version) {
  if (version->major > 0) return (MsBucket){MS_BUCKET_MAJOR, version->major};
  return version->minor > 0 ? (MsBucket){MS_BUCKET_MINOR, version->minor} : (MsBucket){MS_BUCKET_PATCH, version->patch};
}

static int cmp_u64(uint64_t a, uint64_t b) { return a < b ? -1 : a > b; }

static int bucket_cmp(MsBucket a, MsBucket b) {
  return a.kind != b.kind ? (a.kind < b.kind ? -1 : 1) : cmp_u64(a.number, b.number);
}

int ms_version_compare(const MsVersion *a, const MsVersion *b) {
  const uint64_t av[3] = {a->major, a->minor, a->patch}, bv[3] = {b->major, b->minor, b->patch};
  for (int i = 0; i < 3; i++) {
    const int c = cmp_u64(av[i], bv[i]);
    if (c != 0) return c;
  }
  if (a->npre == 0 || b->npre == 0) return a->npre == b->npre ? 0 : (a->npre == 0 ? 1 : -1);
  for (size_t i = 0; i < a->npre && i < b->npre; i++) {
    uint64_t x = 0, y = 0;
    const bool xn = parse_uint(a->pre[i], &x), yn = parse_uint(b->pre[i], &y);
    const int order = (xn && yn) ? cmp_u64(x, y) : (xn != yn) ? (xn ? -1 : 1) : ms_span_compare(a->pre[i], b->pre[i]);
    if (order != 0) return order;
  }
  return cmp_u64(a->npre, b->npre);
}

static void append_ver_parts(MsStrBuild *out, const MsVersion *v, uint8_t parts) {
  const uint64_t nums[3] = {v->major, v->minor, v->patch};
  for (uint8_t i = 0; i < parts; i++) {
    if (i != 0) ms_strbuild_append_byte(out, '.');
    ms_strbuild_append_u64(out, nums[i]);
  }
  if (v->npre > 0) {
    ms_strbuild_append_byte(out, '-');
    for (size_t i = 0; i < v->npre; i++) {
      if (i != 0) ms_strbuild_append_byte(out, '.');
      ms_strbuild_append(out, v->pre[i]);
    }
  }
}

bool ms_requirement_parse(MsArena *arena, MsSpan text, MsRequirement *out, MsSpan *why) {
  static const MsRequirementOp OPS[3] = {MS_REQ_CARET, MS_REQ_TILDE, MS_REQ_EXACT};
  MsRequirement req = {.op = MS_REQ_CARET};
  MsSpan rest = text;
  size_t op_at = 0;
  if (text.len != 0 && ms_span_find_byte(ms_span_of_text("^~="), text.ptr[0], &op_at)) {
    req.op = OPS[op_at];
    rest = ms_span_of(text.ptr + 1, text.len - 1);
  }
  MsSpan numbers = rest, pre = {0};
  const char *err = NULL;
  uint64_t val[3] = {0};
  if (ms_project_split_byte(rest, '-', &numbers, &pre) && !parse_pre(arena, pre, &req.ver.pre, &req.ver.npre)) {
    err = "the suffix after - is not a pre-release name";
  } else if (!parse_ver_nums(numbers, val, &req.parts, 1)) {
    err = "write one to three numbers such as 1, 1.2 or 1.2.3, with an optional ^, ~ or =";
  } else if (req.ver.npre != 0 && req.parts < 3) {
    err = "a pre-release needs all three numbers";
  } else if (val[0] == 0 && req.parts < 2) {
    err = "0 alone covers incompatible releases; write 0.4 or 0.4.1";
  } else if (val[0] == 0 && req.parts >= 2 && val[1] == 0 && req.parts < 3) {
    err = "0.0 alone covers incompatible releases; write 0.0.3";
  }
  if (err != NULL) return ms_project_fail_spanf(arena, why, "%S is not a version requirement: %s", ms_project_quote(arena, text), err);
  req.ver.major = val[0];
  req.ver.minor = val[1];
  req.ver.patch = val[2];
  *out = req;
  return true;
}

bool ms_requirement_matches(const MsRequirement *requirement, const MsVersion *version) {
  if ((version->npre != 0 && requirement->ver.npre == 0) ||
      bucket_cmp(ms_version_bucket(version), ms_version_bucket(&requirement->ver)) != 0) {
    return false;
  }
  const int order = ms_version_compare(version, &requirement->ver);
  if (order < 0) return false;
  if (requirement->op == MS_REQ_EXACT) {
    return requirement->parts == 3 ? order == 0 : requirement->parts < 2 || version->minor == requirement->ver.minor;
  }
  if (requirement->op == MS_REQ_TILDE) return requirement->parts < 2 || version->minor == requirement->ver.minor;
  return requirement->ver.major != 0 || !(requirement->parts >= 2 && requirement->ver.minor == 0) || order == 0;
}

/* ---- lock file & package cache ---- */

MsSpan ms_lock_repo_key(MsArena *arena, MsSpan url) {
  size_t at = 0;
  bool local = false;
  MsSpan rest = url;
  if (ms_span_find(url, ms_span_of_text("://"), &at)) {
    local = ms_span_is_text(ms_span_of(url.ptr, at), "file");
    rest = ms_span_of(url.ptr + at + 3, url.len - at - 3);
  } else if (ms_span_starts_with_text(url, "git@") && ms_span_find_byte(url, ':', &at)) {
    rest = ms_span_of(url.ptr + at + 1, url.len - at - 1);
  }
  while (rest.len > 0 && rest.ptr[rest.len - 1] == '/') rest.len--;
  if (ms_span_ends_with_text(rest, ".git")) rest.len -= 4;
  if (local) {
    while (rest.len > 0 && rest.ptr[0] == '/') rest = ms_span_of(rest.ptr + 1, rest.len - 1);
    return ms_message_format(arena, "file/%S", rest);
  }
  MsSpan host = {0}, tail = {0};
  if (!ms_project_split_byte(rest, '/', &host, &tail)) return ms_message_lowered(arena, rest);
  return ms_message_format(arena, "%S/%S", ms_message_lowered(arena, host), tail);
}

MsSpan ms_lock_copy_id(MsArena *arena, MsSpan url, MsSpan reference) {
  return ms_message_format(arena, "%S@%S", ms_lock_repo_key(arena, url), reference);
}

bool ms_lock_entry_in_bucket(MsArena *arena, const MsLockEntry *e, MsSpan prefix, MsBucket bucket, bool by_spec,
                             MsSpan *ref_out, MsVersion *ver_out) {
  MsSpan url = {0}, ref = {0};
  if (!ms_project_split_byte(e->spec, '#', &url, &ref)) return false;
  const MsSpan id = by_spec ? ms_lock_copy_id(arena, url, ref) : e->id;
  MsVersion v = {0};
  if (!ms_span_starts_with(id, prefix) || !ms_version_of_tag(arena, ref, &v) ||
      bucket_cmp(ms_version_bucket(&v), bucket) != 0) {
    return false;
  }
  if (ref_out != NULL) *ref_out = ref;
  if (ver_out != NULL) *ver_out = v;
  return true;
}

static bool next_word(MsSpan *rest, MsSpan *word) {
  size_t start = 0;
  while (start < rest->len && rest->ptr[start] <= ' ') start++;
  if (start == rest->len) return false;
  size_t end = start;
  while (end < rest->len && rest->ptr[end] > ' ') end++;
  *word = ms_span_of(rest->ptr + start, end - start);
  *rest = ms_span_of(rest->ptr + end, rest->len - end);
  return true;
}

static bool read_lock_lines(MsArena *arena, MsSpan text, MsLockList *out, MsSpan *error) {
  for (size_t number = 0, start = 0; start <= text.len;) {
    size_t rel = 0;
    const size_t end = ms_span_find_byte(ms_span_of(text.ptr + start, text.len - start), '\n', &rel) ? start + rel : text.len;
    number++;
    const MsSpan line = ms_span_trim(ms_span_of(text.ptr + start, end - start));
    start = end + 1;
    if (line.len == 0 || line.ptr[0] == '#') continue;
    MsSpan left = {0}, right = {0}, spec = {0}, rev = {0}, hash = {0}, extra = {0};
    const MsSpan key = ms_project_split_byte(line, '=', &left, &right) ? ms_project_unquote(ms_span_trim(left)) : (MsSpan){0};
    MsSpan value = ms_project_unquote(ms_span_trim(right));
    if (key.len == 0 || ms_project_has_control(key, true) || !next_word(&value, &spec) || !next_word(&value, &rev) ||
        !next_word(&value, &hash) || next_word(&value, &extra) || !ms_span_starts_with_text(hash, "sha256:")) {
      return ms_project_fail_spanf(arena, error,
                                   "ms.lock line %z is not `\"@name\" = \"url#tag revision sha256:hash\"`; delete "
                                   "ms.lock and run ms install to pin again",
                                   number);
    }
    hash = ms_span_of(hash.ptr + 7, hash.len - 7);
    if (!ms_package_is_hex(rev, 40) || !ms_package_is_hex(hash, 64)) {
      return ms_project_fail_spanf(arena, error,
                                   "ms.lock line %z must hold a 40-digit commit and a 64-digit sha256, both lowercase "
                                   "hexadecimal; delete ms.lock and run ms install to pin again",
                                   number);
    }
    MsSpan why = {0}, url = {0}, ref = {0};
    if (!ms_package_check_spec(arena, spec, &why)) return ms_project_fail_spanf(arena, error, "ms.lock line %z: %S", number, why);
    if (!ms_project_split_byte(spec, '#', &url, &ref)) continue;
    const MsSpan id = ms_lock_copy_id(arena, url, ref);
    if (!ms_span_equal(id, key)) {
      return ms_project_fail_spanf(arena, error,
                                   "ms.lock line %z is keyed %S, but its source is %S; delete ms.lock and run ms "
                                   "install to pin again",
                                   number, key, spec);
    }
    if (ms_project_find_key(out->ptr, out->len, sizeof(MsLockEntry), id) != NULL) {
      return ms_project_fail_spanf(arena, error,
                                   "ms.lock line %z repeats %S; a merge may have kept both sides, so delete ms.lock "
                                   "and run ms install to pin again",
                                   number, id);
    }
    ms_lock_list_push(out, (MsLockEntry){.id = ms_arena_copy(arena, key), .spec = ms_arena_copy(arena, spec),
                                         .revision = ms_arena_copy(arena, rev), .sha256 = ms_arena_copy(arena, hash)});
  }
  return true;
}

bool ms_lock_read(MsArena *arena, MsSpan root, MsLockList *out, MsSpan *error) {
  _Static_assert(offsetof(MsLockEntry, id) == 0, "MsLockEntry.id must be at offset 0");
  const MsSpan name = ms_project_join(arena, root, ms_span_of_text("ms.lock"));
  if (ms_path_kind(name) == MS_PATH_MISSING) return true;
  MsSpan text = {0};
  if (!ms_project_read_file(arena, name, &text, NULL, 0)) {
    return ms_project_fail_spanf(arena, error, "open %S: cannot read it", name);
  }
  if (!read_lock_lines(arena, ms_project_strip_bom(text, NULL), out, error)) return false;
  ms_project_sort_spans(out->ptr, out->len, sizeof(MsLockEntry));
  return true;
}

MsSpan ms_lock_text(MsArena *arena, const MsLockEntry *entries, size_t count) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "# Written by `ms install`. Commit it: it pins each package to a commit and a "
                                 "content hash.\n");
  for (size_t i = 0; i < count; i++) {
    ms_strbuild_printf(&text, "\"%.*s\" = \"%.*s %.*s sha256:%.*s\"\n", (int)entries[i].id.len,
                       (const char *)entries[i].id.ptr, (int)entries[i].spec.len, (const char *)entries[i].spec.ptr,
                       (int)entries[i].revision.len, (const char *)entries[i].revision.ptr,
                       (int)entries[i].sha256.len, (const char *)entries[i].sha256.ptr);
  }
  return ms_message_take_builder(arena, &text);
}

static bool env_span(MsArena *arena, const char *name, MsSpan *out) {
  MsString val = ms_string_empty();
  const bool ok = ms_env_get(name, &val) && !ms_string_is_empty(&val);
  if (ok) *out = ms_arena_copy(arena, ms_string_span(&val));
  ms_string_release(&val);
  return ok;
}

MsSpan ms_lock_cache_dir(MsArena *arena) {
  MsSpan base = {0};
  if (env_span(arena, "MS_PACKAGE_CACHE", &base)) return base;
#ifdef _WIN32
  if (env_span(arena, "LOCALAPPDATA", &base)) goto done;
#endif
  if (env_span(arena, "XDG_CACHE_HOME", &base)) goto done;
  if (env_span(arena, "HOME", &base)) {
    base = ms_project_join(arena, base, ms_span_of_text(".cache"));
    goto done;
  }
  MsString tmp = ms_temp_dir();
  base = ms_arena_copy(arena, ms_string_span(&tmp));
  ms_string_release(&tmp);
done:
  return ms_project_join(arena, ms_project_join(arena, base, ms_span_of_text("ms")), ms_span_of_text("packages"));
}

MsSpan ms_lock_index_path(MsArena *arena, MsSpan cache, MsSpan hash) {
  return ms_message_format(arena, "%S.index", ms_project_join(arena, cache, hash));
}

static bool collect_dir(MsArena *arena, MsSpanList *files, MsSpan directory, MsSpan prefix, MsSpan *error) {
  MsDirEntryList entries = {0};
  if (!ms_project_dir_list(directory, &entries, NULL, NULL)) {
    return ms_project_fail_spanf(arena, error, "read directory %S: cannot list it", directory);
  }
  bool ok = true;
  for (size_t i = 0; ok && i < entries.len; i++) {
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    if (prefix.len == 0 && ms_span_is_text(name, ".git")) continue;
    const MsSpan relative = ms_message_format(arena, "%S%S", prefix, name);
    if (entries.ptr[i].kind == MS_PATH_SYMLINK) {
      ok = ms_project_fail_spanf(arena, error,
                                 "package contains the symbolic link %S; a package holds regular files only", relative);
    } else if (entries.ptr[i].kind == MS_PATH_DIRECTORY) {
      ok = collect_dir(arena, files, ms_project_join(arena, directory, name),
                       ms_message_format(arena, "%S/", relative), error);
    } else {
      ms_span_list_push(files, relative);
    }
  }
  ms_dir_entries_free(&entries);
  return ok;
}

bool ms_lock_index_tree(MsArena *arena, MsSpan directory, MsSpan *index, MsSpan *error) {
  MsSpanList files = {0};
  if (!collect_dir(arena, &files, directory, (MsSpan){0}, error)) {
    ms_span_list_free(&files);
    return false;
  }
  ms_project_sort_spans(files.ptr, files.len, sizeof(MsSpan));
  MsStrBuild text = ms_strbuild_new();
  size_t total = 0;
  bool ok = true;
  for (size_t i = 0; ok && i < files.len; i++) {
    MsBytes bytes = {0};
    if (!ms_file_read(ms_project_join(arena, directory, files.ptr[i]), &bytes)) {
      ok = ms_project_fail_spanf(arena, error, "read %S: cannot read it", files.ptr[i]);
    } else {
      total += bytes.len;
      uint8_t digest[MS_SHA256_HEX_LEN];
      ms_sha256_hex(ms_bytes_span(&bytes), digest);
      ms_strbuild_append(&text, files.ptr[i]);
      ms_strbuild_append_byte(&text, 0);
      ms_strbuild_append(&text, ms_span_of(digest, sizeof(digest)));
      ms_strbuild_append_byte(&text, '\n');
      ms_bytes_free(&bytes);
      if (total > kMaxPackageBytes) {
        ok = ms_project_fail_spanf(arena, error, "package is larger than %u MiB; a package holds source only",
                                   (unsigned)(kMaxPackageBytes >> 20));
      }
    }
  }
  ms_span_list_free(&files);
  if (ok) *index = ms_message_take_builder(arena, &text);
  else ms_strbuild_free(&text);
  return ok;
}

MsSpan ms_lock_hash_index(MsArena *arena, MsSpan index) {
  uint8_t digest[MS_SHA256_HEX_LEN];
  ms_sha256_hex(index, digest);
  return ms_arena_copy(arena, ms_span_of(digest, sizeof(digest)));
}

/* ---- dependency solver ---- */

typedef struct Ask { MsSpan asker, alias, repo; const MsDependency *dep; bool nested; } Ask;
typedef struct Group { MsSpan repo; bool has_bucket; MsBucket bucket; } Group;
typedef struct Choice { Group group; MsSpan url, reference; } Choice;
typedef struct Download { MsSpan url, reference; MsFetched fetched; } Download;
typedef struct VersionTag { MsVersion version; MsSpan tag; } VersionTag;
typedef struct TagSet { MsSpan repo; VersionTag *tags; size_t count; } TagSet;

MS_LIST_DEFINE(AskList, ask_list, Ask)
MS_LIST_DEFINE(ChoiceList, choice_list, Choice)
MS_LIST_DEFINE(DownloadList, download_list, Download)
MS_LIST_DEFINE(TagSetList, tag_set_list, TagSet)

typedef struct Solver {
  MsArena *arena;
  const MsResolveRequest *request;
  AskList asks;
  ChoiceList chosen;
  DownloadList downloads;
  TagSetList tags;
  MsSpan *error;
} Solver;

static bool group_equal(const Group *a, const Group *b) {
  return ms_span_equal(a->repo, b->repo) && a->has_bucket == b->has_bucket &&
         (!a->has_bucket || bucket_cmp(a->bucket, b->bucket) == 0);
}

static const Download *find_download(const Solver *s, MsSpan url, MsSpan reference) {
  for (size_t i = 0; i < s->downloads.len; i++) {
    const Download *d = &s->downloads.ptr[i];
    if (ms_span_equal(d->url, url) && ms_span_equal(d->reference, reference)) return d;
  }
  return NULL;
}

MsSpan ms_dependency_describe(MsArena *arena, const MsDependency *dependency) {
  if (dependency->kind != MS_SOURCE_VERSION) return dependency->reference;
  const MsRequirement *r = &dependency->requirement;
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, r->op == MS_REQ_CARET ? "^" : r->op == MS_REQ_TILDE ? "~" : "=");
  append_ver_parts(&text, &r->ver, r->parts);
  return ms_message_take_builder(arena, &text);
}

static MsSpan version_text(MsArena *arena, const MsVersion *version) {
  MsStrBuild text = ms_strbuild_new();
  append_ver_parts(&text, version, 3);
  return ms_message_take_builder(arena, &text);
}

bool ms_package_check_version(MsArena *arena, MsSpan url, MsSpan reference, const MsManifest *manifest, MsSpan *error) {
  MsVersion tagged = {0};
  if (!ms_version_of_tag(arena, reference, &tagged) || !manifest->has_version ||
      ms_version_compare(&tagged, &manifest->version) == 0) {
    return true;
  }
  const MsSpan hint = tagged.patch > 0 ? ms_message_format(arena, "%z.%z.%z", (size_t)tagged.major, (size_t)tagged.minor, (size_t)(tagged.patch - 1))
                    : tagged.minor > 0 ? ms_message_format(arena, "%z.%z", (size_t)tagged.major, (size_t)(tagged.minor - 1))
                                       : ms_message_format(arena, "%z", (size_t)(tagged.major > 0 ? tagged.major - 1 : 0));
  return ms_project_fail_spanf(arena, error,
                               "package tag %S of %S holds ms.toml version %S, not %S; ask the author to fix the tag, or "
                               "require an earlier version such as =%S",
                               reference, url, version_text(arena, &manifest->version), version_text(arena, &tagged), hint);
}

static int64_t compare_version_tags(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const VersionTag *x = (const VersionTag *)(const void *)a, *y = (const VersionTag *)(const void *)b;
  const int by_version = ms_version_compare(&x->version, &y->version);
  return by_version != 0 ? by_version : ms_span_compare(x->tag, y->tag);
}

static const TagSet *tags_of(Solver *s, MsSpan url) {
  const MsSpan repo = ms_lock_repo_key(s->arena, url);
  const TagSet *cached = ms_project_find_key(s->tags.ptr, s->tags.len, sizeof(TagSet), repo);
  if (cached != NULL) return cached;
  MsSpan *names = NULL;
  size_t n = 0;
  if (!s->request->remote->tags(s->request->remote->self, s->arena, url, &names, &n, s->error)) return NULL;
  TagSet set = {.repo = repo, .tags = MS_ARENA_NEW_ARRAY(s->arena, VersionTag, n + 1)};
  for (size_t i = 0; i < n; i++) {
    VersionTag entry = {.tag = names[i]};
    if (!ms_version_of_tag(s->arena, names[i], &entry.version)) continue;
    for (size_t j = 0; j < set.count; j++) {
      if (ms_version_compare(&set.tags[j].version, &entry.version) == 0) {
        (void)ms_project_fail_spanf(s->arena, s->error,
                                    "%S has both %S and %S for version %S; delete one of the tags",
                                    url, set.tags[j].tag, names[i], version_text(s->arena, &entry.version));
        return NULL;
      }
    }
    set.tags[set.count++] = entry;
  }
  ms_sort((uint8_t *)set.tags, set.count, sizeof(VersionTag), compare_version_tags, NULL);
  tag_set_list_push(&s->tags, set);
  return &s->tags.ptr[s->tags.len - 1];
}

static const MsLockEntry *locked_for(const Solver *s, MsSpan url, MsSpan reference) {
  const MsSpan spec = ms_message_format(s->arena, "%S#%S", url, reference);
  for (size_t i = 0; i < s->request->nold; i++) {
    if (ms_span_equal(s->request->old[i].spec, spec)) return &s->request->old[i];
  }
  return NULL;
}

static const Download *ensure_download(Solver *s, MsSpan url, MsSpan reference, const MsLockEntry *locked, bool nested) {
  const Download *hit = find_download(s, url, reference);
  if (hit != NULL) return hit;
  Download entry = {.url = url, .reference = reference};
  if (!s->request->remote->fetch(s->request->remote->self, s->arena, url, reference, locked, nested, &entry.fetched,
                                 s->error) ||
      !ms_package_check_version(s->arena, url, reference, entry.fetched.manifest, s->error)) {
    return NULL;
  }
  download_list_push(&s->downloads, entry);
  return &s->downloads.ptr[s->downloads.len - 1];
}

static bool pick_pin(Solver *s, MsSpan repo, const Ask *const *pins, size_t npins, Choice *out) {
  const Ask *by = NULL;
  MsSpan commit = {0};
  for (size_t i = 0; i < npins; i++) {
    const Ask *ask = pins[i];
    const MsSpan reference = ask->dep->reference;
    const MsLockEntry *locked = ms_project_span_in(s->request->update, s->request->nupdate, ask->alias)
                                    ? NULL : locked_for(s, ask->dep->url, reference);
    const Download *dl = ensure_download(s, ask->dep->url, reference, locked, ask->nested);
    if (dl == NULL) return false;
    const MsSpan found = dl->fetched.entry.revision;
    if (by == NULL) {
      *out = (Choice){.group = {.repo = repo}, .url = ask->dep->url, .reference = reference};
      by = ask;
      commit = found;
      continue;
    }
    if (!ms_span_equal(commit, found)) {
      return ms_project_fail_spanf(s->arena, s->error,
                                   "%S is pinned to %S by %S and to %S by %S, which are different commits; pin one",
                                   repo, ms_dependency_describe(s->arena, by->dep), by->asker,
                                   ms_dependency_describe(s->arena, ask->dep), ask->asker);
    }
    const bool a = ms_package_is_hex(out->reference, 40), b = ms_package_is_hex(reference, 40);
    if (a != b ? a : ms_span_compare(reference, out->reference) > 0) {
      *out = (Choice){.group = {.repo = repo}, .url = ask->dep->url, .reference = reference};
      by = ask;
    }
  }
  return true;
}

static bool all_satisfy(const Ask *const *members, size_t n, const MsVersion *v) {
  for (size_t i = 0; i < n; i++) {
    if (!ms_requirement_matches(&members[i]->dep->requirement, v)) return false;
  }
  return true;
}

static bool pick_bucket(Solver *s, MsSpan repo, MsBucket bucket, const Ask *const *wants, size_t nwants, ChoiceList *next) {
  const Ask **members = MS_ARENA_NEW_ARRAY(s->arena, const Ask *, nwants);
  size_t n = 0;
  bool updating = false;
  for (size_t i = 0; i < nwants; i++) {
    if (bucket_cmp(ms_version_bucket(&wants[i]->dep->requirement.ver), bucket) == 0) {
      members[n++] = wants[i];
      updating = updating || ms_project_span_in(s->request->update, s->request->nupdate, wants[i]->alias);
    }
  }
  const MsSpan url = wants[0]->dep->url, prefix = ms_message_format(s->arena, "%S@", repo);
  MsSpan reference = {0};
  bool hit = false;
  for (size_t i = 0; !updating && i < s->request->nold; i++) {
    MsVersion ver = {0};
    if (ms_lock_entry_in_bucket(s->arena, &s->request->old[i], prefix, bucket, true, &reference, &ver) &&
        all_satisfy(members, n, &ver)) {
      hit = true;
      break;
    }
  }
  if (!hit) {
    const TagSet *listed = tags_of(s, url);
    if (listed == NULL) return false;
    for (size_t i = listed->count; i > 0; i--) {
      const VersionTag *entry = &listed->tags[i - 1];
      if (bucket_cmp(ms_version_bucket(&entry->version), bucket) == 0 && all_satisfy(members, n, &entry->version)) {
        reference = entry->tag;
        hit = true;
        break;
      }
    }
    if (!hit) {
      MsSpan *asked = MS_ARENA_NEW_ARRAY(s->arena, MsSpan, n + 1);
      bool by_one = false;
      for (size_t i = 0; i < n; i++) {
        asked[i] = ms_message_format(s->arena, "%S asks %S", members[i]->asker,
                                     ms_dependency_describe(s->arena, members[i]->dep));
        for (size_t j = 0; j < listed->count; j++) {
          const VersionTag *e = &listed->tags[j];
          by_one = by_one || (bucket_cmp(ms_version_bucket(&e->version), bucket) == 0 &&
                              ms_requirement_matches(&members[i]->dep->requirement, &e->version));
        }
      }
      MsSpan *avail = MS_ARENA_NEW_ARRAY(s->arena, MsSpan, listed->count + 1);
      for (size_t i = 0; i < listed->count; i++) avail[i] = version_text(s->arena, &listed->tags[i].version);
      const MsSpan asked_text = ms_project_join_spans(s->arena, asked, n, " and ", false);
      const MsSpan joined = ms_project_join_spans(s->arena, avail, listed->count, ", ", false);
      if (n > 1 && by_one) {
        return ms_project_fail_spanf(s->arena, s->error, "%S: %S; no tag satisfies all of them (tags: %S)",
                                     repo, asked_text, joined);
      }
      return ms_project_fail_spanf(s->arena, s->error, "no tag of %S satisfies %S (tags: %S)", repo, asked_text,
                                   listed->count == 0 ? ms_span_of_text("none") : joined);
    }
  }
  choice_list_push(next, (Choice){.group = {.repo = repo, .has_bucket = true, .bucket = bucket},
                                  .url = url, .reference = reference});
  return true;
}

static bool pick_repo(Solver *s, MsSpan repo, const Ask *const *list, size_t nlist, ChoiceList *next) {
  for (size_t i = 0; i < nlist; i++) {
    if (list[i]->nested && !ms_span_starts_with_text(list[i]->dep->url, "https://")) {
      return ms_project_fail_spanf(s->arena, s->error,
                                   "%S depends on %S = %S; a package's own dependencies must use "
                                   "https:// URLs, because file:// reads the machine running ms install",
                                   list[i]->asker, list[i]->alias, list[i]->dep->url);
    }
  }
  const Ask **pins = MS_ARENA_NEW_ARRAY(s->arena, const Ask *, nlist);
  const Ask **wants = MS_ARENA_NEW_ARRAY(s->arena, const Ask *, nlist);
  size_t npins = 0, nwants = 0;
  for (size_t i = 0; i < nlist; i++) (list[i]->dep->kind == MS_SOURCE_VERSION ? wants : pins)[list[i]->dep->kind == MS_SOURCE_VERSION ? nwants++ : npins++] = list[i];
  if (npins > 0 && nwants > 0) {
    return ms_project_fail_spanf(s->arena, s->error,
                                 "%S is needed at %S by %S and at %S by %S; use one kind of dependency for "
                                 "a repository, either pinned with tag or sha or by version",
                                 repo, ms_dependency_describe(s->arena, pins[0]->dep), pins[0]->asker,
                                 ms_dependency_describe(s->arena, wants[0]->dep), wants[0]->asker);
  }
  if (npins > 0) {
    Choice pinned = {0};
    if (!pick_pin(s, repo, pins, npins, &pinned)) return false;
    choice_list_push(next, pinned);
    return true;
  }
  MsBucket seen[64];
  size_t count = 0;
  for (size_t i = 0; i < nwants; i++) {
    const MsBucket b = ms_version_bucket(&wants[i]->dep->requirement.ver);
    size_t j = 0;
    while (j < count && bucket_cmp(seen[j], b) != 0) j++;
    if (j == count && count < 64) seen[count++] = b;
  }
  for (size_t i = 1; i < count; i++) {
    for (size_t j = i; j > 0 && bucket_cmp(seen[j], seen[j - 1]) < 0; j--) {
      const MsBucket swap = seen[j];
      seen[j] = seen[j - 1];
      seen[j - 1] = swap;
    }
  }
  for (size_t i = 0; i < count; i++) {
    if (!pick_bucket(s, repo, seen[i], wants, nwants, next)) return false;
  }
  return true;
}

static int64_t compare_asks(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const Ask *x = (const Ask *)(const void *)a, *y = (const Ask *)(const void *)b;
  const int by_asker = ms_span_compare(x->asker, y->asker);
  return by_asker != 0 ? by_asker : ms_span_compare(x->alias, y->alias);
}

static int64_t compare_ask_by_repo(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const Ask *x = *(const Ask *const *)(const void *)a, *y = *(const Ask *const *)(const void *)b;
  const int r = ms_span_compare(x->repo, y->repo);
  return r != 0 ? r : compare_asks(NULL, (const uint8_t *)x, (const uint8_t *)y);
}

static void add_asks(Solver *s, MsSpan asker, const MsManifest *manifest, bool nested) {
  for (size_t i = 0; i < manifest->dependencies.len; i++) {
    const MsDependency *dep = &manifest->dependencies.ptr[i];
    ask_list_push(&s->asks, (Ask){.asker = asker, .alias = dep->name, .dep = dep,
                                  .repo = ms_lock_repo_key(s->arena, dep->url), .nested = nested});
  }
}

static bool solver_choose(Solver *s, ChoiceList *next) {
  const Ask **by_repo = MS_ARENA_NEW_ARRAY(s->arena, const Ask *, s->asks.len + 1);
  for (size_t i = 0; i < s->asks.len; i++) by_repo[i] = &s->asks.ptr[i];
  ms_sort((uint8_t *)by_repo, s->asks.len, sizeof(const Ask *), compare_ask_by_repo, NULL);
  for (size_t start = 0, end; start < s->asks.len; start = end) {
    const MsSpan repo = by_repo[start]->repo;
    for (end = start + 1; end < s->asks.len && ms_span_equal(by_repo[end]->repo, repo); end++) {}
    if (!pick_repo(s, repo, by_repo + start, end - start, next)) return false;
  }
  for (size_t i = 0; i < next->len; i++) {
    const Choice *c = &next->ptr[i];
    bool nested = false;
    for (size_t j = 0; j < s->asks.len && !nested; j++) {
      nested = s->asks.ptr[j].nested && ms_span_equal(s->asks.ptr[j].repo, c->group.repo);
    }
    if (ensure_download(s, c->url, c->reference, locked_for(s, c->url, c->reference), nested) == NULL) return false;
  }
  return true;
}

static bool finish(Solver *s, MsResolved *out) {
  _Static_assert(offsetof(MsCopy, id) == 0 && offsetof(MsRootName, alias) == 0 && offsetof(MsRoot, name) == 0,
                 "key must be at offset 0");
  out->copies = MS_ARENA_NEW_ARRAY(s->arena, MsCopy, s->chosen.len + 1);
  for (size_t i = 0; i < s->chosen.len; i++) {
    const Choice *c = &s->chosen.ptr[i];
    const Download *dl = find_download(s, c->url, c->reference);
    if (dl == NULL) continue;
    MsCopy copy = {.id = ms_lock_copy_id(s->arena, c->url, c->reference), .url = c->url, .reference = c->reference,
                   .entry = dl->fetched.entry, .manifest = dl->fetched.manifest};
    copy.entry.id = copy.id;
    copy.entry.spec = ms_message_format(s->arena, "%S#%S", c->url, c->reference);
    const MsCopy *hit = ms_project_find_key(out->copies, out->ncopies, sizeof(MsCopy), copy.id);
    out->copies[hit != NULL ? (size_t)(hit - out->copies) : out->ncopies++] = copy;
  }
  ms_project_sort_spans(out->copies, out->ncopies, sizeof(MsCopy));
  out->roots = MS_ARENA_NEW_ARRAY(s->arena, MsRootName, s->asks.len + 1);
  for (size_t i = 0; i < s->asks.len; i++) {
    const Ask *ask = &s->asks.ptr[i];
    if (ms_project_find_key(s->request->roots, s->request->nroots, sizeof(MsRoot), ask->asker) == NULL) continue;
    const Group g = {.repo = ask->repo, .has_bucket = ask->dep->kind == MS_SOURCE_VERSION,
                     .bucket = ask->dep->kind == MS_SOURCE_VERSION ? ms_version_bucket(&ask->dep->requirement.ver) : (MsBucket){0}};
    const Choice *choice = NULL;
    for (size_t k = 0; k < s->chosen.len && choice == NULL; k++) {
      if (group_equal(&s->chosen.ptr[k].group, &g)) choice = &s->chosen.ptr[k];
    }
    if (choice == NULL) return ms_project_fail_spanf(s->arena, s->error, "%S was not resolved", ask->alias);
    const MsRootName name = {.alias = ask->alias, .id = ms_lock_copy_id(s->arena, choice->url, choice->reference)};
    const MsRootName *hit = ms_project_find_key(out->roots, out->nroots, sizeof(MsRootName), name.alias);
    out->roots[hit != NULL ? (size_t)(hit - out->roots) : out->nroots++] = name;
  }
  ms_project_sort_spans(out->roots, out->nroots, sizeof(MsRootName));
  return true;
}

bool ms_resolve(MsArena *arena, const MsResolveRequest *request, MsResolved *out, MsSpan *error) {
  _Static_assert(offsetof(TagSet, repo) == 0, "TagSet.repo must be at offset 0");
  Solver solver = {.arena = arena, .request = request, .error = error};
  *out = (MsResolved){0};
  bool ok = false;
  for (size_t round = 0; round < kMaxRounds; round++) {
    ask_list_free(&solver.asks);
    for (size_t i = 0; i < request->nroots; i++) {
      add_asks(&solver, request->roots[i].name, request->roots[i].manifest, false);
    }
    for (size_t i = 0; i < solver.chosen.len; i++) {
      const Choice *c = &solver.chosen.ptr[i];
      bool seen = false;
      for (size_t j = 0; j < i && !seen; j++) {
        seen = ms_span_equal(solver.chosen.ptr[j].url, c->url) && ms_span_equal(solver.chosen.ptr[j].reference, c->reference);
      }
      const Download *dl = seen ? NULL : find_download(&solver, c->url, c->reference);
      if (dl != NULL) add_asks(&solver, ms_lock_copy_id(arena, c->url, c->reference), dl->fetched.manifest, true);
    }
    ms_sort((uint8_t *)solver.asks.ptr, solver.asks.len, sizeof(Ask), compare_asks, NULL);
    ChoiceList next = {0};
    if (!solver_choose(&solver, &next)) {
      choice_list_free(&next);
      goto done;
    }
    bool eq = next.len == solver.chosen.len;
    for (size_t i = 0; eq && i < next.len; i++) {
      eq = group_equal(&next.ptr[i].group, &solver.chosen.ptr[i].group) &&
           ms_span_equal(next.ptr[i].url, solver.chosen.ptr[i].url) &&
           ms_span_equal(next.ptr[i].reference, solver.chosen.ptr[i].reference);
    }
    if (eq) {
      choice_list_free(&next);
      for (size_t i = 0; i < request->nupdate; i++) {
        bool matched = false;
        for (size_t j = 0; j < solver.asks.len && !matched; j++) {
          matched = ms_span_equal(solver.asks.ptr[j].alias, request->update[i]);
        }
        if (!matched) {
          ok = ms_project_fail_spanf(arena, error, "--update %S: no such dependency", request->update[i]);
          goto done;
        }
      }
      ok = finish(&solver, out);
      goto done;
    }
    choice_list_free(&solver.chosen);
    solver.chosen = next;
  }
  ok = ms_project_fail_spanf(arena, error,
                             "dependencies do not settle after %u rounds; the picks for %S keep "
                             "changing, so pin one version with tag or sha",
                             (unsigned)kMaxRounds,
                             solver.chosen.len > 0 ? solver.chosen.ptr[0].group.repo : ms_span_of_text("a repository"));
done:
  ask_list_free(&solver.asks);
  choice_list_free(&solver.chosen);
  download_list_free(&solver.downloads);
  tag_set_list_free(&solver.tags);
  return ok;
}

bool ms_edit_default_name(MsArena *arena, MsSpan url, MsSpan *name) {
  size_t end = url.len;
  while (end > 0 && url.ptr[end - 1] == '/') end--;
  size_t start = end;
  while (start > 0 && url.ptr[start - 1] != '/' && url.ptr[start - 1] != ':') start--;
  MsSpan base = ms_span_of(url.ptr + start, end - start);
  if (ms_span_ends_with_text(base, ".git")) base.len -= 4;
  if (ms_span_starts_with_text(base, "ms-")) base = ms_span_of(base.ptr + 3, base.len - 3);
  MsStrBuild alias = ms_strbuild_new();
  ms_strbuild_append_byte(&alias, '@');
  for (size_t i = 0; i < base.len; i++) ms_strbuild_append_byte(&alias, base.ptr[i] == '-' ? '_' : base.ptr[i]);
  const bool valid = ms_project_valid_alias(ms_strbuild_span(&alias));
  *name = ms_message_take_builder(arena, &alias);
  return valid;
}
