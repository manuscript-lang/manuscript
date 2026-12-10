[Wiki](../index.md) › [Language](index.md)

# Module-level constants have no init order; collections are static data

Decision: Chinmay approved top-level `NAME := <constant expression>` (or `NAME T := ...`) so modules have no initialization order, no startup side effects and no shared module state. Update (2026-12-09, issue 8637): a list or map of literals (Int, Float, Bool, String, nested lists, maps with Int or String keys) is laid out once as read-only data (`MOP_ConstView`, `lower_const.c`, `mir_data.c`); reads borrow it and an owner gets a `clone`, so each owning use is a fresh instance. Int/Float arithmetic that cannot fault, bit and shift operators, string `+`, constant f-text holes and repeated map keys are folded; optionals and payloadless cases in collections are static. Other initializers (a faulting operation, a case with payload) are evaluated per use: widen the recipe in `lower_const.c` instead of special-casing a shape. A non-Int/String map key needs its hash added to `const_map`.

Failure mechanism: static data bytes at a relocated word must be zero (`write_leaves`); LLVM ignores them but Cranelift reads the addend from the bytes on Mach-O and COFF, so heap garbage crashed only macOS and Windows Debug runs.

Evidence: [constants rules](../../../documentation/core-language/modules/declarations.md#constants), [fixture](../../../tests/lang/lists/constants.ms).
Verify: an exported constant imports across modules, local `:=` shadows, and `A()` on a constant is rejected.
