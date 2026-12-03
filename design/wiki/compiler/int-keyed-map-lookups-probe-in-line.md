# Lookups in `Map[Int, V]` and `Map[String, V]` run as an inline probe

ms1 called the runtime's descriptor-driven `msrt_map_get`, `msrt_map_contains` and `msrt_map_get_ptr` for every lookup: about 100 instructions each, with the key-kind dispatch, layout setup and an unwinding check. `map_count_2M` was 2.0x C.

`emit/src/emit_probe.ms` defines one `alwaysinline` function per slot shape (`@.probe_int.<stride>.<value_at>`, `@.probe_str...`) that reads the map's memory form and hashes as `src/base/map.h` and `src/base/hash.h` do, and answers the value address or null. `emit_llvm.ms` calls it for `MOP_MAP_GET`, `MOP_MAP_CONTAINS` and the probe of `MOP_MAP_UPDATE` when the key is `Int` or `String` and the value aligns to 8 or less. `get` also needs a plain number or flag value, since the runtime copy of a string or list is not a bitwise copy. Result: `map_count_2M` 16.2 ms to 7.3 ms (C `ms` 7.8 ms), callgrind 307 M to 109 M instructions.

- The helper depends on the runtime hash and layout; change them together. A change to `ms_map_layout_of` or `ms_hash_int` is a change to generated code.
- The `String` probe hashes and compares as `opt_probe.c` does: strings of up to fifteen bytes from their two words, longer ones folded eight bytes at a time, the rare short text kept outside its words through `msrt_string_hash`; equal words, four overlapping words for 16 to 32 bytes, else `msrt_string_eq`. A 5000-key `update` plus `get_or` loop went 54 ms to 27 ms (C `ms` 38 ms).
- A set is a map with a `Bool` value here, so `contains` on `Set[Int]` and `Set[String]` takes the same probe (`Set[Int]` 2M `add` plus `contains`: 688 M to 460 M instructions; C `ms` 431 M). `add` still calls `ms_map_insert`, which has a fast path only for eight-byte values, so a `Bool` value takes the generic path (143 instructions).
- The probe needs a test that runs under ms1, not only the emitter string test: a missing `%k = load` once reached `main` because CI compiles with C `ms`.
- Not covered: `Map.set`, `remove`, and the Cranelift backend (Debug builds keep the runtime calls).
- Fixtures: `tests/lang/maps/int-key-lookups-across-growth-and-removal.ms`, `string-key-lookups-across-lengths.ms`; emitter test in `emit_test.ms`.
