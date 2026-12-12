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
