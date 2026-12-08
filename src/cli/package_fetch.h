/* cli/package_fetch.h: the network and the cache as the resolver sees them: tags from `git ls-remote`, packages
 * downloaded with git into the content-addressed cache. */
#ifndef MS_CLI_PACKAGE_FETCH_H
#define MS_CLI_PACKAGE_FETCH_H

#include "compiler/project/manifest.h"
#include "cli/package_git.h"

typedef struct MsGitRemote {
  MsGit git;
  MsRemote remote;
} MsGitRemote;

/* Prepares a remote backed by git; false with `*error` when git's scratch space cannot be made. */
MS_NODISCARD bool ms_git_remote_open(MsGitRemote *remote, MsArena *arena, MsSpan *error);
void ms_git_remote_close(MsGitRemote *remote);

#endif
