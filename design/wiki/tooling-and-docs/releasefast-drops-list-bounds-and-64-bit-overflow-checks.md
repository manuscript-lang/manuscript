# ReleaseFast drops list bounds checks and 64-bit overflow checks

`--build-type ReleaseFast` is Release with `BackendOptions.unchecked`, which sets `MirPipelineOptions.checks` false. `mir_expand` then leaves out the index branches and turns `Int`/`UInt64` `iadd.chk`, `isub.chk`, `imul.chk`, `ineg.chk` (and the `u` forms) into wrapping ops. LLVM and Cranelift share that one pass. Chinmay chose to drop overflow checks (2026-12-08).

- Sized integers (`Int8` to `UInt32`) keep their check: there is no op that wraps to a width. Division keeps its check.
- Measured 2026-12-08 on the perf suite (best of 7, 4 cores): interp 203 to 149 ms, lz 141 to 125, dispatch 276 to 253; the rest within noise.
- `bounds.chk index, length` is the one MIR op for every other index check: `CMemory[T]` (`memory[i]`, `get`, `set` are bodiless in `c.ms`, lowered by `fn_c_memory_get/set`) and fixed-size C arrays. `mir_expand` turns it into the compare and fault, or into nothing when checks are off. A check written by hand with `if ... { panic }` would not vanish, so do not write one for an index: lower to `bounds.chk`.
- Still checked: division, null, `panic`.
