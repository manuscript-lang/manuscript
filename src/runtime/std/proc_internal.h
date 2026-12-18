/* Private child state shared by proc.c and its deterministic boundary test. */
#ifndef MS_RUNTIME_STD_PROC_INTERNAL_H
#define MS_RUNTIME_STD_PROC_INTERNAL_H
#include <stdatomic.h>
#include <uv.h>
#include "abi/err_text.h"
#include "runtime/sys/process.h"

typedef struct {
  uv_mutex_t lock;
  uv_cond_t done_cond;
  MsSysChild *sys;
  struct MsRun *run;
  _Atomic(uint64_t) token;
  int64_t pid, code, max_resident;
  int descriptors[3];
  int open_handles;
  bool exited, finished, stopped, started;
  bool waited; /* Peak RSS becomes public only after wait observes an exit status. */
} MsChild;

int64_t msstd_process_subprocess_get(void *h, int64_t which);
uint8_t msstd_process_subprocess_wait(void *h, uint8_t has_timeout, int64_t timeout_ns, int64_t *out, MsErr *err);
#endif
