# Simd

`Simd[T, N]` kernels: a 16-lane Levenshtein distance. One query is compared with 16 equal-length candidates at once; lane k of every vector is candidate k, so each row of the dynamic-programming table is a `Simd[Int16, 16]` and one step is `equal_lanes`, `select`, `add` and `min` with no per-lane branches. The scalar twins run the same recurrence one pair at a time ([`main.ms`](main.ms) `scalar`, [`levenshtein.c`](levenshtein.c) at `clang -O3`). The checksum of all three is the same.

```sh
ms run bench/perf/simd/main.ms --build-type release [--cpu native]   # scalar and simd, microseconds
clang -O3 -o /tmp/levc bench/perf/simd/levenshtein.c && /tmp/levc
```

Compare only runs from the same machine. The default target CPU is x86-64 (SSE2), so a 16-lane `Int16` vector is two 128-bit registers (`paddw`, `pminsw`, `pcmpeqw`); `--cpu native` lets LLVM use the machine's registers: on this AVX2 machine the 16 lanes become one 256-bit register (`vpaddw`, `vpminsw`, `vpcmpeqw` on `ymm`, checked with `objdump`). NEON, checked by compiling the same optimized IR for aarch64 (`ms build bench/perf/simd/main.ms --emit ir --opt | llc -mtriple=aarch64-linux-gnu`): the 16 lanes become `add`, `smin` and `cmeq` on `v.8h` registers (two per vector). The IR also compiles with `llc` for the x86-64 and arm64 targets of macOS and Windows. Timing on arm64 is not measured.

## 2026-12-12 (first run)

`claude/project-thread-gb80od` on top of 10eca863; linux/amd64, Intel Xeon at 2.10 GHz, four vCPUs, one thread; clang 18 `-O3` for C; Release (LLVM). 2000 rounds of 16 pairs of 64 characters, median of 5, microseconds, lower is better.

| Kernel | us | against ms scalar |
| --- | ---: | ---: |
| ms scalar (`List[Int]` row) | 322184 | 1.0x |
| C scalar (`uint64_t` row) | 145336 | 2.2x |
| ms `Simd[Int16, 16]` | 19396 | 16.6x |
| ms `Simd[Int16, 16]`, `--cpu native` (AVX2) | 16223 | 19.9x |

The 2026-12-12 rows use revision 10eca863 for the first three and the merge of main with PR 8876 for the `--cpu native` row.

## 2026-12-12 (stdlib byte scans)

Same machine; Release and ReleaseFast, default and `--cpu native`; best of 7, microseconds, old `ms` against new. Kernels: `src/stdlib/internal/text/scan.ms` (32 bytes per step through `Bytes.load`, `bitmask` and `trailing_zeros`, scalar tail). Release, default target:

| Case | before | after |
| --- | ---: | ---: |
| `utf8.is_valid`, 1.1 MB ASCII | 620 | 45 |
| `utf8.is_valid`, 1.2 MB mixed | 879 | 132 |
| ascii decode, 1.1 MB | 199 | 99 |
| `json.parse`, string-heavy | 2257 | 1558 |
| `json.stringify`, string-heavy | 3910 | 2073 |
| `quote_text`, 1.1 MB plain | 947 | 199 |
| `BitSet.is_empty`, 2M words | 1705 | 539 |

ReleaseFast and `--cpu native` are never slower. Tried and dropped: `BitSet` union and the other merges (no change, allocation bound).

## 2026-12-12 (lane shuffles, chacha20, hex, image)

Same method; Release, default target, best of 7, microseconds. Lane shuffles: `rotate_lanes`, `reverse_lanes`, `interleave_low/high`, `even_lanes`, `odd_lanes`.

| Case | before | after |
| --- | ---: | ---: |
| ChaCha20, 1 MB (4 blocks per step) | 5608 | 2800 |
| ChaCha20-Poly1305 seal, 1 MB | 8831 | 4555 |
| `hex_encode`, 1.1 MB | 1270 | 656 |
| `hex_decode`, 2.2 MB | 1295 | 453 |
| `Image.flip_vertical`, 2000x2000 RGB | 4942 | 2787 |
| `List.repeated`, 2.2 MB | 1047 | 352 |

No change, left alone: base64, `Image.flip_horizontal`, `Image.convert`, `List` sum/index_of/contains (memory bound).

## 2026-12-12 (blake2, html escape, ChaCha20 reverted)

Release, default target, best of 7, microseconds. ReleaseFast and `--cpu native` give the same ratios.

| Case | before | after |
| --- | ---: | ---: |
| `blake2b`, 1 MB | 9871 | 3786 |
| `blake2s`, 1 MB | 17655 | 7310 |
| `html.escape`, 900 KB plain | 590 | 76 |
| ChaCha20-Poly1305 seal, 1 MB | 8562 | 6995 |

The BLAKE2 gain is not SIMD: the old code built the schedule and four index lists per mixing step and read each word byte by byte. It now uses a constant schedule and `Bytes.int64_le`. `html.escape` finds the next special byte with `first_html_special` (32 bytes per step). The Poly1305 gain is a block `view` in place of a copy.

The four-block `Simd[UInt32, 4]` ChaCha20 measured slower (6.7 ms against 5.4 ms) and was removed: the rounds are cheap, but pulling bytes out of the lanes needs a scalar pass, and `Simd` has no lane-to-byte cast. Also tried and dropped: percent-decoding by runs (3034 us against 1396 us on text that is mostly escapes).
