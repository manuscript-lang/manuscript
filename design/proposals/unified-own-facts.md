# Unified ownership helpers for callable captures and entry views

* Status: **Approved** (2026-11-29, checked against `6445f76f`; skeptical review passed after dropping `MsFacts.bind_kinds`, preserving `mutating`-only escape semantics, unwrapping `MS_CONV_NARROW`, and moving `ms_own_call_never` into `own/entry.c`)
* Authors: Antigravity
* Implementation: in progress (Stage 1 PR; Stage 2 fuzzer follow-up PR)

## Summary

- Problem: `compiler/own` and `compiler/lower` duplicate AST shape checks for bound method values, `var` entry views, and `if var` entry probes; 12 of 18 recent bug-bash fixes were `own`/`lower` disagreements that caused silent heap UAFs or MIR verifier ICEs.
- Change: unify method-value capture queries in `own/callable.{h,c}`, unify entry-view/probe classification in `own/entry.{h,c}` (consumed by both `own` and `lower`), and extend `tools/ownership-fuzz.ms` in a follow-up PR.
- Decision requested: none (no language, syntax, or user-visible diagnostic change).

## Motivation

During a bug bash on `main`, 12 separate memory-safety and ICE fixes traced to two duplicated AST classifiers:

- **Bound method values** (`xs.pop`, `xs.length`, `c.inc`, and generic `MS_E_APPLY`-wrapped methods) were checked independently in `escapes.c` (`is_method_value`, `unwrap_apply`, and lines 579–600), `overlaps.c` (`unwrap_apply`, `is_bound_method`, `bound_method_mutates`), `borrows_internal.h` (`ms_borrows_mutating_method`), `borrows.c:352`, `uses.c:370`, and `closers.c:493`. Each pass missed a subset, producing UAFs in #7375, #7391, #7393, and #7401.
- **In-place entry views and probes** (`var b = xs[0]`, `var b = m["k"]`, `var b = m.get("k") or panic(...)`, `if var b = xs[0]?`, `if var b = m.get("k")`) were classified independently with four subtly different predicates in `own/borrows.c` (`probe_container`), `own/moves.c` (`enter_stmt`), `lower/lower_iflet.c` (`fn_probe_parts`), and `lower/lower_native.c` (`fn_entry_read_parts`). Disagreements produced silent heap UAF writes and MIR ICEs in #7404, #7407, and #7413, plus latent drift on narrowed containers (`MS_CONV_NARROW`) and `m.get(k) or fallback`.
- `tools/ownership-fuzz.ms` ran 300+ seeds with 0 failures because it did not generate bound method values, `var` entry views, `if var` probes, interface views, or callback-triggered mutations.

Non-goals: no new syntax, no new `MsFacts` columns, no MIR representation change, no change to accepted or rejected programs.

## Detailed design

### 1. Unified callable helper (`src/compiler/own/callable.h`, `callable.c`)

Replace the duplicated method-value / `MS_E_APPLY` / mutating-method helpers across `escapes.c`, `overlaps.c`, `borrows_internal.h`, `borrows.c`, `uses.c`, and `closers.c` with one internal `compiler/own` interface:

- `const MsExpr *ms_own_unwrap_callable(const MsExpr *expr)` — unwraps `MS_E_APPLY` for generic methods.
- `bool ms_own_is_method_value(const MsFacts *facts, const MsExpr *expr)` — true when the unwrapped expression is `MS_E_MEMBER` whose ref is `MS_REF_METHOD`, `MS_REF_NATIVE`, or `MS_REF_OPERATION`.
- `bool ms_own_method_mutates(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr, bool include_consuming)` — single implementation checking method `mutating` (and `consuming` when `include_consuming` is true), native sig `keeps`/`*_MUT`, and interface operation `mutating` (and `consuming` when `include_consuming` is true). `escapes.c` passes `false` to preserve escaping `fn move` method values; `overlaps.c` and `borrows.c` pass `true`.

Callers that inspect `->u.member.left` unwrap via `ms_own_unwrap_callable` first so generic method values (`MS_E_APPLY`) never dereference the wrong union arm.

### 2. Unified entry-view/probe classifier (`src/compiler/own/entry.h`, `entry.c`)

Add one shared classifier exported from `compiler/own` (which `compiler/lower` already includes per `src/layers.txt`):

- `MsTy ms_own_read_type(const MsFacts *facts, const MsExpr *expr)` — returns the narrowed type when `expr` has `MS_CONV_NARROW`, else `ms_facts_type`.
- `bool ms_own_call_never(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr)` — moved from `lower/lower_call.c:852` (pure `MsCheckProgram`/`MsFacts` query); `fn_call_never` delegates to it.
- `bool ms_own_entry_read_parts(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *place, MsExpr **container, MsExpr **key)` — matches `place[key]`, `m.get(key) or <never>`, `m.get(key).get()`, and `xs.get(i)` (unwrapping `MS_CONV_NARROW`).
- `bool ms_own_probe_parts(const MsCheckProgram *program, const MsFacts *facts, const MsStmt *stmt, MsExpr **container, MsExpr **key)` — matches `MS_E_PROBE` (regardless of `is_mutable`, as `lower_iflet.c` requires) and `if var` single-argument native `Map`/`List` lookups returning `Optional[V]` (unwrapping `MS_CONV_NARROW`).

`own/borrows.c`, `own/moves.c`, `lower/lower_iflet.c` (`fn_probe_parts`), and `lower/lower_native.c` (`fn_entry_read_parts`) all delegate to `own/entry.h`.

### 3. Extended ownership fuzzer (`tools/ownership-fuzz.ms`, Stage 2 PR)

Extend `tools/ownership-fuzz.ms` to generate bound method values (`xs.pop`, `xs.length`), `var` entry views (`var e = xs[0]`, `var e = m["k"]`), `if var` entry probes over `String` and `Int`, and interface views (`v Show := p`). Every accepted program runs in Debug and Release with the counting runtime.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/own/callable.{h,c}` | unified callable/method-value helpers; delete duplicates in `escapes.c`, `overlaps.c`, `borrows_internal.h`, `borrows.c`, `uses.c`, `closers.c` | `conform --phase check`, `lint` |
| `src/compiler/own/entry.{h,c}` | unified `ms_own_read_type`, `ms_own_call_never`, `ms_own_entry_read_parts`, `ms_own_probe_parts`; wire `borrows.c`, `moves.c`, `lower_iflet.c`, `lower_native.c`, `lower_call.c` | full `conform`, `ctest`, `lint` |
| `tools/ownership-fuzz.ms` | generate bound method values, `var` entry views, `if var` probes, interface views (Stage 2) | `ms run tools/ownership-fuzz.ms -- 1 80` |

## Alternatives considered

- **Do nothing**: leaves four copies of method-value mutability/unwrap logic and four diverging copies of entry-view/probe logic; future changes risk reintroducing silent heap UAFs.
- **Add `MsFacts.bind_kinds` + `lower` `fn_fail` assertions**: rejected in skeptical review — adds a per-node arena column, risks false-fire ICEs on immutable `if x := xs[0]?`, temporary containers (`var b = make_list()[0]`), and scalar generics, and collides with the 1000-line file cap in `moves.c`/`lower_stmt.c`. Sharing `own/entry.h` directly eliminates the AST-shape drift without extra state.
- **Full MIR-level borrow checker**: requires a new MIR borrow representation and a multi-PR rewrite; unifying the `own`/`lower` helpers is small, net-deletes duplicated code, and closes the drift class immediately.

## Stages

1. Unify `own/callable.{h,c}` and `own/entry.{h,c}` across `own` and `lower` (`lint`, `repo-check`, `ctest`, full `conform`).
2. Extend `tools/ownership-fuzz.ms` with the new construct classes and run multi-seed Debug+Release sweeps.
