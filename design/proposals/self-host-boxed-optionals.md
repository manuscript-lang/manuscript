# Boxed optionals in the self-hosted compiler

* Status: **Implemented** (2026-12-03). Matches the C representation (`mir_boxing_opt`); no language change.
* Authors: [Claude](https://claude.ai/code)
* Implementation: the PR that adds this file
* Supersedes / Extracted from: follows `self-host-recursive-enums.md`; layout follows `src/compiler/mir/mir_boxing.c`

## Summary

- Problem: `type Node { key Int; left, right Node? }` is stored inline by ms1, so the LLVM struct contains itself and the build fails.
- Change: find optionals that contain themselves by value (`Node?` inside `Node`) and store their payload in a heap block; the optional becomes one pointer, as in C.
- Decision requested: approve C's bare-pointer layout and the order of work.

## Motivation

```ms
type Node {
	key Int
	left, right Node?
}
```

`ms1 build bench/perf/suite/objgraph/main.ms` fails with `identified structure type 'struct.m0__Node' is recursive`. Linked lists, trees, ASTs and parsers all use this shape; C `ms` builds them.

## Proposed solution

- `boxed_opts(module)` (in `tools/ms1/mir/src/boxing.ms`, beside `boxed_enums`) answers, for each `T?`, whether `T?` contains itself by value. The walk is C's `contains_itself`: it follows struct fields, enum case fields and nullable payloads, and stops at a boxed enum or a boxed optional decided earlier. It does not follow results (ms1's `Walk.reaches` does, which is a divergence to remove here).
- A boxed `T?` is one pointer: null is absent, otherwise it points to a block holding the inline layout of `T`. This is C's layout, and the runtime already reads it (`MS_SHAPE_HEAP_PAYLOAD`, `src/abi/shape.h`), so shape tables, natives and both compilers agree.
- `wrap` allocates the block and stores the payload; `unwrap` loads it; `null` is the null pointer; `is_not_null` is a pointer compare. Drop glue drops the payload and frees the block when the pointer is not null.

## Detailed design

- **Analysis.** Stored once on `MirModule` (`boxed_opts`, the inner types) and read through `is_boxed_opt(module, ty)`. Like C, the answer for a cycle depends on visit order: for `A { b B? }` and `B { a A? }` exactly one optional is boxed (the search for `B?` reaches `A?`, which is already decided boxed, and stops). The test fixes the order to C's (types in id order) (ms1's order can differ from C's, which follows first use; the layout stays internal to a build).
- **Sites that change** (both backends; found by grepping every nullable payload build, read and pass):
  - LLVM `emit_llvm.ms`: `llvm_ty` (`shape.ms:169`), `MOP_NULL`, `MOP_NULLABLE_WRAP`, `MOP_IS_NOT_NULL`, `MOP_NULLABLE_UNWRAP`, `list.pop` (~1088), map get (~1330), native raw pairs and out-parameter loads (~2369, ~2441, ~2606), drop glue (~4189), and `shape.ms` `layout_of` and the optional descriptor (443, 698).
  - Cranelift: `cl_abi.ms` nullable layout and parameter/return kinds (320, 493, 536), `cl_inst.ms` wrap/unwrap (2338), `list.pop` (~1125), `MOP_MAP_GET` (~1437, which hands the runtime a slot to write the raw value into), and `cl_rt.ms` nullable returns.
  - One helper per backend (`opt_block_store`, `opt_block_load`) holds the allocate/store/load logic so each site calls it, not repeats it.
  - The self-hosted verifier (`mir/src/verify.ms`) must accept the type.
- **Map get and native results.** They write the raw value, so a boxed optional result gets its block allocated first and the runtime fills it, as C's `opt.some` does.
- **Mutation through the optional.** `self.left?.insert(key)` must run the method on the payload where it lies in the block (a pointer into the block, as C's `OptViewAt` does), not copy out and back, so borrows and captures taken during the call stay valid. Step one of the work is to read how `lower.ms` lowers `?.` on a field place and confirm this.
- **Copies.** A bitwise copy of a boxed optional shares its block. The language moves a value or requires a written clone, so a copy only reaches this point as a move; the fixture includes a struct copy through a clone and a move to prove it, and the PR states what ms1 does on each path it finds.
- **Unit tests.** `boxing_test.ms`: self cycle, mutual cycle (one boxed, in C's order), a cycle through an enum (the enum boxes, the optional does not), `Node??`, and non-cycles that stay inline.
- **Order of work.** Analysis and unit test; LLVM; shapes; drop glue; Cranelift; fixture `tests/lang/types/recursive-optional-boxed.ms` (tree and linked list, map get, `list.pop`, a native optional argument, a clone); objgraph builds.

## Fit with the language

- **Memory model:** the block has one owner, the optional that holds it; copies of the optional are the language's moves or written clones, so no block is shared.
- **Platforms:** `malloc` and `free` through the runtime, the same on all platforms.
- **Workarounds:** none.

## Measured benefit

Not measured yet. The aim is `bench/perf/suite/objgraph` building and matching C `ms` within noise; the numbers will go in the PR.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/mir/src/boxing.ms`, `mir.ms`, `lower.ms` | `boxed_opts`, module field | `boxing_test.ms` |
| `tools/ms1/emit/src/shape.ms`, `emit_llvm.ms` | layout, wrap, unwrap, drop | `emit_test.ms`, fixture |
| `tools/ms1/emit_cl/src/cl_abi.ms`, `cl_inst.ms` | layout, wrap, unwrap | fixture in Debug |

## Compatibility

Programs that built keep their layout; only optionals that contain themselves change, and those did not build before.

## Alternatives considered

- Do nothing: `objgraph`, linked lists and any parser keep failing to build.
- Keep the flag and store a pointer payload (`{ i1, ptr }`): fewer site changes were expected, but a review found the same sites change anyway, and it would differ from the runtime's `MS_SHAPE_HEAP_PAYLOAD` layout.
- Box the struct, not the optional: `Node` would become a reference everywhere, which changes copies and drops for every use of the type, not only the recursive field.
- Box at the field (`left` only): a local `Node?` and a list of `Node?` would still be inline and the cycle through other types would stay uncaught.

## Future directions

- Free the block when the last owner is dropped without a walk, once ownership drops land for every local.
- Share the analysis with the checker so a diagnostic can name the boxed field.
- Skip the allocation for a payload that is a boxed enum already (a pointer inside a pointer); not needed for correctness.
