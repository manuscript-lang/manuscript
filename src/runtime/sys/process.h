/* runtime/sys/process.h: process signal observers, and child groups. */
#ifndef MS_RUNTIME_SYS_PROCESS_H
#define MS_RUNTIME_SYS_PROCESS_H

#include "base/safe.h"

enum { MS_SYS_SIGNAL_MAX = 64 };

bool ms_sys_signal_valid(int64_t signal);
bool ms_sys_signal_self_by_raise(void);

typedef struct MsSysChild MsSysChild;
typedef void (*MsSysChildExitFn)(void *ctx, int64_t exit_code, int64_t max_resident_bytes);

typedef struct MsSysSpawnOpts {
  const char *prog;
  const char *cwd;
  char **argv;
  char **envp;
  int stdio_fd[3];
} MsSysSpawnOpts;

typedef enum MsSysKill {
  MS_SYS_KILL_HANGUP,
  MS_SYS_KILL_INTERRUPT,
  MS_SYS_KILL_QUIT,
  MS_SYS_KILL_TERMINATE,
  MS_SYS_KILL_KILL,
  MS_SYS_KILL_STOP,
  MS_SYS_KILL_CONTINUE,
  MS_SYS_KILL_USER1,
  MS_SYS_KILL_USER2,
  MS_SYS_KILL_COUNT
} MsSysKill;

MS_NODISCARD int ms_sys_kill_send(int64_t pid, MsSysKill signal);
MS_NODISCARD MS_NONNULL int ms_sys_child_spawn(void *uv_loop, const MsSysSpawnOpts *opts, MsSysChildExitFn on_exit,
                                               void *ctx, MsSysChild **out_child, int64_t *out_pid);
MS_NODISCARD MS_NONNULL int ms_sys_child_kill_send(MsSysChild *child, MsSysKill signal);
MS_NONNULL void ms_sys_child_signal(MsSysChild *child, bool force);
MS_NONNULL void ms_sys_child_kill(MsSysChild *child);
MS_NONNULL void ms_sys_child_free(MsSysChild *child);

bool ms_sys_process_can_exec(void);
MS_NONNULL int ms_sys_process_exec(const char *file, char *const *argv, char *const *env);
MS_NONNULL int ms_sys_process_user_groups(const char *name, int64_t **out, size_t *count);

#endif
