[Wiki](../index.md) › [runtime](index.md)

# Test helper rules

Test plans, fixtures, fault assertions and helpers that must not duplicate test blocks. Each section is one lesson.

## Testing helpers do not duplicate test blocks

Decision: the user removed `describe` and `it` callback helpers because wrapping those steps in an existing `test` block duplicates grouping without creating independently selectable or reported cases. Keep assertions directly usable in ordinary test blocks; do not restore these wrappers without a new direction.


Apply when: adding BDD helpers or test suite grouping.
Evidence: the user's explicit removal request; [testing declarations](../../../src/stdlib/test/test.ms).
Verify: standard testing exports contain assertions, fail and skip, with no callback suite wrappers.

## Test plans distinguish declarations from executions

Verified: listing and fail-fast complete a plan with unrun entries; repeat creates separate indexed executions of one declaration. Reader completion must account for skip and intentional unrun outcomes without masking an active incomplete test. `ms test` runs every test file at once in one process, each file in its own promise (design contract).


Apply when: changing test options, event reporting, or testing helpers.
Evidence: test runner lowering, testing lowering, [helper contracts](../../../src/stdlib/test/test.ms), [testing fixture](../../../tests/lang/stdlib/testing.ms).
Verify: list executes no bodies, fail-fast retains later not_run entries, repeated names retain indices, and fault assertions propagate cancellation and skip.

## File fixtures own a separate lifetime from each test

Decision: the user chose an ordinary local `make_fixture()` convention and a concrete return type implementing TestHooks; tests use the implicit fixture binding, while hooks use self. No additional declaration or nesting is required. Omitted hooks are no-ops elaborated only for the canonical standard interface; written hooks retain ordinary signature checking and dispatch.

Apply when: changing fixture injection, runner hook ordering, or default hooks.
Evidence: fixture lowering, [fixture fixture](../../../tests/lang/stdlib/testing-fixture.ms), [testing declarations](../../../src/stdlib/test/test.ms).
Verify: no setup for `--list`, one construction per file and repetition, per-file isolation, ordinary interface calls to omitted hooks, and failure/cancellation cleanup with preserved machine outcomes.

## Fault assertions need their own cleanup boundary

`expect_fault` and `catch_fault` run the operation as a `Placement.Here` promise and read the fault report from `wait()` (error kind `EIO`, `details["report"]`), the same on every platform; the Rust fork and Windows in-process trap are gone. A fault inside a promise exercises the real unwinder, so a leak or double free that the fork hid now fails the leak sweep: a faulting comparator in a generated sort freed the original list's elements (shadow copies and sort scratch own nothing, role `MR_RAW_SLOTS`; fixture `sort-driftsort-shapes.ms`). A test that needs the process to exit on a fault spawns a new process instead: fixtures `fault-exits-process.ms` and `fault-exit-runs-open-scope-closes.ms` check the exit status and that open scopes close first.

Apply when: changing fault assertions or cleanup contexts.
Evidence: [fault assertion helpers](../../../src/stdlib/test/test.ms), process exit on fault, [issue #920](https://github.com/manuscript-lang/manuscript/issues/920).
Verify: a faulting operation runs its cleanups LIFO and leaves the caller's pending; nested assertions retain their own reports.

## Tests run as promises; a file is the unit

Decision (Chinmay, 2026-11-14): `ms test` compiles one binary and runs every test file at once in a `Placement.Spread` promise; a file's tests run in order on one shared fixture. A fault stops the rest of its file; `skip(reason)?` is an `ESKIP` error so it ends only its test; a test that never waits is stopped by killing the process (cancellation is cooperative), and other files' unfinished tests rerun in a new process. Do not reintroduce a process per test or a second runner lane. A promise made in a loop reads loop variables in place (#3845): the harness uses a fork-join tree. Generated code that recurses without a stack-depth check overflows a promise task's 512 KB slot where the main task's 256 MB stack survived (#3851, #3857).

Apply when: changing `ms test`, the harness, fixtures, timeouts or output capture.
Evidence: [proposal](../../proposals/promise-test-runner.md), [harness](../../../src/stdlib/internal/test_runner.ms), host.
Verify: the conformance test phase passes; `ms test` on a spinning test names it as timed out and finishes the other files.

## The runner is compiled with every test build, so it stays small

Verified (2026-12-09): moving `ms test` supervision (selection, timeouts, rerun, reports) from `src/cli` into the stdlib runner was measured and rejected. Check, own, lower and opt run over everything reachable from the test entry on every build, even when every stdlib object is a cache hit, so each module the runner imports is paid for on each edit-and-rerun: importing process, fs, regex, quote and base64 took a one-test file from 126 to 183 ms in Debug and 273 to 481 ms in Release. A supervisor must also outlive a test that kills or hangs its process, so it is a second process (about 2 ms a run), and `--list`, a selection that matches nothing and the compile-error document need no executable today.

Apply when: adding imports or logic to `internal/test_runner.ms` or `test/test.ms`, or moving `ms test`/`ms bench` host work into Manuscript.
Evidence: [runner](../../../src/stdlib/internal/test_runner.ms), [host](../../../src/cli/test_run.c); `MS_BUILD_TIMES=1 ms test <file>` prints the phases.
Verify: time `ms test` on a one-test file after an edit, before and after the change; the front-end and lower/opt phases must not grow.
