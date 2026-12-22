[Wiki](../index.md) › Compiler and build

# Compiler and build

Checking, ownership, MIR, optimizer, LLVM and Cranelift emission, build caches, and faults.

- [compiler-change-checklist.md](compiler-change-checklist.md): rules and checks for any change under `src/compiler/`.
- [checking.md](checking.md): checker soundness, shared flow analysis, synthetic nodes, names and literals.
- [ownership-moves-and-copies.md](ownership-moves-and-copies.md): one owner, moves over hidden copies, drop elaboration, per-module ownership.
- [ownership-views-and-borrows.md](ownership-views-and-borrows.md): views, borrowing natives, `get_or`, argument pinning.
- [a-borrow-result-is-an-address-read-from-the-signature.md](a-borrow-result-is-an-address-read-from-the-signature.md): `&T` results are addresses; readers, `ptr.of`, live cells.
- [a-stored-borrow-is-a-pointer-to-its-owner.md](a-stored-borrow-is-a-pointer-to-its-owner.md): `&T` in a type is `Ref[T]`, a pointer; holder rules; by-address lowering.
- [lowering-borrows-what-the-checker-already-holds-as-a-borrow.md](lowering-borrows-what-the-checker-already-holds-as-a-borrow.md): lowering reuses checker borrow facts.
- [mir-design.md](mir-design.md): language logic lives in MIR; glue, ops, layouts, evaluation order.
- [mir-optimizer.md](mir-optimizer.md): checked arithmetic, parallel passes, inlining, unwinding-flag facts.
- [runtime-fast-paths-are-generated-mir-with-a-runtime-twin.md](runtime-fast-paths-are-generated-mir-with-a-runtime-twin.md): MIR fast paths pruned in favor of LLVM + stdlib (`opt_strfuse.c` remains).
- [native-omissions-are-declared-in-the-standard-declaration.md](native-omissions-are-declared-in-the-standard-declaration.md): native facts live in the stdlib declaration.
- [llvm-backend.md](llvm-backend.md): pointers, wide values, frames, debug info, helper definitions.
- [a-held-parameter-must-travel-by-address.md](a-held-parameter-must-travel-by-address.md): wide-value hold rule and the main-CI sweep.
- [llvm-facts-need-pointer-provenance-and-tbaa-stays-coarse.md](llvm-facts-need-pointer-provenance-and-tbaa-stays-coarse.md): optimizer facts for LLVM.
- [llvm-resolves-interface-calls-from-vtables-it-can-read.md](llvm-resolves-interface-calls-from-vtables-it-can-read.md): devirtualization through readable vtables.
- [release-builds-keep-functions-internal-so-llvm-can-specialize-them.md](release-builds-keep-functions-internal-so-llvm-can-specialize-them.md): internal linkage in Release.
- [large-programs-compile-as-parallel-llvm-modules.md](large-programs-compile-as-parallel-llvm-modules.md): module splitting across cores.
- [cranelift-debug-backend.md](cranelift-debug-backend.md): Debug back end decisions and pitfalls.
- [c-abi.md](c-abi.md): C structs, pointers, variadics, extern types.
- [error-is-an-indirect-record-one-pointer-wide.md](error-is-an-indirect-record-one-pointer-wide.md): `Error` is inline (11 words; indirect rejected), slot pooling, park frames.
- [emitted-copies-are-moves-between-cells-each-one-audited.md](emitted-copies-are-moves-between-cells-each-one-audited.md): emitted copies as audited moves.
- [strings-and-collections-codegen.md](strings-and-collections-codegen.md): string layout, appends, joins, list pop.
- [concat-chains-become-one-join.md](concat-chains-become-one-join.md): concat chains fuse into one join.
- [a-dying-string-grows-in-place.md](a-dying-string-grows-in-place.md): `s = s + x` appends in place.
- [a-read-only-split-needs-no-heap-list.md](a-read-only-split-needs-no-heap-list.md): split views and loops without lists.
- [build-and-caching.md](build-and-caching.md): object loop, CGU keys, Debug units, cache lessons.
- [faults-and-unwinding.md](faults-and-unwinding.md): fault traces, inlining and unwinding.
- [compile-speed.md](compile-speed.md): linear passes, on-demand stdlib analysis, rejected shrinks.
- [simd-vectors-are-one-mir-type-with-two-shapes.md](simd-vectors-are-one-mir-type-with-two-shapes.md): `Simd[T, N]` as a vector leaf on LLVM and N scalar leaves on Cranelift.
- [lean-verification.md](lean-verification.md): Lean 4 verification backend invariants (`verify_lean_externs.c` lockstep, `lawOk`, field lenses, nested loop headers, `lean.yml`).
