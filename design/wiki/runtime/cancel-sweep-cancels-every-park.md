[Wiki](../index.md) › [Runtime](index.md)

# The cancel sweep cancels each test at every park

Verified: `make cancel-sweep` (`tools/cancel-sweep.ms`) reruns each `tests/lang/stdlib` test with `MS_CANCEL_AT_PARK=k` for every park k on the `stats` runtime ([counting runtime](../testing-and-conformance/the-counting-runtime-is-the-stats-preset.md)) and fails when a cancelled run ends with more live blocks than the uncancelled one. Cancels leave by return ([cancellation and faults](cancellation-and-faults.md)). Reproduce one park with `MS_CANCEL_AT_PARK=k ms test file --test name`.

- It cannot see fd leaks (count `/proc/<pid>/fd`). Park counts are per process, so threaded tests vary. A cancel that ends the process (143) is not swept; `terminated by signal` is a leak hit.
- A park inside a shield (scope close, promise task-end drop) is not cancelled; the request is recorded for the next unshielded park (cancelling shielded parks made ~100 of 145 first hits false). Work started while its spawner is shielded is shielded too. An implicit close, including a discarded statement result, is always shielded (`implicit-close-shielded.ms`).
- A native that raises a cancel jumps out, so it must first free everything its frame owns, parameters included (`host.ms`).
- A promise holding closeable parts (a promise returned by a promise) must be closed with its type by compiled code; the runtime descriptor drop frees nothing, so use `msrt_promise_close` (`promise-cross-thread.ms`, several threads only).
- A baseline is not a regression: `http-hardening.ms` "close cancels a handler parked on a request body" ends with one 16 B block uncancelled too (#3083).
- A negative live count is a double free: record every address with `MS_STATS_TRACE=1`.
- Every call a lowering emits needs `fn_unwind_site` after it, including a `for` loop's `next` (without it `pipe.ms` leaked two blocks).
- The tools read `RUN` lines that `ms test` prints only with `--verbose`; `0 cancelled runs` means no coverage.

Apply when: adding a park, a cleanup, or a waiting native: `ms run tools/cancel-sweep.ms -- <file>`.
