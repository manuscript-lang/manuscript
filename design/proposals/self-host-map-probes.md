# Inline map probes for the self-hosted compiler

* Status: **Proposed** (2026-12-03, checked at `main` 291fd2ab; skeptical review: approve with changes, applied below; step 2 waits on step 1 numbers)
* Authors: Claude (Chinmay's self-hosting push)
* Implementation: not yet implemented
* Issue: #7826
* Direction: Chinmay, "write idiomatic manuscript that's as fast as C"; "no raw memory or byte primitives in Manuscript" (`design/proposals/retire-ms-rt-hot.md`)

## Summary

- Problem: ms1 calls the runtime's descriptor-driven `msrt_map_get` / `msrt_map_add` for every map access. `bench/perf/kernels` `map_count_2M` is 2.4x C `ms` (16 ms against 11 ms after the one-probe `Map.update`; 25 ms before).
- Change: let the emitter pick a fixed-layout probe for `Map[Int, word]`, `Map[String, word]`, `Set[Int]` and `Set[String]`, as C `ms` does, in two steps: specialized runtime entry points, then an inlined MIR probe.
- Decision requested: approve the two-step order, and that step 2 may add bit and raw-load ops to ms1's MIR.

## Motivation

Measured with callgrind on `Map[Int, Int]`, 2 million `update` calls over 5003 keys (`wordfreq` in `bench/perf/kernels/ms/src/main.ms`):

| | instructions | per call |
| --- | --- | --- |
| C `ms` | 148 M | 74 |
| ms1, get then set | 547 M | 273 |
| ms1, one probe (merged next) | 321 M | 160 |

The remaining gap is `ms_map_get` (206 M for 4 M probes, about 50 per probe) and `ms_unwinding` (28 M, a fault check after every runtime call). C inlines a probe that reads the map's seven words directly (`src/compiler/opt/opt_probe.c`), so a hit is the hash, one index load, one compare and the value address, in the caller where it fuses with the key computation.

## Detailed design

### Step 1: specialized entries (small)

The runtime already stores the slot layout for these shapes (`src/runtime/core/map*.c`). Add `msrt_map_get_ptr_int` and `msrt_map_get_ptr_str` (and set `contains`) that resolve the key kind once, in the emitter from the declared key type, instead of on every call in `probe_inline` (`src/base/map.c:68-90`), and skip the `is_unwinding()` call on a hit (`src/base/map.c:114`), which only the `desc_keys` path (`:83`) can need: hashing and comparing an `Int` or `String` key cannot fault. The runtime already has a descriptor-free insert (`insert_int_word`); the get path follows it. First ask whether hoisting the existing kind dispatch into one entry per kind is enough, rather than adding entries. The emitter chooses them when the key type is `Int` or `String` and the value is one word, in `MOP_MAP_GET`, `MOP_MAP_CONTAINS` and `MOP_MAP_UPDATE`, both backends. The choice follows the declared key and value types (a second shape is tested: `Set[String]` and a value with align 1 or 2), never a name or a benchmark. The generic path stays for every other shape.

Expected: removes descriptor dispatch and the unwinding check, The 50 to 25 instruction estimate is unmeasured; the first task is a callgrind per-function split of `ms_map_get` (layout setup, kind branches, unwinding check) and the PR reports the real number. Cost: three runtime functions and their `ms-sig` lines; no MIR change.

### Step 2: inline probe (the C design)

An optimizer pass `opt/src/probe.ms` replaces those calls with a generated function, marked always-inline, that loops over the index with the same hash and tag test as `src/base/map.c` and `src/base/table.c`. This needs three MIR additions that ms1 lacks today:

- integer `xor`, `shl`, `shr`, a bitwise `and` (the existing `MOP_AND` may be bool-only) and an unsigned multiply-high (`pb_fold`, `opt_probe.c:80`), plus the inline-string and runtime-call fallback of `pb_string_hash`;
- `MOP_LOAD` and `MOP_PTR_ADD` on an `i64` pointer, read-only, produced only by this pass, never by lowering of user code, so no raw memory reaches the language;
- an always-inline marker on `MirFunc`, honored by `opt/src/inline.ms` before its fault gate (the stack-growth thread is lifting that gate separately; this does not depend on it).

The generated function reads the map by its memory form (slots, index, length, used, capacity, mask, descriptor) and falls back to the runtime call on a miss it cannot decide. The runtime hash and the MIR hash change together; a unit test hashes the same 10 000 keys both ways.

### Not changed

User syntax, map semantics, iteration order, fault behavior, and the C compiler.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/runtime/core/map*.c`, `map.h` | specialized entries (step 1) | `ctest` map tests; `tests/lang/maps/*` |
| `compiler/emit`, `compiler/emit_cl` | pick the entry by key type | `emit_test.ms` IR contains the entry |
| `compiler/mir` | `xor`, `shl`, `shr`, load, ptr add, always-inline flag (step 2) | `mir_test.ms` verify |
| `compiler/opt/src/probe.ms` | the pass (step 2) | hash agreement test; kernels checksums |

## Alternatives considered

- Threshold: step 2 is worth its new MIR ops only if step 1 leaves a `Map[Int, ...]` loop above 1.2x C `ms`; the review predicts about 1.4x after step 1, so step 2 is expected.

- Do nothing: `map_count` stays 1.5x to 2x C, and every `Map[Int, ...]` hot loop with it.
- Step 1 only: closes about half the gap with no new MIR, but a call per probe stays. It is the safe first PR.
- Make the generic runtime probe faster for all shapes: the descriptor indirection is the cost; specializing by shape is what C does and measured.
- Write the probe in Manuscript source in the stdlib: needs raw memory in the language, which Chinmay ruled out.

## Open questions

- Whether `Set[String]` and `Map[String, word]` share one hash path with C's short-string rule (two-word keys under 16 bytes); step 2 should copy `opt_probe.c` exactly.

## Testing

`bench/perf/kernels` checksums equal C `ms` in Release and Debug; callgrind per-function diff on `wordfreq` before and after each step; `tests/lang/maps` under ms1 against C `ms` output.
