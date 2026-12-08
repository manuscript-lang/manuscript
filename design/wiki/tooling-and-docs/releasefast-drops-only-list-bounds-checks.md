# ReleaseFast drops list, bytes and string bounds checks, nothing else

`--build-type ReleaseFast` is Release with `BackendOptions.unchecked`, which sets `MirPipelineOptions.checks` false so `mir_expand` leaves out the index branches. LLVM and Cranelift share that one pass, so neither backend has its own switch.

- Measured 2026-12-08 on the perf suite (best of 7, 4 cores): only `interp` moved (201 to 159 ms). The rest was within noise, because the optimizer already proves most indexes. Do not expect a broad win.
- Still checked: integer overflow, division, null, `panic`, fixed-size C array indexes (lowering emits them as a plain branch to `msrt_panic`), and checks written by hand in the standard library (`CMemory.get`, `CMemory.set`). Dropping those needs a marker the compiler can see; a hand-written `if ... { panic }` has none.
- A program that would fault under Release reads or writes unchecked memory under ReleaseFast. The build-levels page says so.
