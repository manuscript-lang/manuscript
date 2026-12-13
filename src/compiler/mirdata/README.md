# src/compiler/mirdata

Everything the backends read besides code, built from a finished `MirModule` (`mir_data.h`, `mir_cgu.h`). Includes only `compiler/mir`.

- `mir_data.c`: descriptor planning, descriptors, shape tables, vtables, globals, unit blocks, long string literals, constant bytes, lists and maps as symbols with relocations.
- `mir_cgu.c`: per-file CGU partitioning, fault tables blob (`msrt_start`), trace metadata, debug scalar info, and canonical order-independent symbol naming.
