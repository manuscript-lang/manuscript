[Wiki](../index.md) › [Compiler and build](index.md)

# A negative list index counts from the end in both backends

- `xs[i]`, `xs[i] = v` and element addresses resolve a negative index to `i + len` before the bounds check (`emit_index_check` in `emit_llvm.mn`, `emit_list_elem_ptr` in `cl_inst.mn`); one still outside faults with the index it was given. ms1 once faulted on any negative index at run time; a literal `xs[-1]` is folded elsewhere, so only a computed index showed it.
- Emit the in-range test as a branch with weights and a phi, not a select: the select form made `matmul_200` 2.3x slower, because LLVM could not prove `i + len` unreachable for a counter known non-negative.
- Test: `tests/lang/lists/index-from-the-end-at-run-time.mn`.
