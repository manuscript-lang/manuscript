# Plain list loops

Element-wise loops over `List[T]` (`for i in 0..n: out[i] = ...`) in GFLOPS (one operation per element counts as one flop), higher is better. Four thousand elements per call, so the lists stay in cache; the C versions are the same loops at `-O3` with strict IEEE semantics.

| Kernel | Loop |
| --- | --- |
| `fma32` | `out[i] = a[i] * b[i] + 1.5` over `Float32` |
| `scale64` | `out[i] = a[i] * 2.0` over `Float` |
| `intadd` | `out[i] = a[i] + b[i]` over `Int` (checked add) |
| `stencil` | `out[i] = a[i] + a[i + 1]` |
| `base` | `out[i] = w[base + i] * x[i]` with a loop-invariant `base` |
| `clamp` | `out[i]` is `a[i]` clamped to 0 and 1 |
| `conv` | `out[i] = a[i].to_float() * 0.5` from `Int` to `Float` |
| `dot32` | a `Float32` dot product (a strict-order reduction) |
| `wrap32` | a rolling sum over `UInt32` words wrapped at 32 bits with `(acc + word.to_int() * 31 + round) & 0xFFFF_FFFF`, four rounds (C twin: `uint32_t`) |

Run `ms run bench/perf/tools/listloops.ms -- 7` (best of N). Compare only runs from the same machine.

## Removing `cap == 0` view checks from `Buf` hot writes (2026-12-22)

`perf/list-set-inline` on top of `a5533f7f`; linux/amd64, Intel Xeon 2.30 GHz, four vCPUs, one thread; LLVM 23.1.1; best of 3 (`ms run bench/perf/tools/listloops.ms -- 3`). Removing the redundant `if self.cap == 0 and len != 0 { grow_storage(...) }` branches from `Buf.slot`, `Buf.set_at`, `Buf.replace_at`, and `Buf.swap_at` (mutable `Buf` receivers always own their storage when `len > 0`) restores loop vectorization on `fma32` and `scale64` and cuts `sim` instructions by 18.0% (`2,371M` to `1,944M` Ir) and `hashing` by 6.9% (`1,435M` to `1,336M` Ir):

| Kernel | ms before | ms after | c-sse2 | c-avx2 |
| --- | ---: | ---: | ---: | ---: |
| fma32 | 1.02 | 8.23 | 6.21 | 7.94 |
| scale64 | 0.43 | 3.22 | 2.55 | 3.13 |
| conv | 0.52 | 1.01 | 1.29 | 1.63 |
| clamp | 0.42 | 0.78 | 2.56 | 5.08 |
| intadd | 0.82 | 1.02 | 1.68 | 1.90 |

## Sized-integer loops and `--cpu native` (2026-12-12)

`claude/project-thread-b7pu1r` on top of 10eca863; linux/amd64, Intel Xeon at 2.10 GHz (AVX2, AVX-512), four vCPUs, one thread; LLVM 23.1.1; best of 5. Source: `sized/src/main.ms` (4096 elements, one operation per element; `fma32` counts two). Build each column with `ms build bench/perf/listloops/sized/ms.toml --build-type <type> [--cpu native]`.

| Kernel | Release | ReleaseFast | ReleaseFast `--cpu native` | Release `--cpu native` |
| --- | ---: | ---: | ---: | ---: |
| add32 `Int32` | 1.58 | 14.68 | 19.44 | 1.49 |
| sub16 `Int16` | 1.56 | 26.75 | 37.84 | 1.52 |
| add8 `UInt8` | 1.59 | 44.56 | 41.52 | 1.56 |
| fma32 `Float32` | 21.24 | 20.26 | 28.48 | 28.33 |

- A checked sized add is a 64-bit `sadd.with.overflow` plus a range check with a fault exit; the exit stops LLVM's vectorizer, so `Release` loops over `Int8` to `UInt32` stay scalar at about 1.5 GFLOPS. `ReleaseFast` now wraps a sized result at its own width (a mask or a shift pair, which LLVM reads as a truncation), so the same loops vectorize: 9x to 28x.
- `--cpu native` lets LLVM use AVX2 (`ymm`: 0 instructions in the default build, 208 with it). It helps float loops under `Release` too (`fma32` 21.2 to 28.3).
- Element addresses were already `getelementptr` (the October change above); no further List hoisting or `noalias` was needed for these kernels, since LLVM already vectorizes them past C's speed (`fma32` 12.7 for C at SSE2 in the October run).

## Sums wrapped at 32 bits (2026-12-01)

Issue #7514, `claude/project-thread-613nor` on top of 2e0271a9; linux/amd64, Intel Xeon at 2.10 GHz, four vCPUs, one thread; clang 18 `-O3` for C; LLVM 23.1.1. GFLOPS, higher is better; four operations per element.

| Kernel | ms before | ms after | c-sse2 |
| --- | ---: | ---: | ---: |
| wrap32 | 10.5 | 33.5 | 30.5 |

- The program from the issue (2000 lists of 2000 `UInt32`, 200 rounds): 616 to 661 ms before, about 105 ms after; `clang -O2` on the `uint32_t` twin: about 105 ms. The `int64_t` twin with overflow checks and an `& 0xFFFFFFFF` does not vectorize in clang (about 380 ms), so the checked-C bar is the scalar one.
- Element addresses were not the cause (they were already `getelementptr`). The masked `i64` recurrence is not a reduction to LLVM; `emit_narrow.c` carries it on `i32` ([wiki](../../../design/wiki/compiler/llvm-facts-need-pointer-provenance-and-tbaa-stays-coarse.md)).
- Other kernels in this suite are unchanged (same IR). `bench/perf/suite/hashing` is the one other benchmark whose IR changes: 1,150,607,915 instructions before and after.

## Element addresses as pointer plus offset (2026-10-27)

`claude/project-thread-5wpzrt` on top of 90e401c4; linux/amd64, Intel Xeon at 2.80 GHz (AVX2), four vCPUs, one thread; gcc 13.3.0; LLVM 23.1.1; best of 7 (the `main` column: best of 5, same machine and session).

| Kernel | ms on main | ms | c-sse2 | c-avx2 |
| --- | ---: | ---: | ---: | ---: |
| fma32 | 3.06 | 12.68 | 12.78 | 11.56 |
| scale64 | 1.56 | 5.30 | 3.54 | 3.90 |
| intadd | 1.26 | 1.34 | 2.55 | 2.94 |
| stencil | 1.64 | 4.35 | 3.57 | 6.07 |
| base | 1.63 | 8.61 | 6.48 | 6.06 |
| clamp | 1.48 | 9.91 | 4.25 | 10.87 |
| conv | 1.67 | 3.48 | 1.63 | 2.44 |
| dot32 | 1.65 | 1.66 | 1.66 | 1.67 |

- Release builds emitted every element address as `inttoptr (base + i * size)`; LLVM's loop vectorizer answered "cannot identify array bounds" for each of these loops. Emitting `inttoptr base` plus a `getelementptr` of the scaled index lets it vectorize them (width 4, interleave 2 for `Float32`).
- `intadd` stays scalar: the overflow check is an early exit whose condition LLVM cannot predicate ("Early exit loop with store but no supported condition load").
- `dot32` stays scalar in every language: a strict-order reduction cannot be reassociated without fast-math.
- Loop versioning for bounds checks (one range check before the loop, an unchecked copy behind it) was prototyped and measured: no kernel changed by more than noise, because LLVM already vectorizes loops whose only other exits are `i < len` bounds checks.

## Per-CPU copies of vectorized loops (2026-10-27)

`claude/project-thread-clrilm` on top of 9f41921f; linux/amd64, Intel Xeon at 2.10 GHz (AVX2), four vCPUs, one thread; gcc 13.3.0; LLVM 23.1.1; best of 7, `ms` columns from the same session. "before" is the build without copies, "after" adds an x86-64-v3 (AVX2, FMA) copy of each function that has a loop over list elements with no calls in it, picked at run time by `msrt_cpu_level` (`MS_CPU_LEVEL=baseline` forces the SSE2 copy).

| Kernel | ms before | ms after | c-sse2 | c-avx2 |
| --- | ---: | ---: | ---: | ---: |
| fma32 | 19.55 | 31.23 | 18.04 | 26.04 |
| scale64 | 5.00 | 4.86 | 4.91 | 3.88 |
| intadd | 1.64 | 1.64 | 2.76 | 3.27 |
| stencil | 10.73 | 20.40 | 10.84 | 17.94 |
| base | 10.81 | 18.00 | 9.24 | 15.89 |
| clamp | 10.07 | 17.79 | 4.42 | 8.45 |
| conv | 3.18 | 3.47 | 2.27 | 2.35 |
| dot32 | 2.87 | 2.83 | 2.86 | 2.88 |

- Absolute numbers are higher than the section above because this machine and session differ; compare columns within a table only. With the copies, `ms` is at or above C -O3 AVX2 on every vectorizable kernel here, including `stencil` and `clamp`, where the baseline build trailed it.
- Cost, measured on `bench/perf/stdlib` (a large program): 22 of 1132 functions get a copy; the executable grows from 5.66 MB to 5.78 MB (2%); a release build takes about 21 s against 20 s. Functions with calls in the loop, and loops that do not index lists, get no copy.
- Fault traces: a fault inside the AVX2 copy reports the same frames as the baseline copy (`crates/ms-cli/tests/vectorized_loops.rs`).
- aarch64 and every non-x86-64 target keep one copy; Windows, macOS and Linux x86-64 use the same dispatch.

## Checked `Int` loops: overflow-scan versioning (2026-10-27)

`c/overflow.c`, gcc/clang 18 -O3, same machine; `a[i] + b[i]` over 4096 `int64`, one core, best of 9.

| Loop | SSE2 | AVX2 |
| --- | ---: | ---: |
| checked (early exit on overflow) | 1.53 | 1.45 |
| versioned (overflow scan, then unchecked loop) | 1.80 | 1.73 |
| unchecked | 3.81 | 3.44 |

- Versioning reads every element twice (scan, then add and store), so it cannot pass half the unchecked rate: it gains 17 to 19% over the checked loop, not the 1.5x to 2x that the C reference (2.76 to 3.27) suggests.
- A single pass that stores and ORs the flags would reach the unchecked rate, but it writes `out[i+1..]` before the fault at `i`, which breaks "same stores, same fault". Chunking and rolling back costs the second pass again.
- Decision: not built. A general transformation would need the loop body proved free of side effects other than the stores and `out` proved disjoint from the inputs, for under 20% on one kernel shape.

## Regression guards

- `crates/ms-cli/tests/vectorized_loops.rs` builds an `fma` and a `scale` loop with the LLVM backend and asserts `opt -pass-remarks=loop-vectorize` reports both vectorized. It runs wherever the bundled LLVM tools are available, on every platform CI covers.
- The release workflow runs this suite on the tagged Linux build and keeps the table as the `listloops-<tag>` artifact; compare it with the newest dated section above.
