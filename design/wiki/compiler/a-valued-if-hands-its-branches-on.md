[Wiki](../index.md) › [Compiler](index.md)

# A valued `if` hands its branches on

Verified (2026-12-03): the flow graph read each branch of an `if` as a statement, so a branch value such as `Ok(out)` only read `out`. The move flag of `out` stayed set, and `out` was dropped twice (once through the result). `xs.slice(0, 2)?` hung at exit with drops on. A branch of an `if` that has a value now uses the same mode as the `if` itself.

Apply when: giving an expression with branches (`if`, `match`) a rule in `flow.ms`; the branch values are operands of the whole, not statements.
Evidence: `tools/ms1/flow/src/flow.ms` (`Builder.branch`), `tests/lang/ownership/look-list-slice-views.ms`.
Verify: `MS_DROPS=1 ms1 run tests/lang/ownership/look-list-slice-views.ms` exits 0.
