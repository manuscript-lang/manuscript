[Wiki](../index.md) › [Compiler and build](index.md)

# Stack growth is one MIR stage with two ops, run in every build

Verified (2026-12-03): the self-hosted compiler grows a task's stack through `tools/ms1/mir/src/depth.ms`, not through backend code. A function on a call cycle, or that calls through a closure or interface, starts with `stack.low`; below the limit it runs its shim `<fn>.grow` on a new segment with `task.grow` (`msrt_task_grow`). Both backends only lower the two ops (`emit_llvm.ms`, `cl_inst.ms`).

- The stage runs in `compiler/cli` after the optimizer, not inside `optimize_mir`: Debug skips the optimizer and still needs it.
- The new entry is block 0 and every old block moves up one place. Cranelift emits blocks in order and reads a value before a later block defines it as zero, so the old entry must stay ahead of its successors; appending the old entry as the last block corrupted values.
- The frame record that carries parameters and the result lives in a slot of the checked function (C uses a heap block). A function with no parameters stores nothing: `struct.init` with no fields is an `alloca` in LLVM.
- `frame.ms` bounds a frame (a word per value, each local's slot, by-address call copies). Above 8 KiB a function is checked even if it cannot recurse; above 16 KiB it becomes a stub that checks and calls `<name>.body`, because a frame that big may already sit below the guard page. The bound is an upper estimate shared by both backends, which lay values out differently.
- Not done yet (C does it): descriptor equality and hash glue that the runtime calls back.

Apply when: changing recursion, tasks, `MirBlock` order, or either backend's op lowering.
Evidence: `tests/lang/misc/stack-growth-signatures.ms`, `tools/ms1/mir/src/depth_test.ms`, `design/proposals/self-hosted-stack-growth.md`.
