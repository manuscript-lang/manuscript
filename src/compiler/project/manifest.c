/* compiler/project/manifest.c: ms.toml subset parser, surgical edits (`ms add`/`ms remove`), and manifest validation. */
#include "compiler/project/project_internal.h"

#include "base/chars.h"
#include "base/file.h"
#include "base/path.h"
#include "base/env.h"
#include "base/sha256.h"
#include "compiler/project/effects.h"

MS_NODISCARD static bool ms_package_check_spec(MsArena *arena, MsSpan spec, MsSpan *why);
MS_NODISCARD static bool ms_version_parse(MsArena *arena, MsSpan text, MsVersion *out, MsSpan *why);

/* ---- TOML subset parser ---- */

typedef struct Scanner {
  MsArena *arena;
  MsSpan text, error_text;
  size_t bom, at, resume, pos_offset, pos_line_start;
  uint32_t pos_line;
  TomlDocument *document;
  int64_t open; /* `[dependencies."name"]` table entry, or -1 */
  MsPos error_at;
} Scanner;

static MsPos position_at(Scanner *s, size_t offset) {
  if (s->pos_line == 0 || offset < s->pos_offset) { s->pos_offset = 0; s->pos_line = 1; s->pos_line_start = 0; }
  const size_t limit = offset < s->text.len ? offset : s->text.len;
  for (size_t i = s->pos_offset; i < limit; i++) if (s->text.ptr[i] == '\n') { s->pos_line++; s->pos_line_start = i + 1; }
  s->pos_offset = limit;
  return (MsPos){.offset = (uint32_t)(offset + s->bom), .line = s->pos_line, .column = (uint32_t)(offset - s->pos_line_start + 1)};
}

static size_t line_end_of(const Scanner *s, size_t at) {
  size_t rel = 0;
  return ms_span_find_byte(ms_span_of(s->text.ptr + at, s->text.len - at), '\n', &rel) ? at + rel : s->text.len;
}
static size_t line_stop(MsSpan t, size_t start, size_t end) { return end > start && t.ptr[end - 1] == '\r' ? end - 1 : end; }
static bool fail_toml(Scanner *s, size_t off, const char *msg) { s->error_at = position_at(s, off); s->error_text = ms_message_format(s->arena, "invalid ms.toml: %s", msg); return false; }

static size_t skip_ws(const Scanner *s, size_t at, size_t end, bool lines) {
  while (at < end) {
    const uint8_t c = s->text.ptr[at];
    if (ms_ascii_is_blank(c) || (lines && (c == '\n' || c == '\r'))) at++;
    else if (lines && c == '#') at = line_end_of(s, at);
    else break;
  }
  return at;
}
static bool only_comment(const Scanner *s, size_t at, size_t end) { at = skip_ws(s, at, end, false); return at == end || s->text.ptr[at] == '#'; }

static size_t read_string(Scanner *s, size_t at, size_t end, MsSpan *value) {
  static const char FROM[] = "btnfr\"\\", TO[] = "\b\t\n\f\r\"\\";
  const uint8_t quote = s->text.ptr[at];
  MsStrBuild out = ms_strbuild_new();
  size_t i = at + 1;
  while (i < end && s->text.ptr[i] != quote) {
    if (quote == '"' && s->text.ptr[i] == '\\') {
      size_t k = 0;
      if (++i >= s->text.len || !ms_span_find_byte(ms_span_of_text(FROM), s->text.ptr[i], &k)) {
        ms_strbuild_free(&out); (void)fail_toml(s, at, "unsupported escape in a string"); return 0;
      }
      ms_strbuild_append_byte(&out, (uint8_t)TO[k]); i++; continue;
    }
    ms_strbuild_append_byte(&out, s->text.ptr[i++]);
  }
  if (i >= end) { ms_strbuild_free(&out); (void)fail_toml(s, at, "unterminated string"); return 0; }
  *value = ms_message_take_builder(s->arena, &out);
  return i + 1;
}

static bool read_key(Scanner *s, size_t *at, size_t end, MsSpan *key) {
  if (*at >= end) return fail_toml(s, *at, "expected a key");
  const uint8_t first = s->text.ptr[*at];
  if (first == '"' || first == '\'') { *at = read_string(s, *at, end, key); return *at != 0; }
  const size_t start = *at;
  while (*at < end && (ms_ascii_is_ident(s->text.ptr[*at]) || s->text.ptr[*at] == '-')) (*at)++;
  if (*at == start) return fail_toml(s, start, "expected a key");
  *key = ms_arena_copy(s->arena, ms_span_of(s->text.ptr + start, *at - start));
  return true;
}

static bool expect_eq(Scanner *s, size_t *at, size_t end) {
  *at = skip_ws(s, *at, end, false);
  if (*at >= end || s->text.ptr[*at] != '=') return fail_toml(s, *at, "expected `=` after a key");
  *at = skip_ws(s, *at + 1, end, false);
  return true;
}

static bool read_element(Scanner *s, size_t *at, uint8_t closer, TomlValue *out) {
  const size_t start = *at;
  out->at = position_at(s, start);
  const uint8_t first = s->text.ptr[start];
  if (first == '"' || first == '\'') {
    const size_t after = read_string(s, start, line_end_of(s, start), &out->text);
    if (after == 0) return false;
    out->is_string = true; *at = after;
    return true;
  }
  size_t i = start;
  for (int depth = 0; i < s->text.len && s->text.ptr[i] != '\n';) {
    const uint8_t c = s->text.ptr[i];
    if (depth == 0 && (c == ',' || c == closer || c == '#')) break;
    if (c == '"' || c == '\'') { i = read_string(s, i, line_end_of(s, i), &out->text); if (i == 0) return false; continue; }
    depth += (c == '[' || c == '{') - (c == ']' || c == '}');
    i++;
  }
  size_t stop = i;
  while (stop > start && (ms_ascii_is_blank(s->text.ptr[stop - 1]) || s->text.ptr[stop - 1] == '\r')) stop--;
  out->text = ms_arena_copy(s->arena, ms_span_of(s->text.ptr + start, stop - start)); *at = i;
  return true;
}

static bool read_kv(Scanner *s, size_t *at, size_t end, uint8_t closer, TomlValue *field) {
  *field = (TomlValue){.at = position_at(s, *at)};
  const MsPos key_at = field->at;
  if (!read_key(s, at, end, &field->key) || !expect_eq(s, at, end)) return false;
  if (*at >= end) return fail_toml(s, *at, "expected a value");
  if (!read_element(s, at, closer, field)) return false;
  field->at = key_at;
  return true;
}

static bool read_bracketed(Scanner *s, size_t at, bool is_table, TomlEntry *entry, size_t *after) {
  entry->kind = is_table ? TOML_TABLE : TOML_ARRAY;
  entry->first = s->document->values.len;
  const uint8_t closer = is_table ? '}' : ']';
  const size_t end = is_table ? line_end_of(s, at) : s->text.len;
  size_t i = skip_ws(s, at + 1, end, !is_table);
  while (i < end && s->text.ptr[i] != closer) {
    TomlValue val = {0};
    if (is_table ? !read_kv(s, &i, end, closer, &val) : !read_element(s, &i, closer, &val)) return false;
    toml_value_list_push(&s->document->values, val); entry->count++;
    i = skip_ws(s, i, end, !is_table);
    if (i < end && s->text.ptr[i] == ',') i = skip_ws(s, i + 1, end, !is_table);
    else if (i >= end || s->text.ptr[i] != closer)
      return fail_toml(s, i, is_table ? "expected `,` or `}` in an inline table" : "expected `,` or `]` in an array");
  }
  if (i >= end) return fail_toml(s, at, is_table ? "unterminated inline table" : "unterminated array");
  entry->text = ms_arena_copy(s->arena, ms_span_of(s->text.ptr + at, i + 1 - at)); *after = i + 1;
  return true;
}

static int64_t find_doc_entry(const TomlDocument *doc, int32_t table, MsSpan key) {
  for (size_t i = 0; i < doc->entries.len; i++) if (doc->entries.ptr[i].table == table && ms_span_equal(doc->entries.ptr[i].key, key)) return (int64_t)i;
  return -1;
}

int32_t ms_toml_find_table(const TomlDocument *doc, MsSpan name) {
  const TomlTable *hit = ms_project_find_key(doc->tables.ptr, doc->tables.len, sizeof(TomlTable), name);
  return hit != NULL ? (int32_t)(hit - doc->tables.ptr) : -1;
}

static int64_t table_entry(Scanner *s, int32_t table, MsSpan key, MsPos key_at) {
  const int64_t hit = find_doc_entry(s->document, table, key);
  if (hit >= 0) return s->document->entries.ptr[hit].kind == TOML_TABLE ? hit : -1;
  toml_entry_list_push(&s->document->entries,
                       (TomlEntry){.table = table, .key = key, .kind = TOML_TABLE, .key_at = key_at, .value_at = key_at, .first = s->document->values.len});
  return (int64_t)s->document->entries.len - 1;
}

static bool add_field(Scanner *s, int64_t index, size_t at, size_t end) {
  TomlValue field = {0};
  if (!read_kv(s, &at, end, 0, &field)) return false;
  if (!only_comment(s, at, end)) return fail_toml(s, at, "unexpected content after a value");
  TomlEntryList *entries = &s->document->entries; TomlValueList *values = &s->document->values;
  const size_t first = entries->ptr[index].first, count = entries->ptr[index].count;
  if (ms_project_find_key(values->ptr + first, count, sizeof(TomlValue), field.key) != NULL) return fail_toml(s, field.at.offset - s->bom, "duplicate key");
  if (count == 0) {
    entries->ptr[index].first = values->len;
  } else if (first + count != values->len) {
    const size_t moved = values->len;
    for (size_t i = 0; i < count; i++) toml_value_list_push(values, values->ptr[first + i]);
    entries->ptr[index].first = moved;
  }
  toml_value_list_push(values, field); entries->ptr[index].count++;
  return true;
}

static bool read_header(Scanner *s, size_t at, size_t end) {
  if (at + 1 < end && s->text.ptr[at + 1] == '[') {
    size_t rel = 0;
    if (!ms_span_find_byte(ms_span_of(s->text.ptr + at + 2, end - at - 2), ']', &rel) ||
        at + 2 + rel + 1 >= end || s->text.ptr[at + 2 + rel + 1] != ']') return fail_toml(s, at, "unsupported table header");
    const MsSpan name = ms_span_of(s->text.ptr + at + 2, rel);
    if (!ms_span_is_text(name, "lint.banned")) return fail_toml(s, at, "only [[lint.banned]] may be written twice");
    if (!only_comment(s, at + 2 + rel + 2, end)) return fail_toml(s, at + 2 + rel + 2, "unexpected content after a table header");
    s->open = -1;
    toml_table_list_push(&s->document->tables, (TomlTable){.name = ms_arena_copy(s->arena, name), .at = position_at(s, at)});
    return true;
  }
  size_t rel = 0;
  if (!ms_span_find_byte(ms_span_of(s->text.ptr + at + 1, end - at - 1), ']', &rel) || s->text.ptr[at + 1] == '[')
    return fail_toml(s, at, "unsupported table header");
  const size_t close = at + 1 + rel;
  if (!only_comment(s, close + 1, end)) return fail_toml(s, close + 1, "unexpected content after a table header");
  const MsSpan name = ms_span_of(s->text.ptr + at + 1, rel);
  s->open = -1;
  if (ms_span_starts_with_text(name, "dependencies.")) {
    size_t i = at + sizeof("[dependencies.") - 1; MsSpan key = {0};
    if (!read_key(s, &i, close, &key)) return false;
    if (i != close) return fail_toml(s, at, "unsupported table header");
    int32_t table = ms_toml_find_table(s->document, ms_span_of_text("dependencies"));
    if (table < 0) {
      toml_table_list_push(&s->document->tables, (TomlTable){.name = ms_span_of_text("dependencies"), .at = position_at(s, at)});
      table = (int32_t)s->document->tables.len - 1;
    }
    if (find_doc_entry(s->document, table, key) >= 0) return fail_toml(s, at, "duplicate key");
    s->open = table_entry(s, table, key, position_at(s, at));
    return true;
  }
  if (ms_toml_find_table(s->document, name) >= 0) return fail_toml(s, at, "duplicate key");
  toml_table_list_push(&s->document->tables, (TomlTable){.name = ms_arena_copy(s->arena, name), .at = position_at(s, at)});
  return true;
}

static bool read_value(Scanner *s, size_t at, size_t end, TomlEntry *entry) {
  entry->value_at = position_at(s, at);
  if (at >= end) return fail_toml(s, at, "expected a value");
  const uint8_t first = s->text.ptr[at]; size_t after = end;
  if (first == '"' || first == '\'') {
    if (at + 2 < end && s->text.ptr[at + 1] == first && s->text.ptr[at + 2] == first) return fail_toml(s, at, "multi-line strings are not supported");
    after = read_string(s, at, end, &entry->text);
    if (after == 0) return false;
    entry->kind = TOML_STRING;
  } else if (first == '[' || first == '{') {
    if (!read_bracketed(s, at, first == '{', entry, &after)) return false;
  } else {
    uint8_t quote = 0; size_t i = at;
    for (; i < end; i++) {
      const uint8_t c = s->text.ptr[i];
      if (quote != 0) {
        if (quote == '"' && c == '\\') { if (i + 1 < end) i++; }
        else if (c == quote) quote = 0;
      } else if (c == '"' || c == '\'') quote = c;
      else if (c == '#') break;
    }
    while (i > at && ms_ascii_is_blank(s->text.ptr[i - 1])) i--;
    entry->text = ms_arena_copy(s->arena, ms_span_of(s->text.ptr + at, i - at));
    return true;
  }
  const size_t last = line_end_of(s, after);
  if (!only_comment(s, after, line_stop(s->text, after, last))) return fail_toml(s, after, "unexpected content after a value");
  s->resume = last + 1;
  return true;
}

static bool read_assignment(Scanner *s, size_t at, size_t end) {
  if (s->open >= 0) return add_field(s, s->open, at, end);
  TomlEntry entry = {.table = (int32_t)s->document->tables.len - 1, .key_at = position_at(s, at)};
  if (!read_key(s, &at, end, &entry.key)) return false;
  if (at < end && s->text.ptr[at] == '.') {
    const int64_t index = table_entry(s, entry.table, entry.key, entry.key_at);
    return index < 0 ? fail_toml(s, at, "duplicate key") : add_field(s, index, at + 1, end);
  }
  if (!expect_eq(s, &at, end) || !read_value(s, at, end, &entry)) return false;
  if (find_doc_entry(s->document, entry.table, entry.key) >= 0) return fail_toml(s, entry.key_at.offset - s->bom, "duplicate key");
  toml_entry_list_push(&s->document->entries, entry);
  return true;
}

bool ms_toml_parse(MsArena *arena, MsSpan text, size_t bom, TomlDocument *out, MsPos *error_at, MsSpan *error_text) {
  _Static_assert(offsetof(TomlTable, name) == 0 && offsetof(TomlValue, key) == 0, "key must be at offset 0");
  Scanner s = {.arena = arena, .text = text, .bom = bom, .document = out, .open = -1};
  while (s.at <= text.len) {
    const size_t end = line_end_of(&s, s.at), stop = line_stop(text, s.at, end), at = skip_ws(&s, s.at, stop, false);
    s.resume = end + 1;
    if (at < stop && text.ptr[at] != '#' && !(text.ptr[at] == '[' ? read_header(&s, at, stop) : read_assignment(&s, at, stop))) {
      *error_at = s.error_at; *error_text = s.error_text; return false;
    }
    s.at = s.resume;
  }
  return true;
}

void ms_toml_free(TomlDocument *d) { toml_table_list_free(&d->tables); toml_entry_list_free(&d->entries); toml_value_list_free(&d->values); }

/* ---- manifest validation ---- */

typedef struct Reader { MsArena *arena; MsManifest *out; const TomlDocument *document; MsProjectError *error; } Reader;
typedef struct ListKind { const char *noun, *plural, *example, *sample; bool spaces; } ListKind;

static const ListKind EFFECT_LIST = {"effect", "effects", "[\"std.net.*\", \"std.fs.read\"]", "\"std.net.*\"", false};
static const ListKind LINK_LIST = {"file", "files", "[\"native/libgreet.a\"]", "\"native/libgreet.a\"", true};
static const ListKind BANNED_LIST = {"word", "words", "[\"golang\", \"goroutine\"]", "\"golang\"", true};
static const ListKind MEMBER_LIST = {"member", "members", "[\"app\", \"libs/*\"]", "\"app\"", true};

static bool fail_at(Reader *r, MsPos at, MsSpan message) { *r->error = (MsProjectError){.kind = MS_PERR_MANIFEST, .file = r->out->file, .position = at, .message = message}; return false; }
#define failf(r, at, ...) fail_at(r, at, ms_message_format((r)->arena, __VA_ARGS__))
static bool fail_prefixed(Reader *r, MsPos at, MsSpan prefix, MsSpan why) { return failf(r, at, "%S: %S", prefix, why); }

static const TomlEntry *find_entry(const Reader *r, const char *table, MsSpan key) {
  const int32_t t = ms_toml_find_table(r->document, ms_span_of_text(table));
  const int64_t hit = t < 0 ? -1 : find_doc_entry(r->document, t, key);
  return hit < 0 ? NULL : &r->document->entries.ptr[hit];
}
static size_t find_name(MsSpan key, const char *const *names, size_t n) {
  for (size_t k = 0; k < n; k++) if (ms_span_is_text(key, names[k])) return k;
  return n;
}

static bool string_list(Reader *r, const TomlEntry *entry, MsSpan prefix, const ListKind *kind, const MsSpan **out, size_t *count) {
  if (entry->kind != TOML_ARRAY)
    return fail_prefixed(r, entry->value_at, prefix, ms_message_format(r->arena, "%s are a list of strings: %s", kind->plural, kind->example));
  MsSpan *items = MS_ARENA_NEW_ARRAY(r->arena, MsSpan, entry->count == 0 ? 1 : entry->count);
  for (size_t i = 0; i < entry->count; i++) {
    const TomlValue *el = &r->document->values.ptr[entry->first + i];
    MsSpan why = {0};
    if (!el->is_string) why = ms_message_format(r->arena, "%s are a list of strings: %s", kind->plural, kind->example);
    else if (el->text.len == 0 || ms_project_has_control(el->text, !kind->spaces))
      why = ms_message_format(r->arena, kind->spaces ? "invalid %s %S; write one directory per string, such as %s" : "invalid %s %S; write one pattern per string, such as %s",
                              kind->noun, ms_project_quote(r->arena, el->text), kind->sample);
    else if (kind == &EFFECT_LIST && !ms_effect_valid_pattern(el->text))
      why = ms_message_format(r->arena, "invalid effect pattern %S; use an effect name, `prefix.*`, `*.suffix`, or `*`",
                              ms_project_quote(r->arena, el->text));
    else if (kind == &EFFECT_LIST && !ms_effect_std_pattern_known(el->text))
      why = ms_message_format(r->arena, "unknown standard-library effect %S; check the spelling under `std.`",
                              ms_project_quote(r->arena, el->text));
    else if (ms_project_span_in(items, i, el->text)) why = ms_message_format(r->arena, "%s %S is listed twice; remove one", kind->noun, el->text);
    if (why.len != 0) return fail_prefixed(r, entry->value_at, prefix, why);
    items[i] = el->text;
  }
  *out = items; *count = entry->count;
  return true;
}

static bool check_package_name(Reader *r, const TomlEntry *entry) {
  return (ms_project_valid_alias(entry->key) && !ms_span_is_text(entry->key, "@std")) ||
         failf(r, entry->key_at, "invalid or reserved package name %S; names look like @pg (start with @, letters/digits/underscore) and cannot be @std", entry->key);
}

static const char *const DEPENDENCY_SHAPE =
    "write { url = \"https://github.com/acme/pg.git\", version = \"1.0\" }, or tag = \"v1.0.0\" or sha = \"<40-digit commit>\" in place of version";
enum { F_URL = 1u << 0, F_TAG = 1u << 1, F_SHA = 1u << 2, F_VER = 1u << 3, F_PATH = 1u << 4 };

static bool as_import(Reader *r, bool ok) { if (!ok) r->error->code = MS_CODE(2002, 0); return ok; }
#define import_failf(r, ...) as_import((r), failf((r), __VA_ARGS__))
#define import_dep_fail(r, ...) as_import((r), dep_fail((r), __VA_ARGS__))
#define import_resolve_named(r, ...) as_import((r), resolve_named((r), __VA_ARGS__))

static bool dep_fail(Reader *r, const TomlEntry *e, MsSpan why) { return fail_prefixed(r, e->value_at, ms_message_format(r->arena, "dependency %S", e->key), why); }
static bool dep_shaped(Reader *r, const TomlEntry *e, MsSpan head, const char *mid) { return dep_fail(r, e, ms_message_format(r->arena, "%S%s%s", head, mid, DEPENDENCY_SHAPE)); }

static bool read_dependency(Reader *r, const TomlEntry *entry) {
  static const char *const FNAMES[] = {"url", "tag", "sha", "version", "path"};
  if (entry->kind != TOML_TABLE) return dep_shaped(r, entry, ms_span_of_text("a dependency is a table"), "; ");
  MsSpan why = {0}, vals[5] = {0}; uint8_t has = 0;
  for (size_t i = 0; i < entry->count; i++) {
    const TomlValue *field = &r->document->values.ptr[entry->first + i];
    if (!field->is_string) return dep_shaped(r, entry, field->key, " must be a string; ");
    const size_t k = find_name(field->key, FNAMES, 5);
    if (k == 5) return dep_fail(r, entry, ms_message_format(r->arena, "unknown field %S; a dependency has url and one of version, tag or sha, or only path", field->key));
    has |= (uint8_t)(1u << k); vals[k] = field->text;
  }
  if ((has & F_PATH) != 0) {
    MsSpan real = {0}; MsProjectError cause = {0};
    if ((has & ~F_PATH) != 0 || vals[4].len == 0) return import_dep_fail(r, entry, ms_span_of_text("a path dependency has only path = \"../member\""));
    if (!ms_project_real_path(r->arena, ms_project_join(r->arena, r->out->root, vals[4]), &real, &cause))
      return import_dep_fail(r, entry, ms_message_format(r->arena, "path %S cannot be resolved: %S", ms_project_quote(r->arena, vals[4]), ms_project_error_text(r->arena, &cause)));
    manifest_name_list_push(&r->out->path_dependencies, (MsManifestName){.name = entry->key, .target = real});
    return true;
  }
  if ((has & F_URL) == 0) return dep_shaped(r, entry, ms_span_of_text("url is missing"), "; ");
  if (((has & F_VER) != 0) + ((has & F_TAG) != 0) + ((has & F_SHA) != 0) != 1) return dep_shaped(r, entry, ms_span_of_text("name exactly one of version, tag and sha"), "; ");
  MsDependency found = {.name = entry->key, .url = vals[0]};
  if ((has & F_VER) != 0) { found.kind = MS_SOURCE_VERSION; if (!ms_requirement_parse(r->arena, vals[3], &found.requirement, &why)) return dep_fail(r, entry, why); }
  else if ((has & F_TAG) != 0) { found.kind = MS_SOURCE_TAG; found.reference = vals[1]; }
  else {
    found.kind = MS_SOURCE_SHA; found.reference = vals[2];
    if (!ms_package_is_hex(vals[2], 40)) return dep_fail(r, entry, ms_span_of_text("sha must be the full 40-digit lowercase commit"));
  }
  const MsSpan spec = ms_message_format(r->arena, "%S#%S", found.url, found.kind == MS_SOURCE_VERSION ? ms_span_of_text("v0.0.0") : found.reference);
  if (!ms_package_check_spec(r->arena, spec, &why)) return dep_fail(r, entry, why);
  dependency_list_push(&r->out->dependencies, found);
  return true;
}

static bool text_value(Reader *r, const TomlEntry *e, MsSpan *value) {
  if (e->kind != TOML_STRING) return failf(r, e->value_at, "%S must be a string; write %S = \"%S\"", e->key, e->key, ms_project_unquote(e->text));
  if (ms_project_has_control(e->text, false)) return failf(r, e->value_at, "manifest value for %S contains a NUL or control character; remove it", e->key);
  *value = e->text;
  return true;
}

typedef enum SectionKind {
  SEC_PROJECT, SEC_ALIASES, SEC_EMBED, SEC_DEPENDENCIES, SEC_EFFECTS, SEC_WORKSPACE, SEC_LINK, SEC_LINK_OTHER,
  SEC_LINT, SEC_LINT_RULES, SEC_LINT_LIMITS, SEC_LINT_BANNED, SEC_UNKNOWN
} SectionKind;

static SectionKind classify_table(MsSpan name) {
  static const struct { const char *name; SectionKind kind; } KNOWN[] = {
      {"project", SEC_PROJECT}, {"aliases", SEC_ALIASES}, {"embed", SEC_EMBED}, {"dependencies", SEC_DEPENDENCIES},
      {"effects", SEC_EFFECTS}, {"workspace", SEC_WORKSPACE}, {"link", SEC_LINK}, {"link." MS_PROJECT_HOST_OS, SEC_LINK},
      {"lint", SEC_LINT}, {"lint.rules", SEC_LINT_RULES}, {"lint.limits", SEC_LINT_LIMITS}, {"lint.banned", SEC_LINT_BANNED},
      {"link.linux", SEC_LINK_OTHER}, {"link.macos", SEC_LINK_OTHER}, {"link.windows", SEC_LINK_OTHER},
  };
  for (size_t i = 0; i < MS_COUNT_OF(KNOWN); i++) if (ms_span_is_text(name, KNOWN[i].name)) return KNOWN[i].kind;
  return SEC_UNKNOWN;
}

static bool project_entry(Reader *r, const TomlEntry *entry) {
  static const char *const KEYS[] = {"name", "source", "entry", "version", "effects"};
  const size_t k = find_name(entry->key, KEYS, MS_COUNT_OF(KEYS));
  if (k == MS_COUNT_OF(KEYS)) return failf(r, entry->key_at, "unknown project key %S; [project] accepts name, source, entry, version, and effects", entry->key);
  if (k == 4) {
    r->out->has_effects = true;
    return string_list(r, entry, ms_span_of_text("effects"), &EFFECT_LIST, &r->out->effects, &r->out->neffects);
  }
  MsSpan value = {0}, why = {0};
  if (!text_value(r, entry, &value)) return false;
  if (k == 3) {
    if (!ms_version_parse(r->arena, value, &r->out->version, &why)) return fail_prefixed(r, entry->value_at, ms_span_of_text("version"), why);
    r->out->has_version = true;
    return true;
  }
  *(k == 0 ? &r->out->name : k == 1 ? &r->out->source : &r->out->entry) = value;
  return true;
}

static bool name_entry(Reader *r, const TomlEntry *entry, bool embed) {
  const MsSpan key = entry->key;
  if (!ms_project_valid_alias(key) || ms_span_is_text(key, "@std")) {
    if (embed) return failf(r, entry->key_at, "invalid or reserved embed name %S; embed names look like @assets (start with @, letters/digits/underscore) and cannot be @std", key);
    const MsSpan cand = ms_message_format(r->arena, "@%S", key);
    const MsSpan hint = !ms_span_is_text(key, "std") && ms_project_valid_alias(cand) ? ms_message_format(r->arena, " (did you mean %S?)", cand) : (MsSpan){0};
    return import_failf(r, entry->key_at, "invalid or reserved alias %S%S; aliases look like @lib (start with @, letters/digits/underscore), cannot be @std, and must map to a path, not another alias", key, hint);
  }
  MsSpan value = {0};
  if (!text_value(r, entry, &value)) return false;
  if (value.len > 0 && value.ptr[0] == '@')
    return import_failf(r, entry->value_at, embed ? "invalid embed target %S; map it to a project-local directory, not an alias"
                                                  : "invalid alias target %S; map it to a project-local path, not another alias", value);
  manifest_name_list_push(embed ? &r->out->embeds : &r->out->aliases, (MsManifestName){.name = key, .target = value});
  return true;
}

static bool lint_entry(Reader *r, SectionKind sec, const TomlEntry *entry) {
  MsLintConfig *lint = &r->out->lint;
  const MsSpan key = entry->key, value = entry->text;
  if (sec == SEC_LINT) {
    if (!ms_span_is_text(key, "deny_warnings")) return failf(r, entry->key_at, "unknown lint key %S; [lint] accepts deny_warnings", key);
    if (entry->kind != TOML_OTHER || !(ms_span_is_text(value, "true") || ms_span_is_text(value, "false")))
      return failf(r, entry->value_at, "deny_warnings must be true or false");
    lint->deny_warnings = ms_span_is_text(value, "true");
    return true;
  }
  if (sec == SEC_LINT_RULES) {
    bool code = key.len == 6 && ms_span_starts_with_text(key, "MSL");
    for (size_t i = 3; code && i < key.len; i++) code = key.ptr[i] >= '0' && key.ptr[i] <= '9';
    if (!code) return failf(r, entry->key_at, "invalid lint rule %S; write a code such as MSL141 (`ms help` lists them)", key);
    MsLintLevel level = MS_LEVEL_OFF;
    if (entry->kind != TOML_STRING) return failf(r, entry->value_at, "the level of %S must be a string: \"off\", \"warning\" or \"error\"", key);
    if (ms_span_is_text(value, "warning")) level = MS_LEVEL_WARNING;
    else if (ms_span_is_text(value, "error")) level = MS_LEVEL_ERROR;
    else if (!ms_span_is_text(value, "off")) return failf(r, entry->value_at, "invalid level %S for %S; use \"off\", \"warning\" or \"error\"", value, key);
    lint_setting_list_push(&r->out->lint_settings, (MsLintSetting){.code = key, .level = level, .at = entry->key_at});
    return true;
  }
  size_t limit = 0;
  while (limit < MS_LIMIT_COUNT && !ms_span_is_text(key, MS_LINT_LIMITS[limit].name)) limit++;
  if (limit == MS_LIMIT_COUNT)
    return failf(r, entry->key_at, "unknown lint limit %S; [lint.limits] accepts project_lines, file_lines, function_lines, parameters, nesting_depth, cyclomatic and cognitive", key);
  uint64_t number = 0;
  bool digits = entry->kind == TOML_OTHER && value.len > 0 && value.len <= 9;
  for (size_t i = 0; digits && i < value.len; i++) { digits = value.ptr[i] >= '0' && value.ptr[i] <= '9'; number = number * 10 + (uint64_t)(value.ptr[i] - '0'); }
  if (!digits || number == 0) return failf(r, entry->value_at, "%S must be a whole number of at least 1", key);
  lint->limits[limit] = (uint32_t)number;
  return true;
}

static bool banned_table(Reader *r, int32_t table, MsPos at) {
  MsLintBanned banned = {.at = at}; bool has_words = false;
  for (size_t i = 0; i < r->document->entries.len; i++) {
    const TomlEntry *e = &r->document->entries.ptr[i];
    if (e->table != table) continue;
    if (ms_span_is_text(e->key, "words")) { if (!(has_words = string_list(r, e, e->key, &BANNED_LIST, &banned.words, &banned.word_count))) return false; }
    else if (ms_span_is_text(e->key, "message")) {
      if (e->kind != TOML_STRING || e->text.len == 0) return failf(r, e->value_at, "message must be a non-empty string");
      banned.message = e->text;
    } else return failf(r, e->key_at, "unknown banned key %S; [[lint.banned]] accepts words and message", e->key);
  }
  if (!has_words || banned.word_count == 0 || banned.message.len == 0)
    return failf(r, at, "[[lint.banned]] needs words = [\"golang\"] and message = \"say what the code does\"");
  lint_banned_list_push(&r->out->lint_banned, banned);
  return true;
}

static bool section_entry(Reader *r, SectionKind sec, const TomlEntry *entry) {
  const MsSpan *items = NULL; size_t count = 0;
  if (sec == SEC_PROJECT) return project_entry(r, entry);
  if (sec == SEC_LINT || sec == SEC_LINT_RULES || sec == SEC_LINT_LIMITS) return lint_entry(r, sec, entry);
  if (sec == SEC_ALIASES || sec == SEC_EMBED) return name_entry(r, entry, sec == SEC_EMBED);
  if (sec == SEC_DEPENDENCIES) return check_package_name(r, entry) && read_dependency(r, entry);
  if (sec == SEC_EFFECTS) {
    MsAllowedEffects allowed = {.name = entry->key};
    if (!string_list(r, entry, entry->key, &EFFECT_LIST, &allowed.patterns, &allowed.count)) return false;
    allowed_effects_list_push(&r->out->allowed_effects, allowed);
    return check_package_name(r, entry);
  }
  if (sec == SEC_WORKSPACE) {
    if (!ms_span_is_text(entry->key, "members")) return failf(r, entry->key_at, "unknown workspace key %S; [workspace] accepts members", entry->key);
    if (!string_list(r, entry, ms_span_of_text("members"), &MEMBER_LIST, &items, &count)) return false;
    for (size_t i = 0; i < count; i++) manifest_span_list_push(&r->out->members, items[i]);
    return true;
  }
  if (sec != SEC_LINK && sec != SEC_LINK_OTHER) return false;
  if (!ms_span_is_text(entry->key, "files"))
    return failf(r, entry->key_at, "unknown link key %S; [link] and [link.linux], [link.macos], [link.windows] accept files", entry->key);
  if (!string_list(r, entry, ms_span_of_text("files"), &LINK_LIST, &items, &count)) return false;
  for (size_t i = 0; sec == SEC_LINK && i < count; i++) link_file_list_push(&r->out->link_files, (MsLinkFile){.path = items[i], .at = entry->value_at});
  return true;
}

static bool read_tables(Reader *r) {
  const TomlEntryList *entries = &r->document->entries;
  if (entries->len > 0 && entries->ptr[0].table < 0)
    return failf(r, ((MsPos){.line = 1, .column = 1}),
                 "invalid manifest assignment; %S is not a table, so put it under a [project] table "
                 "header: ms.toml starts with [project] and name = \"app\" and source = \"src\" under it", entries->ptr[0].key);
  for (size_t t = 0; t < r->document->tables.len; t++) {
    const TomlTable *table = &r->document->tables.ptr[t];
    const SectionKind sec = classify_table(table->name);
    if (sec == SEC_UNKNOWN)
      return failf(r, table->at, "unsupported manifest table [%S]; ms.toml supports only [project], [workspace], [aliases], [embed], [dependencies], [effects], [lint] and [link]: %s",
                   table->name, ms_span_is_text(table->name, "package") ? "rename it to [project] with name, source, and entry" : "ms.toml has no other tables");
    r->out->is_workspace |= sec == SEC_WORKSPACE;
    r->out->has_link |= sec == SEC_LINK || sec == SEC_LINK_OTHER;
    if (sec == SEC_PROJECT) r->out->location = table->at;
    if (sec == SEC_LINT_BANNED) { if (!banned_table(r, (int32_t)t, table->at)) return false; continue; }
    for (size_t i = 0; i < entries->len; i++) if (entries->ptr[i].table == (int32_t)t && !section_entry(r, sec, &entries->ptr[i])) return false;
  }
  return true;
}

static bool manifest_check_packages(Reader *r) {
  const MsManifest *m = r->out;
  for (size_t round = 0; round < 2; round++) {
    const size_t n = round == 0 ? m->dependencies.len : m->path_dependencies.len;
    for (size_t i = 0; i < n; i++) {
      const MsSpan name = round == 0 ? m->dependencies.ptr[i].name : m->path_dependencies.ptr[i].name;
      MsSpan unused = {0};
      if (ms_manifest_find(&m->aliases, name, &unused) || ms_manifest_find(&m->embeds, name, &unused))
        return import_failf(r, find_entry(r, "dependencies", name)->key_at,
                            "%S is declared in [dependencies] and also as an alias or embed; rename one so an import names a single thing", name);
    }
  }
  for (size_t i = 0; i < m->allowed_effects.len; i++) {
    const MsSpan name = m->allowed_effects.ptr[i].name;
    if (ms_project_find_key(m->dependencies.ptr, m->dependencies.len, sizeof(MsDependency), name) == NULL &&
        ms_project_find_key(m->path_dependencies.ptr, m->path_dependencies.len, sizeof(MsManifestName), name) == NULL)
      return failf(r, find_entry(r, "effects", name)->key_at, "[effects] names %S, which is not under [dependencies]; remove it or add the dependency", name);
  }
  return true;
}

static MsSpan manifest_path_message(Reader *r, const MsProjectError *cause) {
  const MsSpan msg = ms_project_explain(r->arena, cause, (MsSpan){0}, true);
  size_t at = 0;
  if (!ms_span_find(msg, ms_span_of_text("; check the path, pass a .ms file"), &at)) return msg;
  MsSpan head = ms_span_of(msg.ptr, at);
  const MsSpan missing = ms_span_of_text("file not found:");
  const bool is_missing = ms_span_starts_with(head, missing);
  if (is_missing) head = ms_span_of(head.ptr + missing.len, head.len - missing.len);
  return ms_message_format(r->arena, "%s%S; this path comes from ms.toml, so create it or correct the value there", is_missing ? "path does not exist:" : "", head);
}

static bool resolve_proj(Reader *r, MsPos at, MsSpan *target) {
  MsProjectError cause = {0};
  return ms_project_source_path(r->arena, r->out->root, *target, NULL, target, &cause) || as_import(r, fail_at(r, at, manifest_path_message(r, &cause)));
}

static bool resolve_named(Reader *r, MsPos at, MsSpan name, MsSpan *target, const char *fmt) {
  MsProjectError cause = {0};
  return ms_project_source_path(r->arena, r->out->root, *target, NULL, target, &cause) || failf(r, at, fmt, name, ms_project_error_text(r->arena, &cause));
}

static bool check_project(Reader *r) {
  MsManifest *m = r->out;
  if (m->is_workspace) {
    const TomlEntry *extra = NULL; bool has_proj = false;
    for (size_t i = 0; i < r->document->entries.len; i++) {
      const TomlEntry *e = &r->document->entries.ptr[i];
      const MsSpan t = r->document->tables.ptr[e->table].name;
      if (ms_span_is_text(t, "project")) has_proj = true;
      else if (!ms_span_is_text(t, "workspace")) {
        const MsSpan held = extra != NULL ? r->document->tables.ptr[extra->table].name : (MsSpan){0};
        const int order = extra == NULL ? -1 : ms_span_compare(t, held);
        if (order < 0 || (order == 0 && ms_span_compare(e->key, extra->key) < 0)) extra = e;
      }
    }
    if (!has_proj)
      return extra == NULL || failf(r, extra->key_at, "a workspace root without [project] holds only [workspace]; move [%S] into a member or add a [project] table",
                                    r->document->tables.ptr[extra->table].name);
  }
  if (m->name.len == 0 || m->source.len == 0) {
    const char *missing = (m->name.len == 0 && m->source.len == 0) ? "name, source" : m->name.len == 0 ? "name" : "source";
    return failf(r, m->location, "[project] requires name and source; missing: %s, e.g. name = \"app\", source = \"src\" (add entry = \"src/main.ms\" for an executable)", missing);
  }
  const TomlEntry *src_e = find_entry(r, "project", ms_span_of_text("source"));
  if (!resolve_proj(r, src_e->value_at, &m->source)) return false;
  if (!ms_dir_exists(m->source))
    return failf(r, src_e->value_at, "project source must be an existing directory; %S does not exist or is not a directory, so create it or fix source in [project]", ms_project_quote(r->arena, m->source));
  const TomlEntry *ent_e = find_entry(r, "project", ms_span_of_text("entry"));
  if (ent_e != NULL) {
    if (m->entry.len == 0) return fail_at(r, ent_e->value_at, ms_span_of_text("project entry cannot be empty; omit entry for a library or set it to a .ms file such as \"src/main.ms\""));
    if (!resolve_proj(r, ent_e->value_at, &m->entry)) return false;
    if (!ms_span_is_text(ms_path_ext(m->entry), ".ms")) return fail_at(r, ent_e->value_at, ms_span_of_text("entry requires .ms extension; set entry to a .ms file such as \"src/main.ms\""));
    if (!ms_file_is_regular(m->entry)) return failf(r, ent_e->value_at, "project entry must be an existing regular file; create %S or fix entry in [project]", m->entry);
  }
  for (size_t i = 0; i < m->aliases.len; i++) {
    MsManifestName *a = &m->aliases.ptr[i];
    if (!import_resolve_named(r, find_entry(r, "aliases", a->name)->value_at, a->name, &a->target,
                              "alias %S target cannot be resolved: %S; an alias points at a file or directory inside this project root; to use code from another repository, add it under [dependencies]")) return false;
  }
  if (!manifest_check_packages(r)) return false;
  MsSpan unused = {0};
  for (size_t i = 0; i < m->embeds.len; i++) {
    MsManifestName *e = &m->embeds.ptr[i];
    const TomlEntry *entry = find_entry(r, "embed", e->name);
    if (ms_manifest_find(&m->aliases, e->name, &unused))
      return import_failf(r, entry->key_at, "%S is declared in both [aliases] and [embed]; rename one so an import names a single thing", e->name);
    if (!resolve_named(r, entry->value_at, e->name, &e->target, "embed %S target cannot be resolved: %S; keep embedded directories inside the project root")) return false;
    if (!ms_dir_exists(e->target))
      return failf(r, entry->value_at, "embed %S must name an existing directory; %S is not one, so create it or fix the path in [embed]", e->name, ms_project_quote(r->arena, e->target));
  }
  for (size_t i = 0; i < m->link_files.len; i++) {
    MsLinkFile *f = &m->link_files.ptr[i];
    if (!resolve_named(r, f->at, f->path, &f->path, "link file %S cannot be resolved: %S; [link] names native files inside this project root, so create it or fix the path")) return false;
    if (!ms_file_is_regular(f->path)) return failf(r, f->at, "link file %S is not a file; build it first or fix the path in [link]", f->path);
  }
  return true;
}

bool ms_manifest_read(MsArena *arena, MsSpan filename, MsManifest *out, MsProjectError *error) {
  _Static_assert(offsetof(MsDependency, name) == 0 && offsetof(MsManifestName, name) == 0 && offsetof(MsAllowedEffects, name) == 0, "name must be at offset 0");
  *out = (MsManifest){.location = {.offset = 0, .line = 1, .column = 1}, .file = ms_path_file_name(filename), .lint = ms_lint_config_default()};
  if (!ms_project_real_parent(arena, filename, &out->root, error) || !ms_project_read_file(arena, filename, &out->configuration, error, 0)) return false;
  size_t bom = 0;
  const MsSpan stripped = ms_project_strip_bom(out->configuration, &bom);
  TomlDocument doc = {0};
  Reader reader = {.arena = arena, .out = out, .document = &doc, .error = error};
  MsPos at = {0}; MsSpan msg = {0};
  bool ok = (ms_toml_parse(arena, stripped, bom, &doc, &at, &msg) || fail_at(&reader, at, msg)) && read_tables(&reader);
  ms_project_sort_spans(out->dependencies.ptr, out->dependencies.len, sizeof(MsDependency));
  ms_project_sort_spans(out->path_dependencies.ptr, out->path_dependencies.len, sizeof(MsManifestName));
  ms_project_sort_spans(out->allowed_effects.ptr, out->allowed_effects.len, sizeof(MsAllowedEffects));
  out->lint.rules = out->lint_settings.ptr; out->lint.rule_count = out->lint_settings.len;
  out->lint.banned = out->lint_banned.ptr; out->lint.banned_count = out->lint_banned.len;
  ok = ok && check_project(&reader);
  ms_toml_free(&doc);
  return ok;
}

/* ---- lint configuration defaults and lookup ---- */

const MsLintLimitInfo MS_LINT_LIMITS[MS_LIMIT_COUNT] = {
    [MS_LIMIT_PROJECT_LINES] = {"project_lines", 50000},
    [MS_LIMIT_FILE_LINES] = {"file_lines", 600},
    [MS_LIMIT_FUNCTION_LINES] = {"function_lines", 60},
    [MS_LIMIT_PARAMETERS] = {"parameters", 5},
    [MS_LIMIT_NESTING_DEPTH] = {"nesting_depth", 3},
    [MS_LIMIT_CYCLOMATIC] = {"cyclomatic", 10},
    [MS_LIMIT_COGNITIVE] = {"cognitive", 15},
};

MsLintConfig ms_lint_config_default(void) {
  MsLintConfig config = {0};
  for (size_t i = 0; i < MS_LIMIT_COUNT; i++) {
    config.limits[i] = MS_LINT_LIMITS[i].fallback;
  }
  return config;
}

bool ms_lint_config_level(const MsLintConfig *config, MsSpan code, MsLintLevel *level) {
  for (size_t i = 0; i < config->rule_count; i++) {
    if (ms_ascii_equal_fold(config->rules[i].code, code)) {
      *level = config->rules[i].level;
      return true;
    }
  }
  return false;
}

/* ---- lockfile parser and writer (formerly lock.c) ---- */

bool ms_package_is_hex(MsSpan text, size_t len) {
  if (text.len != len) return false;
  for (size_t i = 0; i < text.len; i++) if (!((text.ptr[i] >= '0' && text.ptr[i] <= '9') || (text.ptr[i] >= 'a' && text.ptr[i] <= 'f'))) return false;
  return true;
}

static bool ms_package_check_spec(MsArena *arena, MsSpan spec, MsSpan *why) {
  MsSpan url = {0}, tag = {0};
  if (!ms_project_split_byte(spec, '#', &url, &tag) || url.len == 0 || tag.len == 0 || ms_project_has_control(spec, true))
    return ms_project_fail_spanf(arena, why, "invalid dependency %S; write \"<git url>#<tag or commit>\", for example \"https://github.com/acme/pg.git#v1.0.0\"",
                                 ms_project_quote(arena, spec));
  if (!ms_span_starts_with_text(url, "https://") && !ms_span_starts_with_text(url, "file://"))
    return ms_project_fail_spanf(arena, why, "dependency URL %S must start with https:// (or file:// for a local repository); other git transports are not supported",
                                 ms_project_quote(arena, url));
  size_t unused = 0;
  bool bad = tag.ptr[0] == '-' || tag.ptr[0] == '/' || tag.ptr[tag.len - 1] == '/' || ms_span_find(tag, ms_span_of_text(".."), &unused);
  for (size_t i = 0; !bad && i < tag.len; i++) bad = ms_span_has_byte(ms_span_of_text("~^:?*[\\"), tag.ptr[i]);
  return !bad || ms_project_fail_spanf(arena, why, "dependency tag %S is not a plain tag name or full commit", ms_project_quote(arena, tag));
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
    pieces[at++] = id; start = i + 1;
  }
  *ids = pieces; *count = n;
  return true;
}

static bool parse_ver_nums(MsSpan numbers, uint64_t val[3], uint8_t *parts, uint8_t min_parts) {
  uint8_t n = 0;
  for (size_t start = 0, i = 0; i <= numbers.len; i++) {
    if (i < numbers.len && numbers.ptr[i] != '.') continue;
    if (n == 3 || !parse_uint(ms_span_of(numbers.ptr + start, i - start), &val[n])) return false;
    n++; start = i + 1;
  }
  *parts = n;
  return n >= min_parts;
}

static bool ms_version_parse(MsArena *arena, MsSpan text, MsVersion *out, MsSpan *why) {
  MsSpan numbers = text, pre = {0};
  const bool has_pre = ms_project_split_byte(text, '-', &numbers, &pre);
  uint64_t val[3] = {0}; uint8_t parts = 0; MsVersion v = {0};
  if (!parse_ver_nums(numbers, val, &parts, 3) || (has_pre && !parse_pre(arena, pre, &v.pre, &v.npre)))
    return ms_project_fail_spanf(arena, why, "%S is not a version; write three numbers such as 1.2.3 (a suffix such as -rc.1 is allowed)",
                                 ms_project_quote(arena, text));
  v.major = val[0]; v.minor = val[1]; v.patch = val[2]; *out = v;
  return true;
}

bool ms_version_of_tag(MsArena *arena, MsSpan tag, MsVersion *out) {
  MsSpan unused = {0};
  if (tag.len != 0 && tag.ptr[0] == 'v') tag = ms_span_of(tag.ptr + 1, tag.len - 1);
  return ms_version_parse(arena, tag, out, &unused);
}

MsBucket ms_version_bucket(const MsVersion *v) {
  if (v->major > 0) return (MsBucket){MS_BUCKET_MAJOR, v->major};
  return v->minor > 0 ? (MsBucket){MS_BUCKET_MINOR, v->minor} : (MsBucket){MS_BUCKET_PATCH, v->patch};
}

static int cmp_u64(uint64_t a, uint64_t b) { return a < b ? -1 : a > b; }
int ms_bucket_compare(MsBucket a, MsBucket b) { return a.kind != b.kind ? (a.kind < b.kind ? -1 : 1) : cmp_u64(a.number, b.number); }

int ms_version_compare(const MsVersion *a, const MsVersion *b) {
  const uint64_t av[3] = {a->major, a->minor, a->patch}, bv[3] = {b->major, b->minor, b->patch};
  for (int i = 0; i < 3; i++) { const int c = cmp_u64(av[i], bv[i]); if (c != 0) return c; }
  if (a->npre == 0 || b->npre == 0) return a->npre == b->npre ? 0 : (a->npre == 0 ? 1 : -1);
  for (size_t i = 0; i < a->npre && i < b->npre; i++) {
    uint64_t x = 0, y = 0;
    const bool xn = parse_uint(a->pre[i], &x), yn = parse_uint(b->pre[i], &y);
    const int o = (xn && yn) ? cmp_u64(x, y) : (xn != yn) ? (xn ? -1 : 1) : ms_span_compare(a->pre[i], b->pre[i]);
    if (o != 0) return o;
  }
  return cmp_u64(a->npre, b->npre);
}

static void append_ver_parts(MsStrBuild *out, const MsVersion *v, uint8_t parts) {
  const uint64_t nums[3] = {v->major, v->minor, v->patch};
  for (uint8_t i = 0; i < parts; i++) { if (i != 0) ms_strbuild_append_byte(out, '.'); ms_strbuild_append_u64(out, nums[i]); }
  if (v->npre > 0) {
    ms_strbuild_append_byte(out, '-');
    for (size_t i = 0; i < v->npre; i++) { if (i != 0) ms_strbuild_append_byte(out, '.'); ms_strbuild_append(out, v->pre[i]); }
  }
}

bool ms_requirement_parse(MsArena *arena, MsSpan text, MsRequirement *out, MsSpan *why) {
  static const MsRequirementOp OPS[3] = {MS_REQ_CARET, MS_REQ_TILDE, MS_REQ_EXACT};
  MsRequirement req = {.op = MS_REQ_CARET};
  MsSpan rest = text; size_t op_at = 0;
  if (text.len != 0 && ms_span_find_byte(ms_span_of_text("^~="), text.ptr[0], &op_at)) { req.op = OPS[op_at]; rest = ms_span_of(text.ptr + 1, text.len - 1); }
  MsSpan numbers = rest, pre = {0}; const char *err = NULL; uint64_t val[3] = {0};
  if (ms_project_split_byte(rest, '-', &numbers, &pre) && !parse_pre(arena, pre, &req.ver.pre, &req.ver.npre)) err = "the suffix after - is not a pre-release name";
  else if (!parse_ver_nums(numbers, val, &req.parts, 1)) err = "write one to three numbers such as 1, 1.2 or 1.2.3, with an optional ^, ~ or =";
  else if (req.ver.npre != 0 && req.parts < 3) err = "a pre-release needs all three numbers";
  else if (val[0] == 0 && req.parts < 2) err = "0 alone covers incompatible releases; write 0.4 or 0.4.1";
  else if (val[0] == 0 && req.parts >= 2 && val[1] == 0 && req.parts < 3) err = "0.0 alone covers incompatible releases; write 0.0.3";
  if (err != NULL) return ms_project_fail_spanf(arena, why, "%S is not a version requirement: %s", ms_project_quote(arena, text), err);
  req.ver.major = val[0]; req.ver.minor = val[1]; req.ver.patch = val[2]; *out = req;
  return true;
}

bool ms_requirement_matches(const MsRequirement *r, const MsVersion *v) {
  if ((v->npre != 0 && r->ver.npre == 0) || ms_bucket_compare(ms_version_bucket(v), ms_version_bucket(&r->ver)) != 0) return false;
  const int order = ms_version_compare(v, &r->ver);
  if (order < 0) return false;
  if (r->op == MS_REQ_EXACT) return r->parts == 3 ? order == 0 : r->parts < 2 || v->minor == r->ver.minor;
  if (r->op == MS_REQ_TILDE) return r->parts < 2 || v->minor == r->ver.minor;
  return r->ver.major != 0 || !(r->parts >= 2 && r->ver.minor == 0) || order == 0;
}

/* ---- lock file & package cache ---- */

MsSpan ms_lock_repo_key(MsArena *arena, MsSpan url) {
  size_t at = 0; bool local = false; MsSpan rest = url;
  if (ms_span_find(url, ms_span_of_text("://"), &at)) { local = ms_span_is_text(ms_span_of(url.ptr, at), "file"); rest = ms_span_of(url.ptr + at + 3, url.len - at - 3); }
  else if (ms_span_starts_with_text(url, "git@") && ms_span_find_byte(url, ':', &at)) rest = ms_span_of(url.ptr + at + 1, url.len - at - 1);
  while (rest.len > 0 && rest.ptr[rest.len - 1] == '/') rest.len--;
  if (ms_span_ends_with_text(rest, ".git")) rest.len -= 4;
  if (local) {
    while (rest.len > 0 && rest.ptr[0] == '/') rest = ms_span_of(rest.ptr + 1, rest.len - 1);
    return ms_message_format(arena, "file/%S", rest);
  }
  MsSpan host = {0}, tail = {0};
  return ms_project_split_byte(rest, '/', &host, &tail) ? ms_message_format(arena, "%S/%S", ms_message_lowered(arena, host), tail) : ms_message_lowered(arena, rest);
}

MsSpan ms_lock_copy_id(MsArena *arena, MsSpan url, MsSpan ref) { return ms_message_format(arena, "%S@%S", ms_lock_repo_key(arena, url), ref); }

bool ms_lock_entry_in_bucket(MsArena *arena, const MsLockEntry *e, MsSpan prefix, MsBucket bucket, bool by_spec, MsSpan *ref_out, MsVersion *ver_out) {
  MsSpan url = {0}, ref = {0}; MsVersion v = {0};
  if (!ms_project_split_byte(e->spec, '#', &url, &ref)) return false;
  const MsSpan id = by_spec ? ms_lock_copy_id(arena, url, ref) : e->id;
  if (!ms_span_starts_with(id, prefix) || !ms_version_of_tag(arena, ref, &v) || ms_bucket_compare(ms_version_bucket(&v), bucket) != 0) return false;
  if (ref_out != NULL) *ref_out = ref;
  if (ver_out != NULL) *ver_out = v;
  return true;
}

static bool next_word(MsSpan *rest, MsSpan *word) {
  size_t s = 0;
  while (s < rest->len && rest->ptr[s] <= ' ') s++;
  if (s == rest->len) return false;
  size_t e = s;
  while (e < rest->len && rest->ptr[e] > ' ') e++;
  *word = ms_span_of(rest->ptr + s, e - s); *rest = ms_span_of(rest->ptr + e, rest->len - e);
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
    MsSpan left = {0}, right = {0}, spec = {0}, rev = {0}, hash = {0}, extra = {0}, why = {0}, url = {0}, ref = {0};
    const MsSpan key = ms_project_split_byte(line, '=', &left, &right) ? ms_project_unquote(ms_span_trim(left)) : (MsSpan){0};
    MsSpan value = ms_project_unquote(ms_span_trim(right));
    if (key.len == 0 || ms_project_has_control(key, true) || !next_word(&value, &spec) || !next_word(&value, &rev) ||
        !next_word(&value, &hash) || next_word(&value, &extra) || !ms_span_starts_with_text(hash, "sha256:"))
      return ms_project_fail_spanf(arena, error, "ms.lock line %z is not `\"@name\" = \"url#tag revision sha256:hash\"`; delete ms.lock and run ms install to pin again", number);
    hash = ms_span_of(hash.ptr + 7, hash.len - 7);
    if (!ms_package_is_hex(rev, 40) || !ms_package_is_hex(hash, 64))
      return ms_project_fail_spanf(arena, error, "ms.lock line %z must hold a 40-digit commit and a 64-digit sha256, both lowercase hexadecimal; delete ms.lock and run ms install to pin again", number);
    if (!ms_package_check_spec(arena, spec, &why)) return ms_project_fail_spanf(arena, error, "ms.lock line %z: %S", number, why);
    if (!ms_project_split_byte(spec, '#', &url, &ref)) continue;
    const MsSpan id = ms_lock_copy_id(arena, url, ref);
    if (!ms_span_equal(id, key))
      return ms_project_fail_spanf(arena, error, "ms.lock line %z is keyed %S, but its source is %S; delete ms.lock and run ms install to pin again", number, key, spec);
    if (ms_project_find_key(out->ptr, out->len, sizeof(MsLockEntry), id) != NULL)
      return ms_project_fail_spanf(arena, error, "ms.lock line %z repeats %S; a merge may have kept both sides, so delete ms.lock and run ms install to pin again", number, id);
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
  if (!ms_project_read_file(arena, name, &text, NULL, 0)) return ms_project_fail_spanf(arena, error, "open %S: cannot read it", name);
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
  if (env_span(arena, "HOME", &base)) { base = ms_project_join(arena, base, ms_span_of_text(".cache")); goto done; }
  MsString tmp = ms_temp_dir();
  base = ms_arena_copy(arena, ms_string_span(&tmp));
  ms_string_release(&tmp);
done:
  return ms_project_join(arena, ms_project_join(arena, base, ms_span_of_text("ms")), ms_span_of_text("packages"));
}

MsSpan ms_lock_index_path(MsArena *arena, MsSpan cache, MsSpan hash) { return ms_message_format(arena, "%S.index", ms_project_join(arena, cache, hash)); }

MsSpan ms_lock_hash_index(MsArena *arena, MsSpan index) {
  uint8_t digest[MS_SHA256_HEX_LEN];
  ms_sha256_hex(index, digest);
  return ms_arena_copy(arena, ms_span_of(digest, sizeof digest));
}

MsSpan ms_dependency_describe(MsArena *arena, const MsDependency *dep) {
  if (dep->kind != MS_SOURCE_VERSION) return dep->reference;
  const MsRequirement *r = &dep->requirement;
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, r->op == MS_REQ_CARET ? "^" : r->op == MS_REQ_TILDE ? "~" : "=");
  append_ver_parts(&text, &r->ver, r->parts);
  return ms_message_take_builder(arena, &text);
}

MsSpan ms_version_text(MsArena *arena, const MsVersion *v) {
  MsStrBuild text = ms_strbuild_new();
  append_ver_parts(&text, v, 3);
  return ms_message_take_builder(arena, &text);
}

bool ms_package_check_version(MsArena *arena, MsSpan url, MsSpan ref, const MsManifest *m, MsSpan *error) {
  MsVersion tagged = {0};
  if (!ms_version_of_tag(arena, ref, &tagged) || !m->has_version || ms_version_compare(&tagged, &m->version) == 0) return true;
  const MsSpan hint = tagged.patch > 0 ? ms_message_format(arena, "%z.%z.%z", (size_t)tagged.major, (size_t)tagged.minor, (size_t)(tagged.patch - 1))
                    : tagged.minor > 0 ? ms_message_format(arena, "%z.%z", (size_t)tagged.major, (size_t)(tagged.minor - 1))
                                       : ms_message_format(arena, "%z", (size_t)(tagged.major > 0 ? tagged.major - 1 : 0));
  return ms_project_fail_spanf(arena, error, "package tag %S of %S holds ms.toml version %S, not %S; ask the author to fix the tag, or require an earlier version such as =%S",
                               ref, url, ms_version_text(arena, &m->version), ms_version_text(arena, &tagged), hint);
}
