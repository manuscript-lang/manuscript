# Self-hosting the Manuscript compiler and minimizing the C runtime

* Status: **Approved (Stage 0 implemented)** (2026-12-01, checked at `b1495fa3` / `v2026.11.0`; skeptical review findings applied; Stage 0 shims, `ms-bootstrap.lock`, `tools/gen-abi.ms`, and benchmarks verified)
* Authors: Antigravity
* Implementation: `self-host/stage0-foundation` (Stage 0 PR)
* Direction: Do not port C mistakes into Manuscript; bootstrap from `v2026.11.0`; keep zero perf/memory regression; port the runtime into Manuscript to shrink the unverified C black box and prepare for formal verification (owner direction, 2026-11-30).

## Summary

- Problem: 227k lines of C (`ms` + `src/runtime/`) do not dogfood Manuscript and form an unverified black box.
- Change: Build a cleaner Manuscript compiler from `v2026.11.0` and port pure runtime C into Manuscript, leaving a minimal C micro-kernel.
- Decision requested: Approve Stage 0 and open questions.

## Motivation

- **Unverified C surface (measured at `2e0271a9`):** Compiler/tooling/LSP/CLI is **150,513 lines** (`compiler/` 117,134; `tooling/` 14,698; `lsp/` 6,740; `cli/` 11,941). `src/runtime/` is **67,723 lines** (`std/` 41,573; `core/` 19,884; `sys/` 2,909; `io/` 2,151; `entry/` 1,206), plus `base/` (8,621) and `abi/` (402).
- **Verifiability gap (verified):** Every `extern fn` into `src/runtime/` is opaque to Manuscript's type, ownership, and effect checkers and to `ms map`. Over half of `src/runtime/` is pure protocol, codec, and algorithmic code (`http`/`h2` 8,091; `bignum`/`decimal` 4,524; `archive`/`compress` 2,327; `json` 2,284; `regex` 1,345; `string`/`unicode`/`sort`) that can be verified directly as Manuscript source.
- **Opportunity to retire C compiler debt (verified):** Rewriting the compiler fixes raw-AST `own`/`lower` drift, whole-program recompilation, multi-round MIR passes, and comment-scraped native signatures instead of porting them verbatim.
- **Non-goals:** Replacing in-process LLVM (`Release`), in-process Cranelift (`Debug`), or child-process `lld`; exposing `unsafe` or raw pointers in user Manuscript; retiring C `ms` before Stage 2 == Stage 3 parity on all six platforms.

## Detailed design

### 1. Compiler architectural improvements (what not to port from C)

1. **Packed SoA typed HIR & MIR (no IR explosion):** C `check` annotates raw AST nodes in `MsFacts` (`src/compiler/check/program.h:61`), causing `own`/`lower` shape disagreements (12 of 18 recent bug-bash memory-safety/ICE fixes; `design/proposals/unified-own-facts.md:9`). Lower `check` directly into fixed-width packed SoA arrays (`tags: List[UInt8]`, `a`/`b: List[UInt32]`, contiguous `extra: List[UInt32]` side pool, cold `spans: List[Span]` — ~9–16 bytes/node, zero per-node heap allocations, O(1) random access, bulk-free drops).
2. **CFG-backed ownership without `own`/`lower` drift:** Run move, borrow, look, and drop analysis on the canonical HIR/pre-elaboration CFG with explicit place operations instead of splitting AST `compiler/own` from MIR `mir_elab`.
3. **Textual stdlib compiled on demand + incremental local cache:** Ship textual `src/stdlib/*.ms` (1.52 MiB) plus a tiny export index (matching `std_index_gen.c`) so `ms search`, `ms lsp`, and diagnostics always have exact source. Compile reached stdlib and user modules on demand into compact SoA HIR/MIR, with an optional local compiler-version-tagged binary cache (`ModuleSummary` + `MIR`) for incremental rebuilds and Z3 proof caching (canonical text printers stay for `--emit`, diffs, and debugging).
4. **Two-pass MIR optimizer over flat indexed MIR:** Build directly around one dominator-order forward pass, one backward liveness/ownership sweep, bottom-up inlining, and template-once fast paths with incremental use counts (`design/proposals/two-pass-optimizer.md:18-21`).
5. **Single-source ABI & native-signature schema:** Replace CMake regex scraping of `ms-sig:`/`ms-op:`/`ms-repr:` comments (`cmake/EmbedNativeSigs.cmake`) and C-only `src/abi/*.h` with one schema generating C kernel headers and Manuscript tables.

### 2. Runtime porting & Trusted Computing Base (TCB) minimization

Split `src/runtime/` (67,723 lines) into three tiers, shrinking unverified C from ~227k lines across the repo to a ~8k–12k-line auditable micro-kernel (~95% reduction):

- **Tier 1 — Pure protocols, codecs & stdlib in `src/runtime/std/` (~25k–30k LOC -> safe Manuscript):** Port `http`/`h2`/`ws`, `bignum`/`decimal`, `archive`/`compress`, `json`, `regex`, `fs_{glob,tree,copy}`, `path_*`, `time_{civil,text,zone}`, `unicode`, `checksum`, `encoding`, and `tls_{pem,dn}` into `src/stdlib/` with zero new language features. Replace C `shape_*.c` reflection with compiler-synthesized monomorphized Manuscript methods.
- **Tier 2 — Value/text/sort algorithms in `src/runtime/core/` (~10k–12k LOC -> safe Manuscript):** Port `string_*`, `unicode_*`, `bytes_text`, `num_text`, `sort*`, `list_derive`, and `list_range` into Manuscript core modules.
- **Tier 3 — Minimal C micro-kernel (~8k–12k LOC stays in C, or see Open Question #1):** Keep raw memory/allocator (`alloc`, `obj`/`record`, `List`/`Map`/`Set` raw backing store), fiber/worker scheduler & stack-switch (`sched`, `worker`, `park`, `stack`, `pipe`, `promise`), fault/unwind (`fault`, `unwind`), and thin OS/C-library shims (`runtime/{sys,io,entry}`, POSIX/Win32 syscalls, epoll/kqueue/IOCP, OpenSSL/curl).
- **Performance gate:** Every ported runtime module (especially HTTP/H2, JSON, strings, regex) must match C within `bench/perf/` baselines before deleting its C implementation (owner standing rule: natural Manuscript is as fast as checked C).

### 3. Compiler boundary, FFI shims, and Stage 0 prerequisites

- **Moves to `compiler/` workspace:** `syntax`, `project`, `natives`, `check` (typed HIR), `own`, `lower`, `mir`, two-pass `opt`, `emit`, `emit_cl`, `link`, `tooling`, `lsp`, `cli` (`[workspace]` enforces downward-only layers natively).
- **Two thin C FFI shims (`--link`, reusing `libms_base.a` already in the Manuscript runtime):**
  - `src/compiler/llvm/llvm_shim.{h,c}` (`ms_llvm_shim`): `ms_llvm_shim_load`, `ms_llvm_shim_compile`, `ms_llvm_shim_error` (thread-local error buffer, zero leaks).
  - `src/compiler/emit_cl/cranelift_shim.{h,c}` (`ms_cranelift_shim`): `cl*`/`cl_fn*` cross as opaque `UInt64` handles (avoiding `extern type` `msrt_obj_release`), value handles as `UInt32`/`UInt64`, arrays as flat `List`/`Bytes`.
- **Stdlib perf/memory APIs (verified on `main` at `b1495fa3`):** `#7520` and `#7521` already landed `List.clear`/`truncate`/`append_all`/`drain`, `Map.reserve`, `Set.reserve`, `Bytes.into_string`, `String.into_bytes`, and `BytesBuilder.reserve`/`clear`/`length`/`view`/`get`/`set`/`drain_string`; only `List.reserve` (backing `msrt_list_reserve` already exists in `src/runtime/core/list.h:46`) remains if needed.
- **Stage 0 measurements (measured on Linux x86_64 with `v2026.11.0`):**
  1. **50k-line (101-file) synthetic workspace:** `ms check --only types` 0.68 s / 65 MB RSS; `Debug` (Cranelift) 5.61 s / 280 MB RSS; `Release` (LLVM) 44.94 s / 1,134 MB RSS.
  2. **CLI link footprint (`ms_runtime` vs C `ms`):** 6.31 MB vs 5.59 MB binary; `--version` 15 ms / 9.4 MB RSS vs 3 ms / 9.4 MB RSS; **707 OpenSSL/curl symbols** still linked despite no `net`/`http`/`tls` import (track dead-stripping before cutover).
  3. **End-to-end FFI shims:** Both `ms_llvm_shim` (single + 4× parallel `promise`, 520 B ELF) and `ms_cranelift_shim` (600 B ELF) verified live via `v2026.11.0` `ms build --link` in Debug and Release.
  4. **ABI codegen (`tools/gen-abi.ms`):** Generates type-checked `abi.ms` (105 lines) and `native_sigs.ms` (918 lines) from `src/abi/*.h` and `src/runtime/**/*.h` with `--check` drift verification.

### 4. Lock-free parallel compilation pipeline

Manuscript's `promise(() => ...)` (read-only borrowed captures, owned return, no shared mutable state) parallelizes nearly the entire compiler with zero mutexes and deterministic output:

- **Lex & parse (`syntax`):** Parallel per file into independent `FileAst` + local string tables (replacing C's serial global `MsNames` interner), merged deterministically in module-graph order.
- **Export summaries (`project`, `check` phase 1):** Serial over declarations only, producing immutable `ModuleSummary` tables and a frozen export `NameTable`.
- **Body check → HIR → `own` → `lower`:** Parallel per module in `available_parallelism` worker batches borrowing immutable summaries read-only; each worker reuses one scratch buffer via `clear()` so peak RSS stays $O(\text{cores})$.
- **Optimize & emit (`opt`, `emit`, `emit_cl`):** Parallel per function/SCC in `opt`, parallel per LLVM unit in `emit` (`llvm_compile` is thread-safe after `llvm_load`), and per-worker `cl_fn` builders into Cranelift's worker pool in `emit_cl`. Stage 0 verifies CPU-bound `extern fn` scaling inside `promise`.

### 5. Formal-verification readiness (Z3 / SMT foundation)

Design the self-hosted IRs so a future `compiler/verify` workspace member (calling a thin `z3_shim.c` via `--link`, mirroring `llvm_shim.c`) plugs in with zero rewrite:

- **Explicit, total HIR/MIR operations:** Encode every overflow check, bounds check, division check, implicit conversion, and left-to-right evaluation order explicitly in HIR/MIR so VC generation needs no syntactic guessing and proven obligations can feed back into `opt` to elide checks.
- **Aliasing-free mutation in HIR:** Preserve `var` ownership identity and borrow-end write-back points cleanly in HIR/CFG; Manuscript's exclusive `var` + immutable borrow model translates straight into pure functional SMT updates without heap-aliasing axioms.
- **First-class purity & modular summaries:** Record transitive purity (total pure / partial pure / effect set) and extensible per-function contract slots in `ModuleSummary` so modular verification never re-analyzes callees and only pure functions enter specs.
- **Exact spans & deterministic IR:** Keep `(file_id, byte_start, byte_end)` spans and local names through HIR/MIR for actionable counterexample diagnostics, and keep every pass deterministic (no hash-order leakage) so SMT queries are 100% reproducible.
- **Minimal axiomatized TCB:** Porting Tier 1–2 runtime modules into Manuscript lets the verifier check them directly, leaving only a small axiomatized spec surface for the Tier 3 micro-kernel (`List`/`Map`/`Set`/`Bytes`).

### 6. Bootstrap and CI protocol

```text
Stage 0 (pinned release ms) --builds--> Stage 1 (ms1) --builds--> Stage 2 (ms2) --builds--> Stage 3 (ms3)
                                                                      |                         |
                                                                      +--- identical output ----+
```

- Pin the upcoming C `ms` release in `cmake/toolchain/ms-bootstrap.lock` (matching `lld.lock`/`llvm-lib.lock`/`cranelift-lib.lock`) to avoid dual-compiler lockstep maintenance.
- PR CI runs one stage + `conform` + `lint` + `repo-check` under 600 s; full Stage 1 -> Stage 2 -> Stage 3 fixed-point verification runs on `main` and `ci.yml` (`platforms: all`).

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/abi/`, `tools/gen-abi.ms`, `cmake/EmbedNativeSigs.cmake` | Unified ABI & native-sig schema generating C kernel headers + `.ms` tables + stdlib index | `ctest`, `repo-check` drift check |
| `src/compiler/{llvm,emit_cl}` | Standalone `extern fn`-callable `llvm_shim.c` and `cranelift_shim.c` | C unit test + `--link` smoke test |
| `compiler/` (new workspace) | Clean-slate Manuscript compiler (`syntax`..`cli` with typed HIR, summaries, two-pass `opt`) | Differential tests vs released `ms`; `conform`, `lsp_*`, `leak_check` |
| `src/stdlib/`, `src/runtime/{std,core}` | Port Tier 1–2 runtime modules into verified Manuscript; shrink C to minimal micro-kernel | `conform`, `leak_check`, `bench/perf/` parity |
| `cmake/toolchain/ms-bootstrap.lock`, `.github/workflows/ci.yml` | Pin Stage 0 release; stage embeds; add `main`/dispatch fixed-point bootstrap job | `make verify-full`, `ci.yml` (`platforms: all`) |

## Alternatives considered

- **Do nothing (stay in C):** Zero bootstrap complexity, but leaves 227k lines outside Manuscript, keeps C debt, and preserves a 67.7k-line opaque runtime TCB.
- **Self-host compiler only, keep all 67.7k lines of `src/runtime/` in C:** Smaller scope, but leaves `http`/`h2`, `json`, `regex`, `bignum`, `archive`, and `string` as an unverified C black box.
- **1:1 mechanical port of C compiler:** Faster initial translation, but copies known C debts (`MsFacts` raw-AST drift, whole-program rebuilds, multi-round optimizer) into Manuscript.

## Stages

1. **Stage 0 (Feasibility & Foundation Gate):** Pin the upcoming `ms` release in `ms-bootstrap.lock`; benchmark 70k-line compile time and `ms_runtime` footprint; build `llvm_shim.c`, `cranelift_shim.c`, unified ABI codegen; verify LSP stdio parity.
2. **Stage 1 (Clean Frontend & Tooling):** Build `syntax`, `project` (module summaries), `check` (typed HIR), `own` (HIR/CFG), and `tooling` in `compiler/`; gate on 100% `tests/conformance/` check/format parity against released `ms`.
3. **Stage 2 (Two-Pass Backend, Linker, LSP & CLI):** Build `lower`, flat indexed `mir`, two-pass `opt`, `emit`, `emit_cl`, `link`, `lsp`, and `cli`; gate on 100% `conform`, `lsp_sweep`, `lsp_parity`, `leak_check`, and `dist-check`.
4. **Stage 3 (Fixed-Point Bootstrap & Compiler Cutover):** Verify Stage 2 == Stage 3 on all six platforms (`ci.yml` `platforms: all`), switch default `ms` builds to `compiler/`, and retire `src/{compiler,tooling,lsp,cli}`.
5. **Stage 4 (Runtime TCB Minimization — can overlap Stages 1–3):** Port Tier 1 (`runtime/std/`) and Tier 2 (`runtime/core/`) modules into verified Manuscript one domain at a time, each gated by `conform`, `leak_check`, and `bench/perf/` parity, shrinking C to the minimal micro-kernel.

## Open questions

1. **Runtime kernel boundary (Tier 3, after compiler cutover):** Should we (a) keep a ~8k–12k-line auditable C micro-kernel for raw memory, `List`/`Map`/`Set` backing stores, scheduler/stack-switch, fault unwind, and OS/OpenSSL/curl wrappers (no unsafe Manuscript dialect), or (b) add compiler-internal-only raw-memory/atomic intrinsics so `List`/`Map`/`Set` and scheduler logic also move to Manuscript (shrinking C to ~3k–5k lines of OS/stack-switch/C-lib glue)? *Recommendation:* Start with (a) in Stage 4 to eliminate ~85% of runtime C with zero language additions, then evaluate (b) once the compiler is self-hosted.
2. **No-regression enforcement gate:** Hard gate on ≤ 1.0× C `ms` wall time and peak RSS on `conform` + 70k-line workspace builds, zero `bench/perf/` regression on every ported runtime module, and `--gc-sections` stripping unused OpenSSL/curl code from `ms`. Should we track peak RSS automatically in `tools/scaling-check.ms` / CI? *Recommendation:* Yes — add wall-time + peak-RSS baselines in Stage 0 before Stage 1 begins.
3. **Post-cutover bootstrap chain:** Update `ms-bootstrap.lock` on each self-hosted release while keeping the final C release tagged in git history? *Recommendation:* Yes.
