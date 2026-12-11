# src/compiler/emit

MIR to LLVM IR text and native object files (`emit.h`). The emitter reads the in-memory `MirModule`,
writes one or more LLVM modules, and hands them to `compiler/llvm/llvm_inproc.c` (`emit.c`). See the pinned
[LLVM Language Reference](../../../design/references/llvm-langref/index.md) for IR semantics.

- `emit.c`: module/CGU driver, leaves and symbols, static data ops/definitions, declarations, purity hints, C `main`, and object generation (shared symbol naming and fault-table metadata live in `compiler/mirdata/mir_cgu.c` / `mir_symbols.c`).
- `emit_ops.c`: leaf memory operations, arithmetic, compares, checked operations that split a block into pieces, and stack checks.
- `emit_passes.c`: 32-bit narrowing optimization, identity/phi/GEP copy-forwarding, and dead pure register elimination.
- `emit_call.c`: frame slot allocation/pooling and calls of MIR functions, runtime functions, string clone fast-path, and C-ABI structs/variadics.
- `emit_func.c`: terminators, phis, and function emission driver.
- `emit_values.c`: records and one-block `if`, alternatives and optionals, and unchecked list operations.
- `emit_wide.c`: stack cells for values above `wide_leaves`, closures, interfaces/vtables, and string bytes/data.
- `emit_debug.c`: source places (`places`) with `!dbg` locations (`column` = module-wide scope number) and assembly scanning (`llc` `.loc` labels -> `ms_tables`).
