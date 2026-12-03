# Lookups in `Map[Int, V]` run as an inline probe

ms1 called the runtime's descriptor-driven `msrt_map_get`, `msrt_map_contains` and `msrt_map_get_ptr` for every lookup: about 100 instructions each, with the key-kind dispatch, layout setup and an unwinding check. `map_count_2M` was 2.0x C.

`emit/src/emit_probe.ms` defines one `alwaysinline` function per slot shape (`@.probe_int.<stride>.<value_at>`) that reads the map's memory form and hashes as `src/base/map.h` and `src/base/hash.h` do, and answers the value address or null. `emit_llvm.ms` calls it for `MOP_MAP_GET`, `MOP_MAP_CONTAINS` and the probe of `MOP_MAP_UPDATE` when the key is `Int` and the value aligns to 8 or less. `get` also needs a plain number or flag value, since the runtime copy of a string or list is not a bitwise copy. Result: `map_count_2M` 16.2 ms to 7.3 ms (C `ms` 7.8 ms), callgrind 307 M to 109 M instructions.

- The helper depends on the runtime hash and layout; change them together. A change to `ms_map_layout_of` or `ms_hash_int` is a change to generated code.
- Not covered: `String` keys (a different hash and compare), sets, `Map.set`, `remove`, and the Cranelift backend (Debug builds keep the runtime calls).
- Fixture: `tests/lang/maps/int-key-lookups-across-growth-and-removal.ms`; emitter test in `emit_test.ms`.
