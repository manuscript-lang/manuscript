# src/compiler/syntax

Layer L2: source text to syntax tree. The formatter, the recovering parser and diagnostic JSON are tools: `src/tooling/format*.c`, `partial.c`, `diag_json.c`. Allowed includes: see `src/layers.txt`.

| Files | Owns |
| --- | --- |
| `pos.h`, `token.h`, `ast.h` | positions, diagnostic record, tokens, AST node shapes and IDs |
| `lex.c`, `lex.h` | the lexer: scanning, layout tokens, text and interpolation |
| `parse*.c`, `parse.h` | the parser (`ms_parse`, declarations, statements, expressions, types, token/operator tables, AST walker) |
| `walk.h` | tree visitor and `ms_expr_start` |

Gate: `ms run tools/conform-run.ms -- --phase parse` (the `fmt <entry> --check --json` and `fmt <entry>` commands).
