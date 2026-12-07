# Self-hosted enums that contain themselves are boxed

ms1 lays an enum out as the tag plus every case's fields, so `enum Tree { Leaf, Node(left, right Tree) }` had infinite size and LLVM rejected it. `tools/ms1/mir/src/boxing.ms` marks an enum `boxed` when a field reaches it by value (through structs, nullables and results; lists, maps, promises and functions already hold a pointer). The same rule as C `ms` (`mir_boxing.c`).

- A boxed enum is one pointer to a malloc'd block of the inline layout. LLVM: `ptr`, size 8, shape `MS_SHAPE_BOXED`. Cranelift: a word holding the block address, so slots copy 8 bytes. A block holds the tag and only its own case's fields (cases overlay after the tag), so a node is as big as its case needs (`boxed_field_offsets`).
- Cases with no fields use a static block in LLVM, so building them allocates nothing and dropping skips `free`.
- Drop glue loops along a last field of the enum's own type, so a long list-shaped value does not recurse.
- Cranelift has no enum drop glue yet. ms1 does not insert drops for these locals yet (ownership drops are the flow-graph work), so values leak until then.
- Fixture: `tests/lang/match/recursive-enum-boxed.ms`. Design: `design/proposals/self-host-recursive-enums.md`.
