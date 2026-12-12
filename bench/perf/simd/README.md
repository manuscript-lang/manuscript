# Simd

`Simd[T, N]` kernels: a 16-lane Levenshtein distance. One query is compared with 16 equal-length candidates at once; lane k of every vector is candidate k, so each row of the dynamic-programming table is a `Simd[Int16, 16]` and one step is `equal_lanes`, `select`, `add` and `min` with no per-lane branches. The scalar twins run the same recurrence one pair at a time ([`main.ms`](main.ms) `scalar`, [`levenshtein.c`](levenshtein.c) at `clang -O3`). The checksum of all three is the same.

```sh
ms run bench/perf/simd/main.ms --build-type release     # scalar and simd, microseconds
clang -O3 -o /tmp/levc bench/perf/simd/levenshtein.c && /tmp/levc
```

Compare only runs from the same machine. The default target CPU is x86-64 (SSE2), so a 16-lane `Int16` vector is two 128-bit registers (`paddw`, `pminsw`, `pcmpeqw`); wider registers (`vpaddw` and `vpminsw` on AVX2, `add`, `smin` and `cmeq` on NEON) wait for a target-CPU option.

## 2026-12-12 (first run)

`claude/project-thread-gb80od` on top of 10eca863; linux/amd64, Intel Xeon at 2.10 GHz, four vCPUs, one thread; clang 18 `-O3` for C; Release (LLVM). 2000 rounds of 16 pairs of 64 characters, median of 5, microseconds, lower is better.

| Kernel | us | against ms scalar |
| --- | ---: | ---: |
| ms scalar (`List[Int]` row) | 322184 | 1.0x |
| C scalar (`uint64_t` row) | 145336 | 2.2x |
| ms `Simd[Int16, 16]` | 19396 | 16.6x |
