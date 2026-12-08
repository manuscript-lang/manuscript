/* compiler/project/project_internal.h: internal types and helpers shared across compiler/project. */
#ifndef MS_PROJECT_INTERNAL_H
#define MS_PROJECT_INTERNAL_H

#include "base/intern.h"
#include "base/strbuild.h"
#include "compiler/project/manifest.h"

/* ---- shared project helpers, paths & diagnostics ---- */

MS_NODISCARD bool ms_project_absolute_path(MsArena *arena, MsSpan target, MsSpan *absolute, MsProjectError *error);
void ms_project_error_message(MsProjectError *error, MsSpan message);
void ms_project_error_path(MsProjectError *error, const char *op, MsSpan path, int os_error);
MsSpan ms_project_join(MsArena *arena, MsSpan base, MsSpan name);
/* Canonicalizes `path` into `*out`; fills an `lstat` error when `error != NULL` and returns false on failure. */
MS_NODISCARD bool ms_project_real_path(MsArena *arena, MsSpan path, MsSpan *out, MsProjectError *error);
MsSpan ms_project_strip_bom(MsSpan text, size_t *bom);
bool ms_project_split_spec(MsSpan spec, MsSpan *url, MsSpan *reference);
bool ms_project_span_in(const MsSpan *items, size_t count, MsSpan item);

/* ---- import resolution, discovery & [embed] ---- */

MS_NODISCARD bool ms_project_resolve_in(MsArena *arena, const MsManifest *manifest, MsSpan root,
                                        const MsOverlay *overlay, MsSpan importer, MsSpan path,
                                        MsSpan *canonical, MsProjectError *error);
MS_NODISCARD bool ms_project_source_path(MsArena *arena, MsSpan root, MsSpan path, const MsOverlay *overlay,
                                         MsSpan *canonical, MsProjectError *error);
MsSpan ms_project_explain(MsArena *arena, const MsProjectError *error, MsSpan import_path);
MsSpan ms_project_explain_absolute(MsArena *arena, const MsProjectError *error, MsSpan import_path);

MS_NODISCARD bool ms_project_discover(MsArena *arena, MsSpan root, MsSpan source, bool include_source,
                                      MsSpanList *files, MsProjectError *error);

MS_NODISCARD bool ms_project_embed_generate(MsArena *arena, MsSpan name, MsSpan directory, MsSpan *source,
                                            MsProjectError *error);
MsSpan ms_project_embed_module_path(MsArena *arena, MsSpan root, MsSpan name);
MS_NODISCARD bool ms_project_embed_of(MsArena *arena, const MsManifest *manifest, MsSpan canonical,
                                      MsSpan *name, MsSpan *directory);

/* ---- TOML subset & manifest validation ---- */

typedef struct TomlTable {
  MsSpan name;
  MsPos at; /* the `[` of the header */
} TomlTable;

typedef enum TomlKind { TOML_OTHER, TOML_STRING, TOML_ARRAY, TOML_TABLE } TomlKind;

typedef struct TomlValue {
  MsSpan key;
  MsSpan text; /* the string decoded, or the raw text of any other value */
  bool is_string;
  MsPos at;
} TomlValue;

typedef struct TomlEntry {
  int32_t table; /* index in the document's tables, or -1 before the first header */
  MsSpan key;
  MsSpan text;    /* the string value decoded, or the raw text of any other value */
  bool is_string; /* the value is a string */
  TomlKind kind;
  size_t first, count; /* an array or inline table: its elements are document->values[first .. first + count) */
  MsPos key_at, value_at;
} TomlEntry;

MS_LIST_DEFINE(TomlTableList, toml_table_list, TomlTable)
MS_LIST_DEFINE(TomlEntryList, toml_entry_list, TomlEntry)
MS_LIST_DEFINE(TomlValueList, toml_value_list, TomlValue)

typedef struct TomlDocument {
  TomlTableList tables;
  TomlEntryList entries;
  TomlValueList values;
} TomlDocument;

MS_NODISCARD bool toml_parse(MsArena *arena, MsSpan text, size_t bom, TomlDocument *out, MsPos *error_at,
                             MsSpan *error_text);
void toml_free(TomlDocument *document);
bool manifest_valid_alias(MsSpan key);

/* ---- workspaces, semver, packages, lock & solver internals ---- */

MS_NODISCARD bool ms_workspace_root_members(MsArena *arena, MsSpan manifest, MsWorkspace *out, bool *found,
                                            MsProjectError *error);

MS_NODISCARD bool ms_version_parse(MsArena *arena, MsSpan text, MsVersion *out, MsSpan *why);
MS_NODISCARD bool ms_version_of_tag(MsArena *arena, MsSpan tag, MsVersion *out);
MsBucket ms_version_bucket(const MsVersion *version);
int ms_version_compare(const MsVersion *a, const MsVersion *b);
void ms_version_append(MsStrBuild *out, const MsVersion *version);
MsBucket ms_requirement_bucket(const MsRequirement *requirement);
bool ms_requirement_matches(const MsRequirement *requirement, const MsVersion *version);
void ms_requirement_append(MsStrBuild *out, const MsRequirement *requirement);
bool ms_bucket_equal(MsBucket a, MsBucket b);

MS_NODISCARD bool ms_package_check_spec(MsArena *arena, MsSpan spec, MsSpan *why);
MS_NODISCARD bool ms_package_attach(MsArena *arena, MsManifest *project, MsProjectError *error);
MS_NODISCARD bool ms_package_verify_file(MsArena *arena, const MsPackage *package, MsSpan relative, MsSpan bytes,
                                         MsProjectError *error);

MsSpan ms_lock_repo_key(MsArena *arena, MsSpan url);
MsSpan ms_lock_copy_id(MsArena *arena, MsSpan url, MsSpan reference);
MS_NODISCARD bool ms_lock_id_of_spec(MsArena *arena, MsSpan spec, MsSpan *id);
MS_NODISCARD bool ms_lock_entry_version(MsArena *arena, const MsLockEntry *entry, MsVersion *out);

MS_NODISCARD bool ms_resolve_check_version(MsArena *arena, const char *what, MsSpan url, MsSpan reference,
                                           const MsManifest *manifest, MsSpan *error);
MsSpan ms_dependency_describe(MsArena *arena, const MsDependency *dependency);

#endif
