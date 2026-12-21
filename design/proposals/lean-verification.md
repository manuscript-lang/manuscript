# Lean 4 formal verification over the 30-op MIR

* Status: **Implemented** (2026-12-21)
* Authors: Manuscript contributors
* Direction: Owner direction (2026-12-21): pure Lean 4 backend over the 30-op MIR (no Z3), porting PR #7257's minimal specification surface (`verify` blocks, `@std/test/verify.ms`, `invariant()`/`transition(next)`), keeping `ms` dependency-free with optional `lake env lean` execution.

## Summary

- Problem: Manuscript programs had no formal verification backend over the 30-op MIR and no user-facing specification surface to prove invariants, transitions, and fault-freedom.
- Change: Add a complete Lean 4 formalization of all 30 MIR operations (`lean/Manuscript/`), a contextual `verify "name" { ... }` block with `@std/test/verify.ms`, type-law obligations (`invariant()`/`transition(next)`), symbolic + counted-loop Lean proof generation (`src/compiler/verify/`), `ms build --emit lean`, and `ms check --only verify`.
- Decision requested: Approve the user-visible syntax (`verify`), `@std/test/verify.ms` API, and CLI flags (`--emit lean`, `--only verify`).

## Motivation

Prior verification work targeted an earlier 149-op MIR and left 9,215 unmodeled MIR ops (6.5% proven, 8.5% including conditional proofs) while requiring Z3. Now that MIR is reduced to 30 operations (`src/compiler/mir/mir_ops.def`), a compact Lean 4 semantics covers 100% of MIR operations with zero unmodeled ops, raising automatic normal-return coverage across the stdlib and conformance corpus to 60.4% proven (82.5% proven + assumed under runtime contracts) across 16,307 declarations while enabling machine-checked functional proofs of `verify` blocks, type laws, and unbounded counted loops.

## Proposed solution

```manuscript
import given, require, prove from "@std/test/verify.ms"

fn clamp(x, lo, hi Int) Int {
	if x < lo {
		return lo
	}
	if x > hi {
		return hi
	}
	return x
}

verify "clamp stays within bounds" {
	x := given[Int]()
	lo := given[Int]()
	hi := given[Int]()
	require(lo <= hi)
	r := clamp(x, lo, hi)
	prove(r >= lo and r <= hi)
}
```

`ms check --only verify main.ms` enforces structural encapsulation rules, lowers the program to Lean 4, and discharges all generated obligations with `lake env lean` (mapping failures back to `file:line` as `MSV008`). `ms build --emit lean` writes standalone Lean 4 source without requiring Lean 4 to be installed.

## Detailed design

### Syntax

- Contextual top-level declaration `verify "name" { ... }` parsed in `src/compiler/syntax/parse_decl.c` using `MsDecl.u.test` with `bool verify`. `verify` is not a reserved keyword and remains a valid identifier everywhere else.
- Excluded from `ms test` discovery, fixture injection, and normal compiled MIR lowering (`ms_lower_program`), so `verify` blocks have zero runtime overhead.

### Standard library API (`src/stdlib/test/verify.ms`)

- `export fn given[T]() T` — introduces a symbolic value inside a `verify` block.
- `export fn require(condition Bool) Void` — assumes a precondition during verification and panics at runtime if violated.
- `export fn prove(condition Bool) Void` — asserts a property inside a `verify` block.

### Structural rules (`src/compiler/verify/verify_rules.c`)

- `MSV001`: `given`/`prove` called outside `verify`.
- `MSV002`: `require` in a function must appear at the top of the body before other statements.
- `MSV003`: `fn T.invariant() Bool` and `fn T.transition(next T) Bool` signature validation.
- `MSV004`: impure `extern` calls rejected inside `verify`, `invariant()`, and `transition(next)`.
- `MSV005`: direct mutation on a law-bearing type outside its own `fn var T.*` methods.
- `MSV006`: `given[T]()` rejected on non-symbolic, opaque, or `Closeable` resource types.
- `MSV010`: constructing an `invariant()` type outside constructors, its own methods, or `verify` blocks.

### Lean 4 formal semantics (`lean/Manuscript/`)

- `Types.lean`: all 22 `MirTyKind`s with exact signed/unsigned bounds matching `mir_narrow_range`.
- `Mem.lean`: structured slot/heap memory supporting record fields, alternative payload pointers (`altField`), closure captures, byte offsets, `moveOut`, `memCopy`, and `clone`.
- `Ops.lean`: all 30 MIR ops (`MOP_*`) and 6 terminators (`MT_*`), including `Leaf`, `Vec`, `Chk`, `Conv`, and conditional `Drop`.
- `Runtime.lean`: contracts for core `msrt_*` externs classified into `RuntimeTrust` (`proven`, `assumed`, `unverified`).
- `Exec.lean`: fuel-indexed operational semantics including direct calls, runtime externs, closure indirect calls, and interface vtable dispatch.
- `Loop.lean`: general Hoare loop induction (`loop_while_ind`, `runLoop_ind`) plus `counted_up_fault_free`, `counted_down_fault_free`, and `list_loop_fault_free`.
- `Verify.lean`: `VerifyStatus`/`VerifyEntry`, `runLoop_counted_up_linear` closed-form affine counted-loop lemma, and automated `ms_prove` tactic.

### Compiler layer (`src/compiler/verify/`)

- Layer `compiler/verify` in `src/layers.txt` (below `driver`, above `compiler/opt` and `compiler/lower`).
- `verify_lean.c`: exact 30-op MIR -> Lean 4 exporter, dominator loop header detection, and fixpoint transitive trust propagation.
- `verify_lean_lift.c`: symbolic SSA + slot + natural counted-loop lifter into Lean 4 `Except String` definitions (no fixed depth/slot/given caps).
- `verify_lean_proofs.c`: emits `MsRec_*`/`MsAlt_*`, topological lifted functions, `verify`/`invariant`/`transition`/`constructor`/`precondSafe`/`faultFree` theorems, and `verifyReport`.
- `verify_run.c`: emits Lean 4 and optionally invokes `lake env lean` via `base/process.h`, mapping Lean errors back to `-- @ms-verify-site` Manuscript source locations (`MSV008`).

## Fit with the language

- **Memory model:** no change. `verify` blocks obey all ownership and borrow rules; `given[T]()` rejects `Closeable` resources (`MSV006`).
- **Agent ergonomics:** deterministic diagnostics `MSV001`–`MSV006`, `MSV008`–`MSV010` with exact `file:line:col`, and `ms build --emit lean` exposes the full Lean proof file for inspection or manual proof authoring.
- **Names and syntax:** contextual top-level `verify` mirrors `test` and `bench`; no new reserved keyword.
- **Platforms:** identical on Linux, macOS, and Windows via `base/process.h`, `base/file.h`, `base/path.h`, and `USERPROFILE` / `HOME` `.elan/bin/lake(.exe)` lookup. `ms` itself remains zero-dependency.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `lean/Manuscript/` | 30-op MIR semantics, memory, runtime contracts, loop induction, `ms_prove` | `lake build`, `lean/Tests/VerificationSuite.lean` |
| `src/compiler/syntax/`, `check/`, `hir/`, `tooling/`, `lsp/` | Contextual `verify` block parsing, test exclusion, LSP outline | `verify_unit`, `tests/commands/build/emit-lean` |
| `src/stdlib/test/verify.ms` | `given`, `require`, `prove` stdlib module | `make docs-check`, `tests/commands/search/no-args` |
| `src/compiler/lower/lower_verify.c` | Verify-mode lowering + law/block metadata | `verify_unit` |
| `src/compiler/verify/` | Rules, MIR->Lean exporter, symbolic + loop lifter, runner | `verify_unit`, `tests/commands/check/verify-rules` |
| `src/driver/`, `src/cli/` | `--emit lean`, `--only verify`, help text | `tests/commands/build/emit-lean`, `help/{build,check}` |

## Compatibility

- Additive only: `verify` is contextual and does not break any identifier named `verify`.
- `ms search` gains `@std/test/verify.ms` (reflected in `tests/commands/search/no-args`); `ms help build` and `ms help check` document `--emit lean` and `--only verify`.

## Alternatives considered

- **Embedded Z3 SMT solver:** rejected per owner direction; adds a large native C++ dependency, cannot express unbounded induction or interactive proofs cleanly, and duplicates Lean 4's kernel.
- **Proof-only Lean export without Manuscript spec surface:** rejected; forces developers to write specifications outside `.ms` files and loses compiler-checked encapsulation (`MSV005`, `MSV010`).

## Future directions

- Expand `Manuscript.Runtime` contracts to cover more `msrt_*` collection/I/O operations and verify the C runtime implementations directly.
- Add automatic symbolic lifting for nested record field updates, `String`/`List` operations, and general loop invariant synthesis beyond linear counted loops.
