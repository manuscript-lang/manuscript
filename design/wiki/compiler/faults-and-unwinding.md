[Wiki](../index.md) › [Compiler and build](index.md)

# Faults, traces and unwinding

- Decision: the user rejected per-call bookkeeping in generated code. A fault captures its frames where it is created and the process runs scope-end cleanups in reverse order before aborting. Frames are `file:line in function` with no column; a multi-line call reports its statement's first line, and a function's return-type position identifies its declaration, not a failing expression. Traces name a method `Type.name` (nullable receivers `nullable`) and stdlib frames `@std/...:<LINE>`. Verify: `make conform` fault-location cases; [call depth](../../../tests/lang/closures/call-depth.ms); [faults doc](../../../documentation/core-language/errors/faults.md).
- Verified: every function is `noinline` with `disable-tail-calls` (except `alwaysinline` helpers); fault tables carry only the MIR scope in a `.loc` column, so an LLVM-inlined callee or a call turned into a jump loses its caller's frame. MIR scopes record inlined chains. A/B on kernels showed noise only.
- Verified: native Windows is needed to prove unwind entry identity; cross-target object generation (ELF, Mach-O, COFF; x86-64 and ARM64) proves code generation, not native execution or ABI.
- Verified: a cancelled task sets the runtime's `unwinding` byte and unwind exits run scope cleanups. Drop glue entered by an unwind exit sees the flag set; a user `close` runs shielded between `msrt_unwinding_pause` and `resume`. The optimizer's flag-clear analysis is in [mir-optimizer.md](mir-optimizer.md).
- Verified: `List.set` and slot closes keep container and scratch storage valid across panics, so guarded-task unwinds never double-close.
- Verified: a stack-growth grow shim carries `Loc::NONE` and a cold block, or the overflow trace gains a frame ([mir-design.md](mir-design.md)).
- Verified: fault exit statuses are C-style (`src/abi/fault.h`); never write the literal `67`.
