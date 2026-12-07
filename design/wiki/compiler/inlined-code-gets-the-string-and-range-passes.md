[Wiki](../index.md) › [Compiler](index.md)

# Inlined code gets the string and range passes

Decision (Chinmay, 2026-12-03): the MIR passes that read a whole function (`fuse_string_joins`, `grow_strings`, `view_splits`, `range_elide_func`) also run on a function after `inline_module` spliced a callee into it, as `forward_fold`, the dead-code sweep and `fuse_lists` already did. Before, they only saw the function as written, so a join chain, a growing string, a split view or a range proof that a helper's body completed was never seen (LLVM cannot redo these MIR rewrites).

Verified (2026-12-03): on `tests`-style code `fn bump(x Int) Int => x + 1` called as `t = bump(i)` in `for i in 0..1000`, `add.chk` becomes `add` in the caller. Across `bench/perf/suite`, only `graph`, `lz` and `sim` change in MIR (checks dropped), with no measurable run-time change (lz 0.196 s vs 0.195 s, sim 0.166 s, graph 0.379 s vs 0.366 s).

Apply when: adding a MIR pass that reads a whole function; call it in `inline_module`'s post-inline step as well as in `optimize_func_in_place`.
Evidence: `tools/ms1/opt/src/inline.ms`, test "range analysis sees the code a call brings in when the call is inlined" in `tools/ms1/opt/src/opt_test.ms`.
Verify: `ms1 build X.ms --emit mir --opt` shows no `add.chk` in the caller of an inlined `x + 1`.
