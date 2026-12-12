# Explicit SIMD vectors: `Simd[T, N]`

* Status: **Implemented** (2026-12-12)
* Authors: [chinmaymk](https://github.com/chinmaymk)
* Implementation: the PR that adds this file
* Direction: "lets add support this" (Chinmay, 2026-12-12): a built-in vector type lowered to LLVM `<N x T>` with `+`, `-`, `min`, `max`, `==`, `select`, `splat`, `load` and `store`, so a 16-lane Levenshtein kernel can be written in pure `.ms`. Layer 1 (target CPU flag, auto-vectorization) is a separate thread.

## Summary

- Problem: a kernel that needs 16 lanes of `Int16` min and add cannot be written in `.ms`; LLVM only auto-vectorizes simple list loops.
- Change: a built-in `Simd[T, N]` value type with lane-wise methods, masks, `select`, and `load` and `store` on `List`.
- Decision requested: none; ships with the PR.

## Motivation

The 16-candidate Levenshtein kernel in `bench/perf/simd/main.ms` has the same recurrence as the scalar one, but one step is a handful of vector instructions. Measured (Release, 2000 rounds of 16 pairs of 64 characters): scalar `.ms` 322 ms, scalar C `-O3` 145 ms, `Simd[Int16, 16]` 19 ms (`bench/perf/simd/README.md`). Nothing in the language can express this today, and an `extern fn` to intrinsics would not cross Cranelift or give LLVM the types it needs.

## Proposed solution

```ms
a := Simd[Int16, 16](fill: 3)
b := Simd[Int16, 16](fill: 4)
smaller := a.less_lanes(b)             // Simd[Bool, 16]
best := a.select(smaller, b).min(b)    // lane i of a where smaller, else b
v Simd[Int16, 16] := scores.load(32)   // 16 elements from index 32
scores.store(0, best)
```

A `Simd` is plain data, like a number: it copies and passes by value. `a + b` and `a < b` are the same operations as `a.add(b)` and `a.less_lanes(b)`; a comparison gives the mask, so `if a == b` is a type error and `(a == b).all()` says what it means.

## Detailed design

- **Type.** `Simd[T, N]` parses through the `Array[T, N]` path (a `simd` flag on `MsTypeRef`) and resolves to builtin `Simd`. `T` is a number type or `Bool`, `N` is a power of two from 2 to 64, at most 512 bits (`simd_shape_ok`, `check/resolve.c`); otherwise `Simd[T, N] holds N lanes of a number or Bool type, ...`. It is Clonable and Data, not Equal, Hashable or Comparable. It is rejected in `extern fn` signatures by the existing native-boundary rule.
- **Methods.** Declared in `core/intrinsics.ms` as `fn Simd[T, N].name()` with `{ ... }` native bodies, `T` bounded by type sets (`SimdNumber`, `SimdBits`, `SimdFloat`): `add subtract multiply min max divide negate bit_and bit_or bit_xor bit_not equal_lanes not_equal_lanes less_lanes less_equal_lanes greater_lanes greater_equal_lanes select any all lane`. `Simd[T, N](fill: x)` reuses the `Array(fill:)` call form. `List[T].load(i UInt) Simd[T, N]` and `var List[T].store(i UInt, lanes)` are in `collections.ms`; `N` is inferred from the expected type or the argument.
- **Semantics.** Integer lanes wrap and never fault. `min` and `max` follow the lane's signedness. `lane(i)` and `load`/`store` are bounds-checked (`i < N`; `index + N <= length`) with the existing fault. Float lanes follow the scalar `Float`/`Float32` rules.
- **MIR.** One type `MK_VEC` and eight ops: `VecSplat VecBin VecCmp VecSelect VecLoad VecStore VecLane VecReduce`. `lower/lower_simd.c` chooses the signed or unsigned min, max and compare, and emits the bounds checks, so the backends only translate.
- **LLVM.** One vector leaf `<N x T>`. Vector loads and stores are `align 1` (a list element is only element-aligned). `Bool` lanes are `<N x i1>` in registers and `<N x i8>` in memory. `any` and `all` bitcast the mask to `iN` and compare.
- **Cranelift.** The C API has no vector types, so a Debug module sets `scalar_vectors` and a vector is N scalar leaves (`vec_shape`); `emit_cl/cl_vec.c` applies each op per lane. Debug and Release print the same results (`tests/lang/types/simd-lanes.ms` runs in both).
- **Operators.** `+ - * /`, `& | ^` and `== != < <= > >=` on two vectors of one type (`simd_operator`, `check/exprs_ops.c`); lowering reuses the method lowering (`fn_simd_operator`). Comparisons type as `Simd[Bool, N]`. Unary `-` is `negate`, `~` and `not` are `bit_not`. An operator accepts exactly the lane types of its method (the checker looks the method up, so the type sets in `intrinsics.ms` are the only rule); `1 + a`, `a % a` and shifts are diagnostics.
- **Not in this change.** Shifts, horizontal sums, explicit method type arguments (`xs.load[16](i)` parses as indexing, so `N` comes from the type), a target-CPU option (layer 1, other thread), and FFI vector ABI.

## Fit with the language

- **Memory model:** plain data; no owner, no hidden copy.
- **Agent ergonomics:** shape errors name the rule; `ms search Simd` shows each method; `cannot infer type argument N for xs.load` says to type the result.
- **Names and syntax:** `Simd[T, N]` mirrors `Array[T, N]`; no new keyword.
- **Platforms:** one lowering; LLVM picks the instructions per target (SSE2 `paddw`, `pminsw`, `pcmpeqw` on the default x86-64 target, checked in the Release binary).

## Measured benefit

`bench/perf/simd/README.md`: 16.6x over the scalar `.ms` twin and 7.5x over scalar C at `-O3`, same checksum.

## Alternatives considered

- **Named types (`Int16x16`).** One type per width and lane count multiplies the stdlib; one generic type does not.
- **`==` as whole-vector equality.** Would hide the mask; lane-wise `==` that gives a mask is loud when misused as a `Bool`.
- **Fall back to scalar loops on LLVM too.** Loses the point: LLVM must see `<N x T>`.
- **`extern fn` intrinsics.** Needs C-ABI vectors and does not work on Cranelift.

## Open questions

- Shifts and horizontal reductions (`vector.reduce.*`) are follow-ups.
- AVX2/NEON-width code needs the target-CPU option from layer 1.
