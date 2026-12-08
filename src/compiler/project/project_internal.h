/* compiler/project/project_internal.h: internal types and helpers shared across compiler/project. */
#ifndef MS_PROJECT_INTERNAL_H
#define MS_PROJECT_INTERNAL_H

#include "base/intern.h"
#include "base/strbuild.h"
#include "compiler/project/manifest.h"

/* ---- paths, diagnostics, discovery, embed & local import resolution ---- */

/* The absolute, cleaned spelling of `target`; false, with `error` set, when the working directory is unknown. */
MS_NODISCARD bool ms_project_absolute_path(MsArena *arena, MsSpan target, MsSpan *absolute, MsProjectError *error);

void ms_project_error_message(MsProjectError *error, MsSpan message);
void ms_project_error_path(MsProjectError *error, const char *op, MsSpan path, int os_error);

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

/* ---- TOML subset ---- */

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

/* ---- manifest reader ---- */

typedef struct Reader {
  MsArena *arena;
  MsManifest *out;
  const TomlDocument *document;
  MsProjectError *error;
} Reader;

bool manifest_fail_at(Reader *r, MsPos at, MsSpan message);
MsSpan manifest_formatted(Reader *r, const char *format, MsSpan a, MsSpan b);
bool manifest_valid_alias(MsSpan key);
const TomlEntry *manifest_find_entry(const Reader *r, const char *table, MsSpan key);
bool manifest_package_entry(Reader *r, const TomlTable *table, const TomlEntry *entry);
bool manifest_link_table(MsSpan name);
bool manifest_project_effects(Reader *r, const TomlEntry *entry);
bool manifest_project_version(Reader *r, const TomlEntry *entry, MsSpan text);
void manifest_sort_packages(MsManifest *manifest);
bool manifest_check_packages(Reader *r);

/* ---- internal workspace & semver ---- */

MS_NODISCARD bool ms_workspace_root_members(MsArena *arena, MsSpan manifest, MsWorkspace *out, bool *found,
                                            MsProjectError *error);
const MsWorkspaceMember *ms_workspace_member_at(const MsWorkspace *workspace, MsSpan dir);

MS_NODISCARD bool ms_version_parse(MsArena *arena, MsSpan text, MsVersion *out, MsSpan *why);
MS_NODISCARD bool ms_version_of_tag(MsArena *arena, MsSpan tag, MsVersion *out);
MsBucket ms_version_bucket(const MsVersion *version);
int ms_version_compare(const MsVersion *a, const MsVersion *b);
void ms_version_append(MsStrBuild *out, const MsVersion *version);
MsBucket ms_requirement_bucket(const MsRequirement *requirement);
bool ms_requirement_matches(const MsRequirement *requirement, const MsVersion *version);
void ms_requirement_append(MsStrBuild *out, const MsRequirement *requirement);
bool ms_bucket_equal(MsBucket a, MsBucket b);

/* ---- internal package specs, attach & lock ---- */

MS_NODISCARD bool ms_package_check_spec(MsArena *arena, MsSpan spec, MsSpan *why);
MS_NODISCARD bool ms_package_attach(MsArena *arena, MsManifest *project, MsProjectError *error);
MS_NODISCARD bool ms_package_verify_file(MsArena *arena, const MsPackage *package, MsSpan relative, MsSpan bytes,
                                         MsProjectError *error);
bool attach_check_effects(MsArena *arena, const MsManifest *scope, MsSpan alias, MsSpan id, MsSpan asker,
                          const MsManifest *package, MsProjectError *error);

MsSpan ms_lock_repo_key(MsArena *arena, MsSpan url);
MsSpan ms_lock_copy_id(MsArena *arena, MsSpan url, MsSpan reference);
MS_NODISCARD bool ms_lock_id_of_spec(MsArena *arena, MsSpan spec, MsSpan *id);
MS_NODISCARD bool ms_lock_entry_version(MsArena *arena, const MsLockEntry *entry, MsVersion *out);

/* ---- internal dependency solver ---- */

MS_NODISCARD bool ms_resolve_check_version(MsArena *arena, const char *what, MsSpan url, MsSpan reference,
                                           const MsManifest *manifest, MsSpan *error);
MsSpan ms_dependency_describe(MsArena *arena, const MsDependency *dependency);

typedef struct Ask {
  MsSpan asker; /* `the project` or a copy's id */
  MsSpan alias;
  const MsDependency *dep;
  MsSpan repo;
  bool nested;
} Ask;

typedef struct Group {
  MsSpan repo;
  bool has_bucket;
  MsBucket bucket;
} Group;

typedef struct Choice {
  Group group;
  MsSpan url;
  MsSpan reference;
} Choice;

typedef struct Download {
  MsSpan url;
  MsSpan reference;
  MsFetched fetched;
} Download;

typedef struct VersionTag {
  MsVersion version;
  MsSpan tag;
} VersionTag;

typedef struct TagSet {
  MsSpan repo;
  VersionTag *tags;
  size_t count;
} TagSet;

MS_LIST_DEFINE(AskList, ask_list, Ask)
MS_LIST_DEFINE(ChoiceList, choice_list, Choice)
MS_LIST_DEFINE(DownloadList, download_list, Download)
MS_LIST_DEFINE(TagSetList, tag_set_list, TagSet)
MS_LIST_DEFINE(AskPointerList, ask_pointer_list, const Ask *)

typedef struct Solver {
  MsArena *arena;
  const MsResolveRequest *request;
  AskList asks;
  ChoiceList chosen;
  DownloadList downloads;
  TagSetList tags;
  MsSpan *error;
} Solver;

bool span_in_list(const MsSpan *names, size_t count, MsSpan name);
const Download *find_download(const Solver *s, MsSpan url, MsSpan reference);
bool solver_fail(Solver *s, MsSpan message);
bool solver_choose(Solver *s, ChoiceList *next);

#endif
