[Wiki](../index.md) › [Testing and conformance](index.md)

# Conformance expectations are frozen contracts

Decision: the corpus expectations in `tests/` are the frozen contract (recorded from `ms` via `ms run tools/conform-run.ms -- --record`). `tests/expect-fail.txt` holds any known differences with reasons (currently empty), and fixtures tagged `aliasing` are excluded from `run`/`check`/`test` because value semantics changed them on purpose. Remove an expect-fail entry when fixed; never add one to hide a new regression.


Apply when: a conformance case fails, or a deliberate semantic change alters recorded output.
Evidence: [corpus README](../../../tests/README.md), [expected failures](../../../tests/expect-fail.txt), runner.
Verify: `make conform` reports a nonempty plan with no unexpected failures or unexpected passes.
