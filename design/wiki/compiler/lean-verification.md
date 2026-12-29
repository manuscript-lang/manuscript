[Wiki](../index.md) › [Compiler and build](index.md)

# Lean 4 verification backend

Verified: `verify_unit`, `lean/Tests/VerificationSuite.lean`, and `.github/workflows/lean.yml`.

Apply when: changing `src/compiler/verify/`, `lean/Manuscript/`, or verification rules/CLI.

User-facing usage, syntax, and diagnostics live in [verification.md](../../../documentation/core-language/verification.md) and the standalone skill ([verification.md](../../../extensions/agent-skill/references/verification.md)). This page records the non-obvious compiler and Lean constraints that break silently if overlooked.

## Durable invariants and failure mechanisms

- **C↔Lean extern trust stays in 1-to-1 lockstep.** Every runtime or stdlib extern modeled in `ms_verify_extern_trust` (`src/compiler/verify/verify_lean_externs.c`) must have a matching `evalExtern` case in `lean/Manuscript/Runtime.lean` with the same trust tier (`Proven` vs `Assumed`). Unknown third-party FFI stays `.unverified` and is never silently trusted.
- **Wrap `invariant`/`transition` law goals in `lawOk`.** Matching `Except` directly over nested `if` expressions on records containing `MsSet`/`MsMap` triggers `(kernel) deep recursion detected` in Lean 4.37. Emitting `lawOk` (`lean/Manuscript/Verify.lean`) with `@[simp] theorem lawOk_ite` hoists `if` outside the match cleanly (`src/compiler/verify/verify_lean_proofs.c`).
- **Emit reducible `abbrev MsRec_<tid>.set_<f>` setters for record updates.** Functional struct-update syntax `{ s with f_k := v }` blocks first-order rewriting in `runLoop_counted_up_field_add` / `runLoop_counted_up_field_sub`. Using an `abbrev` head symbol gives first-order matching for any record and field while reducing definitionally under `omega` / `grind` (`src/compiler/verify/verify_lean_proofs.c`, `verify_lean_lift.c`).
- **Nested loop reachability must stop at enclosing outer headers.** `can_reach_block` in `src/compiler/verify/verify_lean_loop.c` stops at any header in `c->loop_stack[0..my_depth]`; otherwise an inner loop's exit block reaches the outer back-edge, walks back through the outer header into the inner header, and falsely reports `t_reaches == f_reaches == true`.
- **Guard `MI_ALTFIELD` against erased `Result` `Err` payloads.** In Lean, `MSTD_RESULT` case 1 (`Err`) erases its payload to `String`/`Error`, so `MOP_PtrField(MI_ALTFIELD)` must reject `ad->std == MSTD_RESULT && in->imm.b == 1` (`src/compiler/verify/verify_lean_lift.c`, pinned by `tests/unit/verify_unit.c`).
- **Keep `RuntimeProofs.lean` solver-free.** Avoid `bv_decide` (which needs an external SAT binary); prove 64-bit `BitVec`/`UInt64` identities algebraically via `BitVec.eq_of_getLsbD_eq` + `omega` (`lean/Manuscript/RuntimeProofs.lean`).
- **Wire lifted wrappers into `ms_prove`'s `simp only` lists and verify end-to-end.** Because `ms_prove`, `ms_tree_loop`, and `ms_tree_acyclic` use `simp only [...]` (not bare `simp`), adding `@[simp]` lemmas for a new wrapper (such as `msCall`) is not enough on its own — the lemmas must also be listed in the tactics (avoiding branch-splitting rules like raw `msCall_error`) and checked via `ms check --only verify` against real Lean (`lean/Manuscript/Verify.lean`).
- **Gate algebraic collection lifting on a pure `@std/` callgraph.** `ms_verify_is_modeled_std_fn` (`src/compiler/verify/verify_lean_coll.c`) must verify that the stdlib method's transitive MIR callgraph invokes no user-defined functions (custom `equals`, `hash`, or impure `clone`) or dynamic interface methods before abstracting to structural Lean `List`/`MsSet`/`MsMap`, and callers of modeled stdlib ops with internal loops/faults/indirect calls must be marked at least `MS_VT_ASSUMED` (`src/compiler/verify/verify_lean.c`).
- **Keep Lean out of `ci.yml`.** Lean builds and `Tests/VerificationSuite.lean` run in the path-filtered `.github/workflows/lean.yml` pinned to `lean/lean-toolchain` (`v4.37.1`) so PR CI keeps its 600 s budget ([lesson](../repository/pull-request-ci-has-a-ten-minute-budget.md)).
