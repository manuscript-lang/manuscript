[Wiki](../index.md) › [Runtime](index.md)

# File locks poll in Manuscript, and best-effort cleanup binds its Result

Verified: `FileHandle.try_lock` and `unlock` are the only native lock primitives (`msstd_fs_file_try_lock` in `src/runtime/std/file.c`, which maps to `flock` and `LockFileEx`). The waiting `lock(exclusive, timeout)` is a loop of `try_lock` and a cancellable `sleep` in `fs.mn`, because a blocking native lock cannot be interrupted by task cancellation. The cross-platform `fs-atomic-lock-move.mn` fixture exercises these operations in the full CI matrix; a local Linux run alone does not validate native macOS or Windows behavior.

Best-effort cleanup (removing a temporary file, shifting rotated logs whose older generations do not exist) binds the `Result`: `_removed := remove(path, false)` (or `void remove(path, false)`). A rotating-log test that only passed on the first rotation caught this.

`write_atomic` preserves the mode exposed by `stat`. Unix retains numeric permission bits (the fixture requires `0600`); Windows exposes `0444` or `0666` according to the read-only attribute, so a writable file set to `0600` is reported as `0666` before and after replacement. Do not require Unix mode bits on Windows or skip the preservation assertion.

`fs.move` falls back to copy and remove only for the `Failed` error case, because the error type has no distinct cross-device case; other cases (`NotFound`, `PermissionDenied`) return unchanged. Add a dedicated case if the fallback ever needs to be narrower.

Apply when: adding locking, atomic replacement, rotation, or any best-effort cleanup in `.mn`.
Evidence: [fixture](../../../tests/lang/stdlib/fs-atomic-lock-move.mn), [rotation test](../../../tests/lang/stdlib/log.mn).
Verify: `mn test tests/lang/stdlib/fs-atomic-lock-move.mn`.
