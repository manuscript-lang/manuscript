[Wiki](../index.md) › [Language](index.md)

# String positions are byte offsets, with no scalar index

Decision (Chinmay, 2026-11-15): `String.length()`, `slice`, `view`, `index_of`, `last_index_of`, and `scalar_at(offset, default)` all use UTF-8 byte offsets so every position is O(1) and positions compose. `scalar_length()` is the O(n) scalar count. `get`, `take`, `drop`, and `slice_scalars` are removed; walk characters with `chars()` or `scalars(text)`. A bound inside a scalar faults for `view` and clamps inward for `slice`; `pad_*` and `count("")` stay scalar-based.

Reason: scalar-index caching goes stale and turns UTF-8 loops quadratic (`design/proposals/byte-offset-strings.md`).

Apply when: working with `String` indexing, slicing, or UTF-8 iteration.
Evidence: `src/stdlib/core/intrinsics.ms`, `design/proposals/byte-offset-strings.md`.
Verify: non-ASCII `length()` and `index_of` return byte offsets; `String.get`/`take`/`drop` fail `ms check`.
