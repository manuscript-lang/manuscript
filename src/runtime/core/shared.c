/* shared.c: the count behind `Shared[T]` (src/stdlib/shared.ms). Design: design/proposals/shared-values.md.
 *
 * A shared value lives in one block: a 32-byte head, then the value. The count is biased toward the scheduler
 * thread (isolate) that made the block. That thread counts with plain loads and stores in `local`; every other
 * thread counts with atomics in `word`. So a value that never leaves its thread pays no atomic, and a value that
 * does needs no mark, no compiler walk and no promotion: any thread may clone or drop it at any time.
 *
 * `word` packs a signed count of the other threads' references (in steps of 4) and two flags. While the block is
 * biased that count may go negative: a reference the owner counted was dropped elsewhere. The thread that first
 * takes it below zero sets QUEUED and mails the owner. The owner, on the mail or when its own `local` reaches zero,
 * merges: it adds `local` into `word`, sets MERGED and stops counting locally. From then on every thread counts
 * with atomics, and the thread that takes the count to zero drops the value and frees the block.
 *
 * The owner is named by its isolate token (ms_isolate_token), never by a bare slot: a token is unique to one
 * registration and is 0 on threads that hold none, so no other thread, a later holder of the same slot included,
 * ever counts in `local`. Blocks made with no token start merged. The token turns 0 before the slot stops taking
 * mail, so when a post fails the old owner counts no more, and the poster may merge in its place. */
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "base/alloc.h"
#include "base/desc.h"
#include "runtime/core/alloc.h"
#include "runtime/core/isolate.h"

enum { SH_MERGED = 1, SH_QUEUED = 2, SH_ONE = 4 };

typedef struct ShHead {
  const MsTypeDesc *desc;
  _Atomic uint64_t owner; /* the isolate token that counts in `local`, or 0 once merged */
  int64_t local; /* the owner's references; touched only by the owner */
  _Atomic int64_t word; /* other threads' references in the bits above the two flags (word >> 2) */
} ShHead;

_Static_assert(sizeof(ShHead) == 32, "the value starts as aligned as the block, after the head");

static ShHead *head_of(uint8_t *value) { return (ShHead *)(void *)(value - sizeof(ShHead)); }
static uint8_t *value_of(ShHead *head) { return (uint8_t *)(head + 1); }

/* Signed count packed in bits 2..63 above SH_MERGED (1) and SH_QUEUED (2), without signed negative right-shift. */
static inline int64_t word_count(int64_t word) { return (word - (int64_t)((uint64_t)word & 3u)) / SH_ONE; }

static void drop_value(uint8_t *block) {
  ShHead *const head = (ShHead *)(void *)block;
  ms_slot_drop(head->desc, value_of(head));
}

/* Drops the value and frees the block. A long chain of shared values drops through the runtime's bounded drop
 * queue, so its depth never reaches the stack. */
static void destroy(ShHead *head) {
  if (msrt_drop_enter() != 0) {
    msrt_drop_defer(drop_value, (uint8_t *)head);
    return;
  }
  drop_value((uint8_t *)head);
  ms_free(head);
  msrt_drop_leave();
}

static bool owned_here(ShHead *head) {
  const uint64_t self = ms_isolate_token();
  return self != 0 && atomic_load_explicit(&head->owner, memory_order_relaxed) == self;
}

/* Moves the owner's count into `word`, on the owner thread or after the owner stopped. A merge for the owner's own
 * last drop (`mailed` false) waits when another thread has already queued one: that mail finishes the count, so
 * exactly one merge runs. The merge holds one extra reference while it clears `local`, since once MERGED shows,
 * another thread may drop the rest. Returns true when this call dropped the last reference. */
static bool merge(ShHead *head, bool mailed) {
  const int64_t local = head->local;
  int64_t old = atomic_load_explicit(&head->word, memory_order_acquire);
  do {
    if ((old & SH_MERGED) != 0 || (!mailed && (old & SH_QUEUED) != 0)) return false;
  } while (!atomic_compare_exchange_weak_explicit(&head->word, &old, old + (local + 1) * SH_ONE + SH_MERGED,
                                                  memory_order_acq_rel, memory_order_acquire));
  head->local = 0;
  atomic_store_explicit(&head->owner, 0, memory_order_relaxed);
  return word_count(atomic_fetch_sub_explicit(&head->word, SH_ONE, memory_order_acq_rel)) == 1;
}

/* The owner thread, from its mail or as it stops: the isolate frees the mail after a discard. */
static void merge_discard(MsMail *mail) {
  ShHead *const head = mail->p;
  if (merge(head, true)) destroy(head);
}

static void merge_mail(MsMail *mail) {
  merge_discard(mail);
  ms_mail_free(mail);
}

static const MsMailKindOps merge_ops = {.handle = merge_mail, .discard = merge_discard};

/* Registers the merge mail before any block can need it. */
__attribute__((constructor)) static void register_merge_mail(void) {
  ms_isolate_set_mail_kind(MS_MAIL_SHARED, &merge_ops);
}

uint8_t *msrt_shared_new(uint8_t *value, const MsTypeDesc *desc) {
  ShHead *const head = ms_alloc(sizeof(ShHead) + desc->size);
  const uint64_t self = ms_isolate_token();
  head->desc = desc;
  atomic_init(&head->owner, self);
  head->local = self == 0 ? 0 : 1;
  atomic_init(&head->word, self == 0 ? SH_ONE + SH_MERGED : 0);
  memcpy(value_of(head), value, desc->size);
  return value_of(head);
}

void msrt_shared_retain(uint8_t *value) {
  ShHead *const head = head_of(value);
  if (owned_here(head)) {
    head->local++;
    return;
  }
  atomic_fetch_add_explicit(&head->word, SH_ONE, memory_order_relaxed);
}

/* Another thread dropped a reference the owner may have counted. */
static void release_shared(ShHead *head) {
  int64_t old = atomic_load_explicit(&head->word, memory_order_relaxed);
  int64_t next;
  do {
    next = old - SH_ONE;
    if ((old & SH_MERGED) == 0 && next < 0) next = (int64_t)((uint64_t)next | SH_QUEUED);
  } while (!atomic_compare_exchange_weak_explicit(&head->word, &old, next, memory_order_acq_rel, memory_order_relaxed));
  if ((old & SH_MERGED) != 0) {
    if (word_count(old) == 1) destroy(head);
    return;
  }
  if ((old & SH_QUEUED) != 0 || (next & SH_QUEUED) == 0) return;
  /* First time below zero: the owner must merge, since only it can read `local`. The slot's next holder may take the
   * mail instead; the old owner has stopped by then, so that merge is as safe as one by the poster below. */
  MsMail *const mail = ms_mail_alloc();
  mail->kind = MS_MAIL_SHARED;
  mail->p = head;
  const uint64_t owner = atomic_load_explicit(&head->owner, memory_order_relaxed);
  if (!ms_isolate_post(ms_isolate_token_slot(owner), mail)) merge_mail(mail);
}

void msrt_shared_release(uint8_t *value) {
  if (value == NULL) return;
  ShHead *const head = head_of(value);
  if (!owned_here(head)) {
    release_shared(head);
    return;
  }
  if (--head->local > 0) return;
  if (merge(head, false)) destroy(head);
}

/* 1 when this is the only reference, so the value may change in place. */
uint8_t msrt_shared_unique(uint8_t *value) {
  ShHead *const head = head_of(value);
  const int64_t word = atomic_load_explicit(&head->word, memory_order_acquire);
  if (owned_here(head)) return head->local + word_count(word) == 1;
  /* Off the owner thread `local` cannot be read: unique only once merged. */
  return (word & SH_MERGED) != 0 && word_count(word) == 1;
}

/* 1 when this is the sole reference AND no merge mail can still point at the block, so `take()` may move the value
 * out and free the shell immediately. Returns 0 when shared or when a merge mail is still in flight. */
uint8_t msrt_shared_try_take(uint8_t *value) {
  ShHead *const head = head_of(value);
  const int64_t word = atomic_load_explicit(&head->word, memory_order_acquire);
  if (owned_here(head)) return head->local == 1 && word == 0;
  return (word & SH_MERGED) != 0 && word_count(word) == 1;
}

/* Frees the block shell after `take()` has moved the value out, without dropping the value. */
void msrt_shared_free_shell(uint8_t *value) { ms_free(head_of(value)); }
