# HTTP/2 session behind the shim

* Status: **Proposed** (2026-12-11)
* Authors: Claude (for chinmaymk)
* Implementation: not yet implemented
* Direction: "get rid of any leakage of dependencies in stdlib and keep them at the shim layer, follow zero copy" (owner, 2026-12-10); event queue in C chosen on the decision card, 2026-12-11.

## Summary

- Problem: about 2,400 lines of `internal/http/h2*.ms` and `serve_h2*.ms` call nghttp2 directly: `Ptr[NgSession]`, callback `CFn`s, frame unions, and hand-built linked lists of events, headers and chunks.
- Change: a C `H2Session` object owns nghttp2 and its callbacks. Manuscript sends plain calls and receives a list of plain event rows.
- Decision requested: approve the C session and event row design below.

## Motivation

Stdlib names 21 nghttp2 functions, 9 nghttp2 structs and the `H2_FRAME_*` constants. Its callbacks are Manuscript functions reached from C through `CFn`, so they run on whatever thread nghttp2 is called from and must build C-layout nodes (`H2NvNode`, `H2ChunkNode`, `H2EventNode`) with `ms_alloc_zeroed` and `Ptr` writes. This is the same leak the owner removed for libuv, curl and pcre2 (#8827, #8830), and the largest in `http`.

## Proposed solution

Manuscript stops seeing nghttp2:

```
sess := h2_session_new(max_header_bytes)            // H2Session handle
h2_recv(sess, bytes)                                // feeds the peer's bytes
for ev in h2_events(sess) { ... }                   // List[H2Event]
out := h2_next_output(sess)                         // Bytes?  (moved, not copied)
h2_submit_head(sess, stream, headers, head)
h2_write_data(sess, stream, bytes)                  // moves the Bytes into the stream
```

## Detailed design

- **Handle.** `H2Session` is an `extern type` (an `MsObj` with `drop`). `drop` frees the nghttp2 session, the callbacks, and every queued event and chunk. The C server connection keeps one reference where it now keeps `h2_session` and `h2_ng`.
- **Event rows in abi.h and abi.ms** (same names, offset asserts):
  - `MsH2Field {name, value Bytes}`
  - `MsH2Event {kind, stream_id, error_code Int; end_stream, oversized Bool; data Bytes; fields List[MsH2Field]}` with kinds HEAD, DATA, END_STREAM, RST_STREAM, GOAWAY, WINDOW.
  - `ms_h2_events(sess) List[MsH2Event]` drains the queue in order. C fills the rows from the callbacks; DATA bytes are copied once out of nghttp2's receive buffer into an `ms_alloc` block that Manuscript owns (`msrt_bytes_adopt`). nghttp2 gives no way to keep its buffer, so this is the one unavoidable copy (it exists today).
- **Header staging stays in C.** Today `on_begin_headers`/`on_header` stage fields in a list and `on_frame_recv` turns them into a HEAD event. C does the same; the size cap (`max_header_bytes`) and `oversized` flag move with it. Only the Manuscript half of the callbacks (`h2_callbacks.ms`, `h2_nodes.ms`) is deleted.
- **Output (decided: write in C, zero copy).** `ms_h2_flush(sess, conn, deadline) Int` loops `nghttp2_session_mem_send2` and writes each batch straight from nghttp2's buffer to the connection, as `ms_serve_rt_conn_write_ptr` does today; Manuscript sees only a status. The session lock is dropped before each socket write (nghttp2 keeps the buffer valid until the next `mem_send2`, and only the writer task calls it), so a slow peer never blocks `recv` or the steal path.
- **Response body queue.** `ms_h2_write_data(sess, stream, Bytes)` takes ownership of the bytes and queues them as the stream's pending chunks (replaces `NgH2Out` and `H2ChunkNode`); `ms_h2_finish(sess, stream)` sets EOF; both call `nghttp2_session_resume_data`. The data-provider callback is in C.
- **Request bodies.** DATA events carry the bytes; `ms_h2_consume(sess, stream, n)` returns window, as now. `H2Stream.inbox` becomes `List[Bytes]` plus an offset; the manual chunk free list goes away.
- **Other natives.** `ms_h2_want_write`, `ms_h2_window_available`, `ms_h2_submit_rst`, `ms_h2_submit_goaway`. Settings (100 streams, 65535 window) are fixed inside `ms_h2_session_new`.
- **Threads and locking.** nghttp2 is not thread safe. Three callers touch a session: the reader task (`recv`, events, submits), the writer task (`flush`), and the scheduler's steal path (`http_serve_rt.c:148`, `nghttp2_session_want_write` today with no session lock, a latent race). One `MsSpin` per session guards every native; `ms_h2_want_write` takes it, and the steal path calls that native. Lock order is `ServeRtConn` lock, then session lock; no native takes a connection lock. The lock is held only for nghttp2 calls and event copying, never across a socket write. Handoff to a thread or WebSocket moves the one `H2Session` reference with the connection (`take_h2`/`set_h2_state` take and return the handle instead of two raw pointers); `h2_handed` stays in the C connection.
- **Edge cases.** Peer gone mid-stream: DATA after RST is dropped in C; a write to a closed stream returns false. Oversized headers: the HEAD event has `oversized` set and no fields. Handoff to WebSocket: `h2_handed` stays in the C connection.
- **Files.** New `src/runtime/std/h2_session.c` (the session, callbacks, header staging, chunk queue, trampolines; `http_serve_rt.c` is 822 of 1000 lines). The process-wide `g_h2_on_header` and `g_h2_read_cb` function pointers and their trampolines go away with the Manuscript callbacks.
- **Stdlib inventory.** `h2_ffi.ms`, `h2_callbacks.ms`, `h2_nodes.ms` (deleted or reduced to the abi rows); `h2.ms`; `serve_h2.ms`, `serve_h2_io.ms`, `serve_h2_req.ms`, `serve_h2_streams.ms`, `serve_types.ms` (`H2Stream.inbox_*`, `fields`, `ng`); `serve.ms` (`h2_drop_cb` CFn); `http.ms` (imports, `h2_drop`, `take_h2`, `set_h2_state`, callback externs).
- **Zero copy (owner, 2026-12-11: "let's do zero copy with nghttp2").**
  - Response bodies: the data provider returns `NGHTTP2_DATA_FLAG_NO_COPY` and the C `send_data_callback` writes the queued `Bytes` straight to the socket, so nghttp2's staging buffer is skipped. The `Bytes` moves in once and is freed by C after the write; frame headers go out from `mem_send2`'s buffer, also uncopied.
  - Request bodies: `on_data_chunk_recv` points into the buffer given to `mem_recv2`. C keeps that receive buffer alive, as one refcounted block per read, and a stream's inbox holds slices of it; `ms_h2_read_body(sess, stream, max)` hands a slice to the handler as a borrowed `Bytes` view valid until the next read on that stream, and `ms_h2_consume` releases the block when every slice is consumed. This is zero copy only if the body API borrows: `read_h2_body` returns owned `Bytes` today, so the handler-facing copy stays unless the body API changes (see Unresolved questions).
- **Deleted from stdlib:** `h2_ffi.ms` nghttp2 externs and records, `h2_callbacks.ms`, `h2_nodes.ms`, `msrt_bytes_from_ptr` use for chunks, `ms_serve_h2_set_on_header`, `ms_serve_h2_submit_response`.

## Fit with the language

- **Memory model:** one owner per event and chunk; moves instead of linked raw nodes.
- **Platforms:** nghttp2 is already vendored and built on all six platforms; no change.
- **Agent ergonomics:** no `Ptr` or `CFn` in the HTTP/2 path.

## Measured benefit

No HTTP/2 benchmark exists in `bench/perf/` today. The PR adds one (a keep-alive h2 client against the Manuscript server: small requests for the per-header allocation cost, a large body for the output path) and reports before and after against a same-config main build, median of many runs. Requests per second and p99 may not regress. Per-header `Bytes` allocation replaces a free list, so small-request throughput is the number to watch.

Tests that must pass unchanged: `http2-cancelled-requests`, `http-long-handler-does-not-hold-h2`, `ws-protocol` (handoff), `http-headers`, `tls`, `tls-chain-constraints`.

## Alternatives considered

- Wrap nghttp2 types in abi rows but keep Manuscript callbacks: still leaks frame and session calls.
- Parse HTTP/2 in Manuscript (no nghttp2): out of scope, large and risky.
- Return the output as `Bytes`: simpler API, one extra copy per batch (rejected; zero copy is the owner goal).
- Do nothing: it works, but the Manuscript callbacks run on nghttp2's calling thread, and the steal path races the session today; the C object fixes both.

## Unresolved questions

- Request-body zero copy needs a borrowing read (`Bytes` view valid until consumed) in the public `Request` body API. Without it, one copy per request chunk into an owned `Bytes` remains, the same as today. That is a user-visible API change, so it waits for the owner; the response path and everything internal are zero copy either way.
