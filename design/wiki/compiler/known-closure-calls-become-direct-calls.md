[Wiki](../index.md) › [Compiler and build](index.md)

# Calls through a known closure become direct calls

- A closure built and called in one function is a local with one store (`opt/closure.ms`); its calls become direct `call`s, which the inliner takes. The environment is passed by address, so `var` parameters inline by aliasing the caller's local (`inline.ms`).
- After inlining, `opt/unwind.ms` makes the `unwinding` tests that no parking call can reach the constant false. It reads `MirModule.parks`; any module-building code (`optimize_mir`) must copy it, or every test stays.
- A stack-check wrapper `<name>` calls `<name>.body` as a `musttail` call, so fault traces show one frame; values returned through memory still use a plain call.
- Still missing: a closure passed to a callee (specialised copy of the callee) and map/filter/sum fusion. Together they are the rest of the `closures` kernel gap to C.
