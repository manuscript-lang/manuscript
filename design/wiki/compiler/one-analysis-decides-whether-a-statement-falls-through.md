[Wiki](../index.md) › [Compiler and build](index.md)

# One analysis decides whether a statement falls through

Decision (Chinmay, 2026-12-09): the "reachable fallthrough" check and the unreachable-statement lint (MSL103) read one analysis, `ms_check_stmt_flow` in `src/compiler/check/scope_walk.c`. Before, the checker had its own coarser walk that saw a never-returning call only as a whole statement, so it rejected code the lint knew never reached the closing brace.

```ms
fn h() Int {
    take([panic("no")])
}
```

This is accepted now: `panic` runs first, so `take` is never called and the brace is never reached.

- A call that did not check (no type, resolved callee) as a statement of its own, or as the value of a match arm, makes the flow `unsure`: the function gets no fallthrough report on top of the call's own error. Inside a bound or assigned value it is taken to return, as before.
- The lint ignores `unsure`; it only runs on programs that check.

Apply when: changing how a statement or expression can leave (new statement kinds, `Never`, loops), or adding a lint that asks about reachability. Extend `ms_check_stmt_flow`; do not write a second walk.

Evidence: `tests/diagnostics/accepted/accept-never-call-inside-expression-ends-function.ms`; conformance and the `lint-unreachable` command fixture unchanged.
