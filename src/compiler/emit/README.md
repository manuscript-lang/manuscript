# src/compiler/emit

MIR to LLVM IR text and native object files (`emit.h`). The emitter reads the in-memory `MirModule`,
writes one or more LLVM modules, and hands them to `compiler/llvm/llvm_inproc.c` (`emit.c`). See the pinned
[LLVM Language Reference](../../../design/references/llvm-langref/index.md) for IR semantics.

- `emit_mem.c`: leaves, names, loads, stores, and static data. A MIR value is a run of SSA registers.
- `emit_ops.c`: arithmetic, compares, checked operations that split a block into pieces, and cancellation tests.
- `emit_passes.c`: 32-bit narrowing optimization and dead pure register elimination.
- `emit_call.c`, `emit_c_call.c`: calls of MIR functions, runtime functions, and C-ABI structs/variadics.
- `emit_func.c`, `emit.c`: terminators and phis, one function, module/CGU driver, declarations, purity hints, C `main`, and object generation (shared symbol naming and fault-table metadata live in `compiler/mir/mir_cgu.c` / `mir_symbols.c`).

- `emit_values.c`, `emit_containers.c`: records and one-block `if`, alternatives and optionals, unchecked list operations, string bytes/data, closures, interfaces, and vtables.
- `emit_wide.c`, `emit_copies.c`: stack cells for values above `wide_leaves` and copy-forwarding across registers/pointers.
- `emit_debug.c`: source places (`places`) with `!dbg` locations (`column` = module-wide scope number) and assembly scanning (`llc` `.loc` labels -> `ms_tables`).
