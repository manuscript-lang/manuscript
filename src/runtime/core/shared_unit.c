/* Unit test of the biased count behind Shared[T] (shared.c): the owner thread, other threads, threads with no
 * isolate, a merge by mail, a merge as the owner stops, and a merge by the poster once the owner has stopped. */
#include <stdatomic.h>
#include <stdio.h>

#include "base/alloc.h"
#include "base/desc.h"
#include "runtime/core/isolate.h"
#include "runtime/sys/sys.h"

uint8_t *msrt_shared_new(uint8_t *value, const MsTypeDesc *desc);
void msrt_shared_retain(uint8_t *value);
void msrt_shared_release(uint8_t *value);
uint8_t msrt_shared_unique(uint8_t *value);
uint8_t msrt_shared_try_take(uint8_t *value);
void msrt_shared_free_shell(uint8_t *value);

static int failures = 0;

#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      (void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
      failures++;                                                           \
    }                                                                       \
  } while (0)

static _Atomic int drops;
static void count_drop(uint8_t *slot) {
  (void)slot;
  atomic_fetch_add(&drops, 1);
}
static const MsTypeDesc counted = {.size = 8, .align = 8, .kind = MS_KIND_CUSTOM, .drop = count_drop};

static uint8_t *make(void) {
  int64_t value = 7;
  return msrt_shared_new((uint8_t *)&value, &counted);
}

/* Runs `step` on `value` on a new thread with no isolate, and waits for it. */
static void on_other_thread(MsSysThreadFn step, uint8_t *value) {
  MsSysThread *const thread = ms_sys_thread_spawn(0, step, value);
  ms_sys_thread_join(thread);
}

static void release_there(void *value) { msrt_shared_release(value); }
static void retain_there(void *value) { msrt_shared_retain(value); }
static void make_and_drop_there(void *unused) {
  (void)unused;
  uint8_t *const value = make();
  msrt_shared_retain(value);
  CHECK(msrt_shared_unique(value) == 0);
  CHECK(msrt_shared_try_take(value) == 0);
  msrt_shared_release(value);
  CHECK(msrt_shared_unique(value) == 1);
  CHECK(msrt_shared_try_take(value) == 1);
  msrt_shared_release(value);
}

static void drain_mail(void) {
  for (MsMail *mail = ms_isolate_take(); mail != NULL;) {
    MsMail *const next = mail->next;
    ms_isolate_mail_kind(mail->kind)->handle(mail);
    mail = next;
  }
}

int main(void) {
  ms_alloc_track_live();
  const int64_t before = ms_alloc_live_bytes();

  /* Releasing NULL (e.g. a moved-out shell after take()) is a safe no-op. */
  msrt_shared_release(NULL);

  /* A thread with no isolate counts atomically and frees at zero. */
  on_other_thread(make_and_drop_there, NULL);
  CHECK(drops == 1);

  const uint32_t slot = ms_isolate_register(NULL, NULL);
  CHECK(slot != MS_NO_ISOLATE);

  /* Unique take on owner thread frees the shell without dropping the moved-out value. */
  uint8_t *value = make();
  CHECK(msrt_shared_try_take(value) == 1);
  msrt_shared_free_shell(value);
  CHECK(drops == 1);

  /* The owner's last drop with another thread still holding: the other thread frees. */
  value = make();
  on_other_thread(retain_there, value);
  msrt_shared_release(value);
  CHECK(drops == 1);
  on_other_thread(release_there, value);
  CHECK(drops == 2);

  /* Another thread drops a reference the owner counted: try_take refuses while merge mail is queued,
   * and succeeds once the mail drains and marks the block merged. */
  value = make();
  msrt_shared_retain(value);
  CHECK(msrt_shared_unique(value) == 0);
  on_other_thread(release_there, value);
  CHECK(msrt_shared_unique(value) == 1);
  CHECK(msrt_shared_try_take(value) == 0);
  drain_mail();
  CHECK(drops == 2);
  CHECK(msrt_shared_unique(value) == 1);
  CHECK(msrt_shared_try_take(value) == 1);
  msrt_shared_free_shell(value);
  CHECK(drops == 2);

  /* The owner stops with the mail still queued: its discard merges. */
  value = make();
  msrt_shared_retain(value);
  on_other_thread(release_there, value);
  ms_isolate_unregister(slot, NULL);
  CHECK(drops == 2);
  on_other_thread(release_there, value);
  CHECK(drops == 3);

  /* The owner stopped before the drop: the post fails and the dropping thread merges. */
  CHECK(ms_isolate_register(NULL, NULL) != MS_NO_ISOLATE);
  value = make();
  msrt_shared_retain(value);
  ms_isolate_unregister(ms_isolate_self(), NULL);
  msrt_shared_release(value); /* this thread no longer owns it: counts atomically */
  CHECK(drops == 3);
  on_other_thread(release_there, value);
  CHECK(drops == 4);

  CHECK(ms_alloc_live_bytes() == before);
  if (failures == 0) (void)printf("shared_unit: ok\n");
  return failures == 0 ? 0 : 1;
}
