# Recursive enums in the self-hosted compiler

* Status: **Proposed** (2026-12-03). Matches the C representation; no language change.
* Authors: Claude
* Implementation: not yet implemented
* Supersedes / Extracted from: stage 2 of `self-hosting.md`; layout follows `src/compiler/mir/mir_boxing.c`

## Summary

- Problem: ms1 lays an enum out inline, so `enum Tree { Leaf, Node(left, right Tree) }` is an LLVM type that contains itself and `bench/perf/kernels` does not build.
- Change: find enums that contain themselves by value and make each one a single pointer to a heap block, as C `ms` does.
- Decision requested: approve the representation and the order of work (analysis, LLVM, runtime shape, drop glue, Cranelift).

## Motivation

```ms
enum Tree {
	Leaf
	Node(left, right Tree)
}
```

`ms1 build bench/perf/kernels/ms/src/main.ms` fails: `identified structure type 'enum.m0__Tree' is recursive`. The kernels file has three such enums (`Tree`, `Op`, `Expr`). Any parser or interpreter written in Manuscript has one.

## Proposed solution

No source change. The checker and HIR keep treating the enum as a value. Only the machine layout of a recursive enum changes:

| | Inline (today, all enums) | Boxed (recursive enums) |
| --- | --- | --- |
| LLVM type | `%enum.T = { i64, f0, f1, ... }` | `ptr` to a block with that struct type |
| Value in a slot or register | the aggregate | the pointer |
| Move | bitwise copy | pointer copy |
| Drop | drop each field of the live case | drop each field, then free the block |

This is the C choice (`MIR_ALT_BOXED`, `MS_SHAPE_BOXED`). Moves stay pointer-sized, which is why the whole enum is boxed and not only its recursive fields: a field read stays a plain load and a moved child is the same pointer.

## Detailed design

### 1. Which enums are boxed

`MirEnum` gets `boxed Bool`. A new `tools/ms1/mir/src/boxing.ms` sets it once, after lowering has built `module.enums`, with the C rule (`mir_boxing.c`):

- An enum is boxed when it reaches itself by value through its case fields. The walk passes through records, optionals, results and other enums, and stops at lists, maps, strings, functions and interfaces (they hold their own storage).
- Another boxed enum is one pointer, so the walk stops there. A provisional answer is stored while an enum is being decided so mutual recursion terminates, and a depth limit turns a pathological type into an error, not a hang.
- Linear in the type graph: each enum is decided once and memoized.

### 2. LLVM emit (`compiler/emit`)

- `llvm_ty` returns `ptr` for a boxed enum (`shape.ms`). Allocas, parameters, returns and aggregates built from it follow without change.
- `MOP_ENUM_INIT`: `call ptr @malloc(sizeof %enum.T)`, store the tag and fields into the block, result is the pointer. A case without fields points at one static block per case (as C does), so building `Leaf` allocates nothing; drop skips the free for a static block (tag-only cases are never freed).
- `MOP_ENUM_TAG` and `MOP_ENUM_FIELD`: `getelementptr` into the block and `load`. These three ops use `insertvalue` and `extractvalue` today, so they change; `llvm_ty` alone does not reach them. Enum compare and hash emission are checked too.
- The block holds every case's fields, as the inline enum does (a flat struct, not a union).
- `%enum.T` stays declared as the block type, so type sizes in descriptors still come from it.

### 3. Runtime shape and descriptors

- `shape.ms` sets `MS_SHAPE_BOXED` on the shape of a boxed enum, `size` of the pointer (8), and `value` the size of the block, as `src/abi/shape.h` specifies. Equality, hashing, text and JSON then work through the existing runtime walkers.
- `layout_of` for a boxed enum is 8 bytes, align 8.
- The type descriptor of a boxed enum has pointer size: `@.desc_enum.N` computes its size from a `getelementptr` on `%enum` today and becomes 8.

### 4. Drop glue (needs review by the drops thread)

`@.drop_enum.N(ptr %slot)` for a boxed enum loads the block pointer from the slot, returns when it is null (a moved-out or zeroed slot), switches on the tag, drops the live fields, and calls `free` on the block. A recursive field is a slot holding a boxed pointer, so the same function runs on it: depth is the depth of the value, as in C. C drops a boxed enum iteratively along its last recursive field (`mir_glue_alt.c`, `looped`), so a long list-shaped value does not overflow the stack. The glue does the same: a loop on the tail field, recursion only for the other fields.

Ownership facts do not change: `compiler/own` still sees an enum value; `MOP_DROP` of a boxed enum calls the glue above.

### 5. Cranelift (`compiler/emit_cl`)

Enum values are already pointers to stack memory there (`ENUM_INIT` fills a slot from `zero_val`; TAG and FIELD read through the pointer). A boxed enum differs in two places, and `store_val` and `load_val` must tell an enum value from an enum slot: `ENUM_INIT` allocates the block with `malloc` instead of a stack slot, and `type_layout` gives it a pointer-sized slot, so `store_val` and `load_val` copy the pointer and not the aggregate. `cl_abi.ms` passes it as one pointer.

### 6. Edge cases

- A boxed enum inside a list, map, record or optional: the slot is a pointer, so the container shapes follow from `layout_of`.
- Zeroed default (`type.fill`, blank put-back): null pointer, handled by the null check in drop.
- Copy: no implicit copy exists (`.clone()` is explicit); clone goes through the runtime shape walker, which allocates a new block for a boxed shape.
- `is_json_tree`: `JsonValue` is not recursive through an enum field (its payloads are a list and a map), so it stays inline.
- Optionals and records: C also boxes `type Node { next Node? }` (`mir_boxing_opt`). That is the same bug for records and is a second step after enums, in the same analysis; this proposal covers enums, and the analysis is written to answer for optionals too.
- Mutual recursion (`enum A { X(B) }`, `enum B { Y(A) }`): both are boxed by the cycle rule.

## Fit with the language

- **Memory model:** unchanged. One owner; the block is owned by the value and freed by its drop.
- **Agent ergonomics:** none visible: no new syntax, diagnostics or flags.
- **Platforms:** `malloc` and `free` exist on all six platforms; both back ends change together.

## Measured benefit

Not a performance change. Success is that `bench/perf/kernels` builds and prints the same checksums as the C `ms` build in Release and Debug. A dated entry in `bench/perf/results.md` compares speed with C, Rust and Go afterwards.

## Alternatives considered

- Box only the recursive fields (`Node(left Box, right Box)`): the enum stays a value, but every read of a field copies out of a box and ownership of the block becomes per-field. More code in lowering and ownership, and it departs from C.
- Make every enum boxed: simplest, but allocates for `Option`-like enums, which regresses speed for no gain.
- Reject recursive enums with a diagnostic: C accepts them, and the kernels need them.

## Testing

- `compiler/mir` unit tests for the analysis: self-recursive, mutually recursive, recursion through an optional or record, and a non-recursive enum that stays inline.
- Conformance `run` fixtures that build recursive enums (the conformance corpus already holds some) against `ms1`.
- `bench/perf/kernels` and `bench/perf/competence` build and check their checksums, Release and Debug.
- Leak check (`tools/leak-check.ms`) on a program that builds and drops a deep tree.

## Open questions

- `opt/src/forward.ms` folds TAG and FIELD of ENUM_INIT. That stays valid while a boxed block is never mutated or aliased after init; enum fields are immutable here, and the optimizer must keep treating the init as an immutable aggregate.

## Review

A skeptical review (2026-12-03) found: the payloadless static block, iterative tail drop, the insertvalue sites, the Cranelift value/slot split, the descriptor size, and the optional and record gap. All are applied above. Tests also cover `emit_test.ms` and `shape_test.ms`.
