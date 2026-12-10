# Runtime 10x C Reduction

* Status: Proposed (2026-12-07, checked against 57efc377; skeptical review: APPROVE WITH MINOR REVISIONS — add `allow_effect ffi` to `src/stdlib/math/math.ms` for libm `link_name` externs, clarify `exact_ffi` membership, and apply minor metadata/table fixes; revisions applied)
* Authors: Runtime maintainers
* Implementation: Wave 0 in progress (PR 1); Phases A–B pending

## Summary

- `src/runtime/` holds 67,815 C/H lines, ~75% (`hypothesis`) being stdlib logic, tables, and wrappers.
- Tighten `@std/` FFI containment, remove dead runtime C, and migrate subsystems to `@std/` in two gated phases toward <= 6,780 C/H lines.
- Approve Wave 0–1 execution and Checkpoint 1/2 progression gates.

## Problem

`src/runtime/` holds **67,815 lines** (`verified`, `57efc377`): `std/` 41,878 (9 `shape*` files
2,226), `core/` 20,196 (`ms_core` 11,159 + `ms_values` 9,037, incl. `ucd` 2,754 [`unicode*` 2,708
+ `ucd.h` 46]), `sys/` 2,909, `io/` 2,149, `entry/` 683 (totals include 785 `*_unit.c` lines:
`core/` 349, `std/` 366, `sys/` 70). `src/stdlib/` holds 55,010 `.ms` lines; caps forbid shifting
C into `src/base/` (10,394), `src/abi/` (405 <= 450), or `src/cli/` (11,497 <= 11,600).

Two compiler/runtime gaps block safe migration:
1. `@std/` wrappers calling `@std/c.ms` leak `"ffi"` while `@std/` `extern fn`s
   (`effects_scan.c:217-219`), `@std/c*` wrappers (`effects_reach.c:258`), and `@std/internal/*`
   user imports (`imports.c:187-189`) leak or bypass checks.
2. `@std/` lacks a bulk `ConstPtr[UInt8]` -> `Bytes` constructor (`msrt_bytes_from_ptr`).

## Proposed change

### 1. Sound `@std/` FFI tracking and `c_bytes.ms` (Wave 0 / PR 1)

- **Raw `extern fn` nodes:** In `effects_scan.c`, every `extern fn` whose `name` omits `msrt_`/`msstd_`
  (or is in a user module) gets `"ffi"` in `declared` (preserving extra effects) and `shields_ffi = false`, while runtime intrinsics enter the effect
  graph whenever annotated with explicit `// ms: effect ...` directives. In
  `effects_reach.c:242-253`, `directly_reaches` also matches `!nodes[target].project &&
  ms_bits_has(&out, target, bit)`, so `main` calling `@std/c*` or unshielded `@std/internal/*`
  helpers (`c_memory`, `open_library`, `ConstPtr.to_bytes`, `msrt_bytes_from_ptr`) requires
  `allow_effect ffi`. `src/stdlib/math/math.ms` adds `// ms: allow_effect ffi` alongside
  `std.random.read`.
- **Effective `shields_ffi`:** Non-`extern`, body-having callables in bundled `@std/` outside
  `@std/c.ms`, `@std/c/*`, and `@std/internal/*` (keeping `@std/internal/*` helpers such as
  `msrt_bytes_from_ptr` unshielded so user imports cannot bypass `ffi`) without `effect ffi` set
  `shields_ffi = true` when effective scope permits literal `"ffi"` (`(!above.has_allow ||
  exact_ffi(above)) && (!header.has_allow || exact_ffi(header)) && (exact_ffi(above) ||
  exact_ffi(header))`), where `exact_ffi(scope)` means `scope` contains at least one pattern literally
  equal to `"ffi"` (not `*`), so headers combining `ffi` and `std.*` shield cleanly. `pass_up`
  masks only `ffi_bit` from `graph->out`, updating `grew` only when `out` gains bits and preserving
  `graph->inner` and all `std.*` effects.
- **Bulk `Bytes` helper:** `src/stdlib/internal/c/bytes.ms` exports `// ms: effect ffi`
  `export extern fn msrt_bytes_from_ptr(src ConstPtr[UInt8], len Int) Bytes` (avoiding an import
  cycle with `@std/c.ms` -> `@std/bytes.ms`), exercised by `tests/lang/misc/c-bytes-from-ptr.ms`
  (`tools/stdlib-rules.ms:444-493`).

```ms
// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CSize, ConstPtr, bytes_ptr from "@std/c.ms",
)

export extern fn my_crc32(init CSize, buf ConstPtr[UInt8], len CSize) CSize

export fn crc32_bytes(data &Bytes) Int {
	len := data.length().to_uint64() or 0
	return my_crc32(0, bytes_ptr(data), len).to_int() or 0
}
```

*(Production stdlib C externs live in `@std/internal/`, wrapped behind shielded `@std/` facades.)*

### 2. Gated two-phase migration (`hypothesis` unless noted `verified`)

- **Wave 0 (PR 1):** Sound `shields_ffi` + `msrt_bytes_from_ptr`; delete dead symbols
  (`sys/*/sampler.c`, `bits.c` keeping `bits.h` `ms-op:`, `ms_promise_drain`/`ms_remote_drain`/
  `ASK_DRAIN`/`Ask.extra`/`Cold.{drain,grace}`/`ASK_OUTCOME`/`ms_promise_outcome`,
  `ms_sched_sample_window`, `stop_shield` keeping `reserved_stop_shield`, `MS_TOKEN_PEER`/
  `peer_tokens`, `ms_fault_built`/`OOM_MESSAGE_BYTES`, `SIGNAL_INTERRUPT`, `PipeCell.flush_pending`,
  `string_split.line_at`, `string_query.{is_empty,length}`, `msrt_string_write`,
  `bytes.{drop,length,is_empty,eq}` keeping `ms-op:`, `map.{get_or,copy}` +
  `lower_native_roles.c:42,55`, `list.clone` + `@method=List.clone`, `uint_{div,rem}`, dead
  `num_sized.c` bodies + `msrt_fault_int_*`) plus cleanups (`cancel.c:86` untracked
  `calloc`/`free` + delete `sys/*/heap.c`; 5-line `List.keys` in `collections.ms` + delete
  `list_range.c`; remove `MS_IO_BIT_KEEP`/`ms_io_forget`/`MS_WAIT_KEEP`/`ms_task_forget_fd`/
  `poll_forget`; remove `ring_bell`/`MS_TEST_WAKE`; remove `ms_queue_oldest`/`ms_frames_describe`
  and update `core_unit.c`; keep live `msrt_pipe_brief_wait`).
- **Phase A (Waves 1–3, -> ~20,000–21,000 C, ~3.3x cut):** Embed `ucd.bin` via `EmbedBlob.cmake`
  (byte-safe reads or `_Alignas(8)`); remove `num_sized` and `bytes.c` aliases; migrate
  `stdmath`/`checksum`/`unicode*`, `archive*`/`compress`/`crypto*`/`random*`/`time*`, `ws*`/
  `path*`/`fs_{glob,tree,copy,watch,tempdir}`, `bignum`/`bigint`, `regex*` (keeping `cli`
  `--match`/`--exclude` parity within `src/cli/` <= 11,600), `net*`/`tls*`/`system`/`process`/
  `run`/`command`/`http*`/`encoding`, perf-gated `ms_values` (~1,200 ABI left), and
  `sys/{fs,process}`; retain `shape*` (2,226), `http_engine.c` (427), `decimal*` (1,012), ~800
  thin C FFI shims (macros/varargs/structs), `ms_core` (~10,750), `io` (~2,100), `sys` (~1,750),
  `entry` (~650).
- **Phase B (Waves 4–5, gated on Checkpoints 1 & 2, -> <= 6,780 C, 10.0x cut):** Reconciled caps
  summing to **6,780**: `std/` (~4,465 -> <= 300: `shape*` 2,226 + `decimal*` 1,012 -> `.ms`, thin
  curl/sendfile <= 300); `ms_values` (~1,200 -> <= 800); `ms_core` (~10,750 -> <= 3,200: `pipe` 752,
  `group` 386, `cancel` 418, high-level `promise*` ~2,490, `timers`/`watch` 321, `frames`/`record`
  formatting ~550, `core_unit`/`alloc_unit` 349, plus ~2,280 high-level `park`/`token`/`task`/
  `worker`/`queue`/`isolate`/`sched` policy -> `.ms`); `io/` (~2,100 -> <= 950: `stdout` 286 +
  `pool` 333 + setup -> `.ms`); `sys/` (~1,750 -> <= 1,200: direct wrappers -> `@std/c/*`);
  `entry/` (~650 -> <= 330: `args`/`test_support` 225 + setup -> `.ms`).
- **Checkpoints 1 & 2:** Checkpoint 1 after Wave 1 (PRs 1–4, target ~51k C) and Checkpoint 2 after
  Phase A (target ~20–21k C) verify LOC caps, <= +1% on all 22 Release `perf-counts`,
  `bench/perf/{suite,stdlib,web,json}` (at C2), all 6 platforms green, and PR Linux CI < 540s.

## Fit with the language

Preserves Linux glibc 2.28 floor, musl `--static`, macOS, Windows, `tests/checks/c-layout` struct
checks (`platforms: all`), `libcurl`, Manuscript single-owner memory, and strict effect checks.

## Measured benefit

Baseline `src/runtime/` is 67,815 lines (`verified`, `57efc377`); Release `perf-counts` baseline is
captured across all 22 programs (`guard-*`, `interp`, `strings`, `lz`, `graph`). Phase A (~20–21k)
and Phase B (<= 6,780) maintain <= +1% Release perf, with `lazy_std.c` bounding compile-time cost.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/check/effects_*`, `math.ms` | Track non-intrinsic externs; effective `shields_ffi` | `tests/commands/check/` FFI tests |
| `src/stdlib/internal/c/bytes.ms`, `bytes.{h,c}` | Add `msrt_bytes_from_ptr` helper | `tests/lang/misc/c-bytes-from-ptr.ms` |
| `src/runtime/**/*.h`, `EmbedNativeSigs.cmake`, `lower_native_roles.c` | Drop dead `ms-sig:`/`get_or`; `@method=List.clone` | `ctest`, `conform` |
| `src/runtime/core/cancel.c`, `collections.ms` | Untracked `calloc`/`free`; 5-line `List.keys` | `leak-check`, `list-source-methods.ms` |
| `src/runtime/{core,io,sys,entry}/*`, `cmake/*` | Delete dead C; update `runtime.cmake`/`EmbedBlob` | `ctest`, `lint`, `count-check` |
| `src/stdlib/**` | Progressive `.ms` implementations + `ucd.bin` | `perf-counts`, `platforms: all` |

## Compatibility

Public APIs, fault exit codes, `--match`/`--exclude` regex behavior, and user `allow_effect ffi`
rules stay intact; tracking `@std/c*` `extern fn`s ensures `getpid`, `c_memory`, and `open_library`
propagate `ffi` consistently.

## Alternatives considered

1. **Stop after Phase A (~3.3x cut to ~20k–21k C):** Avoids scheduler/coroutine/`shape_*` migration
   and `.ms` compile-time growth, but misses 10x by > 3x; Checkpoint 2 decides Phase B readiness.
2. **Do nothing (keep 67,815 C):** Zero migration or compile-time risk (`55k -> ~90k` `.ms`), leaving
   ~61k C lines unreduced.
3. **Remove `curl` (`http_engine.c`):** Violates the owner rule keeping `curl`.
