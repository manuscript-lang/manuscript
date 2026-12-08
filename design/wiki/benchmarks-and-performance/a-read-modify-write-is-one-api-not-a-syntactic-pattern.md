[Wiki](../index.md) › [Benchmarks and performance](index.md)

# A read-modify-write is one API, not a syntactic pattern

Verified (2026-11-25): `Map.update(key, initial, change)` is lowered through `src/compiler/lower/lower_native_list.c` and inlined by `opt_probe` using the value descriptor (`MOP_TypeDesc`) for any value aligned up to a word. On `Int`/`String` keys with `Int`/`Float` values, `update` probes in line and only hits the runtime on an absent key; owning values use the runtime path so old values drop.

- Do not add syntactic matchers for `m.add(k, m.get(k)...)` or outline probes onto `msrt_map_slot_borrowed`; reuse the word-specialized probes (`word_map_symbol`).
- When comparing against a C baseline, match `Map`'s ordering, resize behavior, and removal semantics (unordered presized tables overstate gaps).

Apply when: a hot map idiom costs two lookups, or before adding a lowering fast path.
Evidence: `src/compiler/lower/lower_native_list.c`, `src/compiler/opt/opt_probe.c`, `tests/lang/stdlib/map-update-differential.ms`.
Verify: `ms test tests/lang/stdlib/map-update-differential.ms`; compare one program per spelling, median of many runs.
