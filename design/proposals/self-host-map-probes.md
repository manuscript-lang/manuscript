# Inline map probes for the self-hosted compiler

* Status: **Implemented for `Int` and `String` keys** (2026-12-03). Sets follow.
* Authors: Claude (Chinmay's self-hosting push)
* Implementation: `tools/ms1/emit/src/emit_probe.ms`, `tools/ms1/emit/src/emit_llvm.ms`
* Issue: #7826
* Direction: Chinmay, "write idiomatic manuscript that's as fast as C"; "no raw memory or byte primitives in Manuscript" (`design/proposals/retire-ms-rt-hot.md`)

## Summary

- Problem: ms1 calls the runtime's descriptor-driven `msrt_map_get`, `msrt_map_contains` and `msrt_map_get_ptr` for every map access. `bench/perf/kernels` `map_count_2M` was 2.0x C `ms`.
- Change: the LLVM emitter calls a generated `alwaysinline` probe for lookups in a map whose key is `Int` or `String`. The probe reads the runtime's map memory form and hash, so LLVM fuses it with the key computation and the use of the value.
- Decision: the probe is emitted as IR text by the emitter, not as a MIR pass. The language gets no raw memory, loads or pointer arithmetic, and no new MIR ops. C `ms` builds its probe in MIR (`src/compiler/opt/opt_probe.c`) because its MIR has raw loads; ms1's MIR has typed map ops, so the emitter is the smallest place that sees both the map type and the op.

## Motivation

Callgrind on `Map[Int, Int]`, 2 million `update` calls over 5003 keys (`wordfreq` in `bench/perf/kernels/ms/src/main.ms`):

| | instructions | per call |
| --- | --- | --- |
| C `ms` | 150 M | 75 |
| ms1, runtime probe | 307 M | 153 |
| ms1, inline probe | 109 M | 55 |

The runtime probe is about 100 instructions per call: the key-kind dispatch, the layout from two descriptors, and a call through `ms_unwinding` after the probe. Hashing and comparing an `Int` cannot fault, so none of that is needed.

## Detailed design

`probe_sym(module, map_ty)` answers the probe for a map type, or "" when there is none: the key is `Int` or `String` and the value aligns to 8 or less. A slot is the hash word, the key at 8 (8 or 16 bytes), the value at `align_up(8 + key size, align)`, and the stride rounded to `max(8, align)`, as `ms_map_layout_of` lays it out (`src/base/map.h`). One definition `@.probe_int.<stride>.<value_at>` is written per shape the module uses (`probe_definitions`).

The probe is the runtime's own algorithm: an empty map misses; `hash = ((k ^ K0) * K1) ^ umulhi(k ^ K0, K1) | live-bit`; the home index is `(hash ^ hash >> 32) & mask`; an index word whose top 32 bits match the hash names entry `low32 - 1`, compared by key; zero ends the search. `memory(read)` lets LLVM merge repeated lookups between writes.

`MOP_MAP_GET` uses it for plain number or flag values only: the runtime's copy of a string or list is not a bitwise copy. `MOP_MAP_CONTAINS` and the probe of `MOP_MAP_UPDATE` (which already probes once) use it for every value shape.

### Not changed

User syntax, map semantics, iteration order, fault behavior, the C compiler, and the Cranelift backend (Debug builds keep the runtime calls).

## Alternatives considered

- Do nothing: `map_count` stays 2x C, and every `Map[Int, ...]` hot loop with it.
- Specialized runtime entries (`msrt_map_get_ptr_int`): removes the dispatch but leaves a call per probe and a runtime change; the inline probe subsumes it.
- A MIR probe pass like C's: needs raw load and pointer ops in ms1's MIR for one consumer.
- Write the map in Manuscript source: needs raw memory in the language, which Chinmay ruled out.

## Open questions

- `Set[Int]` and `Set[String]` (`opt_probe.c` shapes `SET_PROBE_*`) are the next step with the same helpers; a set has no value, so the slot is 16 or 24 bytes.

## Testing

`tests/lang/maps/int-key-lookups-across-growth-and-removal.ms` (growth, removal, negative keys, six value shapes) and `string-key-lookups-across-lengths.ms` (keys of 0 to 100 bytes, in-word and heap strings), both checked against C `ms`; `emit_test.ms` checks the probe is used for `Int` and `String` keys and not for `Float` keys; `bench/perf/kernels` checksums equal C `ms`; the maps and sets fixtures under ms1 give the same results before and after.
