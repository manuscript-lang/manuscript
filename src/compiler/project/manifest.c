/* compiler/project/manifest.c: ms.toml validation for [project], [aliases], [embed], [dependencies], [effects],
 * [link], and [workspace]. */
#include "compiler/project/project_internal.h"

#include <errno.h>

#include "base/chars.h"
#include "base/file.h"
#include "base/path.h"
#include "base/sort.h"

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

static bool fail_at(Reader *r, MsPos at, MsSpan message) {
  *r->error = (MsProjectError){.kind = MS_PERR_MANIFEST, .file = r->out->file, .position = at, .message = message};
  return false;
}

#define failf(r, at, ...) fail_at(r, at, ms_message_format((r)->arena, __VA_ARGS__))

static bool fail_prefixed(Reader *r, MsPos at, MsSpan prefix, MsSpan why) {
  return failf(r, at, "%S: %S", prefix, why);
}

bool manifest_valid_alias(MsSpan key) {
  if (key.len < 2 || key.ptr[0] != '@' || !ms_ascii_is_ident_start(key.ptr[1])) {
    return false;
  }
  for (size_t i = 2; i < key.len; i++) {
    if (!ms_ascii_is_ident(key.ptr[i])) {
      return false;
    }
  }
  return true;
}

static const TomlEntry *find_entry(const Reader *r, const char *table, MsSpan key) {
  for (size_t i = 0; i < r->document->entries.len; i++) {
    const TomlEntry *entry = &r->document->entries.ptr[i];
    if (entry->table >= 0 && ms_span_is_text(r->document->tables.ptr[entry->table].name, table) &&
        ms_span_equal(entry->key, key)) {
      return entry;
    }
  }
  return NULL;
}

/* ---- [dependencies], [effects], [link] & [workspace] ---- */

static MsSpan list_shape(Reader *r, const ListKind *kind) {
  return ms_message_format(r->arena, "%s are a list of strings: %s", kind->plural, kind->example);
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
    if (element->text.len == 0 || ms_project_has_control(element->text, !kind->spaces)) {
      *why = ms_message_format(r->arena,
                               kind->spaces ? "invalid %s %S; write one directory per string, such as %s"
                                            : "invalid %s %S; write one pattern per string, such as %s",
                               kind->noun, ms_project_quote(r->arena, element->text), kind->sample);
      return false;
    }
    if (ms_project_span_in(items, i, element->text)) {
      *why = ms_message_format(r->arena, "%s %S is listed twice; remove one", kind->noun, element->text);
      return false;
    }
    items[i] = element->text;
  }
  *out = items;
  *count = entry->count;
  return true;
}

static bool check_package_name(Reader *r, const TomlEntry *entry) {
  return (manifest_valid_alias(entry->key) && !ms_span_is_text(entry->key, "@std")) ||
         failf(r, entry->key_at,
               "invalid or reserved package name %S; names look like @pg (start with "
               "@, letters/digits/underscore) and cannot be @std",
               entry->key);
}

static const char *const DEPENDENCY_SHAPE =
    "write { url = \"https://github.com/acme/pg.git\", version = \"1.0\" }, or tag = \"v1.0.0\" or sha = "
    "\"<40-digit commit>\" in place of version";

enum { F_URL = 1u << 0, F_TAG = 1u << 1, F_SHA = 1u << 2, F_VER = 1u << 3, F_PATH = 1u << 4 };

static MsSpan shaped(Reader *r, MsSpan head, const char *middle) {
  return ms_message_format(r->arena, "%S%s%s", head, middle, DEPENDENCY_SHAPE);
}

static bool read_dependency(Reader *r, const TomlEntry *entry) {
  MsSpan why = {0}, vals[5] = {0};
  uint8_t has = 0;
  static const char *const FNAMES[] = {"url", "tag", "sha", "version", "path"};
  bool ok = entry->kind == TOML_TABLE;
  if (!ok) {
    why = shaped(r, ms_span_of_text("a dependency is a table"), "; ");
  }
  for (size_t i = 0; ok && i < entry->count; i++) {
    const TomlValue *field = &r->document->values.ptr[entry->first + i];
    if (!field->is_string) {
      why = shaped(r, field->key, " must be a string; ");
      ok = false;
      break;
    }
    size_t k = 0;
    while (k < 5 && !ms_span_is_text(field->key, FNAMES[k])) {
      k++;
    }
    if (k == 5) {
      why = ms_message_format(r->arena,
                              "unknown field %S; a dependency has url and one of version, tag or sha, or only path",
                              field->key);
      ok = false;
      break;
    }
    has |= (uint8_t)(1u << k);
    vals[k] = field->text;
  }
  if (ok && (has & F_PATH) != 0) {
    MsSpan real = {0};
    MsProjectError cause = {0};
    if ((has & ~F_PATH) != 0 || vals[4].len == 0) {
      why = ms_span_of_text("a path dependency has only path = \"../member\"");
      ok = false;
    } else if (!ms_project_real_path(r->arena, ms_project_join(r->arena, r->out->root, vals[4]), &real, &cause)) {
      why = ms_message_format(r->arena, "path %S cannot be resolved: %S", ms_project_quote(r->arena, vals[4]),
                              ms_project_error_text(r->arena, &cause));
      ok = false;
    } else {
      manifest_name_list_push(&r->out->path_dependencies, (MsManifestName){.name = entry->key, .target = real});
    }
  } else if (ok) {
    const int sources = ((has & F_VER) != 0) + ((has & F_TAG) != 0) + ((has & F_SHA) != 0);
    if ((has & F_URL) == 0) {
      why = shaped(r, ms_span_of_text("url is missing"), "; ");
      ok = false;
    } else if (sources != 1) {
      why = shaped(r, ms_span_of_text("name exactly one of version, tag and sha"), "; ");
      ok = false;
    } else {
      MsDependency found = {.name = entry->key, .url = vals[0]};
      if ((has & F_VER) != 0) {
        found.kind = MS_SOURCE_VERSION;
        ok = ms_requirement_parse(r->arena, vals[3], &found.requirement, &why);
      } else if ((has & F_TAG) != 0) {
        found.kind = MS_SOURCE_TAG;
        found.reference = vals[1];
      } else {
        found.kind = MS_SOURCE_SHA;
        found.reference = vals[2];
        ok = ms_package_is_hex(vals[2], 40);
        if (!ok) {
          why = ms_span_of_text("sha must be the full 40-digit lowercase commit");
        }
      }
      const MsSpan spec = ms_message_format(r->arena, "%S#%S", found.url,
                                            found.kind == MS_SOURCE_VERSION ? ms_span_of_text("v0.0.0") : found.reference);
      ok = ok && ms_package_check_spec(r->arena, spec, &why);
      if (ok) {
        dependency_list_push(&r->out->dependencies, found);
      }
    }
  }
  return ok || fail_prefixed(r, entry->value_at, ms_message_format(r->arena, "dependency %S", entry->key), why);
}

static bool text_value(Reader *r, const TomlEntry *entry, MsSpan *value) {
  if (!entry->is_string) {
    return failf(r, entry->value_at, "%S must be a string; write %S = \"%S\"", entry->key, entry->key,
                 ms_project_unquote(entry->text));
  }
  if (ms_project_has_control(entry->text, false)) {
    return failf(r, entry->value_at, "manifest value for %S contains a NUL or control character; remove it", entry->key);
  }
  *value = entry->text;
  return true;
}

typedef enum SectionKind {
  SEC_PROJECT,
  SEC_ALIASES,
  SEC_EMBED,
  SEC_DEPENDENCIES,
  SEC_EFFECTS,
  SEC_WORKSPACE,
  SEC_LINK,
  SEC_LINK_OTHER,
  SEC_UNKNOWN
} SectionKind;

static SectionKind classify_table(MsSpan name) {
  static const struct {
    const char *name;
    SectionKind kind;
  } KNOWN[] = {
      {"project", SEC_PROJECT},       {"aliases", SEC_ALIASES},   {"embed", SEC_EMBED},
      {"dependencies", SEC_DEPENDENCIES}, {"effects", SEC_EFFECTS}, {"workspace", SEC_WORKSPACE},
      {"link", SEC_LINK},             {"link." MS_PROJECT_HOST_OS, SEC_LINK},
  };
  for (size_t i = 0; i < MS_COUNT_OF(KNOWN); i++) {
    if (ms_span_is_text(name, KNOWN[i].name)) {
      return KNOWN[i].kind;
    }
  }
  return (ms_span_is_text(name, "link.linux") || ms_span_is_text(name, "link.macos") ||
          ms_span_is_text(name, "link.windows"))
             ? SEC_LINK_OTHER
             : SEC_UNKNOWN;
}

static bool project_entry(Reader *r, const TomlEntry *entry) {
  static const char *const KEYS[] = {"name", "source", "entry", "version", "effects"};
  const MsSpan key = entry->key;
  size_t k = 0;
  while (k < MS_COUNT_OF(KEYS) && !ms_span_is_text(key, KEYS[k])) {
    k++;
  }
  if (k == MS_COUNT_OF(KEYS)) {
    return failf(r, entry->key_at,
                 "unknown project key %S; [project] accepts name, source, entry, version, and effects", key);
  }
  MsSpan why = {0}, value = {0};
  if (k == 4) {
    return string_list(r, entry, &EFFECT_LIST, &r->out->effects, &r->out->neffects, &why) ||
           fail_prefixed(r, entry->value_at, ms_span_of_text("effects"), why);
  }
  if (!text_value(r, entry, &value)) {
    return false;
  }
  if (k == 3) {
    if (!ms_version_parse(r->arena, value, &r->out->version, &why)) {
      return fail_prefixed(r, entry->value_at, ms_span_of_text("version"), why);
    }
    r->out->has_version = true;
    return true;
  }
  *(k == 0 ? &r->out->name : k == 1 ? &r->out->source : &r->out->entry) = value;
  return true;
}

static bool name_entry(Reader *r, const TomlEntry *entry, bool embed) {
  const MsSpan key = entry->key;
  if (!manifest_valid_alias(key) || ms_span_is_text(key, "@std")) {
    if (embed) {
      return failf(r, entry->key_at,
                   "invalid or reserved embed name %S; embed names look like @assets (start with @, "
                   "letters/digits/underscore) and cannot be @std",
                   key);
    }
    const MsSpan candidate = ms_message_format(r->arena, "@%S", key);
    const MsSpan hint = !ms_span_is_text(key, "std") && manifest_valid_alias(candidate)
                            ? ms_message_format(r->arena, " (did you mean %S?)", candidate)
                            : (MsSpan){0};
    return failf(r, entry->key_at,
                 "invalid or reserved alias %S%S; aliases look like @lib (start with @, "
                 "letters/digits/underscore), cannot be @std, and must map to a path, not another alias",
                 key, hint);
  }
  MsSpan value = {0};
  if (!text_value(r, entry, &value)) {
    return false;
  }
  if (value.len > 0 && value.ptr[0] == '@') {
    return failf(r, entry->value_at,
                 embed ? "invalid embed target %S; map it to a project-local directory, not an alias"
                       : "invalid alias target %S; map it to a project-local path, not another alias",
                 value);
  }
  manifest_name_list_push(embed ? &r->out->embeds : &r->out->aliases, (MsManifestName){.name = key, .target = value});
  return true;
}

static bool section_entry(Reader *r, SectionKind sec, const TomlEntry *entry) {
  MsSpan why = {0};
  const MsSpan *items = NULL;
  size_t count = 0;
  switch (sec) {
  case SEC_PROJECT: return project_entry(r, entry);
  case SEC_ALIASES:
  case SEC_EMBED: return name_entry(r, entry, sec == SEC_EMBED);
  case SEC_DEPENDENCIES: return check_package_name(r, entry) && read_dependency(r, entry);
  case SEC_EFFECTS: {
    MsAllowedEffects allowed = {.name = entry->key};
    if (!string_list(r, entry, &EFFECT_LIST, &allowed.patterns, &allowed.count, &why)) {
      return fail_prefixed(r, entry->value_at, entry->key, why);
    }
    allowed_effects_list_push(&r->out->allowed_effects, allowed);
    return check_package_name(r, entry);
  }
  case SEC_WORKSPACE:
    if (!ms_span_is_text(entry->key, "members")) {
      return failf(r, entry->key_at, "unknown workspace key %S; [workspace] accepts members", entry->key);
    }
    if (!string_list(r, entry, &MEMBER_LIST, &items, &count, &why)) {
      return fail_prefixed(r, entry->value_at, ms_span_of_text("members"), why);
    }
    for (size_t i = 0; i < count; i++) {
      manifest_span_list_push(&r->out->members, items[i]);
    }
    return true;
  case SEC_LINK:
  case SEC_LINK_OTHER:
    if (!ms_span_is_text(entry->key, "files")) {
      return failf(r, entry->key_at,
                   "unknown link key %S; [link] and [link.linux], [link.macos], [link.windows] accept files",
                   entry->key);
    }
    if (!string_list(r, entry, &LINK_LIST, &items, &count, &why)) {
      return fail_prefixed(r, entry->value_at, ms_span_of_text("files"), why);
    }
    for (size_t i = 0; sec == SEC_LINK && i < count; i++) {
      link_file_list_push(&r->out->link_files, (MsLinkFile){.path = items[i], .at = entry->value_at});
    }
    return true;
  case SEC_UNKNOWN: return false;
  }
  return false;
}

static bool read_tables(Reader *r) {
  const TomlEntryList *entries = &r->document->entries;
  if (entries->len > 0 && entries->ptr[0].table < 0) {
    return failf(r, ((MsPos){.line = 1, .column = 1}),
                 "invalid manifest assignment; %S is not a table, so put it under a [project] table "
                 "header: ms.toml starts with [project] and name = \"app\" and source = \"src\" under it",
                 entries->ptr[0].key);
  }
  for (size_t t = 0; t < r->document->tables.len; t++) {
    const TomlTable *table = &r->document->tables.ptr[t];
    const SectionKind sec = classify_table(table->name);
    if (sec == SEC_UNKNOWN) {
      return failf(r, table->at,
                   "unsupported manifest table [%S]; ms.toml supports only [project], [workspace], "
                   "[aliases], [embed], [dependencies], [effects] and [link]: %s",
                   table->name,
                   ms_span_is_text(table->name, "package") ? "rename it to [project] with name, source, and entry"
                                                           : "ms.toml has no other tables");
    }
    r->out->is_workspace = r->out->is_workspace || sec == SEC_WORKSPACE;
    if (sec == SEC_PROJECT) {
      r->out->location = table->at;
    }
    for (size_t i = 0; i < entries->len; i++) {
      if (entries->ptr[i].table == (int32_t)t && !section_entry(r, sec, &entries->ptr[i])) {
        return false;
      }
    }
  }
  return true;
}

static bool collides(Reader *r, MsSpan name) {
  MsSpan unused = {0};
  if (!ms_manifest_find(&r->out->aliases, name, &unused) && !ms_manifest_find(&r->out->embeds, name, &unused)) {
    return false;
  }
  return !failf(r, find_entry(r, "dependencies", name)->key_at,
                "%S is declared in [dependencies] and also as an alias or embed; "
                "rename one so an import names a single thing",
                name);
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
  if (!ms_span_find(message, ms_span_of_text("; check the path, pass a .ms file"), &at)) {
    return message;
  }
  MsSpan head = ms_span_of(message.ptr, at);
  const MsSpan missing = ms_span_of_text("file not found:");
  const bool is_missing = ms_span_starts_with(head, missing);
  if (is_missing) {
    head = ms_span_of(head.ptr + missing.len, head.len - missing.len);
  }
  return ms_message_format(r->arena, "%s%S; this path comes from ms.toml, so create it or correct the value there",
                           is_missing ? "path does not exist:" : "", head);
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
      if (ms_span_is_text(t, "project")) {
        has_proj = true;
      } else if (!ms_span_is_text(t, "workspace")) {
        const MsSpan held = extra != NULL ? r->document->tables.ptr[extra->table].name : (MsSpan){0};
        const int order = extra == NULL ? -1 : ms_span_compare(t, held);
        if (order < 0 || (order == 0 && ms_span_compare(e->key, extra->key) < 0)) {
          extra = e;
        }
      }
    }
    if (!has_proj) {
      return extra == NULL || failf(r, extra->key_at,
                                    "a workspace root without [project] holds only [workspace]; move [%S] "
                                    "into a member or add a [project] table",
                                    r->document->tables.ptr[extra->table].name);
    }
  }
  if (m->name.len == 0 || m->source.len == 0) {
    const char *missing = (m->name.len == 0 && m->source.len == 0) ? "name, source"
                        : m->name.len == 0                        ? "name"
                                                                  : "source";
    return failf(r, m->location,
                 "[project] requires name and source; missing: %s, e.g. name = \"app\", "
                 "source = \"src\" (add entry = \"src/main.ms\" for an executable)",
                 missing);
  }
  const TomlEntry *src_e = find_entry(r, "project", ms_span_of_text("source"));
  MsProjectError cause = {0};
  if (!ms_project_source_path(r->arena, m->root, m->source, NULL, &m->source, &cause)) {
    return fail_at(r, src_e->value_at, manifest_path_message(r, &cause));
  }
  if (!ms_dir_exists(m->source)) {
    return failf(r, src_e->value_at,
                 "project source must be an existing directory; %S does not exist or is not a directory, "
                 "so create it or fix source in [project]",
                 ms_project_quote(r->arena, m->source));
  }
  const TomlEntry *ent_e = find_entry(r, "project", ms_span_of_text("entry"));
  if (ent_e != NULL) {
    if (m->entry.len == 0) {
      return fail_at(r, ent_e->value_at,
                     ms_span_of_text("project entry cannot be empty; omit entry for a library or set it to a .ms file such as \"src/main.ms\""));
    }
    if (!ms_project_source_path(r->arena, m->root, m->entry, NULL, &m->entry, &cause)) {
      return fail_at(r, ent_e->value_at, manifest_path_message(r, &cause));
    }
    if (!ms_span_is_text(ms_path_ext(m->entry), ".ms")) {
      return fail_at(r, ent_e->value_at,
                     ms_span_of_text("entry requires .ms extension; set entry to a .ms file such as \"src/main.ms\""));
    }
    if (!ms_file_is_regular(m->entry)) {
      return failf(r, ent_e->value_at,
                   "project entry must be an existing regular file; create %S or fix entry in [project]", m->entry);
    }
  }
  for (size_t i = 0; i < m->aliases.len; i++) {
    MsManifestName *a = &m->aliases.ptr[i];
    if (!resolve_named(r, find_entry(r, "aliases", a->name)->value_at, a->name, &a->target,
                       "alias %S target cannot be resolved: %S; an alias points at a file or directory inside "
                       "this project root; to use code from another repository, add it under [dependencies]")) {
      return false;
    }
  }
  if (!manifest_check_packages(r)) {
    return false;
  }
  MsSpan unused = {0};
  for (size_t i = 0; i < m->embeds.len; i++) {
    MsManifestName *e = &m->embeds.ptr[i];
    const TomlEntry *entry = find_entry(r, "embed", e->name);
    if (ms_manifest_find(&m->aliases, e->name, &unused)) {
      return failf(r, entry->key_at,
                   "%S is declared in both [aliases] and [embed]; rename one so an import names a single thing",
                   e->name);
    }
    if (!resolve_named(r, entry->value_at, e->name, &e->target,
                       "embed %S target cannot be resolved: %S; keep embedded directories inside the project root")) {
      return false;
    }
    if (!ms_dir_exists(e->target)) {
      return failf(r, entry->value_at,
                   "embed %S must name an existing directory; %S is not one, so create it or fix the path in [embed]",
                   e->name, ms_project_quote(r->arena, e->target));
    }
  }
  for (size_t i = 0; i < m->link_files.len; i++) {
    MsLinkFile *f = &m->link_files.ptr[i];
    if (!resolve_named(r, f->at, f->path, &f->path,
                       "link file %S cannot be resolved: %S; [link] names native files inside "
                       "this project root, so create it or fix the path")) {
      return false;
    }
    if (!ms_file_is_regular(f->path)) {
      return failf(r, f->at, "link file %S is not a file; build it first or fix the path in [link]", f->path);
    }
  }
  return true;
}

bool ms_manifest_find(const ManifestNameList *list, MsSpan name, MsSpan *target) {
  const MsManifestName *hit = ms_project_find_key(list->ptr, list->len, sizeof(MsManifestName), name);
  if (hit != NULL) {
    *target = hit->target;
  }
  return hit != NULL;
}

bool ms_manifest_read(MsArena *arena, MsSpan filename, MsManifest *out, MsProjectError *error) {
  _Static_assert(offsetof(MsDependency, name) == 0 && offsetof(MsManifestName, name) == 0 &&
                     offsetof(MsAllowedEffects, name) == 0,
                 "name must be at offset 0");
  *out = (MsManifest){.location = {.offset = 0, .line = 1, .column = 1}, .file = ms_path_file_name(filename)};
  if (!ms_project_real_parent(arena, filename, &out->root, error)) {
    return false;
  }
  MsBytes bytes = {0};
  if (!ms_file_read(filename, &bytes)) {
    return ms_project_error_path(error, "open", filename, errno);
  }
  out->configuration = ms_arena_copy(arena, ms_bytes_span(&bytes));
  ms_bytes_free(&bytes);
  size_t bom = 0;
  const MsSpan stripped = ms_project_strip_bom(out->configuration, &bom);
  TomlDocument doc = {0};
  Reader reader = {.arena = arena, .out = out, .document = &doc, .error = error};
  MsPos at = {0};
  MsSpan msg = {0};
  bool ok = (toml_parse(arena, stripped, bom, &doc, &at, &msg) || fail_at(&reader, at, msg)) && read_tables(&reader);
  if (out->dependencies.len > 1) {
    ms_sort((uint8_t *)out->dependencies.ptr, out->dependencies.len, sizeof(MsDependency), ms_sort_compare_spans, NULL);
  }
  if (out->path_dependencies.len > 1) {
    ms_sort((uint8_t *)out->path_dependencies.ptr, out->path_dependencies.len, sizeof(MsManifestName),
            ms_sort_compare_spans, NULL);
  }
  if (out->allowed_effects.len > 1) {
    ms_sort((uint8_t *)out->allowed_effects.ptr, out->allowed_effects.len, sizeof(MsAllowedEffects),
            ms_sort_compare_spans, NULL);
  }
  ok = ok && check_project(&reader);
  toml_free(&doc);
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
    if (ms_project_path_within(root, path) && (best == NULL || root.len > best->root.len)) {
      best = &manifest->packages[i];
    }
  }
  return best;
}

const MsManifest *ms_manifest_scope(const MsManifest *manifest, MsSpan importer) {
  const MsPackage *package = ms_manifest_package_of(manifest, importer);
  return package == NULL ? manifest : package->manifest;
}
