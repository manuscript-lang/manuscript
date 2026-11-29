[Wiki](../index.md) › [Tooling and docs](index.md)

# Diagnostics are `<cause>; <fix>`, and tools key on the cause

Verified: diagnostics read `<cause>; <fix>` because rule classification keys on the text before `; `, and editor recovery matches prefixes on EOF/unterminated-delimiter messages. Remedies must name accepted Manuscript syntax (`promise(() => ...)`, `[T Bound]`, `() => ok(value)`), never removed colon syntax or `Optional` methods.

- **UTF-8 & bounds:** Forgiving editor scanning must advance by whole Unicode scalars and report UTF-8 boundary offsets; guard empty pointer lists before sorting/scanning (`UBSan`).
- **Token boundaries & paths:** Word-operator fixes (`&&` -> `and`) insert spaces when adjacent to identifiers; print absolute paths as-is rather than prepending root; keep `ms.toml` key checks ahead of value-type checks and report `ms.toml` paths distinctly.
- **Applying fixes (`--fix`):** Test every `--fix` rule in `src/cli/check_fix.c` on LF, CRLF, multi-byte prefixes, and idempotence (second pass applies nothing); never generate `--fix` edits that loop or alter runtime behavior.

Apply when: adding or rewording any lexer, parser, checker, project, compiler, CLI, or runtime diagnostic.
Evidence: [message-shape rule](../../../documentation/developer-tooling/source/diagnostics.md), `src/cli/check_fix.c`, `src/compiler/syntax/`, `src/compiler/check/`.
Verify: `ctest --preset ci`, `make conform`.
