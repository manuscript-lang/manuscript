[Wiki](../index.md) › [Testing and conformance](index.md)

# Conformance expectations are frozen contracts

Decision: the corpus expectations were first recorded from the Go `ms` and are now the contract; the Go implementation is gone and is not needed to extend them. Fixtures tagged `aliasing` are excluded because the value-semantics migration changes them on purpose. Fix regressions rather than hiding them behind an expect-fail list.


Apply when: a conformance case fails, or a deliberate semantic change alters recorded output.
Evidence: [corpus README](../../../tests/README.md), runner.
Verify: `make conform` reports a nonempty plan with no unexpected failures or unexpected passes.
