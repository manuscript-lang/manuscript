/* reactor.c: per-thread libuv reactor, completion ring, refused-fd watcher, epoll edge tracker, and OS wait hooks. */
#ifdef __linux__
#define _GNU_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include "runtime/io/reactor.h"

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

enum {
  EVENT_CAPACITY = 128, /* power of two */
  FIRST_TABLE_LENGTH = 64,
  NS_PER_MS = 1000000,
};

typedef struct MsIoRow {
  uv_poll_t handle; /* unused when `polled` */
  bool polled;      /* refused by libuv (e.g. FIFO on macOS): watched on auxiliary thread */
  bool writes;
  bool started;
  int fd;
  struct MsIoRow *next_free;
} MsIoRow;

MS_LIST_DEFINE(RowTable, row_table, MsIoRow *)

/* ---- completion ring ---- */

typedef struct {
  uint32_t head, tail;
  MsIoReady slots[EVENT_CAPACITY];
} IoRing;

static inline uint32_t ring_len(const IoRing *r) { return r->tail - r->head; }

static inline bool ring_push(IoRing *r, MsIoReady ready) {
  if (ring_len(r) >= EVENT_CAPACITY) {
    return false;
  }
  r->slots[r->tail++ & (EVENT_CAPACITY - 1)] = ready;
  return true;
}

static inline bool ring_pop(IoRing *r, MsIoReady *ready) {
  if (r->head == r->tail) {
    return false;
  }
  *ready = r->slots[r->head++ & (EVENT_CAPACITY - 1)];
  return true;
}

/* ---- edge-triggered epoll (Linux) ---- */

#ifdef __linux__
typedef struct {
  uint64_t cookie;
  uint32_t serial;
  uint8_t ready;
  uint8_t armed;
} EdgeRow;

MS_LIST_DEFINE(EdgeRowList, edge_row_list, EdgeRow)

typedef struct MsEdge {
  int epoll;
  uv_poll_t watch;
  IoRing *ring;
  EdgeRowList rows;
  uint32_t serial;
} MsEdge;

enum { EDGE_DRAIN_BATCH = 64 };

static size_t edge_drain(MsEdge *edge, IoRing *ring) {
  struct epoll_event events[EDGE_DRAIN_BATCH];
  size_t queued = 0;
  for (;;) {
    const uint32_t room = EVENT_CAPACITY - ring_len(ring);
    if (room == 0) {
      return queued;
    }
    const int batch = room > EDGE_DRAIN_BATCH ? EDGE_DRAIN_BATCH : (int)room;
    const int count = epoll_wait(edge->epoll, events, batch, 0);
    for (int i = 0; i < count; i++) {
      const int fd = (int)(uint32_t)events[i].data.u64;
      const uint32_t serial = (uint32_t)(events[i].data.u64 >> 32);
      if ((size_t)fd >= edge->rows.len || edge->rows.ptr[fd].serial != serial || edge->rows.ptr[fd].cookie == 0) {
        continue;
      }
      EdgeRow *row = &edge->rows.ptr[fd];
      uint32_t bits = ((events[i].events & EPOLLIN) != 0 ? MS_IO_BIT_READ : 0) |
                      ((events[i].events & EPOLLOUT) != 0 ? MS_IO_BIT_WRITE : 0) |
                      ((events[i].events & (EPOLLERR | EPOLLHUP | EPOLLRDHUP)) != 0
                           ? (MS_IO_BIT_READ | MS_IO_BIT_WRITE | MS_IO_BIT_HUP)
                           : 0);
      row->ready |= (uint8_t)bits;
      const uint32_t hit = row->armed & bits;
      if (hit != 0) {
        (void)ring_push(ring, (MsIoReady){.fd = (uintptr_t)fd, .bits = hit});
        queued++;
        row->armed &= (uint8_t)~bits;
      }
    }
    if (count < batch) {
      return queued;
    }
  }
}

static void on_edge_ready(uv_poll_t *handle, int status, int events) {
  (void)status;
  (void)events;
  MsEdge *edge = uv_handle_get_data((uv_handle_t *)handle);
  (void)edge_drain(edge, edge->ring);
}

static void on_edge_closed(uv_handle_t *handle) {
  MsEdge *edge = uv_handle_get_data(handle);
  (void)close(edge->epoll);
  edge_row_list_free(&edge->rows);
  ms_free(edge);
}

static MsEdge *edge_open(uv_loop_t *loop, IoRing *ring) {
  const int epoll = epoll_create1(EPOLL_CLOEXEC);
  if (epoll < 0) {
    return NULL;
  }
  MsEdge *edge = ms_alloc_zeroed(sizeof *edge);
  edge->epoll = epoll;
  edge->ring = ring;
  if (uv_poll_init(loop, &edge->watch, epoll) != 0) {
    (void)close(epoll);
    ms_free(edge);
    return NULL;
  }
  uv_handle_set_data((uv_handle_t *)&edge->watch, edge);
  if (uv_poll_start(&edge->watch, UV_READABLE, on_edge_ready) != 0) {
    uv_close((uv_handle_t *)&edge->watch, on_edge_closed);
    return NULL;
  }
  return edge;
}

static void edge_close(MsEdge *edge) {
  uv_poll_stop(&edge->watch);
  uv_close((uv_handle_t *)&edge->watch, on_edge_closed);
}

static EdgeRow *edge_row_at(MsEdge *edge, int fd) {
  if (fd < 0) {
    return NULL;
  }
  while ((size_t)fd >= edge->rows.len) {
    edge_row_list_push(&edge->rows, (EdgeRow){0});
  }
  return &edge->rows.ptr[fd];
}

static bool edge_register_fd(MsEdge *edge, int fd, const EdgeRow *row) {
  struct epoll_event event = {.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET,
                              .data.u64 = (uint64_t)row->serial << 32 | (uint32_t)fd};
  if (epoll_ctl(edge->epoll, EPOLL_CTL_ADD, fd, &event) == 0) {
    return true;
  }
  return errno == EEXIST && epoll_ctl(edge->epoll, EPOLL_CTL_MOD, fd, &event) == 0;
}
#else
typedef struct MsEdge MsEdge;
#endif

/* ---- refused-descriptor thread (e.g. macOS FIFOs) ---- */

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
  bool thread_started;
  int wake[2];
  MsIoReactor *reactor;
  RefusedEntryList watching;
  RefusedFdList reported;
  bool polling;
  uint64_t rounds;
  bool stop;
} MsIoRefused;

static size_t refused_find(const MsIoRefused *r, int fd) {
  for (size_t i = 0; i < r->watching.len; i++) {
    if (r->watching.ptr[i].fd == fd) {
      return i;
    }
  }
  return r->watching.len;
}

static void refused_drop(MsIoRefused *r, size_t index) {
  r->watching.ptr[index] = r->watching.ptr[--r->watching.len];
}

static void refused_run(void *argument) {
  MsIoRefused *r = argument;
  uv_mutex_lock(&r->lock);
  while (!r->stop) {
    const size_t count = r->watching.len + 1;
    MsSysFdWait *waits = ms_alloc(count * sizeof *waits);
    waits[0] = (MsSysFdWait){.fd = r->wake[0], .wants = MS_SYS_WAIT_READ};
    for (size_t i = 0; i < r->watching.len; i++) {
      const RefusedEntry *e = &r->watching.ptr[i];
      waits[i + 1] = (MsSysFdWait){.fd = e->fd, .wants = e->writes ? MS_SYS_WAIT_WRITE : MS_SYS_WAIT_READ};
    }
    r->polling = true;
    uv_mutex_unlock(&r->lock);
    const bool waited = ms_sys_fd_wait_any(waits, count);
    uv_mutex_lock(&r->lock);
    r->polling = false;
    r->rounds++;
    uv_cond_broadcast(&r->left_poll);
    if (!waited) {
      ms_free(waits);
      break;
    }
    if (waits[0].got != 0) {
      ms_sys_wake_drain(r->wake[0]);
    }
    bool any = false;
    for (size_t i = 1; i < count; i++) {
      const size_t at = waits[i].got != 0 ? refused_find(r, waits[i].fd) : r->watching.len;
      if (at == r->watching.len) {
        continue;
      }
      refused_fd_list_push(&r->reported, waits[i].fd);
      refused_drop(r, at);
      any = true;
    }
    ms_free(waits);
    if (any) {
      (void)uv_async_send(&r->async);
    }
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
    if (fd < 0) {
      return;
    }
    if (!on_refused_report(r->reactor, fd)) {
      (void)uv_async_send(&r->async);
      return;
    }
    uv_mutex_lock(&r->lock);
    for (size_t i = r->reported.len; i > 0; i--) {
      if (r->reported.ptr[i - 1] == fd) {
        r->reported.ptr[i - 1] = r->reported.ptr[--r->reported.len];
        break;
      }
    }
    uv_mutex_unlock(&r->lock);
  }
}

static void on_refused_closed(uv_handle_t *handle) {
  MsIoRefused *r = uv_handle_get_data(handle);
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
  if (!ms_sys_wake_open(wake)) {
    return NULL;
  }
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
  if (refused_find(r, fd) == r->watching.len) {
    refused_entry_list_push(&r->watching, (RefusedEntry){.fd = fd, .writes = writes});
  }
  uv_mutex_unlock(&r->lock);
  ms_sys_wake_send(r->wake[1]);
}

static void refused_remove(MsIoRefused *r, int fd) {
  uv_mutex_lock(&r->lock);
  const size_t at = refused_find(r, fd);
  if (at != r->watching.len) {
    refused_drop(r, at);
  }
  for (size_t i = 0; i < r->reported.len; i++) {
    if (r->reported.ptr[i] == fd) {
      r->reported.ptr[i] = r->reported.ptr[--r->reported.len];
      break;
    }
  }
  if (r->polling) {
    const uint64_t seen = r->rounds;
    ms_sys_wake_send(r->wake[1]);
    while (r->polling && r->rounds == seen) {
      uv_cond_wait(&r->left_poll, &r->lock);
    }
  }
  uv_mutex_unlock(&r->lock);
}

/* ---- reactor ---- */

struct MsIoReactor {
  uv_loop_t loop;
  uv_async_t wake_handle;
  MsIoRefused *refused;
  uv_timer_t timer;
  bool wake_open;
  bool timer_open;
  RowTable rows;
  MsIoRow *free_rows;
  IoRing ring;
  bool woken;
  MsEdge *edge;
  uint32_t edge_turns;
#ifdef _WIN32
  HANDLE hi_timer;
  HANDLE hi_timer_wait;
#endif
};

_Static_assert(sizeof(MsIoWatch) == sizeof(int), "MsIoWatch crosses the ABI as an int");

static _Thread_local MsIoReactor *thread_reactor;

MsIoReactor *ms_io_reactor_current(void) { return thread_reactor; }
void *ms_io_reactor_loop(MsIoReactor *reactor) { return &reactor->loop; }

static MsIoReactor *reactor_of(const uv_handle_t *handle) { return uv_loop_get_data(uv_handle_get_loop(handle)); }
static void on_wake(uv_async_t *handle) { reactor_of((const uv_handle_t *)handle)->woken = true; }
static void on_timer(uv_timer_t *handle) { (void)handle; }

static bool reactor_pending(const MsIoReactor *r) { return ring_len(&r->ring) > 0 || r->woken; }

#ifdef _WIN32
enum { SPIN_BELOW_NS = 1000000, NS_PER_TICK = 100 };

static VOID CALLBACK on_hi_timer(PVOID context, BOOLEAN timed_out) {
  (void)timed_out;
  (void)uv_async_send(context);
}

static bool platform_open(MsIoReactor *r) {
  enum { HIGH_RES = 0x2, ALL_ACCESS = 0x1F0003 };
  r->hi_timer = CreateWaitableTimerExW(NULL, NULL, HIGH_RES, ALL_ACCESS);
  if (r->hi_timer != NULL &&
      !RegisterWaitForSingleObject(&r->hi_timer_wait, r->hi_timer, on_hi_timer, &r->wake_handle, INFINITE,
                                   WT_EXECUTEDEFAULT)) {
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

static int platform_poll_init(uv_loop_t *loop, uv_poll_t *handle, int fd) {
  return uv_poll_init_socket(loop, handle, (uv_os_sock_t)fd);
}

static bool platform_wait(MsIoReactor *r, int64_t timeout_ns) {
  if (timeout_ns < SPIN_BELOW_NS) {
    const int64_t deadline = (int64_t)uv_hrtime() + timeout_ns;
    while (!reactor_pending(r) && (int64_t)uv_hrtime() < deadline) {
      (void)uv_run(&r->loop, UV_RUN_NOWAIT);
    }
    return true;
  }
  if (r->hi_timer == NULL) {
    return false;
  }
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
static int platform_poll_init(uv_loop_t *loop, uv_poll_t *handle, int fd) { return uv_poll_init(loop, handle, fd); }
static bool platform_wait(MsIoReactor *r, int64_t timeout_ns) {
  (void)reactor_pending;
  if (!ms_sys_fd_wait_readable(uv_backend_fd(&r->loop), timeout_ns)) {
    return false;
  }
  (void)uv_run(&r->loop, UV_RUN_NOWAIT);
  return true;
}
#endif

static void on_row_closed(uv_handle_t *handle) {
  MsIoRow *row = uv_handle_get_data(handle);
  MsIoReactor *reactor = reactor_of(handle);
  row->next_free = reactor->free_rows;
  reactor->free_rows = row;
}

static void row_stop(MsIoReactor *reactor, MsIoRow *row) {
  if (!row->started) {
    return;
  }
  if (row->polled) {
    refused_remove(reactor->refused, row->fd);
  } else {
    (void)uv_poll_stop(&row->handle);
  }
  row->started = false;
}

static void row_discard(MsIoReactor *reactor, MsIoRow *row) {
  row_stop(reactor, row);
  reactor->rows.ptr[row->fd] = NULL;
  if (row->polled) {
    row->next_free = reactor->free_rows;
    reactor->free_rows = row;
    return;
  }
  uv_close((uv_handle_t *)&row->handle, on_row_closed);
}

static uint32_t readiness_bits(int status, int events) {
  if (status < 0) {
    return MS_IO_BIT_READ | MS_IO_BIT_WRITE | MS_IO_BIT_HUP;
  }
  return ((events & (UV_READABLE | UV_DISCONNECT)) != 0 ? MS_IO_BIT_READ : 0) |
         ((events & UV_WRITABLE) != 0 ? MS_IO_BIT_WRITE : 0);
}

static MsIoRow *row_find(const MsIoReactor *reactor, int fd) {
  return (fd >= 0 && (size_t)fd < reactor->rows.len) ? reactor->rows.ptr[fd] : NULL;
}

static bool on_refused_report(MsIoReactor *reactor, int fd) {
  MsIoRow *row = row_find(reactor, fd);
  if (row == NULL || !row->polled || !row->started) {
    return true;
  }
  if (ring_len(&reactor->ring) >= EVENT_CAPACITY) {
    return false;
  }
  bool ready = true;
  if (ms_sys_fd_ready(fd, row->writes, &ready) && !ready) {
    refused_add(reactor->refused, fd, row->writes);
    return true;
  }
  row->started = false;
  (void)ring_push(&reactor->ring, (MsIoReady){.fd = (uintptr_t)fd, .bits = row->writes ? MS_IO_BIT_WRITE : MS_IO_BIT_READ});
  return true;
}

static void on_poll(uv_poll_t *handle, int status, int events) {
  MsIoRow *row = uv_handle_get_data((uv_handle_t *)handle);
  MsIoReactor *reactor = reactor_of((const uv_handle_t *)handle);
  if (ring_len(&reactor->ring) >= EVENT_CAPACITY) {
    return;
  }
  const uint32_t bits = readiness_bits(status, events);
  row_stop(reactor, row);
  (void)ring_push(&reactor->ring, (MsIoReady){.fd = (uintptr_t)row->fd, .bits = bits});
}

static void reactor_destroy(MsIoReactor *reactor) {
  platform_close(reactor);
#ifdef __linux__
  if (reactor->edge != NULL) {
    edge_close(reactor->edge);
  }
#endif
  for (size_t i = 0; i < reactor->rows.len; i++) {
    if (reactor->rows.ptr[i] != NULL) {
      row_discard(reactor, reactor->rows.ptr[i]);
    }
  }
  if (reactor->refused != NULL) {
    refused_close(reactor->refused);
  }
  if (reactor->wake_open) {
    uv_close((uv_handle_t *)&reactor->wake_handle, NULL);
  }
  if (reactor->timer_open) {
    uv_close((uv_handle_t *)&reactor->timer, NULL);
  }
  while (uv_loop_close(&reactor->loop) == UV_EBUSY) {
    (void)uv_run(&reactor->loop, UV_RUN_DEFAULT);
  }
  for (MsIoRow *row = reactor->free_rows; row != NULL;) {
    MsIoRow *next = row->next_free;
    ms_free(row);
    row = next;
  }
  row_table_free(&reactor->rows);
  ms_free(reactor);
}

bool ms_io_open(MsIoReactor **reactor_out) {
  MsIoReactor *reactor = ms_alloc_zeroed(sizeof *reactor);
  if (uv_loop_init(&reactor->loop) != 0) {
    ms_free(reactor);
    return false;
  }
  uv_loop_set_data(&reactor->loop, reactor);
  reactor->wake_open = uv_async_init(&reactor->loop, &reactor->wake_handle, on_wake) == 0;
  reactor->timer_open = uv_timer_init(&reactor->loop, &reactor->timer) == 0;
  if (!reactor->wake_open || !reactor->timer_open || !platform_open(reactor)) {
    reactor_destroy(reactor);
    return false;
  }
  thread_reactor = reactor;
  *reactor_out = reactor;
  return true;
}

void ms_io_close(void) {
  MsIoReactor *reactor = thread_reactor;
  if (reactor != NULL) {
    thread_reactor = NULL;
    reactor_destroy(reactor);
  }
}

void ms_io_wake(MsIoReactor *reactor) { (void)uv_async_send(&reactor->wake_handle); }

static void table_reserve(MsIoReactor *reactor, int fd) {
  const size_t index = (size_t)fd;
  size_t length = reactor->rows.len;
  if (index < length) {
    return;
  }
  length = length == 0 ? FIRST_TABLE_LENGTH : length;
  while (length <= index) {
    length *= 2;
  }
  const size_t added = length - reactor->rows.len;
  MsIoRow **fresh = row_table_extend(&reactor->rows, added);
  for (size_t slot = 0; slot < added; slot++) {
    fresh[slot] = NULL;
  }
}

static MsIoRow *row_take(MsIoReactor *reactor) {
  MsIoRow *row = reactor->free_rows;
  if (row != NULL) {
    reactor->free_rows = row->next_free;
    return row;
  }
  return ms_alloc(sizeof *row);
}

static MsIoWatch row_open(MsIoReactor *reactor, int fd, MsIoRow **row_out) {
  MsIoRow *row = row_take(reactor);
  *row = (MsIoRow){.fd = fd};
  bool was_nonblocking = true;
  const bool known = ms_sys_fd_get_nonblocking(fd, &was_nonblocking);
  const int error = platform_poll_init(&reactor->loop, &row->handle, fd);
  if (error != 0) {
    row->next_free = reactor->free_rows;
    reactor->free_rows = row;
    return error == UV_EBADF ? MS_IO_WATCH_FAILED : MS_IO_WATCH_ALWAYS;
  }
  if (known && !was_nonblocking) {
    (void)ms_sys_fd_set_nonblocking(fd, false);
  }
  uv_handle_set_data((uv_handle_t *)&row->handle, row);
  *row_out = row;
  return MS_IO_WATCH_ARMED;
}

static MsIoWatch watch_refused(MsIoReactor *reactor, int fd, uint32_t events) {
  if (uv_guess_handle(fd) != UV_NAMED_PIPE) {
    return MS_IO_WATCH_ALWAYS;
  }
  const bool writes = (events & MS_IO_BIT_WRITE) != 0 && (events & MS_IO_BIT_READ) == 0;
  bool ready = true;
  if (!ms_sys_fd_ready(fd, writes, &ready) || ready) {
    return MS_IO_WATCH_ALWAYS;
  }
  if (reactor->refused == NULL) {
    reactor->refused = refused_open(&reactor->loop, reactor);
    if (reactor->refused == NULL) {
      return MS_IO_WATCH_FAILED;
    }
  }
  MsIoRow *row = reactor->rows.ptr[fd];
  if (row == NULL) {
    row = row_take(reactor);
    *row = (MsIoRow){.fd = fd, .polled = true};
    reactor->rows.ptr[fd] = row;
  }
  row->writes = writes;
  refused_add(reactor->refused, fd, writes);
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
  MsIoReactor *reactor = thread_reactor;
  if (reactor == NULL || fd < 0) {
    return false;
  }
  if (reactor->edge == NULL) {
    reactor->edge = edge_open(&reactor->loop, &reactor->ring);
    if (reactor->edge == NULL) {
      return false;
    }
  }
  EdgeRow *row = edge_row_at(reactor->edge, fd);
  if (row == NULL) {
    return false;
  }
  if (row->cookie != cookie) {
    *row = (EdgeRow){.cookie = cookie, .serial = ++reactor->edge->serial};
    if (!edge_register_fd(reactor->edge, fd, row)) {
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
  MsIoReactor *reactor = thread_reactor;
  if (reactor == NULL || fd < 0) {
    return false;
  }
#ifdef __linux__
  if (reactor->edge == NULL || (size_t)fd >= reactor->edge->rows.len) {
    return true;
  }
  const EdgeRow *const row = &reactor->edge->rows.ptr[fd];
  return row->cookie != cookie || (row->ready & (bits | MS_IO_BIT_HUP)) != 0;
#else
  (void)cookie;
  (void)bits;
  return true;
#endif
}

void ms_io_edge_forget(int fd, uint64_t cookie) {
#ifdef __linux__
  MsIoReactor *reactor = thread_reactor;
  if (reactor != NULL && reactor->edge != NULL && fd >= 0 && (size_t)fd < reactor->edge->rows.len &&
      reactor->edge->rows.ptr[fd].cookie == cookie) {
    (void)epoll_ctl(reactor->edge->epoll, EPOLL_CTL_DEL, fd, NULL);
    reactor->edge->rows.ptr[fd] = (EdgeRow){0};
  }
#else
  (void)fd;
  (void)cookie;
#endif
}

static MsIoWatch watch_edge(MsIoReactor *reactor, int fd, uint32_t events) {
#ifdef __linux__
  const uint32_t bits = (events & (MS_IO_BIT_READ | MS_IO_BIT_WRITE)) != 0 ? (events & (MS_IO_BIT_READ | MS_IO_BIT_WRITE))
                                                                          : MS_IO_BIT_READ;
  EdgeRow *row = reactor->edge == NULL ? NULL : edge_row_at(reactor->edge, fd);
  if (row == NULL || row->cookie == 0) {
    return MS_IO_WATCH_FAILED;
  }
  const uint32_t held = (row->ready & MS_IO_BIT_HUP) != 0 ? bits : (row->ready & bits);
  if (held == 0) {
    row->armed |= (uint8_t)bits;
    return MS_IO_WATCH_ARMED;
  }
  return ring_push(&reactor->ring, (MsIoReady){.fd = (uintptr_t)fd, .bits = held}) ? MS_IO_WATCH_ARMED
                                                                                  : MS_IO_WATCH_FAILED;
#else
  (void)reactor;
  (void)fd;
  (void)events;
  return MS_IO_WATCH_FAILED;
#endif
}

MsIoWatch ms_io_watch(int fd, uint32_t events) {
  MsIoReactor *reactor = thread_reactor;
  if (reactor == NULL || fd < 0) {
    return MS_IO_WATCH_FAILED;
  }
  if ((events & MS_IO_BIT_EDGE) != 0) {
    return watch_edge(reactor, fd, events);
  }
  table_reserve(reactor, fd);
  MsIoRow *row = reactor->rows.ptr[fd];
  if (row != NULL && row->polled) {
    return watch_refused(reactor, fd, events);
  }
  if (row == NULL) {
    const MsIoWatch opened = row_open(reactor, fd, &row);
    if (opened == MS_IO_WATCH_ALWAYS) {
      return watch_refused(reactor, fd, events);
    }
    if (opened != MS_IO_WATCH_ARMED) {
      return opened;
    }
    reactor->rows.ptr[fd] = row;
  }
  const bool writes = (events & MS_IO_BIT_WRITE) != 0;
  const int interest = ((events & MS_IO_BIT_READ) != 0 || !writes ? UV_READABLE | UV_DISCONNECT : 0) |
                       (writes ? UV_WRITABLE : 0);
  if (uv_poll_start(&row->handle, interest, on_poll) != 0) {
    row_discard(reactor, row);
    return MS_IO_WATCH_FAILED;
  }
  row->started = true;
  return MS_IO_WATCH_ARMED;
}

void ms_io_unwatch(int fd) {
  MsIoReactor *reactor = thread_reactor;
#ifdef __linux__
  if (reactor != NULL && reactor->edge != NULL && fd >= 0 && (size_t)fd < reactor->edge->rows.len) {
    reactor->edge->rows.ptr[fd].armed = 0;
  }
#endif
  MsIoRow *row = reactor == NULL ? NULL : row_find(reactor, fd);
  if (row != NULL) {
    row_discard(reactor, row);
  }
}

static size_t drain_events(MsIoReactor *reactor, MsIoReady *out, size_t capacity) {
  size_t count = 0;
  MsIoReady ready;
  while (count < capacity && ring_pop(&reactor->ring, &ready)) {
    if (count > 0 && out[count - 1].fd == ready.fd) {
      out[count - 1].bits |= ready.bits;
      continue;
    }
    out[count++] = ready;
  }
  return count;
}

bool ms_io_wait(int64_t timeout_ns, MsIoReady *out, size_t capacity, size_t *count) {
  MsIoReactor *reactor = thread_reactor;
  if (reactor == NULL) {
    return false;
  }
  reactor->woken = false;
#ifdef __linux__
  if (reactor->edge != NULL && edge_drain(reactor->edge, &reactor->ring) > 0 && (++reactor->edge_turns & 7) != 0) {
    *count = drain_events(reactor, out, capacity);
    return true;
  }
#endif
  if (timeout_ns == 0 || ring_len(&reactor->ring) > 0) {
    (void)uv_run(&reactor->loop, UV_RUN_NOWAIT);
  } else if (timeout_ns > 0) {
    (void)uv_run(&reactor->loop, UV_RUN_NOWAIT);
    if (!reactor_pending(reactor) && !platform_wait(reactor, timeout_ns)) {
      const int64_t millis = (timeout_ns + NS_PER_MS - 1) / NS_PER_MS;
      (void)uv_timer_start(&reactor->timer, on_timer, (uint64_t)millis, 0);
      (void)uv_run(&reactor->loop, UV_RUN_ONCE);
      (void)uv_timer_stop(&reactor->timer);
    }
  } else {
    (void)uv_run(&reactor->loop, UV_RUN_ONCE);
  }
  *count = drain_events(reactor, out, capacity);
  return true;
}
