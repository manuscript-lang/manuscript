[Wiki](../index.md) › [Runtime](index.md)

# One shared I/O loop is not worth it

Verified (2026-12-09, rejected proposal "one I/O service loop"): moving stop signals, children and file watchers onto the net loop saves about 230 C lines, and it costs behavior.
- Stop signals on the net loop (-50): `ms_on_stop_v1` hooks would run on the net thread, and every program would pay the net quiesce barrier.
- Children on the loop (about 0): fork/exec would be serialized across isolates on the net thread; a dropped child must keep its handle until `exit_cb` (zombies otherwise); per-child RSS sampling would pile onto one thread.
- Watchers on the loop (about 0): `watch_event` runs `lstat` and `tree_add` inline.
- `command_run` in Manuscript over `spawn` (-180): spawn pipes block on Windows (`SPAWN_PIPE_FLAGS` 0, `ms_sys_fd_set_nonblocking` is a stub), so a child that fills stdout before reading stdin deadlocks a one-thread isolate. The C path uses libuv overlapped pipes.

Apply when: proposing to merge runtime loops or threads, or to move `command_run` out of C.
Evidence: `src/runtime/std/proc.c`, `src/runtime/std/fs_watch.c`, `src/runtime/io/io_services.c`, `src/runtime/sys/windows/os.c`.
Verify: a new design names its Windows pipe mechanism and shows parallel-spawn and net-latency benchmarks.
