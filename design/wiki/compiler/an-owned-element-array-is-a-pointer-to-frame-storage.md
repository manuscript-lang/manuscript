# An owned-element array is a pointer to frame storage

Verified: `Array[T, N]` with a `String` or record element lowers to `MK_ARRAY(elem, len)`, one pointer word (`mir_layout.c`). The front end allocates a `Slot` of `N * stride` bytes (`lower_c.c`, `owned_array_lit`); `ArrayGet`/`ArraySet` (declared READS and WRITES, so the optimizer cannot reorder them) lower to `PtrAdd`/`Load`/`Take`/`Drop`/`Put` in `mir_lower_ops.c`, and clone and drop are loops in `mir_glue.c` (`array_glue`). Neither backend has an array case.

Consequence: the pointer dangles once the frame is gone, so the checker rejects such an array as a field or a type argument (`reject_escaping_array`, `resolve.c`), and the verifier rejects a closure or method that returns one. A function result is written into caller-made storage: `mir_array_results` (`mir_array_ret.c`, first in `mir_pipeline_prepare`) adds a leading storage parameter, copies and forgets the returned value, and gives each call a fresh `Slot`. Fields need holders that carry the storage inline (memory-backed records): see the stage 2 revision in `design/proposals/fixed-size-arrays.md`.

An array of C-layout elements (numbers, `Bool`, C structs) keeps the register-bag path and has no such limit. Fixtures: `tests/lang/misc/owned-array.ms` (leak-checked), `tests/diagnostics/types/owned-array-escapes.ms`.
