[Wiki](../index.md) › [Compiler and build](index.md)

# A look is checked against its owner's block, not only at returns

Verified (2026-11-30): `src/compiler/own/look_stores.c` uses the lexical scope tree (`src/compiler/own/scopes.{h,c}`, covering all pattern forms, `match` arm payloads, `for`, and `if` bindings) and transitive mutable-alias links (`if var h = outer[0]?`, `var h = a.b`) so a look cannot outlive its owner's scope, survive across loop iterations that re-declare the owner, be stored into a parameter, be stored in a `Closeable` declared earlier in the same block (reverse drop order), or be captured by an escaping closure (`moves.c`).

Apply when: adding a storing container method, pattern binding form, mutable-alias construct, or look form; test with an outer holder, `if var` alias, destructuring, and earlier `Closeable`.
Evidence: `src/compiler/own/scopes.{h,c}`, `src/compiler/own/look_stores.c`, `tests/diagnostics/ownership/look-store-alias-destruct-and-close-order.ms`.
Verify: storing a look in an outer variable/list, through `if var`, from a destructured/`match` binding, or into an earlier `Closeable` fails `ms check`.
