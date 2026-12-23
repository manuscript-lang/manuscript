/* reactor.c: per-thread libuv reactor, completion ring, refused-fd watcher, epoll edge tracker, and OS wait hooks. */
#ifdef __linux__
#define _GNU_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include "runtime/io/io.h"
#include <errno.h>
#include <uv.h>
#ifdef __linux__
#include <sys/epoll.h>
#include <unistd.h>
#endif
#ifdef _WIN32
#include <windows.h>
#endif
#include "base/alloc.h"
#include "base/list.h"
#include "runtime/sys/sys.h"

enum { EVENT_CAPACITY = 128, FIRST_TABLE_LENGTH = 64, NS_PER_MS = 1000000 };
typedef struct MsIoRow {
  uv_poll_t handle;
  bool polled, writes, started;
  int fd;
  struct MsIoRow *next_free;
} MsIoRow;
MS_LIST_DEFINE(RowTable, row_table, MsIoRow *)
typedef struct {
  uint32_t head, tail;
  MsIoReady slots[EVENT_CAPACITY];
} IoRing;
static inline uint32_t ring_len(const IoRing *r) { return r->tail - r->head; }
static inline bool ring_push(IoRing *r, MsIoReady ready) {
  if (ring_len(r) >= EVENT_CAPACITY) return false;
  r->slots[r->tail++ & (EVENT_CAPACITY - 1)] = ready;
  return true;
}
static inline bool ring_pop(IoRing *r, MsIoReady *ready) {
  if (r->head == r->tail) return false;
  *ready = r->slots[r->head++ & (EVENT_CAPACITY - 1)];
  return true;
}

#ifdef __linux__
typedef struct {
  uint64_t cookie;
  uint32_t serial;
  uint8_t ready, armed;
} EdgeRow;
MS_LIST_DEFINE(EdgeRowList, edge_row_list, EdgeRow)
typedef struct MsEdge {
  int epoll;
  uv_poll_t watch;
  IoRing *ring;
  EdgeRowList rows;
  uint32_t serial;
  bool overflow;
} MsEdge;
enum { EDGE_DRAIN_BATCH = 64 };

static size_t edge_drain(MsEdge *edge, IoRing *ring) {
  struct epoll_event evs[EDGE_DRAIN_BATCH];
  size_t queued = 0;
  if (edge->overflow) {
    bool complete = true;
    for (size_t fd = 0; fd < edge->rows.len; fd++) {
      EdgeRow *row = &edge->rows.ptr[fd];
      if (row->cookie == 0 || row->armed == 0) continue;
      const uint32_t hit = (row->ready & MS_IO_BIT_HUP) != 0 ? row->armed : (row->armed & row->ready);
      if (hit == 0) continue;
      if (!ring_push(ring, (MsIoReady){.fd = (uintptr_t)fd, .bits = hit})) {
        complete = false;
        break;
      }
      queued++;
      row->armed &= (uint8_t)~hit;
    }
    if (complete) edge->overflow = false;
  }
  for (;;) {
    const uint32_t room = EVENT_CAPACITY - ring_len(ring);
    if (room == 0) return queued;
    const int batch = room > EDGE_DRAIN_BATCH ? EDGE_DRAIN_BATCH : (int)room;
    const int n = epoll_wait(edge->epoll, evs, batch, 0);
    for (int i = 0; i < n; i++) {
      const int fd = (int)(uint32_t)evs[i].data.u64;
      const uint32_t serial = (uint32_t)(evs[i].data.u64 >> 32);
      if ((size_t)fd >= edge->rows.len || edge->rows.ptr[fd].serial != serial || edge->rows.ptr[fd].cookie == 0)
        continue;
      EdgeRow *row = &edge->rows.ptr[fd];
      const uint32_t bits = ((evs[i].events & EPOLLIN) != 0 ? MS_IO_BIT_READ : 0) |
                            ((evs[i].events & EPOLLOUT) != 0 ? MS_IO_BIT_WRITE : 0) |
                            ((evs[i].events & (EPOLLERR | EPOLLHUP | EPOLLRDHUP)) != 0
                                 ? (MS_IO_BIT_READ | MS_IO_BIT_WRITE | MS_IO_BIT_HUP)
                                 : 0);
      row->ready |= (uint8_t)bits;
      const uint32_t hit = (row->ready & MS_IO_BIT_HUP) != 0 ? row->armed : (row->armed & bits);
      if (hit != 0) {
        if (ring_push(ring, (MsIoReady){.fd = (uintptr_t)fd, .bits = hit})) {
          queued++;
          row->armed &= (uint8_t)~hit;
        } else {
          edge->overflow = true;
        }
      }
    }
    if (n < batch) return queued;
  }
}
static void on_edge_ready(uv_poll_t *h, int st, int ev) {
  (void)st;
  (void)ev;
  MsEdge *e = uv_handle_get_data((uv_handle_t *)h);
  (void)edge_drain(e, e->ring);
}
static void on_edge_closed(uv_handle_t *h) {
  MsEdge *e = uv_handle_get_data(h);
  (void)close(e->epoll);
  edge_row_list_free(&e->rows);
  ms_free(e);
}
static MsEdge *edge_open(uv_loop_t *loop, IoRing *ring) {
  const int ep = epoll_create1(EPOLL_CLOEXEC);
  if (ep < 0) return NULL;
  MsEdge *e = ms_alloc_zeroed(sizeof *e);
  e->epoll = ep;
  e->ring = ring;
  if (uv_poll_init(loop, &e->watch, ep) != 0) {
    (void)close(ep);
    ms_free(e);
    return NULL;
  }
  uv_handle_set_data((uv_handle_t *)&e->watch, e);
  if (uv_poll_start(&e->watch, UV_READABLE, on_edge_ready) != 0) {
    uv_close((uv_handle_t *)&e->watch, on_edge_closed);
    return NULL;
  }
  return e;
}
static EdgeRow *edge_row_at(MsEdge *e, int fd) {
  if (fd < 0) return NULL;
  while ((size_t)fd >= e->rows.len) edge_row_list_push(&e->rows, (EdgeRow){0});
  return &e->rows.ptr[fd];
}
#else
typedef struct MsEdge MsEdge;
#endif

typedef struct {
  int fd;
  bool writes;
} RefusedEntry;
MS_LIST_DEFINE(RefusedEntryList, refused_entry_list, RefusedEntry)
MS_LIST_DEFINE(RefusedFdList, refused_fd_list, int)
typedef struct MsIoRefused {
  uv_async_t async;
  uv_mutex_t lock;
  uv_cond_t left_poll;
  uv_thread_t thread;
  bool thread_started, polling, stop;
  int wake[2];
  MsIoReactor *reactor;
  RefusedEntryList watching;
  RefusedFdList reported;
  uint64_t rounds;
} MsIoRefused;

static size_t refused_find(const MsIoRefused *r, int fd) {
  for (size_t i = 0; i < r->watching.len; i++)
    if (r->watching.ptr[i].fd == fd) return i;
  return r->watching.len;
}
static void refused_drop(MsIoRefused *r, size_t idx) { r->watching.ptr[idx] = r->watching.ptr[--r->watching.len]; }

static void refused_run(void *arg) {
  MsIoRefused *r = arg;
  uv_mutex_lock(&r->lock);
  while (!r->stop) {
    const size_t n = r->watching.len + 1;
    MsSysFdWait *w = ms_alloc(n * sizeof *w);
    w[0] = (MsSysFdWait){.fd = r->wake[0], .wants = MS_SYS_WAIT_READ};
    for (size_t i = 0; i < r->watching.len; i++)
      w[i + 1] = (MsSysFdWait){.fd = r->watching.ptr[i].fd,
                               .wants = r->watching.ptr[i].writes ? MS_SYS_WAIT_WRITE : MS_SYS_WAIT_READ};
    r->polling = true;
    uv_mutex_unlock(&r->lock);
    const bool waited = ms_sys_fd_wait_any(w, n);
    uv_mutex_lock(&r->lock);
    r->polling = false;
    r->rounds++;
    uv_cond_broadcast(&r->left_poll);
    if (!waited) {
      ms_free(w);
      break;
    }
    if (w[0].got != 0) ms_sys_wake_drain(r->wake[0]);
    bool any = false;
    for (size_t i = 1; i < n; i++) {
      const size_t at = w[i].got != 0 ? refused_find(r, w[i].fd) : r->watching.len;
      if (at != r->watching.len) {
        refused_fd_list_push(&r->reported, w[i].fd);
        refused_drop(r, at);
        any = true;
      }
    }
    ms_free(w);
    if (any) (void)uv_async_send(&r->async);
  }
  uv_mutex_unlock(&r->lock);
}

static bool on_refused_report(MsIoReactor *reactor, int fd);
static void on_refused_async(uv_async_t *handle) {
  MsIoRefused *r = uv_handle_get_data((uv_handle_t *)handle);
  for (;;) {
    uv_mutex_lock(&r->lock);
    const int fd = r->reported.len > 0 ? r->reported.ptr[r->reported.len - 1] : -1;
    uv_mutex_unlock(&r->lock);
    if (fd < 0) return;
    if (!on_refused_report(r->reactor, fd)) {
      (void)uv_async_send(&r->async);
      return;
    }
    uv_mutex_lock(&r->lock);
    for (size_t i = r->reported.len; i > 0; i--)
      if (r->reported.ptr[i - 1] == fd) {
        r->reported.ptr[i - 1] = r->reported.ptr[--r->reported.len];
        break;
      }
    uv_mutex_unlock(&r->lock);
  }
}
static void on_refused_closed(uv_handle_t *h) {
  MsIoRefused *r = uv_handle_get_data(h);
  refused_entry_list_free(&r->watching);
  refused_fd_list_free(&r->reported);
  uv_cond_destroy(&r->left_poll);
  uv_mutex_destroy(&r->lock);
  ms_free(r);
}
static void refused_close(MsIoRefused *r) {
  if (r->thread_started) {
    uv_mutex_lock(&r->lock);
    r->stop = true;
    uv_mutex_unlock(&r->lock);
    ms_sys_wake_send(r->wake[1]);
    (void)uv_thread_join(&r->thread);
  }
  ms_sys_wake_close(r->wake);
  uv_close((uv_handle_t *)&r->async, on_refused_closed);
}
static MsIoRefused *refused_open(uv_loop_t *loop, MsIoReactor *reactor) {
  int wake[2] = {-1, -1};
  if (!ms_sys_wake_open(wake)) return NULL;
  MsIoRefused *r = ms_alloc_zeroed(sizeof *r);
  r->reactor = reactor;
  r->wake[0] = wake[0];
  r->wake[1] = wake[1];
  if (uv_mutex_init(&r->lock) != 0 || uv_cond_init(&r->left_poll) != 0 ||
      uv_async_init(loop, &r->async, on_refused_async) != 0) {
    ms_sys_wake_close(r->wake);
    ms_free(r);
    return NULL;
  }
  uv_handle_set_data((uv_handle_t *)&r->async, r);
  r->thread_started = uv_thread_create(&r->thread, refused_run, r) == 0;
  if (!r->thread_started) {
    refused_close(r);
    return NULL;
  }
  return r;
}
static void refused_add(MsIoRefused *r, int fd, bool writes) {
  uv_mutex_lock(&r->lock);
  if (refused_find(r, fd) == r->watching.len)
    refused_entry_list_push(&r->watching, (RefusedEntry){.fd = fd, .writes = writes});
  uv_mutex_unlock(&r->lock);
  ms_sys_wake_send(r->wake[1]);
}
static void refused_remove(MsIoRefused *r, int fd) {
  uv_mutex_lock(&r->lock);
  const size_t at = refused_find(r, fd);
  if (at != r->watching.len) refused_drop(r, at);
  for (size_t i = 0; i < r->reported.len; i++)
    if (r->reported.ptr[i] == fd) {
      r->reported.ptr[i] = r->reported.ptr[--r->reported.len];
      break;
    }
  if (r->polling) {
    const uint64_t seen = r->rounds;
    ms_sys_wake_send(r->wake[1]);
    while (r->polling && r->rounds == seen) uv_cond_wait(&r->left_poll, &r->lock);
  }
  uv_mutex_unlock(&r->lock);
}

struct MsIoReactor {
  uv_loop_t loop;
  uv_async_t wake_handle;
  MsIoRefused *refused;
  uv_timer_t timer;
  bool wake_open, timer_open, woken;
  RowTable rows;
  MsIoRow *free_rows;
  IoRing ring;
  MsEdge *edge;
  uint32_t edge_turns;
#ifdef _WIN32
  HANDLE hi_timer, hi_timer_wait;
#endif
};
_Static_assert(sizeof(MsIoWatch) == sizeof(int), "MsIoWatch crosses the ABI as an int");
static _Thread_local MsIoReactor *thread_reactor;
MsIoReactor *ms_io_reactor_current(void) { return thread_reactor; }
void *ms_io_reactor_loop(MsIoReactor *reactor) { return &reactor->loop; }
static MsIoReactor *reactor_of(const uv_handle_t *h) { return uv_loop_get_data(uv_handle_get_loop(h)); }
static void on_wake(uv_async_t *h) { reactor_of((const uv_handle_t *)h)->woken = true; }
static void on_timer(uv_timer_t *h) { (void)h; }
static bool reactor_pending(const MsIoReactor *r) {
#ifdef __linux__
  if (r->edge != NULL && r->edge->overflow) return true;
#endif
  return ring_len(&r->ring) > 0 || r->woken;
}

#ifdef _WIN32
enum { SPIN_BELOW_NS = 1000000, NS_PER_TICK = 100 };
static VOID CALLBACK on_hi_timer(PVOID ctx, BOOLEAN timed_out) {
  (void)timed_out;
  (void)uv_async_send(ctx);
}
static bool platform_open(MsIoReactor *r) {
  enum { HIGH_RES = 0x2, ALL_ACCESS = 0x1F0003 };
  r->hi_timer = CreateWaitableTimerExW(NULL, NULL, HIGH_RES, ALL_ACCESS);
  if (r->hi_timer != NULL && !RegisterWaitForSingleObject(&r->hi_timer_wait, r->hi_timer, on_hi_timer, &r->wake_handle,
                                                          INFINITE, WT_EXECUTEDEFAULT)) {
    (void)CloseHandle(r->hi_timer);
    r->hi_timer = NULL;
  }
  return true;
}
static void platform_close(MsIoReactor *r) {
  if (r->hi_timer != NULL) {
    (void)UnregisterWaitEx(r->hi_timer_wait, INVALID_HANDLE_VALUE);
    (void)CloseHandle(r->hi_timer);
    r->hi_timer = NULL;
  }
}
static int platform_poll_init(uv_loop_t *l, uv_poll_t *h, int fd) {
  return uv_poll_init_socket(l, h, (uv_os_sock_t)fd);
}
static bool platform_wait(MsIoReactor *r, int64_t timeout_ns) {
  if (timeout_ns < SPIN_BELOW_NS) {
    const int64_t dl = (int64_t)uv_hrtime() + timeout_ns;
    while (!reactor_pending(r) && (int64_t)uv_hrtime() < dl) (void)uv_run(&r->loop, UV_RUN_NOWAIT);
    return true;
  }
  if (r->hi_timer == NULL) return false;
  const int64_t ticks = timeout_ns / NS_PER_TICK;
  LARGE_INTEGER due = {.QuadPart = -(ticks > 0 ? ticks : 1)};
  (void)SetWaitableTimer(r->hi_timer, &due, 0, NULL, NULL, FALSE);
  (void)uv_run(&r->loop, UV_RUN_ONCE);
  (void)CancelWaitableTimer(r->hi_timer);
  return true;
}
#else
static bool platform_open(MsIoReactor *r) {
  (void)r;
  return true;
}
static void platform_close(MsIoReactor *r) { (void)r; }
static int platform_poll_init(uv_loop_t *l, uv_poll_t *h, int fd) { return uv_poll_init(l, h, fd); }
static bool platform_wait(MsIoReactor *r, int64_t timeout_ns) {
  (void)reactor_pending;
  if (!ms_sys_fd_wait_readable(uv_backend_fd(&r->loop), timeout_ns)) return false;
  (void)uv_run(&r->loop, UV_RUN_NOWAIT);
  return true;
}
#endif

static void on_row_closed(uv_handle_t *h) {
  MsIoRow *row = uv_handle_get_data(h);
  MsIoReactor *r = reactor_of(h);
  row->next_free = r->free_rows;
  r->free_rows = row;
}
static void row_stop(MsIoReactor *r, MsIoRow *row) {
  if (!row->started) return;
  if (row->polled)
    refused_remove(r->refused, row->fd);
  else
    (void)uv_poll_stop(&row->handle);
  row->started = false;
}
static void row_discard(MsIoReactor *r, MsIoRow *row) {
  row_stop(r, row);
  r->rows.ptr[row->fd] = NULL;
  if (row->polled) {
    row->next_free = r->free_rows;
    r->free_rows = row;
    return;
  }
  uv_close((uv_handle_t *)&row->handle, on_row_closed);
}
static MsIoRow *row_find(const MsIoReactor *r, int fd) {
  return (fd >= 0 && (size_t)fd < r->rows.len) ? r->rows.ptr[fd] : NULL;
}

static bool on_refused_report(MsIoReactor *r, int fd) {
  MsIoRow *row = row_find(r, fd);
  if (row == NULL || !row->polled || !row->started) return true;
  if (ring_len(&r->ring) >= EVENT_CAPACITY) return false;
  bool ready = true;
  if (ms_sys_fd_ready(fd, row->writes, &ready) && !ready) {
    refused_add(r->refused, fd, row->writes);
    return true;
  }
  row->started = false;
  (void)ring_push(&r->ring, (MsIoReady){.fd = (uintptr_t)fd, .bits = row->writes ? MS_IO_BIT_WRITE : MS_IO_BIT_READ});
  return true;
}
static void on_poll(uv_poll_t *h, int st, int ev) {
  MsIoRow *row = uv_handle_get_data((uv_handle_t *)h);
  MsIoReactor *r = reactor_of((const uv_handle_t *)h);
  if (ring_len(&r->ring) >= EVENT_CAPACITY) return;
  const uint32_t bits = st < 0 ? (MS_IO_BIT_READ | MS_IO_BIT_WRITE | MS_IO_BIT_HUP)
                               : (((ev & (UV_READABLE | UV_DISCONNECT)) != 0 ? MS_IO_BIT_READ : 0) |
                                  ((ev & UV_WRITABLE) != 0 ? MS_IO_BIT_WRITE : 0));
  row_stop(r, row);
  (void)ring_push(&r->ring, (MsIoReady){.fd = (uintptr_t)row->fd, .bits = bits});
}

static void reactor_destroy(MsIoReactor *r) {
  platform_close(r);
#ifdef __linux__
  if (r->edge != NULL) {
    uv_poll_stop(&r->edge->watch);
    uv_close((uv_handle_t *)&r->edge->watch, on_edge_closed);
  }
#endif
  for (size_t i = 0; i < r->rows.len; i++)
    if (r->rows.ptr[i] != NULL) row_discard(r, r->rows.ptr[i]);
  if (r->refused != NULL) refused_close(r->refused);
  if (r->wake_open) uv_close((uv_handle_t *)&r->wake_handle, NULL);
  if (r->timer_open) uv_close((uv_handle_t *)&r->timer, NULL);
  while (uv_loop_close(&r->loop) == UV_EBUSY) (void)uv_run(&r->loop, UV_RUN_DEFAULT);
  for (MsIoRow *row = r->free_rows, *next; row != NULL; row = next) {
    next = row->next_free;
    ms_free(row);
  }
  row_table_free(&r->rows);
  ms_free(r);
}

bool ms_io_open(MsIoReactor **out) {
  MsIoReactor *r = ms_alloc_zeroed(sizeof *r);
  if (uv_loop_init(&r->loop) != 0) {
    ms_free(r);
    return false;
  }
  uv_loop_set_data(&r->loop, r);
  r->wake_open = uv_async_init(&r->loop, &r->wake_handle, on_wake) == 0;
  r->timer_open = uv_timer_init(&r->loop, &r->timer) == 0;
  if (!r->wake_open || !r->timer_open || !platform_open(r)) {
    reactor_destroy(r);
    return false;
  }
  thread_reactor = r;
  *out = r;
  return true;
}
void ms_io_close(void) {
  MsIoReactor *r = thread_reactor;
  if (r != NULL) {
    thread_reactor = NULL;
    reactor_destroy(r);
  }
}
void ms_io_wake(MsIoReactor *r) { (void)uv_async_send(&r->wake_handle); }

static MsIoRow *row_take(MsIoReactor *r) {
  MsIoRow *row = r->free_rows;
  if (row != NULL) {
    r->free_rows = row->next_free;
    return row;
  }
  return ms_alloc(sizeof *row);
}

static MsIoWatch watch_refused(MsIoReactor *r, int fd, uint32_t events) {
  if (uv_guess_handle(fd) != UV_NAMED_PIPE) return MS_IO_WATCH_ALWAYS;
  const bool writes = (events & MS_IO_BIT_WRITE) != 0 && (events & MS_IO_BIT_READ) == 0;
  bool ready = true;
  if (!ms_sys_fd_ready(fd, writes, &ready) || ready) return MS_IO_WATCH_ALWAYS;
  if (r->refused == NULL && (r->refused = refused_open(&r->loop, r)) == NULL) return MS_IO_WATCH_FAILED;
  MsIoRow *row = r->rows.ptr[fd];
  if (row == NULL) {
    row = row_take(r);
    *row = (MsIoRow){.fd = fd, .polled = true};
    r->rows.ptr[fd] = row;
  }
  row->writes = writes;
  refused_add(r->refused, fd, writes);
  row->started = true;
  return MS_IO_WATCH_ARMED;
}

bool ms_io_edge_supported(void) {
#ifdef __linux__
  return thread_reactor != NULL;
#else
  return false;
#endif
}
bool ms_io_edge_reset(int fd, uint64_t cookie, uint32_t bits) {
#ifdef __linux__
  MsIoReactor *r = thread_reactor;
  if (r == NULL || fd < 0) return false;
  if (r->edge == NULL && (r->edge = edge_open(&r->loop, &r->ring)) == NULL) return false;
  EdgeRow *row = edge_row_at(r->edge, fd);
  if (row == NULL) return false;
  if (row->cookie != cookie) {
    *row = (EdgeRow){.cookie = cookie, .serial = ++r->edge->serial};
    struct epoll_event ev = {.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET,
                             .data.u64 = (uint64_t)row->serial << 32 | (uint32_t)fd};
    if (epoll_ctl(r->edge->epoll, EPOLL_CTL_ADD, fd, &ev) != 0 &&
        (errno != EEXIST || epoll_ctl(r->edge->epoll, EPOLL_CTL_MOD, fd, &ev) != 0)) {
      row->cookie = 0;
      return false;
    }
    return true;
  }
  row->ready &= (uint8_t)~bits;
  return true;
#else
  (void)fd;
  (void)cookie;
  (void)bits;
  return false;
#endif
}
bool ms_io_edge_ready(int fd, uint64_t cookie, uint32_t bits) {
  MsIoReactor *r = thread_reactor;
  if (r == NULL || fd < 0) return false;
#ifdef __linux__
  if (r->edge == NULL || (size_t)fd >= r->edge->rows.len) return true;
  const EdgeRow *const row = &r->edge->rows.ptr[fd];
  return row->cookie != cookie || (row->ready & (bits | MS_IO_BIT_HUP)) != 0;
#else
  (void)cookie;
  (void)bits;
  return true;
#endif
}
void ms_io_edge_forget(int fd, uint64_t cookie) {
#ifdef __linux__
  MsIoReactor *r = thread_reactor;
  if (r != NULL && r->edge != NULL && fd >= 0 && (size_t)fd < r->edge->rows.len &&
      r->edge->rows.ptr[fd].cookie == cookie) {
    (void)epoll_ctl(r->edge->epoll, EPOLL_CTL_DEL, fd, NULL);
    r->edge->rows.ptr[fd] = (EdgeRow){0};
  }
#else
  (void)fd;
  (void)cookie;
#endif
}

MsIoWatch ms_io_watch(int fd, uint32_t events) {
  MsIoReactor *r = thread_reactor;
  if (r == NULL || fd < 0) return MS_IO_WATCH_FAILED;
  if ((events & MS_IO_BIT_EDGE) != 0) {
#ifdef __linux__
    const uint32_t bits = (events & (MS_IO_BIT_READ | MS_IO_BIT_WRITE)) != 0
                              ? (events & (MS_IO_BIT_READ | MS_IO_BIT_WRITE))
                              : MS_IO_BIT_READ;
    EdgeRow *row = r->edge == NULL ? NULL : edge_row_at(r->edge, fd);
    if (row == NULL || row->cookie == 0) return MS_IO_WATCH_FAILED;
    const uint32_t held = (row->ready & MS_IO_BIT_HUP) != 0 ? bits : (row->ready & bits);
    if (held == 0) {
      row->armed |= (uint8_t)bits;
      return MS_IO_WATCH_ARMED;
    }
    if (!ring_push(&r->ring, (MsIoReady){.fd = (uintptr_t)fd, .bits = held})) {
      row->armed |= (uint8_t)bits;
      r->edge->overflow = true;
    }
    return MS_IO_WATCH_ARMED;
#else
    return MS_IO_WATCH_FAILED;
#endif
  }
  if ((size_t)fd >= r->rows.len) {
    size_t len = r->rows.len == 0 ? FIRST_TABLE_LENGTH : r->rows.len;
    while (len <= (size_t)fd) len *= 2;
    const size_t added = len - r->rows.len;
    MsIoRow **fresh = row_table_extend(&r->rows, added);
    for (size_t i = 0; i < added; i++) fresh[i] = NULL;
  }
  MsIoRow *row = r->rows.ptr[fd];
  if (row != NULL && row->polled) return watch_refused(r, fd, events);
  if (row == NULL) {
    row = row_take(r);
    *row = (MsIoRow){.fd = fd};
    bool was_nb = true;
    const bool known = ms_sys_fd_get_nonblocking(fd, &was_nb);
    const int err = platform_poll_init(&r->loop, &row->handle, fd);
    if (err != 0) {
      row->next_free = r->free_rows;
      r->free_rows = row;
      return err == UV_EBADF ? MS_IO_WATCH_FAILED : watch_refused(r, fd, events);
    }
    if (known && !was_nb) (void)ms_sys_fd_set_nonblocking(fd, false);
    uv_handle_set_data((uv_handle_t *)&row->handle, row);
    r->rows.ptr[fd] = row;
  }
  const bool writes = (events & MS_IO_BIT_WRITE) != 0;
  const int interest =
      ((events & MS_IO_BIT_READ) != 0 || !writes ? UV_READABLE | UV_DISCONNECT : 0) | (writes ? UV_WRITABLE : 0);
  if (uv_poll_start(&row->handle, interest, on_poll) != 0) {
    row_discard(r, row);
    return MS_IO_WATCH_FAILED;
  }
  row->started = true;
  return MS_IO_WATCH_ARMED;
}

void ms_io_unwatch(int fd) {
  MsIoReactor *r = thread_reactor;
#ifdef __linux__
  if (r != NULL && r->edge != NULL && fd >= 0 && (size_t)fd < r->edge->rows.len) r->edge->rows.ptr[fd].armed = 0;
#endif
  MsIoRow *row = r == NULL ? NULL : row_find(r, fd);
  if (row != NULL) row_discard(r, row);
}

static size_t drain_events(MsIoReactor *r, MsIoReady *out, size_t cap) {
  size_t n = 0;
  MsIoReady ready;
  while (n < cap && ring_pop(&r->ring, &ready))
    if (n > 0 && out[n - 1].fd == ready.fd)
      out[n - 1].bits |= ready.bits;
    else
      out[n++] = ready;
  return n;
}

bool ms_io_wait(int64_t timeout_ns, MsIoReady *out, size_t cap, size_t *count) {
  MsIoReactor *r = thread_reactor;
  if (r == NULL) return false;
  r->woken = false;
#ifdef __linux__
  if (r->edge != NULL && edge_drain(r->edge, &r->ring) > 0 && (++r->edge_turns & 7) != 0) {
    *count = drain_events(r, out, cap);
    return true;
  }
#endif
  if (timeout_ns == 0 || ring_len(&r->ring) > 0)
    (void)uv_run(&r->loop, UV_RUN_NOWAIT);
  else if (timeout_ns > 0) {
    (void)uv_run(&r->loop, UV_RUN_NOWAIT);
    if (!reactor_pending(r) && !platform_wait(r, timeout_ns)) {
      const uint64_t ms = (uint64_t)timeout_ns / NS_PER_MS + ((uint64_t)timeout_ns % NS_PER_MS != 0 ? 1u : 0u);
      (void)uv_timer_start(&r->timer, on_timer, ms, 0);
      (void)uv_run(&r->loop, UV_RUN_ONCE);
      (void)uv_timer_stop(&r->timer);
    }
  } else
    (void)uv_run(&r->loop, UV_RUN_ONCE);
  *count = drain_events(r, out, cap);
  return true;
}
