[Wiki](../index.md) › [Language](index.md)

# Removals, style and decision hygiene

- Decision: removing a construct removes its surrounding APIs, helpers, docs and tests (`assert` required several corrections); inventory exported helpers and aliases first. Owner (2026-12-12): removed spellings keep no migration diagnostic, `--fix` rewrite or `tests/checks/removed/` snippet; old code fails like any unknown syntax.
- Decision: the latest user direction and current canonical docs beat older designs and assistant proposals; establish the target contract before borrowing old code.
- Decision (2026-11-09): examples, stdlib and docs use the shortest form the language offers: `print("x")` not `stdout().write`; `.max`, `.repeated`, `..`, `.map/.filter/.any/.sum/.contains/.extend` not manual loops; `x := if c { a } else { b }`; `.is_empty()`; no `else` after `return`; `v != null`, `or`, `ok_or`, `?` and `get_or` over `match` unwrapping (inside a type's own `get_or` never call `self.get_or`); `"""` over `+ "\n" +`; `for _round in` for unused variables. Leave `bench/perf`, ownership-count and intentionally verbose fixtures alone.
