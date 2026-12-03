# Sorting with a closure calls the runtime sort

`List.sorted(compare)` and `List.sort(compare)` are one HIR node (`HK_LIST_SORT_CMP`) and one MIR op (`MOP_LIST_SORT_CMP`). Both backends call the runtime's stable sort `msrt_list_sort_in_place` with a per-element-type thunk (`@.sortcmp.T` in LLVM, `sort_thunk` in `cl_rt.ms` for Cranelift) that loads the two elements and calls the closure `{ fn, env }`, which is passed as the sort's environment.

- Before, ms1 expanded these into an insertion sort written in HIR (`emit_list_sort_body`): 20 000 records took 318 ms against 5 ms in C `ms`, and `tests/lang/misc/sort-driftsort-shapes.ms` took 17.7 s against 0.27 s. A loop that grows with the data in desugared HIR is a performance bug; call the runtime.
- `sorted_by_key` still uses the insertion sort (`by_key` in `emit_list_sort_body`); it needs the same thunk with a key function.
- A Cranelift thunk is a local function, so it is declared with the other helpers before any code refers to it (`emit_cl.ms`); declaring one later gave "non-local symbol found at index < sh_info" at link.
- A fault raised inside the compare closure is not caught by `expect_fault` in ms1 yet (same before and after).
