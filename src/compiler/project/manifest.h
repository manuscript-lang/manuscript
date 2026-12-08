/* compiler/project/manifest.h: ms.toml, workspaces, semver requirements, ms.lock, dependency resolution, and
 * manifest edits. */
#ifndef MS_PROJECT_MANIFEST_H
#define MS_PROJECT_MANIFEST_H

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
  uint64_t major;
  bool has_minor, has_patch;
  uint64_t minor, patch;
  const MsSpan *pre;
  size_t npre;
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
  const MsSpan *effects;                /* [project] effects */
  size_t neffects;
} MsManifest;

/* Reads and validates the manifest at `filename` (absolute). False with *error filled. */
MS_NODISCARD bool ms_manifest_read(MsArena *arena, MsSpan filename, MsManifest *out, MsProjectError *error);

void ms_manifest_free(MsManifest *manifest);

/* The package that holds `path` (the longest matching root), or NULL. */
const MsPackage *ms_manifest_package_of(const MsManifest *manifest, MsSpan path);

/* The manifest whose aliases and dependencies apply to imports written in `importer`. */
const MsManifest *ms_manifest_scope(const MsManifest *manifest, MsSpan importer);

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
/* The text of ms.lock for entries sorted by id. */
MsSpan ms_lock_text(MsArena *arena, const MsLockEntry *entries, size_t count);

/* The directory holding fetched packages, one subdirectory per content hash. */
MsSpan ms_lock_cache_dir(MsArena *arena);
/* `<cache>/<hash>.index`, where the index of a package is stored beside its directory. */
MsSpan ms_lock_index_path(MsArena *arena, MsSpan cache, MsSpan hash);

/* The index of the files under `directory`, ignoring a top-level `.git`: one line per file in byte order of its `/`
 * path, holding the path, a zero byte and the SHA-256 of its bytes. Its own SHA-256 is the package hash. */
MS_NODISCARD bool ms_lock_index_tree(MsArena *arena, MsSpan directory, MsSpan *index, MsSpan *error);
/* The package hash: the SHA-256 of the index, as 64 hexadecimal digits. */
MsSpan ms_lock_hash_index(MsArena *arena, MsSpan index);

/* ---- dependency resolution ---- */

/* A downloaded package: the lock entry that pins it and its manifest. */
typedef struct MsFetched {
  MsLockEntry entry;
  const MsManifest *manifest;
} MsFetched;

/* What the resolver needs from the network and the cache. Each call fills `*error` when it fails. */
typedef struct MsRemote {
  void *self;
  /* The tag names of the repository at `url`. */
  bool (*tags)(void *self, MsArena *arena, MsSpan url, MsSpan **tags, size_t *count, MsSpan *error);
  /* Downloads `url` at `reference` (a tag or a 40-digit commit) and reads its manifest. With `locked`, fetches exactly
   * that revision and checks its hash. `nested` limits the transport to `https`. */
  bool (*fetch)(void *self, MsArena *arena, MsSpan url, MsSpan reference, const MsLockEntry *locked, bool nested,
                MsFetched *out, MsSpan *error);
} MsRemote;

/* A manifest and the name diagnostics call its asker: `the project` or a workspace member. */
typedef struct MsRoot {
  MsSpan name;
  const MsManifest *manifest;
} MsRoot;

typedef struct MsResolveRequest {
  const MsRoot *roots;
  size_t nroots;
  const MsLockEntry *old; /* the existing lock, sorted by id; its picks are kept while they satisfy every requirement */
  size_t nold;
  const MsSpan *update; /* names whose repositories are picked again */
  size_t nupdate;
  const MsRemote *remote;
} MsResolveRequest;

/* One picked copy of a repository. */
typedef struct MsCopy {
  MsSpan id;
  MsSpan url;
  MsSpan reference; /* the tag or commit it was fetched at */
  MsLockEntry entry;
  const MsManifest *manifest;
} MsCopy;

typedef struct MsRootName {
  MsSpan alias;
  MsSpan id; /* the copy the name reaches */
} MsRootName;

typedef struct MsResolved {
  MsCopy *copies; /* sorted by id */
  size_t ncopies;
  MsRootName *roots; /* sorted by alias */
  size_t nroots;
} MsResolved;

/* Resolves the dependencies of the roots. On failure `*error` says why. Results live in `arena`. */
MS_NODISCARD bool ms_resolve(MsArena *arena, const MsResolveRequest *request, MsResolved *out, MsSpan *error);

/* ---- manifest edits ---- */

/* The dependency `name = { url = ..., <kind> = <pin> }` to add. */
typedef struct MsDependencyEdit {
  MsSpan name;
  MsSpan url;
  MsSourceKind kind;
  MsSpan pin; /* the tag, the commit or the version requirement */
} MsDependencyEdit;

/* The name `ms add` gives a repository URL: its last path segment without `.git` and without a leading `ms-`, so
 * `https://github.com/acme/ms-pg.git` is `@pg`. False when that is not a valid name. */
MS_NODISCARD bool ms_edit_default_name(MsArena *arena, MsSpan url, MsSpan *name);

/* `text` with the dependency under `[dependencies]`. On failure `*error` says why. */
MS_NODISCARD bool ms_edit_add_dependency(MsArena *arena, MsSpan text, const MsDependencyEdit *dependency,
                                         MsSpan *out, MsSpan *error);

/* `text` allowing `name` the `effects` it declares, under `[effects]`. */
MS_NODISCARD bool ms_edit_allow_effects(MsArena *arena, MsSpan text, MsSpan name, const MsSpan *effects,
                                        size_t count, MsSpan *out, MsSpan *error);

/* `text` without `name` in `[dependencies]` and `[effects]`; false when it was not a dependency. */
MS_NODISCARD bool ms_edit_remove_dependency(MsArena *arena, MsSpan text, MsSpan name, MsSpan *out,
                                            MsSpan *error);

#endif
