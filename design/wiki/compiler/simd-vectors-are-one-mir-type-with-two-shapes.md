[Wiki](../index.md) › [Compiler and build](index.md)

# Simd vectors are one MIR type with two shapes

- Verified (2026-12-12): `Simd[T, N]` is the MIR type `MK_VEC` (elem, lane count). LLVM holds it as one vector leaf (`<N x T>`, `emit_vec.c`). Cranelift's C API has no vector types, so `ms_backend_passes` sets `MirModule.scalar_vectors` and `vec_shape` (`mir_layout.c`) gives the value N scalar leaves; `emit_cl/cl_vec.c` runs each op lane by lane. The ops (`VecSplat`, `VecBin`, `VecCmp`, `VecSelect`, `VecLoad`, `VecStore`, `VecLane`, `VecReduce`) are decided once in `lower/lower_simd.c`; neither backend decides signedness or bounds again. Evidence: [proposal](../../proposals/simd-vectors.md), `tests/lang/types/simd-lanes.ms`, `bench/perf/simd/README.md`.
- Verified: vector memory is `align 1` and `Bool` lanes are `<N x i1>` in registers but `<N x i8>` in memory; narrow integer lanes keep the register convention (held sign- or zero-extended in i64) in the scalarized shape, so `cl_vec.c` re-extends after add, subtract and multiply.
- Verified: the type has no `Equal` or `Comparable`; the generic equality lowering emits one `icmp` per leaf and produced `<4 x i1>` where `i1` was expected. Compare with `equal_lanes` and reduce with `all()`.
- Pitfall (verified): the built-in `Simd` has no declaration to take type parameters from, so its methods live in `core/intrinsics.ms` as `fn Simd[T, N].name()` and `add_simd_block` (`check/methods.c`) makes fresh variables for the receiver. Those receiver sites must be pushed into `type_refs` by hand or `lsp_sweep` reports identifiers without hover.
- Pitfall: a stdlib `.ms` file that fails to parse makes `std_index_gen` fail at `generated/std_bodies.c`, and `cmake --build --preset ci --target ms` can silently leave the old `ms`. Build the whole preset and grep for `FAILED`.
- Pitfall: new stdlib declarations go at the end of a file; `tests/lsp/stdlib_bodies/expected.jsonl` records line numbers.
