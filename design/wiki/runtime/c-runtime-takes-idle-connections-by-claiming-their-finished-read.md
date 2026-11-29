[Wiki](../index.md) › [Runtime](index.md)

# The C runtime takes idle HTTP connections by claiming their finished read

Verified (2026-11-23): a handler that computes holds its thread, and a connection task parked in a read there cannot run even after bytes arrive. The C runtime moves the connection rather than the task: a connection waiting for the first byte of a request registers itself (`http_serve_steal.c`), and the watcher hook (`core/watch.h`) finds a stalled thread and mails `MS_MAIL_IDLE` to an idle thread of the same server, whose take task claims finished reads (`ms_net_core_steal_read` in `net_conn.c`) and serves them without closing the original socket (`conn->taken`).

- Only finished reads move (never mid-read); request and HTTP/2 stream tasks spawn `MS_SPAWN_FRONT` so they run ahead of pair reads, and `Placement.Spread` distributes workers across isolates (`ms_workers_spread_pick`).
- TLS sessions move inside `net_core` (skipping handshake via `conn->resumed`); idle HTTP/2 connections with no open streams and empty output queues move cleanly without `GOAWAY` (`ms_h2_movable`, `hand_over`). Empty takes back off 2 ms.

Apply when: changing the HTTP connection loop, `ms_net_read`, watcher hooks, or spread placement.
Evidence: [http_serve_steal.c](../../../src/runtime/std/http_serve_steal.c), [net_conn.c](../../../src/runtime/std/net_conn.c).
Verify: `http-long-handler-does-not-hold-others`, `http-long-handler-does-not-hold-tls`, and `http-long-handler-does-not-hold-h2` pass reliably.
