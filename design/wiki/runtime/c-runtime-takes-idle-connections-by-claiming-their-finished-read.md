[Wiki](../index.md) › [Runtime](index.md)

# The C runtime takes idle HTTP connections by claiming their finished read

Verified (2026-11-23): a handler that computes holds its thread, and a connection task parked in a read there cannot run even after bytes arrive. The C runtime moves the connection rather than the task: a connection waiting for the first byte of a request registers itself (`http_serve_rt.c`), and the watcher hook (`core/isolate.h`) finds a stalled thread and mails `MS_MAIL_IDLE` to an idle thread of the same server, whose take task claims finished reads (`ms_net_core_steal_read` in `net_conn.c`) and serves them without closing the original socket (`conn->taken`).

- Only ready idle connections move (never mid-request). HTTP/1 handlers run inline in `connection_task` (so a computing handler runs ahead of peer reads without spawning a request task); HTTP/2 stream tasks spawn `MS_SPAWN_FRONT`, and `Placement.Spread` distributes workers across isolates (`ms_workers_spread_pick`).
- Every socket op runs on its own task and parks on that task's reactor ([one socket path](../../proposals/one-socket-path.md)); a parked task's waiter sits on its stack in `core->waiters`. A thief reads non-blocking under `core->lock`, marks the reader `stolen`, and wakes it with `ms_task_wake_fd_remote`; the reader returns closed without closing the socket. On Linux, `MS_IO_BIT_HUP` stays sticky across `ms_io_edge_reset` so `EPOLLIN | EPOLLRDHUP` delivered before a short `read()` never hangs the next EOF read.
- An HTTP/2 reader parks while a stream is open; when the last stream ends the server rouses it (`ms_net_core_rouse_reader`), the read returns no bytes, and the connection is seen idle. Without the rouse, close waits forever for an idle h2 connection.
- TLS sessions move inside `MsNetCore` (skipping handshake via `conn->resumed`); idle HTTP/2 connections with no open streams and empty output queues move cleanly without `GOAWAY` (`ms_h2_movable`, `hand_over`). Empty takes back off 2 ms.

Apply when: changing the HTTP connection loop, `ms_net_read`, `reactor.c`, watcher hooks, or spread placement.
Evidence: [http_serve_rt.c](../../../src/runtime/std/http_serve_rt.c), [net_conn.c](../../../src/runtime/std/net_conn.c), [reactor.c](../../../src/runtime/io/reactor.c).
Verify: `http-long-handler-does-not-hold-others`, `http-long-handler-does-not-hold-tls`, `http-long-handler-does-not-hold-h2`, and `http-failing-handler-frees-error` pass reliably.
