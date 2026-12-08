/* compiler/link/link_job.h: what link.c and the host backends in link_hosts.c share. */
#ifndef MS_COMPILER_LINK_LINK_JOB_H
#define MS_COMPILER_LINK_LINK_JOB_H

#include "compiler/link/link.h"

MS_LIST_DEFINE(LinkArgList, link_arg_list, MsString)

/* One link in progress. Ownership: the job owns its arguments and the scratch directory name. */
typedef struct LinkJob {
  const LinkOptions *options; /* borrowed */
  const LinkRequest *request; /* borrowed */
  LinkArgList args;           /* owned: the lld command line */
  MsString scratch;           /* owned: a directory made for this link and removed afterwards; empty if none */
  bool has_debug;             /* whether the object or inputs carry debug info */
} LinkJob;

void link_job_push(LinkJob *job, MsSpan argument);
void link_job_push_text(LinkJob *job, const char *literal);
void link_job_push_all(LinkJob *job, const char *const *literals, size_t count);
void link_job_push_in(LinkJob *job, MsSpan directory, const char *name);
MsString link_suffix(MsSpan base, const char *suffix);

/* Host backend entry points (implemented in link_hosts.c). */
MS_NODISCARD bool link_host_prepare(LinkJob *job, MsStrBuild *why);
MS_NODISCARD bool link_host_finish(LinkJob *job, bool linked, MsStrBuild *why);
void link_host_advice(bool musl, MsStrBuild *out);

#endif
