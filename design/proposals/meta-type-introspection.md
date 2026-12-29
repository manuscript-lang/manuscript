# Compile-time type introspection (`@std/meta.ms`)

* Status: **Proposed** (2026-12-29, checked against `eef2f19e`)
* Authors: Chinmay Kulkarni
* Implementation: Stage 1 on `feat/meta-type-introspection`
* Direction: owner approved `@std/meta.ms` (`type_of[T]()`, `TypeInfo[T]`, `Partial[T]`, `compile_error`, zero new keywords) on 2026-12-29 as the uniform language-introspection foundation to simplify JSON, SQLite, TOML, YAML, CSV, CLI, templates, and formatting.

## Summary

* **Problem:** Encoding and decoding Manuscript types across formats currently duplicates ~5,940 lines of unsafe `MsShapeTable`/`Ptr[Void]` plumbing (JSON, SQLite, runtime text formatting, compiler shape-table emission and default thunks), leaves TOML/YAML/CSV untyped, and forces CLI/templates through JSON-string round-trips.
* **Change:** Add `@std/meta.ms` providing compile-time type introspection via `type_of[T]()` (`TypeInfo[T]`), uniform `IntInfo`/`FloatInfo`/`RecordInfo`/`EnumInfo`/`Field`/`Case` descriptors, safe `Partial[T]`/`CasePartial[T]` builders, and `compile_error` — with zero new keywords and zero runtime shape tables.
* **Decision requested:** Approved by owner direction (2026-12-29); Stage 1 lands the compiler and `@std/meta.ms` foundation before migrating formats in Stages 2–4.

## Motivation

Verified on `eef2f19e`:

* JSON (`internal/json/{shape,decode,stream,write}.ms`, 2,825 lines) and SQLite (`runtime/std/sqlite_shape.c`, 550 lines) each walk `MsShapeTable` through raw `Ptr[Void]` byte-offset code, duplicating optional niche, byte-tag, boxed aggregate, default-thunk, and partial-init drop logic.
* Runtime/ABI shape infrastructure (`abi/shape.h`, `runtime/std/shape*.{c,h}`, `compiler/mir/mir_data.c` shape emission, `lower_types.c` shape hooks and default thunks) adds another ~1,900 lines of layout-coupled C.
* TOML (`@std/data/toml.ms`), YAML (`@std/data/yaml.ms`), and CSV (`@std/data/csv.ms`) support only untyped values; CLI (`@std/cli/command.ms`) and templates (`@std/text/template.ms`) serialize to JSON strings and re-parse.
* Typed JSON `records` stringify trails `serde_json` (`0.91–0.94x`, `bench/perf/results.md:962`) due to shape-table indirection and double jump-table dispatch.

## Proposed solution

Generic library code inspects any type `T` uniformly through `type_of[T]()`, using ordinary `if`, `match`, and `for`:

```manuscript
import type_of from "@std/meta.ms"

fn field_names[T]() List[String] {
	var out = List[String]()
	match type_of[T]() {
		Record(rec) => {
			for f in rec.fields() {
				out.append(f.name())
			}
		}
		_ => void
	}
	return out
}
```

At monomorphization time, `match type_of[T]()` selects the single matching arm, `if info.is[U]()` and `if info.implements[I]()` narrow `T` statically, `for f in rec.fields()` / `for c in en.cases()` unroll into straight-line MIR with direct field loads, and `rec.partial()` / `c.partial()` provide safe, ownership-checked construction with automatic partial-init cleanup on `?`.

## Detailed design

### Syntax

Zero new keywords or grammar rules. `TypeInfo[T]`, `Fields[R]`, `Cases[T]`, `Field[R, F]`, `Case[T]`, `RecordInfo[T]`, `EnumInfo[T]`, `IntInfo[T]`, and `FloatInfo[T]` are compile-time-only types declared in `@std/meta.ms`. Existing `match`, `if`, and `for` resolve at compile time whenever their scrutinee/condition/iterable has one of these compile-time types.

### API (`src/stdlib/meta.ms`)

* `type_of[T]() TypeInfo[T]` — compile-time descriptor of `T`, with `.name() String`, `.size() UInt`, `.is[U]() Bool`, `.implements[I]() Bool`.
* `enum TypeInfo[T]` — `Void`, `Bool`, `Int(IntInfo[T])`, `Float(FloatInfo[T])`, `String`, `Bytes`, `Optional(TypeArg)`, `List(TypeArg)`, `Array(TypeArg, UInt)`, `Map(TypeArg, TypeArg)`, `Set(TypeArg)`, `Shared(TypeArg)`, `Record(RecordInfo[T])`, `Enum(EnumInfo[T])`, `Function`, `Interface`, `Opaque(String)`.
* `IntInfo[T]` — `.bits() UInt`, `.signed() Bool`, `.to_int(v T) Int`, `.to_uint(v T) UInt64`, `.from_int(v Int) T?`, `.from_uint(v UInt64) T?`.
* `FloatInfo[T]` — `.bits() UInt`, `.to_float(v T) Float`, `.from_float(v Float) T`, `.from_float32(v Float32) T`.
* `RecordInfo[T]` — `.name() String`, `.field_count() UInt`, `.fields() Fields[T]`, `.partial() Partial[T]`.
* `Field[R, F]` — `.name() String`, `.index() UInt`, `.has_default() Bool`, `.is_optional() Bool`, `fn get(hold value &R) &F`; inside `for f in ...`, `f.Type` resolves to `F`.
* `Partial[T]` — `.has[F](f Field[T, F]) Bool`, `var .set[F](f Field[T, F], value F) Void`, `.needs_defaults() Bool`, `.validate() Void!`, `move .build() T!`.
* `EnumInfo[T]` / `Case[T]` / `CasePartial[T]` — `.cases() Cases[T]`, `.name()`, `.index()`, `.field_count()`, `.fields() Fields[CasePayload[T]]`, `fn unwrap(hold value &T) &CasePayload[T]?`, `.build() T` (bare cases), `.partial() CasePartial[T]` (same API as `Partial[T]`).
* `compile_error(message &String) Never` — reports a compile-time error if reached during specialization of a concrete `T`.

### Semantics & checking

* **Type refinement:** Inside `match type_of[T]()`:
  * `Void`, `Bool`, `String`, `Bytes` refine `T` to that concrete type.
  * `Optional(Elem)`, `List(Elem)`, `Array(Elem, len)`, `Map(Key, Val)`, `Set(Elem)`, `Shared(Elem)` bind fresh type variables (`Elem`, `Key`, `Val`) in the arm's resolver scope and refine `T` to `Elem?`, `List[Elem]`, `Array[Elem, len]`, `Map[Key, Val]`, `Set[Elem]`, `Shared[Elem]`.
  * `if info.is[U]()` refines `T` to `U` inside the `then` branch; `if info.implements[I]()` adds interface bound `I` to `T` inside the `then` branch.
  * Inside `for f in rec.fields()` / `for f in c.fields()`, a fresh type variable `F` is created inheriting `T`'s structural bounds (`Data`, `Clonable`, `Equal`, `Hashable`), `f` has type `Field[R, F]`, and `f.Type` resolves to `F`.
* **No runtime escape:** Compile-time descriptor types (`TypeInfo`, `IntInfo`, `FloatInfo`, `RecordInfo`, `EnumInfo`, `Field`, `Fields`, `Case`, `Cases`, `TypeArg`) cannot be stored in runtime structs/collections, returned from functions, or passed to runtime functions. `Partial[T]` and `CasePartial[T]` are ordinary stack-owned runtime values.
* **Ownership & drops:** `Partial[T]` lowers to a MIR record whose `i`-th field has type `Optional(field_i.ty)`. Every field starts `none`; `set` drops any previous value before storing `some(val)`; early exits via `?` or unwind drop only populated fields via standard MIR drop glue; `build()` moves fields out in declaration order, runs default expressions with earlier fields in scope, fills absent `T?` with `null`, and returns `EBADMSG` on missing required fields (dropping any earlier moved fields).

### Lowering & runtime

* **No runtime code added.** Everything lowers to standard MIR instructions in `src/compiler/lower/hir_lower_meta.c`.
* `HT_SWITCH` on `TypeInfo[T]` evaluates concrete `T` and emits an unconditional jump to the matching arm (binding `Elem`/`Key`/`Val` into `LowerSubst`). Dead arms are never lowered.
* `HT_BRANCH` on `info.is[U]()`, `info.implements[I]()`, `f.has_default()`, `f.is_optional()`, `n.signed()`, `c.fields().is_empty()`, etc. folds to a constant jump, skipping dead branches.
* `for f in rec.fields()` / `for c in en.cases()` unrolls the HIR loop subgraph for `i = 0..N-1` with `F -> field[i].ty` and current field/case index in context, using Braun SSA across sequential blocks.
* `compile_error` reports a diagnostic on `Lower` if lowered in a reachable block.

## Fit with the language

* **Memory model:** Zero `Ptr[Void]`, zero `undefined`/uninit memory; `f.get(value)` borrows from `value`, `Partial[T]` owns all assigned fields and drops them automatically on every exit.
* **Agent ergonomics:** Zero new keywords; ordinary `if`/`match`/`for` with local definition-time type checking and clear `<cause>; <fix>` diagnostics via `compile_error`.
* **Names and syntax:** Reuses `if`, `match`, `for`, `T?`, `T!`, `hold`, `var`, `move`. Lives in `@std/meta.ms` so everyday programs never see it in prelude.
* **Platforms:** Pure compiler lowering to standard MIR; identical on Linux, macOS, and Windows (LLVM and Cranelift).

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/stdlib/meta.ms` | Declare `@std/meta.ms` introspection types and functions | `make docs-check`, `make repo-check` |
| `src/compiler/check/` (`builtins.def`, `check_internal.h`, `resolve.c`, `match.c`, `bodies.c`, `exprs.c`, `calls.c`) | Type refinement for `TypeInfo[T]`, `info.is`/`implements`, `for` over `Fields`/`Cases`, `f.Type` resolution, compile-time-only escape checks | C unit tests + accept/reject conformance |
| `src/compiler/hir/` (`hir.h`, `hir_build.c`, `hir_match.c`, `hir_own_check.c`) | Represent meta `for` loop header/exit bounds and preserve meta calls/refinements for ownership checking | `hir_verify`, ownership tests |
| `src/compiler/lower/` (`hir_lower_meta.c`, `hir_lower.c`, `hir_lower_call.c`, `lower_types.c`) | Specialize `TypeInfo[T]` match/if, unroll `Fields`/`Cases` loops, lower `IntInfo`/`FloatInfo`/`Field`/`Case`/`Partial`/`CasePartial`/`compile_error` | Conformance run tests (Debug + Release) + `make leak-check` |

## Stages

1. **Stage 1 (this PR):** `@std/meta.ms` + checker + HIR + lowering + comprehensive conformance/leak tests. Gate: `make verify`, `make conform`, `make leak-check`.
2. **Stage 2:** Port SQLite (`delete sqlite_shape.c`), CLI, Template, and add typed `parse[T]`/`stringify[T]` to TOML, YAML, and CSV. Gate: `make verify`, `make conform`, `make leak-check`.
3. **Stage 3:** Port JSON (`delete internal/json/{shape,decode,stream,write}.ms` + JSON bridge in `shape.c`). Gate: Release `bench/perf/json`, `jsonsum`, `jsonrt`, binary size, and 122k-line compile time must match or beat `main`.
4. **Stage 4:** Port `value_text`/`test_repr` to `@std/meta.ms` and delete `abi/shape.h`, `shape.c`, `shape_unit.c`, and `mir_data.c`'s shape table builder. Gate: `make verify-full`, `make perf-counts`.
