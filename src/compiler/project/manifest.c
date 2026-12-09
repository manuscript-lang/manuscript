/* compiler/project/manifest.c: ms.toml subset parser, surgical edits (`ms add`/`ms remove`), and manifest validation. */
#include "compiler/project/project_internal.h"

#include "base/chars.h"
#include "base/file.h"
#include "base/path.h"

/* ---- TOML subset parser ---- */

typedef struct TomlTable { MsSpan name; MsPos at; } TomlTable;
typedef enum TomlKind { TOML_OTHER, TOML_STRING, TOML_ARRAY, TOML_TABLE } TomlKind;
typedef struct TomlValue { MsSpan key, text; bool is_string; MsPos at; } TomlValue;
typedef struct TomlEntry {
  int32_t table;
  MsSpan key, text;
  TomlKind kind;
  size_t first, count;
  MsPos key_at, value_at;
} TomlEntry;

MS_LIST_DEFINE(TomlTableList, toml_table_list, TomlTable)
MS_LIST_DEFINE(TomlEntryList, toml_entry_list, TomlEntry)
MS_LIST_DEFINE(TomlValueList, toml_value_list, TomlValue)

typedef struct TomlDocument { TomlTableList tables; TomlEntryList entries; TomlValueList values; } TomlDocument;

typedef struct Scanner {
  MsArena *arena;
  MsSpan text;
  size_t bom, at, resume, pos_offset, pos_line_start;
  uint32_t pos_line;
  TomlDocument *document;
  int64_t open; /* `[dependencies."name"]` table entry, or -1 */
  MsPos error_at;
  MsSpan error_text;
} Scanner;

static MsPos position_at(Scanner *s, size_t offset) {
  if (s->pos_line == 0 || offset < s->pos_offset) {
    s->pos_offset = 0;
    s->pos_line = 1;
    s->pos_line_start = 0;
  }
  const size_t limit = offset < s->text.len ? offset : s->text.len;
  for (size_t i = s->pos_offset; i < limit; i++) {
    if (s->text.ptr[i] == '\n') { s->pos_line++; s->pos_line_start = i + 1; }
  }
  s->pos_offset = limit;
  return (MsPos){.offset = (uint32_t)(offset + s->bom), .line = s->pos_line,
                 .column = (uint32_t)(offset - s->pos_line_start + 1)};
}

static size_t line_end_of(const Scanner *s, size_t at) {
  size_t rel = 0;
  return ms_span_find_byte(ms_span_of(s->text.ptr + at, s->text.len - at), '\n', &rel) ? at + rel : s->text.len;
}

static size_t line_stop(MsSpan t, size_t start, size_t end) {
  return end > start && t.ptr[end - 1] == '\r' ? end - 1 : end;
}

static bool fail_toml(Scanner *s, size_t offset, const char *message) {
  s->error_at = position_at(s, offset);
  s->error_text = ms_message_format(s->arena, "invalid ms.toml: %s", message);
  return false;
}

static size_t skip_ws(const Scanner *s, size_t at, size_t end, bool lines) {
  while (at < end) {
    const uint8_t c = s->text.ptr[at];
    if (ms_ascii_is_blank(c) || (lines && (c == '\n' || c == '\r'))) at++;
    else if (lines && c == '#') at = line_end_of(s, at);
    else break;
  }
  return at;
}

static bool only_comment(const Scanner *s, size_t at, size_t end) {
  at = skip_ws(s, at, end, false);
  return at == end || s->text.ptr[at] == '#';
}

static size_t read_string(Scanner *s, size_t at, size_t end, MsSpan *value) {
  static const char FROM[] = "btnfr\"\\", TO[] = "\b\t\n\f\r\"\\";
  const uint8_t quote = s->text.ptr[at];
  MsStrBuild out = ms_strbuild_new();
  size_t i = at + 1;
  while (i < end && s->text.ptr[i] != quote) {
    if (quote == '"' && s->text.ptr[i] == '\\') {
      size_t k = 0;
      if (++i >= s->text.len || !ms_span_find_byte(ms_span_of_text(FROM), s->text.ptr[i], &k)) {
        ms_strbuild_free(&out);
        (void)fail_toml(s, at, "unsupported escape in a string");
        return 0;
      }
      ms_strbuild_append_byte(&out, (uint8_t)TO[k]);
      i++;
      continue;
    }
    ms_strbuild_append_byte(&out, s->text.ptr[i++]);
  }
  if (i >= end) { ms_strbuild_free(&out); (void)fail_toml(s, at, "unterminated string"); return 0; }
  *value = ms_message_take_builder(s->arena, &out);
  return i + 1;
}

static bool read_key(Scanner *s, size_t *at, size_t end, MsSpan *key) {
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
    out->is_string = true;
    *at = after;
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
  out->text = ms_arena_copy(s->arena, ms_span_of(s->text.ptr + start, stop - start));
  *at = i;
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
    toml_value_list_push(&s->document->values, val);
    entry->count++;
    i = skip_ws(s, i, end, !is_table);
    if (i < end && s->text.ptr[i] == ',') i = skip_ws(s, i + 1, end, !is_table);
    else if (i >= end || s->text.ptr[i] != closer) {
      return fail_toml(s, i, is_table ? "expected `,` or `}` in an inline table" : "expected `,` or `]` in an array");
    }
  }
  if (i >= end) return fail_toml(s, at, is_table ? "unterminated inline table" : "unterminated array");
  entry->text = ms_arena_copy(s->arena, ms_span_of(s->text.ptr + at, i + 1 - at));
  *after = i + 1;
  return true;
}

static int64_t find_doc_entry(const TomlDocument *doc, int32_t table, MsSpan key) {
  for (size_t i = 0; i < doc->entries.len; i++) {
    if (doc->entries.ptr[i].table == table && ms_span_equal(doc->entries.ptr[i].key, key)) return (int64_t)i;
  }
  return -1;
}

static int32_t find_table_name(const TomlDocument *doc, MsSpan name) {
  const TomlTable *hit = ms_project_find_key(doc->tables.ptr, doc->tables.len, sizeof(TomlTable), name);
  return hit != NULL ? (int32_t)(hit - doc->tables.ptr) : -1;
}

static int64_t table_entry(Scanner *s, int32_t table, MsSpan key, MsPos key_at) {
  const int64_t hit = find_doc_entry(s->document, table, key);
  if (hit >= 0) return s->document->entries.ptr[hit].kind == TOML_TABLE ? hit : -1;
  toml_entry_list_push(&s->document->entries,
                       (TomlEntry){.table = table, .key = key, .kind = TOML_TABLE, .key_at = key_at,
                                   .value_at = key_at, .first = s->document->values.len});
  return (int64_t)s->document->entries.len - 1;
}

static bool add_field(Scanner *s, int64_t index, size_t at, size_t end) {
  TomlValue field = {0};
  if (!read_kv(s, &at, end, 0, &field)) return false;
  if (!only_comment(s, at, end)) return fail_toml(s, at, "unexpected content after a value");
  TomlEntryList *entries = &s->document->entries;
  TomlValueList *values = &s->document->values;
  const size_t first = entries->ptr[index].first, count = entries->ptr[index].count;
  if (ms_project_find_key(values->ptr + first, count, sizeof(TomlValue), field.key) != NULL) {
    return fail_toml(s, field.at.offset - s->bom, "duplicate key");
  }
  if (count > 0 && first + count != values->len) {
    const size_t moved = values->len;
    for (size_t i = 0; i < count; i++) toml_value_list_push(values, values->ptr[first + i]);
    entries->ptr[index].first = moved;
  }
  toml_value_list_push(values, field);
  entries->ptr[index].count++;
  return true;
}

static bool read_header(Scanner *s, size_t at, size_t end) {
  size_t rel = 0;
  if (!ms_span_find_byte(ms_span_of(s->text.ptr + at + 1, end - at - 1), ']', &rel) || s->text.ptr[at + 1] == '[') {
    return fail_toml(s, at, "unsupported table header");
  }
  const size_t close = at + 1 + rel;
  if (!only_comment(s, close + 1, end)) return fail_toml(s, close + 1, "unexpected content after a table header");
  const MsSpan name = ms_span_of(s->text.ptr + at + 1, rel);
  s->open = -1;
  if (ms_span_starts_with_text(name, "dependencies.")) {
    size_t i = at + sizeof("[dependencies.") - 1;
    MsSpan key = {0};
    if (!read_key(s, &i, close, &key)) return false;
    if (i != close) return fail_toml(s, at, "unsupported table header");
    int32_t table = find_table_name(s->document, ms_span_of_text("dependencies"));
    if (table < 0) {
      toml_table_list_push(&s->document->tables, (TomlTable){.name = ms_span_of_text("dependencies"), .at = position_at(s, at)});
      table = (int32_t)s->document->tables.len - 1;
    }
    if (find_doc_entry(s->document, table, key) >= 0) return fail_toml(s, at, "duplicate key");
    s->open = table_entry(s, table, key, position_at(s, at));
    return true;
  }
  if (find_table_name(s->document, name) >= 0) return fail_toml(s, at, "duplicate key");
  toml_table_list_push(&s->document->tables, (TomlTable){.name = ms_arena_copy(s->arena, name), .at = position_at(s, at)});
  return true;
}

static bool read_value(Scanner *s, size_t at, size_t end, TomlEntry *entry) {
  entry->value_at = position_at(s, at);
  if (at >= end) return fail_toml(s, at, "expected a value");
  const uint8_t first = s->text.ptr[at];
  size_t after = end;
  if (first == '"' || first == '\'') {
    if (at + 2 < end && s->text.ptr[at + 1] == first && s->text.ptr[at + 2] == first) {
      return fail_toml(s, at, "multi-line strings are not supported");
    }
    after = read_string(s, at, end, &entry->text);
    if (after == 0) return false;
    entry->kind = TOML_STRING;
  } else if (first == '[' || first == '{') {
    if (!read_bracketed(s, at, first == '{', entry, &after)) return false;
  } else {
    uint8_t quote = 0;
    size_t i = at;
    for (; i < end; i++) {
      const uint8_t c = s->text.ptr[i];
      if (quote != 0) { i += (quote == '"' && c == '\\') ? 1 : 0; quote = (c == quote) ? 0 : quote; }
      else if (c == '"' || c == '\'') quote = c;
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

static bool toml_parse(MsArena *arena, MsSpan text, size_t bom, TomlDocument *out, MsPos *error_at, MsSpan *error_text) {
  _Static_assert(offsetof(TomlTable, name) == 0 && offsetof(TomlValue, key) == 0, "key must be at offset 0");
  Scanner s = {.arena = arena, .text = text, .bom = bom, .document = out, .open = -1};
  while (s.at <= text.len) {
    const size_t end = line_end_of(&s, s.at), stop = line_stop(text, s.at, end), at = skip_ws(&s, s.at, stop, false);
    s.resume = end + 1;
    if (at < stop && text.ptr[at] != '#' && !(text.ptr[at] == '[' ? read_header(&s, at, stop) : read_assignment(&s, at, stop))) {
      *error_at = s.error_at;
      *error_text = s.error_text;
      return false;
    }
    s.at = s.resume;
  }
  return true;
}

static void toml_free(TomlDocument *document) {
  toml_table_list_free(&document->tables);
  toml_entry_list_free(&document->entries);
  toml_value_list_free(&document->values);
}

/* ---- manifest validation ---- */

typedef struct Reader { MsArena *arena; MsManifest *out; const TomlDocument *document; MsProjectError *error; } Reader;
typedef struct ListKind { const char *noun, *plural, *example, *sample; bool spaces; } ListKind;

static const ListKind EFFECT_LIST = {"effect", "effects", "[\"std.net.*\", \"std.fs.read\"]", "\"std.net.*\"", false};
static const ListKind LINK_LIST = {"file", "files", "[\"native/libgreet.a\"]", "\"native/libgreet.a\"", true};
static const ListKind MEMBER_LIST = {"member", "members", "[\"app\", \"libs/*\"]", "\"app\"", true};

static bool fail_at(Reader *r, MsPos at, MsSpan message) {
  *r->error = (MsProjectError){.kind = MS_PERR_MANIFEST, .file = r->out->file, .position = at, .message = message};
  return false;
}

#define failf(r, at, ...) fail_at(r, at, ms_message_format((r)->arena, __VA_ARGS__))

static bool fail_prefixed(Reader *r, MsPos at, MsSpan prefix, MsSpan why) {
  return failf(r, at, "%S: %S", prefix, why);
}

static const TomlEntry *find_entry(const Reader *r, const char *table, MsSpan key) {
  const int32_t t = find_table_name(r->document, ms_span_of_text(table));
  const int64_t hit = t < 0 ? -1 : find_doc_entry(r->document, t, key);
  return hit < 0 ? NULL : &r->document->entries.ptr[hit];
}

static size_t find_name(MsSpan key, const char *const *names, size_t n) {
  for (size_t k = 0; k < n; k++) if (ms_span_is_text(key, names[k])) return k;
  return n;
}

static bool string_list(Reader *r, const TomlEntry *entry, MsSpan prefix, const ListKind *kind, const MsSpan **out,
                        size_t *count) {
  if (entry->kind != TOML_ARRAY) {
    return fail_prefixed(r, entry->value_at, prefix, ms_message_format(r->arena, "%s are a list of strings: %s", kind->plural, kind->example));
  }
  MsSpan *items = MS_ARENA_NEW_ARRAY(r->arena, MsSpan, entry->count == 0 ? 1 : entry->count);
  for (size_t i = 0; i < entry->count; i++) {
    const TomlValue *el = &r->document->values.ptr[entry->first + i];
    MsSpan why = {0};
    if (!el->is_string) why = ms_message_format(r->arena, "%s are a list of strings: %s", kind->plural, kind->example);
    else if (el->text.len == 0 || ms_project_has_control(el->text, !kind->spaces)) {
      why = ms_message_format(r->arena,
                              kind->spaces ? "invalid %s %S; write one directory per string, such as %s"
                                           : "invalid %s %S; write one pattern per string, such as %s",
                              kind->noun, ms_project_quote(r->arena, el->text), kind->sample);
    } else if (ms_project_span_in(items, i, el->text)) {
      why = ms_message_format(r->arena, "%s %S is listed twice; remove one", kind->noun, el->text);
    }
    if (why.len != 0) return fail_prefixed(r, entry->value_at, prefix, why);
    items[i] = el->text;
  }
  *out = items;
  *count = entry->count;
  return true;
}

static bool check_package_name(Reader *r, const TomlEntry *entry) {
  return (ms_project_valid_alias(entry->key) && !ms_span_is_text(entry->key, "@std")) ||
         failf(r, entry->key_at,
               "invalid or reserved package name %S; names look like @pg (start with "
               "@, letters/digits/underscore) and cannot be @std",
               entry->key);
}

static const char *const DEPENDENCY_SHAPE =
    "write { url = \"https://github.com/acme/pg.git\", version = \"1.0\" }, or tag = \"v1.0.0\" or sha = "
    "\"<40-digit commit>\" in place of version";

enum { F_URL = 1u << 0, F_TAG = 1u << 1, F_SHA = 1u << 2, F_VER = 1u << 3, F_PATH = 1u << 4 };

static bool dep_fail(Reader *r, const TomlEntry *entry, MsSpan why) {
  return fail_prefixed(r, entry->value_at, ms_message_format(r->arena, "dependency %S", entry->key), why);
}

static bool dep_shaped(Reader *r, const TomlEntry *entry, MsSpan head, const char *middle) {
  return dep_fail(r, entry, ms_message_format(r->arena, "%S%s%s", head, middle, DEPENDENCY_SHAPE));
}

static bool read_dependency(Reader *r, const TomlEntry *entry) {
  static const char *const FNAMES[] = {"url", "tag", "sha", "version", "path"};
  if (entry->kind != TOML_TABLE) return dep_shaped(r, entry, ms_span_of_text("a dependency is a table"), "; ");
  MsSpan why = {0}, vals[5] = {0};
  uint8_t has = 0;
  for (size_t i = 0; i < entry->count; i++) {
    const TomlValue *field = &r->document->values.ptr[entry->first + i];
    if (!field->is_string) return dep_shaped(r, entry, field->key, " must be a string; ");
    const size_t k = find_name(field->key, FNAMES, 5);
    if (k == 5) {
      return dep_fail(r, entry, ms_message_format(r->arena,
                      "unknown field %S; a dependency has url and one of version, tag or sha, or only path", field->key));
    }
    has |= (uint8_t)(1u << k);
    vals[k] = field->text;
  }
  if ((has & F_PATH) != 0) {
    MsSpan real = {0};
    MsProjectError cause = {0};
    if ((has & ~F_PATH) != 0 || vals[4].len == 0) return dep_fail(r, entry, ms_span_of_text("a path dependency has only path = \"../member\""));
    if (!ms_project_real_path(r->arena, ms_project_join(r->arena, r->out->root, vals[4]), &real, &cause)) {
      return dep_fail(r, entry, ms_message_format(r->arena, "path %S cannot be resolved: %S",
                      ms_project_quote(r->arena, vals[4]), ms_project_error_text(r->arena, &cause)));
    }
    manifest_name_list_push(&r->out->path_dependencies, (MsManifestName){.name = entry->key, .target = real});
    return true;
  }
  if ((has & F_URL) == 0) return dep_shaped(r, entry, ms_span_of_text("url is missing"), "; ");
  if (((has & F_VER) != 0) + ((has & F_TAG) != 0) + ((has & F_SHA) != 0) != 1) {
    return dep_shaped(r, entry, ms_span_of_text("name exactly one of version, tag and sha"), "; ");
  }
  MsDependency found = {.name = entry->key, .url = vals[0]};
  if ((has & F_VER) != 0) {
    found.kind = MS_SOURCE_VERSION;
    if (!ms_requirement_parse(r->arena, vals[3], &found.requirement, &why)) return dep_fail(r, entry, why);
  } else if ((has & F_TAG) != 0) {
    found.kind = MS_SOURCE_TAG;
    found.reference = vals[1];
  } else {
    found.kind = MS_SOURCE_SHA;
    found.reference = vals[2];
    if (!ms_package_is_hex(vals[2], 40)) return dep_fail(r, entry, ms_span_of_text("sha must be the full 40-digit lowercase commit"));
  }
  const MsSpan spec = ms_message_format(r->arena, "%S#%S", found.url,
                                        found.kind == MS_SOURCE_VERSION ? ms_span_of_text("v0.0.0") : found.reference);
  if (!ms_package_check_spec(r->arena, spec, &why)) return dep_fail(r, entry, why);
  dependency_list_push(&r->out->dependencies, found);
  return true;
}

static bool text_value(Reader *r, const TomlEntry *entry, MsSpan *value) {
  if (entry->kind != TOML_STRING) {
    return failf(r, entry->value_at, "%S must be a string; write %S = \"%S\"", entry->key, entry->key, ms_project_unquote(entry->text));
  }
  if (ms_project_has_control(entry->text, false)) {
    return failf(r, entry->value_at, "manifest value for %S contains a NUL or control character; remove it", entry->key);
  }
  *value = entry->text;
  return true;
}

typedef enum SectionKind {
  SEC_PROJECT, SEC_ALIASES, SEC_EMBED, SEC_DEPENDENCIES, SEC_EFFECTS, SEC_WORKSPACE, SEC_LINK, SEC_LINK_OTHER,
  SEC_LINT, SEC_LINT_RULES, SEC_LINT_LIMITS, SEC_UNKNOWN
} SectionKind;

static SectionKind classify_table(MsSpan name) {
  static const struct { const char *name; SectionKind kind; } KNOWN[] = {
      {"project", SEC_PROJECT}, {"aliases", SEC_ALIASES}, {"embed", SEC_EMBED}, {"dependencies", SEC_DEPENDENCIES},
      {"effects", SEC_EFFECTS}, {"workspace", SEC_WORKSPACE}, {"link", SEC_LINK}, {"link." MS_PROJECT_HOST_OS, SEC_LINK},
      {"lint", SEC_LINT}, {"lint.rules", SEC_LINT_RULES}, {"lint.limits", SEC_LINT_LIMITS},
      {"link.linux", SEC_LINK_OTHER}, {"link.macos", SEC_LINK_OTHER}, {"link.windows", SEC_LINK_OTHER},
  };
  for (size_t i = 0; i < MS_COUNT_OF(KNOWN); i++) if (ms_span_is_text(name, KNOWN[i].name)) return KNOWN[i].kind;
  return SEC_UNKNOWN;
}

static bool project_entry(Reader *r, const TomlEntry *entry) {
  static const char *const KEYS[] = {"name", "source", "entry", "version", "effects"};
  const size_t k = find_name(entry->key, KEYS, MS_COUNT_OF(KEYS));
  if (k == MS_COUNT_OF(KEYS)) {
    return failf(r, entry->key_at, "unknown project key %S; [project] accepts name, source, entry, version, and effects", entry->key);
  }
  if (k == 4) return string_list(r, entry, ms_span_of_text("effects"), &EFFECT_LIST, &r->out->effects, &r->out->neffects);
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
    if (embed) {
      return failf(r, entry->key_at,
                   "invalid or reserved embed name %S; embed names look like @assets (start with @, "
                   "letters/digits/underscore) and cannot be @std", key);
    }
    const MsSpan candidate = ms_message_format(r->arena, "@%S", key);
    const MsSpan hint = !ms_span_is_text(key, "std") && ms_project_valid_alias(candidate)
                            ? ms_message_format(r->arena, " (did you mean %S?)", candidate) : (MsSpan){0};
    return failf(r, entry->key_at,
                 "invalid or reserved alias %S%S; aliases look like @lib (start with @, "
                 "letters/digits/underscore), cannot be @std, and must map to a path, not another alias", key, hint);
  }
  MsSpan value = {0};
  if (!text_value(r, entry, &value)) return false;
  if (value.len > 0 && value.ptr[0] == '@') {
    return failf(r, entry->value_at,
                 embed ? "invalid embed target %S; map it to a project-local directory, not an alias"
                       : "invalid alias target %S; map it to a project-local path, not another alias", value);
  }
  manifest_name_list_push(embed ? &r->out->embeds : &r->out->aliases, (MsManifestName){.name = key, .target = value});
  return true;
}

static bool lint_entry(Reader *r, SectionKind sec, const TomlEntry *entry) {
  MsLintConfig *lint = &r->out->lint;
  const MsSpan key = entry->key, value = entry->text;
  if (sec == SEC_LINT) {
    if (!ms_span_is_text(key, "deny_warnings")) return failf(r, entry->key_at, "unknown lint key %S; [lint] accepts deny_warnings", key);
    if (entry->kind != TOML_OTHER || !(ms_span_is_text(value, "true") || ms_span_is_text(value, "false"))) {
      return failf(r, entry->value_at, "deny_warnings must be true or false");
    }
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
  if (limit == MS_LIMIT_COUNT) {
    return failf(r, entry->key_at, "unknown lint limit %S; [lint.limits] accepts project_lines, file_lines, function_lines, parameters, nesting_depth, cyclomatic and cognitive", key);
  }
  uint64_t number = 0;
  bool digits = entry->kind == TOML_OTHER && value.len > 0 && value.len <= 9;
  for (size_t i = 0; digits && i < value.len; i++) {
    digits = value.ptr[i] >= '0' && value.ptr[i] <= '9';
    number = number * 10 + (uint64_t)(value.ptr[i] - '0');
  }
  if (!digits || number == 0) return failf(r, entry->value_at, "%S must be a whole number of at least 1", key);
  lint->limits[limit] = (uint32_t)number;
  return true;
}

static bool section_entry(Reader *r, SectionKind sec, const TomlEntry *entry) {
  const MsSpan *items = NULL;
  size_t count = 0;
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
  if (!ms_span_is_text(entry->key, "files")) {
    return failf(r, entry->key_at, "unknown link key %S; [link] and [link.linux], [link.macos], [link.windows] accept files", entry->key);
  }
  if (!string_list(r, entry, ms_span_of_text("files"), &LINK_LIST, &items, &count)) return false;
  for (size_t i = 0; sec == SEC_LINK && i < count; i++) link_file_list_push(&r->out->link_files, (MsLinkFile){.path = items[i], .at = entry->value_at});
  return true;
}

static bool read_tables(Reader *r) {
  const TomlEntryList *entries = &r->document->entries;
  if (entries->len > 0 && entries->ptr[0].table < 0) {
    return failf(r, ((MsPos){.line = 1, .column = 1}),
                 "invalid manifest assignment; %S is not a table, so put it under a [project] table "
                 "header: ms.toml starts with [project] and name = \"app\" and source = \"src\" under it", entries->ptr[0].key);
  }
  for (size_t t = 0; t < r->document->tables.len; t++) {
    const TomlTable *table = &r->document->tables.ptr[t];
    const SectionKind sec = classify_table(table->name);
    if (sec == SEC_UNKNOWN) {
      return failf(r, table->at,
                   "unsupported manifest table [%S]; ms.toml supports only [project], [workspace], "
                   "[aliases], [embed], [dependencies], [effects], [lint] and [link]: %s", table->name,
                   ms_span_is_text(table->name, "package") ? "rename it to [project] with name, source, and entry" : "ms.toml has no other tables");
    }
    r->out->is_workspace = r->out->is_workspace || sec == SEC_WORKSPACE;
    if (sec == SEC_PROJECT) r->out->location = table->at;
    for (size_t i = 0; i < entries->len; i++) {
      if (entries->ptr[i].table == (int32_t)t && !section_entry(r, sec, &entries->ptr[i])) return false;
    }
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
      if (ms_manifest_find(&m->aliases, name, &unused) || ms_manifest_find(&m->embeds, name, &unused)) {
        return failf(r, find_entry(r, "dependencies", name)->key_at,
                     "%S is declared in [dependencies] and also as an alias or embed; rename one so an import names a single thing", name);
      }
    }
  }
  for (size_t i = 0; i < m->allowed_effects.len; i++) {
    const MsSpan name = m->allowed_effects.ptr[i].name;
    if (ms_project_find_key(m->dependencies.ptr, m->dependencies.len, sizeof(MsDependency), name) == NULL &&
        ms_project_find_key(m->path_dependencies.ptr, m->path_dependencies.len, sizeof(MsManifestName), name) == NULL) {
      return failf(r, find_entry(r, "effects", name)->key_at,
                   "[effects] names %S, which is not under [dependencies]; remove it or add the dependency", name);
    }
  }
  return true;
}

static MsSpan manifest_path_message(Reader *r, const MsProjectError *cause) {
  const MsSpan message = ms_project_explain(r->arena, cause, (MsSpan){0}, true);
  size_t at = 0;
  if (!ms_span_find(message, ms_span_of_text("; check the path, pass a .ms file"), &at)) return message;
  MsSpan head = ms_span_of(message.ptr, at);
  const MsSpan missing = ms_span_of_text("file not found:");
  const bool is_missing = ms_span_starts_with(head, missing);
  if (is_missing) head = ms_span_of(head.ptr + missing.len, head.len - missing.len);
  return ms_message_format(r->arena, "%s%S; this path comes from ms.toml, so create it or correct the value there",
                           is_missing ? "path does not exist:" : "", head);
}

static bool resolve_proj(Reader *r, MsPos at, MsSpan *target) {
  MsProjectError cause = {0};
  return ms_project_source_path(r->arena, r->out->root, *target, NULL, target, &cause) ||
         fail_at(r, at, manifest_path_message(r, &cause));
}

static bool resolve_named(Reader *r, MsPos at, MsSpan name, MsSpan *target, const char *fmt) {
  MsProjectError cause = {0};
  return ms_project_source_path(r->arena, r->out->root, *target, NULL, target, &cause) ||
         failf(r, at, fmt, name, ms_project_error_text(r->arena, &cause));
}

static bool check_project(Reader *r) {
  MsManifest *m = r->out;
  if (m->is_workspace) {
    const TomlEntry *extra = NULL;
    bool has_proj = false;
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
    if (!has_proj) {
      return extra == NULL || failf(r, extra->key_at,
                                    "a workspace root without [project] holds only [workspace]; move [%S] into a member or add a [project] table",
                                    r->document->tables.ptr[extra->table].name);
    }
  }
  if (m->name.len == 0 || m->source.len == 0) {
    const char *missing = (m->name.len == 0 && m->source.len == 0) ? "name, source" : m->name.len == 0 ? "name" : "source";
    return failf(r, m->location, "[project] requires name and source; missing: %s, e.g. name = \"app\", "
                 "source = \"src\" (add entry = \"src/main.ms\" for an executable)", missing);
  }
  const TomlEntry *src_e = find_entry(r, "project", ms_span_of_text("source"));
  if (!resolve_proj(r, src_e->value_at, &m->source)) return false;
  if (!ms_dir_exists(m->source)) {
    return failf(r, src_e->value_at, "project source must be an existing directory; %S does not exist or is not a directory, "
                 "so create it or fix source in [project]", ms_project_quote(r->arena, m->source));
  }
  const TomlEntry *ent_e = find_entry(r, "project", ms_span_of_text("entry"));
  if (ent_e != NULL) {
    if (m->entry.len == 0) {
      return fail_at(r, ent_e->value_at, ms_span_of_text("project entry cannot be empty; omit entry for a library or set it to a .ms file such as \"src/main.ms\""));
    }
    if (!resolve_proj(r, ent_e->value_at, &m->entry)) return false;
    if (!ms_span_is_text(ms_path_ext(m->entry), ".ms")) {
      return fail_at(r, ent_e->value_at, ms_span_of_text("entry requires .ms extension; set entry to a .ms file such as \"src/main.ms\""));
    }
    if (!ms_file_is_regular(m->entry)) {
      return failf(r, ent_e->value_at, "project entry must be an existing regular file; create %S or fix entry in [project]", m->entry);
    }
  }
  for (size_t i = 0; i < m->aliases.len; i++) {
    MsManifestName *a = &m->aliases.ptr[i];
    if (!resolve_named(r, find_entry(r, "aliases", a->name)->value_at, a->name, &a->target,
                       "alias %S target cannot be resolved: %S; an alias points at a file or directory inside "
                       "this project root; to use code from another repository, add it under [dependencies]")) return false;
  }
  if (!manifest_check_packages(r)) return false;
  MsSpan unused = {0};
  for (size_t i = 0; i < m->embeds.len; i++) {
    MsManifestName *e = &m->embeds.ptr[i];
    const TomlEntry *entry = find_entry(r, "embed", e->name);
    if (ms_manifest_find(&m->aliases, e->name, &unused)) {
      return failf(r, entry->key_at, "%S is declared in both [aliases] and [embed]; rename one so an import names a single thing", e->name);
    }
    if (!resolve_named(r, entry->value_at, e->name, &e->target,
                       "embed %S target cannot be resolved: %S; keep embedded directories inside the project root")) return false;
    if (!ms_dir_exists(e->target)) {
      return failf(r, entry->value_at, "embed %S must name an existing directory; %S is not one, so create it or fix the path in [embed]",
                   e->name, ms_project_quote(r->arena, e->target));
    }
  }
  for (size_t i = 0; i < m->link_files.len; i++) {
    MsLinkFile *f = &m->link_files.ptr[i];
    if (!resolve_named(r, f->at, f->path, &f->path, "link file %S cannot be resolved: %S; [link] names native files inside "
                       "this project root, so create it or fix the path")) return false;
    if (!ms_file_is_regular(f->path)) return failf(r, f->at, "link file %S is not a file; build it first or fix the path in [link]", f->path);
  }
  return true;
}

bool ms_manifest_read(MsArena *arena, MsSpan filename, MsManifest *out, MsProjectError *error) {
  _Static_assert(offsetof(MsDependency, name) == 0 && offsetof(MsManifestName, name) == 0 &&
                     offsetof(MsAllowedEffects, name) == 0, "name must be at offset 0");
  *out = (MsManifest){.location = {.offset = 0, .line = 1, .column = 1}, .file = ms_path_file_name(filename),
                      .lint = ms_lint_config_default()};
  if (!ms_project_real_parent(arena, filename, &out->root, error) ||
      !ms_project_read_file(arena, filename, &out->configuration, error, 0)) return false;
  size_t bom = 0;
  const MsSpan stripped = ms_project_strip_bom(out->configuration, &bom);
  TomlDocument doc = {0};
  Reader reader = {.arena = arena, .out = out, .document = &doc, .error = error};
  MsPos at = {0};
  MsSpan msg = {0};
  bool ok = (toml_parse(arena, stripped, bom, &doc, &at, &msg) || fail_at(&reader, at, msg)) && read_tables(&reader);
  ms_project_sort_spans(out->dependencies.ptr, out->dependencies.len, sizeof(MsDependency));
  ms_project_sort_spans(out->path_dependencies.ptr, out->path_dependencies.len, sizeof(MsManifestName));
  ms_project_sort_spans(out->allowed_effects.ptr, out->allowed_effects.len, sizeof(MsAllowedEffects));
  out->lint.rules = out->lint_settings.ptr;
  out->lint.rule_count = out->lint_settings.len;
  ok = ok && check_project(&reader);
  toml_free(&doc);
  return ok;
}

/* ---- surgical manifest edits (`ms add` and `ms remove`) ---- */

typedef struct Lines { MsSpan text; size_t *starts; size_t count; bool crlf; } Lines;
typedef struct Items { size_t header, keys, *bound, *entry; } Items;

static size_t line_off(const Lines *lines, size_t line) { return line < lines->count ? lines->starts[line] : lines->text.len; }

static bool blank_or_comment(const Lines *lines, size_t line) {
  size_t at = lines->starts[line], end = line_off(lines, line + 1);
  while (at < end && (lines->text.ptr[at] == ' ' || lines->text.ptr[at] == '\t' || lines->text.ptr[at] == '\n')) at++;
  return at == end || lines->text.ptr[at] == '#';
}

static size_t prefix_start(const Lines *lines, size_t line, size_t floor) {
  while (line > floor && blank_or_comment(lines, line - 1)) line--;
  return line;
}

static bool edit_begin(MsArena *arena, MsSpan text, Lines *lines, TomlDocument *doc, MsSpan *error) {
  const MsSpan clean = ms_project_strip_bom(text, NULL);
  MsStrBuild out = ms_strbuild_new();
  for (size_t i = 0; i < clean.len; i++) {
    if (clean.ptr[i] == '\r' && i + 1 < clean.len && clean.ptr[i + 1] == '\n') lines->crlf = true;
    else ms_strbuild_append_byte(&out, clean.ptr[i]);
  }
  lines->text = ms_message_take_builder(arena, &out);
  size_t count = 1;
  for (size_t i = 0; i + 1 < lines->text.len; i++) count += lines->text.ptr[i] == '\n';
  lines->starts = MS_ARENA_NEW_ARRAY(arena, size_t, count);
  lines->count = lines->text.len == 0 ? 0 : count;
  for (size_t i = 0, line = 0; i < lines->text.len; i++) if (i == 0 || lines->text.ptr[i - 1] == '\n') lines->starts[line++] = i;
  MsPos at = {0};
  MsSpan message = {0};
  if (!toml_parse(arena, lines->text, 0, doc, &at, &message)) {
    toml_free(doc);
    return ms_project_fail_spanf(arena, error, "ms.toml is not valid TOML: %S", message);
  }
  return true;
}

static MsSpan edit_finish(MsArena *arena, const Lines *lines, TomlDocument *doc, MsStrBuild *edited) {
  MsSpan result = ms_strbuild_span(edited);
  if (lines->crlf) {
    MsStrBuild out = ms_strbuild_new();
    for (size_t i = 0; i < result.len; i++) {
      if (result.ptr[i] == '\n') ms_strbuild_append_byte(&out, '\r');
      ms_strbuild_append_byte(&out, result.ptr[i]);
    }
    result = ms_message_take_builder(arena, &out);
  } else {
    result = ms_arena_copy(arena, result);
  }
  ms_strbuild_free(edited);
  toml_free(doc);
  return result;
}

static bool table_items(MsArena *arena, const Lines *lines, const TomlDocument *doc, const char *name, MsSpan find,
                        Items *items, size_t *found_out) {
  if (found_out != NULL) *found_out = 0;
  const int32_t index = find_table_name(doc, ms_span_of_text(name));
  if (index < 0) return false;
  *items = (Items){.header = doc->tables.ptr[index].at.line - 1,
                   .entry = MS_ARENA_NEW_ARRAY(arena, size_t, doc->entries.len + 1),
                   .bound = MS_ARENA_NEW_ARRAY(arena, size_t, doc->entries.len + 2)};
  for (size_t i = 0; i < doc->entries.len; i++) {
    if (doc->entries.ptr[i].table != index) continue;
    items->entry[items->keys++] = i;
    if (found_out != NULL && ms_span_equal(doc->entries.ptr[i].key, find)) *found_out = items->keys;
  }
  size_t end = lines->count;
  if ((size_t)index + 1 < doc->tables.len) end = prefix_start(lines, doc->tables.ptr[index + 1].at.line - 1, items->header + 1);
  else while (end > items->header + 1 && blank_or_comment(lines, end - 1)) end--;
  items->bound[0] = prefix_start(lines, items->header, 0);
  for (size_t k = 0; k < items->keys; k++) {
    items->bound[k + 1] = prefix_start(lines, doc->entries.ptr[items->entry[k]].key_at.line - 1, items->bound[k] + 1);
  }
  items->bound[items->keys + 1] = end;
  return true;
}

static void append_lines(const Lines *lines, MsStrBuild *out, size_t from, size_t to) {
  ms_strbuild_append(out, ms_span_of(lines->text.ptr + line_off(lines, from), line_off(lines, to) - line_off(lines, from)));
}

static void add_entry(MsArena *arena, const Lines *lines, const TomlDocument *doc, const char *name, MsSpan entry, MsStrBuild *out) {
  Items items;
  const bool exists = table_items(arena, lines, doc, name, (MsSpan){0}, &items, NULL);
  const size_t at = exists ? items.bound[items.keys + 1] : lines->count;
  append_lines(lines, out, 0, at);
  const MsSpan before = ms_strbuild_span(out);
  if (before.len > 0 && before.ptr[before.len - 1] != '\n') ms_strbuild_append_byte(out, '\n');
  if (!exists) { if (before.len > 0) ms_strbuild_append_byte(out, '\n'); ms_strbuild_printf(out, "[%s]\n", name); }
  ms_strbuild_append(out, entry);
  if (exists) append_lines(lines, out, at, lines->count);
}

bool ms_edit_add_dependency(MsArena *arena, MsSpan text, const MsDependencyEdit *dependency, MsSpan *out, MsSpan *error) {
  Lines lines = {0};
  TomlDocument doc = {0};
  if (!edit_begin(arena, text, &lines, &doc, error)) return false;
  Items items;
  size_t found = 0;
  if (table_items(arena, &lines, &doc, "dependencies", dependency->name, &items, &found) && found != 0) {
    toml_free(&doc);
    return ms_project_fail_spanf(arena, error, "%S is already in [dependencies]; run `ms remove %S` first, or edit its entry",
                                 dependency->name, dependency->name);
  }
  const char *kk = dependency->kind == MS_SOURCE_TAG ? "tag" : dependency->kind == MS_SOURCE_SHA ? "sha" : "version";
  const MsSpan entry = ms_message_format(arena, "%S = { url = %S, %s = %S }\n", ms_project_quote(arena, dependency->name),
                                         ms_project_quote(arena, dependency->url), kk, ms_project_quote(arena, dependency->pin));
  MsStrBuild edited = ms_strbuild_new();
  add_entry(arena, &lines, &doc, "dependencies", entry, &edited);
  *out = edit_finish(arena, &lines, &doc, &edited);
  return true;
}

bool ms_edit_allow_effects(MsArena *arena, MsSpan text, MsSpan name, const MsSpan *effects, size_t count, MsSpan *out, MsSpan *error) {
  Lines lines = {0};
  TomlDocument doc = {0};
  if (!edit_begin(arena, text, &lines, &doc, error)) return false;
  const MsSpan entry = ms_message_format(arena, "%S = [%S]\n", ms_project_quote(arena, name),
                                         ms_project_join_spans(arena, effects, count, ", ", true));
  MsStrBuild edited = ms_strbuild_new();
  Items items;
  size_t existing = 0;
  (void)table_items(arena, &lines, &doc, "effects", name, &items, &existing);
  if (existing != 0) {
    append_lines(&lines, &edited, 0, doc.entries.ptr[items.entry[existing - 1]].key_at.line - 1);
    ms_strbuild_append(&edited, entry);
    append_lines(&lines, &edited, items.bound[existing + 1], lines.count);
  } else {
    add_entry(arena, &lines, &doc, "effects", entry, &edited);
  }
  *out = edit_finish(arena, &lines, &doc, &edited);
  return true;
}

static bool mark_removal(MsArena *arena, const Lines *lines, const TomlDocument *doc, const char *table_name, MsSpan name, bool *drop) {
  Items items;
  size_t key = 0;
  if (!table_items(arena, lines, doc, table_name, name, &items, &key) || key == 0) return false;
  const size_t from = items.keys == 1 ? items.bound[0] : items.bound[key], to = items.keys == 1 ? items.bound[2] : items.bound[key + 1];
  for (size_t line = from; line < to; line++) drop[line] = true;
  return true;
}

bool ms_edit_remove_dependency(MsArena *arena, MsSpan text, MsSpan name, MsSpan *out, MsSpan *error) {
  Lines lines = {0};
  TomlDocument doc = {0};
  if (!edit_begin(arena, text, &lines, &doc, error)) return false;
  bool *drop = MS_ARENA_NEW_ARRAY(arena, bool, lines.count + 1);
  if (!mark_removal(arena, &lines, &doc, "dependencies", name, drop)) {
    toml_free(&doc);
    return ms_project_fail_spanf(arena, error, "%S is not in [dependencies]", name);
  }
  (void)mark_removal(arena, &lines, &doc, "effects", name, drop);
  MsStrBuild edited = ms_strbuild_new();
  for (size_t line = 0; line < lines.count; line++) if (!drop[line]) append_lines(&lines, &edited, line, line + 1);
  *out = edit_finish(arena, &lines, &doc, &edited);
  return true;
}
