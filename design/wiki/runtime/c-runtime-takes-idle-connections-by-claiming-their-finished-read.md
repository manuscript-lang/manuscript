[Wiki](../index.md) › [Runtime](index.md)

# The C runtime takes idle HTTP connections by claiming their finished read

Verified (2026-11-23): a handler that computes holds its thread, and a connection task parked in a read there cannot run even after bytes arrive. The C runtime moves the connection rather than the task: a connection waiting for the first byte of a request registers itself (`http_serve_rt.c`), and the watcher hook (`core/isolate.h`) finds a stalled thread and mails `MS_MAIL_IDLE` to an idle thread of the same server, whose take task claims finished reads (`ms_net_core_steal_read` in `net_conn.c`) and serves them without closing the original socket (`conn->taken`).

- Only ready idle connections move (never mid-request). HTTP/1 handlers run inline in `connection_task` (so a computing handler runs ahead of peer reads without spawning a request task); HTTP/2 stream tasks spawn `MS_SPAWN_FRONT`, and `Placement.Spread` distributes workers across isolates (`ms_workers_spread_pick`).
- Plain Linux TCP connections use per-thread `EPOLLET` (`read_edge`) across any isolate count: a parked edge reader records `(edge_isolate, edge_task, edge_fd)` and generation `edge_gen` under `steal_lock` (holding a `core->references` ref across the park and releasing `core->direct` before parking so closing on another thread never waits). A thief reads non-blocking under `steal_lock`, bumps `edge_gen`, clears `drained`, and wakes the old waiter via `MS_MAIL_WAKE_FD`, which forgets `(fd, core->id)` and exits without closing. In `reactor.c`, `MS_IO_BIT_HUP` stays sticky across `ms_io_edge_reset` so `EPOLLIN | EPOLLRDHUP` delivered before a short `read()` never hangs the subsequent EOF read.
- TLS sessions move inside `MsNetCore` (skipping handshake via `conn->resumed`); idle HTTP/2 connections with no open streams and empty output queues move cleanly without `GOAWAY` (`ms_h2_movable`, `hand_over`). Empty takes back off 2 ms.

Apply when: changing the HTTP connection loop, `ms_net_read`, `reactor.c`, watcher hooks, or spread placement.
Evidence: [http_serve_rt.c](../../../src/runtime/std/http_serve_rt.c), [net_conn.c](../../../src/runtime/std/net_conn.c), [reactor.c](../../../src/runtime/io/reactor.c).
Verify: `http-long-handler-does-not-hold-others`, `http-long-handler-does-not-hold-tls`, `http-long-handler-does-not-hold-h2`, and `http-failing-handler-frees-error` pass reliably.
