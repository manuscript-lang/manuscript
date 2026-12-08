# Ownership diagnostics offer clone last

Agents follow fix-its literally, and `.clone()` allocates and copies. Every ownership diagnostic (`src/compiler/own/`, `fn_implicit_clone_at` in `lower_scope.c`) lists the cheap repairs first: use it in place, reorder so the move is last, declare `move`, return a `&` view with `hold`, or build a new value. `.clone()` appears only as "a last resort" or "only if a second owner is truly needed". Agent-skill and guide text follows the same order: borrow, move at the last use, view, then clone.

A new diagnostic must not make `.clone()` the first suggestion. Fixtures record the wording: re-record with `ms run tools/conform-run.ms -- --phase check --record --inline` and keep only the diffs to `expect-error` lines.
