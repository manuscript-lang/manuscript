[Wiki](../index.md) › [Language](index.md)

# Module-level constants are use-site evaluations, not stored values

Decision: Chinmay approved top-level `NAME := <constant expression>` (or `NAME T := <constant expression>`) so modules have no initialization order, no startup side effects, and no shared module state. Each use evaluates the initializer, so list and map constants produce fresh instances per use.

Apply when: changing top-level declarations, module symbol resolution, or formatter blank-line rules.
Evidence: [constants rules](../../../documentation/core-language/modules/declarations.md#constants), [constants fixture](../../../tests/lang/lists/constants.ms).
Verify: `ms run` on a module importing an exported constant from another module, local `:=` shadowing, and `A()` on a constant rejected.
