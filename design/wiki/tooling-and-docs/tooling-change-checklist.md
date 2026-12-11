[Wiki](../index.md) › [Tooling and docs](index.md)

# Tooling change checklist

Apply when: changing `src/tooling`, `src/lsp`, `src/cli`, `extensions/vscode/`, line tables, or diagnostics. Read with [implementation/limits](../../../documentation/developer-tooling/implementation.md) and the topic pages in [index](index.md).

- Keep the supplied `Names` handle in editor visitors instead of re-interning text; derive semantics from checked symbols/types ([walk.h](../../../src/compiler/syntax/walk.h)); never re-lex names for usage.
- Formatter changes reformat `src/stdlib`, `tools`, `examples` and `bench` (`ms fmt`) and leave `tests/` unformatted unless re-recording `-fmt` parse twins (`ms run tools/conform-run.ms -- --record --phase parse`). Stay idempotent across LF and CRLF.
- Semantic tokens, folds, completion, import organization and whitespace fixes use lexer spans and original LF/CRLF, UTF-8/UTF-16 coordinates (`Pos.column` counts a leading tab as 4; `src/tooling/snippet.c` maps columns back to bytes).
- Workspace discovery shares nearest-manifest and canonical root confinement; diff containment excludes `../` escapes but keeps valid `..hidden.ms`; `manuscript-stdlib:` documents stay immutable and navigable.
- Diagnostics read `<cause>; <fix>`; `--fix` shares the finding's own `fix` edit and must be idempotent.
- Build artifact publication and cache restores verify directory entries against canonical sources and manifests (no symlink retargeting).
- The build cache is shared by concurrent compilers, and any of them may evict an entry another one has looked up. Hand the linker the pin that a lookup or store returns (`<gen>/pin/<id>/<key>.o`, a hard link that lives until `ms_cache_close`; `<id>.lock` beside it is taken before the directory exists), never the entry path.
- Native builds emit DWARF line tables and `app.ms-build.json`; CLI text, JSON shapes and exit codes are pinned by `make conform` (`ms run tools/conform-run.ms`, `--record` after test-block renames).
- Workspace members resolve through checked package roots; import letter case is verified against directory entries on macOS/Windows ([load.c](../../../src/compiler/project/load.c)); `ms check --only lint ms.toml` covers all project sources and discovered tests.
- Run `ctest --preset ci`, `make repo-check`, `make conform`; extension changes run `extensions/vscode/tests/`; standalone archive claims run `make dist-check`.
