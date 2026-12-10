[Wiki](../index.md) › [Runtime](index.md)

# Files, locks and host contracts

- `FileHandle.try_lock`/`unlock` are the only native lock primitives (`flock`, `LockFileEx`); the waiting `lock(exclusive, timeout)` is a `try_lock` plus cancellable `sleep` loop in `fs.ms`, since a blocking native lock cannot be cancelled. Test: `tests/lang/stdlib/fs-atomic-lock-move.ms` (full CI matrix; Linux alone does not validate macOS/Windows).
- Best-effort cleanup binds its Result (`_removed := remove(path, false)` or `void remove(...)`); a rotating-log test that passed only the first rotation caught this.
- `write_atomic` preserves the mode `stat` exposes: Unix keeps permission bits, Windows reports `0444`/`0666` from the read-only attribute. Do not require Unix bits on Windows or skip the assertion.
- `fs.move` falls back to copy+remove only for the `Failed` error (no distinct cross-device case); add a case if the fallback must narrow.
- Recursive `copy` applies its default EEXIST policy to an existing destination directory before reading children; testing only identical trees hid that empty or disjoint directories merged (#3292). Explicit `replace: true` merging stays (`tests/lang/stdlib/fs-defaults.ms`).
- Descriptor writers must propagate drain failures through `write`, `flush` and `close` (#3263): an automatic drain may have discarded a suffix, so keep the terminal error across later empty flushes and refuse further buffering. Test both sub-64-KiB buffered writes and automatic drains against an exited child.
- Host API names do not establish units or write guarantees: count-returning writes loop to completion, a count does not imply partial success, and `time.monotonic()` is for timing. Re-check against `src/stdlib/*.ms` and `tests/lang/stdlib/host-contracts.ms`.
- Windows anonymous pipes use `PeekNamedPipe`/`MS_IO_WATCH_ALWAYS` polling rather than blocking the scheduler thread.
- An inline blocking call starves posts from other threads: see [an-inline-blocking-call-starves-posts-from-other-threads.md](an-inline-blocking-call-starves-posts-from-other-threads.md).
