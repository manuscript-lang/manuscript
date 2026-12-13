[Wiki](../index.md) › [Testing and conformance](index.md)

# A fixture timeout leaves its output and a process dump

- Verified (2026-12-12): exit status 137 in a conform run is the fixture's own limit (`tools/conform/observe.ms`, 30 s for fixtures that set `timeout=`, 60 to 120 s otherwise), not a kill by the runner. `run(..., timeout:)` threw the child's output away, so a one-off hang (`http-idle-server-stays-asleep` on macOS amd64, 2026-12-12; it takes 2 s normally and did not reproduce in 240 parallel runs) left nothing to read.
- Verified: `tools/conform/watch.ms` runs the child with `spawn`, reads both streams in promises, and on a timeout prints `TIMEOUT <fixture>` with the output so far and the child's process group (`ps -eLo` with wait channels and `gdb` stacks on Linux, `ps` and `sample` on macOS, `tasklist` on Windows) to the tool's standard error before it kills the group. A child that exits but leaves a process holding its output open is reported the same way after 10 s instead of hanging. Self-test: `tools/conform/watch_test.ms` (run by `make conform`).
- Open: the cause of the 2026-12-12 hang is unknown; if a `TIMEOUT` block shows up in a CI log, its stacks name it.
