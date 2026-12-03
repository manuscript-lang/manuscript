# Runtime scalar operations are MIR instructions, not calls

The runtime headers mark the one-instruction functions with `/* ms-op: <symbol> <op> */` (`msrt_bits_bit_xor xor`); `native_ops()` lists them. The C compiler lowers them to its own ops. ms1 left every `bit_xor`, `shift_left`, `rotate_right`, `count_ones`, `wrapping_add`, `sqrt` and `floor` as a real call into the runtime, which made the hand-written hashing program 30x slower than C.

`scalar_ops.ms` maps each annotated symbol that has an instruction (`MOP_BIT_*`, `MOP_WRAP_*`, `MOP_FABS`..`MOP_FTRUNC`, numbered 115 to 133) to it; `lower.ms` replaces the call when the operand and result types fit (Int for the bit and wrapping ops, Float64 for the float ones). The shift count is already checked by the `@std/math` wrapper, so LLVM masks it with `and 63` and Cranelift's shifts take it modulo the width. Fixture: `tests/lang/numbers/runtime-scalar-ops-are-single-instructions.ms` (edge values, Release and Debug agree with C `ms`). Not yet ported: the other `ms-op` entries (`icompare`, `isign`, `iabs`, `widen`, `narrow`, `to_float`, the `Float32` and bit-cast ones, `list_len`); add them the same way.

A float literal without a point (`1e300`) was written to the IR verbatim and failed to parse; `llvm_float_text` adds the `.0`.
