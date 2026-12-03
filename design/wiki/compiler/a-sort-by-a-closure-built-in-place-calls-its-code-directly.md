[Wiki](../index.md) › [Compiler and build](index.md)

# A sort by a closure built in place calls its code directly

- `list.sort_cmp` whose closure is a `closure` op in the same function calls `@.sort.<elem>.<code>` (`emit_sort.ms`): the runtime merge sort written out for that element type and comparator. Other closures still use the runtime sort and the `.sortcmp` thunk.
- It tests `unwinding` after each comparison and puts every slot back once on a fault, as `src/base/sort.c` does. Its functions need the frame-pointer attribute, or a fault trace loses the caller of the sort.
- 1M records: 3.27 G to 2.24 G instructions. The comparator is not inlined (its blocks have their address taken); parity with C `ms` needs LLVM inlining: `design/proposals/self-host-llvm-inlining.md`.
