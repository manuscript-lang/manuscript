# One socket path

* Status: **Implemented** (2026-12-09, checked on `396ed055`). Skeptical review: accept with changes (measure scope, Windows named pipes, rouse and broken contracts); applied below.
* Authors: Claude (for [chinmaymk](https://github.com/chinmaymk))
* Implementation: the pull request that ships this file
* Direction: "get the C runtime to 20k lines or fewer through real simplification, with no lost functionality or performance" (owner, 2026-12)

## Summary

- Problem: socket reads, writes, connects and accepts hop to the shared net thread (libuv streams), beside a second direct path for plain Linux reads and writes.
- Change: a socket is a plain non-blocking OS socket; each operation tries the call on its own task and parks on that task's reactor when it would block.
- Decision requested: Windows `listen_unix`/`connect_unix` become AF_UNIX sockets instead of named pipes (owner).

## Motivation

- Two paths do one job (verified at `396ed055`): `net_conn.c` ran `uv_read_start`, `uv_write` and `uv_tcp_connect` on the net loop through `ms_net_exec`; plain Linux TCP bypassed it with `read_edge`/`write_direct` and its own steal state (`edge_isolate`, `edge_task`, `edge_gen`, `steal_lock`).
- Every op off the direct path (TLS, connect, accept, datagrams, Unix sockets, macOS and Windows reads) paid a net-thread post, a loop wake and a token park, and had a loop-side twin for close, cancel and steal (`close_ops`, `discard`, `set_stealable`).
- TLS pumped memory BIOs on the net loop (cipher ops), a third copy of the read/write loop.
- Size: `net_conn.c`, `net_listen.c`, `net_rt.c` and `net_rt.h` were 2,406 lines; they are now 1,870.

## Detailed design

```c
typedef struct MsNetCore {
  uintptr_t sock;                          /* non-blocking, close-on-exec */
  atomic_bool closed, broken, released, roused;
  atomic_uint references, handles, ends, generation, users;
  MsSpin lock;                             /* waiters, writers, close_token, tls install */
  struct MsNetWaiter *waiters;             /* parked tasks, on their own stacks */
  struct MsNetTurn *writers;               /* writers waiting for a turn, oldest first */
  ...
} MsNetCore;
```

- An op calls `ms_net_core_enter` (counts `users`), tries the syscall, and on would-block calls `ms_net_wait(core, want, edge, deadline)`, which parks with `ms_task_wait_fd_at` on the caller's reactor. `ms_net_core_leave` drops the count. The TLS handshake is an op too.
- Linux keeps an edge-triggered row per (fd, core id) (`ms_io_edge_reset`/`ms_io_edge_ready`, `MS_WAIT_EDGE`), so a busy connection does not re-arm epoll per read. macOS and Windows use level rows (`uv_poll_init_socket` on Windows), re-armed per would-block.
- Close installs `close_token` and sets `closed` under `lock`, then wakes every waiter (`ms_task_wake_fd_remote`). The OS socket is closed once, by whichever of close and the last leave comes second, after draining bytes already received (non-blocking, so bounded by the receive buffer). `close(wait: true)` parks on the token.
- `want` is READ, WRITE or DATA. Only a DATA wait (a stream read) can be stolen or roused.
- Steal (idle-connection move) reads for a parked DATA waiter under `lock`, marks it `stolen` and wakes it; the reader forgets its edge row and returns closed. Rouse (`ms_net_core_rouse_reader`) is sticky: the current or next DATA wait returns OK with no bytes. Only the HTTP/2 server rouses, when the last stream ends, so the reader sees the connection idle.
- A write that times out or is cancelled mid-message sets `broken`: every later op returns closed, since the peer has a partial message.
- Writers queue for a turn (`turn_take`/`turn_give`) so two tasks never interleave bytes; a contended writer allocates one remote token. A parked waiter allocates nothing.
- TLS uses `SSL_set_fd`. `tls_call` clears the error queue and runs read, write, shutdown or handshake under a per-session spin lock (OpenSSL sessions are not thread-safe); `WANT_READ`/`WANT_WRITE` map to waits. `SSL_OP_IGNORE_UNEXPECTED_EOF` keeps a TCP close without close_notify an end of stream.
- Connect: non-blocking `connect`, a writable wait, `SO_ERROR`, then `getpeername` (a full Unix backlog returns EAGAIN with nothing in progress). Accept uses `accept4` with `SOCK_CLOEXEC` on Linux; `EINTR` retries.
- DNS is a blocking `getaddrinfo` job on the I/O pool (`ms_pool_run`), freed by the pool if the caller stops waiting. The net loop now serves only curl, so its ops lose timeouts and abandonment (`ms_net_run`, `Abandon`).
- Exit: the loop's stop op lives on the releasing thread's stack. A heap stop op was freed by the net thread, which mimalloc does not credit to the allocating heap before the leak report.

### Platforms

- Windows `listen_unix`/`connect_unix` were libuv named pipes; they are now AF_UNIX (Windows 10 1803+), with filesystem paths as on Linux and macOS. `\\.\pipe\` names stop working.
- Windows UDP receive retries `WSAECONNRESET`/`WSAENETRESET` (an earlier send's ICMP unreachable), as libuv did. IPv6 binds are dual-stack on every platform, as libuv set.
- Several reactors may poll one Windows socket (a reader on one thread, a writer on another); libuv's fast poll goes through a per-loop peer socket, so each loop gets its own AFD request.
- Windows `SOCKET` values index the fd tables as `int`, as other Windows handles in the reactor already do.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/runtime/std/net_conn.c` | rewritten: core, waits, read, write, connect, accept, datagrams | `tests/lang/stdlib/net.ms` (new Unix round trip), `http-*` |
| `src/runtime/std/net_rt.c`, `net_rt.h` | TLS on the fd; net loop for DNS and curl only | `tls-*`, `http-long-handler-does-not-hold-tls` |
| `src/runtime/std/net_listen.c` | listen/accept moved out; resolver returns addresses | `net.ms`, `cancelled-dns-query-frees-state` |
| `src/runtime/std/http_serve_rt.c` | rouse the HTTP/2 reader when idle | `http-long-handler-does-not-hold-h2` |
| `design/wiki/runtime/` | idle-connection page rewritten for waiters, steal and rouse | `make repo-check` |

## Alternatives considered

- Do nothing: keeps two read paths, loop twins for close/cancel/steal, and 536 more lines.
- libuv streams on each isolate's reactor: a libuv handle belongs to one loop, so a stolen connection would need a handle move; that is what forced the edge bypass.
- DNS on the net loop: `uv_getaddrinfo` already ran on libuv's pool, so the net thread added only a hop and an abandon protocol.
- Keep named pipes on Windows: a second, overlapped-handle I/O path for one platform. Named-pipe access can be its own API if wanted.

## Measured benefit

- Plain Linux HTTP was already direct, so the web bench checks for no regression, not a gain. `bench/perf/web/ms` server, 2 threads on CPUs 0-1, C load generator, 64 connections, 4 vCPUs: `strace -c -f` counts 2.1 syscalls per request before and after (read/write became recvfrom/sendto). Server CPU per request (utime+stime), 10 runs, median before → after: `/health` 7.45 → 7.90 µs, `/user/42` 7.59 → 7.80 µs, with ±20% run-to-run spread on this VM.
- Callgrind, the same server on 1 thread, 8 connections for 5 s of `/health` (whole run including startup over requests): 8,083 → 6,384 instructions per request. The gap in CPU time is kernel time or noise, not user instructions.
- Unmeasured: TLS, macOS, Windows, and connect-heavy load, where the net-thread hop is gone.
