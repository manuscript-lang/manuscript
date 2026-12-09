[Wiki](../index.md) › [Tooling and docs](index.md)

# Tooling change checklist

Verified: rules for `src/tooling`, `src/lsp`, `src/cli`, `extensions/vscode/`, and line tables/profiling.

Apply when: changing `src/tooling`, `src/lsp`, `src/cli`, `extensions/vscode/`, line tables, or profiling.

Use `src/tooling`, `src/lsp`, `src/cli`, and `extensions/vscode/` alongside [implementation/limits](../../../documentation/developer-tooling/implementation.md) and [lessons](index.md).

- Keep the supplied `Names` handle in editor visitors rather than re-interning text through another session. Derive semantics from checked symbols/types (`src/compiler/syntax/walk.h`); never re-lex names for usage or generate inspection output just to find a receiver.
- Formatter changes reformat `src/stdlib`, `tools`, `examples`, and `bench` (`ms fmt`), leaving `tests/` unformatted unless re-recording `-fmt` parse twins (`ms run tools/conform-run.ms -- --record --phase parse`). `ms fmt` sorts/merges imports (`@std/`, `@std/internal/`, other), strips redundant `T!Error` -> `T!`, compacts `x = x op y` -> `x op= y` (`format_edits.c`, never joining braced `if` onto one line), and stays idempotent across LF and CRLF.
- Semantic tokens, code folds, completion, import organization, and whitespace fixes use lexer spans and original LF/CRLF UTF-8/UTF-16 coordinates (`Pos.column` counts leading tabs as 4; `src/tooling/snippet.c` maps columns back to bytes and escapes control characters).
- Workspace discovery shares nearest-manifest and canonical root confinement; diff containment excludes `../` escapes while keeping valid `..hidden.ms` names; standard virtual `manuscript-stdlib:` documents remain immutable and navigable.
- Diagnostics read `<cause>; <fix>` (codes are set at the report site, never read from the text; recovery matches EOF prefixes). Remedies must be valid Manuscript syntax; `--fix` rules (`ms check --only types --fix`, `ms check --only lint --fix`) share the finding's own `fix` edit and must be idempotent across LF, CRLF, and multi-byte prefixes.
- Build artifact publication and cache restores verify directory entries against canonical sources and manifests (no symlink retargeting); diff after-state checks validate added/deleted entries and Git metadata-only hunks (`diff --git`).
- Native builds emit DWARF line tables and `app.ms-build.json` (`ms build --emit mir`); CLI text, JSON shapes, and exit codes are pinned by `make conform` (`ms run tools/conform-run.ms`, `--record` after test-block renames).
- Workspace members resolve through checked package roots rather than joining to the project root; letter case in imports is verified against directory entries on macOS/Windows (`src/compiler/project/resolve.c`); `ms check --only lint ms.toml` covers all project sources and discovered tests.
- Lint rules MSL110, MSL120, MSL122 and MSL129 were deleted: the type error they would sit beside (`get` on a nullable, `get_or(null)` on `Void!`) stops the check before lint runs, and MSL122 required a `:` after the loop header that Manuscript's brace syntax never has; do not port them. The self-hosted typed rules (`tools/ms1/tooling/src/lint_typed.ms`) read an expression's type, tag, callee, and function declaration directly from `HirModule.ast_nodes`/`ast_decls` by AST node id (`lint_types.ms`); positions count a tab as 4 columns.
- Run `ctest --preset ci`, `make repo-check`, and `make conform`; extension changes run VS Code client tests (`extensions/vscode/tests/`); standalone archive claims run `make dist-check`.
- Lint reads `[lint]` from ms.toml through `MsGraph.lint` (`compiler/project/lint_config.h`); `ms_lint_modules` takes the config and `lint_settings.c` applies `off`/severity overrides and `// ms: allow <code> <reason>` after the rules run, so no rule file knows about config. Size limits are lines of code with on-by-default limits; the owner chose to fix every existing hit before the defaults land (never a baseline or skip).
