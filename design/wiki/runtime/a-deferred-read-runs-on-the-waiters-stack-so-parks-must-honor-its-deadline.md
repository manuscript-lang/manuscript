[Wiki](../index.md) › [Runtime](index.md)

# A deferred read runs on the waiter's stack, so its parks must honor the waiter's deadline

Verified: deferred `ReadStream` operations (`next()`) run on the waiting task's stack, so a promise limit (`with(options: PromiseOptions(timeout: d))`) stops them only through the waits the work performs (`msrt_promise_wait` in `src/runtime/core/promise_wait.c`). Socket and wait natives (`src/runtime/std/net*.c`) must clamp every park to the waiter's deadline.

`run_deferred` folds both the promise's own limit and the inherited deadline (`msrt_promise_wait_any` checks already-completed inputs before starting deferred work).

Apply when: adding a native that parks (`wait_fd`, `sleep`, token, blocking pool) under a stream `next()`.
Evidence: [net fixture](../../../tests/lang/stdlib/net.mn), [wait-first fixture](../../../tests/lang/stdlib/promise-wait-first.mn), `src/runtime/core/promise_wait.c`, `src/runtime/std/net_core.c`.
Verify: a timed stream read on a silent socket returns a timeout error promptly without hanging.
