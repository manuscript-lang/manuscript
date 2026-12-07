# Shape tables in the self-hosted LLVM emitter

* Status: **Proposed** (2026-12-02, checked at `7b31e6b3`)
* Authors: Claude
* Implementation: not yet implemented
* Supersedes / Extracted from: stage 3 of `self-hosting.md`

## Summary

- Problem: ms1 cannot link a program that calls `json.decode` or `json.stringify`, so ms1 cannot build ms2.
- Change: the self-hosted emitter writes a shape table for the type each such native receives, describing its own LLVM layout.
- Decision requested: approve describing the self-host layout instead of copying the C flattened-leaf layout.

## Motivation

Building the CLI with ms1 fails at link time:

```
ms1 build cli/src/main.ms --build-type Release -o ms2 ...
ld.lld: error: undefined symbol: msstd_json_decode__M10002
ld.lld: error: undefined symbol: msstd_json_stringify
```

The CLI reaches `msstd_json_decode` for 10 types and `msstd_json_stringify` for 2. Both natives take a hidden first argument, a shape table (`src/abi/shape.h`), that the runtime walks to read or build a value of any type. C `ms` emits it in `src/compiler/mir/mir_shape_table.c`; the self-hosted emitter (`tools/ms1/emit/src/emit_llvm.ms`) has no equivalent. The same gap blocks `test_repr` and the `value_*` natives. Without this, the fixed point (ms1 to ms2 to ms3) cannot be reached.

## Proposed solution

For each distinct type `T` passed to a shape native, emit one `%MsShapeTable` constant: a byte image (header, shapes, members, names) plus a hooks array. The image describes the layout ms1 itself gives `T` in LLVM, so the runtime reads and writes ms1 values in place.

```ms
type Cfg { name String, ports List[Int], tag Tag? }
// json.decode[Cfg](text)  -->  msstd_json_decode(@.shape.7, text, ...)
```

C `ms` instead flattens every value into scalar leaves, so its image has per-leaf offsets and EMBEDDED shapes. ms1 keeps LLVM aggregates, so a record is a plain RECORD with natural field offsets and none of that machinery is needed.

## Detailed design

- **Layout** (new `tools/ms1/emit/src/shape.ms`): `size_align(module, ty)` computes LLVM's natural layout for the types `llvm_ty` produces: scalars at their width, `Bool` as 1, `%MsString` 16/8, `%MsList` 24/8, `%MsMap` 56/8, a struct as fields in order, a nullable `{i1, T}` with `T` at `align_up(1, align(T))`, an enum as `{i64 tag, flat fields...}`, a closure 16/8. A test compares the result with LLVM's own `getelementptr` size for every type kind.
- **Shapes** (`shape_of`, memoized by type id): Int/UInt/Float/Bool/String/Bytes map to their kinds; `List`, `Map`, `Set` to LIST/MAP/SET with `elem`/`value`; `T?` to OPTIONAL with a presence byte at 0 and the payload at `extra`; a struct to RECORD with one member per field (name, shape, offset); an enum to ALTERNATIVE with `extra` 0, one case member per case with its tag value and payload members whose offsets come from the LLVM layout of `{i64, flat fields...}` (never from the flat index); an unknown tag falls to case 0 in the runtime, as in C; a `Result` (ms1 lays it out as `{i1, ok, %MsString}`, which no shape kind reads) to OPAQUE, so a decode or encode of one reports a type error instead of misreading padding; closures and promises to FUNCTION and OBJECT. Recursive types use the `BOXED` flag only where ms1 already boxes them; today none do, so a recursive type is a diagnostic ("recursive type needs a box").
- **Enum tag width:** the runtime reads the tag as `int64` at `extra`. ms1's enum tag becomes `i64` (`insertvalue i64`, and `trunc` after `extractvalue` for `MOP_ENUM_TAG`, whose MIR type stays `Int32`). Enums whose payload is all 4-byte or smaller grow (`{i32,i32}` 8 to 16 bytes); the layout test reports every enum's size before and after, and the Release RSS and size benchmarks in `bench/perf/` are rerun. `emit_cl` keeps `i32`, so Debug and Release lay enums out differently until the Cranelift thread adopts the same tag; shape tables are per backend, so each backend's table matches its own layout.
- **Names:** `MirStruct` gains `field_names`; `MirEnum` gains `case_names` and `flat_field_names`, filled in `lower_hir` from `HirStruct`/`HirEnum` (the checker already holds them; `populate_enum_cases` also records each payload field name).
- **Image:** header magic `0x4853534d`, shapes at 32 bytes, members at 32 bytes, NUL-terminated names; emitted as `private unnamed_addr constant [N x i8]` (little-endian only, as on every supported platform). The table is `{ ptr image, ptr hooks, ptr defaults }`.
- **Hooks and drops:** ms1's descriptors are POD (kind 6, no drop or copy), so a decode that fails midway leaks what it built, and the runtime never deep-drops a decoded value; this is the convention ms1 already has for lists and maps and is not changed here. Tracked in a follow-up issue so the fix lands with real drop glue. A descriptor per shape that wants one (collections and their non-scalar children), reusing the existing `@.desc_list.N`, `@.desc_map.N`, `@.desc_struct.N`, `@.desc_enum.N` symbols. Optional payloads get a new `@.desc_nullable.N` (size, align, kind 6). `to_text` and `json_encode` hooks are emitted only for types with a `to_string` or JSON form; none exist in the CLI's decode set today.
- **Lowering:** where ms1 lowers a call to an extern whose first sig kind is `NS_SHAPE`, it passes the table symbol of the type the sig names (decode: the call's payload type; stringify: the borrowed operand's type). `NS_HAS_RAW` pairs and `NS_ADDR_*` operands follow the convention already used for described natives. The untyped tree `JsonValue` (decode through `msstd_json_parse_tree` and a `tree_ctor`, and its JSON_TREE write path) is a second slice: the LSP imports it, so the fixed point needs it too. The first PR itemizes the CLI's 12 types in its description.
- **Field defaults:** a missing JSON key for a field with a default needs the `defaults` hook array. It is left null in the first PR, so such a decode reports the field as missing instead of defaulting. Tracked as a follow-up issue; the CLI's decode set is checked for it before merge.
- **Cranelift:** `emit_cl` has its own layouts. `shape.ms` takes the layout as a function so the Cranelift thread can reuse the builder; this PR does not touch `emit_cl`.

## Fit with the language

- **Memory model:** the runtime builds owned values by descriptor; no copies or refcounts are added.
- **Platforms:** the image is pure data and byte order is fixed little-endian, which all six targets are.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/hir`, `compiler/mir` | names carried to `MirStruct`/`MirEnum` | `mir_test.ms` |
| `tools/ms1/emit/src/shape.ms` | layout, shape builder, image writer | `shape_test.ms` against `getelementptr` sizes |
| `tools/ms1/emit/src/emit_llvm.ms` | enum tag `i64`, shape lowering, table constants | `emit_test.ms`, ms1 build of a JSON program |
| `tools/bootstrap.ms` run | stage 2 links | stage 3 fixed point |

## Compatibility

No user-visible change. Enum tag width is internal to ms1 output; `emit_cl` is untouched. Runtime and C `ms` are unchanged.

## Alternatives considered

- **Do nothing:** ms1 cannot link the CLI, so there is no ms2, no fixed point and no self-host benchmark.
- **Copy the C flattened-leaf layout:** needs a flattening pass and EMBEDDED shapes in every record and alternative (about 700 lines of `mir_shape.c` and `mir_shape_table.c`) and rewrites how ms1 stores aggregates. The measured cost of the CLI's 12 types does not justify it.
- **Decode in Manuscript (stdlib) with no runtime walker:** a larger, separate change to `json`, `test_repr` and `value_*`; not required for the fixed point.

## Stages

1. Names and `i64` enum tag; stage 1 tests and the existing ms1 builds still pass.
2. Layout and shape image plus table constant; `shape_test.ms` and a decode/stringify program run under ms1 (this proposal ships with this slice).
3. Fixed point: ms1 to ms2 to ms3 with equal SHA-256.

## Future directions

Field-default and `to_string` hooks; the untyped JSON tree constructor; the Cranelift emitter using `shape.ms`.
