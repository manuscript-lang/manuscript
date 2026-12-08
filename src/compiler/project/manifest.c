/* compiler/project/manifest.c: ms.toml validation for [project], [aliases], [embed], [dependencies], [effects],
 * [link], and [workspace]. */
#include "compiler/project/project_internal.h"

#include <errno.h>

#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/sort.h"
#include "base/string.h"

typedef struct Reader {
  MsArena *arena;
  MsManifest *out;
  const TomlDocument *document;
  MsProjectError *error;
} Reader;

typedef struct ListKind {
  const char *noun, *plural, *example, *sample;
  bool spaces;
} ListKind;

static const ListKind EFFECT_LIST = {"effect", "effects", "[\"std.net.*\", \"std.fs.read\"]", "\"std.net.*\"", false};
static const ListKind LINK_LIST = {"file", "files", "[\"native/libgreet.a\"]", "\"native/libgreet.a\"", true};
static const ListKind MEMBER_LIST = {"member", "members", "[\"app\", \"libs/*\"]", "\"app\"", true};

static bool manifest_fail_at(Reader *r, MsPos at, MsSpan message) {
  *r->error = (MsProjectError){.kind = MS_PERR_MANIFEST, .file = r->out->file, .position = at, .message = message};
  return false;
}

static bool manifest_fail_text(Reader *r, MsPos at, const char *message) {
  return manifest_fail_at(r, at, ms_arena_copy(r->arena, ms_span_of_text(message)));
}

static MsSpan manifest_formatted(Reader *r, const char *format, MsSpan a, MsSpan b) {
  MsStrBuild text = ms_strbuild_new();
  for (const char *c = format; *c != 0; c++) {
    if (*c != '%') {
      ms_strbuild_append_byte(&text, (uint8_t)*c);
    } else if (*++c == 'a') {
      ms_strbuild_append(&text, a);
    } else if (*c == 'b') {
      ms_strbuild_append(&text, b);
    } else {
      ms_strbuild_append_byte(&text, '%');
      ms_strbuild_append_byte(&text, (uint8_t)*c);
    }
  }
  return ms_message_take_builder(r->arena, &text);
}

bool manifest_valid_alias(MsSpan key) {
  if (key.len < 2 || key.ptr[0] != '@') {
    return false;
  }
  for (size_t i = 1; i < key.len; i++) {
    const uint8_t c = key.ptr[i];
    const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    if (!letter && !(i > 1 && c >= '0' && c <= '9')) {
      return false;
    }
  }
  return true;
}

static const TomlEntry *manifest_find_entry(const Reader *r, const char *table, MsSpan key) {
  for (size_t i = 0; i < r->document->entries.len; i++) {
    const TomlEntry *entry = &r->document->entries.ptr[i];
    if (entry->table >= 0 && ms_span_is_text(r->document->tables.ptr[entry->table].name, table) &&
        ms_span_equal(entry->key, key)) {
      return entry;
    }
  }
  return NULL;
}

static bool fail_prefixed(Reader *r, MsPos at, MsSpan prefix, MsSpan why) {
  return manifest_fail_at(r, at, ms_message_format(r->arena, "%S: %S", prefix, why));
}

/* ---- [dependencies], [effects], [link] & [workspace] ---- */

static MsSpan list_shape(Reader *r, const ListKind *kind) {
  return ms_message_format(r->arena, "%s are a list of strings: %s", kind->plural, kind->example);
}

static bool bad_list_char(const ListKind *kind, uint8_t c) {
  return c < 0x20 || c == 0x7f || (!kind->spaces && c == ' ');
}

static bool list_element(Reader *r, const ListKind *kind, MsSpan text, const MsSpan *seen, size_t count, MsSpan *why) {
  bool bad = text.len == 0;
  for (size_t i = 0; i < text.len; i++) {
    bad = bad || bad_list_char(kind, text.ptr[i]);
  }
  MsStrBuild message = ms_strbuild_new();
  if (bad) {
    ms_strbuild_append_text(&message, "invalid ");
    ms_strbuild_append_text(&message, kind->noun);
    ms_strbuild_append_byte(&message, ' ');
    ms_strbuild_append(&message, ms_project_quote(r->arena, text));
    ms_strbuild_append_text(&message, kind->spaces ? "; write one directory per string, such as "
                                                   : "; write one pattern per string, such as ");
    ms_strbuild_append_text(&message, kind->sample);
  } else if (ms_project_span_in(seen, count, text)) {
    ms_strbuild_append_text(&message, kind->noun);
    ms_strbuild_append_byte(&message, ' ');
    ms_strbuild_append(&message, text);
    ms_strbuild_append_text(&message, " is listed twice; remove one");
  } else {
    ms_strbuild_free(&message);
    return true;
  }
  *why = ms_message_take_builder(r->arena, &message);
  return false;
}

static bool string_list(Reader *r, const TomlEntry *entry, const ListKind *kind, const MsSpan **out, size_t *count,
                        MsSpan *why) {
  if (entry->kind != TOML_ARRAY) {
    *why = list_shape(r, kind);
    return false;
  }
  MsSpan *items = MS_ARENA_NEW_ARRAY(r->arena, MsSpan, entry->count == 0 ? 1 : entry->count);
  for (size_t i = 0; i < entry->count; i++) {
    const TomlValue *element = &r->document->values.ptr[entry->first + i];
    if (!element->is_string) {
      *why = list_shape(r, kind);
      return false;
    }
    if (!list_element(r, kind, element->text, items, i, why)) {
      return false;
    }
    items[i] = element->text;
  }
  *out = items;
  *count = entry->count;
  return true;
}

static bool check_package_name(Reader *r, const TomlEntry *entry) {
  if (manifest_valid_alias(entry->key) && !ms_span_is_text(entry->key, "@std")) {
    return true;
  }
  return manifest_fail_at(r, entry->key_at,
                          manifest_formatted(r, "invalid or reserved package name %a; names look like @pg (start with "
                                               "@, letters/digits/underscore) and cannot be @std",
                                             entry->key, entry->key));
}

static bool manifest_project_effects(Reader *r, const TomlEntry *entry) {
  MsSpan why = {0};
  if (!string_list(r, entry, &EFFECT_LIST, &r->out->effects, &r->out->neffects, &why)) {
    return fail_prefixed(r, entry->value_at, ms_span_of_text("effects"), why);
  }
  return true;
}

static bool manifest_project_version(Reader *r, const TomlEntry *entry, MsSpan text) {
  MsSpan why = {0};
  if (!ms_version_parse(r->arena, text, &r->out->version, &why)) {
    return fail_prefixed(r, entry->value_at, ms_span_of_text("version"), why);
  }
  r->out->has_version = true;
  return true;
}

static const char *const DEPENDENCY_SHAPE =
    "write { url = \"https://github.com/acme/pg.git\", version = \"1.0\" }, or tag = \"v1.0.0\" or sha = "
    "\"<40-digit commit>\" in place of version";

typedef struct Fields {
  bool has_url, has_tag, has_sha, has_version, has_path;
  MsSpan url, tag, sha, version, path;
} Fields;

static MsSpan shaped(Reader *r, MsSpan head, const char *middle) {
  return ms_message_format(r->arena, "%S%s%s", head, middle, DEPENDENCY_SHAPE);
}

static bool assign_field(Fields *f, MsSpan name, MsSpan value) {
  struct {
    const char *name;
    bool *has;
    MsSpan *text;
  } t[] = {{"url", &f->has_url, &f->url}, {"tag", &f->has_tag, &f->tag}, {"sha", &f->has_sha, &f->sha},
           {"version", &f->has_version, &f->version}, {"path", &f->has_path, &f->path}};
  for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
    if (ms_span_is_text(name, t[i].name)) {
      *t[i].has = true;
      *t[i].text = value;
      return true;
    }
  }
  return false;
}

static bool read_fields(Reader *r, const TomlEntry *entry, Fields *fields, MsSpan *why) {
  for (size_t i = 0; i < entry->count; i++) {
    const TomlValue *field = &r->document->values.ptr[entry->first + i];
    if (!field->is_string) {
      *why = shaped(r, field->key, " must be a string; ");
      return false;
    }
    if (!assign_field(fields, field->key, field->text)) {
      *why = manifest_formatted(r, "unknown field %a; a dependency has url and one of version, tag or sha, or only path",
                                field->key, field->key);
      return false;
    }
  }
  return true;
}

static bool path_dependency(Reader *r, const TomlEntry *entry, const Fields *fields, MsSpan *why) {
  if (fields->has_url || fields->has_tag || fields->has_sha || fields->has_version || fields->path.len == 0) {
    *why = ms_span_of_text("a path dependency has only path = \"../member\"");
    return false;
  }
  const MsSpan target = ms_project_join(r->arena, r->out->root, fields->path);
  MsSpan real = {0};
  MsProjectError cause = {0};
  if (!ms_project_real_path(r->arena, target, &real, &cause)) {
    *why = manifest_formatted(r, "path %a cannot be resolved: %b", ms_project_quote(r->arena, fields->path),
                              ms_project_error_text(r->arena, &cause));
    return false;
  }
  manifest_name_list_push(&r->out->path_dependencies, (MsManifestName){.name = entry->key, .target = real});
  return true;
}

static bool git_source(Reader *r, const Fields *fields, MsDependency *found, MsSpan *why) {
  if (fields->has_version + fields->has_tag + fields->has_sha != 1) {
    *why = shaped(r, ms_span_of_text("name exactly one of version, tag and sha"), "; ");
    return false;
  }
  if (fields->has_version) {
    found->kind = MS_SOURCE_VERSION;
    return ms_requirement_parse(r->arena, fields->version, &found->requirement, why);
  }
  if (fields->has_tag) {
    found->kind = MS_SOURCE_TAG;
    found->reference = fields->tag;
    return true;
  }
  found->kind = MS_SOURCE_SHA;
  found->reference = fields->sha;
  if (!ms_package_is_hex(fields->sha, 40)) {
    *why = ms_span_of_text("sha must be the full 40-digit lowercase commit");
    return false;
  }
  return true;
}

static bool git_dependency(Reader *r, const TomlEntry *entry, const Fields *fields, MsSpan *why) {
  if (!fields->has_url) {
    *why = shaped(r, ms_span_of_text("url is missing"), "; ");
    return false;
  }
  MsDependency found = {.name = entry->key, .url = fields->url};
  if (!git_source(r, fields, &found, why)) {
    return false;
  }
  MsStrBuild spec = ms_strbuild_new();
  ms_strbuild_append(&spec, found.url);
  ms_strbuild_append_byte(&spec, '#');
  ms_strbuild_append(&spec, found.kind == MS_SOURCE_VERSION ? ms_span_of_text("v0.0.0") : found.reference);
  const bool ok = ms_package_check_spec(r->arena, ms_strbuild_span(&spec), why);
  ms_strbuild_free(&spec);
  if (ok) {
    dependency_list_push(&r->out->dependencies, found);
  }
  return ok;
}

static bool read_dependency(Reader *r, const TomlEntry *entry) {
  MsSpan why = {0};
  Fields fields = {0};
  bool ok = entry->kind == TOML_TABLE;
  if (!ok) {
    why = shaped(r, ms_span_of_text("a dependency is a table"), "; ");
  }
  ok = ok && read_fields(r, entry, &fields, &why);
  ok = ok && (fields.has_path ? path_dependency(r, entry, &fields, &why) : git_dependency(r, entry, &fields, &why));
  if (ok) {
    return true;
  }
  return fail_prefixed(r, entry->value_at, ms_message_format(r->arena, "dependency %S", entry->key), why);
}

#if defined(_WIN32)
#define LINK_HOST "windows"
#elif defined(__APPLE__)
#define LINK_HOST "macos"
#else
#define LINK_HOST "linux"
#endif

static bool manifest_link_table(MsSpan name) {
  return ms_span_is_text(name, "link") || ms_span_is_text(name, "link.linux") || ms_span_is_text(name, "link.macos") ||
         ms_span_is_text(name, "link.windows");
}

static bool link_entry(Reader *r, const TomlTable *table, const TomlEntry *entry) {
  if (!ms_span_is_text(entry->key, "files")) {
    return manifest_fail_at(r, entry->key_at,
                            manifest_formatted(r, "unknown link key %a; [link] and [link.linux], [link.macos], "
                                                  "[link.windows] accept files",
                                               entry->key, entry->key));
  }
  const MsSpan *files = NULL;
  size_t count = 0;
  MsSpan why = {0};
  if (!string_list(r, entry, &LINK_LIST, &files, &count, &why)) {
    return fail_prefixed(r, entry->value_at, ms_span_of_text("files"), why);
  }
  if (!ms_span_is_text(table->name, "link") && !ms_span_is_text(table->name, "link." LINK_HOST)) {
    return true;
  }
  for (size_t i = 0; i < count; i++) {
    link_file_list_push(&r->out->link_files, (MsLinkFile){.path = files[i], .at = entry->value_at});
  }
  return true;
}

static bool manifest_package_entry(Reader *r, const TomlTable *table, const TomlEntry *entry) {
  MsSpan why = {0};
  if (ms_span_is_text(table->name, "effects")) {
    MsAllowedEffects allowed = {.name = entry->key};
    if (!string_list(r, entry, &EFFECT_LIST, &allowed.patterns, &allowed.count, &why)) {
      return fail_prefixed(r, entry->value_at, entry->key, why);
    }
    allowed_effects_list_push(&r->out->allowed_effects, allowed);
    return check_package_name(r, entry);
  }
  if (manifest_link_table(table->name)) {
    return link_entry(r, table, entry);
  }
  if (ms_span_is_text(table->name, "workspace")) {
    if (!ms_span_is_text(entry->key, "members")) {
      return manifest_fail_at(r, entry->key_at,
                              manifest_formatted(r, "unknown workspace key %a; [workspace] accepts members", entry->key,
                                                 entry->key));
    }
    const MsSpan *members = NULL;
    size_t count = 0;
    if (!string_list(r, entry, &MEMBER_LIST, &members, &count, &why)) {
      return fail_prefixed(r, entry->value_at, ms_span_of_text("members"), why);
    }
    for (size_t i = 0; i < count; i++) {
      manifest_span_list_push(&r->out->members, members[i]);
    }
    return true;
  }
  return check_package_name(r, entry) && read_dependency(r, entry);
}

static int64_t compare_dependencies(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  return ms_span_compare(((const MsDependency *)(const void *)a)->name, ((const MsDependency *)(const void *)b)->name);
}

static int64_t compare_named(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  return ms_span_compare(((const MsManifestName *)(const void *)a)->name, ((const MsManifestName *)(const void *)b)->name);
}

static int64_t compare_allowed(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  return ms_span_compare(((const MsAllowedEffects *)(const void *)a)->name,
                         ((const MsAllowedEffects *)(const void *)b)->name);
}

static void manifest_sort_packages(MsManifest *m) {
  if (m->dependencies.len > 1) {
    ms_sort((uint8_t *)m->dependencies.ptr, m->dependencies.len, sizeof(MsDependency), compare_dependencies, NULL);
  }
  if (m->path_dependencies.len > 1) {
    ms_sort((uint8_t *)m->path_dependencies.ptr, m->path_dependencies.len, sizeof(MsManifestName), compare_named, NULL);
  }
  if (m->allowed_effects.len > 1) {
    ms_sort((uint8_t *)m->allowed_effects.ptr, m->allowed_effects.len, sizeof(MsAllowedEffects), compare_allowed, NULL);
  }
}

static bool collides(Reader *r, MsSpan name) {
  MsSpan unused = {0};
  if (!ms_manifest_find(&r->out->aliases, name, &unused) && !ms_manifest_find(&r->out->embeds, name, &unused)) {
    return false;
  }
  const TomlEntry *entry = manifest_find_entry(r, "dependencies", name);
  (void)manifest_fail_at(r, entry->key_at,
                         manifest_formatted(r, "%a is declared in [dependencies] and also as an alias or embed; "
                                               "rename one so an import names a single thing",
                                            name, name));
  return true;
}

static bool is_dependency(const MsManifest *m, MsSpan name) {
  for (size_t i = 0; i < m->dependencies.len; i++) {
    if (ms_span_equal(m->dependencies.ptr[i].name, name)) {
      return true;
    }
  }
  MsSpan unused = {0};
  return ms_manifest_find(&m->path_dependencies, name, &unused);
}

static bool manifest_check_packages(Reader *r) {
  const MsManifest *m = r->out;
  for (size_t i = 0; i < m->dependencies.len; i++) {
    if (collides(r, m->dependencies.ptr[i].name)) {
      return false;
    }
  }
  for (size_t i = 0; i < m->path_dependencies.len; i++) {
    if (collides(r, m->path_dependencies.ptr[i].name)) {
      return false;
    }
  }
  for (size_t i = 0; i < m->allowed_effects.len; i++) {
    const MsSpan name = m->allowed_effects.ptr[i].name;
    if (!is_dependency(m, name)) {
      const TomlEntry *entry = manifest_find_entry(r, "effects", name);
      return manifest_fail_at(r, entry->key_at,
                              manifest_formatted(r, "[effects] names %a, which is not under [dependencies]; remove it or "
                                                   "add the dependency",
                                                 name, name));
    }
  }
  return true;
}

/* ---- [project], [aliases], [embed] & manifest lifecycle ---- */

static bool has_control(MsSpan text) {
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] < 0x20 || text.ptr[i] == 0x7f) {
      return true;
    }
  }
  return false;
}

static bool manifest_text_value(Reader *r, const TomlEntry *entry, MsSpan *value) {
  if (!entry->is_string) {
    MsSpan shown = entry->text;
    while (shown.len > 0 && shown.ptr[0] == '"') {
      shown = ms_span_of(shown.ptr + 1, shown.len - 1);
    }
    while (shown.len > 0 && shown.ptr[shown.len - 1] == '"') {
      shown.len--;
    }
    return manifest_fail_at(r, entry->value_at, manifest_formatted(r, "%a must be a string; write %a = \"%b\"", entry->key, shown));
  }
  if (has_control(entry->text)) {
    return manifest_fail_at(r, entry->value_at, manifest_formatted(r, "manifest value for %a contains a NUL or control character; remove it", entry->key, entry->key));
  }
  *value = entry->text;
  return true;
}

static bool unsupported_table(Reader *r, const TomlTable *table) {
  const bool package = ms_span_is_text(table->name, "package");
  return manifest_fail_at(r, table->at,
                          manifest_formatted(r,
                                             "unsupported manifest table [%a]; ms.toml supports only [project], [workspace], "
                                             "[aliases], [embed], [dependencies], [effects] and [link]: %b",
                                             table->name,
                                             ms_span_of_text(package ? "rename it to [project] with name, source, and entry"
                                                                     : "ms.toml has no other tables")));
}

static bool project_entry(Reader *r, const TomlEntry *entry) {
  const MsSpan key = entry->key;
  if (!ms_span_is_text(key, "name") && !ms_span_is_text(key, "source") && !ms_span_is_text(key, "entry") &&
      !ms_span_is_text(key, "version") && !ms_span_is_text(key, "effects")) {
    return manifest_fail_at(r, entry->key_at,
                            manifest_formatted(r, "unknown project key %a; [project] accepts name, source, entry, "
                                                  "version, and effects", key, key));
  }
  if (ms_span_is_text(key, "effects")) {
    return manifest_project_effects(r, entry);
  }
  MsSpan value = {0};
  if (!manifest_text_value(r, entry, &value)) {
    return false;
  }
  if (ms_span_is_text(key, "version")) {
    return manifest_project_version(r, entry, value);
  }
  if (ms_span_is_text(key, "name")) {
    r->out->name = value;
  } else if (ms_span_is_text(key, "source")) {
    r->out->source = value;
  } else {
    r->out->entry = value;
  }
  return true;
}

static bool name_entry(Reader *r, const TomlEntry *entry, bool embed) {
  const MsSpan key = entry->key;
  if (!manifest_valid_alias(key) || ms_span_is_text(key, "@std")) {
    if (embed) {
      return manifest_fail_at(r, entry->key_at,
                              manifest_formatted(r, "invalid or reserved embed name %a; embed names look like @assets (start with @, "
                                                   "letters/digits/underscore) and cannot be @std", key, key));
    }
    MsSpan hint = {0};
    MsStrBuild at_key = ms_strbuild_new();
    ms_strbuild_append_byte(&at_key, '@');
    ms_strbuild_append(&at_key, key);
    if (!ms_span_is_text(key, "std") && manifest_valid_alias(ms_strbuild_span(&at_key))) {
      hint = ms_message_format(r->arena, " (did you mean @%S?)", key);
    }
    ms_strbuild_free(&at_key);
    return manifest_fail_at(r, entry->key_at,
                            manifest_formatted(r, "invalid or reserved alias %a%b; aliases look like @lib (start with @, "
                                                  "letters/digits/underscore), cannot be @std, and must map to a path, not another alias",
                                               key, hint));
  }
  MsSpan value = {0};
  if (!manifest_text_value(r, entry, &value)) {
    return false;
  }
  if (value.len > 0 && value.ptr[0] == '@') {
    return manifest_fail_at(r, entry->value_at,
                            embed ? manifest_formatted(r, "invalid embed target %a; map it to a project-local directory, not an alias", value, value)
                                  : manifest_formatted(r, "invalid alias target %a; map it to a project-local path, not another alias", value, value));
  }
  manifest_name_list_push(embed ? &r->out->embeds : &r->out->aliases, (MsManifestName){.name = key, .target = value});
  return true;
}

static bool section_entries(Reader *r, int32_t index, const TomlTable *table) {
  const MsSpan name = table->name;
  for (size_t i = 0; i < r->document->entries.len; i++) {
    const TomlEntry *entry = &r->document->entries.ptr[i];
    if (entry->table != index) {
      continue;
    }
    const bool ok = ms_span_is_text(name, "project") ? project_entry(r, entry)
                  : (ms_span_is_text(name, "aliases") || ms_span_is_text(name, "embed"))
                      ? name_entry(r, entry, ms_span_is_text(name, "embed"))
                      : manifest_package_entry(r, table, entry);
    if (!ok) {
      return false;
    }
  }
  return true;
}

static bool read_tables(Reader *r) {
  const TomlEntryList *entries = &r->document->entries;
  if (entries->len > 0 && entries->ptr[0].table < 0) {
    return manifest_fail_at(r, (MsPos){.line = 1, .column = 1},
                            manifest_formatted(r, "invalid manifest assignment; %a is not a table, so put it under a [project] table "
                                                  "header: ms.toml starts with [project] and name = \"app\" and source = \"src\" under it",
                                               entries->ptr[0].key, entries->ptr[0].key));
  }
  for (size_t t = 0; t < r->document->tables.len; t++) {
    const TomlTable *table = &r->document->tables.ptr[t];
    const bool known = ms_span_is_text(table->name, "project") || ms_span_is_text(table->name, "aliases") ||
                       ms_span_is_text(table->name, "embed") || ms_span_is_text(table->name, "dependencies") ||
                       ms_span_is_text(table->name, "effects") || ms_span_is_text(table->name, "workspace") ||
                       manifest_link_table(table->name);
    if (!known) {
      return unsupported_table(r, table);
    }
    r->out->is_workspace = r->out->is_workspace || ms_span_is_text(table->name, "workspace");
    if (ms_span_is_text(table->name, "project")) {
      r->out->location = table->at;
    }
    if (!section_entries(r, (int32_t)t, table)) {
      return false;
    }
  }
  return true;
}

static bool resolve(Reader *r, MsSpan path, MsSpan *canonical, MsProjectError *cause) {
  return ms_project_source_path(r->arena, r->out->root, path, NULL, canonical, cause);
}

static MsSpan manifest_path_message(Reader *r, const MsProjectError *cause) {
  const MsSpan message = ms_project_explain(r->arena, cause, (MsSpan){0});
  size_t at = 0;
  if (!ms_span_find(message, ms_span_of_text("; check the path, pass a .ms file"), &at)) {
    return message;
  }
  MsSpan head = ms_span_of(message.ptr, at);
  const MsSpan missing = ms_span_of_text("file not found:");
  MsStrBuild text = ms_strbuild_new();
  if (ms_span_starts_with(head, missing)) {
    ms_strbuild_append_text(&text, "path does not exist:");
    head = ms_span_of(head.ptr + missing.len, head.len - missing.len);
  }
  ms_strbuild_append(&text, head);
  ms_strbuild_append_text(&text, "; this path comes from ms.toml, so create it or correct the value there");
  return ms_message_take_builder(r->arena, &text);
}

static bool check_source(Reader *r) {
  MsManifest *m = r->out;
  const TomlEntry *entry = manifest_find_entry(r, "project", ms_span_of_text("source"));
  MsProjectError cause = {0};
  if (!resolve(r, m->source, &m->source, &cause)) {
    return manifest_fail_at(r, entry->value_at, manifest_path_message(r, &cause));
  }
  if (!ms_dir_exists(m->source)) {
    return manifest_fail_at(r, entry->value_at,
                            manifest_formatted(r, "project source must be an existing directory; %a does not exist or is not a directory, "
                                                  "so create it or fix source in [project]", ms_project_quote(r->arena, m->source), m->source));
  }
  return true;
}

static bool check_entry(Reader *r) {
  MsManifest *m = r->out;
  const TomlEntry *entry = manifest_find_entry(r, "project", ms_span_of_text("entry"));
  if (entry == NULL) {
    return true;
  }
  if (m->entry.len == 0) {
    return manifest_fail_text(r, entry->value_at, "project entry cannot be empty; omit entry for a library or set it to a .ms file such as \"src/main.ms\"");
  }
  MsProjectError cause = {0};
  if (!resolve(r, m->entry, &m->entry, &cause)) {
    return manifest_fail_at(r, entry->value_at, manifest_path_message(r, &cause));
  }
  if (!ms_span_is_text(ms_path_ext(m->entry), ".ms")) {
    return manifest_fail_text(r, entry->value_at, "entry requires .ms extension; set entry to a .ms file such as \"src/main.ms\"");
  }
  if (!ms_file_is_regular(m->entry)) {
    return manifest_fail_at(r, entry->value_at,
                            manifest_formatted(r, "project entry must be an existing regular file; create %a or fix entry in [project]", m->entry, m->entry));
  }
  return true;
}

static bool check_aliases(Reader *r) {
  for (size_t i = 0; i < r->out->aliases.len; i++) {
    MsManifestName *alias = &r->out->aliases.ptr[i];
    const TomlEntry *entry = manifest_find_entry(r, "aliases", alias->name);
    MsProjectError cause = {0};
    if (!resolve(r, alias->target, &alias->target, &cause)) {
      return manifest_fail_at(r, entry->value_at,
                              manifest_formatted(r, "alias %a target cannot be resolved: %b; an alias points at a file or directory inside "
                                                    "this project root; to use code from another repository, add it under [dependencies]",
                                                 alias->name, ms_project_error_text(r->arena, &cause)));
    }
  }
  return true;
}

static bool check_links(Reader *r) {
  for (size_t i = 0; i < r->out->link_files.len; i++) {
    MsLinkFile *file = &r->out->link_files.ptr[i];
    MsProjectError cause = {0};
    if (!resolve(r, file->path, &file->path, &cause)) {
      return manifest_fail_at(r, file->at, manifest_formatted(r, "link file %a cannot be resolved: %b; [link] names native files inside "
                                                                 "this project root, so create it or fix the path",
                                                              file->path, ms_project_error_text(r->arena, &cause)));
    }
    if (!ms_file_is_regular(file->path)) {
      return manifest_fail_at(r, file->at, manifest_formatted(r, "link file %a is not a file; build it first or fix the path in [link]",
                                                              file->path, file->path));
    }
  }
  return true;
}

static bool check_embeds(Reader *r) {
  for (size_t i = 0; i < r->out->embeds.len; i++) {
    MsManifestName *embed = &r->out->embeds.ptr[i];
    const TomlEntry *entry = manifest_find_entry(r, "embed", embed->name);
    MsSpan unused = {0};
    if (ms_manifest_find(&r->out->aliases, embed->name, &unused)) {
      return manifest_fail_at(r, entry->key_at,
                              manifest_formatted(r, "%a is declared in both [aliases] and [embed]; rename one so an import names a single thing", embed->name, embed->name));
    }
    MsProjectError cause = {0};
    if (!resolve(r, embed->target, &embed->target, &cause)) {
      return manifest_fail_at(r, entry->value_at,
                              manifest_formatted(r, "embed %a target cannot be resolved: %b; keep embedded directories inside the project root",
                                                 embed->name, ms_project_error_text(r->arena, &cause)));
    }
    if (!ms_dir_exists(embed->target)) {
      return manifest_fail_at(r, entry->value_at,
                              manifest_formatted(r, "embed %a must name an existing directory; %b is not one, so create it or fix the path in [embed]",
                                                 embed->name, ms_project_quote(r->arena, embed->target)));
    }
  }
  return true;
}

static const TomlEntry *first_foreign_entry(const Reader *r) {
  const TomlEntry *first = NULL;
  for (size_t i = 0; i < r->document->entries.len; i++) {
    const TomlEntry *entry = &r->document->entries.ptr[i];
    const MsSpan table = r->document->tables.ptr[entry->table].name;
    if (ms_span_is_text(table, "workspace")) {
      continue;
    }
    if (first == NULL) {
      first = entry;
      continue;
    }
    const MsSpan held = r->document->tables.ptr[first->table].name;
    int order = ms_span_compare(table, held);
    if (order == 0) {
      order = ms_span_compare(entry->key, first->key);
    }
    first = order < 0 ? entry : first;
  }
  return first;
}

static bool has_project_entry(const Reader *r) {
  for (size_t i = 0; i < r->document->entries.len; i++) {
    if (ms_span_is_text(r->document->tables.ptr[r->document->entries.ptr[i].table].name, "project")) {
      return true;
    }
  }
  return false;
}

typedef enum RootCheck { ROOT_PROJECT, ROOT_ONLY_MEMBERS, ROOT_INVALID } RootCheck;

static RootCheck check_workspace_root(Reader *r) {
  if (!r->out->is_workspace || has_project_entry(r)) {
    return ROOT_PROJECT;
  }
  const TomlEntry *extra = first_foreign_entry(r);
  if (extra != NULL) {
    (void)manifest_fail_at(r, extra->key_at,
                           manifest_formatted(r, "a workspace root without [project] holds only [workspace]; move [%a] "
                                                 "into a member or add a [project] table",
                                              r->document->tables.ptr[extra->table].name,
                                              r->document->tables.ptr[extra->table].name));
    return ROOT_INVALID;
  }
  return ROOT_ONLY_MEMBERS;
}

static bool check_project(Reader *r) {
  const MsManifest *m = r->out;
  const RootCheck root = check_workspace_root(r);
  if (root != ROOT_PROJECT) {
    return root == ROOT_ONLY_MEMBERS;
  }
  if (m->name.len == 0 || m->source.len == 0) {
    const char *missing = (m->name.len == 0 && m->source.len == 0) ? "name, source"
                        : m->name.len == 0                        ? "name"
                                                                  : "source";
    return manifest_fail_at(r, m->location,
                            manifest_formatted(r, "[project] requires name and source; missing: %a, e.g. name = \"app\", "
                                                  "source = \"src\" (add entry = \"src/main.ms\" for an executable)",
                                               ms_span_of_text(missing), m->name));
  }
  return check_source(r) && check_entry(r) && check_aliases(r) && manifest_check_packages(r) && check_embeds(r) && check_links(r);
}

bool ms_manifest_find(const ManifestNameList *list, MsSpan name, MsSpan *target) {
  for (size_t i = 0; i < list->len; i++) {
    if (ms_span_equal(list->ptr[i].name, name)) {
      *target = list->ptr[i].target;
      return true;
    }
  }
  return false;
}

static bool read_document(Reader *r, TomlDocument *document) {
  size_t bom = 0;
  const MsSpan text = ms_project_strip_bom(r->out->configuration, &bom);
  MsPos at = {0};
  MsSpan message = {0};
  return toml_parse(r->arena, text, bom, document, &at, &message) || manifest_fail_at(r, at, message);
}

bool ms_manifest_read(MsArena *arena, MsSpan filename, MsManifest *out, MsProjectError *error) {
  *out = (MsManifest){.location = {.offset = 0, .line = 1, .column = 1}, .file = ms_path_file_name(filename)};
  const MsSpan directory = ms_path_parent(filename);
  if (!ms_project_real_path(arena, directory.len == 0 ? ms_span_of_text("/") : directory, &out->root, error)) {
    return false;
  }
  MsBytes bytes = {0};
  if (!ms_file_read(filename, &bytes)) {
    ms_project_error_path(error, "open", filename, errno);
    return false;
  }
  out->configuration = ms_arena_copy(arena, ms_bytes_span(&bytes));
  ms_bytes_free(&bytes);
  TomlDocument document = {0};
  Reader reader = {.arena = arena, .out = out, .document = &document, .error = error};
  bool ok = read_document(&reader, &document) && read_tables(&reader);
  manifest_sort_packages(out);
  ok = ok && check_project(&reader);
  toml_free(&document);
  return ok;
}

void ms_manifest_free(MsManifest *manifest) {
  for (size_t i = 0; i < manifest->npackages; i++) {
    ms_manifest_free(manifest->packages[i].manifest);
  }
  manifest_name_list_free(&manifest->deps);
  manifest_name_list_free(&manifest->aliases);
  manifest_name_list_free(&manifest->embeds);
  link_file_list_free(&manifest->link_files);
  dependency_list_free(&manifest->dependencies);
  manifest_name_list_free(&manifest->path_dependencies);
  allowed_effects_list_free(&manifest->allowed_effects);
  manifest_span_list_free(&manifest->members);
}

const MsPackage *ms_manifest_package_of(const MsManifest *manifest, MsSpan path) {
  const MsPackage *best = NULL;
  for (size_t i = 0; manifest != NULL && i < manifest->npackages; i++) {
    const MsSpan root = manifest->packages[i].root;
    const bool inside = ms_span_starts_with(path, root) && (path.len == root.len || path.ptr[root.len] == '/');
    if (inside && (best == NULL || root.len > best->root.len)) {
      best = &manifest->packages[i];
    }
  }
  return best;
}

const MsManifest *ms_manifest_scope(const MsManifest *manifest, MsSpan importer) {
  const MsPackage *package = ms_manifest_package_of(manifest, importer);
  return package == NULL ? manifest : package->manifest;
}
