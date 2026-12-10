[Wiki](../index.md) › [Language](index.md)

# Ownership vocabulary and moves

- Decision (2026-11-03): docs, diagnostics and code use five words: own, borrow (shared `hold` or `var`-exclusive), move (`move`, at last use), clone (`.clone()`, the only explicit duplicate; "copy" means implicit scalar duplication), capture (non-escaping closure borrows; escaping or `promise` closure moves). Never "lend", "consume" or `.copy()`. [glossary](../../../documentation/glossary.md)
- Decision (2026-12-07): destructuring, pipes and `range_by` are cut. To split a record holding several resources, pass it to a `move` function that hands each field on in one call at its last use (`tests/lang/stdlib/chat-room.ms`). Verified failure in C `ms`: moving two fields one after another out of a `var` holder crashes at run time (the refilled field is an uninitialized slot closed at scope end). Open: fix it; then add a fixture for sequential field moves, never delete one to hide the crash.
- See [a signature states how each parameter is treated](a-signature-states-how-each-parameter-is-treated.md) for `move`, `hold`, `&T` and callback rules, and [method values and views](types-and-generics.md).
