/* Owns Manuscript's allocator for blocks up to 64 KiB: segments, pages, size classes, per-thread heaps and the
 * hand-over of a finished thread's segments (see heap.h). Blocks above 64 KiB are heap_large.c. */
#include <string.h>

#include "base/clock.h"
#include "base/fatal.h"
#include "base/heap_impl.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

enum {
  SMALL_SHIFT = 16,
  MEDIUM_SHIFT = 19,
  SMALL_PAGES = MS_HEAP_SEGMENT_SIZE >> SMALL_SHIFT,
  MEDIUM_PAGES = MS_HEAP_SEGMENT_SIZE >> MEDIUM_SHIFT,
  MAX_SMALL_PAGE_BLOCK = 8192, /* larger classes live in medium pages */
  CLASSES = 44,
  SEGMENT_CACHE = 4
};

typedef struct Block {
  struct Block *next;
} Block;

typedef enum { PAGE_FREE = 0, PAGE_QUEUED, PAGE_FULL } PageState;

typedef struct Page {
  Block *free; /* blocks given back by the owner, ready to reuse */
  uint8_t *bump; /* never-used room: the next block */
  uint8_t *bump_end; /* ... up to here, a multiple of block_size from the start */
  uint32_t used; /* blocks handed out and not yet back on `free` or `remote` collected */
  uint32_t block_size;
  _Atomic(Block *) remote; /* blocks other threads gave back */
  struct Page *next, *prev;
  uint8_t klass;
  uint8_t state;
  bool zero_bump; /* the never-used room is fresh from the system, so it reads as zero */
  uint32_t freed_ms; /* when a free page was given back (see `now_ms`); 0 once its memory went back to the system */
} Page;
_Static_assert(sizeof(Page) == 64, "a page record is one cache line");

struct Heap;
typedef struct Segment {
  uint32_t kind; /* first word, shared with HeapLarge */
  uint32_t shift;
  _Atomic(struct Heap *) heap; /* the owner; &no_heap while abandoned */
  uint32_t npages, high, zero_from, used_pages;
  uint64_t free_bits[SMALL_PAGES / 64]; /* bit i: slot i is a free page; reuse takes the lowest address first */
  uint32_t cached_ms; /* when the empty segment went into the cache */
  struct Segment *owned_next, *owned_prev;
  struct Segment *avail_next, *avail_prev;
  struct Segment *abandoned_next;
  bool in_avail;
  Page pages[SMALL_PAGES];
} Segment;

typedef struct Heap {
  Page *cur[CLASSES]; /* the page the fast path reads: the head of queue, or the empty page */
  Page *queue[CLASSES]; /* pages with room */
  Page *full[CLASSES]; /* pages without room, kept to take blocks other threads gave back */
  Segment *owned;
  Segment *avail[2]; /* owned segments of each kind that still have a page to hand out */
  uint32_t purged_ms; /* when this heap last looked for idle memory */
  _Atomic uint64_t remote_mask; /* classes that may have blocks given back by other threads */
  struct Heap *pool_next;
} Heap;

static Page empty_page;
static Heap no_heap;
#ifdef __APPLE__
/* macOS allocates a thread-local variable's storage with malloc on the thread's first use. With the C library's malloc
 * on this heap that would recurse, so the heap's per-thread pointer lives in the pthread key the thread-exit hook
 * already needs (exit_key below). A key not made yet is ~0, which the lookup answers with NULL. */
static _Atomic unsigned long exit_key_id = ~0ul;
static Heap *tls_get(void) {
  const unsigned long key = atomic_load_explicit(&exit_key_id, memory_order_relaxed);
  return key == ~0ul ? NULL : (Heap *)pthread_getspecific((pthread_key_t)key);
}
static void tls_set(Heap *h) { (void)h; } /* register_exit stores it in the key */
#else
static _Thread_local Heap *tls_heap;
static Heap *tls_get(void) { return tls_heap; }
static void tls_set(Heap *h) { tls_heap = h; }
#endif

/* ---- shared state: a few short spin locks ---- */

typedef struct SpinLock {
  atomic_flag flag;
} SpinLock;
static void lock(SpinLock *l) {
  while (atomic_flag_test_and_set_explicit(&l->flag, memory_order_acquire)) {
  }
}
static void unlock(SpinLock *l) { atomic_flag_clear_explicit(&l->flag, memory_order_release); }

static SpinLock pool_lock = {ATOMIC_FLAG_INIT};
static Heap *pool_free;

static SpinLock abandoned_lock = {ATOMIC_FLAG_INIT};
static Segment *abandoned_list;
static _Atomic size_t abandoned_count;

static SpinLock segment_cache_lock = {ATOMIC_FLAG_INIT};
static Segment *segment_cache[SEGMENT_CACHE];

static _Atomic int64_t committed_bytes;
void ms_heap_committed_add(int64_t delta) { atomic_fetch_add_explicit(&committed_bytes, delta, memory_order_relaxed); }
int64_t ms_heap_committed(void) { return atomic_load_explicit(&committed_bytes, memory_order_relaxed); }

/* ---- size classes: 16-byte steps to 128, then four per doubling ---- */

static inline size_t class_of(size_t n) {
  if (n <= 16) return 0;
  if (n <= 128) return ((n + 15) >> 4) - 1;
  const size_t w = n - 1;
  const unsigned b = 63U - (unsigned)__builtin_clzll(w);
  return 8 + (b - 7) * 4 + ((w >> (b - 2)) & 3);
}

static inline uint32_t class_bytes(size_t k) {
  if (k < 8) return (uint32_t)(k + 1) * 16;
  return (uint32_t)(5 + ((k - 8) & 3)) << (5 + (k - 8) / 4);
}

/* ---- page lists ---- */

static _Atomic int64_t purged_bytes; /* free pages whose memory went back to the system */
static void purged_add(int64_t delta) { atomic_fetch_add_explicit(&purged_bytes, delta, memory_order_relaxed); }
int64_t ms_heap_purged(void) { return atomic_load_explicit(&purged_bytes, memory_order_relaxed); }

static void list_push(Page **head, Page *p) {
  p->prev = NULL;
  p->next = *head;
  if (*head != NULL) (*head)->prev = p;
  *head = p;
}

static void list_remove(Page **head, Page *p) {
  if (p->prev != NULL)
    p->prev->next = p->next;
  else
    *head = p->next;
  if (p->next != NULL) p->next->prev = p->prev;
  p->next = p->prev = NULL;
}

static void cur_refresh(Heap *h, size_t k) { h->cur[k] = h->queue[k] != NULL ? h->queue[k] : &empty_page; }

static void page_collect(Page *p) {
  Block *list = atomic_exchange_explicit(&p->remote, NULL, memory_order_acquire);
  if (list == NULL) return;
  uint32_t n = 1;
  Block *tail = list;
  while (tail->next != NULL) {
    tail = tail->next;
    n++;
  }
  tail->next = p->free;
  p->free = list;
  p->used -= n;
}

static bool page_has_room(const Page *p) { return p->free != NULL || p->bump < p->bump_end; }

/* ---- segments ---- */

/* Memory that is free but still resident goes back to the system once it has sat unused for this long (jemalloc's
 * decay): short enough that a program that shrinks soon gives the room back, long enough that a loop that frees and
 * allocates the same pages does not pay a system call and a fault each round. */
static _Atomic uint32_t decay_ms = 1000;

void ms_heap_set_decay_ms(uint32_t ms) { atomic_store_explicit(&decay_ms, ms, memory_order_relaxed); }

uint32_t ms_heap_now_ms(void) {
  const uint32_t t = (uint32_t)(ms_clock_ns() / 1000000);
  return t == 0 ? 1 : t;
}

bool ms_heap_aged(uint32_t stamp, uint32_t now) {
  return stamp != 0 && (uint32_t)(now - stamp) >= atomic_load_explicit(&decay_ms, memory_order_relaxed);
}

static bool has_free_page(const Segment *s) {
  for (size_t i = 0; i < SMALL_PAGES / 64; i++)
    if (s->free_bits[i] != 0) return true;
  return false;
}

static void free_page_add(Segment *s, uint32_t index) { s->free_bits[index / 64] |= (uint64_t)1 << (index % 64); }

/* The free page with the lowest address, or UINT32_MAX. */
static uint32_t free_page_take(Segment *s) {
  for (size_t i = 0; i < SMALL_PAGES / 64; i++) {
    if (s->free_bits[i] == 0) continue;
    const uint32_t bit = (uint32_t)__builtin_ctzll(s->free_bits[i]);
    s->free_bits[i] &= s->free_bits[i] - 1;
    return (uint32_t)(i * 64) + bit;
  }
  return UINT32_MAX;
}

static Segment *segment_of(const void *block) { return (Segment *)((uintptr_t)block & HEAP_SEGMENT_MASK); }

static void avail_push(Heap *h, Segment *s) {
  const size_t k = s->kind - 1;
  Segment *prev = NULL, *next = h->avail[k];
  while (next != NULL && next < s) { /* lowest address first, so the high ones empty out and go back */
    prev = next;
    next = next->avail_next;
  }
  s->avail_prev = prev;
  s->avail_next = next;
  if (next != NULL) next->avail_prev = s;
  if (prev != NULL)
    prev->avail_next = s;
  else
    h->avail[k] = s;
  s->in_avail = true;
}

static void avail_remove(Heap *h, Segment *s) {
  if (!s->in_avail) return;
  if (s->avail_prev != NULL)
    s->avail_prev->avail_next = s->avail_next;
  else
    h->avail[s->kind - 1] = s->avail_next;
  if (s->avail_next != NULL) s->avail_next->avail_prev = s->avail_prev;
  s->avail_next = s->avail_prev = NULL;
  s->in_avail = false;
}

static void owned_push(Heap *h, Segment *s) {
  s->owned_prev = NULL;
  s->owned_next = h->owned;
  if (h->owned != NULL) h->owned->owned_prev = s;
  h->owned = s;
}

static void owned_remove(Heap *h, Segment *s) {
  if (s->owned_prev != NULL)
    s->owned_prev->owned_next = s->owned_next;
  else
    h->owned = s->owned_next;
  if (s->owned_next != NULL) s->owned_next->owned_prev = s->owned_prev;
  s->owned_next = s->owned_prev = NULL;
}

static void segment_discard(Segment *s) {
  for (uint32_t i = 1; i < s->high; i++) /* its pages are all free and start over, purged or not */
    if (s->pages[i].state == PAGE_FREE && s->pages[i].freed_ms == 0) purged_add(-((int64_t)1 << s->shift));
  s->cached_ms = ms_heap_now_ms();
  lock(&segment_cache_lock);
  for (size_t i = 0; i < SEGMENT_CACHE; i++) {
    if (segment_cache[i] != NULL) continue;
    segment_cache[i] = s;
    unlock(&segment_cache_lock);
    return;
  }
  unlock(&segment_cache_lock);
  ms_heap_committed_add(-(int64_t)MS_HEAP_SEGMENT_SIZE);
  ms_heap_os_unmap(s, MS_HEAP_SEGMENT_SIZE);
}

/* An owned segment with no page in use goes back to the system (through the cache). */
static void segment_release(Heap *h, Segment *s) {
  avail_remove(h, s);
  owned_remove(h, s);
  segment_discard(s);
}

static Segment *segment_new(Heap *h, uint32_t kind) {
  Segment *s = NULL;
  bool fresh = false;
  lock(&segment_cache_lock);
  for (size_t i = 0; i < SEGMENT_CACHE && s == NULL; i++) {
    s = segment_cache[i];
    segment_cache[i] = NULL;
  }
  unlock(&segment_cache_lock);
  if (s == NULL) {
    s = ms_heap_os_map(MS_HEAP_SEGMENT_SIZE,
                       MS_HEAP_GRANULE); /* the header; pages are committed as they are first used */
    if (s == NULL) return NULL;
    ms_heap_committed_add((int64_t)MS_HEAP_SEGMENT_SIZE);
    fresh = true;
  }
  s->kind = kind;
  s->shift = kind == HEAP_KIND_SMALL ? SMALL_SHIFT : MEDIUM_SHIFT;
  s->npages = kind == HEAP_KIND_SMALL ? SMALL_PAGES : MEDIUM_PAGES;
  s->high = 1; /* the first slot holds this header */
  s->zero_from = fresh ? 1 : s->npages;
  s->used_pages = 0;
  memset(s->free_bits, 0, sizeof s->free_bits);
  s->in_avail = false;
  atomic_store_explicit(&s->heap, h, memory_order_release);
  owned_push(h, s);
  avail_push(h, s);
  return s;
}

/* ---- giving idle memory back ---- */

/* Free pages that sat idle for the decay, and cached empty segments likewise, give their memory back to the system.
 * They keep their place (a purged page is recommitted when it is next handed out), so addresses stay dense. Runs from
 * the slow paths, at most once per decay per heap, so a thread that stops allocating also stops purging. */
static void heap_purge(Heap *h, uint32_t now) {
  const uint32_t decay = atomic_load_explicit(&decay_ms, memory_order_relaxed);
  if ((uint32_t)(now - h->purged_ms) < decay / 4) return;
  h->purged_ms = now;
  for (Segment *s = h->owned; s != NULL; s = s->owned_next) {
    const size_t page_bytes = (size_t)1 << s->shift;
    uint32_t run_start = 0, run_len = 0; /* neighbouring aged pages go back in one call */
    for (uint32_t index = 1; index <= s->high; index++) {
      const bool take = index < s->high && (s->free_bits[index / 64] >> (index % 64) & 1) != 0 &&
                        ms_heap_aged(s->pages[index].freed_ms, now);
      if (take) {
        if (run_len == 0) run_start = index;
        run_len++;
        s->pages[index].freed_ms = 0;
        continue;
      }
      if (run_len == 0) continue;
      ms_heap_os_decommit((uint8_t *)s + ((size_t)run_start << s->shift), run_len * page_bytes);
      purged_add((int64_t)(run_len * page_bytes));
      run_len = 0;
    }
  }
  ms_heap_large_purge(now);
  Segment *old[SEGMENT_CACHE];
  size_t n = 0;
  lock(&segment_cache_lock);
  for (size_t i = 0; i < SEGMENT_CACHE; i++) {
    Segment *c = segment_cache[i];
    if (c == NULL || !ms_heap_aged(c->cached_ms, now)) continue;
    segment_cache[i] = NULL;
    old[n++] = c;
  }
  unlock(&segment_cache_lock);
  for (size_t i = 0; i < n; i++) { /* an aged cached segment goes back whole: the cache keeps only recent ones */
    ms_heap_committed_add(-(int64_t)MS_HEAP_SEGMENT_SIZE);
    ms_heap_os_unmap(old[i], MS_HEAP_SEGMENT_SIZE);
  }
}

/* ---- pages ---- */

static bool page_acquire(Heap *h, size_t k) {
  const uint32_t bytes = class_bytes(k);
  const uint32_t kind = bytes <= MAX_SMALL_PAGE_BLOCK ? HEAP_KIND_SMALL : HEAP_KIND_MEDIUM;
  Segment *s;
  for (;;) {
    s = h->avail[kind - 1];
    if (s == NULL) {
      s = segment_new(h, kind);
      if (s == NULL) return false;
      break;
    }
    if (has_free_page(s) || s->high < s->npages) break;
    avail_remove(h, s);
  }
  Page *p;
  bool zero = false, carved = false;
  bool purged = false;
  const uint32_t reuse = free_page_take(s);
  if (reuse != UINT32_MAX) {
    p = &s->pages[reuse];
    purged = p->freed_ms == 0;
  } else {
    const uint32_t index = s->high++;
    p = &s->pages[index];
    zero = index >= s->zero_from;
    carved = true;
  }
  const size_t page_bytes = (size_t)1 << s->shift;
  uint8_t *start = (uint8_t *)s + ((size_t)(p - s->pages) << s->shift);
  if ((carved || purged) && !ms_heap_os_commit(start, page_bytes)) { /* a no-op off Windows */
    if (carved)
      s->high--;
    else
      free_page_add(s, (uint32_t)(p - s->pages));
    return false;
  }
  if (purged) purged_add(-(int64_t)page_bytes);
  p->free = NULL;
  p->bump = start;
  p->bump_end = start + (page_bytes / bytes) * bytes;
  p->used = 0;
  p->block_size = bytes;
  atomic_store_explicit(&p->remote, NULL, memory_order_relaxed);
  p->klass = (uint8_t)k;
  p->zero_bump = zero;
  p->state = PAGE_QUEUED;
  s->used_pages++;
  list_push(&h->queue[k], p);
  cur_refresh(h, k);
  return true;
}

/* A segment just lost a page: keep it for reuse, or give it up when it is empty and another segment has room. */
static void segment_gained_room(Heap *h, Segment *s) {
  if (s->used_pages == 0) {
    Segment *top = h->avail[s->kind - 1];
    const bool others = top != NULL && (top != s || s->avail_next != NULL);
    if (others) {
      segment_release(h, s);
      return;
    }
  }
  if (!s->in_avail) avail_push(h, s);
}

static void page_return(Heap *h, Segment *s, Page *p) {
  p->state = PAGE_FREE;
  p->prev = NULL;
  p->next = NULL;
  const uint32_t now = ms_heap_now_ms();
  p->freed_ms = now;
  free_page_add(s, (uint32_t)(p - s->pages));
  s->used_pages--;
  segment_gained_room(h, s);
  heap_purge(h, now); /* `s` may be gone */
}

/* A block was freed into a page that was full, or that is now empty. */
static void page_free_slow(Heap *h, Segment *s, Page *p) {
  const size_t k = p->klass;
  if (p->state == PAGE_FULL) {
    list_remove(&h->full[k], p);
    list_push(&h->queue[k], p);
    p->state = PAGE_QUEUED;
    cur_refresh(h, k);
  }
  if (p->used != 0) return;
  if (h->queue[k] == p && p->next == NULL)
    return; /* the only page of its class stays, so a loop of one block does not churn */
  list_remove(&h->queue[k], p);
  cur_refresh(h, k);
  page_return(h, s, p);
}

/* ---- threads ---- */

#ifdef _WIN32
static DWORD exit_slot = FLS_OUT_OF_INDEXES;
static void heap_retire(Heap *h);
static void NTAPI exit_callback(void *value) {
  if (value == NULL) return;
  tls_set(NULL);
  heap_retire(value);
}
static INIT_ONCE exit_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK exit_init(PINIT_ONCE once, PVOID parameter, PVOID *context) {
  (void)once;
  (void)parameter;
  (void)context;
  exit_slot = FlsAlloc(exit_callback);
  return TRUE;
}
static void register_exit(Heap *h) {
  InitOnceExecuteOnce(&exit_once, exit_init, NULL, NULL);
  if (exit_slot != FLS_OUT_OF_INDEXES) FlsSetValue(exit_slot, h);
}
#else
static pthread_key_t exit_key;
static pthread_once_t exit_once = PTHREAD_ONCE_INIT;
static void heap_retire(Heap *h);
static void exit_callback(void *value) {
  tls_set(NULL);
  heap_retire(value);
}
static void exit_init(void) {
  pthread_key_create(&exit_key, exit_callback);
#ifdef __APPLE__
  atomic_store_explicit(&exit_key_id, (unsigned long)exit_key, memory_order_relaxed);
#endif
}
static void register_exit(Heap *h) {
  pthread_once(&exit_once, exit_init);
  pthread_setspecific(exit_key, h);
}
#endif

static Heap *heap_create(void) {
  lock(&pool_lock);
  Heap *h = pool_free;
  if (h != NULL)
    pool_free = h->pool_next;
  else {
    enum { CHUNK = MS_HEAP_GRANULE };
    uint8_t *chunk = ms_heap_os_map(CHUNK, CHUNK);
    if (chunk == NULL) {
      unlock(&pool_lock);
      return NULL;
    }
    ms_heap_committed_add(CHUNK);
    const size_t count = CHUNK / sizeof(Heap);
    for (size_t i = 1; i < count; i++) {
      Heap *spare = (Heap *)(void *)(chunk + i * sizeof(Heap));
      spare->pool_next = pool_free;
      pool_free = spare;
    }
    h = (Heap *)(void *)chunk;
  }
  unlock(&pool_lock);
  memset(h->queue, 0, sizeof h->queue);
  memset(h->full, 0, sizeof h->full);
  h->owned = NULL;
  h->avail[0] = h->avail[1] = NULL;
  h->purged_ms = 0;
  h->pool_next = NULL;
  atomic_store_explicit(&h->remote_mask, 0, memory_order_relaxed);
  for (size_t k = 0; k < CLASSES; k++) h->cur[k] = &empty_page;
  tls_set(h);
  register_exit(h);
  return h;
}

/* A thread's end: segments with pages in use are handed to the shared list, empty ones go back to the system. */
static void heap_retire(Heap *h) {
  Segment *s = h->owned;
  while (s != NULL) {
    Segment *next = s->owned_next;
    s->owned_next = s->owned_prev = NULL;
    s->avail_next = s->avail_prev = NULL;
    s->in_avail = false;
    if (s->used_pages == 0) {
      segment_discard(s);
    } else {
      atomic_store_explicit(&s->heap, &no_heap, memory_order_release);
      lock(&abandoned_lock);
      s->abandoned_next = abandoned_list;
      abandoned_list = s;
      unlock(&abandoned_lock);
      atomic_fetch_add_explicit(&abandoned_count, 1, memory_order_relaxed);
    }
    s = next;
  }
  lock(&pool_lock);
  h->pool_next = pool_free;
  pool_free = h;
  unlock(&pool_lock);
}

/* Takes over one abandoned segment: its pages are sorted back into this heap's lists. */
static bool heap_adopt(Heap *h) {
  if (atomic_load_explicit(&abandoned_count, memory_order_relaxed) == 0) return false;
  lock(&abandoned_lock);
  Segment *s = abandoned_list;
  if (s != NULL) abandoned_list = s->abandoned_next;
  unlock(&abandoned_lock);
  if (s == NULL) return false;
  atomic_fetch_sub_explicit(&abandoned_count, 1, memory_order_relaxed);
  atomic_store_explicit(&s->heap, h, memory_order_release);
  owned_push(h, s);
  for (uint32_t i = 1; i < s->high; i++) {
    Page *p = &s->pages[i];
    if (p->state == PAGE_FREE) continue;
    page_collect(p);
    p->next = p->prev = NULL;
    if (p->used == 0) {
      p->state = PAGE_FREE;
      p->freed_ms = ms_heap_now_ms();
      free_page_add(s, i);
      s->used_pages--;
    } else if (page_has_room(p)) {
      list_push(&h->queue[p->klass], p);
      p->state = PAGE_QUEUED;
    } else {
      list_push(&h->full[p->klass], p);
      p->state = PAGE_FULL;
    }
  }
  for (size_t k = 0; k < CLASSES; k++) cur_refresh(h, k);
  /* A free that read the owner before it changed went to the old one: look at every class once. */
  atomic_fetch_or_explicit(&h->remote_mask, ~(uint64_t)0, memory_order_seq_cst);
  if (s->used_pages == 0) {
    Segment *top = h->avail[s->kind - 1];
    if (top != NULL)
      segment_release(h, s);
    else
      avail_push(h, s);
  } else if (has_free_page(s) || s->high < s->npages) {
    avail_push(h, s);
  }
  return true;
}

/* ---- checks: the counting runtime (MS_STATS) catches the misuse that a plain heap hides ----
 * A freed block is filled with 0xDF behind a marker, and a block that is handed out is filled with 0xAA, so a read of
 * a freed or never-written block sees garbage a test can notice. A second free finds the marker; a write into a freed
 * block shows when it is next handed out. Large blocks are unmapped at once (no cache), so a read faults. */
#ifdef MS_STATS
#define HEAP_CHECKS 1
#else
#define HEAP_CHECKS 0
#endif

static uint64_t freed_marker(const void *block) { return 0xDEADFEEDC0FFEE11ULL ^ (uint64_t)(uintptr_t)block; }

static void check_free(void *block, size_t size) {
  uint64_t word;
  memcpy(&word, (uint8_t *)block + 8, sizeof word);
  if (word == freed_marker(block)) ms_fatal(MS_FATAL_INVARIANT, "heap: block freed twice");
  memset((uint8_t *)block + 16, 0xDF, size - 16);
  word = freed_marker(block);
  memcpy((uint8_t *)block + 8, &word, sizeof word);
}

static void check_reuse(void *block, size_t size) {
  uint64_t word;
  memcpy(&word, (uint8_t *)block + 8, sizeof word);
  if (word != freed_marker(block)) ms_fatal(MS_FATAL_INVARIANT, "heap: freed block was written to");
  for (size_t i = 16; i < size; i++)
    if (((uint8_t *)block)[i] != 0xDF) ms_fatal(MS_FATAL_INVARIANT, "heap: freed block was written to");
  memset(block, 0xAA, size);
}

/* ---- allocation ---- */

static inline void *take_free(Page *p, bool zero) {
  Block *b = p->free;
  p->free = b->next;
  p->used++;
  if (HEAP_CHECKS) check_reuse(b, p->block_size);
  if (zero) memset(b, 0, p->block_size);
  return b;
}

static inline void *take_bump(Page *p, bool zero) {
  uint8_t *b = p->bump;
  p->bump = b + p->block_size;
  p->used++;
  if (zero && !p->zero_bump) memset(b, 0, p->block_size);
  if (HEAP_CHECKS && !zero) memset(b, 0xAA, p->block_size);
  return b;
}

/* Takes back what other threads gave to the first `limit` full pages of a class; a page that is then empty goes back
 * to its segment, one with room joins the queue. True when the queue has a page again. */
static bool full_scan(Heap *h, size_t k, size_t limit) {
  bool found = false;
  Page *next;
  for (Page *q = h->full[k]; q != NULL && limit-- != 0; q = next) {
    next = q->next;
    page_collect(q);
    if (q->used == 0) {
      list_remove(&h->full[k], q);
      page_return(h, segment_of(q), q);
    } else if (q->free != NULL) {
      list_remove(&h->full[k], q);
      list_push(&h->queue[k], q);
      q->state = PAGE_QUEUED;
      found = true;
    }
  }
  cur_refresh(h, k);
  return found || h->queue[k] != NULL;
}

static void *small_slow(size_t k, bool zero) {
  Heap *h = tls_get();
  if (h == NULL) {
    h = heap_create();
    if (h == NULL) return NULL;
  }
  heap_purge(h, ms_heap_now_ms());
  for (;;) {
    Page *p = h->queue[k];
    if (p != NULL) {
      if (atomic_load_explicit(&p->remote, memory_order_relaxed) != NULL) page_collect(p);
      if (p->used == 0 && (p->next != NULL || p->prev != NULL)) { /* emptied by other threads' frees */
        list_remove(&h->queue[k], p);
        cur_refresh(h, k);
        page_return(h, segment_of(p), p);
        continue;
      }
      if (p->free != NULL) return take_free(p, zero);
      if (p->bump < p->bump_end) return take_bump(p, zero);
      list_remove(&h->queue[k], p);
      list_push(&h->full[k], p);
      p->state = PAGE_FULL;
      cur_refresh(h, k);
      continue;
    }
    const uint64_t bit = (uint64_t)1 << (k & 63);
    if ((atomic_load_explicit(&h->remote_mask, memory_order_relaxed) & bit) != 0) {
      atomic_fetch_and_explicit(&h->remote_mask, ~bit, memory_order_seq_cst);
      if (full_scan(h, k, SIZE_MAX)) continue;
    }
    if (heap_adopt(h)) continue;
    /* The class bit can miss a free that raced with an adoption: before mapping more, look at a few full pages. */
    if (full_scan(h, k, 8)) continue;
    if (!page_acquire(h, k)) return NULL;
  }
}

void *ms_heap_alloc(size_t size) {
  if (UNLIKELY(size > HEAP_MAX_SMALL)) {
    bool zeroed;
    return ms_heap_large_alloc(size, false, &zeroed);
  }
  const size_t k = class_of(size);
  Heap *h = tls_get();
  if (LIKELY(h != NULL && !HEAP_CHECKS)) {
    Page *p = h->cur[k];
    Block *b = p->free;
    if (LIKELY(b != NULL)) {
      p->free = b->next;
      p->used++;
      return b;
    }
    uint8_t *bump = p->bump;
    if (LIKELY(bump < p->bump_end)) {
      p->bump = bump + p->block_size;
      p->used++;
      return bump;
    }
  }
  return small_slow(k, false);
}

void *ms_heap_alloc_zeroed(size_t size) {
  if (UNLIKELY(size > HEAP_MAX_SMALL)) {
    bool zeroed;
    void *block = ms_heap_large_alloc(size, false, &zeroed);
    if (block != NULL && !zeroed) memset(block, 0, size);
    return block;
  }
  const size_t k = class_of(size);
  Heap *h = tls_get();
  if (LIKELY(h != NULL && !HEAP_CHECKS)) {
    Page *p = h->cur[k];
    if (p->free != NULL) return take_free(p, true);
    if (p->bump < p->bump_end) return take_bump(p, true);
  }
  return small_slow(k, true);
}

/* ---- free ---- */

/* Once the block is on the page's list the owner may collect it, free the page and give the segment back, so nothing
 * of the segment or page is read after the push: the owner and the class are read first (a Heap is never unmapped).
 * The push comes before the class bit is set, and a fence orders the two, so an owner that cleared the bit and
 * scanned before the push sees the bit again afterwards. */
static void remote_free(Segment *s, Page *p, Block *b) {
  if (HEAP_CHECKS) check_free(b, p->block_size);
  Heap *owner = atomic_load_explicit(&s->heap, memory_order_acquire);
  const uint64_t bit = (uint64_t)1 << (p->klass & 63);
  Block *head = atomic_load_explicit(&p->remote, memory_order_relaxed);
  do {
    b->next = head;
  } while (!atomic_compare_exchange_weak_explicit(&p->remote, &head, b, memory_order_release, memory_order_relaxed));
  atomic_thread_fence(memory_order_seq_cst);
  if ((atomic_load_explicit(&owner->remote_mask, memory_order_relaxed) & bit) == 0)
    atomic_fetch_or_explicit(&owner->remote_mask, bit, memory_order_seq_cst);
}

void ms_heap_free(void *block) {
  if (block == NULL) return;
  Segment *s = segment_of(block);
  if (UNLIKELY(s->kind == HEAP_KIND_LARGE)) {
    ms_heap_large_free(block);
    return;
  }
  Page *p = &s->pages[((uintptr_t)block - (uintptr_t)s) >> s->shift];
  Heap *h = tls_get();
  Block *b = block;
  if (LIKELY(atomic_load_explicit(&s->heap, memory_order_relaxed) == h)) {
    if (HEAP_CHECKS) check_free(b, p->block_size);
    b->next = p->free;
    p->free = b;
    if (UNLIKELY(--p->used == 0 || p->state != PAGE_QUEUED)) page_free_slow(h, s, p);
    return;
  }
  remote_free(s, p, b);
}

size_t ms_heap_usable(const void *block) {
  const Segment *s = segment_of(block);
  if (s->kind == HEAP_KIND_LARGE) return ms_heap_large_usable(block);
  return s->pages[((uintptr_t)block - (uintptr_t)s) >> s->shift].block_size;
}

void *ms_heap_realloc(void *block, size_t size) {
  if (block == NULL) return ms_heap_alloc(size);
  const size_t have = ms_heap_usable(block);
  const bool large = segment_of(block)->kind == HEAP_KIND_LARGE;
  if (large && size > HEAP_MAX_SMALL) return ms_heap_large_realloc(block, size);
  if (!large && size <= have && (size > have / 2 || have <= 128)) return block;
  void *moved;
  if (size > HEAP_MAX_SMALL) {
    bool zeroed;
    moved = ms_heap_large_alloc(size, true, &zeroed); /* a block that is resized is likely to be resized again */
  } else {
    moved = ms_heap_alloc(size);
  }
  if (moved == NULL) return NULL;
  memcpy(moved, block, size < have ? size : have);
  ms_heap_free(block);
  return moved;
}

/* The heap's locks held across fork: a thread that is not the forking one may hold one, and the child would wait on
 * it forever. The order is fixed, and unlocking in the child is the same store as in the parent. */
void ms_heap_lock_all(void) {
  lock(&pool_lock);
  lock(&abandoned_lock);
  lock(&segment_cache_lock);
  ms_heap_large_lock();
}

void ms_heap_unlock_all(void) {
  ms_heap_large_unlock();
  unlock(&segment_cache_lock);
  unlock(&abandoned_lock);
  unlock(&pool_lock);
}
