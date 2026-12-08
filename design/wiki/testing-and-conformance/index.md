[Wiki](../index.md) › Testing and conformance

# Testing and conformance

Test layers, conformance corpus, fuzzing, and fixtures.

- [Choose the layer that can fail for the right reason](choose-the-layer-that-can-fail-for-the-right-reason.md): C tests, conformance corpus (`make conform`), and `tools/conform-run.ms`.
- [Expectations live in the test file, after the program](expectations-live-in-the-test-file-after-the-program.md): fixtures state expectations as trailing `// expect-` lines.
- [Conformance expectations are frozen contracts](conformance-expectations-are-frozen-contracts.md): recorded corpus expectations in `tests/` (`tests/expect-fail.txt` empty).
- [Corpus time is standard-library loads per process](corpus-time-is-standard-library-loads-per-process.md): stdlib load cost dominates single-file checks.
- [Do not accept an empty run](do-not-accept-an-empty-run.md): fail if a runner reports 0 tests run.
- [Group e2e tests by the standard-library module they compile](group-e2e-tests-by-the-stdlib-module-they-compile.md): group stdlib regressions to cut redundant Release compilation.
- [Fixtures follow current idiom, except where they test the old form](fixtures-follow-current-idiom-except-where-they-test-the-old.md): keep fixtures idiomatic unless testing removed spellings.
- [Format parsers run the published suites](format-parsers-run-the-published-suites.md): embed official format suites with shrinking expect-fail lists.
- [Fuzz regressions become observable tests](fuzz-regressions-become-observable-tests.md): `tools/conform.ms` (`fuzz-gen`/`fuzz`) and `tools/ownership-fuzz.ms`; keep minimized repros as regression tests.
- [Source tests return Result and run through `ms test`](source-tests-return-result-and-run-through-ms-test.md): use `@std/test/test.ms` Result assertions and pipes.
- [Numeric tests use boundary values and an exact reference](numeric-tests-use-boundary-values-and-an-exact-reference.md): boundary values and `BigInt`/`BigRat` references.
- [Scaling gate compares growth ratios, not wall time](scaling-gate-compares-growth-ratios-not-wall-time.md): `make scaling-check` checks algorithmic scaling at 1k/10k/100k.
- [The resource matrix generates every operation, call form and argument form](resource-matrix-generates-every-operation-and-call-form.md): `make resource-matrix` (`nightly-safety.yml`) checks `made-N`/`closed-N` parity.
- [The close matrix generates every resource shape and construct](close-matrix-generates-every-shape-and-construct.md): `make close-matrix` (`nightly-safety.yml`) checks `close` across shapes/constructs.
- [Conformance is the golden suite](conformance-is-the-golden-suite.md): avoid duplicating corpus coverage in C tests.
- [Poisoned slots make a stale view fail in every build](poisoned-slots-make-stale-views-fail-in-every-build.md): `MS_POISON_SLOTS=1` (`make poison-check`) catches dead-slot reads deterministically.
- [Random programs with a Python model find ownership bugs the corpus misses](random-programs-with-a-python-model-find-ownership-bugs.md): differential grammar fuzzing against a reference model.
- [The counting runtime is the stats preset](the-counting-runtime-is-the-stats-preset.md): `cmake --preset stats` drives leak, cancel, and count gates (0 corpus leaks).
- [Replaying the corpus against a self-hosted `ms` needs `MS_STDLIB_DIR`](self-hosted-conformance-needs-the-stdlib-directory.md): the runner clears the environment, so imports of `@std/...` fail.
- [The C `ms` replays the command fixtures](the-c-ms-replays-the-command-fixtures.md): `conform` no longer builds ms1; a fixture the two disagree on is a real difference.
