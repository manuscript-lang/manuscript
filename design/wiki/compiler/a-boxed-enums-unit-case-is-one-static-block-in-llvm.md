# A boxed enum's unit case is one static block in LLVM

In the LLVM backend a case of a boxed enum with no fields is a static block (`@.enum_unit.<E>.<C>`), and the drop leaves it alone. The copy allocated a fresh block for it, which nothing freed: `a.clone()` of a chain ending in `End` leaked one block per copy (counting runtime, `MS_DROPS=1`: 2 live blocks, now 0). The copy now shares the static block.

- Cranelift differs: it allocates a block for every boxed case, unit ones too, and its drop frees every non-null block. The two backends do not share a representation until drop glue is MIR (`design/proposals/drop-glue-in-mir.md`).
- Unconfirmed: with `MS_DROPS=1` a Debug (Cranelift) build of `Link(1, Link(2, End))` prints its result and then hangs at exit inside mimalloc's page collection, which points at a bad free in the Cranelift glue.
- Test: `emit_test.mn` ("a copy of a boxed enum's case with no fields shares the static block").
