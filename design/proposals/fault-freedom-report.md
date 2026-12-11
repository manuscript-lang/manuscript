# Fault-freedom report: the first step toward verifying programs

* Status: **Proposed** (2026-12-10; prototype implemented, checked on `main` at the PR's base)
* Authors: [Claude](https://claude.ai/code) for [Chinmay](https://github.com/chinmaymk)
* Implementation: the PR that adds this file
* Direction: Chinmay, 2026-12-10: "let's take first steps towards formal verification, how can we formally verify all manuscript programs? starting from stdlib"

## Summary

- Problem: nothing tells us which stdlib functions can fault (overflow, division, index, `panic`), so "this call cannot abort" is unknown.
- Change: `ms build --emit faults` lists every fault site the optimizer's range prover could not remove. A function with none cannot fault for any input.
- Decision requested: none for the prototype. Stages 2 and 3 below need owner choices.

## Motivation

Ownership already rules out memory errors. What is left is faults. The MIR marks each one (`MIR_E_FAULTS`: `*.chk`, `list.get`, `bounds.chk`, `MT_FAULT`), and `opt_range*.c` already deletes the checks it can prove. The survivors are exactly the proof obligations. First measurement, `collections/bitset.ms`:

```text
$ ms build drive.ms --emit faults --in bitset.ms
@std/collections/bitset.ms:41: remove: list.get not proved
@std/collections/bitset.ms:76: next: uadd.chk not proved
@std/collections/bitset.ms:94: values: umul.chk not proved
@std/collections/bitset.ms:148: trim: usub.chk not proved
...
10 unproved fault sites; 7 functions with none
```

`contains` and `is_empty` are proved fault-free. `remove` is not, though its guard `index / 64 >= length` makes `words[word]` safe: the prover loses the link between `word = index / 64` and the length. That is a concrete gap in the prover, found by the report.

## Proposed solution

Stage the work so each step has its own measurement:

1. **Report (this PR).** The survivors of `mir_optimize`, per function, with source lines. No syntax, no dependency.
2. **Modular facts.** Make the prover closer to complete on stdlib: relate `x / k` to a list length after a guard, bound list lengths, use callee guards as caller obligations. A type invariant is a plain `Bool` method (`fn Deque[T].invariant() Bool`) assumed at entry and proved at the end of `fn var` methods. A single owner means a `var` receiver has no aliases, so this is ordinary Hoare reasoning, not separation logic.
3. **Functional properties.** A `test` with parameters means "for all"; the verifier tries to prove its `expect_*` unreachable and otherwise falls back to the existing property tests, reporting "tested, not proved".
4. **SMT, only if 2 and 3 stall.** Z3 (MIT) as an optional child process, like `lld`. Why3 is LGPL and excluded. This needs an owner decision.

```
test "add then contains" (set BitSet, i UInt) {
	var s = set.clone()
	if s.add(i) is error { return }   // sketch: `is` is not Manuscript; write it with `match`
	expect_true(s.contains(i))?
}
```

## Detailed design (stage 1)

- `ms_backend_faults` (`src/driver/backend.c`) lowers, prepares and optimizes like `--emit mir --opt`, then walks each non-glue function. A site is an instruction with `mir_op_has_fault_site` or a `MT_FAULT` terminator that still has a source line.
- A division by a constant other than 0 (and -1 for signed) is skipped: the back end folds that check, so it is not a fault.
- `--in <text>` keeps functions whose source path contains `<text>`. Output is `file:line: function: op not proved`, then one count line.
- The optimizer drops functions `main` cannot reach, so a driver program must call the functions under study. Each site prints the file of its own instruction. The constant-divisor filter reads the divisor's single SSA definition. `ms check --faults` (reading exports, no driver) is the follow-up once the report is trusted.

## What "fault-free" means

Fault-free modulo the trusted base: `opt_range`, lowering to MIR, the native and runtime functions, LLVM/Cranelift/lld, and the ownership checker. Stack overflow and out-of-memory (exit 139) are excluded, and the report does not list them yet. The optimizer's proofs and the report's proofs are the same code, so a prover bug already miscompiles today; the trusted base does not grow, but the prover deserves differential testing.

## Alternatives considered

- Contract keywords (`requires`, `ensures`, `old`): a second language for agents to learn, and a user-visible change; deferred until the report shows what facts are missing.
- Why3, Boogie, Viper, Dafny: Why3 is LGPL; the others add a heavy dependency and need an ownership-to-logic mapping that this language does not need.
- Model checking or bounded checking of MIR: finds bugs, proves nothing for all inputs.
- Proof assistants (Lean, Coq): too heavy for stdlib code that changes weekly.
- Do nothing: faults already abort safely. We lose a compile-time guarantee, a source of check-elimination wins (each newly proved site is a deleted runtime check), and the measurement that says whether heavier tools are justified.

## Testing

`tests/commands/build/emit-faults-guarded` (guard present, 0 sites) and `emit-faults-unguarded` (guard deleted, 1 site) are the mutation pair: removing a guard must add a site.

## Open questions

- Is "no reachable fault, modulo natives and the compiler" the first meaning of "verified", with functional correctness later?
- Are parameterised `test` blocks plus an `invariant()` method acceptable as the only spec surface?
- If intervals plateau, is an optional Z3 child process acceptable?
