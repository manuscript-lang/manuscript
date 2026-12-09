/* queue.c: per-isolate unstarted-work rings (owner push/remove lock-free; thieves lock). */
#include "runtime/core/scheduler.h"

#include <stdalign.h>
#include <stdatomic.h>

#include "abi/layout.h"
#include "base/alloc.h"
#include "runtime/sys/spin.h"

typedef struct QEntry {
  _Atomic uint64_t id; /* 0 = taken or removed */
  int64_t at;          /* first look timestamp, Q_NOT_SEEN, or Q_AGED */
  void *work;
} QEntry;

static const int64_t Q_NOT_SEEN = 0;
static const int64_t Q_AGED = INT64_MIN;

typedef struct QRing {
  alignas(MS_CACHE_LINE) MsSpin lock;
  QEntry *items;
  size_t capacity;
  _Atomic uint64_t head;
  alignas(MS_CACHE_LINE) _Atomic uint64_t tail;
} QRing;

static QRing q_rings[MS_MAX_ISOLATES];

static QRing *q_of(uint32_t isolate) { return isolate < MS_MAX_ISOLATES ? &q_rings[isolate] : NULL; }

static QEntry *q_at(const QRing *q, uint64_t seq) { return &q->items[(size_t)seq & (q->capacity - 1)]; }
static uint64_t q_id(const QEntry *e) { return atomic_load_explicit(&e->id, memory_order_relaxed); }
static uint64_t q_head(const QRing *q) { return atomic_load_explicit(&q->head, memory_order_acquire); }
static uint64_t q_tail(const QRing *q) { return atomic_load_explicit(&q->tail, memory_order_acquire); }

static uint64_t q_trim(QRing *q, uint64_t tail) {
  uint64_t head = q_head(q);
  while (head < tail && q_id(q_at(q, head)) == 0) {
    head++;
  }
  atomic_store_explicit(&q->head, head, memory_order_release);
  return head;
}

static void q_make_room(QRing *q, uint64_t tail) {
  ms_spin_lock(&q->lock);
  const uint64_t head = q_trim(q, tail);
  if (tail - head == q->capacity) {
    const size_t cap = q->capacity == 0 ? 16 : q->capacity * 2;
    QEntry *const items = ms_alloc(cap * sizeof *items);
    for (size_t at = 0; at < cap; at++) {
      atomic_init(&items[at].id, 0);
    }
    for (uint64_t at = head; at < tail; at++) {
      const QEntry *const from = q_at(q, at);
      QEntry *const to = &items[(size_t)at & (cap - 1)];
      atomic_init(&to->id, q_id(from));
      to->at = from->at;
      to->work = from->work;
    }
    ms_free(q->items);
    q->items = items;
    q->capacity = cap;
  }
  ms_spin_unlock(&q->lock);
}

static void q_date_unseen(QRing *q, uint64_t head, uint64_t tail, int64_t now_ns) {
  for (uint64_t at = tail; at > head; at--) {
    QEntry *const e = q_at(q, at - 1);
    if (e->at != Q_NOT_SEEN) {
      return;
    }
    e->at = now_ns;
  }
}

MS_ALWAYS_INLINE bool ms_queue_push(uint32_t isolate, uint64_t id, void *work, bool aged, uint64_t *sequence) {
  QRing *const q = q_of(isolate);
  if (q == NULL || id == 0) {
    return false;
  }
  const uint64_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
  if (tail - q_head(q) >= q->capacity) {
    q_make_room(q, tail);
  }
  QEntry *const e = q_at(q, tail);
  e->at = aged ? Q_AGED : Q_NOT_SEEN;
  e->work = work;
  atomic_store_explicit(&e->id, id, memory_order_relaxed);
  *sequence = tail;
  atomic_store(&q->tail, tail + 1); /* seq_cst against a looker's last look in ms_workers_nudge */
  return true;
}

MS_ALWAYS_INLINE bool ms_queue_push_local(uint32_t isolate, uint64_t id, void *work, uint64_t *sequence) {
  QRing *const q = q_of(isolate);
  if (q == NULL || id == 0) {
    return false;
  }
  const uint64_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
  if (tail - atomic_load_explicit(&q->head, memory_order_relaxed) >= q->capacity) {
    q_make_room(q, tail);
  }
  QEntry *const e = q_at(q, tail);
  e->at = Q_NOT_SEEN;
  e->work = work;
  atomic_store_explicit(&e->id, id, memory_order_relaxed);
  *sequence = tail;
  atomic_store_explicit(&q->tail, tail + 1, memory_order_relaxed);
  return true;
}

MS_ALWAYS_INLINE bool ms_queue_remove_local(uint32_t isolate, uint64_t id, uint64_t sequence) {
  QRing *const q = q_of(isolate);
  if (q == NULL || q->capacity == 0) {
    return false;
  }
  QEntry *const e = q_at(q, sequence);
  if (atomic_load_explicit(&e->id, memory_order_relaxed) != id) {
    return false;
  }
  atomic_store_explicit(&e->id, 0, memory_order_relaxed);
  uint64_t head = atomic_load_explicit(&q->head, memory_order_relaxed);
  if (sequence == head) {
    const uint64_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    head++;
    while (head < tail && atomic_load_explicit(&q_at(q, head)->id, memory_order_relaxed) == 0) {
      head++;
    }
    atomic_store_explicit(&q->head, head, memory_order_relaxed);
  }
  return true;
}

MS_ALWAYS_INLINE bool ms_queue_remove(uint32_t isolate, uint64_t id, uint64_t sequence) {
  QRing *const q = q_of(isolate);
  if (q == NULL || q->capacity == 0) {
    return false;
  }
  uint64_t expected = id;
  return atomic_compare_exchange_strong_explicit(&q_at(q, sequence)->id, &expected, 0, memory_order_acq_rel,
                                                 memory_order_relaxed);
}

bool ms_queue_steal(uint32_t isolate, int64_t now_ns, int64_t beat_ns, uint64_t *id, void **work,
                    int64_t *oldest_out) {
  if (oldest_out != NULL) {
    *oldest_out = INT64_MAX;
  }
  QRing *const q = q_of(isolate);
  if (q == NULL || ms_queue_length(isolate) == 0) {
    return false;
  }
  bool taken = false;
  ms_spin_lock(&q->lock);
  const uint64_t tail = q_tail(q);
  uint64_t head = q_trim(q, tail);
  if (beat_ns >= 0) {
    q_date_unseen(q, head, tail, now_ns);
  }
  while (!taken && head < tail && (beat_ns < 0 || q_at(q, head)->at <= now_ns - beat_ns)) {
    QEntry *const oldest = q_at(q, head);
    uint64_t found = q_id(oldest);
    taken = found != 0 &&
            atomic_compare_exchange_strong_explicit(&oldest->id, &found, 0, memory_order_acq_rel, memory_order_relaxed);
    if (taken) {
      *id = found;
      *work = oldest->work;
    }
    head = q_trim(q, tail);
  }
  if (!taken && oldest_out != NULL && head < tail) {
    *oldest_out = q_at(q, head)->at;
  }
  ms_spin_unlock(&q->lock);
  return taken;
}

bool ms_queue_due(uint32_t isolate, int64_t now_ns, int64_t beat_ns) {
  QRing *const q = q_of(isolate);
  if (q == NULL) {
    return false;
  }
  bool due = false;
  ms_spin_lock(&q->lock);
  const uint64_t tail = q_tail(q);
  const uint64_t head = q_trim(q, tail);
  for (uint64_t at = tail; !due && at > head; at--) {
    const QEntry *const e = q_at(q, at - 1);
    if (e->at != Q_NOT_SEEN) {
      break;
    }
    due = q_id(e) != 0;
  }
  due = due || (head < tail && q_at(q, head)->at <= now_ns - beat_ns);
  ms_spin_unlock(&q->lock);
  return due;
}

size_t ms_queue_length(uint32_t isolate) {
  const QRing *const q = q_of(isolate);
  if (q == NULL) {
    return 0;
  }
  const uint64_t tail = atomic_load(&q->tail);
  const uint64_t head = q_head(q);
  return tail > head ? (size_t)(tail - head) : 0;
}

void ms_queue_release(uint32_t isolate, void (*drop)(void *work)) {
  QRing *const q = q_of(isolate);
  if (q == NULL) {
    return;
  }
  ms_spin_lock(&q->lock);
  const uint64_t tail = q_tail(q);
  for (uint64_t at = q_head(q); drop != NULL && at < tail; at++) {
    const QEntry *const e = q_at(q, at);
    if (q_id(e) != 0) {
      drop(e->work);
    }
  }
  ms_free(q->items);
  q->items = NULL;
  q->capacity = 0;
  atomic_store_explicit(&q->head, tail, memory_order_relaxed);
  ms_spin_unlock(&q->lock);
}
