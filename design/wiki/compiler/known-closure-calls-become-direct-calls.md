[Wiki](../index.md) › [Compiler and build](index.md)

# Calls through a known closure become direct calls

- A closure built and called in one function is a local with one store (`opt/closure.ms`); its calls become direct `call`s, which the inliner takes. The environment is passed by address, so `var` parameters inline by aliasing the caller's local (`inline.ms`).
- After inlining, `opt/unwind.ms` makes the `unwinding` tests that no parking call can reach the constant false. It reads `MirModule.parks`; any module-building code (`optimize_mir`) must copy it, or every test stays.
- A stack-check wrapper `<name>` calls `<name>.body` as a `musttail` call, so fault traces show one frame; values returned through memory still use a plain call.
- A known closure passed to a function that only calls it gives that call a private copy of the function (`specialise_closure_args`); the copy calls the body directly. It is named `<name>.spec<N>` and shows as `<name>` in traces.
- Still missing: map/filter/sum fusion, the rest of the `closures` kernel gap to C.
