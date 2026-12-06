[Wiki](../index.md) › [Testing and conformance](index.md)

# Fuzz regressions become observable tests

Verified: a fuzz-found failure becomes an observable regression test with the minimized input kept in the test before closing. `tools/conform.mn` implements `fuzz-gen` and `fuzz`, and `tools/ownership-fuzz.mn` exercises random move/borrow/closure programs.

Apply when: fixing a crash found by fuzzing or adding timing-sensitive tests.
Evidence: [corpus README](../../../tests/README.md), [conform.mn](../../../tools/conform.mn), [ownership-fuzz](../../../tools/ownership-fuzz.mn).
Verify: the minimized input lives in a regression test.
