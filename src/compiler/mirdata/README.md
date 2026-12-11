# src/compiler/mirdata

Everything the backends read besides code, built from a finished `MirModule` (`mir_data.h`, `mir_cgu.h`). Includes only `compiler/mir`.

- `mir_data.c`, `mir_data_const.c`: descriptor planning, descriptors, shape tables, vtables, globals, unit blocks, long string literals, constant bytes and lists as symbols with relocations.
- `mir_cgu.c`: per-file CGU partitioning, fault tables blob (`msrt_start`), trace metadata, debug scalar info. `mir_symbols.c`: canonical order-independent symbol naming.
