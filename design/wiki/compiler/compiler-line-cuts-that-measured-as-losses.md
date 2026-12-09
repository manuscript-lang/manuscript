[Wiki](../index.md) › [Compiler and build](index.md)

# Compiler line cuts that measured as losses

Verified (2026-12-09, `43afe568`, ms1 164k lines, `MS_CACHE=off`): these shrink routes break the no-loss rule ("no lost features, speed or caches", Chinmay 2026-12-09). Do not retry them without a new idea.

- Ownership checks on MIR: `ms check` and the LSP do not lower today (load 130 ms, check 342 ms, own 772 ms). Moving the body checks would add lowering (about 400 ms) and delete only about 130 ms of moves and liveness, since `uses`, `taken` and result-borrow inference must stay before lowering: about 19% slower check for about 1.1k lines.
- Deleting `emit_passes.c` copy-forwarding: guard-append +190%, guard-resultvar +50%, guard-strcmp +27% (`MS_CACHE=off make perf-counts`). The emitter's `inttoptr` round trips need it.
- Deleting `copyelim`: flat in callgrind but `count-check` allocation counts rise. `MS_CACHE` is a mode (`off`, `verify`), not a directory; with the cache on, an `MS_OPT_OFF` or emitter experiment reuses old objects.
- One backend walker for LLVM and Cranelift: about 1.2k lines saved; LLVM-only shapes (TBAA, `llvm.assume`, parameter attributes, `!prof`, narrowing, `sret`) each need a hook. See `core-mir-ops.md`.
- A shared dataflow solver: the seven fixpoints are different analyses; about 150 lines.

Where the time is: `own/` is 42% of `ms check` instructions, AST liveness (`own/live.c`) about 22%, `ms_own_uses_infer` 11%; twelve `own` passes each walk every callable (`own.c:18-30`).

Apply when: proposing a compiler shrink or a front-end speedup.
Evidence: [line budgets](../../proposals/c-compiler-line-budgets.md), [core MIR ops](../../proposals/core-mir-ops.md).
Verify: rerun the named measurement on the current commit before relying on a number.
