[Wiki](../index.md) › [Compiler and build](index.md)

# Checker-made nodes must not look like source: cleanup sits at the expression's end, runtime externs are `synthetic`

Verified: tooling reads an expression's type from the HIR nodes whose span covers it (`type_indexes`, last node wins, zero-width spans ignored). A discarded `promise(work)` is wrapped in a close, and when the close reused the call's span its `Void!` replaced `Promise[Int]` and the dropped-promise lint (MSL115) went blind (#7808). `emit_discard_close` now puts the close at the expression's end.

- A function the checker makes for a runtime call (`msrt_panic`) has `HirFunc.synthetic` set; its span is only the first call site. Tooling that lists declarations (`effects_project.mn`) skips it by that flag, never by an `msrt_` name (#7809).
- When adding a node the source did not write, give it no source span of its own (zero-width at the end of what it follows) or a flag, so span-keyed tooling cannot mistake it for a source expression.

Apply when: emitting cleanup, wrapper or runtime-call nodes in the checker, or reading HIR by span in tooling.
Evidence: `compiler/hir/src/check_state.mn` (`emit_discard_close`, `extern_runtime_call`), `lint_typed_test.mn`, `lint_project_test.mn`.
Verify: `mn test compiler/tooling` passes.
