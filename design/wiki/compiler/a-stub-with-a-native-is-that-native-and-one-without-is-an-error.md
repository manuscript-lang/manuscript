[Wiki](../index.md) › [Compiler and build](index.md)

# A stdlib stub is its native, or a build error

- A stdlib function written `{ ... }` has an empty body. ms1 used to compile a call to it as a call of that empty function: `panic("boom")` did nothing and the program exited 0 (C `ms`: abort, 134).
- A plain stdlib stub (no receiver) whose `msrt_<name>` exists in the native table is now that extern (`check_project.ms`, `is_native_stub`); `panic` is `msrt_panic`.
- `MirFunc.is_stub` marks the rest; `reachable_stubs` (`mir/stubs.ms`) lists those a program can reach, and `build_unit` fails with "`List.fill` has no lowering in this compiler yet". The check runs right after lowering: the optimizer inlines an empty body away.
- Still unlowered: methods with `{ ... }` and no HIR desugaring in `check_methods.ms` (`List.fill`, `List.copy_within`). A Manuscript body would change C `ms` fault traces (the native reports the caller's line), so they need an HK node or a native call with the element descriptor.
- `String.slice` is not one of them: it clamps by design and never faults.
