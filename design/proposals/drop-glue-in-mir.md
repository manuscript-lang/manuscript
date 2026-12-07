# Drop and copy glue are ordinary MIR functions

* Status: **Proposed** (2026-12-03, Chinmay: "can we specify that in mir itself?")
* Authors: Claude
* Implementation: this PR (stage 1), later PRs for the rest
* Supersedes / Extracted from: `self-host-drops.md` stage 3 ("glue and descriptors through `shape.ms`")

## Summary

- Problem: `emit_llvm.ms` and `emit_cl` each write, by hand, how a type is dropped and copied (boxed optionals, boxed enums, records, enums, `Nullable`, `Result`, the `MsTypeDesc` drop and copy pointers). The two copies disagree today: Debug (Cranelift) frees nothing for records and enums. `type_needs_drop` guesses with a depth cutoff of 16, so a type nested deeper than that, or built through a cycle, leaks.
- Change: one MIR pass builds, once per type, a drop function and a copy function as ordinary MIR. Every `MOP_DROP` and `MOP_VALUE_COPY` becomes a call to them. Whether a type needs a drop is computed once per module, exactly. The backends lower plain MIR and contain no type walk.
- Decision requested: none. It follows Chinmay's direction that `compiler/flow` decides when a drop happens and must not care how.

## Motivation

`compiler/flow` and `compiler/own` decide when a value dies. Today how it dies is rewritten in each backend, in text IR for LLVM and in builder calls for Cranelift (about 600 lines in `emit_llvm.ms` lines 4427-4905, and a second, shorter and different one in `cl_inst.ms`). Two examples of what that costs:

- `type_needs_drop(module, ty, 0)` returns `false` past depth 16. A drop that is missing is a silent leak; a drop in one backend and not the other is a Debug and Release difference.
- A fix to the boxed-enum drop loop must be made twice, and a test only sees the backend it runs.

C `ms` already moved this into MIR (`design/proposals/mir-drop-glue.md`, stages 1 to 11). The self-hosted compiler repeats the mistake the C one fixed.

## Proposed solution

```text
// MIR of the drop for `type Tree { kids List[Tree], name String }`
fn drop.Tree(slot ptr Tree) Void {
  b0: f0 = field_addr slot, 0     // kids
      list_drop f0                // the runtime walks the items with Tree's descriptor
      f1 = field_addr slot, 1     // name
      str_drop f1
      ret
}
```

1. **Exact needs-drop** (`tools/ms1/mir/src/needs_drop.ms`). A type is an owner when it is a string, bytes, list, map, set, word record, boxed enum or boxed optional (promises, closures and interface values keep their current runtime paths; this work does not change what is freed), or when an owned field of it needs a drop. Build the type graph once (fields, payloads, `Nullable` and `Result` parts, skipping `field_looks`, `field_is_ptr` and interface views) and iterate "owner" from the base owners until nothing changes. That is exact for cycles and is a least fixed point over the type graph (a few rounds); there is no depth.
2. **Glue pass** (`tools/ms1/mir/src/glue.ms`), after the optimizer and before emit. It finds the demanded types (every `MOP_DROP`, `MOP_VALUE_COPY`, and every type a descriptor names, repeated until nothing new appears) and makes `drop.<ty>(slot)` and `copy.<ty>(src, dst)`, the exact shapes `MsTypeDesc` already holds. A `MOP_DROP` of a type that needs none is deleted; otherwise it becomes `MOP_CALL drop.<ty>(&local)`, with a flag test in front when the op carries a flag local. Flow is untouched.
3. **Pointers and function addresses.** A glue function takes `slot` as a pointer parameter (a new `MIR_TY_PTR`, a pointer word with a pointee type for `MOP_FIELD_ADDR`), and `MOP_FUNC_ADDR` yields a function's address. LLVM writes it as a constant in the descriptor; Cranelift needs a function relocation in `define_type_desc`, which today passes null drop and copy, so a `List[Struct]` is never dropped per item in Debug. Glue functions are made before descriptors are written; the pass repeats until no new type is demanded.
4. **Primitive ops, one runtime call each** (no logic in a backend): `MOP_PTR_LOAD`, `MOP_STR_DROP`, `MOP_BYTES_DROP`, `MOP_LIST_DROP`, `MOP_MAP_DROP`, `MOP_OBJ_DROP`, `MOP_BLOCK_FREE`, `MOP_ENUM_TAG_AT`, `MOP_ENUM_FIELD_ADDR` (the layout stays in `shape.ms`) and `MOP_TYPE_DESC`. The descriptor's drop and copy words name the MIR functions; the backends only write the table.
5. **Parking.** After the pass a drop is a call, so glue is marked as may park (it calls runtime code) and the pass runs after `unwind`, `strgrow`, `closure` and `dce`, which read `MOP_DROP`.
6. **Recursive data** keeps the loop along the last field (so a long list does not use the stack) as MIR blocks.
7. Delete from both backends: `type_needs_drop`, `struct_needs_drop`, `enum_needs_drop`, `emit_drop_slot`, `emit_drop_glue_funcs`, `emit_enum_copy`, `emit_option_copy`, and `emit_cl_drop_slot`. `MOP_VALUE_COPY` becomes a call, which also gives Debug a real copy.

## Fit with the language

No user-visible change. One owner, one drop where flow says, one copy only through `.clone()`.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/mir` | `needs_drop.ms`, `glue.ms`, new primitive ops, verifier knows glue | `mir_test.ms`: recursive, deep, mutually recursive types |
| `compiler/emit`, `compiler/emit_cl` | lower the primitive ops; delete the type walks | `emit_test.ms`, `emit_cl_test.ms` |
| `compiler/flow`, `compiler/own` | none (owned by the drops thread) | none |
| `tools/`, CI | self-hosted leak gate on both backends; ban raw `malloc` and `free` in emitted code | `make leak-check`, `repo-check` |

## Catching this class of mistake

- **One answer per type.** Both backends read the same function, so they cannot disagree.
- **Unique opcodes.** `mir_test.ms` fails when two `MOP_*` share a number (`MOP_VALUE_COPY` and `MOP_LIST_NEW_CAP` were both 140 on the drops branch; the second `if` in each backend never ran).
- **No raw allocator.** `repo-check` fails when `compiler/emit*` writes `malloc` or `free` into generated code; frees go through `MOP_BLOCK_FREE`.
- **Leak gate.** Programs built by the self-hosted compiler with drops on, in LLVM and Cranelift, run against the counting runtime and must end with zero live blocks.
- **Deep type test.** A type nested 40 deep and a mutually recursive pair must drop to zero live blocks.

## Alternatives considered

- **Do nothing:** every drop fix is written twice, and the depth cutoff leaks.
- **Raise the depth cutoff:** a guess; it only moves the failing size.
- **Share the Rust-style text generator between backends:** still a type walk in the backend, and LLVM text and Cranelift calls cannot share it.
- **Reference counts or runtime tags:** a different memory model; the language has one owner.

## Stages

1. Proposal, `needs_drop.ms` replacing both backends' walks, the opcode test, the raw-allocator lint.
2. Glue for records, enums, `Nullable` and `Result`; descriptors point at it; delete the LLVM glue.
3. Cranelift uses the same functions; delete `emit_cl_drop_slot`; leak gate on both backends.
4. Recursive loop, `MOP_VALUE_COPY` as a call.

Boundary with the drops thread: it keeps `compiler/flow`, `compiler/own` and the places `lower.ms` emits `MOP_DROP`. This work changes only what a `MOP_DROP` becomes after lowering.
