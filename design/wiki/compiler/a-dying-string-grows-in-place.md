[Wiki](../index.md) › [Compiler and build](index.md)

# A dying string grows in place

`s = s + piece` and `s += piece` copied all of `s` each time (300k appends took 41 s). `opt_strfuse.c` lets the concat take `s` when the old value is dropped right after: the first operand is the only use of the load of `s`, followed in the same block by the unconditional drop with nothing between that names `s`, so the concat becomes an append (or `MR_STRING_JOIN_GROW` for a join) and the drop is removed. The runtime grows an owned block with spare room (logarithmic reallocations; see [strings-and-collections-codegen.md](strings-and-collections-codegen.md)) and joins when the string is inline, a view or a literal.

- The load may sit in an earlier block than the join (an f-string with calls splits blocks), but no block on a path between them may name `s`.
- A pointer-backed local qualifies only when it is a `var` parameter (the caller's string is unreachable meanwhile).
- Without drops the pass has nothing to remove and every overwritten string leaks.

Fixture: [appending grows in place](../../../tests/lang/strings/appending-to-a-string-grows-it-in-place.ms).
