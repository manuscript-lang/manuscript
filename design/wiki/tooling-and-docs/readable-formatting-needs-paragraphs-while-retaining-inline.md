[Wiki](../index.md) › [Tooling and docs](index.md)

# Readable formatting needs paragraphs while retaining inline guards

Decision: the user's formatter request keeps inline `if` bodies and introduces natural reading boundaries around declarations, guard sections, and substantial control flow. Later feedback in [issue #102](https://github.com/manuscript-lang/manuscript/issues/102) requested compact short lists and callback signatures, and the latest user direction discards authored blank lines in favor of syntax-derived paragraphs.

Apply when: changing source formatting or adding layout heuristics.
Evidence: [formatting policy](../../../documentation/developer-tooling/implementation.md#linting-and-formatting), formatter, formatter CLI tests, format corpus.
Verify: setup stays with its immediate uses and simple return; guards stay attached to setup and following work starts a paragraph; section comments stay attached to their code and substantial callbacks get their own paragraphs; branch families remain together; LF/CRLF output preserves literal spellings and is identical after a second format. Outdented comments must not set the code indentation baseline: binding-group regressions preserve entries and comments independently.

Whitespace-only lines inside multiline text can carry data beyond the closing delimiter indentation. Shift them with the delimiter, not as blank source layout; compare parsed literal values across wrapping, raw text, CRLF, tabs and non-ASCII spaces (regression, [#3111](https://github.com/manuscript-lang/manuscript/issues/3111)).

Token density (2026-11-10): `src/compiler/syntax/format_compact.c` rewrites `x = x op y` (and `xs[i] = xs[i] op y`) to `x op= y` when no comment interferes. A braced `if` is not joined onto one line. Rewrites that need types are lint fixes (`MSL118` `xs.length() == 0` -> `xs.is_empty()` in `src/tooling/lint_terse.c`). MSL118–122 and MSL126–128 are errors; MSL123–125 stay warnings because stdlib/bench retain ~250 loops, some hot.

Leading tabs are one indent level, counted as four columns by the lexer (tab bytes are one byte, so `Pos.offset` stays exact and `Pos.column` is the display column). `ms fmt` works internally in spaces (4 spaces per tab on entry, leaving text and block-comment lines alone) and writes one tab per leading group of four spaces on exit (`tabify`, [proposal](../../proposals/tab-indentation.md)); leftover spaces align continuations. Anything measuring indentation must count columns (`ms_indent_columns` in `src/compiler/syntax/format.h`), not bytes. `make repo-check` formats everything outside `/tests/` paths; test inputs and fixtures keep their spelling.
