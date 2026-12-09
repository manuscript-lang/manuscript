/* cli/package_solve.h: dependency resolution for the package commands, and what they write: ms.lock and package indexes. */
#ifndef MS_CLI_PACKAGE_SOLVE_H
#define MS_CLI_PACKAGE_SOLVE_H

#include "compiler/project/manifest.h"

/* The text of ms.lock for entries sorted by id. */
MsSpan ms_lock_text(MsArena *arena, const MsLockEntry *entries, size_t count);

/* The index of the files under `directory`, ignoring a top-level `.git`: one line per file in byte order of its `/`
 * path, holding the path, a zero byte and the SHA-256 of its bytes. Its own SHA-256 is the package hash. */
MS_NODISCARD bool ms_lock_index_tree(MsArena *arena, MsSpan directory, MsSpan *index, MsSpan *error);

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

#endif
