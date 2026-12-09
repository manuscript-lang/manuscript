[Wiki](../index.md) › [Compiler and build](index.md)

# Compiler line cuts that measured as losses

Verified (2026-12-09, `43afe568`, ms1 164k lines, `MS_CACHE=off`): these shrink routes break the no-loss rule ("no lost features, speed or caches", Chinmay 2026-12-09). Do not retry them without a new idea.

- Ownership checks on MIR: `ms check` and the LSP do not lower today (load 130 ms, check 342 ms, own 772 ms). Moving the body checks would add lowering (about 400 ms) and delete only about 130 ms of moves and liveness, since `uses`, `taken` and result-borrow inference must stay before lowering: about 19% slower check for about 1.1k lines.
- Deleting `emit_passes.c` copy-forwarding: guard-append +190%, guard-resultvar +50%, guard-strcmp +27% (`MS_CACHE=off make perf-counts`). Its address forwarding alone went away once MIR `ptr` values became LLVM `ptr` registers (see `addresses-are-llvm-pointers-handles-stay-words.md`).
- Deleting `copyelim`: flat in callgrind but `count-check` allocation counts rise. `MS_CACHE` is a mode (`off`, `verify`), not a directory; with the cache on, an `MS_OPT_OFF` or emitter experiment reuses old objects.
- One backend walker for LLVM and Cranelift: about 1.2k lines saved; LLVM-only shapes (TBAA, `llvm.assume`, parameter attributes, `!prof`, narrowing, `sret`) each need a hook. See `core-mir-ops.md`.
- A shared dataflow solver: the seven fixpoints are different analyses; about 150 lines.
- One backend walker, rechecked 2026-12-09: besides the hooks above, `emit/` alone carries `available_externally` copies, internal linkage when unsplit, cross-unit purity (hashed in cache keys), `nonnull`/`dereferenceable`/`sret` parameter attributes, `frame-pointer`/`uwtable`/`nomerge`, `!invariant.load`, inline clone and held-record fast paths, cell sharing and `poison_slots`, and the `--emit ir` path; an LLVM builder behind `cl_*` would be 2.5-3k lines, so the net is about 1.2k.
- Merging the reach walk (`check.c`) with the effects walk (`effects.c`): line-neutral. Effects needs holder, position and default-argument context per edge, reach runs only under `lazy_std`, and implementor targets depend on program-wide method tables, so edges cannot be cached in `MsFacts`.
- One cache codec: `mod_codec.c` and the codec part of `own_cache.c` (about 180 lines) are already single bidirectional walks; about 150 lines, not 1.5k.
- One reuse analysis plus a rewrite table in `opt/`: the reuse passes are `opt_strfuse.c` and `opt_strfast.c` (1.6k), mostly generated fast-path MIR that stays; about 400 lines on the path where strings regress +187% if it breaks.
- One front end (check + own + lower in one walk, 31.8k), rechecked 2026-12-09: blocked four ways. `taken` is a whole-program fixpoint (`own/uses.c` loops `run_taken`), so a use's move or borrow mode is unknown while check walks a body; check retypes arguments and rewrites recorded facts (`check/calls.c`), so emitted MIR would need rollback; `.msmod` caches the facts lowering reads; body typing is about 4.25k of check's 14.5k.
- An ownership event trace (one classifier, passes as transfer functions over events): `live.c` keeps its set algebra, loop fixpoint and lambda/break handling, and `moves.c` is rules keyed on flags and types with about 30 lines of walking, so the trace producer costs more than the shape switches it replaces.
- Sharing one walk between the syntax lints (imports, matches, calls, promises, terse) through a visitor fan: 4.26G to 4.23G (-0.7%) for +146 lines. Sharing one scope walk between the changes and unused-binding checks: -0.4% for +42 lines.
- Callee summaries for lowering (`callee_consumes`, `answers_argument`, `returns_places` in `lower/` re-walk callee bodies per call): the type-independent parts net about 10-150 lines once a facts column and its `own_cache.c` codec field are added; `returns_places` depends on MIR layout and generic substitution and stays in lowering.
- Replaying a recorded flat walk for the ownership passes (events with subtree ends, keyed by body): 5.54G to 5.51G (-0.5%) for about 120 lines. The hooks, not the recursive walker, carry the cost.
- Starting incremental uses inference from the second whole-program run (`seen->runs >= 1` in `own/uses.c`): identical facts on ms1 and every fixture, but 0.2% slower; most callables are dirty after the first `taken` round.

How much is live (2026-12-09, gcov build of `src/compiler`, all 5948 fixtures in Debug and Release plus `count-check`, `MS_CACHE=off`): 89% of 50.3k executable lines ran. Never-run code is mostly the module and ownership caches (off for the run), the package solver, other-platform link code, error paths no fixture triggers and benchmark-only fast paths. A structural clone scan (identifiers normalised, 8-line windows) finds 20 duplicate windows in the whole compiler. Large cuts therefore remove working code, not dead or copied code.

Where the time is (2026-12-09, after #8648, 5.54G): `own/` 42% (`ms_own_uses_infer` 11%), check bodies 16%, parse 14%, lint 11%, the format check 7% (it re-parses normalised text). Wins that held came from lookups redone per node, not from fewer walks: sorted liveness sets (#8632), one-pass import lint (#8635), a method index by (name, receiver head) and memoised record and case answers (#8644), replayed escape inputs and a per-node call index (#8648); 7.79G to 5.54G.

Apply when: proposing a compiler shrink or a front-end speedup.
Evidence: [line budgets](../../proposals/c-compiler-line-budgets.md), [core MIR ops](../../proposals/core-mir-ops.md).
Verify: rerun the named measurement on the current commit before relying on a number.
