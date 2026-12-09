[Wiki](../index.md) › [Language](index.md)

# `print` and `ok_or` are the prelude functions

Decision: `print(value)` (added 2026-11-03) writes any value's `to_string()` text plus a newline, never fails, and is buffered like `stdout()`; it is a deliberate exception to [methods before free functions](methods-before-free-functions.md). `ok_or(value T?, cause E)` is also in the prelude (`src/stdlib/core/core.ms:266`, `src/compiler/check/scope_walk.c`) after `nullable` methods were removed. `println`, `printf`, `puts`, and `echo` stay unbound with diagnostics pointing to `print`.

Apply when: adding or changing prelude functions. Do not add `print` variants (`println`, `eprint`): `stdout()`/`stderr()` cover errors, bytes, and no-newline output.
Evidence: [declarations](../../../documentation/core-language/modules/declarations.md), [fixture](../../../tests/lang/strings/print-prelude.ms), `src/stdlib/core/core.ms`, `src/compiler/check/scope_walk.c`.
Verify: `print("hi")`, `print(42)`, and `ok_or(opt, err)` compile without an import; declaring `fn print` or `fn ok_or` is rejected as a duplicate; `println(x)` reports the `print` hint.
