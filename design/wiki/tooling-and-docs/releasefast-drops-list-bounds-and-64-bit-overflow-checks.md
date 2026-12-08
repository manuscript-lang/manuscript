# ReleaseFast drops list bounds checks and 64-bit overflow checks

`--build-type ReleaseFast` is Release with `BackendOptions.unchecked`, which sets `MirPipelineOptions.checks` false. `mir_expand` then leaves out the index branches and turns `Int`/`UInt64` `iadd.chk`, `isub.chk`, `imul.chk`, `ineg.chk` (and the `u` forms) into wrapping ops. LLVM and Cranelift share that one pass. Chinmay chose to drop overflow checks (2026-12-08).

- Sized integers (`Int8` to `UInt32`) keep their check: there is no op that wraps to a width. Division keeps its check.
- Measured 2026-12-08 on the perf suite (best of 7, 4 cores): interp 203 to 149 ms, lz 141 to 125, dispatch 276 to 253; the rest within noise.
- Still checked: division, null, `panic`, fixed-size C array indexes (lowering emits a plain branch to `msrt_panic`), and checks written by hand in the standard library (`CMemory.get`). Dropping those needs a marker the compiler can see; a hand-written `if ... { panic }` has none.
