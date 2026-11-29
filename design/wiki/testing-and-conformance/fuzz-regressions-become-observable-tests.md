[Wiki](../index.md) › [Testing and conformance](index.md)

# Fuzz regressions become observable tests

Verified: a fuzz-found failure becomes an observable regression test with the minimized input kept in the test before closing. `tools/conform.ms` implements `fuzz-gen` and `fuzz`, and `tools/ownership-fuzz.ms` exercises random move/borrow/closure programs.

Apply when: fixing a crash found by fuzzing or adding timing-sensitive tests.
Evidence: [corpus README](../../../tests/README.md), [conform.ms](../../../tools/conform.ms), [ownership-fuzz](../../../tools/ownership-fuzz.ms).
Verify: the minimized input lives in a regression test.
