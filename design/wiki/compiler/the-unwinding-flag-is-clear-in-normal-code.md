[Wiki](../index.md) › [Compiler and build](index.md)

# The unwinding flag is clear in normal code

Rule (2026-12-09): a function lowered from source runs with the task's unwinding flag clear until an instruction that can reach a cancellation point or a fault site, and again after a test of the flag passes. `mir_unwind_entries` and `mir_unwind_step` (`mir_module.c`) are the one statement of that rule: `opt_unwind_sites` folds tests with it, and the LLVM emitter writes `load` plus `llvm.assume` before a call to a function that can park and before a return, where the flag is known clear and LLVM cannot see that itself (`flag_is_clear`, `emit_func.c`). After LLVM inlines the callee, the test after the call folds on every path that posted no fault.

Where it does not hold: drop glue and `raw_scratch` functions can be entered with the flag set (an unwind exit drops locals without pausing), so they get no fact. A user `close` runs between `msrt_unwinding_pause` and `resume`, shielded, with the flag cleared; a cancel that arrives meanwhile is delivered when the shield exits, so the flag may be set after any drop. After `mir_expand`, a drop is a call and the analysis sees that; before it, `MOP_Drop` is not counted.

Two things LLVM needed besides the fact: the flag load carries its own TBAA tag and loads and stores through a MIR `ptr` carry `ms.memory`, so a pointer write is not a possible write of the flag; and the register-copy barrier (`asm "", "=r,0"`) is `memory(none)`, or every inlined callee that reads the flag clobbers it.

Verified (same machine, callgrind, against main): perf-counts total -2.0%; graph -6.3%, guard-iterchain -17.7%, lz -2.9%, guard-csvcells -3.8%. guard-http-request and guard-http-request-small move up to 8% between two runs of one binary; do not read them singly. `opt` from system LLVM 18 does not reproduce the bundled LLVM 23; link a driver against the bundled `libLLVM.so` instead.

Compile cost (2026-12-09, callgrind of `ms build` over the perf-counts programs, against main): each fact costs GVN, InstCombine and EarlyCSE time. A fact before every call cost +1.5% in total and +5% on guard-crypto. Skipping callees that cannot park, functions that cannot park, and blocks entered only by the clear edge of a flag test (`flag_tested_blocks`) leaves +1.08% in total (guard-crypto +3.5%, guard-regex +2.4%, guard-image +1.8%) with the same run-time counts. Dropping the return fact gives +0.46% but guard-resultvar runs 3.0% slower instead of 1.0%. Wall time of a `tools/ms1` build varies 5% between runs and cannot show a 1% change.

Limit: where a fast path and a path that may have set the flag merge inside the callee before it returns (a `push` that grows), the test after the call stays, 3 instructions per call.
