[Wiki](../index.md) › [Testing and conformance](index.md)

# Conformance expectations are frozen contracts

Decision: the corpus expectations in `tests/` are the frozen contract (recorded from `ms` via `ms run tools/conform-run.ms -- --record`). Fixtures tagged `aliasing` are excluded from `run`/`check`/`test` because value semantics changed them on purpose. Fix regressions rather than hiding them behind an expect-fail list.


Apply when: a conformance case fails, or a deliberate semantic change alters recorded output.
Evidence: [corpus README](../../../tests/README.md), runner.
Verify: `make conform` reports a nonempty plan with no unexpected failures or unexpected passes.
