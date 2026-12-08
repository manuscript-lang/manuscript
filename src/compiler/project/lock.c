/* compiler/project/lock.c: package specs, semver requirements, ms.lock, cache index, and workspaces. */
#include "compiler/project/project_internal.h"

#include "base/chars.h"
#include "base/env.h"
#include "base/file.h"
#include "base/path.h"
#include "base/sha256.h"
#include "base/sort.h"

enum { kMaxPackageBytes = 64 << 20 };

/* ---- package specs ---- */

bool ms_package_is_hex(MsSpan text, size_t len) {
  if (text.len != len) {
    return false;
  }
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    if (!((b >= '0' && b <= '9') || (b >= 'a' && b <= 'f'))) {
      return false;
    }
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
  for (size_t i = 0; !bad && i < tag.len; i++) {
    for (const char *c = "~^:?*[\\"; *c != 0; c++) {
      bad = bad || tag.ptr[i] == (uint8_t)*c;
    }
  }
  return !bad || ms_project_fail_spanf(arena, why, "dependency tag %S is not a plain tag name or full commit",
                                       ms_project_quote(arena, tag));
}

/* ---- semver & requirements ---- */

static bool parse_uint(MsSpan part, uint64_t *out) {
  if (part.len == 0 || (part.len > 1 && part.ptr[0] == '0')) {
    return false;
  }
  uint64_t value = 0;
  for (size_t i = 0; i < part.len; i++) {
    if (!ms_ascii_is_digit(part.ptr[i])) {
      return false;
    }
    const uint64_t d = (uint64_t)(part.ptr[i] - '0');
    if (value > (UINT64_MAX - d) / 10) {
      return false;
    }
    value = value * 10 + d;
  }
  *out = value;
  return true;
}

static bool all_digits(MsSpan id) {
  for (size_t i = 0; i < id.len; i++) {
    if (!ms_ascii_is_digit(id.ptr[i])) {
      return false;
    }
  }
  return true;
}

static bool parse_pre(MsArena *arena, MsSpan text, const MsSpan **ids, size_t *count) {
  size_t n = 1;
  for (size_t i = 0; i < text.len; i++) {
    n += text.ptr[i] == '.';
  }
  MsSpan *pieces = MS_ARENA_NEW_ARRAY(arena, MsSpan, n);
  for (size_t i = 0, start = 0, at = 0; i <= text.len; i++) {
    if (i == text.len || text.ptr[i] == '.') {
      const MsSpan id = ms_span_of(text.ptr + start, i - start);
      if (id.len == 0 || (all_digits(id) && id.len > 1 && id.ptr[0] == '0')) {
        return false;
      }
      for (size_t j = 0; j < id.len; j++) {
        if (!ms_ascii_is_alnum(id.ptr[j]) && id.ptr[j] != '-') {
          return false;
        }
      }
      pieces[at++] = id;
      start = i + 1;
    }
  }
  *ids = pieces;
  *count = n;
  return true;
}

static bool parse_ver_nums(MsSpan numbers, uint64_t val[3], uint8_t *parts, uint8_t min_parts) {
  uint8_t n = 0;
  for (size_t start = 0, i = 0; i <= numbers.len; i++) {
    if (i == numbers.len || numbers.ptr[i] == '.') {
      if (n == 3 || !parse_uint(ms_span_of(numbers.ptr + start, i - start), &val[n])) {
        return false;
      }
      n++;
      start = i + 1;
    }
  }
  *parts = n;
  return n >= min_parts;
}

bool ms_version_parse(MsArena *arena, MsSpan text, MsVersion *out, MsSpan *why) {
  static const char BAD[] = "%S is not a version; write three numbers such as 1.2.3 (a suffix such as -rc.1 is allowed)";
  MsSpan numbers = text, pre = {0};
  const bool has_pre = ms_project_split_byte(text, '-', &numbers, &pre);
  uint64_t val[3] = {0};
  uint8_t parts = 0;
  MsVersion v = {0};
  if (!parse_ver_nums(numbers, val, &parts, 3) || (has_pre && !parse_pre(arena, pre, &v.pre, &v.npre))) {
    return ms_project_fail_spanf(arena, why, BAD, ms_project_quote(arena, text));
  }
  v.major = val[0];
  v.minor = val[1];
  v.patch = val[2];
  *out = v;
  return true;
}

bool ms_version_of_tag(MsArena *arena, MsSpan tag, MsVersion *out) {
  MsSpan unused = {0};
  if (tag.len != 0 && tag.ptr[0] == 'v') {
    tag = ms_span_of(tag.ptr + 1, tag.len - 1);
  }
  return ms_version_parse(arena, tag, out, &unused);
}

MsBucket ms_version_bucket(const MsVersion *version) {
  if (version->major > 0) {
    return (MsBucket){MS_BUCKET_MAJOR, version->major};
  }
  return version->minor > 0 ? (MsBucket){MS_BUCKET_MINOR, version->minor}
                            : (MsBucket){MS_BUCKET_PATCH, version->patch};
}

bool ms_bucket_equal(MsBucket a, MsBucket b) {
  return a.kind == b.kind && a.number == b.number;
}

static int cmp_u64(uint64_t a, uint64_t b) {
  return a < b ? -1 : a > b;
}

int ms_version_compare(const MsVersion *a, const MsVersion *b) {
  int order = cmp_u64(a->major, b->major);
  if (order == 0) {
    order = cmp_u64(a->minor, b->minor);
  }
  if (order == 0) {
    order = cmp_u64(a->patch, b->patch);
  }
  if (order != 0) {
    return order;
  }
  if (a->npre == 0 || b->npre == 0) {
    return a->npre == b->npre ? 0 : (a->npre == 0 ? 1 : -1);
  }
  for (size_t i = 0; i < a->npre && i < b->npre; i++) {
    uint64_t x = 0, y = 0;
    const bool xn = all_digits(a->pre[i]) && parse_uint(a->pre[i], &x);
    const bool yn = all_digits(b->pre[i]) && parse_uint(b->pre[i], &y);
    order = (xn && yn) ? cmp_u64(x, y) : (xn != yn) ? (xn ? -1 : 1) : ms_span_compare(a->pre[i], b->pre[i]);
    if (order != 0) {
      return order;
    }
  }
  return cmp_u64(a->npre, b->npre);
}

static void append_ver_parts(MsStrBuild *out, const MsVersion *v, uint8_t parts) {
  ms_strbuild_printf(out, "%llu", (unsigned long long)v->major);
  if (parts > 1) {
    ms_strbuild_printf(out, ".%llu", (unsigned long long)v->minor);
  }
  if (parts > 2) {
    ms_strbuild_printf(out, ".%llu", (unsigned long long)v->patch);
  }
  if (v->npre > 0) {
    ms_strbuild_append_byte(out, '-');
    for (size_t i = 0; i < v->npre; i++) {
      if (i != 0) {
        ms_strbuild_append_byte(out, '.');
      }
      ms_strbuild_append(out, v->pre[i]);
    }
  }
}

void ms_version_append(MsStrBuild *out, const MsVersion *version) {
  append_ver_parts(out, version, 3);
}

bool ms_requirement_parse(MsArena *arena, MsSpan text, MsRequirement *out, MsSpan *why) {
  MsRequirement req = {.op = MS_REQ_CARET};
  MsSpan rest = text;
  if (text.len != 0 && (text.ptr[0] == '^' || text.ptr[0] == '~' || text.ptr[0] == '=')) {
    req.op = text.ptr[0] == '^' ? MS_REQ_CARET : text.ptr[0] == '~' ? MS_REQ_TILDE : MS_REQ_EXACT;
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
  if (err != NULL) {
    return ms_project_fail_spanf(arena, why, "%S is not a version requirement: %s", ms_project_quote(arena, text), err);
  }
  req.ver.major = val[0];
  req.ver.minor = val[1];
  req.ver.patch = val[2];
  *out = req;
  return true;
}

bool ms_requirement_matches(const MsRequirement *requirement, const MsVersion *version) {
  if ((version->npre != 0 && requirement->ver.npre == 0) ||
      !ms_bucket_equal(ms_version_bucket(version), ms_version_bucket(&requirement->ver))) {
    return false;
  }
  const int order = ms_version_compare(version, &requirement->ver);
  if (order < 0) {
    return false;
  }
  if (requirement->op == MS_REQ_EXACT) {
    return requirement->parts == 3 ? order == 0 : requirement->parts < 2 || version->minor == requirement->ver.minor;
  }
  if (requirement->op == MS_REQ_TILDE) {
    return requirement->parts < 2 || version->minor == requirement->ver.minor;
  }
  return requirement->ver.major != 0 || !(requirement->parts >= 2 && requirement->ver.minor == 0) || order == 0;
}

void ms_requirement_append(MsStrBuild *out, const MsRequirement *requirement) {
  ms_strbuild_append_text(out, requirement->op == MS_REQ_CARET ? "^" : requirement->op == MS_REQ_TILDE ? "~" : "=");
  append_ver_parts(out, &requirement->ver, requirement->parts);
}

/* ---- lock file & package cache ---- */

MsSpan ms_lock_repo_key(MsArena *arena, MsSpan url) {
  size_t at = 0;
  bool local = false;
  MsSpan rest = url;
  if (ms_span_find(url, ms_span_of_text("://"), &at)) {
    local = ms_span_is_text(ms_span_of(url.ptr, at), "file");
    rest = ms_span_of(url.ptr + at + 3, url.len - at - 3);
  } else if (ms_span_starts_with_text(url, "git@") && ms_span_find(url, ms_span_of_text(":"), &at)) {
    rest = ms_span_of(url.ptr + at + 1, url.len - at - 1);
  }
  while (rest.len > 0 && rest.ptr[rest.len - 1] == '/') {
    rest.len--;
  }
  if (ms_span_ends_with_text(rest, ".git")) {
    rest.len -= 4;
  }
  if (local) {
    while (rest.len > 0 && rest.ptr[0] == '/') {
      rest = ms_span_of(rest.ptr + 1, rest.len - 1);
    }
    return ms_message_format(arena, "file/%S", rest);
  }
  size_t slash = 0;
  while (slash < rest.len && rest.ptr[slash] != '/') {
    slash++;
  }
  if (slash == rest.len) {
    return ms_message_lowered(arena, rest);
  }
  return ms_message_format(arena, "%S%S", ms_message_lowered(arena, ms_span_of(rest.ptr, slash)),
                           ms_span_of(rest.ptr + slash, rest.len - slash));
}

MsSpan ms_lock_copy_id(MsArena *arena, MsSpan url, MsSpan reference) {
  return ms_message_format(arena, "%S@%S", ms_lock_repo_key(arena, url), reference);
}

bool ms_lock_id_of_spec(MsArena *arena, MsSpan spec, MsSpan *id) {
  MsSpan url = {0}, ref = {0};
  if (!ms_project_split_byte(spec, '#', &url, &ref)) {
    return false;
  }
  *id = ms_lock_copy_id(arena, url, ref);
  return true;
}

bool ms_lock_entry_in_bucket(MsArena *arena, const MsLockEntry *e, MsSpan prefix, MsBucket bucket, bool by_spec,
                             MsSpan *ref_out, MsVersion *ver_out) {
  MsSpan url = {0}, ref = {0};
  if (!ms_project_split_byte(e->spec, '#', &url, &ref)) {
    return false;
  }
  const MsSpan id = by_spec ? ms_lock_copy_id(arena, url, ref) : e->id;
  MsVersion v = {0};
  if (!ms_span_starts_with(id, prefix) || !ms_version_of_tag(arena, ref, &v) ||
      !ms_bucket_equal(ms_version_bucket(&v), bucket)) {
    return false;
  }
  if (ref_out != NULL) {
    *ref_out = ref;
  }
  if (ver_out != NULL) {
    *ver_out = v;
  }
  return true;
}

static bool next_word(MsSpan *rest, MsSpan *word) {
  size_t start = 0;
  while (start < rest->len && rest->ptr[start] <= ' ') {
    start++;
  }
  if (start == rest->len) {
    return false;
  }
  size_t end = start;
  while (end < rest->len && rest->ptr[end] > ' ') {
    end++;
  }
  *word = ms_span_of(rest->ptr + start, end - start);
  *rest = ms_span_of(rest->ptr + end, rest->len - end);
  return true;
}

static bool read_lines(MsArena *arena, MsSpan text, MsLockList *out, MsSpan *error) {
  for (size_t number = 0, start = 0; start <= text.len;) {
    size_t end = start;
    while (end < text.len && text.ptr[end] != '\n') {
      end++;
    }
    number++;
    const MsSpan line = ms_span_trim(ms_span_of(text.ptr + start, end - start));
    start = end + 1;
    if (line.len == 0 || line.ptr[0] == '#') {
      continue;
    }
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
    MsSpan why = {0}, id = {0};
    if (!ms_package_check_spec(arena, spec, &why)) {
      return ms_project_fail_spanf(arena, error, "ms.lock line %z: %S", number, why);
    }
    if (!ms_lock_id_of_spec(arena, spec, &id) || !ms_span_equal(id, key)) {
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
  if (ms_path_kind(name) == MS_PATH_MISSING) {
    return true;
  }
  MsBytes bytes = {0};
  if (!ms_file_read(name, &bytes)) {
    return ms_project_fail_spanf(arena, error, "open %S: cannot read it", name);
  }
  const bool ok = read_lines(arena, ms_project_strip_bom(ms_bytes_span(&bytes), NULL), out, error);
  ms_bytes_free(&bytes);
  if (ok) {
    ms_sort((uint8_t *)out->ptr, out->len, sizeof(MsLockEntry), ms_sort_compare_spans, NULL);
  }
  return ok;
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

static bool env_text(const char *name, MsString *out) {
  return ms_env_get(name, out) && !ms_string_is_empty(out);
}

MsSpan ms_lock_cache_dir(MsArena *arena) {
  MsString base = ms_string_empty();
  if (env_text("MS_PACKAGE_CACHE", &base)) {
    const MsSpan result = ms_arena_copy(arena, ms_string_span(&base));
    ms_string_release(&base);
    return result;
  }
  bool found = false;
#ifdef _WIN32
  found = env_text("LOCALAPPDATA", &base);
#endif
  if (!found && !env_text("XDG_CACHE_HOME", &base) && env_text("HOME", &base)) {
    const MsSpan dot_cache = ms_project_join(arena, ms_string_span(&base), ms_span_of_text(".cache"));
    ms_string_release(&base);
    base = ms_string_from_span(dot_cache);
    found = true;
  } else if (found || ms_string_length(&base) > 0) {
    found = true;
  }
  if (!found) {
    base = ms_temp_dir();
  }
  const MsSpan result = ms_project_join(arena, ms_project_join(arena, ms_string_span(&base), ms_span_of_text("ms")),
                                        ms_span_of_text("packages"));
  ms_string_release(&base);
  return result;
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
    if (prefix.len == 0 && ms_span_is_text(name, ".git")) {
      continue;
    }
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
  ms_sort((uint8_t *)files.ptr, files.len, sizeof(MsSpan), ms_sort_compare_spans, NULL);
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
  if (ok) {
    *index = ms_message_from_builder(arena, &text);
  }
  ms_strbuild_free(&text);
  return ok;
}

MsSpan ms_lock_hash_index(MsArena *arena, MsSpan index) {
  uint8_t digest[MS_SHA256_HEX_LEN];
  ms_sha256_hex(index, digest);
  return ms_arena_copy(arena, ms_span_of(digest, sizeof(digest)));
}

/* ---- workspaces ---- */

const MsWorkspaceMember *ms_workspace_member_by_dir(const WorkspaceMemberList *members, MsSpan dir) {
  for (size_t i = 0; i < members->len; i++) {
    if (ms_span_equal(members->ptr[i].root, dir)) {
      return &members->ptr[i];
    }
  }
  return NULL;
}

static bool expand_member(MsArena *arena, MsSpan root, MsSpan pattern, MsSpanList *dirs, MsProjectError *error) {
  const bool wildcard = ms_span_ends_with_text(pattern, "/*");
  const MsSpan base = wildcard ? ms_span_of(pattern.ptr, pattern.len - 2) : pattern;
  bool star = false;
  for (size_t i = 0; i < base.len; i++) {
    star = star || base.ptr[i] == '*';
  }
  const char *err = NULL;
  MsSpan parent = {0};
  if (base.len == 0 || ms_path_is_absolute(base) || ms_path_escapes(base) || star) {
    err = "is not a relative directory inside the workspace";
  } else if (!ms_project_real_path(arena, ms_project_join(arena, root, base), &parent, NULL)) {
    err = "does not exist";
  } else if (!ms_project_path_within(root, parent)) {
    err = "leaves the workspace root";
  }
  if (err != NULL) {
    return ms_project_failf(arena, error,
                            "workspace member %S %s; write a directory below the workspace root "
                            "such as \"app\" or \"libs/*\"",
                            ms_project_quote(arena, pattern), err);
  }
  if (!wildcard) {
    ms_span_list_push(dirs, parent);
    return true;
  }
  MsDirEntryList entries = {0};
  if (!ms_project_dir_list(parent, &entries, error, "read directory")) {
    return false;
  }
  MsSpanList children = {0};
  bool ok = true;
  for (size_t i = 0; ok && i < entries.len; i++) {
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    const MsSpan path = ms_project_join(arena, parent, name);
    MsSpan real = {0};
    if (name.len == 0 || name.ptr[0] == '.' ||
        !ms_file_is_regular(ms_project_join(arena, path, ms_span_of_text("ms.toml")))) {
      continue;
    }
    ok = ms_project_real_path(arena, path, &real, error);
    if (ok && ms_project_path_within(root, real)) {
      ms_span_list_push(&children, real);
    }
  }
  ms_dir_entries_free(&entries);
  if (ok) {
    ms_sort((uint8_t *)children.ptr, children.len, sizeof(MsSpan), ms_sort_compare_spans, NULL);
    for (size_t i = 0; i < children.len; i++) {
      ms_span_list_push(dirs, children.ptr[i]);
    }
  }
  ms_span_list_free(&children);
  return ok;
}

static bool read_member(MsArena *arena, MsSpan root, MsSpan dir, const WorkspaceMemberList *seen, MsManifest *project,
                        MsProjectError *error) {
  MsProjectError cause = {0};
  const MsSpan shown = ms_project_relative_or(arena, root, dir, false, false);
  if (!ms_manifest_read(arena, ms_project_join(arena, dir, ms_span_of_text("ms.toml")), project, &cause)) {
    return ms_project_failf(arena, error, "workspace member %S: %S", shown, ms_project_error_text(arena, &cause));
  }
  if (!ms_span_equal(dir, root) && ms_file_is_regular(ms_project_join(arena, dir, ms_span_of_text("ms.lock")))) {
    return ms_project_failf(arena, error,
                            "workspace member %S has its own ms.lock, which is never read; the "
                            "workspace keeps one ms.lock at %S, so delete the member's",
                            shown, root);
  }
  if (project->name.len == 0) {
    return ms_project_failf(arena, error,
                            "workspace member %S has no [project]; a member is a project with a name and source", shown);
  }
  const MsWorkspaceMember *dup = ms_project_find_key(seen->ptr, seen->len, sizeof(MsWorkspaceMember), project->name);
  if (dup != NULL) {
    return ms_project_failf(arena, error,
                            "workspace members %S and %S are both named %S; rename one in [project]",
                            ms_project_relative_or(arena, root, dup->root, false, false), shown,
                            ms_project_quote(arena, project->name));
  }
  return true;
}

static bool ms_workspace_read(MsArena *arena, const MsManifest *root_project, MsWorkspace *out, MsProjectError *error) {
  _Static_assert(offsetof(MsWorkspaceMember, name) == 0, "MsWorkspaceMember.name must be at offset 0");
  *out = (MsWorkspace){.root = root_project->root};
  MsSpanList dirs = {0};
  if (root_project->name.len != 0) {
    ms_span_list_push(&dirs, root_project->root);
  }
  for (size_t i = 0; i < root_project->members.len; i++) {
    if (!expand_member(arena, root_project->root, root_project->members.ptr[i], &dirs, error)) {
      ms_span_list_free(&dirs);
      return false;
    }
  }
  if (dirs.len == 0) {
    ms_span_list_free(&dirs);
    return ms_project_error_message(error, ms_span_of_text("workspace lists no members; name each member directory under "
                                                           "[workspace], such as members = [\"app\", \"libs/*\"]"));
  }
  bool ok = true;
  for (size_t i = 0; i < dirs.len && ok; i++) {
    if (ms_workspace_member_by_dir(&out->members, dirs.ptr[i]) != NULL) {
      continue;
    }
    MsManifest project = {0};
    ok = read_member(arena, root_project->root, dirs.ptr[i], &out->members, &project, error);
    if (ok) {
      workspace_member_list_push(&out->members, (MsWorkspaceMember){.name = project.name, .root = dirs.ptr[i]});
    }
    ms_manifest_free(&project);
  }
  ms_span_list_free(&dirs);
  return ok;
}

MsSpan ms_workspace_manifest(MsArena *arena, const MsWorkspaceMember *member) {
  return ms_project_join(arena, member->root, ms_span_of_text("ms.toml"));
}

void ms_workspace_free(MsWorkspace *workspace) {
  workspace_member_list_free(&workspace->members);
}

bool ms_workspace_find(MsArena *arena, MsSpan manifest, MsWorkspace *out, bool *found, MsProjectError *error) {
  *found = false;
  MsSpan here = {0};
  if (!ms_project_real_path(arena, ms_path_parent(manifest), &here, error)) {
    return false;
  }
  for (MsSpan dir = here;;) {
    MsManifest root = {0};
    MsProjectError unused = {0};
    if (ms_file_is_regular(ms_project_join(arena, dir, ms_span_of_text("ms.toml"))) &&
        ms_manifest_read(arena, ms_project_join(arena, dir, ms_span_of_text("ms.toml")), &root, &unused) &&
        root.is_workspace) {
      MsWorkspace workspace = {0};
      const bool ok = ms_workspace_read(arena, &root, &workspace, error);
      const bool mine = ok && (ms_span_equal(dir, here) || ms_workspace_member_by_dir(&workspace.members, here) != NULL);
      ms_manifest_free(&root);
      if (!ok || !mine) {
        ms_workspace_free(&workspace);
        return ok;
      }
      *out = workspace;
      *found = true;
      return true;
    }
    ms_manifest_free(&root);
    const MsSpan parent = ms_path_parent(dir);
    if (parent.len == 0 || parent.len == dir.len) {
      return true;
    }
    dir = parent;
  }
}

bool ms_workspace_root_members(MsArena *arena, MsSpan manifest, MsWorkspace *out, bool *found, MsProjectError *error) {
  *found = false;
  if (!ms_span_is_text(ms_path_file_name(manifest), "ms.toml") || !ms_file_is_regular(manifest)) {
    return true;
  }
  MsManifest root = {0};
  MsProjectError unused = {0};
  const bool only_members = ms_manifest_read(arena, manifest, &root, &unused) && root.is_workspace && root.name.len == 0;
  const bool ok = !only_members || ms_workspace_read(arena, &root, out, error);
  *found = only_members && ok;
  ms_manifest_free(&root);
  return ok;
}

