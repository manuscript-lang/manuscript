/* compiler/project/manifest.h: ms.toml, workspaces, semver requirements, ms.lock, dependency resolution, and
 * manifest edits. */
#ifndef MS_PROJECT_MANIFEST_H
#define MS_PROJECT_MANIFEST_H

#include "compiler/project/lint_config.h"
#include "compiler/project/project.h"

/* ---- semver requirements ---- */

typedef struct MsVersion {
  uint64_t major, minor, patch;
  const MsSpan *pre; /* the dot-separated pre-release identifiers; none for a release */
  size_t npre;
} MsVersion;

typedef enum MsBucketKind { MS_BUCKET_MAJOR, MS_BUCKET_MINOR, MS_BUCKET_PATCH } MsBucketKind;

/* The versions that may share one copy: `1.x` for a major of 1 or more, `0.4.x` for a zero major, and one
 * exact version for `0.0.x`. */
typedef struct MsBucket {
  MsBucketKind kind;
  uint64_t number;
} MsBucket;

typedef enum MsRequirementOp { MS_REQ_CARET, MS_REQ_TILDE, MS_REQ_EXACT } MsRequirementOp;

typedef struct MsRequirement {
  MsRequirementOp op;
  MsVersion ver;
  uint8_t parts;
} MsRequirement;

MS_NODISCARD bool ms_requirement_parse(MsArena *arena, MsSpan text, MsRequirement *out, MsSpan *why);

/* ---- manifest & package graph ---- */

typedef struct MsManifestName {
  MsSpan name;   /* `@lib` */
  MsSpan target; /* canonical file or directory */
} MsManifestName;

MS_LIST_DEFINE(ManifestNameList, manifest_name_list, MsManifestName)

/* Where a dependency comes from: a tag, a commit, or a semver requirement on the repository's tags. */
typedef enum MsSourceKind { MS_SOURCE_TAG, MS_SOURCE_SHA, MS_SOURCE_VERSION } MsSourceKind;

/* One file of `[link]`: written relative to the project root, canonical once the manifest is read. */
typedef struct MsLinkFile {
  MsSpan path;
  MsPos at;
} MsLinkFile;

MS_LIST_DEFINE(LinkFileList, link_file_list, MsLinkFile)

/* One git entry of `[dependencies]`: `@pg = { url = "...", version = "1.0" }`. */
typedef struct MsDependency {
  MsSpan name;
  MsSpan url;
  MsSourceKind kind;
  MsSpan reference;          /* the tag or the commit */
  MsRequirement requirement; /* MS_SOURCE_VERSION */
} MsDependency;

MS_LIST_DEFINE(DependencyList, dependency_list, MsDependency)

/* `[effects]`: the effects this project allows one dependency. */
typedef struct MsAllowedEffects {
  MsSpan name;
  const MsSpan *patterns;
  size_t count;
} MsAllowedEffects;

MS_LIST_DEFINE(AllowedEffectsList, allowed_effects_list, MsAllowedEffects)
MS_LIST_DEFINE(ManifestSpanList, manifest_span_list, MsSpan)
MS_LIST_DEFINE(LintSettingList, lint_setting_list, MsLintSetting)
MS_LIST_DEFINE(LintBannedList, lint_banned_list, MsLintBanned)

/* A package a project reaches: a fetched copy checked against the lock, or a workspace member. */
typedef struct MsPackageFile {
  MsSpan path; /* below the package root, `/` separated */
  MsSpan hash; /* the expected SHA-256, lowercase hex */
} MsPackageFile;

typedef struct MsPackage {
  MsSpan id;   /* `github.com/acme/wire@v1.4.2`, or `workspace/<member>` */
  MsSpan key;  /* what diagnostics call the copy: `@` and its id */
  MsSpan spec; /* the lock's `url#tag`, or `workspace member <name>` */
  MsSpan root; /* the canonical directory holding the package files */
  struct MsManifest *manifest;
  MsPackageFile *files; /* the verified index; none for a member */
  size_t nfiles;
  bool member; /* a workspace member: its files are the project's own, so they are not hashed */
} MsPackage;

typedef struct MsManifest {
  MsSpan root;          /* canonical directory of the manifest */
  MsSpan file;          /* the manifest's file name */
  MsSpan configuration; /* the text as read */
  MsSpan name;
  MsSpan source;        /* canonical source directory */
  MsSpan entry;         /* canonical entry file; empty for a library */
  MsPos location;       /* the [project] header, or 1:1 */
  ManifestNameList aliases;
  ManifestNameList embeds;
  DependencyList dependencies;          /* sorted by name */
  LinkFileList link_files;              /* [link] files, then this OS's [link.<os>] files: native objects and archives to link in order */
  ManifestNameList path_dependencies;   /* `{ path = "../util" }`: name and canonical member directory, sorted */
  AllowedEffectsList allowed_effects;   /* sorted by name */
  ManifestNameList deps;                /* dependency names and the source directory of the package each reaches */
  MsPackage *packages;                  /* every package reached, however deep, sorted by id; only in a project */
  size_t npackages;
  bool is_workspace;                    /* a [workspace] table is present */
  ManifestSpanList members;             /* [workspace] members, as written */
  bool has_version;                     /* [project] version */
  MsVersion version;
  MsLintConfig lint;                    /* [lint], [lint.rules], [lint.limits], [lint.banned]; the defaults without them */
  LintSettingList lint_settings;        /* the entries `lint.rules` points at */
  LintBannedList lint_banned;           /* the entries `lint.banned` points at */
  const MsSpan *effects;                /* [project] effects */
  size_t neffects;
} MsManifest;

/* Reads and validates the manifest at `filename` (absolute). False with *error filled. */
MS_NODISCARD bool ms_manifest_read(MsArena *arena, MsSpan filename, MsManifest *out, MsProjectError *error);

void ms_manifest_free(MsManifest *manifest);

/* The target of alias or embed `name` (with its `@`), or false. */
MS_NODISCARD bool ms_manifest_find(const ManifestNameList *list, MsSpan name, MsSpan *target);

/* ---- workspaces ---- */

typedef struct MsWorkspaceMember {
  MsSpan name; /* [project] name, unique in the workspace */
  MsSpan root; /* the canonical directory holding the member's ms.toml */
} MsWorkspaceMember;

MS_LIST_DEFINE(WorkspaceMemberList, workspace_member_list, MsWorkspaceMember)

/* A workspace root and the members it lists, the root's own project first when it has one. */
typedef struct MsWorkspace {
  MsSpan root; /* the canonical directory holding the root ms.toml and ms.lock */
  WorkspaceMemberList members;
} MsWorkspace;

/* The workspace that contains the project whose `ms.toml` is `manifest` (absolute): the manifest itself when it has
 * [workspace], else the nearest ancestor manifest that lists this directory. `*found` is false for a project outside
 * any workspace. */
MS_NODISCARD bool ms_workspace_find(MsArena *arena, MsSpan manifest, MsWorkspace *out, bool *found,
                                    MsProjectError *error);

/* The manifest file of `member`, in the arena. */
MsSpan ms_workspace_manifest(MsArena *arena, const MsWorkspaceMember *member);

void ms_workspace_free(MsWorkspace *workspace);

/* ---- packages & lock ---- */

/* Whether `text` is `len` lowercase hexadecimal digits. */
bool ms_package_is_hex(MsSpan text, size_t len);

/* One line of ms.lock. */
typedef struct MsLockEntry {
  MsSpan id;       /* the key: `github.com/acme/wire@v1.4.2` */
  MsSpan spec;     /* the manifest value, `url#tag` */
  MsSpan revision; /* the full commit the tag pointed to, 40 lowercase hex digits */
  MsSpan sha256;   /* the hash of the package files, 64 lowercase hex digits */
} MsLockEntry;

MS_LIST_DEFINE(MsLockList, ms_lock_list, MsLockEntry)

/* Parses `<root>/ms.lock` into entries sorted by id. A missing file is an empty lock. On failure `*error` says why. */
MS_NODISCARD bool ms_lock_read(MsArena *arena, MsSpan root, MsLockList *out, MsSpan *error);

/* The directory holding fetched packages, one subdirectory per content hash. */
MsSpan ms_lock_cache_dir(MsArena *arena);
/* `<cache>/<hash>.index`, where the index of a package is stored beside its directory. */
MsSpan ms_lock_index_path(MsArena *arena, MsSpan cache, MsSpan hash);

/* The package hash: the SHA-256 of the index, as 64 hexadecimal digits. */
MsSpan ms_lock_hash_index(MsArena *arena, MsSpan index);

#endif
