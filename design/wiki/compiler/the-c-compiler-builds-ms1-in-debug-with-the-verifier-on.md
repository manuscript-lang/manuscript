# The C compiler builds ms1 in Debug with the verifier on

`ms build compiler/cli/ms.toml --build-type Debug` (link the two shim libraries, as `tools/selfhost.ms` does) failed the MIR verifier in two places. Both are general bugs, found by shrinking the failing ms1 functions:

- A block parameter that joins a `var` with the value a branch assigns must stay owned by the scope that declared the `var`. `tag_params` in `mir_elab_tags.c` gave it the scope of the branch's call result when the call's failing exit disowned that result first, because only the first disowning block (by index) was kept and an error exit comes before the normal path. It now keeps every disowning block and asks whether any dominates the edge. Test: `tests/lang/ownership/join-param-after-failing-call-exit.ms`.
- `match name { Case(part) => .. }` on an optional narrowed by `name != null`, read for the last time, must hand its payload to the arms (`hands_on` in `fn_match`, as `fn_try` does). Reading it in place gave the arms a borrow they then took apart (`alt.take` of an `opt.get`). Test: `tests/lang/ownership/match-narrowed-optional-at-last-use.ms`.

`ms run` verifies after every pass, so a fixture in the run phase catches both; a Release build does not verify and would free twice instead.
