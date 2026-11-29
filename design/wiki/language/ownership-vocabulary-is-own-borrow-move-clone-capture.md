[Wiki](../index.md) › [Language](index.md)

# Ownership vocabulary is own, borrow, move, clone, capture

Decision (Chinmay, 2026-11-03): code, diagnostics, and docs use five words. Own: one holder frees the value. Borrow: access without taking it, shared (`hold`) or `var`-exclusive. Move: ownership transfers at last use (`move`). Clone: `.clone()`, the only explicit duplicate ("copy" means only implicit duplication of plain scalar values). Capture: a non-escaping closure borrows, an escaping or `promise` closure moves in.

Apply when: naming a type, field, op, or diagnostic in ownership code, or writing docs. Do not reintroduce "lend", "borrow-returning function", "consume", or `.copy()`.
Evidence: [glossary](../../../documentation/glossary.md), `src/compiler/own/`, `src/compiler/syntax/`.
Verify: diagnostics and docs use only own/borrow/move/clone/capture (no "lend" or `.copy()`).
