# Move `Map[K, V]` and `Set[T]` to Monomorphized Stdlib Records

## Problem

`Map[K, V]` and `Set[T]` are currently `extern type` compiler builtins (`MK_OBJ` with `MIR_OBJ_COLLECTION`) backed by type-erased C routines in `src/runtime/core/map.c` (`294 LOC`) and `src/base/map.c`. Every operation passes `MsTypeDesc` pointers for key and value types and dispatches `hash`, `equal`, `copy`, and `drop` through indirect function pointers (`ms_slot_hash`, `ms_slot_equal`, `ms_slot_copy`, `ms_slot_drop`).

Additionally, `MsMap` carries a 7th word (`const MsTypeDesc *desc`, making `sizeof(MsMap) == 56`) whose only remaining writer in the repository is `msrt_map_stamp` in `src/runtime/std/shape.c:432`. Every map and set operation already receives its key descriptor from the caller, so `MsMap.desc` wastes 8 bytes on every map/set header and adds a branch (`map->desc != NULL ? map->desc : key`) to every lookup and mutation.

## Design

### Stage 1: Shrink `MsMap` from 56B to 48B (Drop `MsMap.desc`)

1. Remove `const MsTypeDesc *desc` from `MsMap` (`src/base/map.h`), delete `ms_map_key_desc` and `msrt_map_stamp` (`src/runtime/core/map.{h,c}`), and remove the `msrt_map_stamp` call in `src/runtime/std/shape.c`.
2. Update `MIR_MAP_WORDS` from `7` to `6` (`src/compiler/mir/mir_layout.{h,c}`), `src/abi/abi.h` (`sizeof(MsMap) == 48`), `src/stdlib/internal/abi/types.ms`, and `tools/ms1/emit/src/emit_llvm.ms` (`%MsMap = type { ptr, ptr, i64, i64, i64, i64 }`).
3. Update indirect-record header presence checks in `src/compiler/emit/emit_values.c` (`header_store`) and `src/compiler/emit_cl/cl_module.c` to test `slots | index` (words 0 and 1) instead of `word 0 | word (MIR_MAP_WORDS - 1)`.

### Stage 2: Monomorphized `Map[K, V]` and `Set[T]` over Safe Opaque `Table[E]`

Following the same safety invariant established for `List[T]` and `Bytes` (`Buf[T]` in `src/stdlib/internal/runtime/buf.ms`):

1. **Safe opaque backing table (`src/stdlib/internal/runtime/table.ms`):**
   - Define `export opaque type Table[E]` with the exact 48-byte `MsMap` layout:
     ```manuscript
     export opaque type Table[E] {
     	slots Ptr[E]? = null
     	index Ptr[UInt64]? = null
     	len UInt = 0
     	used UInt = 0
     	cap UInt = 0
     	mask UInt = 0
     }
     ```
   - All slot and index accesses are bounds-checked inside `table.ms` (`slot < used`, `bucket <= mask`). High-level `Map` and `Set` methods never perform unchecked pointer indexing.
   - Entry records `MapSlot[K, V] { hash UInt64; key K; value V }` and `SetSlot[T] { hash UInt64; key T }` match `ms_map_layout_of` alignment and offsets, preserving ABI compatibility with `shape.c` (JSON/reflection/`to_string`), `const_map` (`.rodata`), and `msstd_process_environment_map`.
   - Preserve static `.rodata` view semantics: when `cap == 0 && len > 0`, `drop()` does not free `slots` or `index`, and any mutating operation copies into owned storage before writing.
2. **Monomorphized `Map[T Hashable, U]` and `Set[T Hashable]`:**
   - Convert `Map` (`src/stdlib/collections/map.ms`) and `Set` (`src/stdlib/collections/set.ms`) from `extern type` to normal records wrapping `Table[MapSlot[T, U]]` and `Table[SetSlot[T]]`.
   - Implement `contains`, `get`, `add`, `add_default`, `remove`, `update`, `merge`, `clear`, `reserve`, `keys`, `values`, `clone`, `equals`, and `fn move drop()` directly in `.ms` using `key.hash()` and `key == slot.key` — zero `MsTypeDesc` indirect calls.
   - Fast-path derived `.hash()` in `src/compiler/lower/lower_list.c` for scalar integers and `String` so common map keys avoid `msrt_slot_hash`.
3. **Compiler and runtime cleanup:**
   - Record `map_key1` / `map_val1` on `MirTypeDef` (mirroring `seq_elem1` for `List[T]`) so `mir_data.c` continues emitting `MS_SHAPE_MAP`, `MS_SHAPE_SET`, and static `const_map` tables without `MIR_OBJ_COLLECTION`.
   - Lower map indexing, map/set literals, `for k, v in m`, and `Map[K, Closeable]` closing (`lower_close.c`) against the stdlib record layout and methods.
   - Remove dead `msrt_map_*` and `msrt_set_*` wrappers from `src/runtime/core/map.c` (retaining only symbols still required by `shape.c`, `system.c`, or `tools/ms1/` linkage until `ms1` migrates).

## Verification

- Stage 1: `ctest --preset ci` (including `base_map` and `std_shape`), `lint`, `docgen --check`, `std_full`, and `tools/ms1/cli/ms.toml` build.
- Stage 2: full CI conformance (`linux-amd64`, `linux-arm64`), zero leaks under `stats` / `leak-check`, `count-check` with zero regressions, and release callgrind on map/set microbenchmarks within `+0.5%` (expected faster for `Int`/`String` and user-struct keys due to inlined hash/equality).
