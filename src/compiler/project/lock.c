/* Owns ms.lock, the package cache, tree hashing, package specs, and semantic version requirements. */
#include "compiler/project/project_internal.h"

#include "base/chars.h"
#include "base/dir.h"
#include "base/env.h"
#include "base/file.h"
#include "base/message.h"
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

static bool has_byte(MsSpan text, const char *set) {
  for (size_t i = 0; i < text.len; i++) {
    for (const char *c = set; *c != 0; c++) {
      if (text.ptr[i] == (uint8_t)*c) {
        return true;
      }
    }
  }
  return false;
}

static bool is_space_or_control(MsSpan text) {
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    if (b <= 0x20 || b == 0x7f) {
      return true;
    }
  }
  return false;
}

bool ms_package_check_spec(MsArena *arena, MsSpan spec, MsSpan *why) {
  MsSpan url = {0}, tag = {0};
  const bool split = ms_project_split_spec(spec, &url, &tag);
  if (!split || url.len == 0 || tag.len == 0 || is_space_or_control(spec)) {
    *why = ms_message_format(arena,
                             "invalid dependency %S; write \"<git url>#<tag or commit>\", for example "
                             "\"https://github.com/acme/pg.git#v1.0.0\"",
                             ms_project_quote(arena, spec));
    return false;
  }
  if (!ms_span_starts_with_text(url, "https://") && !ms_span_starts_with_text(url, "file://")) {
    *why = ms_message_format(arena,
                             "dependency URL %S must start with https:// (or file:// for a local repository); other "
                             "git transports are not supported",
                             ms_project_quote(arena, url));
    return false;
  }
  size_t unused = 0;
  const bool dots = ms_span_find(tag, ms_span_of_text(".."), &unused);
  if (tag.ptr[0] == '-' || dots || has_byte(tag, "~^:?*[\\") || tag.ptr[0] == '/' || tag.ptr[tag.len - 1] == '/') {
    *why = ms_message_format(arena, "dependency tag %S is not a plain tag name or full commit",
                             ms_project_quote(arena, tag));
    return false;
  }
  return true;
}

/* ---- semver & requirements ---- */

static bool number(MsSpan part, uint64_t *out) {
  if (part.len == 0 || (part.len > 1 && part.ptr[0] == '0')) {
    return false;
  }
  uint64_t value = 0;
  for (size_t i = 0; i < part.len; i++) {
    if (!ms_ascii_is_digit(part.ptr[i])) {
      return false;
    }
    const uint64_t digit = (uint64_t)(part.ptr[i] - '0');
    if (value > (UINT64_MAX - digit) / 10) {
      return false;
    }
    value = value * 10 + digit;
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

static bool identifier(MsSpan id) {
  if (id.len == 0) {
    return false;
  }
  for (size_t i = 0; i < id.len; i++) {
    if (!ms_ascii_is_alnum(id.ptr[i]) && id.ptr[i] != '-') {
      return false;
    }
  }
  return !(all_digits(id) && id.len > 1 && id.ptr[0] == '0');
}

static bool split_once(MsSpan text, uint8_t separator, MsSpan *before, MsSpan *after) {
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == separator) {
      *before = ms_span_of(text.ptr, i);
      *after = ms_span_of(text.ptr + i + 1, text.len - i - 1);
      return true;
    }
  }
  return false;
}

static size_t split_all(MsArena *arena, MsSpan text, uint8_t separator, const MsSpan **out) {
  size_t count = 1;
  for (size_t i = 0; i < text.len; i++) {
    count += text.ptr[i] == separator;
  }
  MsSpan *pieces = MS_ARENA_NEW_ARRAY(arena, MsSpan, count);
  size_t start = 0;
  size_t at = 0;
  for (size_t i = 0; i <= text.len; i++) {
    if (i == text.len || text.ptr[i] == separator) {
      pieces[at++] = ms_span_of(text.ptr + start, i - start);
      start = i + 1;
    }
  }
  *out = pieces;
  return count;
}

static bool identifiers(MsArena *arena, MsSpan text, const MsSpan **ids, size_t *count) {
  *count = split_all(arena, text, '.', ids);
  for (size_t i = 0; i < *count; i++) {
    if (!identifier((*ids)[i])) {
      return false;
    }
  }
  return true;
}

bool ms_version_parse(MsArena *arena, MsSpan text, MsVersion *out, MsSpan *why) {
  const char *bad = "%S is not a version; write three numbers such as 1.2.3 (a suffix such as -rc.1 is allowed)";
  MsSpan numbers = text, pre = {0};
  const bool has_pre = split_once(text, '-', &numbers, &pre);
  const MsSpan *parts = NULL;
  const size_t count = split_all(arena, numbers, '.', &parts);
  MsVersion version = {0};
  if (count != 3 || !number(parts[0], &version.major) || !number(parts[1], &version.minor) ||
      !number(parts[2], &version.patch)) {
    *why = ms_message_format(arena, bad, ms_project_quote(arena, text));
    return false;
  }
  if (has_pre && !identifiers(arena, pre, &version.pre, &version.npre)) {
    *why = ms_message_format(arena, bad, ms_project_quote(arena, text));
    return false;
  }
  *out = version;
  return true;
}

bool ms_version_of_tag(MsArena *arena, MsSpan tag, MsVersion *out) {
  MsSpan why = {0};
  if (tag.len != 0 && tag.ptr[0] == 'v') {
    tag = ms_span_of(tag.ptr + 1, tag.len - 1);
  }
  return ms_version_parse(arena, tag, out, &why);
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

static int compare_numbers(uint64_t a, uint64_t b) {
  return a < b ? -1 : a > b;
}

static int compare_pre(const MsSpan *a, size_t na, const MsSpan *b, size_t nb) {
  for (size_t i = 0; i < na && i < nb; i++) {
    uint64_t x = 0, y = 0;
    const bool x_number = all_digits(a[i]) && number(a[i], &x);
    const bool y_number = all_digits(b[i]) && number(b[i], &y);
    const int order = (x_number && y_number) ? compare_numbers(x, y)
                    : (x_number != y_number) ? (x_number ? -1 : 1)
                                             : ms_span_compare(a[i], b[i]);
    if (order != 0) {
      return order;
    }
  }
  return compare_numbers(na, nb);
}

int ms_version_compare(const MsVersion *a, const MsVersion *b) {
  int order = compare_numbers(a->major, b->major);
  if (order == 0) {
    order = compare_numbers(a->minor, b->minor);
  }
  if (order == 0) {
    order = compare_numbers(a->patch, b->patch);
  }
  if (order != 0) {
    return order;
  }
  if (a->npre == 0 || b->npre == 0) {
    return a->npre == b->npre ? 0 : (a->npre == 0 ? 1 : -1);
  }
  return compare_pre(a->pre, a->npre, b->pre, b->npre);
}

static void append_pre(MsStrBuild *out, const MsSpan *pre, size_t npre) {
  if (npre == 0) {
    return;
  }
  ms_strbuild_append_byte(out, '-');
  for (size_t i = 0; i < npre; i++) {
    if (i != 0) {
      ms_strbuild_append_byte(out, '.');
    }
    ms_strbuild_append(out, pre[i]);
  }
}

void ms_version_append(MsStrBuild *out, const MsVersion *version) {
  ms_strbuild_printf(out, "%llu.%llu.%llu", (unsigned long long)version->major,
                     (unsigned long long)version->minor, (unsigned long long)version->patch);
  append_pre(out, version->pre, version->npre);
}

static MsSpan requirement_error(MsArena *arena, MsSpan text, const char *why) {
  return ms_message_format(arena, "%S is not a version requirement: %s", ms_project_quote(arena, text), why);
}

static bool requirement_numbers(MsArena *arena, MsSpan numbers, MsRequirement *out) {
  const MsSpan *parts = NULL;
  const size_t count = split_all(arena, numbers, '.', &parts);
  uint64_t value[3] = {0, 0, 0};
  if (count > 3) {
    return false;
  }
  for (size_t i = 0; i < count; i++) {
    if (!number(parts[i], &value[i])) {
      return false;
    }
  }
  out->major = value[0];
  out->has_minor = count > 1;
  out->minor = value[1];
  out->has_patch = count > 2;
  out->patch = value[2];
  return true;
}

bool ms_requirement_parse(MsArena *arena, MsSpan text, MsRequirement *out, MsSpan *why) {
  MsRequirement requirement = {.op = MS_REQ_CARET};
  MsSpan rest = text;
  if (text.len != 0 && (text.ptr[0] == '^' || text.ptr[0] == '~' || text.ptr[0] == '=')) {
    requirement.op = text.ptr[0] == '^' ? MS_REQ_CARET : text.ptr[0] == '~' ? MS_REQ_TILDE : MS_REQ_EXACT;
    rest = ms_span_of(text.ptr + 1, text.len - 1);
  }
  MsSpan numbers = rest, pre = {0};
  if (split_once(rest, '-', &numbers, &pre) && !identifiers(arena, pre, &requirement.pre, &requirement.npre)) {
    *why = requirement_error(arena, text, "the suffix after - is not a pre-release name");
    return false;
  }
  if (!requirement_numbers(arena, numbers, &requirement)) {
    *why = requirement_error(arena, text,
                             "write one to three numbers such as 1, 1.2 or 1.2.3, with an optional ^, ~ or =");
    return false;
  }
  if (requirement.npre != 0 && !requirement.has_patch) {
    *why = requirement_error(arena, text, "a pre-release needs all three numbers");
    return false;
  }
  if (requirement.major == 0 && !requirement.has_minor) {
    *why = requirement_error(arena, text, "0 alone covers incompatible releases; write 0.4 or 0.4.1");
    return false;
  }
  if (requirement.major == 0 && requirement.has_minor && requirement.minor == 0 && !requirement.has_patch) {
    *why = requirement_error(arena, text, "0.0 alone covers incompatible releases; write 0.0.3");
    return false;
  }
  *out = requirement;
  return true;
}

MsBucket ms_requirement_bucket(const MsRequirement *requirement) {
  if (requirement->major > 0) {
    return (MsBucket){MS_BUCKET_MAJOR, requirement->major};
  }
  return (requirement->has_minor && requirement->minor > 0)
             ? (MsBucket){MS_BUCKET_MINOR, requirement->minor}
             : (MsBucket){MS_BUCKET_PATCH, requirement->has_patch ? requirement->patch : 0};
}

static bool exact_matches(const MsRequirement *requirement, const MsVersion *version, int order_to_floor) {
  if (requirement->has_minor && requirement->has_patch) {
    return order_to_floor == 0;
  }
  return !requirement->has_minor || version->minor == requirement->minor;
}

bool ms_requirement_matches(const MsRequirement *requirement, const MsVersion *version) {
  if ((version->npre != 0 && requirement->npre == 0) ||
      !ms_bucket_equal(ms_version_bucket(version), ms_requirement_bucket(requirement))) {
    return false;
  }
  const MsVersion floor = {.major = requirement->major,
                           .minor = requirement->has_minor ? requirement->minor : 0,
                           .patch = requirement->has_patch ? requirement->patch : 0,
                           .pre = requirement->pre,
                           .npre = requirement->npre};
  const int order = ms_version_compare(version, &floor);
  if (order < 0) {
    return false;
  }
  if (requirement->op == MS_REQ_EXACT) {
    return exact_matches(requirement, version, order);
  }
  if (requirement->op == MS_REQ_TILDE) {
    return !requirement->has_minor || version->minor == requirement->minor;
  }
  return requirement->major != 0 || !(requirement->has_minor && requirement->minor == 0) || order == 0;
}

void ms_requirement_append(MsStrBuild *out, const MsRequirement *requirement) {
  const char *op = requirement->op == MS_REQ_CARET ? "^" : requirement->op == MS_REQ_TILDE ? "~" : "=";
  ms_strbuild_append_text(out, op);
  ms_strbuild_printf(out, "%llu", (unsigned long long)requirement->major);
  if (requirement->has_minor) {
    ms_strbuild_printf(out, ".%llu", (unsigned long long)requirement->minor);
  }
  if (requirement->has_patch) {
    ms_strbuild_printf(out, ".%llu", (unsigned long long)requirement->patch);
  }
  append_pre(out, requirement->pre, requirement->npre);
}

/* ---- lock file & package cache ---- */

static bool find_text(MsSpan text, const char *needle, size_t *at) {
  return ms_span_find(text, ms_span_of_text(needle), at);
}

MsSpan ms_lock_repo_key(MsArena *arena, MsSpan url) {
  size_t at = 0;
  bool local = false;
  MsSpan rest = url;
  if (find_text(url, "://", &at)) {
    local = ms_span_is_text(ms_span_of(url.ptr, at), "file");
    rest = ms_span_of(url.ptr + at + 3, url.len - at - 3);
  } else if (find_text(url, "git@", &at) && at == 0 && find_text(url, ":", &at)) {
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
  MsSpan url = {0}, reference = {0};
  if (!ms_project_split_spec(spec, &url, &reference)) {
    return false;
  }
  *id = ms_lock_copy_id(arena, url, reference);
  return true;
}

bool ms_lock_entry_version(MsArena *arena, const MsLockEntry *entry, MsVersion *out) {
  MsSpan url = {0}, reference = {0};
  return ms_project_split_spec(entry->spec, &url, &reference) && ms_version_of_tag(arena, reference, out);
}

static MsSpan trimmed(MsSpan text) {
  while (text.len > 0 && (text.ptr[0] == ' ' || text.ptr[0] == '\t' || text.ptr[0] == '\r')) {
    text = ms_span_of(text.ptr + 1, text.len - 1);
  }
  while (text.len > 0 &&
         (text.ptr[text.len - 1] == ' ' || text.ptr[text.len - 1] == '\t' || text.ptr[text.len - 1] == '\r')) {
    text.len--;
  }
  return text;
}

static MsSpan unquoted(MsSpan text) {
  while (text.len > 0 && text.ptr[0] == '"') {
    text = ms_span_of(text.ptr + 1, text.len - 1);
  }
  while (text.len > 0 && text.ptr[text.len - 1] == '"') {
    text.len--;
  }
  return text;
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

static bool key_is_clean(MsSpan key) {
  if (key.len == 0) {
    return false;
  }
  for (size_t i = 0; i < key.len; i++) {
    if (key.ptr[i] <= ' ' || key.ptr[i] == 0x7f) {
      return false;
    }
  }
  return true;
}

typedef struct LockLine {
  MsSpan key, spec, revision, hash;
} LockLine;

static bool split_line(MsSpan line, LockLine *out) {
  size_t eq = 0;
  while (eq < line.len && line.ptr[eq] != '=') {
    eq++;
  }
  if (eq == line.len) {
    return false;
  }
  out->key = unquoted(trimmed(ms_span_of(line.ptr, eq)));
  MsSpan value = unquoted(trimmed(ms_span_of(line.ptr + eq + 1, line.len - eq - 1)));
  MsSpan extra = {0};
  return key_is_clean(out->key) && next_word(&value, &out->spec) && next_word(&value, &out->revision) &&
         next_word(&value, &out->hash) && !next_word(&value, &extra);
}

static bool parse_line(MsArena *arena, size_t number, MsSpan raw, MsLockEntry *out, MsSpan *error) {
  LockLine line = {0};
  if (!split_line(raw, &line) || !ms_span_starts_with_text(line.hash, "sha256:")) {
    *error = ms_message_format(arena,
                               "ms.lock line %z is not `\"@name\" = \"url#tag revision sha256:hash\"`; delete "
                               "ms.lock and run ms install to pin again",
                               number);
    return false;
  }
  const MsSpan hash = ms_span_of(line.hash.ptr + 7, line.hash.len - 7);
  if (!ms_package_is_hex(line.revision, 40) || !ms_package_is_hex(hash, 64)) {
    *error = ms_message_format(arena,
                               "ms.lock line %z must hold a 40-digit commit and a 64-digit sha256, both lowercase "
                               "hexadecimal; delete ms.lock and run ms install to pin again",
                               number);
    return false;
  }
  MsSpan why = {0}, id = {0};
  if (!ms_package_check_spec(arena, line.spec, &why)) {
    *error = ms_message_format(arena, "ms.lock line %z: %S", number, why);
    return false;
  }
  if (!ms_lock_id_of_spec(arena, line.spec, &id) || !ms_span_equal(id, line.key)) {
    *error = ms_message_format(arena,
                               "ms.lock line %z is keyed %S, but its source is %S; delete ms.lock and run ms "
                               "install to pin again",
                               number, line.key, line.spec);
    return false;
  }
  *out = (MsLockEntry){.id = ms_arena_copy(arena, line.key), .spec = ms_arena_copy(arena, line.spec),
                       .revision = ms_arena_copy(arena, line.revision), .sha256 = ms_arena_copy(arena, hash)};
  return true;
}

static int64_t compare_entries(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  return ms_span_compare(((const MsLockEntry *)(const void *)a)->id, ((const MsLockEntry *)(const void *)b)->id);
}

static bool read_lines(MsArena *arena, MsSpan text, MsLockList *out, MsSpan *error) {
  size_t number = 0, start = 0;
  while (start <= text.len) {
    size_t end = start;
    while (end < text.len && text.ptr[end] != '\n') {
      end++;
    }
    number++;
    const MsSpan line = trimmed(ms_span_of(text.ptr + start, end - start));
    start = end + 1;
    if (line.len == 0 || line.ptr[0] == '#') {
      continue;
    }
    MsLockEntry entry = {0};
    if (!parse_line(arena, number, line, &entry, error)) {
      return false;
    }
    for (size_t i = 0; i < out->len; i++) {
      if (ms_span_equal(out->ptr[i].id, entry.id)) {
        *error = ms_message_format(arena,
                                   "ms.lock line %z repeats %S; a merge may have kept both sides, so delete ms.lock "
                                   "and run ms install to pin again",
                                   number, entry.id);
        return false;
      }
    }
    ms_lock_list_push(out, entry);
  }
  return true;
}

bool ms_lock_read(MsArena *arena, MsSpan root, MsLockList *out, MsSpan *error) {
  const MsSpan name = ms_project_join(arena, root, ms_span_of_text("ms.lock"));
  if (ms_path_kind(name) == MS_PATH_MISSING) {
    return true;
  }
  MsBytes bytes = {0};
  if (!ms_file_read(name, &bytes)) {
    *error = ms_message_format(arena, "open %S: cannot read it", name);
    return false;
  }
  const bool ok = read_lines(arena, ms_project_strip_bom(ms_bytes_span(&bytes), NULL), out, error);
  ms_bytes_free(&bytes);
  if (ok) {
    ms_sort((uint8_t *)out->ptr, out->len, sizeof(MsLockEntry), compare_entries, NULL);
  }
  return ok;
}

MsSpan ms_lock_text(MsArena *arena, const MsLockEntry *entries, size_t count) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "# Written by `ms install`. Commit it: it pins each package to a commit and a "
                                 "content hash.\n");
  for (size_t i = 0; i < count; i++) {
    ms_strbuild_append_text(&text, "\"");
    ms_strbuild_append(&text, entries[i].id);
    ms_strbuild_append_text(&text, "\" = \"");
    ms_strbuild_append(&text, entries[i].spec);
    ms_strbuild_append_byte(&text, ' ');
    ms_strbuild_append(&text, entries[i].revision);
    ms_strbuild_append_text(&text, " sha256:");
    ms_strbuild_append(&text, entries[i].sha256);
    ms_strbuild_append_text(&text, "\"\n");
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
  if (!found && env_text("XDG_CACHE_HOME", &base)) {
    found = true;
  }
  if (!found && env_text("HOME", &base)) {
    const MsSpan dot_cache = ms_project_join(arena, ms_string_span(&base), ms_span_of_text(".cache"));
    ms_string_release(&base);
    base = ms_string_from_span(dot_cache);
    found = true;
  }
  if (!found) {
    base = ms_temp_dir();
  }
  const MsSpan result =
      ms_project_join(arena, ms_project_join(arena, ms_string_span(&base), ms_span_of_text("ms")),
                      ms_span_of_text("packages"));
  ms_string_release(&base);
  return result;
}

MsSpan ms_lock_index_path(MsArena *arena, MsSpan cache, MsSpan hash) {
  return ms_message_format(arena, "%S.index", ms_project_join(arena, cache, hash));
}

typedef struct Collect {
  MsArena *arena;
  MsList files;
  MsSpan *error;
} Collect;

static bool collect_dir(Collect *c, MsSpan directory, MsSpan prefix);

static bool collect_entry(Collect *c, MsSpan directory, MsSpan prefix, const MsDirEntry *entry) {
  const MsSpan name = ms_string_span(&entry->name);
  if (prefix.len == 0 && ms_span_is_text(name, ".git")) {
    return true;
  }
  const MsSpan relative = ms_message_format(c->arena, "%S%S", prefix, name);
  if (entry->kind == MS_PATH_SYMLINK) {
    *c->error = ms_message_format(c->arena,
                                  "package contains the symbolic link %S; a package holds regular files only",
                                  relative);
    return false;
  }
  if (entry->kind == MS_PATH_DIRECTORY) {
    return collect_dir(c, ms_project_join(c->arena, directory, name), ms_message_format(c->arena, "%S/", relative));
  }
  ms_list_push(&c->files, sizeof(MsSpan), &relative);
  return true;
}

static bool collect_dir(Collect *c, MsSpan directory, MsSpan prefix) {
  MsDirEntryList entries = {0};
  if (!ms_dir_list(directory, &entries)) {
    *c->error = ms_message_format(c->arena, "read directory %S: cannot list it", directory);
    return false;
  }
  bool ok = true;
  for (size_t i = 0; ok && i < entries.len; i++) {
    ok = collect_entry(c, directory, prefix, &entries.ptr[i]);
  }
  ms_dir_entries_free(&entries);
  return ok;
}

bool ms_lock_index_tree(MsArena *arena, MsSpan directory, MsSpan *index, MsSpan *error) {
  Collect c = {.arena = arena, .error = error};
  if (!collect_dir(&c, directory, (MsSpan){0})) {
    ms_list_free(&c.files);
    return false;
  }
  MsSpan *files = (MsSpan *)(void *)c.files.ptr;
  ms_sort((uint8_t *)files, c.files.len, sizeof(MsSpan), ms_sort_compare_spans, NULL);
  MsStrBuild text = ms_strbuild_new();
  size_t total = 0;
  bool ok = true;
  for (size_t i = 0; ok && i < c.files.len; i++) {
    MsBytes bytes = {0};
    if (!ms_file_read(ms_project_join(arena, directory, files[i]), &bytes)) {
      *error = ms_message_format(arena, "read %S: cannot read it", files[i]);
      ok = false;
    } else {
      total += bytes.len;
      uint8_t digest[MS_SHA256_HEX_LEN];
      ms_sha256_hex(ms_bytes_span(&bytes), digest);
      ms_strbuild_append(&text, files[i]);
      ms_strbuild_append_byte(&text, 0);
      ms_strbuild_append(&text, ms_span_of(digest, sizeof(digest)));
      ms_strbuild_append_byte(&text, '\n');
      ms_bytes_free(&bytes);
      if (total > kMaxPackageBytes) {
        *error = ms_message_format(arena, "package is larger than %u MiB; a package holds source only",
                                   (unsigned)(kMaxPackageBytes >> 20));
        ok = false;
      }
    }
  }
  ms_list_free(&c.files);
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
