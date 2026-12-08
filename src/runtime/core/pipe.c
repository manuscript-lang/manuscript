/* Pipe[T]: MPSC value stream with inline scalars, batch queue swap, and flush backpressure. */
#include "runtime/core/pipe.h"

#include <stdalign.h>
#include <stdatomic.h>

#include "base/alloc.h"
#include "runtime/core/fault_abi.h"
#include "runtime/core/promise.h"
#include "runtime/core/scheduler.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/sys/spin.h"

typedef struct {
  union {
    void *block;
    uint64_t word;
  } value;
  const MsTypeDesc *desc;
} PipeItem;

static inline bool desc_inline(const MsTypeDesc *d) {
  return (d->kind == MS_KIND_INT || d->kind == MS_KIND_FLOAT || d->kind == MS_KIND_BOOL || d->kind == MS_KIND_POD) &&
         d->size <= sizeof(uint64_t);
}

static PipeItem item_new(const uint8_t *value, const MsTypeDesc *d) {
  PipeItem it = {.value = {.word = 0}, .desc = d};
  void *dst = desc_inline(d) ? (void *)&it.value.word : (it.value.block = ms_alloc(d->size > 0 ? d->size : 1));
  __builtin_memcpy(dst, value, d->size);
  return it;
}

static void *item_into_block(const PipeItem *it) {
  if (!desc_inline(it->desc)) {
    return it->value.block;
  }
  void *b = ms_alloc(it->desc->size > 0 ? it->desc->size : 1);
  __builtin_memcpy(b, &it->value.word, it->desc->size);
  return b;
}

static void item_free(const PipeItem *it) {
  if (!desc_inline(it->desc)) {
    ms_slot_drop(it->desc, it->value.block);
    ms_free(it->value.block);
  }
}

typedef struct {
  PipeItem *items;
  size_t head, len, cap;
} ItemRing;

static void ring_push(ItemRing *r, PipeItem item, bool front) {
  if (r->len == r->cap) {
    const size_t cap = r->cap == 0 ? 8 : r->cap * 2;
    PipeItem *items = ms_alloc(cap * sizeof(PipeItem));
    for (size_t i = 0; i < r->len; i++) {
      items[i] = r->items[(r->head + i) & (r->cap - 1)];
    }
    ms_free(r->items);
    r->items = items;
    r->head = 0;
    r->cap = cap;
  }
  if (front) {
    r->head = (r->head - 1) & (r->cap - 1);
    r->items[r->head] = item;
  } else {
    r->items[(r->head + r->len) & (r->cap - 1)] = item;
  }
  r->len++;
}

static bool ring_pop_front(ItemRing *r, PipeItem *out) {
  if (r->len == 0) {
    return false;
  }
  *out = r->items[r->head];
  r->head = (r->head + 1) & (r->cap - 1);
  r->len--;
  return true;
}

static void ring_clear(ItemRing *r) {
  for (PipeItem it; ring_pop_front(r, &it);) {
    item_free(&it);
  }
}

enum { PIPE_CHUNK = 256, PIPE_CHUNKS = 1 << 16, LINE = 128, CANCEL_POINT_MASK = 0xff };

// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding): cache-line isolation between lock, reader flags, backlog, local rings
typedef struct {
  MsSpin lock;
  size_t index;
  uint32_t generation;
  bool live, reader_open;
  uint32_t writers;
  size_t capacity;
  ItemRing queue;
  MsPromise *flushes;
  size_t flush_count, flush_cap;

  alignas(LINE) _Atomic uint32_t live_generation;
  _Atomic MsPromise waiting;
  _Atomic uint32_t open_writers;

  alignas(LINE) atomic_size_t queue_len;

  alignas(LINE) ItemRing front;
  ItemRing local;
} PipeCell;

static struct {
  MsSpin lock;
  size_t count;
  uint32_t *free_list;
  size_t free_count, free_cap;
} registry = {.lock = MS_SPIN_INIT};

static _Atomic(PipeCell *) pipe_table[PIPE_CHUNKS];

static PipeCell *cell_at(size_t index) {
  if (index / PIPE_CHUNK >= PIPE_CHUNKS) {
    return NULL;
  }
  PipeCell *chunk = atomic_load_explicit(&pipe_table[index / PIPE_CHUNK], memory_order_acquire);
  return chunk == NULL ? NULL : &chunk[index % PIPE_CHUNK];
}

static PipeCell *cell_of_index(int64_t id) {
  const int64_t pos = (id & 0xffffffff) - 1;
  return pos < 0 ? NULL : cell_at((size_t)pos);
}

static PipeCell *cell_for(int64_t id) {
  PipeCell *c = cell_of_index(id);
  return (c == NULL || (int64_t)atomic_load_explicit(&c->live_generation, memory_order_acquire) != id >> 32) ? NULL : c;
}

static PipeCell *cell_lock(int64_t id) {
  PipeCell *c = cell_of_index(id);
  if (c == NULL) {
    return NULL;
  }
  ms_spin_lock(&c->lock);
  if (!c->live || (int64_t)c->generation != id >> 32) {
    ms_spin_unlock(&c->lock);
    return NULL;
  }
  return c;
}

static size_t registry_take(void) {
  PipeCell *fresh = NULL;
  for (;;) {
    ms_spin_lock(&registry.lock);
    if (registry.free_count > 0) {
      const size_t idx = registry.free_list[--registry.free_count];
      ms_spin_unlock(&registry.lock);
      ms_free(fresh);
      return idx;
    }
    if (registry.count / PIPE_CHUNK >= PIPE_CHUNKS) {
      ms_spin_unlock(&registry.lock);
      ms_free(fresh);
      return SIZE_MAX;
    }
    if (registry.count % PIPE_CHUNK == 0) {
      if (fresh == NULL) {
        ms_spin_unlock(&registry.lock);
        fresh = ms_alloc_zeroed(PIPE_CHUNK * sizeof(PipeCell));
        continue;
      }
      for (size_t i = 0; i < PIPE_CHUNK; i++) {
        fresh[i].index = registry.count + i;
      }
      atomic_store_explicit(&pipe_table[registry.count / PIPE_CHUNK], fresh, memory_order_release);
      fresh = NULL;
    }
    const size_t idx = registry.count++;
    ms_spin_unlock(&registry.lock);
    ms_free(fresh);
    return idx;
  }
}

void ms_pipe_release_all(void) {
  bool kept_any = false;
  for (size_t chunk = 0; chunk < registry.count / PIPE_CHUNK + 1 && chunk < PIPE_CHUNKS; chunk++) {
    PipeCell *cells = atomic_load_explicit(&pipe_table[chunk], memory_order_acquire);
    if (cells == NULL) {
      continue;
    }
    bool live = false;
    for (size_t i = 0; i < PIPE_CHUNK; i++) {
      live = live || cells[i].live;
    }
    if (live) {
      kept_any = true;
      continue;
    }
    for (size_t i = 0; i < PIPE_CHUNK; i++) {
      ms_free(cells[i].queue.items);
      ms_free(cells[i].front.items);
      ms_free(cells[i].local.items);
      ms_free(cells[i].flushes);
    }
    atomic_store_explicit(&pipe_table[chunk], NULL, memory_order_release);
    ms_free(cells);
  }
  if (!kept_any) {
    ms_free(registry.free_list);
    registry.free_list = NULL;
    registry.free_count = registry.free_cap = registry.count = 0;
  }
}

static MsPromise claim_reader(PipeCell *c) {
  return atomic_load_explicit(&c->waiting, memory_order_acquire) == 0
           ? 0
           : atomic_exchange_explicit(&c->waiting, 0, memory_order_acq_rel);
}

static size_t backlog(const PipeCell *c) { return atomic_load_explicit(&c->queue_len, memory_order_relaxed); }

static void retire(PipeCell *c) {
  if (c->writers != 0 || c->reader_open) {
    return;
  }
  ring_clear(&c->queue);
  c->live = false;
  atomic_store_explicit(&c->live_generation, 0, memory_order_release);
  ring_clear(&c->front);
  ring_clear(&c->local);
  atomic_store_explicit(&c->queue_len, 0, memory_order_relaxed);
  if (c->generation < INT32_MAX) {
    ms_spin_lock(&registry.lock);
    if (registry.free_count == registry.free_cap) {
      registry.free_cap = registry.free_cap == 0 ? 64 : registry.free_cap * 2;
      registry.free_list = ms_realloc(registry.free_list, registry.free_cap * sizeof(uint32_t));
    }
    registry.free_list[registry.free_count++] = (uint32_t)c->index;
    ms_spin_unlock(&registry.lock);
  }
}

static bool take_batch_and_flushes(PipeCell *c, PipeItem *out, MsPromise **ids_out, size_t *fcount) {
  *ids_out = NULL;
  *fcount = 0;
  if (c->queue.len == 0) {
    return false;
  }
  const ItemRing shared = c->queue;
  c->queue = c->local;
  c->local = shared;
  atomic_store_explicit(&c->queue_len, c->queue.len, memory_order_relaxed);
  if (!ring_pop_front(&c->local, out)) {
    return false;
  }
  if (backlog(c) <= c->capacity && c->flush_count > 0) {
    *ids_out = c->flushes;
    *fcount = c->flush_count;
    c->flushes = NULL;
    c->flush_count = c->flush_cap = 0;
  }
  return true;
}

static void complete_flushes(MsPromise *ids, size_t count) {
  for (size_t i = 0; i < count; i++) {
    ms_promise_io_done_unit(ids[i]);
  }
  ms_free(ids);
}

static bool cancellation_point(void) {
  static _Thread_local uint32_t ops;
  if ((++ops & CANCEL_POINT_MASK) != 0) {
    return false;
  }
  ms_task_yield();
  return ms_cancel_flag() != 0;
}

static void pipe_unread(int64_t pipe, void *block, const MsTypeDesc *desc) {
  const PipeItem it = {.value = {.block = block}, .desc = desc};
  PipeCell *c = cell_lock(pipe);
  if (c == NULL) {
    item_free(&it);
    return;
  }
  if (c->reader_open) {
    ring_push(&c->front, it, true);
  } else {
    item_free(&it);
  }
  ms_spin_unlock(&c->lock);
}

int64_t msrt_pipe_new(int64_t capacity) {
  static atomic_bool hook_set;
  if (!atomic_exchange(&hook_set, true)) {
    ms_promise_set_unread(pipe_unread);
  }
  const size_t idx = registry_take();
  PipeCell *c = idx == SIZE_MAX ? NULL : cell_at(idx);
  if (c == NULL) {
    ms_fault_post_text(MS_FAULT_KIND_FAULT, "too many pipes are open at once");
    return 0;
  }
  ms_spin_lock(&c->lock);
  c->generation++;
  c->live = true;
  c->capacity = capacity > 0 ? (size_t)capacity : 0;
  c->writers = 1;
  c->reader_open = true;
  c->flush_count = 0;
  atomic_store(&c->waiting, 0);
  atomic_store(&c->open_writers, 1);
  atomic_store_explicit(&c->live_generation, c->generation, memory_order_release);
  const int64_t id = (int64_t)c->generation << 32 | (int64_t)(idx + 1);
  ms_spin_unlock(&c->lock);
  return id;
}

void msrt_pipe_add_writer(int64_t pipe) {
  PipeCell *c = cell_lock(pipe);
  if (c != NULL) {
    c->writers++;
    atomic_store_explicit(&c->open_writers, c->writers, memory_order_release);
    ms_spin_unlock(&c->lock);
  }
}

int64_t msrt_pipe_write(int64_t pipe, uint8_t *value, const MsTypeDesc *desc) {
  const PipeItem it = item_new(value, desc);
  PipeCell *c = cell_lock(pipe);
  if (c == NULL || !c->reader_open) {
    if (c != NULL) {
      ms_spin_unlock(&c->lock);
    }
    item_free(&it);
    return MS_PIPE_CLOSED;
  }
  ring_push(&c->queue, it, false);
  atomic_store_explicit(&c->queue_len, c->queue.len, memory_order_relaxed);
  const MsPromise reader = claim_reader(c);
  if (reader == 0) {
    const int64_t st = backlog(c) > c->capacity ? MS_PIPE_FULL : MS_PIPE_WRITTEN;
    ms_spin_unlock(&c->lock);
    if (cancellation_point()) {
      ms_cancel_deliver();
    }
    return st;
  }
  PipeItem first = {0};
  const bool popped = ring_pop_front(&c->queue, &first);
  atomic_store_explicit(&c->queue_len, c->queue.len, memory_order_relaxed);
  ms_spin_unlock(&c->lock);
  if (popped) {
    ms_promise_io_done_block(reader, item_into_block(&first), first.desc, pipe);
  }
  return MS_PIPE_WRITTEN;
}

static bool reader_cancelled(MsPromise id, uintptr_t pipe, uint32_t bits) {
  (void)bits;
  PipeCell *c = cell_for((int64_t)pipe);
  if (c != NULL) {
    MsPromise exp = id;
    (void)atomic_compare_exchange_strong(&c->waiting, &exp, 0);
  }
  return false;
}

int64_t msrt_pipe_read(int64_t pipe) {
  const MsPromise id = ms_promise_new();
  PipeCell *c = cell_for(pipe);
  if (c == NULL) {
    ms_promise_io_done(id);
    return id;
  }
  PipeItem it;
  if (ring_pop_front(&c->front, &it) || ring_pop_front(&c->local, &it)) {
    ms_promise_io_done_block(id, item_into_block(&it), it.desc, pipe);
    return id;
  }
  c = cell_lock(pipe);
  if (c == NULL) {
    ms_promise_io_done(id);
    return id;
  }
  if (atomic_load_explicit(&c->waiting, memory_order_acquire) != 0) {
    ms_spin_unlock(&c->lock);
    ms_fault_post_text(MS_FAULT_KIND_FAULT, "a read is already waiting");
    ms_promise_io_done(id);
    return id;
  }
  MsPromise *released = NULL;
  size_t count = 0;
  if (!take_batch_and_flushes(c, &it, &released, &count)) {
    const bool ended = c->writers == 0;
    if (!ended) {
      ms_promise_set_remote_wake(id);
      atomic_store(&c->waiting, id);
    }
    ms_spin_unlock(&c->lock);
    if (ended) {
      ms_promise_io_done(id);
    } else {
      ms_promise_on_drop(id, reader_cancelled, (uintptr_t)pipe);
    }
    return id;
  }
  ms_spin_unlock(&c->lock);
  complete_flushes(released, count);
  ms_promise_io_done_block(id, item_into_block(&it), it.desc, pipe);
  return id;
}

uint8_t msrt_pipe_try(int64_t pipe, const MsTypeDesc *desc, uint8_t *out) {
  if (cancellation_point()) {
    ms_cancel_deliver();
    return 0;
  }
  PipeCell *c = cell_for(pipe);
  if (c == NULL) {
    return 0;
  }
  PipeItem it;
  if (!ring_pop_front(&c->front, &it) && !ring_pop_front(&c->local, &it)) {
    if (backlog(c) == 0 || (c = cell_lock(pipe)) == NULL) {
      return 0;
    }
    MsPromise *released = NULL;
    size_t count = 0;
    const bool ok = take_batch_and_flushes(c, &it, &released, &count);
    ms_spin_unlock(&c->lock);
    if (!ok) {
      return 0;
    }
    complete_flushes(released, count);
  }
  if (desc_inline(it.desc)) {
    __builtin_memcpy(out, &it.value.word, desc->size);
  } else {
    __builtin_memcpy(out, it.value.block, desc->size);
    ms_free(it.value.block);
  }
  return 1;
}

int64_t msrt_pipe_ended(int64_t pipe) {
  PipeCell *c = cell_for(pipe);
  if (c == NULL) {
    return 1;
  }
  if (atomic_load_explicit(&c->open_writers, memory_order_acquire) != 0) {
    return 0;
  }
  return backlog(c) == 0 && c->front.len == 0 && c->local.len == 0;
}

int64_t msrt_pipe_brief_wait(int64_t pipe) {
  PipeCell *c = cell_for(pipe);
  return c == NULL || backlog(c) != 0 || atomic_load_explicit(&c->open_writers, memory_order_acquire) == 0;
}

static bool flush_cancelled(MsPromise id, uintptr_t pipe, uint32_t bits) {
  (void)bits;
  PipeCell *c = cell_lock((int64_t)pipe);
  if (c != NULL) {
    for (size_t i = 0; i < c->flush_count; i++) {
      if (c->flushes[i] == id) {
        c->flush_count--;
        for (size_t j = i; j < c->flush_count; j++) {
          c->flushes[j] = c->flushes[j + 1];
        }
        break;
      }
    }
    ms_spin_unlock(&c->lock);
  }
  return false;
}

int64_t msrt_pipe_flush(int64_t pipe) {
  const MsPromise id = ms_promise_new();
  PipeCell *c = cell_lock(pipe);
  bool waits = false;
  if (c != NULL && c->reader_open && backlog(c) > c->capacity) {
    if (c->flush_count == c->flush_cap) {
      c->flush_cap = c->flush_cap == 0 ? 4 : c->flush_cap * 2;
      c->flushes = ms_realloc(c->flushes, c->flush_cap * sizeof(MsPromise));
    }
    c->flushes[c->flush_count++] = id;
    ms_promise_set_remote_wake(id);
    waits = true;
  }
  if (c != NULL) {
    ms_spin_unlock(&c->lock);
  }
  if (waits) {
    ms_promise_on_drop(id, flush_cancelled, (uintptr_t)pipe);
  } else {
    ms_promise_io_done_unit(id);
  }
  return id;
}

void msrt_pipe_close_writer(int64_t pipe) {
  PipeCell *c = cell_lock(pipe);
  if (c == NULL) {
    return;
  }
  if (c->writers > 0) {
    c->writers--;
  }
  atomic_store_explicit(&c->open_writers, c->writers, memory_order_release);
  const MsPromise reader = c->writers == 0 && c->queue.len == 0 ? claim_reader(c) : 0;
  retire(c);
  ms_spin_unlock(&c->lock);
  if (reader != 0) {
    ms_promise_io_done(reader);
  }
}

void msrt_pipe_close_reader(int64_t pipe) {
  PipeCell *c = cell_lock(pipe);
  if (c == NULL) {
    return;
  }
  c->reader_open = false;
  atomic_store(&c->waiting, 0);
  ring_clear(&c->queue);
  ring_clear(&c->front);
  ring_clear(&c->local);
  atomic_store_explicit(&c->queue_len, 0, memory_order_relaxed);
  MsPromise *flushes = c->flushes;
  const size_t count = c->flush_count;
  c->flushes = NULL;
  c->flush_count = c->flush_cap = 0;
  retire(c);
  ms_spin_unlock(&c->lock);
  complete_flushes(flushes, count);
}
