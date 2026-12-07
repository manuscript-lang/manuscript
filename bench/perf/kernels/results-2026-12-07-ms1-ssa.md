# ms1 with SSA locals and record splitting (2026-12-07)

Revision: `claude/ssa-sroa` (PR 8428, on PR 8420). linux/amd64, four shared vCPUs, gcc `-O2` for the plain C program, Release builds, minimum of 3 runs, microseconds. `ms(C)` is the C-built `ms`; `ms1` is the self-hosted compiler with scalar promotion and record splitting. Same checksums on every run.

| kernel | C us | ms(C) us | ms1 us | ms1 / C |
|---|---:|---:|---:|---:|
| sieve_5M | 21093 | 88138 | 32016 | 1.52x |
| nbody_200k | 6459 | 10765 | 7564 | 1.17x |
| life_128x128_50 | 34141 | 7960 | 4027 | 0.12x |
| matmul_200 | 7489 | 14639 | 5940 | 0.79x |
| trees_d16_x20 | 46219 | 46522 | 24245 | 0.52x |
| collatz_1M | 179171 | 208936 | 217704 | 1.22x |
| mandel_400 | 11315 | 11151 | 11425 | 1.01x |
| particles_1k_5k | 3987 | 3117 | 3981 | 1.00x |
| vm_5M | 46509 | 43121 | 47102 | 1.01x |
| expr_d20_x20 | 344226 | 315973 | 244687 | 0.71x |
| closures_20M | 64383 | 31975 | 53526 | 0.83x |
| stencil_1000_20 | 26159 | 65273 | 49849 | 1.91x |

The machine was busy at the start of the run (load 5 on four vCPUs), so `ms(C)` is noisier than `ms1`. No `ms1` built before these changes was run, so this table does not show the gain from SSA. `sieve_5M`, `stencil_1000_20` and `collatz_1M` are the widest gaps to C and are the next place to look. Compile time was not measured: repeated builds hit the build cache.
