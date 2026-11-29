# Complete Effects and Static Verification

* Status: **Proposed** (2026-11-29, PR #7257; Stages 1–3 core, pinned `z3-bundle` via `cmake/toolchain/z3.lock`, and `ms map --view spec` implemented)
* Authors: Manuscript contributors
* Implementation: PR #7257 (`src/compiler/check/`, `src/compiler/verify/`, `src/stdlib/test/verify.ms`, `cmake/MsZ3.cmake`, `cmake/toolchain/z3.lock`, `src/tooling/`, `src/cli/`)
* Direction: Owner-approved (2026-11-28/29): minimize new syntax by reusing existing constructs; parameterless `verify "name" { ... }` blocks (mirroring `test`) with `given`, `require`, `prove` in `@std/test/verify.ms`; self-contained pinned Z3 binary (`manuscript-lang/z3-bundle`) adhering to glibc 2.28 / macOS 12.0 / static MSVC CRT floors; defer VC caching to its own effort.

## Summary

- Problem: Manuscript's effects check (`MSL116`) misses package caps, caller defaults, generic methods, implicit trait dispatch, user `extern fn` calls, and directive validation, and Manuscript has no static verification for data invariants, state-machine transitions, or symbolic properties.
- Change: Complete and harden effects + 3-tier purity (Stage 1), add parameterless `verify "name" { ... }` blocks, `@std/test/verify.ms` (`given`, `require`, `prove`), `fn T.invariant() Bool`, `fn T.transition(next T) Bool`, static structural/purity rules (`MSV001`–`MSV006`), MIR-based pinned child Z3 SMT verification (`ms_lower_verify` + `compiler/verify` on `compiler/mir`, `MSV007`–`MSV009`, sharing `compiler/lower` + pure `@std` methods + closures with codegen, modeling bounded ints with truncating `/` and `%` + div-by-zero, IEEE-754 floats, `String`/`f"..."`, `List`, insertion-ordered `Map` (`keys()`/`values()`) & `Set`, constructor `invariant()` checks, and bounded CFG loop unrolling; `cmake/toolchain/z3.lock`, `cmake/MsZ3.cmake`, `MsPackage.cmake`), and `ms map --view spec`. Follow-up PRs cover a fast C pre-solver, `VERIFY` review diffs, and VC caching.
- Decision requested: Review and merge PR #7257.

## Motivation

- Verified (`src/compiler/check/effects_scan.c`): `MsReachNode.cap` is never populated from `MsGraph.packages`, so fetched packages bypass `ms.toml` `[effects]`; parameter defaults charge the callee instead of the caller; `ms_check_instantiation_targets` skips `MS_REF_METHOD`; implicit `equals`/`compare`/`to_string`/`next`/`close` calls and user `extern fn` declarations are unscanned; `inspect.c` drops method effects from hover and maps.
- Verified (`src/tooling/lint_effects.c`): `MSL116` has no `--fix`, and `effects_directives.c` silently ignores typos and reserved `std.*` user declarations.
- Agent-generated backend services rely on tests alone for domain invariants (`PaymentHold`, `SwarmTask`, `RateBucket`) and can silently weaken checks or add state-machine regressions on later PRs.

## Detailed design

### Stage 1: Complete Effects and Three-Tier Purity

- **Package caps:** Copy fetched package `effects` from `MsGraph.packages` into `MsModuleInfo` (`check.c`) and wire `MsReachNode.cap` (`effects_scan.c`). A fetched package module cannot exceed its manifest `[effects]` even with `// ms: allow_effect *`.
- **Sound call-graph edges (`effects_scan.c`, `dispatch_targets.c`):**
  - Walk only `func->body` for callables; charge `MS_ARG_DEFAULT` expressions to the caller at `MS_E_CALL` (covering function, method, interface, and constructor defaults).
  - Resolve bound methods and `close` targets for both `MS_REF_FUNCTION` and `MS_REF_METHOD`.
  - Add implicit dispatch edges for `equals` (`==`/`!=`), `compare` (`<`/`<=`/`>`/`>=`), `to_string` (`f"{x}"`), `next` (`for x in iter`), and `close` (bound resource values).
  - Give user `extern fn` declarations a default `ffi` effect unless explicit `// ms: effect` lines are written.
- **Directive validation (`MSL136`, error) and `--fix` (`MSL116`):**
  - Reject unknown/incomplete `// ms:` directives and user `// ms: effect std.*` (file-header intersection with function permissions is already enforced by `unpermitted()`).
  - Attach mechanical `--fix` to `MSL116` inserting `// ms: allow_effect <effect>` directly above the declaration (preserving indentation and LF/CRLF).
- **Three-tier purity (`MsPurity`) and method inspect/hover:**
  - Classify every callable as `MS_PURITY_PURE` (no effects, no dynamic interface/function-value calls, no `ffi`), `MS_PURITY_AMBIENT_PURE` (no ambient effects, invokes capability interface or function value), or `MS_PURITY_EFFECTFUL`.
  - Populate effects, permits, and purity on both functions and methods in `inspect.c` (`ms_reach_find`); show effects, permits, and `effects: pure (ambient authority only)` in LSP hover (`lsp_nav.c`).

### Stages 2–4: Static Verification (Minimal Syntax, Zero Runtime Penalty)

- **Syntax & stdlib:** One new top-level block `verify "name" { ... }` (same header grammar as `test "name" { ... }`, stripped before codegen). Helpers live in `@std/test/verify.ms`: `given[T]()` (fresh symbolic owned `T`, valid only inside `verify` blocks), `require(cond Bool) Void`, and `prove(cond Bool) Void`.
- **Type invariants & transition laws (existing method syntax):**
  - `fn T.invariant() Bool` (exact signature, borrows `self`) is proved at every exit of `fn var T.*` (including `?` error paths) and for every value a constructor function builds. A value whose type has an invariant is built only in `verify` blocks, methods of `T`, or functions returning `T`/`T?`/`T!`, which are verified under their `require(...)` lines (`MSV010`); `Data` decoding into `T` is refused. This replaces a runtime guard at unverified edges: the existing `require` check is that guard.
  - `fn T.transition(next T) Bool` (`self` = pre-state, `next` = post-state) is proved at every exit of every `fn var T.*` method. For any law-bearing type, a part (field, nested field, `var` borrow of a field) changes only through `self` inside `fn var T.*` (`MSV005`); whole values change through their methods.
  - `require(cond)` is allowed inside `verify` blocks (filtering `given[T]()`, vacuity-checked) and at the top of ordinary functions (caller-checked precondition; mid-body `require` is a compile error).
  - Helpers called in `invariant`/`transition`/`require`/`prove` must be `MS_PURITY_PURE` and non-recursive (or proved terminating). Interfaces remain strictly bodyless; dynamic interface calls are opaque in SMT while generic bounds monomorphize concretely.
- **Engine & runtime cost:**
  - Checked integer overflow, division by zero, `Int.MIN / -1`, list bounds and reachable faults are proof obligations, assumed after they are checked; unchecked operations and conversions wrap. Strings are bytes (one SMT character per byte). Anything unmodeled makes its whole context `MSV009`.
  - Fast C pre-solver (`compiler/verify/fast.c`, extending `opt_range.c` without its `2^40` counter heuristic) discharges trivial bounds/null/enum VCs.
  - Persistent child Z3 process (MIT, pinned in `cmake/toolchain/z3.lock`, deterministic `rlimit`) solves remaining `QF_LIA`/`QF_DT`/array/`QF_BV` VCs and decodes counterexamples to `.ms` variable names.
  - Zero runtime cost inside verified modules (`fault_free` feeds proven facts into `opt_range.c` to delete checks); one runtime guard only at unverified-to-verified edges.
- **Anti-regression & concurrency:** Semantic contract-diffing (`VERIFY` tier in `review.c`), `ms map --view spec`, `--bounded K` trace search, and deterministic `promise`/`pipe` schedule exploration (`ms test --explore`).

## Fit with the language

- **Memory model:** Single ownership and exclusive `var` borrows make the pack/unpack rule for direct `var` field edits local to each function, with no alias analysis.
- **Agent ergonomics:** Reuses ordinary `Bool` methods and `test`-shaped blocks; concrete Z3 counterexamples give actionable failing inputs; `ms check --only lint --fix` repairs missing effect directives.
- **Platforms:** Linux, macOS, and Windows stay at parity (C passes everywhere; pinned child Z3 binary per platform, matching `lld`).

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/check/effects_*`, `dispatch_targets.c`, `check.c` | Package `cap`, caller defaults, generic methods, implicit dispatch, `ffi`, directive validation, `MsPurity` | Command & conformance effect fixtures |
| `src/tooling/` (`lint_effects.c`, `lint_rules.c`, `inspect.c`, `review.c`) | `MSL136`, `MSL116` `--fix`, method effects/purity, Stage 4 `VERIFY` review tier & `spec` view | Tooling tests & `tests/commands/check/` |
| `src/lsp/lsp_nav.c` | Method effects and `pure` vs `pure (ambient authority only)` hover | `ctest -R lsp_` |
| `src/compiler/syntax/`, `src/stdlib/test/verify.ms` | Stage 2 `verify` block and `given`/`require`/`prove` | Parser, formatter, checker fixtures |
| `src/compiler/verify/`, `cmake/toolchain/z3.lock` | Stage 2–3 fast C pre-solver + persistent child Z3 + counterexamples | Verification corpus & counterexample snapshots |
| `documentation/core-language/functions/effects.md` | Document complete effects, `ffi`, `MSL136`, `--fix`, and purity tiers | `make docs-check` |

## Alternatives considered

- **Do nothing:** Leaves fetched package effect caps unenforced, allows silent I/O through defaults/implicit calls/FFI, and leaves agent-generated services without static invariant or regression guarantees.
- **New contract keywords (`requires`/`ensures`/`old`/`implies`):** Adds seven keywords and parallel syntax; loses to `fn T.invariant() Bool`, `fn T.transition(next T) Bool`, parameterless `verify`, and `@std/test/verify.ms`.
- **In-process `libz3` linking:** Adds 20–40 MB C++ ABI weight across six targets and risks crashing `ms lsp`; loses to a persistent child process matching `lld`.

## Stages

1. Complete effects & 3-tier purity (zero new dependencies) — gated by `ctest --preset ci`, `lint`, `repo-check`, `docs-check`, `conform`.
2. `verify` blocks, `@std/test/verify.ms`, `invariant()`/`transition(next)`, pack/unpack, fast C pre-solver, boundary checks — gated by full suite.
3. Persistent child Z3, counterexample diagnostics, vacuity checks, `[verify]` in `ms.toml`, `fault_free` check elision — gated by full suite + 6-platform toolchain fetch.
4. Semantic contract-diffing in `review.c`, `ms map --view spec`, `--bounded K`, `ms test --explore` — gated by full suite.
5. Follow-up (separate effort): content-hashed VC proof caching for incremental `ms check`.
