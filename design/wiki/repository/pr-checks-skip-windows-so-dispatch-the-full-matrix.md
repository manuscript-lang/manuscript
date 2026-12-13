[Wiki](../index.md) › [Repository maintenance](index.md)

# PR checks run Linux only; Windows and macOS run on main

Verified: PR #1548 merged green on Linux alone while Windows had platform-specific hangs (`workers`, `http-request-deadline`). Linux-green does not establish parity. Scheduled `main` runs cover all six platforms (`linux`, `darwin`, `windows` × `amd64`, `arm64`); manual `workflow_dispatch` on `.github/workflows/ci.yml` takes `platforms` (`all` or `linux`) and runs all six platforms on a branch when `platforms: all` is selected.

Decision (2026-11): no merge queue (`main` may break briefly so PRs auto-merge fast on the Linux legs, and a red `main` is fixed or reverted). Book building and Pages deployment live in `.github/workflows/pages.yml` (runs on `push` to `main` and `workflow_dispatch`).

Lesson (2026-11-12): a `sys` function with a non-Linux fallback in one file broke Windows because Windows compiles `src/runtime/sys/windows/` separately. Any declaration in `src/runtime/sys/sys.h` needs definitions under both `sys/posix/` and `sys/windows/`, and runtime/host-sensitive changes get a manual `ci.yml` dispatch (`platforms: all`) on the branch before merging.

Apply when: changing runtime, sockets, workers, paths, linking, or anything host-specific.
Evidence: `.github/workflows/ci.yml` (`workflow_dispatch`), [create-pr](../../../skills/create-pr/SKILL.md#merging).
Verify: the dispatched run's Windows and macOS jobs pass without skipping or gating any test.
