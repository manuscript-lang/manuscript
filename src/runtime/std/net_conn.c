/* runtime/std/net_conn.c: sockets: the core, close, waits, connect, read, write, accept, bind, and datagrams.
 * Every operation runs on the calling task: it tries the call and, when the socket would block, parks on that
 * task's own reactor, so no operation hops to another thread (net_listen.c: the Network handle and DNS). */
#ifdef __linux__
#define _GNU_SOURCE
#elif !defined(__APPLE__)
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#else
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif
#include "runtime/std/c_text.h"
#include "base/cstr.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "runtime/core/isolate.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/io/io.h"
#include "runtime/std/net_rt.h"

typedef struct MsDatagramWire {
  MsBytes data;
  MsString sender;
} MsDatagramWire;

enum { READ_DEFAULT = 64 * 1024, BACKLOG = 511 };
static _Thread_local uint8_t scratch[READ_DEFAULT];

/* ---- the OS socket ---- */
#ifdef _WIN32
typedef SOCKET Sock;
#define NO_SOCK INVALID_SOCKET
static int sock_error(void) { return uv_translate_sys_error(WSAGetLastError()); }
static void sock_close(Sock s) { (void)closesocket(s); }
static Sock sock_ready(Sock s) {
  u_long on = 1;
  if (s != NO_SOCK &&
      (ioctlsocket(s, (long)FIONBIO, &on) != 0 || !SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0))) {
    const int code = WSAGetLastError();
    sock_close(s);
    WSASetLastError(code);
    return NO_SOCK;
  }
  return s;
}
#define SOCK_ATOMIC 0
static Sock sock_accept(Sock l) { return sock_ready(accept(l, NULL, NULL)); }
static int64_t sock_recv(Sock s, uint8_t *buf, size_t len) {
  const int n = recv(s, (char *)buf, (int)(len > INT32_MAX ? INT32_MAX : len), 0);
  return n >= 0 ? n : sock_error();
}
static int64_t sock_send(Sock s, const uint8_t *buf, size_t len) {
  const int n = send(s, (const char *)buf, (int)(len > INT32_MAX ? INT32_MAX : len), 0);
  return n >= 0 ? n : sock_error();
}
#else
typedef int Sock;
#define NO_SOCK (-1)
static int sock_error(void) { return uv_translate_sys_error(errno); }
static void sock_close(Sock s) { (void)close(s); }
#ifdef __linux__
#define SOCK_ATOMIC (SOCK_NONBLOCK | SOCK_CLOEXEC) /* no window in which a spawned child inherits the socket */
static Sock sock_ready(Sock s) { return s; }
#else
#define SOCK_ATOMIC 0
static Sock sock_ready(Sock s) {
  if (s != NO_SOCK && (fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK) != 0 || fcntl(s, F_SETFD, FD_CLOEXEC) != 0)) {
    const int code = errno;
    sock_close(s);
    errno = code;
    return NO_SOCK;
  }
  return s;
}
#endif
static Sock sock_accept(Sock l) {
  Sock s = NO_SOCK;
#ifdef __linux__
  while ((s = accept4(l, NULL, NULL, SOCK_ATOMIC)) < 0 && errno == EINTR) {
  }
#else
  while ((s = accept(l, NULL, NULL)) < 0 && errno == EINTR) {
  }
#endif
  return sock_ready(s);
}
static int64_t sock_recv(Sock s, uint8_t *buf, size_t len) {
  ssize_t n = 0;
  while ((n = recv(s, buf, len, 0)) < 0 && errno == EINTR) {
  }
  return n >= 0 ? n : sock_error();
}
static int64_t sock_send(Sock s, const uint8_t *buf, size_t len) {
  ssize_t n = 0;
  while ((n = send(s, buf, len, 0)) < 0 && errno == EINTR) {
  }
  return n >= 0 ? n : sock_error();
}
#endif
static Sock sock_of(const MsNetCore *c) { return (Sock)c->sock; }
#ifdef _WIN32
#define IN_PROGRESS UV_EAGAIN
#else
#define IN_PROGRESS (-EINPROGRESS)
#endif
static bool pending(int64_t code) { return code == UV_EAGAIN || code == IN_PROGRESS; }
static void append_bytes(MsBytes *out, const uint8_t *data, size_t count) {
  __builtin_memcpy(ms_list_extend(out, 1, count), data, count);
}
static bool unix_address(MsSpan path, struct sockaddr_storage *out, socklen_t *len) {
  struct sockaddr_un *un = (struct sockaddr_un *)(void *)out;
  if (path.len == 0 || path.len >= sizeof un->sun_path || ms_span_has_byte(path, 0)) return false;
  memset(out, 0, sizeof *out);
  un->sun_family = AF_UNIX;
  memcpy(un->sun_path, path.ptr, path.len);
  *len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + path.len + 1);
  return true;
}
static socklen_t address_length(const struct sockaddr *sa) {
  return sa->sa_family == AF_INET6 ? (socklen_t)sizeof(struct sockaddr_in6) : (socklen_t)sizeof(struct sockaddr_in);
}

/* ---- the core: users, waiters, close ---- */
/* A parked task's entry lives on its own stack while it waits, so waiting allocates nothing. */
typedef struct MsNetWaiter {
  uint32_t isolate;
  bool data, stolen; /* a DATA wait, which a steal or a rouse may end */
  uint64_t task;
  struct MsNetWaiter *next;
} Waiter;

MsNetCore *ms_net_core_new(MsNetKind kind, bool is_pipe, uintptr_t sock) {
  MsNetCore *core = ms_alloc_zeroed(sizeof *core);
  core->kind = kind;
  core->is_pipe = is_pipe;
  core->sock = sock;
  atomic_init(&core->references, 1);
  atomic_init(&core->ends, 1);
  static atomic_uint_fast64_t next_id = 1;
  core->id = atomic_fetch_add(&next_id, 1);
  core->local = core->peer = ms_string_empty();
  return core;
}
void ms_net_core_unref(MsNetCore *core) {
  if (atomic_fetch_sub(&core->references, 1) != 1) return;
  ms_string_release(&core->local);
  ms_string_release(&core->peer);
  ms_free(core->path);
  ms_net_tls_free(core->tls);
  ms_net_tls_ctx_release(core->tls_ctx);
  ms_free(core);
}
/* Closes the OS socket once: when the core is closed and no operation is in progress. Unread bytes are drained first
 * so the peer sees an orderly end rather than a reset. */
static void release_socket(MsNetCore *c) {
  if (atomic_exchange(&c->released, true)) return;
  const Sock s = sock_of(c);
  if (c->kind == MS_NET_CONNECTION && !c->is_pipe)
    while (sock_recv(s, scratch, sizeof scratch) > 0) {
    }
  ms_io_edge_forget((int)s, c->id);
  sock_close(s);
  if (c->path != NULL && c->kind == MS_NET_LISTENER) {
    uv_fs_t r;
    (void)uv_fs_unlink(NULL, &r, c->path, NULL);
    uv_fs_req_cleanup(&r);
  }
  ms_spin_lock(&c->lock);
  const uint64_t token = c->close_token;
  c->close_token = 0;
  ms_spin_unlock(&c->lock);
  if (token != 0) ms_token_post_remote(token);
}
bool ms_net_core_enter(MsNetCore *c) {
  atomic_fetch_add(&c->references, 1);
  atomic_fetch_add(&c->users, 1);
  if (!atomic_load(&c->closed)) return true;
  if (atomic_fetch_sub(&c->users, 1) == 1) release_socket(c);
  ms_net_core_unref(c);
  return false;
}
int ms_net_core_leave(MsNetCore *c, int status) {
  if (atomic_fetch_sub(&c->users, 1) == 1 && atomic_load(&c->closed)) release_socket(c);
  ms_net_core_unref(c);
  return status;
}
static void wake_waiters(MsNetCore *c) {
  ms_spin_lock(&c->lock);
  for (const Waiter *w = c->waiters; w != NULL; w = w->next) ms_task_wake_fd_remote(w->isolate, w->task, (int)c->sock);
  ms_spin_unlock(&c->lock);
}
void ms_net_core_close(MsNetCore *c, bool wait) {
  const uint64_t token = wait && ms_sched_can_park() ? ms_token_new(MS_TOKEN_REMOTE) : 0;
  ms_spin_lock(&c->lock); /* the token is in place before any user can see `closed` and release the socket */
  const bool first = !atomic_exchange(&c->closed, true);
  if (first) c->close_token = token;
  ms_spin_unlock(&c->lock);
  if (!first) {
    if (token != 0) ms_token_free(token);
    return;
  }
  wake_waiters(c);
  atomic_fetch_add(&c->references, 1);
  if (atomic_load(&c->users) == 0) release_socket(c);
  if (token != 0) {
    (void)ms_token_park(token, -1);
    ms_token_free(token);
  }
  ms_net_core_unref(c);
}

/* Parks until the socket may be ready, it is closed, or the deadline passes: 0 to try again, else a result. On
 * Linux an edge-triggered row avoids re-arming the poll on every wait. */
int ms_net_wait(MsNetCore *c, MsNetWaitFor want, bool edge, int64_t deadline) {
  const int fd = (int)c->sock;
  const bool writes = want == MS_NET_FOR_WRITE, data = want == MS_NET_FOR_DATA;
  uint32_t events = writes ? MS_WAIT_WRITE : MS_WAIT_READ;
  if (edge) {
    if (ms_io_edge_ready(fd, c->id, writes ? MS_IO_BIT_WRITE : MS_IO_BIT_READ)) return 0;
    events |= MS_WAIT_EDGE;
  }
  Waiter me = {.isolate = ms_isolate_self(), .data = data, .task = ms_task_current()};
  ms_spin_lock(&c->lock);
  if (atomic_load(&c->closed) || (data && atomic_exchange(&c->roused, false))) {
    ms_spin_unlock(&c->lock);
    return atomic_load(&c->closed) ? MS_NET_CLOSED : MS_NET_ROUSED;
  }
  me.next = c->waiters;
  c->waiters = &me;
  ms_spin_unlock(&c->lock);
  const uint32_t got = ms_task_wait_fd_at(fd, events, deadline);
  ms_spin_lock(&c->lock);
  Waiter **at = &c->waiters;
  while (*at != &me) at = &(*at)->next;
  *at = me.next;
  ms_spin_unlock(&c->lock);
  if (me.stolen) ms_io_edge_forget(fd, c->id); /* the connection is served elsewhere now */
  if (me.stolen || atomic_load(&c->closed)) return MS_NET_CLOSED;
  if (data && atomic_exchange(&c->roused, false)) return MS_NET_ROUSED;
  if ((got & MS_WAIT_CANCELLED) != 0) return MS_NET_CANCELLED;
  if ((got & MS_WAIT_TIMEOUT) != 0) return MS_NET_TIMED_OUT;
  return (got & MS_WAIT_FAILED) != 0 ? UV_EBADF : 0;
}
/* Before a try: an edge row forgets the readiness the try is about to use. False when no edge row watches the
 * socket on this thread, and a wait must then be level-triggered. */
static bool will_try(const MsNetCore *c, bool writes) {
  return ms_io_edge_supported() && ms_io_edge_reset((int)c->sock, c->id, writes ? MS_IO_BIT_WRITE : MS_IO_BIT_READ);
}

/* ---- read ---- */
/* One read attempt: bytes, 0 at the end of the stream, or a negative code; `*writes` asks to wait for writable. */
static int64_t read_once(MsNetCore *c, uint8_t *buf, size_t len, bool *writes) {
  *writes = false;
  if (c->tls == NULL) return sock_recv(sock_of(c), buf, len);
  size_t n = 0;
  switch (ms_net_tls_read(c->tls, buf, len, &n)) {
    case MS_NET_TLS_DONE: return (int64_t)n;
    case MS_NET_TLS_CLOSED: return 0;
    case MS_NET_TLS_WANT_WRITE: *writes = true; return UV_EAGAIN;
    case MS_NET_TLS_WANT_READ: return UV_EAGAIN;
    case MS_NET_TLS_ERROR: break;
  }
  return UV_EPROTO;
}
/* Reads at most `cap` bytes into `dst`; `*got` is the count. Returns 1 at the end of the stream. */
static int net_read_into(MsNetCore *c, uint8_t *dst, size_t cap, int64_t timeout_ns, size_t *got) {
  *got = 0;
  if (!ms_net_core_enter(c)) return MS_NET_CLOSED;
  const int64_t deadline = ms_sched_deadline_after(timeout_ns);
  for (;;) {
    if (atomic_load(&c->closed) || atomic_load(&c->broken)) return ms_net_core_leave(c, MS_NET_CLOSED);
    bool writes = false;
    const bool edge = will_try(c, false);
    const int64_t n = read_once(c, dst, cap, &writes);
    if (n >= 0) {
      *got = (size_t)n;
      return ms_net_core_leave(c, n == 0 ? 1 : 0);
    }
    if (!pending(n)) return ms_net_core_leave(c, (int)n);
    const int waited = ms_net_wait(c, writes ? MS_NET_FOR_WRITE : MS_NET_FOR_DATA, edge && !writes, deadline);
    if (waited == MS_NET_ROUSED) return ms_net_core_leave(c, 0);
    if (waited != 0) return ms_net_core_leave(c, waited);
  }
}
/* The server's own buffer: read into the scratch, then append. */
static int net_read(MsNetCore *c, size_t capacity, int64_t timeout_ns, MsBytes *out) {
  size_t got = 0;
  const int r = net_read_into(c, scratch, capacity < sizeof scratch ? capacity : sizeof scratch, timeout_ns, &got);
  if (got > 0) append_bytes(out, scratch, got);
  return r;
}
/* Reads on behalf of a task parked reading this socket, which then returns closed: the HTTP server moves an idle
 * connection with its first bytes to a less busy thread this way. */
bool ms_net_core_steal_read(MsNetCore *c, MsBytes *out) {
  if (!ms_net_core_enter(c)) return false;
  ms_spin_lock(&c->lock);
  Waiter *at = c->waiters;
  while (at != NULL && (!at->data || at->stolen)) at = at->next;
  bool writes = false;
  const int64_t n = at != NULL && !atomic_load(&c->broken) ? read_once(c, scratch, sizeof scratch, &writes) : -1;
  Waiter reader = {0};
  if (n > 0) {
    at->stolen = true;
    reader = *at;
  }
  ms_spin_unlock(&c->lock);
  if (n > 0) {
    *out = ms_bytes_from_span(ms_span_of(scratch, (size_t)n));
    ms_task_wake_fd_remote(reader.isolate, reader.task, (int)c->sock);
  }
  (void)ms_net_core_leave(c, 0);
  return n > 0;
}
/* Ends the wait of a task reading this socket, now or at its next wait: that read returns no bytes. The HTTP server
 * rouses a connection's reader when its last stream ends, so the reader sees the connection is idle. */
void ms_net_core_rouse_reader(MsNetCore *c) {
  atomic_store(&c->roused, true);
  ms_spin_lock(&c->lock);
  for (const Waiter *w = c->waiters; w != NULL; w = w->next)
    if (w->data) ms_task_wake_fd_remote(w->isolate, w->task, (int)c->sock);
  ms_spin_unlock(&c->lock);
}
/* A plain C ABI read into the caller's buffer: Manuscript allocates `dst` and builds the `Bytes`. The status NONE is the
 * end of the stream. */
uint8_t ms_net_read_into(const MsObj *h, uint8_t has_to, int64_t to, uint8_t *dst, uint64_t cap, uint64_t *got,
                         MsErr *err) {
  ms_err_set(err, ms_string_empty());
  *got = 0;
  if (cap == 0) return MS_STATUS_OK;
  size_t n = 0;
  const int r = net_read_into(ms_net_handle_core(h), dst, (size_t)cap, ms_net_timeout(has_to, to), &n);
  *got = n;
  return r == 1 ? MS_STATUS_NONE : ms_net_finish(r, "read", err);
}
uint8_t ms_net_connection_append(const MsObj *h, int64_t to, MsBytes *out, MsErr *err) {
  ms_err_set(err, ms_string_empty());
  const int r = net_read(ms_net_handle_core(h), READ_DEFAULT, to, out);
  return r == 1 ? MS_STATUS_NONE : ms_net_finish(r, "read", err);
}

/* ---- write and shutdown ---- */
/* Writers take turns so two tasks never interleave the bytes of their writes. */
typedef struct MsNetTurn {
  uint64_t token;
  struct MsNetTurn *next;
} Turn;
static void turn_give(MsNetCore *c) {
  ms_spin_lock(&c->lock);
  const Turn *next = c->writers;
  const uint64_t token = next == NULL ? 0 : next->token;
  if (next == NULL)
    c->writing = false;
  else
    c->writers = next->next;
  ms_spin_unlock(&c->lock);
  if (token != 0) ms_token_post_remote(token);
}
static int turn_take(MsNetCore *c, int64_t deadline) {
  ms_spin_lock(&c->lock);
  if (!c->writing) {
    c->writing = true;
    ms_spin_unlock(&c->lock);
    return 0;
  }
  Turn me = {.token = ms_token_new(MS_TOKEN_REMOTE)};
  Turn **end = &c->writers;
  while (*end != NULL) end = &(*end)->next;
  *end = &me;
  ms_spin_unlock(&c->lock);
  const uint32_t result = ms_token_park_at(me.token, deadline);
  if (result != 0) {
    ms_spin_lock(&c->lock);
    Turn **at = &c->writers;
    while (*at != NULL && *at != &me) at = &(*at)->next;
    const bool queued = *at != NULL;
    if (queued) *at = me.next;
    ms_spin_unlock(&c->lock);
    if (!queued) turn_give(c);
  }
  ms_token_free(me.token);
  if ((result & MS_WAIT_CANCELLED) != 0) return MS_NET_CANCELLED;
  if ((result & MS_WAIT_TIMEOUT) != 0) return MS_NET_TIMED_OUT;
  return result == 0 ? 0 : MS_NET_CLOSED;
}
static int64_t write_once(MsNetCore *c, MsSpan data, bool shutting, bool *reads) {
  *reads = false;
  size_t n = 0;
  const MsNetTlsStep step = c->tls == NULL ? MS_NET_TLS_DONE
                            : shutting     ? ms_net_tls_shutdown(c->tls)
                                           : ms_net_tls_write(c->tls, data.ptr, data.len, &n);
  if (step == MS_NET_TLS_DONE && shutting) {
#ifdef _WIN32
    return shutdown(sock_of(c), SD_SEND) == 0 ? 0 : sock_error();
#else
    return shutdown(sock_of(c), SHUT_WR) == 0 ? 0 : sock_error();
#endif
  }
  if (c->tls == NULL) return sock_send(sock_of(c), data.ptr, data.len);
  switch (step) {
    case MS_NET_TLS_DONE: return (int64_t)n;
    case MS_NET_TLS_WANT_READ: *reads = true; return UV_EAGAIN;
    case MS_NET_TLS_WANT_WRITE: return UV_EAGAIN;
    case MS_NET_TLS_CLOSED: return UV_EPIPE;
    case MS_NET_TLS_ERROR: break;
  }
  return UV_EPROTO;
}
/* Writes all of `data`, then with `shutting` ends the sending side. A write cut short by its deadline leaves part
 * of a message on the wire, so the connection is broken after it. */
static int write_run(MsNetCore *c, MsSpan data, bool shutting, int64_t timeout_ns) {
  if (!ms_net_core_enter(c)) return MS_NET_CLOSED;
  const int64_t deadline = ms_sched_deadline_after(timeout_ns);
  const int taken = turn_take(c, deadline);
  int r = taken;
  for (size_t off = 0; r == 0 && (off < data.len || shutting);) {
    if (atomic_load(&c->closed) || atomic_load(&c->broken)) {
      r = MS_NET_CLOSED;
      break;
    }
    bool reads = false;
    const bool edge = will_try(c, true), ending = off == data.len;
    const int64_t n = write_once(c, ms_span_of(data.ptr + off, data.len - off), ending, &reads);
    if (n >= 0) {
      off += (size_t)n;
      shutting = shutting && !ending;
      continue;
    }
    if (!pending(n)) {
      r = (int)n;
      break;
    }
    r = ms_net_wait(c, reads ? MS_NET_FOR_READ : MS_NET_FOR_WRITE, edge && !reads, deadline);
    if (r == MS_NET_TIMED_OUT || r == MS_NET_CANCELLED) atomic_store(&c->broken, true);
  }
  if (taken == 0) turn_give(c);
  return ms_net_core_leave(c, r);
}
uint8_t msstd_net_connection_write_bytes(const MsObj *h, const MsBytes *d, uint8_t has_to, int64_t to, MsErr *err) {
  return ms_net_finish(write_run(ms_net_handle_core(h), ms_bytes_span(d), false, ms_net_timeout(has_to, to)), "write",
                       err);
}
uint8_t msstd_net_connection_shutdown_write(const MsObj *h, MsErr *err) {
  return ms_net_finish(write_run(ms_net_handle_core(h), ms_span_of(NULL, 0), true, -1), "shutdown", err);
}
uint8_t msstd_net_connection_is_closed(const MsObj *h) { return atomic_load(&ms_net_handle_core(h)->closed) ? 1 : 0; }
/* Plain C ABI: copies the local (0) or peer (1) address text into `buf` and returns its length. */
uint64_t ms_net_handle_text(const MsObj *h, int which, uint8_t *buf, uint64_t cap) {
  return ms_string_copy_out(which == 0 ? &ms_net_handle_core(h)->local : &ms_net_handle_core(h)->peer, buf, cap);
}
void msstd_net_connection_peer_address(const MsObj *h, MsString *out) {
  *out = ms_string_clone(&ms_net_handle_core(h)->peer);
}
uint8_t msstd_net_connection_adopt(int64_t raw, MsObj **out, MsErr *err) {
  ms_err_set(err, ms_string_empty());
  if (raw == 0) return MS_STATUS_INVALID_INPUT;
  *out = ms_net_handle_new((MsNetCore *)(uintptr_t)raw);
  ms_net_core_unref((MsNetCore *)(uintptr_t)raw);
  return MS_STATUS_OK;
}
void msstd_net_pending_release(int64_t raw) {
  if (raw == 0) return;
  ms_net_core_close((MsNetCore *)(uintptr_t)raw, false);
  ms_net_core_unref((MsNetCore *)(uintptr_t)raw);
}

/* ---- names, connect, and dial ---- */
static void core_names(MsNetCore *c) {
  struct sockaddr_storage addr;
  socklen_t len = sizeof addr;
  struct sockaddr *sa = (struct sockaddr *)(void *)&addr;
  ms_string_release(&c->local);
  ms_string_release(&c->peer);
  c->local = c->peer = ms_string_empty();
  /* Zeroed first: an unnamed Unix socket's name leaves sun_path untouched, and reads as empty. */
  memset(&addr, 0, sizeof addr);
  if (getsockname(sock_of(c), sa, &len) == 0) ms_net_address_text(sa, &c->local);
  memset(&addr, 0, sizeof addr);
  len = sizeof addr;
  if (c->kind == MS_NET_CONNECTION && getpeername(sock_of(c), sa, &len) == 0) ms_net_address_text(sa, &c->peer);
}
/* A TCP stream sends each write at once. With Nagle on, a second small write waits for the ACK of the first, and the
 * peer's delayed ACK holds that back for about 40 ms: a protocol that writes a reply in two pieces (TLS records of an
 * HTTP/2 response) then pays 40 ms per request. Every stream-oriented runtime sets this (Go, libuv, curl). */
static void core_nodelay(const MsNetCore *c) {
  if (c->kind != MS_NET_CONNECTION || c->is_pipe) return;
  const int on = 1;
  (void)setsockopt(sock_of(c), IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof on);
}
static MsNetCore *core_open(MsNetKind kind, int family, int type, int *code) {
  const Sock s = sock_ready(socket(family, type | SOCK_ATOMIC, 0));
  if (s == NO_SOCK) {
    *code = sock_error();
    return NULL;
  }
  return ms_net_core_new(kind, family == AF_UNIX, (uintptr_t)s);
}
static void core_discard(MsNetCore *c) {
  ms_net_core_close(c, false);
  ms_net_core_unref(c);
}
#ifdef _WIN32
/* Windows retries a refused SYN for about two seconds, even on loopback; with no retries a loopback connect to a
 * port nobody listens on fails at once, as on POSIX, and a dial moves on to the host's next address. */
static void refuse_fast(Sock s, const struct sockaddr *sa) {
  const struct sockaddr_in *v4 = (const struct sockaddr_in *)(const void *)sa;
  const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)(const void *)sa;
  const bool loopback = (sa->sa_family == AF_INET && (ntohl(v4->sin_addr.s_addr) >> 24) == 127) ||
                        (sa->sa_family == AF_INET6 && IN6_IS_ADDR_LOOPBACK(&v6->sin6_addr));
  struct {
    USHORT rtt;
    UCHAR syn_retries;
  } rto = {0, (UCHAR)-2}; /* TCP_INITIAL_RTO_PARAMETERS: default RTT, TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS */
  DWORD bytes = 0;
  /* SIO_TCP_INITIAL_RTO; older Windows refuses it and keeps its retries. */
  if (loopback) (void)WSAIoctl(s, _WSAIOW(IOC_VENDOR, 17), &rto, sizeof rto, NULL, 0, &bytes, NULL, NULL);
}
#else
static void refuse_fast(Sock s, const struct sockaddr *sa) {
  (void)s;
  (void)sa;
}
#endif
static int connect_to(const struct sockaddr *sa, socklen_t len, int64_t deadline, MsNetCore **out) {
  int code = 0;
  MsNetCore *c = core_open(MS_NET_CONNECTION, sa->sa_family, SOCK_STREAM, &code);
  if (c == NULL) return code;
  refuse_fast(sock_of(c), sa);
  const bool edge = will_try(c, true);
  code = connect(sock_of(c), sa, len) == 0 ? 0 : sock_error();
  if ((pending(code) || code == UV_EINTR) && ms_net_core_enter(c)) {
    code = ms_net_wait(c, MS_NET_FOR_WRITE, edge, deadline);
    int failure = 0;
    socklen_t size = sizeof failure;
    if (code == 0 && getsockopt(sock_of(c), SOL_SOCKET, SO_ERROR, (char *)&failure, &size) != 0) code = sock_error();
    if (code == 0 && failure != 0) code = uv_translate_sys_error(failure);
    struct sockaddr_storage peer;
    socklen_t peer_len = sizeof peer;
    /* A full Unix backlog makes connect return EAGAIN with nothing in progress: only a peer proves the connection. */
    if (code == 0 && getpeername(sock_of(c), (struct sockaddr *)(void *)&peer, &peer_len) != 0) code = sock_error();
    (void)ms_net_core_leave(c, 0);
  }
  if (code != 0) {
    core_discard(c);
    return code;
  }
  core_names(c);
  core_nodelay(c);
  *out = c;
  return 0;
}
uint8_t ms_net_dial(MsSpan target, int64_t port, MsNetFilter *filter, int64_t timeout_ns, MsObj **out, MsErr *err) {
  ms_err_set(err, ms_string_empty());
  if (target.len == 0 || ms_span_has_byte(target, 0) || port > 65535) return MS_STATUS_INVALID_INPUT;
  const int64_t deadline = ms_sched_deadline_after(timeout_ns);
  MsNetCore *c = NULL;
  int last = 0;
  if (port < 0) {
    struct sockaddr_storage addr;
    socklen_t len = 0;
    last = unix_address(target, &addr, &len) ? connect_to((struct sockaddr *)(void *)&addr, len, deadline, &c)
                                             : UV_ENAMETOOLONG;
  } else {
    char *host = ms_cstr_from_span(target);
    MsList found = {0};
    last = ms_net_resolve(host, AF_UNSPEC, (uint16_t)port, deadline, &found);
    ms_free(host);
    const struct sockaddr_storage *addrs = (const struct sockaddr_storage *)(const void *)found.ptr;
    for (size_t i = 0; last == 0 && c == NULL && i < found.len; i++) {
      const struct sockaddr *sa = (const struct sockaddr *)(const void *)&addrs[i];
      const int code =
          ms_net_filter_address_allowed(filter, sa) ? connect_to(sa, address_length(sa), deadline, &c) : UV_EACCES;
      if (c == NULL && (code == MS_NET_TIMED_OUT || code == MS_NET_CANCELLED)) last = code;
      if (c == NULL && i + 1 == found.len) last = code;
    }
    ms_list_free(&found);
  }
  if (c == NULL) return ms_net_finish(last != 0 ? last : UV_EADDRNOTAVAIL, "connect", err);
  *out = ms_net_handle_new(c);
  ms_net_core_unref(c);
  return MS_STATUS_OK;
}

/* ---- listeners and accept ---- */
static int bind_core(const struct sockaddr *sa, socklen_t len, bool datagram, MsNetCore **out) {
  int code = 0;
  MsNetCore *c = core_open(datagram ? MS_NET_DATAGRAM : MS_NET_LISTENER, sa->sa_family,
                           datagram ? SOCK_DGRAM : SOCK_STREAM, &code);
  if (c == NULL) return code;
  int off = 0;
  if (sa->sa_family == AF_INET6) /* dual-stack, as on every platform's default for a v6 listener before */
    (void)setsockopt(sock_of(c), IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&off, sizeof off);
#ifndef _WIN32
  int on = 1;
  if (!datagram && sa->sa_family != AF_UNIX) (void)setsockopt(sock_of(c), SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#endif
  code = bind(sock_of(c), sa, len) == 0 ? 0 : sock_error();
  if (code == 0 && !datagram) code = listen(sock_of(c), BACKLOG) == 0 ? 0 : sock_error();
  if (code != 0) {
    core_discard(c);
    return code;
  }
  core_names(c);
  *out = c;
  return 0;
}
uint8_t ms_net_bind(MsSpan target, int64_t port, uint8_t flags, MsObj **out, MsErr *err) {
  ms_err_set(err, ms_string_empty());
  struct sockaddr_storage addr;
  socklen_t len = 0;
  MsNetCore *c = NULL;
  int code = 0;
  if (port < 0) {
    if (!unix_address(target, &addr, &len)) return MS_STATUS_INVALID_INPUT;
    code = bind_core((struct sockaddr *)(void *)&addr, len, false, &c);
    if (code == 0) c->path = ms_cstr_from_span(target);
  } else {
    if (port > 65535 || !ms_net_sockaddr_from_ip(target, (uint16_t)port, (flags & 1) != 0, &addr))
      return MS_STATUS_INVALID_INPUT;
    const struct sockaddr *sa = (const struct sockaddr *)(const void *)&addr;
    const bool any = (flags & 2) != 0, datagram = (flags & 4) != 0;
    code = bind_core(sa, address_length(sa), datagram, &c);
    if (any && (code == UV_EAFNOSUPPORT || code == UV_EPROTONOSUPPORT || code == UV_EADDRNOTAVAIL) &&
        ms_net_sockaddr_from_ip(ms_span_of_text("0.0.0.0"), (uint16_t)port, false, &addr))
      code = bind_core(sa, address_length(sa), datagram, &c);
  }
  if (code != 0) return ms_net_finish(code, "listen", err);
  *out = ms_net_handle_new(c);
  ms_net_core_unref(c);
  return MS_STATUS_OK;
}
uint8_t msstd_net_listen_ip(const MsString *ip, int64_t port, uint8_t v6, uint8_t any, MsObj **out, MsErr *err) {
  if (port < 0 || port > 65535) {
    ms_err_set(err, ms_string_empty());
    return MS_STATUS_INVALID_INPUT;
  }
  return ms_net_bind(ms_string_span(ip), port, (uint8_t)((v6 != 0 ? 1 : 0) | (any != 0 ? 2 : 0)), out, err);
}
static int accept_one(MsNetCore *l, int64_t deadline, MsNetCore **out) {
  if (!ms_net_core_enter(l)) return MS_NET_CLOSED;
  for (;;) {
    if (atomic_load(&l->closed)) return ms_net_core_leave(l, MS_NET_CLOSED);
    const bool edge = will_try(l, false);
    const Sock s = sock_accept(sock_of(l));
    if (s != NO_SOCK) {
      *out = ms_net_core_new(MS_NET_CONNECTION, l->is_pipe, (uintptr_t)s);
      core_names(*out);
      core_nodelay(*out);
      return ms_net_core_leave(l, 0);
    }
    const int code = sock_error();
    if (!pending(code) && code != UV_ECONNABORTED) return ms_net_core_leave(l, code);
    const int waited = pending(code) ? ms_net_wait(l, MS_NET_FOR_READ, edge, deadline) : 0;
    if (waited != 0) return ms_net_core_leave(l, waited);
  }
}
static uint8_t accept_run(const MsObj *handle, int64_t timeout_ns, bool raw, MsObj **h_out, int64_t *raw_out,
                          MsErr *err) {
  ms_err_set(err, ms_string_empty());
  MsNetCore *l = ms_net_handle_core(handle), *acc = NULL;
  const uint64_t started = uv_hrtime();
  const int code = accept_one(l, ms_sched_deadline_after(timeout_ns), &acc);
  if (code != 0) return ms_net_finish(code, "accept", err);
  if (raw) {
    *raw_out = (int64_t)(uintptr_t)acc;
    return MS_STATUS_OK;
  }
  *h_out = ms_net_handle_new(acc);
  ms_net_core_unref(acc);
  if (l->tls_ctx == NULL) return MS_STATUS_OK;
  acc->tls_ctx = ms_net_tls_ctx_retain(l->tls_ctx);
  const int64_t left = timeout_ns < 0 ? -1 : timeout_ns - (int64_t)(uv_hrtime() - started);
  const uint8_t served = ms_net_tls_serve(acc, timeout_ns < 0 ? -1 : (left > 0 ? left : 0), err);
  if (served != MS_STATUS_OK) {
    (*h_out)->drop(*h_out);
    *h_out = NULL;
  }
  return served;
}
uint8_t msstd_net_listener_accept(const MsObj *h, uint8_t has_to, int64_t to, MsObj **out, MsErr *err) {
  return accept_run(h, ms_net_timeout(has_to, to), false, out, NULL, err);
}
uint8_t msstd_net_listener_accept_raw(const MsObj *h, uint8_t has_to, int64_t to, int64_t *out, MsErr *err) {
  return accept_run(h, ms_net_timeout(has_to, to), true, NULL, out, err);
}

/* ---- datagrams ---- */
uint8_t msstd_net_datagram_receive(const MsObj *h, uint8_t has_max, int64_t max, uint8_t has_to, int64_t to,
                                   MsDatagramWire *out, MsErr *err) {
  ms_err_set(err, ms_string_empty());
  if (has_max != 0 && max < 0) return MS_STATUS_INVALID_INPUT;
  const size_t cap = has_max != 0 && (size_t)max < sizeof scratch ? (size_t)max : sizeof scratch;
  MsNetCore *c = ms_net_handle_core(h);
  if (!ms_net_core_enter(c)) return MS_STATUS_CLOSED;
  const int64_t deadline = ms_sched_deadline_after(ms_net_timeout(has_to, to));
  for (;;) {
    struct sockaddr_storage from;
    socklen_t len = sizeof from;
    const bool edge = will_try(c, false);
#ifdef _WIN32
    const int n = recvfrom(sock_of(c), (char *)scratch, (int)sizeof scratch, 0, (struct sockaddr *)(void *)&from, &len);
#else
    const ssize_t n = recvfrom(sock_of(c), scratch, sizeof scratch, 0, (struct sockaddr *)(void *)&from, &len);
#endif
    if (n >= 0) {
      out->data = ms_bytes_from_span(ms_span_of(scratch, (size_t)n < cap ? (size_t)n : cap));
      ms_net_address_text((const struct sockaddr *)(const void *)&from, &out->sender);
      return ms_net_finish(ms_net_core_leave(c, 0), "receive", err);
    }
#ifdef _WIN32
    /* An earlier send's ICMP port-unreachable surfaces here on Windows; it says nothing about this receive. */
    const int raw = WSAGetLastError(), code = uv_translate_sys_error(raw);
    const bool retry = code == UV_EMSGSIZE || raw == WSAECONNRESET || raw == WSAENETRESET;
#else
    const int code = sock_error();
    const bool retry = code == UV_EMSGSIZE || code == UV_EINTR;
#endif
    const int r = retry ? 0 : (pending(code) ? ms_net_wait(c, MS_NET_FOR_READ, edge, deadline) : code);
    if (r != 0) return ms_net_finish(ms_net_core_leave(c, r), "receive", err);
  }
}
uint8_t msstd_net_datagram_send_ip(const MsObj *h, const MsBytes *data, const MsString *ip, int64_t port, uint8_t v6,
                                   uint8_t has_to, int64_t to, MsErr *err) {
  struct sockaddr_storage target;
  ms_err_set(err, ms_string_empty());
  if (port < 0 || port > 65535 || !ms_net_sockaddr_from_ip(ms_string_span(ip), (uint16_t)port, v6 != 0, &target))
    return MS_STATUS_INVALID_INPUT;
  MsNetCore *c = ms_net_handle_core(h);
  if (!ms_net_core_enter(c)) return MS_STATUS_CLOSED;
  const int64_t deadline = ms_sched_deadline_after(ms_net_timeout(has_to, to));
  const struct sockaddr *sa = (const struct sockaddr *)(const void *)&target;
  for (;;) {
    const bool edge = will_try(c, true);
#ifdef _WIN32
    const int n = sendto(sock_of(c), (const char *)data->ptr, (int)data->len, 0, sa, address_length(sa));
#else
    const ssize_t n = sendto(sock_of(c), data->ptr, data->len, 0, sa, address_length(sa));
#endif
    const int code = n >= 0 ? 0 : sock_error();
    const int r = code == UV_EINTR ? 0 : (pending(code) ? ms_net_wait(c, MS_NET_FOR_WRITE, edge, deadline) : code);
    if (n >= 0 || r != 0) return ms_net_finish(ms_net_core_leave(c, r), "send", err);
  }
}
