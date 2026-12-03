# A self-referencing optional is one pointer to a block

`type Node { left Node? }` held its optional inline, so the LLVM struct contained itself and `bench/perf/suite/objgraph` did not build. `boxed_opts` (`mir/src/boxing.ms`, stored on `MirModule.boxed_opts`) finds the optionals that reach themselves by value, as C `mir_boxing_opt` does; `is_boxed_opt(module, ty)` asks.

- A boxed `T?` is one pointer, null when absent, to a malloc'd block holding `T`: LLVM `ptr`, Cranelift an 8-byte slot, shape `NULLABLE | HEAP_PAYLOAD` (the runtime already reads it).
- The walk does not follow results and stops at boxed enums and optionals decided earlier. Two records holding each other's optional box one of them, the first in type order.
- `FIELD_ADDR` of a boxed optional's payload (`self.left?.insert(k)`) loads the block address, so the method mutates the node in place.
- Natives with raw `(has, value)` parameters (`NS_HAS_RAW`) take scalar and record payloads only; a boxed optional never reaches them.
- A list or map of optionals (`Map[K, Node?]`) is not covered: C crashes there and ms1 does not flatten `T??` yet.
- Fixture: `tests/lang/optional/recursive-optional-boxed.ms`. Design: `design/proposals/self-host-boxed-optionals.md`.
