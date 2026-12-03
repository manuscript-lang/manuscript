# A read-only split needs no heap list

`String.split` is declared `hold ... List[&String]`: its pieces view the text. ms1 used to call the copying `msrt_string_split`, so every piece over the inline limit was a heap string and every call a heap list (`logstats` 4x, `grep` 2.7x, `sortrecords` 2.7x slower than C). Two changes match C:

- `MOP_STR_SPLIT` emits `msrt_string_split_view` (pieces view the text). The own checker already binds a split result to the text it came from. Not yet covered by ms1's checker: returning or storing a split without `hold`/`.clone()` (C rejects it; ms1 accepts it, and the pieces then dangle).
- The `splitview` pass (`compiler/opt/src/splitview.ms`, run per function in `optimize_func_in_place`) rewrites a split whose list is only read: `MOP_STR_SPLIT_FRAME` calls `msrt_string_split_view_into` with an eight-piece buffer in the frame (heap list for a longer text or more pieces). "Only read" means: the value, or the one local it is stored in, is used only by `list.len` and `list.get` (and the drop); any other use, including storing a load of that local into another local, keeps the heap list.
- The buffer is one alloca per op (LLVM hoists it to the entry block; Cranelift uses a static stack slot), reused each iteration: the list is dead before the next one is built.
- `for x in text.split(sep)` builds no list: `LowerFn.lower_for_split` calls `MOP_STR_SPLIT_AT` (`msrt_string_split_at`) with a byte offset that advances by the piece and the separator; `at <= len` continues for a nonempty separator, `at < len` for an empty one. Fixture: `tests/lang/strings/for-over-split-visits-pieces-without-a-list.ms`. `grep` 67 to 49 ms (C 34), `logstats` 106 to 70 (C 59).
- Not done: splits seen after inlining, and a temporary `split(..)[0]` with a non-constant index.
- Not done: `for x in text.split(sep)` by byte offset (`msrt_string_split_at`), splits seen after inlining, and a temporary `split(..)[0]` with a non-constant index.
- `split(..)[0]` as `msrt_string_split_first` is not done; a temporary split list is leaked by the general temporary-drop bug (lead thread's area).

Fixture: `tests/lang/strings/split-read-in-place-needs-no-heap-list.ms`. Design: `design/proposals/self-host-split-views.md`.
