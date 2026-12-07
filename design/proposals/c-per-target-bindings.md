# Per-target C bindings

* Status: **Proposed** (2026-12-07)
* Authors: Claude for [Chinmay](https://github.com/chinmaymk)
* Implementation: not yet implemented
* Supersedes / Extracted from: Stage 5 of `c-abi-externs.md`
* Direction: Chinmay, 2026-12-05/06: no compile-time `if`, no new type-system rules; per-target source files.

## Summary

- Problem: `@std/c/posix.ms` and `win32.ms` need struct layouts and constants that differ by OS and CPU, and nothing selects a source file by target.
- Change: an import of `./name.ms` loads `name_<os>_<arch>.ms`, `name_<os>.ms`, `name_<family>.ms`, then `name.ms`, whichever exists first. A compiled C program checks every binding's size, alignment and field offsets.
- Decision requested: approve file-name selection in place of a `[targets]` table in `ms.toml`.

## Motivation

`stat`, `epoll_event`, `sockaddr_in`, `OVERLAPPED` and `O_NONBLOCK` have different layouts or values on Linux, macOS and Windows, and `epoll_event` is packed on x86-64 only. Stage 6 moves `src/runtime/std/` wrappers onto these bindings, so a wrong offset corrupts memory silently. Today a library author can only write one file per module.

## Proposed solution

The author writes one file per target next to the module that imports them:

```
src/os/
  stat.ms            # the shared API: `import Stat, stat from "./stat_layout.ms"`
  stat_layout_linux_amd64.ms
  stat_layout_linux_arm64.ms
  stat_layout_macos.ms
  stat_layout_windows.ms
```

`import Stat from "./stat_layout.ms"` loads the first file that exists in this order: `_<os>_<arch>`, `_<os>`, `_posix` (Linux and macOS), then the plain name. `<os>` is `linux`, `macos` or `windows`; `<arch>` is `amd64` or `arm64`. The plain file is the fallback and is also the file other tools open.

## Detailed design

- Resolution: the project loader tries the suffixed names for the importing project's host target only. The chosen file is the module's identity; its logical path keeps the unsuffixed name, so diagnostics, fault traces and `ms search` name `stat_layout.ms`.
- Every suffixed file must export the same names with equal types. The loader checks this against the first file found for each target the build can reach and names the missing or different export. `ms check` on a host checks that host's file; CI covers the others.
- Only local imports and `@std` modules select by suffix. A dependency selects its own files the same way.
- No manifest keys, no `if`, no type changes. A project that has no suffixed file sees no change.
- Bindings: `@std/c/posix.ms` and `@std/c/win32.ms` hold `extern type` and `extern fn` declarations. Layout-sensitive types use `extern packed type` where C does.
- Layout check: `tests/checks/c-layout/` compiles, with the host C compiler, a program that prints `sizeof`, `_Alignof` and `offsetof` for each binding. A Manuscript test prints `c_size`, `c_align` and the field offsets of the same types. The two outputs must be equal. It runs on all six CI platforms.
- Errors: an unreadable suffixed file is an error naming it. Two files for one target (`_linux.ms` and `_posix.ms`) are not an error: the first in the order wins, and `ms check` lists the choice with `--explain`.

## Fit with the language

- **Memory model:** none.
- **Agent ergonomics:** the file name says the target; an agent adds a file instead of learning a new construct.
- **Platforms:** the rule is the same on Linux, macOS and Windows; the check runs on all six.

## Alternatives considered

- **`[targets]` table in `ms.toml`:** explicit, but a library's per-target files then need manifest edits, and `@std` has no manifest.
- **Compile-time `if os() == ...`:** rejected before: it needs dead-branch typing rules.
- **One file with all layouts as `type` aliases:** every target's layout is checked on every host, but it adds intersection types.

## Open question

The suffix order treats `_posix` as a family. If you prefer only exact `<os>` and `<arch>` names, drop `_posix` and write `stat_layout_linux.ms` and `stat_layout_macos.ms` twice.
