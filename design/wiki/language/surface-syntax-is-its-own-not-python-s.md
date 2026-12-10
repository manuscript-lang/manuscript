[Wiki](../index.md) › [Language](index.md)

# Surface syntax is its own, not Python's

Decision (2026-10-28): agents slip into Python when the surface looks like Python (the Haiku bench logged 20 capitalized `True`/`False` errors), so the surface differs on purpose.

The parser answers each Python word with a targeted diagnostic (`def`, `lambda`, `elif`, `True`/`False`/`None`, `Callable[...]`, `from ... import`, `case` arms, `->`, `a if c else b`); keep them when touching the parser (`foreign-*` conformance fixtures record them). Do not reintroduce Python spellings to save tokens. `f"..."` is Manuscript's interpolating literal ([strings](strings-and-text.md)).

Evidence: [grammar](../../../documentation/core-language/basics/grammar.md), [proposal](../../proposals/surface-syntax-distinct.md), `tests/diagnostics/`.
Verify: `ms check` on `def f() -> Int`, `lambda x => x`, `True`, `elif` each reports the targeted fix.
