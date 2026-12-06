[Wiki](../index.md) › [Tooling and docs](index.md)

# Embedded examples are checked by docs-check

Lesson (2026-11-25): after the colon-free types, `=>` and brace-block changes, 45 of 304 embedded `manuscript` examples still used the old syntax, because nothing ran the `manuscript-example` markers. The Rust checker for them was deleted with the Rust implementation and never ported, so a `"mode":"check"` marker checked nothing. The compiler did reject the old syntax; no tool asked it.

`tools/example-check.mn` (part of `docs-check`) now reads every fence in the book, the standard-library descriptions (also fences written in `//` comments), the agent skill, the wiki and the README, and runs `mn check` or `mn test` on it by marker mode. Fragments are wrapped in a function whose parameters are `given`; unused names are allowed, and a fragment without `given` is only parsed. `run` examples are checked, not run.

Lesson (2026-12-01): the agent skill's programs carried their own `<!-- complete: name -->` marker, which the checker did not know, so they were only parsed. Two shipped in 2026.12.0 that did not compile or build, and two more failed lint. Every fence in `extensions/agent-skill/` now uses the `manuscript-example` marker with `check` or `test`; a new skill program gets one too.

Apply when: changing syntax, a diagnostic's text that an `error` marker's `contains` names, or a standard-library signature; run `mn run tools/example-check.mn` and fix the examples in the same change. Inline prose such as `` `xs.map(fn x: x)` `` is not covered, so grep for the old spelling.
