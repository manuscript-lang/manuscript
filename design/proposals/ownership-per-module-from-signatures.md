# Ownership per module, from signatures

* Status: **Implemented** (2026-12-09, checked against `77e2ecd8`). Owner decision the same day: only `Error` may follow `!` (separate change), so the relay rule below stays a rule on types and rarely fires. Skeptical review: sound with changes; it found three cache holes (below), all fixed and tested in `cache_run`.
* Authors: [chinmaymk](https://github.com/chinmaymk)
* Implementation: this PR (stage 1 of "one walk for types and ownership")
* Direction: "signature needs to self sufficient, and move is mandatory" (Chinmay, 2026-12-09)

## Summary

* Ownership ran as thirteen passes, each over the whole program, and its cache scheduled modules in waves around one fact read from callee bodies.
* Run every pass for one module at a time, from that module's bodies and callee signatures only, and store the facts under the module key.
* `?` on a borrowed result is judged from the callee signature and the held argument types.

## Motivation

* Measured (`valgrind --tool=callgrind ms check --only types tools/ms1`, 17 targets, `77e2ecd8`): cold 24.19B instructions, warm 12.19B, `MS_CACHE=off` 18.51B. Ownership is 8.82B uncached and 1.73B warm.
* The brief asked to delete `own_cache.c` if uncached ownership is no slower than cached. It is 5x slower, so the cache stays.
* The cache's cost is its machinery, not its codec: a dependency graph over call facts, a summary hash per module, a key per module, and a wave loop that calls `ms_own_check` once per wave with `own_cached` flags (verified: `own_cache.c:362-596` at `77e2ecd8`).
* That machinery exists for one input: `callee_may_hold_error`, a transitive scan of callee bodies (verified: `own_cache.c:37-98`). Every other cross-module read is a signature: `move`, `var`, `hold`, a `&` result, `external`, `bodiless`, a consuming or holding receiver, a `&` field (verified: every `ms_own_find_func`, `ms_own_look_member` and `ms_check_look_record` caller in `src/compiler/own`).
* Each pass also re-enumerates every module. The order "pass by pass over the program" is what a per-body design (stages 2 and 3) must first remove.

## Detailed design

### One module at a time

* `ms_own_check(program)` becomes `ms_own_begin`, `ms_own_module(run, m)` for each module, `ms_own_end` (`own.c`).
* `ms_own_begin` fills declared result borrows for every module (`ms_own_declared_borrows`). They come from signatures, so they exist before any body is judged and are no longer cached.
* Every pass entry takes a module: `ms_own_uses_infer`, `ms_own_escapes`, `ms_own_result_mixed`, `ms_own_uses_taken`, `ms_own_uses_report`, `ms_own_changes`, `ms_own_borrows`, `ms_own_look_stores`, `ms_own_moves`, `ms_own_overlaps`, `ms_own_relays`, `ms_own_closers`, `ms_own_unused`.
* `MsModuleInfo.own_cached` is deleted: the driver decides which modules run.
* The marking run of `uses` reports nothing: `moves_out_of_borrowed_result` runs in the report run only. Before, it was silent in the marking run only because result borrows had not been filled yet.

### Findings keep their order and gates

* Passes once ran in program order, and six ran only while nothing had been reported (`changes`, `borrows`, `look_stores`, `overlaps`, `relays`, `unused`).
* `ms_own_module` moves each pass's findings into a list per pass (a tier). `ms_own_end` appends the tiers in the old pass order and drops a gated tier when a finding precedes it.
* Findings of the marking run and the escape pass stay direct, as they came first before.
* A gated pass now runs in a program that already has an ownership finding, and its output is dropped. No gated pass writes a fact (verified: writers are `uses.c`, `result_borrows.c`, `moves.c`, closers in `look_stores.c`).

### The cache key is the module key

* `mod_key[m]` hashes the compiler id, the module's source, the API hash of every user module in its import closure and the method table (verified: `mod_cache.c`). The API hash covers parameter modes, receiver modes, `external`, `bodiless`, result types and type fields.
* The review found two signature marks the API hash missed: `&` inside a result (`&T!`, `&T?`) and `&` on a field. The type table drops both. `hash_written_refs` adds them (`MSMD_KEY_V6`). The field gap was already live on main: a stale hit compiled a use after a move.
* With that, ownership facts of `m` are a function of the key's inputs, so they are stored under `SHA-256("ms-own-v4", mod_key[m])`.
* `ms_own_check_cached`: for each user module, look the facts up; on a miss run `ms_own_module`. Standard modules always run. `MS_CACHE=verify` runs and compares bytes, as before.
* Entries are stored after `ms_own_end`, and only when the whole run reported nothing. A finding in one module stops gated passes in later ones, so a module that looked clean in that run may not be (review finding; `gate_probe` in `cache_run`).
* Deleted: `OwnDeps`, `compute_own_summary`, `compute_own_key`, the wave loop, the rerun-uncached-on-any-finding path, `own_key`, `has_own_key`, and the `own_key` field of the object key in `src/driver/backend.c`.
* Codec `MSOW` v5 drops `result_borrows`.

### Borrowed errors

`?` moves the error out of its operand. On a call whose result borrows its arguments, the error may belong to an argument:

```ms
fn pass(hold value String!String) &String!String {
	return value
}

fn again(value String!String) String!String {
	text := pass(value).clone()?
	return ok(text)
}
```

* Before: `pass(value)?` was rejected only if a scan of `pass`'s body, and of the functions it returns, found a path that hands on a borrowed error.
* Proposed rule: `f(args)?` needs `.clone()` when `f` declares a borrowed result and a held argument is a place whose type can hold a value of the error type: the type itself, a field, a case payload or a type argument. An interface, a type variable and a function value can hold anything (`ty_reaches`, `borrows_a_place` in `own_cache.c`).
* Measured: no diagnostic changes on 5,781 corpus files, `tools/ms1` and `--std`.
* What changes: a callee whose errors are always new, held over a type that could hold one. `first(hold xs List[String]) &String!String` followed by `?` now asks for `first(names).clone()?` (`tests/diagnostics/ownership/try-borrowed-result-held-type-can-hold-error.ms`).
* Unchanged, as on main: a held argument that is itself a call, and a receiver, are not judged.

## Measured benefit

| `ms check --only types tools/ms1` | `77e2ecd8` | this change |
| --- | --- | --- |
| cold | 24.19B | 23.03B |
| warm | 12.19B | 11.65B |
| warm, ownership only | 1.73B | 1.21B |
| `MS_CACHE=off` | 18.51B | 18.49B |

* Facts identical to main on 663,856 module dumps (`uses`, `last`, `result_borrows`, closers), and identical with modules run in reverse order.
* Not done, measured: a shared list of callables per module. Enumeration is 1.56M of 38.8M ownership instructions on a one-line program.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/own/own.c` | `ms_own_begin`/`ms_own_module`/`ms_own_end`, tiers | conform (5,958 fixtures), corpus diff |
| `src/compiler/own/*.c` passes | one module per call | facts dump against main |
| `src/compiler/own/own_cache.c` | key from `mod_key`; relay rule from types | `ctest -R cache_run`, new diagnostics fixture |
| `src/compiler/check/program.h` | drop `own_key`, `has_own_key`, `own_cached` | build |
| `src/compiler/check/mod_cache.c` | key covers written `&` in results and fields | `cache_run` (`ref_probe`, `field_probe`) |
| `src/driver/backend.c` | object key without `own_key` | `cache_run` |

## Alternatives considered

* Do nothing: the wave scheduler stays (about 200 lines) and stages 2 and 3 keep a program-order driver to work around.
* Delete the cache: 18.49B against 11.65B warm. Rejected on the numbers.
* Callee rule, "the error of a `&` result is always owned": rejects handing on a held Result whole, which is tested behavior. Measured: 18 fixtures fail (`tests/lang/ownership/borrowed-result-error-handed-on.ms` and others).
* Run ownership inside the body check of each callable: passes keep module-sized state indexed by node, so it adds a setup per callable today. It belongs with the single collector of stage 2.

## Stages

1. This PR: per-module driver, cache under the module key, relay rule from signatures. Check: conform identical, `count-check`, `ms check tools/ms1` instructions not higher.
2. One place table that every judge reads (own proposal).
3. Lowering reads ownership decisions instead of re-deriving them (own proposal).

