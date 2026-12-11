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
- **Output.** `ms_h2_next_output(sess) Bytes!` returns one frame batch from `nghttp2_session_mem_send2`. nghttp2 owns that memory until the next call, so C copies it once into an owned `MsBytes` (today `ms_serve_rt_conn_write_ptr` writes straight from nghttp2's buffer, so this adds one copy per batch; measured below). Alternative that keeps zero copy: `ms_h2_write_to(sess, conn, deadline)` writes from nghttp2's buffer to the connection in C, and Manuscript only sees a status. This proposal uses the second form.
- **Response bodies.** `ms_h2_write_data(sess, stream, Bytes)` takes ownership of the bytes and queues them as the stream's pending chunks (replaces `NgH2Out` and `H2ChunkNode`); `ms_h2_finish(sess, stream)` sets EOF; both call `nghttp2_session_resume_data`. The data-provider callback is in C.
- **Request bodies.** DATA events carry the bytes; `ms_h2_consume(sess, stream, n)` returns window, as now. `H2Stream.inbox` becomes `List[Bytes]` plus an offset; the manual chunk free list goes away.
- **Other natives.** `ms_h2_want_write`, `ms_h2_window_available`, `ms_h2_submit_rst`, `ms_h2_submit_goaway`. Settings (100 streams, 65535 window) are fixed inside `ms_h2_session_new`.
- **Threads.** The session is used from the connection's reader and writer tasks, as now. nghttp2 is not thread safe, so C takes the session's `MsSpin` around each native; the reader and writer already alternate, so this is uncontended.
- **Edge cases.** Peer gone mid-stream: DATA after RST is dropped in C; a write to a closed stream returns false. Oversized headers: the HEAD event has `oversized` set and no fields. Handoff to WebSocket: `h2_handed` stays in the C connection.
- **Deleted from stdlib:** `h2_ffi.ms` nghttp2 externs and records, `h2_callbacks.ms`, `h2_nodes.ms`, `msrt_bytes_from_ptr` use for chunks, `ms_serve_h2_set_on_header`, `ms_serve_h2_submit_response`.

## Fit with the language

- **Memory model:** one owner per event and chunk; moves instead of linked raw nodes.
- **Platforms:** nghttp2 is already vendored and built on all six platforms; no change.
- **Agent ergonomics:** no `Ptr` or `CFn` in the HTTP/2 path.

## Measured benefit

Gate: HTTP/2 benchmarks in `bench/perf/` against a same-config main build; requests per second may not drop. Code size: expect about 900 fewer `.ms` lines.

## Alternatives considered

- Wrap nghttp2 types in abi rows but keep Manuscript callbacks: still leaks frame and session calls.
- Parse HTTP/2 in Manuscript (no nghttp2): out of scope, large and risky.
- Copy output into `Bytes` (first form above): simpler API, one extra copy per output batch.

## Unresolved questions

None blocking; the output form (write in C vs return Bytes) is decided by the benchmark.
