# src/compiler/syntax

Layer L2: source text to syntax tree and back. Allowed includes: see `src/layers.txt`.

| Files | Owns |
| --- | --- |
| `pos.h`, `token.h`, `ast.h`, `syntax.c` | positions, diagnostic record, tokens, AST node shapes and IDs, walker, diagnostic codes |
| `lex.c`, `lex_scan.c`, `lex.h` | the lexer: scanning, layout tokens, text and interpolation |
| `parse*.c`, `parse.h` | the parser (`ms_parse`, declarations, statements, expressions, types) |
| `format.c`, `format_passes.c`, `format_layout.c`, `format.h` | the formatter (`ms_format`): line passes, imports, comments, expression layout, compaction |
| `walk.h` | tree visitor and `ms_expr_start` |
| `diag.h`, `diag_json.h` | stable diagnostic codes and JSON text of diagnostics |
| `partial.c` | partial line chunking and declaration recovery |

Gate: `ms run tools/conform-run.ms -- --phase parse` (the `fmt <entry> --check --json` and `fmt <entry>` commands).
