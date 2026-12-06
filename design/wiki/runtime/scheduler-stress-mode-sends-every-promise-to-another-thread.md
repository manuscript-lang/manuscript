[Wiki](../index.md) › [Runtime](index.md)

# Scheduler stress mode sends every promise to another thread

Verified: by default a waiter runs an unstarted promise inline, hiding cross-thread races. `MS_SCHED_STRESS=1` (always compiled into the C runtime in `src/runtime/entry/start.c:250`) places each start on the first idle thread other than its creator and sets at least 2 worker threads (promises pinned to their creator stay put). `make stress-sched` (`tools/stress-sched.mn`) runs stdlib `test` fixtures under `MS_SCHED_STRESS=1` and retries failures without it so only stress-only failures fail.

Apply when: adding a promise test or changing scheduler placement (`nightly-safety.yml` runs `make stress-sched`; do not run placement-asserting runtime tests with `MS_SCHED_STRESS=1`).
Evidence: `src/runtime/entry/start.c:250`, `tools/stress-sched.mn`, `design/proposals/scheduler-stress-mode.md`.
Verify: `make stress-sched` passes with zero stress-only failures.
