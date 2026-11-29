[Wiki](../index.md) › [Language](index.md)

# Type aliases are transparent and resolved in the checker

Decision (Chinmay, 2026-11-11): `type Name[T] = Type` defines a transparent alias (no new nominal type), expanded in `src/compiler/check/resolve.c` and checked for exposed private types and cycles.

Type sets (`type Number = Int | Float`) are bound-only unions: the checker admits members, `numeric()` accepts sets whose members are all numeric, and integer literals take the parameter's type. A method declared on a type-set receiver (`fn Ordered.min(other Self) Self`) expands into one receiver method per member with fresh AST node ids; the set must be declared in the same module, and nested sets are not flattened.

Apply when: adding a declaration kind or changing alias/type-set resolution.
Evidence: `src/compiler/check/resolve.c`, [accept fixture](../../../tests/lang/aliasing/type-alias.ms), [proposal](../../proposals/type-sets.md).
Verify: a cycle (`type A = B`, `type B = A`) reports once; `Rows` and `List[Row]` are interchangeable.
