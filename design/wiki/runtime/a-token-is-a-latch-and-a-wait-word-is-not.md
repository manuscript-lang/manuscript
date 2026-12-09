[Wiki](../index.md) › [Runtime](index.md)

# A token is a latch; a wait word is not

Verified (2026-12-09, rejected "one wake word" design): replacing `ms_token_*` with the task's wait word (`ms_task_wait_word`) is not a drop-in change.
- A token keeps a post that arrives before the park. A word wake reaches whatever the task parks on next.
- Several callers treat park result 0 as "posted" with no state of their own: `net_rt.c` op waits, `io_services.c` `ms_pool_run`, and `ms_pool_admit`, where the post itself is the grant.
- Late posts are routine (remote promise watches, timed-out pool and net jobs).
- `ms_sched_drain_mail` can run while a task runs.
- `@std` HTTP code creates tokens before the waiting task exists (`internal/http.ms`).
- The word has no free bits for an isolate: the task generation fills bits 32–62.

Apply when: merging park paths or removing the token table.
Evidence: `src/runtime/core/park.c`, `src/runtime/io/io_services.c`, `src/runtime/std/net_rt.c`, `src/stdlib/internal/http.ms`.
Verify: a design that removes tokens gives every listed caller its own done state, and a stale wake test (post after timeout) still passes.
