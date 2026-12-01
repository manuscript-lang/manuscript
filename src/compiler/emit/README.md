# src/compiler/emit

MIR to LLVM IR text and native object files (`emit.h`, `object.h`). The emitter reads the in-memory `MirModule`,
writes one or more LLVM modules, and hands them to `compiler/llvm/llvm_inproc.c` (`object.c`). See the pinned
[LLVM Language Reference](../../../design/references/llvm-langref/index.md) for IR semantics.

- `emit_leaf.c`, `emit_memory.c`: leaves, names, loads and stores. A MIR value is a run of SSA registers.
- `emit_scalar.c`, `emit_checked.c`: arithmetic, compares, checked operations that split a block into pieces.
- `emit_narrow.c`: loop-carried values and sums the program masks to 32 bits, written on `i32` so LLVM vectorizes them.
- `emit_call.c`: calls of MIR functions and of runtime functions.
- `emit_term.c`, `emit_func.c`, `emit.c`, `emit_decl.c`, `emit_entry.c`: terminators and phis, one function, the
  module, its declarations, and the C `main` (shared symbol naming and fault-table metadata live in
  `compiler/mir/mir_tables.c`).

- `emit_record.c`, `emit_option.c`, `emit_list.c`, `emit_string.c`, `emit_data.c`: records and the one-block `if`,
  alternatives and optionals, unchecked list operations, string bytes and constant data, static data.
- `emit_closure.c`, `emit_iface.c`, `emit_task.c`: closures and indirect calls, interfaces, the cancellation poll.

- `emit_debug.c`: source places (`places`): a `!dbg` location per instruction, column = module-wide scope number.
- `object.c`, `asm_scan.c`, `asm_tables.c`: IR to object through `compiler/llvm`; with fault tables, labels functions
  and `.loc` places in the generated assembly and appends `ms_tables` (`mir_fault_tables`).

- `emit_hints.c`: purity (`memory(none)`) and deep-glue (`noinline`) hints, which only speed up LLVM.
