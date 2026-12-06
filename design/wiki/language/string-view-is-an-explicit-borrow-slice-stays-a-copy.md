[Wiki](../index.md) › [Language](index.md)

# String.view is an explicit borrow; slice stays a copy

Decision (Chinmay, 2026-11-09): O(1) substrings are explicit borrows checked by the borrow checker, not compiler elision. `String.view(start, end)` borrows `&String` (faults on bad or mid-scalar bounds, freezes the receiver while the view lives, needs `.clone()` to store or return), while `String.slice(start, end)` returns an owned `String` and clamps out-of-range or mid-scalar bounds without failing (`src/stdlib/core/intrinsics.mn:150`).

Note: `String` of 15 bytes or less is always inline (`string_eq_call`, `starts_with`, `clone`, and map probes rely on that invariant), so short `String.view` results copy inline; `Bytes` has no inline form, so `Bytes.view` and `String.view_bytes` borrow any slice.

Apply when: adding a borrowed accessor to a native type or changing `String`/`Bytes` substrings.
Evidence: `design/proposals/string-view.md`, `src/stdlib/core/intrinsics.mn:150-160`, `src/compiler/check/calls.c`.
Verify: storing a `Bytes.view` or `String.view` of a place without `.clone()` fails `mn check`.
