[Wiki](../index.md) › [Standard-library design](index.md)

# Lengths, counts and indexes are `UInt`; a missing position is `UInt?`, never `-1`

Decision (Chinmay, 2026-12-08/09): every length, count, capacity, index and offset of List, Bytes, String and CMemory is `UInt` (`UInt64`). Negative list indexes are gone, so the type no longer allows them. `var i = 0` stays `Int`; literals adopt the other operand's type. Mixing `Int` and `UInt` is a type error.

Hazards when migrating a function (each broke a test during the change):
- A `-1` sentinel becomes `UInt?` or a `NO_POS` maximum value. Compare it only with `==` and `!=`: `NO_POS > 0`, `NO_POS + 1` and `x < len` are wrong. Drop a `>= 0` guard only when the value can no longer be the sentinel.
- `xs.length() - 1`, `i - 1` and countdown `while i >= 0` fault on an empty collection or at zero. Write `while i > 0 { i -= 1 }` and guard the subtraction.
- A "no limit" `UInt` equals `NO_POS`; do not test that sentinel on a limit.
- Runtime externs declared in `.ms` must match the types lowering and `opt_strfuse.c` create (`call.rt: <name> argument N has type X but Y is expected`).
- `ms check` skips files under `src/stdlib`; check a copy outside it, or an unused function's error appears only as an ICE at lowering.

Apply when: changing a collection, Bytes, String or stdlib signature that takes or returns a position, count or length.
Evidence: [proposal](../../proposals/uint-lengths-and-indexes.md), `tests/lang/lists/`.
Verify: `ms test` on `tests/lang/stdlib` with an empty list and a missing-position case.

## The counter rule

No loop runs 2^62 steps, so a counter never reaches `MIR_COUNTER_LIMIT` (`src/compiler/mir/mir.h`). The range pass bounds every counter by it, and range lowering clamps an unsigned bound of 2^63 or more to `INT64_MAX` when the start is below it (LLVM then sees a non-negative trip count; `lz` was 7.5% slower without it). Both read the one constant; change the rule there, not in either place.

## Quantities and OS ids are `UInt` too (2026-12-10)

Chinmay: a value that is never negative is `UInt`, not `Int`. The monotonic clock (`monotonic_ns`, from `uv_hrtime`), memory sizes, CPU counts, usage counters, and user/group ids are `UInt`; an id the OS may lack (Windows uid/gid) is `UInt?`.

Stay `Int` because the value is signed by meaning: `Duration` and `Timestamp` (differences, pre-1970), priorities, signal numbers, HTTP status, `pid` (`kill` takes a negative pid for a process group), bit patterns, `compare` results.

A reading that is later subtracted (`heap_used`, `resident`) faults on a decrease: write `if now > before { now - before } else { 0 }`.

Also `UInt16` for ports and DNS priority/weight/port (`Url.port UInt16?`), and `UInt` for file ids, sizes and modes (`FileInfo`, `chmod`); `chown` ids are `UInt?` where null leaves the id.

Stay Int on purpose: `exit_code` (a signal death is -1 and a status is a small process-ABI integer) and `Instant.tick` (`shift` may go below the process start and `difference` is signed). `UserInfo.uid/gid` are `UInt?`: a C row that reports -1 becomes `row.uid.to_uint64()` in Manuscript, so no row change is needed.
