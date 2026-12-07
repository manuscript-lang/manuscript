# Calls through known closures in the self-hosted compiler

* Status: **Proposed** (2026-12-03)
* Authors: [Claude](https://claude.ai/code)
* Implementation: the same-function case (#7877, `tools/ms1/opt/src/closure.ms`, `unwind.ms`), then closures passed to a function
* Direction: "the new compiler needs to be better organized and structured than c compiler" and "pretty much all the output needs to be as fast as previous" (Chinmay, 2026-12-03)

## Summary

- Problem: a call through a closure the same function built (`f := fn(x) => ...; f(i)`) stays an indirect call in ms1, with a heap environment and an `unwinding` test after it. C turns it into a direct call and inlines it (`opt_inline_closure.c`).
- Change: a pass in `compiler/opt` makes such calls direct, the inliner takes them from there, and a second pass removes the `unwinding` tests that inlining leaves behind.
- Measured: the `closures` kernel, 27.2M to 20.8M instructions (C: 10.3M). The rest of the gap is C's fusion of `map`/`filter`/`sum`, not calls.

## Motivation

- `bench/perf/kernels` `closures_20M`: ms1 27.2M instructions against C's 10.3M, same source, callgrind. The profile is one function: the call through `f` is a `call %fp(ptr %ep, ...)`, so LLVM cannot inline it, and every call is followed by a load and branch on the `unwinding` byte.
- ms1's MIR keeps locals in memory (`store l2, v5` / `load l2`), so the SSA tests C uses (a value that is a `closure.new`, or a copy of one) find nothing: the call's callee is a `load`.

## Detailed design

- **Known closure** (`closure.ms`): a local that is not a parameter, never has its address taken, and has exactly one store, of a `closure` instruction, always holds that closure. The language gives such a local one initialising store that reaches each load, so the load needs no dominance proof. A call whose callee is a load of that local, or the `closure` itself, is rewritten in place to a direct `call` of the lifted function.
- **Arguments**: the environment first when the closure has one, then the call's arguments. The rewrite is made only when the body takes exactly those, by count and type. The body takes its environment as a `var` parameter (by address), so the pass stores the environment in a fresh local and passes its address.
- **Inliner** (`inline.ms`): a `var` parameter whose argument is the address of a caller local is that local in the inlined body, as the pointer was in the call (`var_args_alias`, a local map in `clone_inst_into`). Locals the callee holds by pointer keep that flag in the caller. A `closure` instruction is now an edge of the call graph, so the lifted body is processed before its creator.
- **Backends**: a pointer-backed local takes the address of a local as its target, as it takes a borrowed field: the optimizer folds a read of that field into the address (`is_borrowed_field_get`, both emitters).
- **Unwinding tests** (`unwind.ms`, run after inlining): a test is the constant false when no call that may park or fault ran since the last test, on any path to it. Checked operations in this function's own code do not count: their trap leaves the function. Calls count by `MirModule.parks`, which the lowering takes from the ownership facts (`OwnResult.parks`); an unknown callee, an indirect call and any op not plainly local count too. This is `opt_unwind_sites.c`.
- **Stack-check wrapper**: a function whose frame is large moves to `<name>.body` behind a check named `<name>`. Inlining closures makes more frames large, so more functions split, and a fault trace then showed `main.body` and `main`. The check now calls its body as a tail call (`MirFunc.tail_callee`, `musttail` for values the registers carry), and the body shows under the check's name.
- **Closure passed to a function** (`specialise_closure_args`, before the call graph is built): a direct call that passes a known closure to a function that only calls that parameter (every read of it is the callee of a call, and it is never stored, addressed or dropped) gets a private copy of the function. In the copy the parameter holds the closure's environment (by address, as the body takes it), and each call of it is a direct call of the body, which then inlines. The copy is made once per function, parameter, body and environment type, at most 1500 instructions, and shows in fault traces under the original's name. This is what a sort generic over its comparator needs.
- **Not here**: loop fusion (`map`/`filter`/`sum` without the lists in between) and a closure that the callee passes on.

## Fit with the language

- **Memory model:** the environment is copied into a stack local; the heap block and the closure value become dead and the existing dead-code pass removes them. Nothing escapes: a closure that is also passed elsewhere keeps its heap environment.
- **Platforms:** LLVM IR only; Debug builds skip the optimizer.

## Alternatives considered

- Let LLVM resolve the call: the call goes through a `{fn, env}` pair loaded from an alloca; after `mem2reg` LLVM can see it, but ms1 emits the call before that, `noinline` is on every function (fault frames), and the inlined body would lose its scope in fault traces.
- SSA-style analysis as C does: needs MIR in SSA form; the single-store rule is the same fact for memory locals.

## Testing

- `tests/lang/closures/known-closure-called-directly.ms`: captures, a captured `var` written through, a plain closure, a closure in a loop; recorded with C `ms`.
- The run phase, before and after; fault trace fixtures (`seed-0049` shows the wrapper).
- Callgrind instruction counts for `closures`, `fib`, and the other kernels.
