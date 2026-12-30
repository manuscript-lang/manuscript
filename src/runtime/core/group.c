/* group.c: wait groups and cross-isolate cancel switches. */
#include "runtime/core/promise_table.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "base/alloc.h"
#include "runtime/core/isolate.h"
#include "runtime/core/scheduler.h"

/* ---- wait groups ---- */

typedef struct GrpGroup {
  uint32_t *done;
  size_t done_head;
  size_t done_length;
  size_t done_capacity;
  size_t pending;
  size_t elsewhere;
  uint64_t token;
  uint64_t interrupt;
  MsPromiseList members;
  uint8_t joined;
  bool failed;
  bool live;
} GrpGroup;

MS_LIST_DEFINE(GrpGroupList, grp_group_list, GrpGroup)

typedef struct GrpGroups {
  GrpGroupList items;
  MsIndexList free_ids;
} GrpGroups;

static _Thread_local GrpGroups grp_groups;

typedef struct GrpWatch {
  int64_t group;
  const MsPromise *ids;
  size_t count;
  size_t from;
  bool parked;
  bool interrupted;
} GrpWatch;

static GrpGroup *grp_find(int64_t id) {
  if (id <= 0 || (size_t)id > grp_groups.items.len || !grp_groups.items.ptr[id - 1].live) return NULL;
  return &grp_groups.items.ptr[id - 1];
}

static GrpGroup *grp_of(int64_t id) {
  GrpGroup *const group = grp_find(id);
  if (group == NULL) promise_fail("no such wait group");
  return group;
}

int64_t msrt_group_new(void) {
  size_t index = 0;
  if (grp_groups.free_ids.len != 0) {
    index = grp_groups.free_ids.ptr[--grp_groups.free_ids.len];
  } else {
    index = grp_groups.items.len;
    grp_group_list_push(&grp_groups.items, (GrpGroup){0});
  }
  GrpGroup *const fresh = &grp_groups.items.ptr[index];
  *fresh =
      (GrpGroup){.live = true, .done = fresh->done, .done_capacity = fresh->done_capacity, .members = fresh->members};
  fresh->members.len = 0;
  return (int64_t)index + 1;
}

static void grp_push_done(GrpGroup *group, uint32_t tag) {
  if (group->done_length == group->done_capacity) {
    const size_t capacity = group->done_capacity == 0 ? 8 : group->done_capacity * 2;
    uint32_t *const done = ms_alloc(capacity * sizeof *done);
    for (size_t i = 0; i < group->done_length; i++)
      done[i] = group->done[(group->done_head + i) % group->done_capacity];
    ms_free(group->done);
    group->done = done;
    group->done_capacity = capacity;
    group->done_head = 0;
  }
  group->done[(group->done_head + group->done_length++) % group->done_capacity] = tag;
}

static bool grp_pop_done(GrpGroup *group, uint32_t *tag) {
  if (group->done_length == 0) return false;
  *tag = group->done[group->done_head];
  group->done_head = (group->done_head + 1) % group->done_capacity;
  group->done_length--;
  return true;
}

/* A promise is in a group while its cell has FLAG_GROUPED; cell->group names the group. */
static MsPromiseCell *grp_member_of(MsPromise id) {
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) return NULL;
  MsPromiseCell *const cell = promise_at((size_t)row);
  return (meta_flags(cell_meta_relaxed(cell)) & FLAG_GROUPED) != 0 ? cell : NULL;
}

static bool grp_add(int64_t group_id, MsPromise id, int64_t tag) {
  GrpGroup *const group = grp_of(group_id);
  if (group == NULL) return false;
  const MsPromiseProbe probe = ms_promise_probe(id);
  if (probe == MS_PROMISE_GONE) {
    grp_push_done(group, (uint32_t)tag);
    return true;
  }
  if (probe != MS_PROMISE_PENDING) {
    group->failed = group->failed || probe == MS_PROMISE_FAILED_PROBE;
    grp_push_done(group, (uint32_t)tag);
    return true;
  }
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) return false;
  MsPromiseCell *const cell = promise_at((size_t)row);
  const uint16_t flags = meta_flags(cell_meta_relaxed(cell));
  if ((flags & FLAG_GROUPED) != 0) return false;
  ms_promise_list_push(&group->members, id);
  cell_or_flags(cell, FLAG_GROUPED);
  cell->group = (uint32_t)group_id;
  cell->group_tag = (uint32_t)tag;
  group->pending++;
  if ((flags & FLAG_REMOTE_WAKE) != 0) {
    cell_or_flags(cell, FLAG_GROUP_REMOTE);
    group->elsewhere++;
  }
  return true;
}

int64_t ms_group_join(int64_t group_id, const MsPromise *ids, size_t count, size_t from) {
  GrpGroup *group = grp_of(group_id);
  if (group == NULL) return 0;
  if (group->joined != 0) return group->joined;
  uint8_t mode = MS_GROUP_JOINED_ALL;
  for (size_t at = from; at < count; at++)
    if (!grp_add(group_id, ids[at], (int64_t)at)) mode = MS_GROUP_JOINED_PARTLY;
  group = grp_find(group_id);
  group->joined = mode;
  return mode;
}

void ms_group_finished(MsPromise id, bool failed) {
  const size_t row = promise_new_row(id);
  MsPromiseCell *const cell = promise_at(row);
  GrpGroup *const group = &grp_groups.items.ptr[cell->group - 1];
  grp_push_done(group, cell->group_tag);
  group->pending--;
  if ((meta_flags(cell_meta_relaxed(cell)) & FLAG_GROUP_REMOTE) != 0) {
    cell_clear_flags(cell, FLAG_GROUP_REMOTE);
    group->elsewhere--;
  }
  if (failed) {
    group->failed = true;
    const uint64_t interrupt = group->interrupt;
    group->interrupt = 0;
    if (interrupt != 0) ms_token_post(interrupt);
  }
  const uint64_t token = group->token;
  group->token = 0;
  if (token != 0) ms_token_post(token);
}

#define MS_GROUP_TIMEOUT (-2)

int64_t ms_group_next(int64_t group_id) {
  for (;;) {
    GrpGroup *const group = grp_of(group_id);
    if (group == NULL) return 0;
    uint32_t tag = 0;
    if (grp_pop_done(group, &tag)) return tag;
    if (group->pending == 0) return -1;
    bool elsewhere = group->elsewhere != 0;
    for (size_t i = 0; !elsewhere && i < group->members.len; i++)
      elsewhere = ms_promise_completes_elsewhere(group->members.ptr[i]);
    const uint64_t token = ms_token_new(elsewhere ? MS_TOKEN_REMOTE : 0);
    if (token == 0) {
      promise_fail("out of wait tokens");
      return 0;
    }
    group->token = token;
    const int64_t limit = ms_task_defer_deadline();
    const uint32_t result = ms_token_park_at(token, limit == NO_TIME ? MS_NO_DEADLINE : limit);
    GrpGroup *const after = grp_find(group_id);
    if (after != NULL) after->token = 0;
    ms_token_free(token);
    if (result == MS_WAIT_CANCELLED) return MS_WAITER_CANCELLED;
    if (result == MS_WAIT_TIMEOUT) return MS_GROUP_TIMEOUT;
  }
}

int64_t msrt_group_poll(int64_t group_id) {
  GrpGroup *const group = grp_of(group_id);
  uint32_t tag = 0;
  return group != NULL && grp_pop_done(group, &tag) ? (int64_t)tag : -1;
}

void msrt_group_free(int64_t group_id) {
  GrpGroup *const group = grp_of(group_id);
  if (group == NULL) return;
  for (size_t i = 0; i < group->members.len; i++) {
    MsPromiseCell *const member = grp_member_of(group->members.ptr[i]);
    if (member != NULL && member->group == (uint32_t)group_id)
      cell_clear_flags(member, FLAG_GROUPED | FLAG_GROUP_REMOTE);
  }
  group->members.len = 0;
  group->done_length = 0;
  group->done_head = 0;
  group->pending = 0;
  group->elsewhere = 0;
  group->token = 0;
  group->interrupt = 0;
  group->failed = false;
  group->joined = 0;
  group->live = false;
  ms_index_list_push(&grp_groups.free_ids, (uint32_t)(group_id - 1));
}

bool ms_group_park_begin(uint64_t token) {
  GrpWatch *const watch = ms_task_watch();
  if (grp_find(watch->group) == NULL) return false;
  if (!watch->parked) {
    watch->parked = true;
    (void)ms_group_join(watch->group, watch->ids, watch->count, watch->from);
  }
  GrpGroup *const group = grp_find(watch->group);
  if (group->failed) {
    group->failed = false;
    watch->interrupted = true;
    return true;
  }
  group->interrupt = token;
  return false;
}

bool ms_group_park_end(void) {
  GrpWatch *const watch = ms_task_watch();
  GrpGroup *const group = grp_find(watch->group);
  if (group == NULL) return false;
  group->interrupt = 0;
  if (group->failed) watch->interrupted = true;
  group->failed = false;
  return watch->interrupted;
}

int64_t msrt_promise_run_watched(int64_t id, int64_t group, const MsList *ids, int64_t from) {
  GrpWatch watch = {
      .group = group, .ids = (const MsPromise *)(const void *)ids->ptr, .count = ids->len, .from = (size_t)from};
  void *const before = ms_task_set_watch(&watch);
  const bool ran = ms_promise_run_inline(id);
  (void)ms_task_set_watch(before);
  if (watch.interrupted) return MS_RUN_INTERRUPTED;
  if (ran) return MS_RUN_RAN;
  return ms_promise_probe(id) != MS_PROMISE_PENDING ? MS_RUN_DONE : MS_RUN_NOTHING;
}

void ms_groups_teardown(void) {
  for (size_t i = 0; i < grp_groups.items.len; i++) {
    ms_free(grp_groups.items.ptr[i].done);
    ms_promise_list_free(&grp_groups.items.ptr[i].members);
  }
  grp_group_list_free(&grp_groups.items);
  ms_index_list_free(&grp_groups.free_ids);
  grp_groups = (GrpGroups){0};
}

/* ---- cancel switches ---- */

#define CAN_PAGE_SLOTS 512u
#define CAN_MAX_PAGES 2048u

typedef struct CanSwitch {
  uint32_t generation;
  bool live;
  bool notified;
  uint32_t head;
  MsPromiseList remote;
} CanSwitch;

typedef struct CanPage {
  _Atomic uint32_t state[CAN_PAGE_SLOTS];
} CanPage;

typedef struct CanPageDir {
  _Atomic(CanPage *) pages[CAN_MAX_PAGES];
} CanPageDir;

static _Atomic(CanPageDir *) can_dirs[MS_MAX_ISOLATES];

MS_LIST_DEFINE(CanSwitchList, can_switch_list, CanSwitch)

typedef struct CanSwitches {
  CanSwitchList items;
  MsIndexList free_slots;
} CanSwitches;

static _Thread_local CanSwitches can_switches;

static uint32_t can_isolate_of(int64_t id) { return promise_owner_of(id) & 0x3fu; }

static _Atomic uint32_t *can_state_of(int64_t id) {
  const uint64_t low = (uint64_t)id & 0xffffffffu;
  if (low == 0) return NULL;
  const size_t page = (size_t)((low - 1) / CAN_PAGE_SLOTS);
  if (page >= CAN_MAX_PAGES) return NULL;
  CanPageDir *const dir = atomic_load_explicit(&can_dirs[can_isolate_of(id)], memory_order_acquire);
  if (dir == NULL) return NULL;
  CanPage *const found = atomic_load_explicit(&dir->pages[page], memory_order_acquire);
  return found == NULL ? NULL : &found->state[(low - 1) % CAN_PAGE_SLOTS];
}

/* Shared page dirs and state pages outlive isolate teardown for remote readers. */
static void *can_alloc_zeroed(size_t size) {
  void *const p = calloc(1, size);
  if (p == NULL) ms_fault_text(MS_FAULT_KIND_OUT_OF_MEMORY, "cancel: out of memory");
  return p;
}

static void can_publish(size_t slot, uint32_t state) {
  const size_t page = slot / CAN_PAGE_SLOTS;
  if (page >= CAN_MAX_PAGES) ms_fault_text(MS_FAULT_KIND_FAULT, "cancel: too many switches");
  _Atomic(CanPageDir *) *const dcell = &can_dirs[promise_own_isolate()];
  CanPageDir *dir = atomic_load_explicit(dcell, memory_order_relaxed);
  if (dir == NULL) {
    dir = can_alloc_zeroed(sizeof *dir);
    if (dir == NULL) return;
    atomic_store_explicit(dcell, dir, memory_order_release);
  }
  _Atomic(CanPage *) *const cell = &dir->pages[page];
  CanPage *made = atomic_load_explicit(cell, memory_order_relaxed);
  if (made == NULL) {
    made = can_alloc_zeroed(sizeof *made);
    if (made == NULL) return;
    atomic_store_explicit(cell, made, memory_order_release);
  }
  atomic_store_explicit(&made->state[slot % CAN_PAGE_SLOTS], state, memory_order_release);
}

static CanSwitch *can_find(int64_t id) {
  if (can_isolate_of(id) != promise_own_isolate()) return NULL;
  const uint64_t low = (uint64_t)id & 0xffffffffu;
  if (low == 0 || low > can_switches.items.len) return NULL;
  CanSwitch *const item = &can_switches.items.ptr[low - 1];
  return item->generation == promise_id_gen(id) && item->live ? item : NULL;
}

static void can_post_switch(uint32_t target, uint64_t sub, int64_t id, MsPromise promise) {
  (void)ms_isolate_send(
      target,
      (MsMail){.kind = MS_MAIL_PROMISE, .a = MS_MAIL_SWITCH | sub << 8, .b = (uint64_t)id, .c = (uint64_t)promise});
}

static void can_post_cancel(MsPromise promise) {
  (void)ms_isolate_send(promise_owner_of(promise),
                        (MsMail){.kind = MS_MAIL_PROMISE, .a = MS_MAIL_CANCEL_ID, .b = (uint64_t)promise});
}

int64_t msrt_cancel_new(void) {
  size_t slot = 0;
  if (can_switches.free_slots.len != 0) {
    slot = can_switches.free_slots.ptr[--can_switches.free_slots.len];
  } else {
    slot = can_switches.items.len;
    can_switch_list_push(&can_switches.items, (CanSwitch){0});
  }
  CanSwitch *const item = &can_switches.items.ptr[slot];
  item->generation = (item->generation + 1) & GENERATION_MASK;
  if (item->generation == 0) item->generation = 1;
  item->live = true;
  item->notified = false;
  item->head = 0;
  can_publish(slot, item->generation << 1);
  return (int64_t)(promise_own_isolate() << ISOLATE_SHIFT | (uint64_t)item->generation << 32 | (uint64_t)(slot + 1));
}

static bool can_is_fired(int64_t id) {
  _Atomic uint32_t *const state = can_state_of(id);
  if (state == NULL) return false;
  const uint32_t value = atomic_load_explicit(state, memory_order_acquire);
  return (value >> 1) == promise_id_gen(id) && (value & 1u) != 0;
}

/* Local listeners are linked through their promise cells (cancel_next/prev, 1-based; FLAG_LISTENING while linked). */
static void can_unlink(uint32_t row) {
  MsPromiseCell *const cell = promise_at((size_t)(row - 1));
  cell_clear_flags(cell, FLAG_LISTENING);
  cell->cancel_owner = 0;
  cell->cancel_next = 0;
  cell->cancel_prev = 0;
  promise_wake((size_t)(row - 1));
}

static void can_unlink_all(CanSwitch *item, MsPromiseList *firing) {
  for (uint32_t row = item->head; row != 0;) {
    if (firing != NULL) ms_promise_list_push(firing, promise_make_id(row - 1));
    const uint32_t next = promise_at((size_t)(row - 1))->cancel_next;
    can_unlink(row);
    row = next;
  }
  item->head = 0;
}

static void can_add_listener(CanSwitch *item, int64_t id, MsPromise promise) {
  const ptrdiff_t found = !promise_is_foreign(promise) ? promise_row_of(promise) : -1;
  if (found < 0) {
    if (promise_is_foreign(promise)) ms_promise_list_push(&item->remote, promise);
    return;
  }
  const uint32_t row = (uint32_t)found + 1;
  MsPromiseCell *const cell = promise_at((size_t)found);
  if (atomic_load_explicit(&cell->cancel, memory_order_acquire) != id) return;
  if ((meta_flags(cell_meta_relaxed(cell)) & FLAG_LISTENING) != 0) return;
  cell_or_flags(cell, FLAG_LISTENING);
  cell->cancel_owner = id;
  cell->cancel_next = item->head;
  cell->cancel_prev = 0;
  if (item->head != 0) promise_at((size_t)(item->head - 1))->cancel_prev = row;
  item->head = row;
}

static void can_remove_listener(CanSwitch *item, int64_t id, MsPromise promise) {
  if (promise_is_foreign(promise)) {
    for (size_t i = 0; i < item->remote.len; i++) {
      if (item->remote.ptr[i] == promise) {
        item->remote.ptr[i] = item->remote.ptr[--item->remote.len];
        return;
      }
    }
    return;
  }
  const ptrdiff_t found = promise_row_of(promise);
  if (found < 0) return;
  const MsPromiseCell *const cell = promise_at((size_t)found);
  if ((meta_flags(cell_meta_relaxed(cell)) & FLAG_LISTENING) == 0 || cell->cancel_owner != id) return;
  if (cell->cancel_prev != 0)
    promise_at((size_t)(cell->cancel_prev - 1))->cancel_next = cell->cancel_next;
  else
    item->head = cell->cancel_next;
  if (cell->cancel_next != 0) promise_at((size_t)(cell->cancel_next - 1))->cancel_prev = cell->cancel_prev;
  can_unlink((uint32_t)found + 1);
}

static void can_notify(int64_t id, bool in_mail) {
  CanSwitch *const item = can_find(id);
  if (item == NULL || item->notified) return;
  item->notified = true;
  MsPromiseList firing = {0};
  can_unlink_all(item, &firing);
  for (size_t i = 0; i < item->remote.len; i++) can_post_cancel(item->remote.ptr[i]);
  item->remote.len = 0;
  for (size_t i = 0; i < firing.len; i++) promise_stop(firing.ptr[i], in_mail);
  ms_promise_list_free(&firing);
}

static void can_release(int64_t id) {
  CanSwitch *const item = can_find(id);
  if (item == NULL) return;
  can_unlink_all(item, NULL);
  item->remote.len = 0;
  item->live = false;
  _Atomic uint32_t *const state = can_state_of(id);
  uint32_t expected = (uint32_t)item->generation << 1;
  if (state == NULL ||
      !atomic_compare_exchange_strong_explicit(state, &expected, 0, memory_order_acq_rel, memory_order_acquire))
    return;
  ms_index_list_push(&can_switches.free_slots, (uint32_t)(item - can_switches.items.ptr));
}

bool ms_cancel_register(int64_t id, MsPromise promise) {
  if (can_isolate_of(id) != promise_own_isolate()) {
    if (can_is_fired(id)) return true;
    can_post_switch(can_isolate_of(id), SWITCH_REGISTER, id, promise);
    return false;
  }
  CanSwitch *const item = can_find(id);
  if (item == NULL || can_is_fired(id)) return can_is_fired(id);
  can_add_listener(item, id, promise);
  return false;
}

void ms_cancel_unregister(int64_t id, MsPromise promise) {
  if (can_isolate_of(id) != promise_own_isolate()) {
    can_post_switch(can_isolate_of(id), SWITCH_UNREGISTER, id, promise);
    return;
  }
  CanSwitch *const item = can_find(id);
  if (item != NULL) can_remove_listener(item, id, promise);
}

void msrt_cancel_fire(int64_t id) {
  _Atomic uint32_t *const state = can_state_of(id);
  if (state == NULL) return;
  uint32_t value = atomic_load_explicit(state, memory_order_acquire);
  do {
    if ((value >> 1) != promise_id_gen(id) || (value & 1u) != 0) return;
  } while (
      !atomic_compare_exchange_weak_explicit(state, &value, value | 1u, memory_order_acq_rel, memory_order_acquire));
  if (can_isolate_of(id) == promise_own_isolate())
    can_notify(id, false);
  else
    can_post_switch(can_isolate_of(id), SWITCH_FIRE, id, 0);
}

uint8_t msrt_cancel_fired(int64_t id) { return can_is_fired(id) ? 1 : 0; }

void msrt_cancel_free(int64_t id) {
  if (can_isolate_of(id) != promise_own_isolate()) {
    can_post_switch(can_isolate_of(id), SWITCH_FREE, id, 0);
    return;
  }
  can_release(id);
}

void ms_cancel_serve(MsMail *mail) {
  const int64_t id = (int64_t)mail->b;
  const MsPromise promise = (MsPromise)mail->c;
  switch ((mail->a >> 8) & 0xffu) {
    case SWITCH_FIRE: can_notify(id, true); break;
    case SWITCH_REGISTER:
      if (can_is_fired(id)) {
        if (!promise_is_foreign(promise))
          promise_stop(promise, true);
        else
          can_post_cancel(promise);
      } else {
        CanSwitch *const item = can_find(id);
        if (item != NULL) can_add_listener(item, id, promise);
      }
      break;
    case SWITCH_UNREGISTER: {
      CanSwitch *const item = can_find(id);
      if (item != NULL) can_remove_listener(item, id, promise);
      break;
    }
    case SWITCH_FREE: can_release(id); break;
    default: break;
  }
  ms_mail_free(mail);
}

void ms_cancel_teardown(void) {
  CanPageDir *const dir = atomic_load_explicit(&can_dirs[promise_own_isolate()], memory_order_relaxed);
  for (size_t page = 0; dir != NULL && page < CAN_MAX_PAGES; page++) {
    CanPage *const found = atomic_load_explicit(&dir->pages[page], memory_order_relaxed);
    if (found == NULL) break;
    memset((void *)found, 0, sizeof *found);
  }
  for (size_t i = 0; i < can_switches.items.len; i++) ms_promise_list_free(&can_switches.items.ptr[i].remote);
  can_switch_list_free(&can_switches.items);
  ms_index_list_free(&can_switches.free_slots);
  can_switches = (CanSwitches){0};
}
