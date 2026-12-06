[Wiki](../index.md) › [Compiler and build](index.md)

# Calls through a known closure become direct calls

- A closure built and called in one function is a local with one store (`opt/closure.mn`); its calls become direct `call`s, which the inliner takes. The environment is passed by address, so `var` parameters inline by aliasing the caller's local (`inline.mn`).
- After inlining, `opt/unwind.mn` makes the `unwinding` tests that no parking call can reach the constant false. It reads `MirModule.parks`; any module-building code (`optimize_mir`) must copy it, or every test stays.
- A stack-check wrapper `<name>` calls `<name>.body` as a `musttail` call, so fault traces show one frame; values returned through memory still use a plain call.
- A known closure passed to a function that only calls it gives that call a private copy of the function (`specialise_closure_args`); the copy calls the body directly. It is named `<name>.spec<N>` and shows as `<name>` in traces.
- `map`/`filter`/`sum` fusion is its own pass: [a list read once fuses](a-list-read-once-fuses-into-its-builder-loop.md).
- An inlined call's own unwind exit (a block marked `leaves`) jumps to the call site's leave block instead of falling to the test after the call; otherwise the join keeps that test on the normal path (fib: +20% time). The header-pointer load of the `unwinding` byte is `!invariant.load`, as C's.
- A closure with no captures still has a lifted body that takes an integer environment first, by address. Calls through it pass a zero for that (`takes_dummy_env`); before, such calls never became direct and so never inlined.
