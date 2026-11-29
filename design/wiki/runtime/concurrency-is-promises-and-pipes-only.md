[Wiki](../index.md) › [Runtime](index.md)

# Concurrency is promises and pipes only

Decision: task groups, worker threads, process groups, channels, `Shared`, `lock`, `once`, `Debounce`, `Cache`, and `SingleFlight` were deleted. Work starts with `promise(() => ...)` or a call returning `Promise[T]`; a promise only reads its captures, and updates travel over a `Pipe` (single owner).

Streams follow the same model ([stream redesign](../../proposals/stream-redesign.md)): `ReadStream[T]` and `WriteStream[T]` are opaque and generic; `write` never waits and `flush()` is the backpressure point; stream iteration writes `for x in stream` (`Source`/`Sink`/`Transform`); `serve` runs across cores.

- A promise borrowing a resource holds it until the promise is dropped or moved into `wait_all`; close the resource afterwards.
- `fn var` methods cannot run inside a promise; loggers on each thread own duplicated transports (`Transport.duplicate`).

Apply when: designing or porting concurrent code, streams, or tests.
Evidence: [promise.ms](../../../src/stdlib/concurrency/promise.ms), [promise-semantics.ms](../../../tests/lang/stdlib/promise-semantics.ms), [concurrency guide](../../../documentation/core-language/concurrency/_index.md).
Verify: `ms test tests/lang/ownership/implicit-close-shielded.ms`.
