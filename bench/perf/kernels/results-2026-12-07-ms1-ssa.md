# ms1 before and after SSA locals (2026-12-07)

Revision: `claude/ssa-records-1796635983` (PR 8429), on main `977c150d`. linux/amd64, four shared vCPUs, one idle machine, minimum of 5 interleaved runs, microseconds. Same kernels as `bench/perf/kernels/ms`; every run printed the same checksums.

- `ms (C-built)`: the C compiler's `ms`, `--build-type` as shown.
- `ms1 before SSA`: self-hosted compiler at `b1302b52`, the parent of #8420.
- `ms1 after`: this branch: scalar locals promoted to SSA values after the slot-based passes, and records split into field values.

Release is LLVM, Debug is Cranelift.

### Release
| kernel | ms (C-built) us | ms1 before SSA us | ms1 after us | after / before | after / C-ms |
|---|---:|---:|---:|---:|---:|
| sieve_5M | 24636 | 24669 | 25709 | 1.04x | 1.04x |
| nbody_200k | 6442 | 7011 | 7138 | 1.02x | 1.11x |
| life_128x128_50 | 3036 | 4316 | 4429 | 1.03x | 1.46x |
| matmul_200 | 6225 | 5804 | 5789 | 1.00x | 0.93x |
| trees_d16_x20 | 21663 | 21130 | 19993 | 0.95x | 0.92x |
| collatz_1M | 197523 | 216454 | 194772 | 0.90x | 0.99x |
| map_count_2M | 7949 | 7775 | 7718 | 0.99x | 0.97x |
| mandel_400 | 10893 | 11181 | 10868 | 0.97x | 1.00x |
| particles_1k_5k | 3054 | 3865 | 3793 | 0.98x | 1.24x |
| vm_5M | 42724 | 39994 | 46817 | 1.17x | 1.10x |
| expr_d20_x20 | 360569 | 221135 | 234809 | 1.06x | 0.65x |
| closures_20M | 19454 | 19242 | 18793 | 0.98x | 0.97x |
| stencil_1000_20 | 44867 | 42214 | 41139 | 0.97x | 0.92x |
### Debug
| kernel | ms (C-built) us | ms1 before SSA us | ms1 after us | after / before | after / C-ms |
|---|---:|---:|---:|---:|---:|
| sieve_5M | 32415 | 53000 | 51747 | 0.98x | 1.60x |
| nbody_200k | 28955 | 125658 | 122876 | 0.98x | 4.24x |
| life_128x128_50 | 39425 | 44647 | 40231 | 0.90x | 1.02x |
| matmul_200 | 18191 | 37079 | 36790 | 0.99x | 2.02x |
| trees_d16_x20 | 25811 | 51917 | 54020 | 1.04x | 2.09x |
| collatz_1M | 354035 | 431537 | 339683 | 0.79x | 0.96x |
| map_count_2M | 16923 | 19124 | 19398 | 1.01x | 1.15x |
| mandel_400 | 17256 | 36308 | 36272 | 1.00x | 2.10x |
| particles_1k_5k | 17655 | 34424 | 33789 | 0.98x | 1.91x |
| vm_5M | 72798 | 144669 | 163234 | 1.13x | 2.24x |
| expr_d20_x20 | 376908 | 405153 | 393624 | 0.97x | 1.04x |
| closures_20M | 51011 | 193343 | 185980 | 0.96x | 3.65x |
| stencil_1000_20 | 74022 | 160113 | 155603 | 0.97x | 2.10x |

## What this shows

- Release: no kernel changes beyond noise, as expected, since LLVM already promotes slots. `vm_5M` is 1.17x slower on this run and is unexplained.
- Debug: `collatz_1M` 0.79x and `life_128x128_50` 0.90x faster; `vm_5M` 1.13x slower. In Debug the optimizer does not run, so the gains come from promotion alone.
- Debug is still 1.0x to 4.2x the C-built compiler, widest on `nbody_200k` (4.2x) and `closures_20M` (3.7x). Those kernels pass records and lists whole, which stay memory.
- A first version of this change ran promotion before the optimizer. That made `closures_20M` 2.7x slower, because list fusion matches slot patterns. Promotion now runs after the slot-based passes; each pass that is ported to values moves above that line.
- A first version of record splitting rebuilt a record at each whole use. That made `particles_1k_5k` 1.8x slower in Debug, so a record with any use other than a field read stays a slot.

## Compile time

`ms build bench/perf/kernels/ms/ms.toml`, `MS_CACHE=off` and the user cache removed before each run, best of 3, seconds.

| compiler | Release | Debug |
|---|---:|---:|
| ms (C-built) | 1.05 | 0.26 |
| ms1 before SSA | 1.05 | 0.36 |
| ms1 after | 1.13 | 0.36 |

Promotion and record splitting add about 8% to a Release build of this program and nothing measurable to Debug. A build that reuses the project cache takes about 0.4s in Release.
