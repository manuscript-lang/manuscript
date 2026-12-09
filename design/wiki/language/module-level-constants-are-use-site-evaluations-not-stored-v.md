[Wiki](../index.md) › [Language](index.md)

# Module-level constants have no init order; collections are static data

Decision: Chinmay approved top-level `NAME := <constant expression>` (or `NAME T := <constant expression>`) so modules have no initialization order, no startup side effects, and no shared module state. Update (2026-12-09, Chinmay: "go with Fable's recommendation", issue 8637): a list or map of literals (Int, Float, Bool, String, nested lists, maps with Int or String keys) is laid out once as read-only data (`MOP_ConstView`, `lower_const.c`, `mir_data.c`); reads borrow it, and an owner that takes it gets a `clone`, so each owning use is still a fresh instance. Operators (Int arithmetic, bit and shift operators where the run time would not fault; Float arithmetic), string `+`, f-text holes of constant String, Int or Bool, and repeated map keys are folded. Optionals and payloadless cases inside collections are static too. Other initializers (an operation that would fault, a case with a payload) are still evaluated per use; widen the recipe in `lower_const.c` rather than special-casing a shape. A map key that is not Int or String needs its hash added to `const_map`.

Static data bytes at a relocated word must be zero (`write_leaves`): LLVM ignores them, but Cranelift reads the addend from the bytes on Mach-O and COFF, so heap garbage there crashed only macOS and Windows Debug runs.

Apply when: changing top-level declarations, module symbol resolution, or formatter blank-line rules.
Evidence: [constants rules](../../../documentation/core-language/modules/declarations.md#constants), [constants fixture](../../../tests/lang/lists/constants.ms).
Verify: `ms run` on a module importing an exported constant from another module, local `:=` shadowing, and `A()` on a constant rejected.
