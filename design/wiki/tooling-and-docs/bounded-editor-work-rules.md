[Wiki](../index.md) › [Tooling and docs](index.md)

# Bounded editor work rules

Verified: formatter, navigation, outline, and semantic-token work must stay bounded to the query and required context rather than rescanning whole files or prefixes.

- **Formatter scans:** Track only preceding significant-token/pipe facts within the current comma-separated item, measure suffix width with exact stop conditions, and restore multiline-literal/block-comment placeholders with a forward cursor and append-only output using a source-absent marker.
- **Navigation coordinates:** Resolve a cursor once with a shared line index bounded by the last needed offset (`lsp_positions` line table) instead of rescanning prefixes per expression or token; size the name-table limit by growth past settled startup size rather than an absolute cap.
- **Outline & semantic tokens:** Pick EOF/next-declaration bounds before trimming trailing whitespace, and stream semantic-token UTF-16 coordinates with a forward cursor anchored on valid character boundaries.

Apply when: changing formatting, hover, navigation, outline, references, or semantic tokens.
Evidence: `src/compiler/syntax/format*.c`, `src/lsp/`, commit `48b25d38` historical formatter/LSP bench runs.
Verify: `ctest --preset ci` (`tests/lsp/`), `mn fmt --check`, and large-file latency controls (LF/CRLF, UTF-8/emoji).
