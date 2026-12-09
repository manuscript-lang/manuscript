[Wiki](../index.md) › [Compiler and build](index.md)

# Compiler line cuts that measured as losses

Verified (2026-12-09, `43afe568`, ms1 164k lines, `MS_CACHE=off`): these shrink routes break the no-loss rule ("no lost features, speed or caches", Chinmay 2026-12-09). Do not retry them without a new idea.

- Ownership checks on MIR: `ms check` and the LSP do not lower today (load 130 ms, check 342 ms, own 772 ms). Moving the body checks would add lowering (about 400 ms) and delete only about 130 ms of moves and liveness, since `uses`, `taken` and result-borrow inference must stay before lowering: about 19% slower check for about 1.1k lines.
- Deleting `emit_passes.c` copy-forwarding: guard-append +190%, guard-resultvar +50%, guard-strcmp +27% (`MS_CACHE=off make perf-counts`). The emitter's `inttoptr` round trips need it.
- Deleting `copyelim`: flat in callgrind but `count-check` allocation counts rise. `MS_CACHE` is a mode (`off`, `verify`), not a directory; with the cache on, an `MS_OPT_OFF` or emitter experiment reuses old objects.
- One backend walker for LLVM and Cranelift: about 1.2k lines saved; LLVM-only shapes (TBAA, `llvm.assume`, parameter attributes, `!prof`, narrowing, `sret`) each need a hook. See `core-mir-ops.md`.
- A shared dataflow solver: the seven fixpoints are different analyses; about 150 lines.
- One backend walker, rechecked 2026-12-09: besides the hooks above, `emit/` alone carries `available_externally` copies, internal linkage when unsplit, cross-unit purity (hashed in cache keys), `nonnull`/`dereferenceable`/`sret` parameter attributes, `frame-pointer`/`uwtable`/`nomerge`, `!invariant.load`, inline clone and held-record fast paths, cell sharing and `poison_slots`, and the `--emit ir` path; an LLVM builder behind `cl_*` would be 2.5-3k lines, so the net is about 1.2k.
- Merging the reach walk (`check.c`) with the effects walk (`effects.c`): line-neutral. Effects needs holder, position and default-argument context per edge, reach runs only under `lazy_std`, and implementor targets depend on program-wide method tables, so edges cannot be cached in `MsFacts`.
- One cache codec: `mod_codec.c` and the codec part of `own_cache.c` (about 180 lines) are already single bidirectional walks; about 150 lines, not 1.5k.
- One reuse analysis plus a rewrite table in `opt/`: the reuse passes are `opt_strfuse.c` and `opt_strfast.c` (1.6k), mostly generated fast-path MIR that stays; about 400 lines on the path where strings regress +187% if it breaks.
- One front end (check + own + lower in one walk, 31.8k): its ownership half is the MIR-dataflow ownership loss above. It needs a new idea before a proposal.
- Replaying a recorded flat walk for the ownership passes (events with subtree ends, keyed by body): 5.54G to 5.51G (-0.5%) for about 120 lines. The hooks, not the recursive walker, carry the cost.
- Starting incremental uses inference from the second whole-program run (`seen->runs >= 1` in `own/uses.c`): identical facts on ms1 and every fixture, but 0.2% slower; most callables are dirty after the first `taken` round.

Where the time is (2026-12-09, after #8648, 5.54G): `own/` 42% (`ms_own_uses_infer` 11%), check bodies 16%, parse 14%, lint 11%, the format check 7% (it re-parses normalised text). Wins that held came from lookups redone per node, not from fewer walks: sorted liveness sets (#8632), one-pass import lint (#8635), a method index by (name, receiver head) and memoised record and case answers (#8644), replayed escape inputs and a per-node call index (#8648); 7.79G to 5.54G.

Apply when: proposing a compiler shrink or a front-end speedup.
Evidence: [line budgets](../../proposals/c-compiler-line-budgets.md), [core MIR ops](../../proposals/core-mir-ops.md).
Verify: rerun the named measurement on the current commit before relying on a number.
