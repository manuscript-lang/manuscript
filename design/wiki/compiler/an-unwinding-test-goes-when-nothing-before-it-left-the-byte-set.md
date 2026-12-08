[Wiki](../index.md) › [Compiler](index.md)

# An unwinding test goes when nothing before it left the byte set

Verified: the test after a list read also reports a cancel set by anything earlier, so proving the read in range is not enough to remove it. `tools/ms1/opt/src/unwind.ms` keeps a test unless the byte is clear: a `DROP` sets it only when the dropped type holds a closure, promise, set or interface box (`drop_runs_user_code`); a `LIST_GET` with no test right after it leaves the function at once on a fault and sets nothing; a read the range analysis proved in range (`range_list.ms`: a counter below `len(L)`) sets nothing. With these the `closures` pipeline went from 347M to 234M instructions, equal to the C-built compiler, because the leftover test kept the filter-to-sum loops from fusing.

Apply when: changing what a `DROP` or a list access does to the byte, or adding an emitter path that falls through after a fault.
Evidence: `design/proposals/range-list-length.md`, `tools/ms1/opt/src/unwind.ms`, `tools/ms1/opt/src/range_list.ms`, `tests/lang/faults/index-below-length-and-beyond.ms`.
Verify: callgrind on `(0..1000).map(..)` then `xs.map(..).filter(..).sum()` 20000 times: about 234M instructions.
