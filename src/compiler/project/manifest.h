/* compiler/project/manifest.h: ms.toml, workspaces, semver requirements, and ms.lock. */
#ifndef MS_PROJECT_MANIFEST_H
#define MS_PROJECT_MANIFEST_H

#include "compiler/project/lint_config.h"
#include "compiler/project/project.h"

typedef struct MsVersion { uint64_t major, minor, patch; const MsSpan *pre; size_t npre; } MsVersion;
typedef enum MsBucketKind { MS_BUCKET_MAJOR, MS_BUCKET_MINOR, MS_BUCKET_PATCH } MsBucketKind;
typedef struct MsBucket { MsBucketKind kind; uint64_t number; } MsBucket;
typedef enum MsRequirementOp { MS_REQ_CARET, MS_REQ_TILDE, MS_REQ_EXACT } MsRequirementOp;
typedef struct MsRequirement { MsRequirementOp op; MsVersion ver; uint8_t parts; } MsRequirement;

MS_NODISCARD bool ms_requirement_parse(MsArena *arena, MsSpan text, MsRequirement *out, MsSpan *why);

typedef struct MsManifestName { MsSpan name, target; } MsManifestName;
MS_LIST_DEFINE(ManifestNameList, manifest_name_list, MsManifestName)

typedef enum MsSourceKind { MS_SOURCE_TAG, MS_SOURCE_SHA, MS_SOURCE_VERSION } MsSourceKind;
typedef struct MsLinkFile { MsSpan path; MsPos at; } MsLinkFile;
MS_LIST_DEFINE(LinkFileList, link_file_list, MsLinkFile)

typedef struct MsDependency { MsSpan name, url; MsSourceKind kind; MsSpan reference; MsRequirement requirement; } MsDependency;
MS_LIST_DEFINE(DependencyList, dependency_list, MsDependency)

typedef struct MsAllowedEffects { MsSpan name; const MsSpan *patterns; size_t count; } MsAllowedEffects;
MS_LIST_DEFINE(AllowedEffectsList, allowed_effects_list, MsAllowedEffects)
MS_LIST_DEFINE(ManifestSpanList, manifest_span_list, MsSpan)
MS_LIST_DEFINE(LintSettingList, lint_setting_list, MsLintSetting)
MS_LIST_DEFINE(LintBannedList, lint_banned_list, MsLintBanned)

typedef struct MsPackageFile { MsSpan path, hash; } MsPackageFile;
typedef struct MsPackage {
  MsSpan id, key, spec, root; struct MsManifest *manifest;
  MsPackageFile *files; size_t nfiles; bool member;
} MsPackage;

typedef struct MsManifest {
  MsSpan root, file, configuration, name, source, entry;
  MsPos location;
  ManifestNameList aliases, embeds;
  DependencyList dependencies;
  LinkFileList link_files;
  ManifestNameList path_dependencies;
  AllowedEffectsList allowed_effects;
  ManifestNameList deps;
  MsPackage *packages; size_t npackages;
  bool is_workspace;
  ManifestSpanList members;
  bool has_version; MsVersion version;
  MsLintConfig lint;
  LintSettingList lint_settings;
  LintBannedList lint_banned;
  const MsSpan *effects; size_t neffects;
  bool has_effects, has_link;
} MsManifest;

MS_NODISCARD bool ms_manifest_read(MsArena *arena, MsSpan filename, MsManifest *out, MsProjectError *error);
void ms_manifest_free(MsManifest *manifest);
MS_NODISCARD bool ms_manifest_find(const ManifestNameList *list, MsSpan name, MsSpan *target);

typedef struct MsWorkspaceMember { MsSpan name, root; } MsWorkspaceMember;
MS_LIST_DEFINE(WorkspaceMemberList, workspace_member_list, MsWorkspaceMember)
typedef struct MsWorkspace { MsSpan root; WorkspaceMemberList members; } MsWorkspace;

MS_NODISCARD bool ms_workspace_find(MsArena *arena, MsSpan manifest, MsWorkspace *out, bool *found, MsProjectError *error);
MsSpan ms_workspace_manifest(MsArena *arena, const MsWorkspaceMember *member);
void ms_workspace_free(MsWorkspace *workspace);

bool ms_package_is_hex(MsSpan text, size_t len);

typedef struct MsLockEntry { MsSpan id, spec, revision, sha256; } MsLockEntry;
MS_LIST_DEFINE(MsLockList, ms_lock_list, MsLockEntry)

MS_NODISCARD bool ms_lock_read(MsArena *arena, MsSpan root, MsLockList *out, MsSpan *error);
MsSpan ms_lock_cache_dir(MsArena *arena);
MsSpan ms_lock_index_path(MsArena *arena, MsSpan cache, MsSpan hash);
MsSpan ms_lock_hash_index(MsArena *arena, MsSpan index);

#endif
