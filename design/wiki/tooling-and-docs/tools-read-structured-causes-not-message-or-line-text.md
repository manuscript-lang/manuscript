[Wiki](../index.md) › [Tooling and docs](index.md)

# Tools read structured causes, not message or line text

Verified: tools must inspect AST/checker facts (`opener_line` on syntax diagnostics, cursor tokens, checked receiver/callee types, resolved module ids) instead of grepping diagnostic strings or source lines (`line.contains("let ")` matched `outlet x`).

Build settings follow the same rule: `src/cli` parses `MS_*` options once into `BuildOptions`, lower layers read fields, and the cache key hashes the struct so no knob can drift from the cache key.

Apply when: a tool recognizes a diagnostic, call, import, or build option.
Evidence: `src/compiler/syntax/diag.h`, `src/cli/backend.c`.
Verify: `ctest --preset ci` and `make conform`.
