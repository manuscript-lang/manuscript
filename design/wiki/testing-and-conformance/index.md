[Wiki](../index.md) › Testing and conformance

# Testing and conformance

Test layers, conformance corpus, fuzzing, and fixtures.

- [Expectations live in the test file, after the program](expectations-live-in-the-test-file-after-the-program.md): fixtures state expectations as trailing `// expect-` lines.
- [Conformance expectations are frozen contracts](conformance-expectations-are-frozen-contracts.md): recorded corpus expectations in `tests/` (`tests/expect-fail.txt` empty).
- [Fixtures follow current idiom, except where they test the old form](fixtures-follow-current-idiom-except-where-they-test-the-old.md): keep fixtures idiomatic unless testing removed spellings.
- [Source tests return Result and run through `ms test`](source-tests-return-result-and-run-through-ms-test.md): use `@std/test/test.ms` Result assertions and pipes.
- [Conformance is the golden suite](conformance-is-the-golden-suite.md): avoid duplicating corpus coverage in C tests.
