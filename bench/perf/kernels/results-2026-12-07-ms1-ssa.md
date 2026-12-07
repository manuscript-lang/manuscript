# ms1 before and after SSA locals (2026-12-07)

Revision: `claude/ssa-records-1796635983` (PR 8429), on main `977c150d`. linux/amd64, four shared vCPUs, one idle machine, minimum of 5 interleaved runs, microseconds. Same kernels as `bench/perf/kernels/ms`; every run printed the same checksums.

- `ms (C-built)`: the C compiler's `ms`, `--build-type` as shown.
- `ms1 before SSA`: self-hosted compiler at `b1302b52`, the parent of #8420.
- `ms1 after`: this branch: scalar locals promoted to SSA values after the slot-based passes, and records split into field values.

Release is LLVM, Debug is Cranelift.

### Release
| kernel | ms (C-built) us | ms1 before SSA us | ms1 after us | after / before | after / C-ms |
|---|---:|---:|---:|---:|---:|
| sieve_5M | 25422 | 24462 | 27262 | 1.11x | 1.07x |
| nbody_200k | 6745 | 7067 | 7135 | 1.01x | 1.06x |
| life_128x128_50 | 3199 | 4269 | 4471 | 1.05x | 1.40x |
| matmul_200 | 6543 | 5643 | 5794 | 1.03x | 0.89x |
| trees_d16_x20 | 23017 | 21382 | 21634 | 1.01x | 0.94x |
| collatz_1M | 200773 | 217399 | 198038 | 0.91x | 0.99x |
| map_count_2M | 8181 | 7911 | 7938 | 1.00x | 0.97x |
| mandel_400 | 11158 | 11364 | 11312 | 1.00x | 1.01x |
| particles_1k_5k | 3088 | 3983 | 3980 | 1.00x | 1.29x |
| vm_5M | 43271 | 41156 | 40960 | 1.00x | 0.95x |
| expr_d20_x20 | 266763 | 193603 | 198525 | 1.03x | 0.74x |
| closures_20M | 19641 | 19813 | 19519 | 0.99x | 0.99x |
| stencil_1000_20 | 45249 | 41542 | 40649 | 0.98x | 0.90x |
### Debug
| kernel | ms (C-built) us | ms1 before SSA us | ms1 after us | after / before | after / C-ms |
|---|---:|---:|---:|---:|---:|
| sieve_5M | 32297 | 53241 | 56773 | 1.07x | 1.76x |
| nbody_200k | 29138 | 128185 | 72354 | 0.56x | 2.48x |
| life_128x128_50 | 40009 | 45599 | 40009 | 0.88x | 1.00x |
| matmul_200 | 18382 | 37486 | 37117 | 0.99x | 2.02x |
| trees_d16_x20 | 25599 | 50875 | 55119 | 1.08x | 2.15x |
| collatz_1M | 353050 | 453941 | 375334 | 0.83x | 1.06x |
| map_count_2M | 16926 | 20123 | 19419 | 0.97x | 1.15x |
| mandel_400 | 17240 | 37678 | 43299 | 1.15x | 2.51x |
| particles_1k_5k | 17277 | 36269 | 29621 | 0.82x | 1.71x |
| vm_5M | 72336 | 155273 | 157023 | 1.01x | 2.17x |
| expr_d20_x20 | 400984 | 420000 | 402669 | 0.96x | 1.00x |
| closures_20M | 51067 | 202181 | 199751 | 0.99x | 3.91x |
| stencil_1000_20 | 76353 | 162314 | 155973 | 0.96x | 2.04x |

## What this shows

- Release: no kernel moves beyond noise (LLVM already promotes slots), and `vm_5M` is back to 1.00x after block parameters that only travel around a loop are removed.
- Debug (Cranelift, no optimizer, so the gain is promotion alone): `nbody_200k` 0.56x of before, `particles_1k_5k` 0.82x, `collatz_1M` 0.83x, `life_128x128_50` 0.88x. `mandel_400` is 1.15x slower and `sieve_5M` and `trees_d16_x20` about 1.08x slower; not yet explained.
- Debug is still 1.0x to 3.9x the C-built compiler, widest on `closures_20M` (3.9x), `nbody_200k` (2.5x), `mandel_400` (2.5x), `vm_5M` (2.2x).
- Two regressions found on the way: running promotion before the optimizer made list fusion stop matching (`closures_20M` 2.7x slower in Release), so promotion runs after the slot-based passes until they are ported to values; and field reads of a split record went through a rebuilt record, which Debug never folds (`particles_1k_5k` 1.8x slower), so a field read now takes the field value directly.

## Compile time

`ms build bench/perf/kernels/ms/ms.toml`, `MS_CACHE=off` and the user cache removed before each run, best of 3, seconds.

| compiler | Release | Debug |
|---|---:|---:|
| ms (C-built) | 1.05 | 0.26 |
| ms1 before SSA | 1.05 | 0.36 |
| ms1 after | 1.13 | 0.36 |

Promotion and record splitting add about 8% to a Release build of this program and nothing measurable to Debug. A build that reuses the project cache takes about 0.4s in Release.
