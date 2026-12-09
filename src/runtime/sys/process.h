/* runtime/sys/process.h: OS process identity, signal observers, and child groups. */
#ifndef MS_RUNTIME_SYS_PROCESS_H
#define MS_RUNTIME_SYS_PROCESS_H

#include "base/safe.h"

typedef enum MsSysIdentity { MS_SYS_ID_UID, MS_SYS_ID_GID, MS_SYS_ID_EUID, MS_SYS_ID_EGID } MsSysIdentity;

int64_t ms_sys_process_identity(MsSysIdentity which);
MS_NODISCARD MS_NONNULL int ms_sys_process_groups(int64_t **list, size_t *count);
MS_NODISCARD int ms_sys_process_set_groups(const int64_t *list, size_t count);
MS_NODISCARD int ms_sys_process_set_identity(MsSysIdentity which, uint32_t id);
MS_NODISCARD MS_NONNULL int ms_sys_process_user_groups(const char *name, int64_t **list, size_t *count);

typedef struct MsSysSignals MsSysSignals;
enum { MS_SYS_SIGNAL_MAX = 64, MS_SYS_SIGNALS_FULL = -1 };
typedef void (*MsSysSignalNotify)(void *context);

bool ms_sys_signal_valid(int64_t signal);
bool ms_sys_signal_self_by_raise(void);
void ms_sys_signal_raise(int signal);
MS_NODISCARD MS_NONNULL_ARGS(5) int ms_sys_signals_open(uint64_t mask, size_t capacity, MsSysSignalNotify notify,
                                                        void *context, MsSysSignals **out);
MS_NONNULL size_t ms_sys_signals_take(MsSysSignals *observer, uint8_t *out, size_t capacity);
MS_NONNULL int ms_sys_signals_fd(const MsSysSignals *observer);
MS_NONNULL bool ms_sys_signals_pending(const MsSysSignals *observer);
MS_NONNULL void ms_sys_signals_stop(MsSysSignals *observer);
MS_NONNULL void ms_sys_signals_destroy(MsSysSignals *observer);

typedef struct MsSysGroup MsSysGroup;
MS_RETURNS_NONNULL MsSysGroup *ms_sys_group_new(int64_t pid, void *process_handle);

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
MS_NODISCARD MS_NONNULL int ms_sys_group_kill_send(MsSysGroup *group, MsSysKill signal);
MS_NONNULL void ms_sys_group_signal(MsSysGroup *group, bool force);
MS_NONNULL void ms_sys_group_kill(MsSysGroup *group);
MS_NONNULL int64_t ms_sys_group_exit_code(const MsSysGroup *group, int64_t status, int signal);
MS_NONNULL int64_t ms_sys_group_peak_resident(const MsSysGroup *group, bool exited);
MS_NONNULL void ms_sys_group_free(MsSysGroup *group);

bool ms_sys_process_can_exec(void);
MS_NONNULL int ms_sys_process_exec(const char *file, char *const *argv, char *const *env);

#endif
