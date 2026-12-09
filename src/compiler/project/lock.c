/* compiler/project/lock.c: package specs, semver requirements, reading ms.lock, and the package cache paths. */
#include "compiler/project/project_internal.h"

#include "base/chars.h"
#include "base/env.h"
#include "base/file.h"
#include "base/path.h"
#include "base/sha256.h"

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

int ms_bucket_compare(MsBucket a, MsBucket b) {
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
      ms_bucket_compare(ms_version_bucket(version), ms_version_bucket(&requirement->ver)) != 0) {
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
      ms_bucket_compare(ms_version_bucket(&v), bucket) != 0) {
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

MsSpan ms_lock_hash_index(MsArena *arena, MsSpan index) {
  uint8_t digest[MS_SHA256_HEX_LEN];
  ms_sha256_hex(index, digest);
  return ms_arena_copy(arena, ms_span_of(digest, sizeof(digest)));
}

MsSpan ms_dependency_describe(MsArena *arena, const MsDependency *dependency) {
  if (dependency->kind != MS_SOURCE_VERSION) return dependency->reference;
  const MsRequirement *r = &dependency->requirement;
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, r->op == MS_REQ_CARET ? "^" : r->op == MS_REQ_TILDE ? "~" : "=");
  append_ver_parts(&text, &r->ver, r->parts);
  return ms_message_take_builder(arena, &text);
}

MsSpan ms_version_text(MsArena *arena, const MsVersion *version) {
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
                               reference, url, ms_version_text(arena, &manifest->version), ms_version_text(arena, &tagged), hint);
}
