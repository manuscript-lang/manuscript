[Wiki](../index.md) › [Compiler and build](index.md)

# A look is checked against its owner's block, not only at returns

Verified (2026-11-25, #6979): `src/compiler/own/look_stores.c` records per-block end offsets, binding uses, and stores of `&`-field `type` values (assignments, or `move` arguments alongside mutating calls) so a look cannot outlive its owner's block, survive across loop iterations that re-declare the owner, be stored into a parameter, or be captured by an escaping closure (`moves.c`).

Apply when: adding a storing container method or a new look form; test with a holder declared outside the owner's block.
Evidence: `src/compiler/own/look_stores.c`, `tests/lang/` (`look-*` fixtures).
Verify: storing a look in an outer variable/list or capturing it in an escaping closure fails `ms check`.
