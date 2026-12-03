# `String.view` borrows the text

`text.view(start, end)` lowered to `HK_STR_SLICE`, the copying `msrt_string_slice`, so every view of a long text was a heap copy (3M views of 200 bytes: 306 ms, against 35 ms as a view). It is now `HK_STR_VIEW` -> `MOP_STR_VIEW` -> `msrt_string_view`, which makes a view string (an inline copy when short, as C does). `slice` keeps the copy.

The own checker treats `HK_STR_VIEW` like `HK_STR_SLICE` (reads its receiver; the `trim` of a temporary view is reported). ms1's checker still does not reject a view that outlives its text where C does; that gap belongs to the checker threads. Fixture: `tests/lang/strings/view-borrows-the-text-without-copying.ms`.
