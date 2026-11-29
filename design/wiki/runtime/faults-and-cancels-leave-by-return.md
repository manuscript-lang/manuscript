[Wiki](../index.md) › [Runtime](index.md)

# Faults and cancels leave by return

Decision (Chinmay, 2026-11-24): posted faults (`ms_fault_post*` -> `MsUnwind.pending`) and cancellations (`ms_cancel_deliver`) set the task's `unwinding` byte and return normally; there is no cleanup stack, `longjmp`, or separate unwind pass. Every compiled call site tests `unwinding` (`fn_unwind_site`) and exits via `fn_unwind_exit` (pause, close scope, resume, `ret undef`). Terminal faults (uncaught `ms_fault`, stack overflow 139, OOM) terminate the process.

- **Callee & guard contract:** A callee that posts consumes nothing the caller still owns; guards (`ms_guard_call`) check `unwinding`, join/cancel promises started above their mark, and propagate the report.
- **Optimizer & compile-time scaling:** `opt_unwind_thread`, `opt_unwind_sites` (also post-inline; `@leaf` externs skip sites), `opt_unwind_pairs`, and `opt_unwind_tails` prune/share cold unwind exits, and `mir_elab_chain.c` shares plain-drop exit chains. Any call that posts (`msrt_panic`, `ms_fault_post*`) must carry `MR_POSTS_FAULT` (`nomerge`) so LLVM does not merge fault sites and shift trace lines.

Apply when: adding a runtime fault, a native that can post/park, or changing unwind lowering/opt passes.
Evidence: `src/runtime/core/unwind.c`, `src/runtime/core/fault.c`, `src/compiler/lower/lower_unwind.c`, `tools/cancel-sweep.ms`.
Verify: `make leak-check`, `make cancel-sweep`, `ctest -R mir_verify`, `tests/lang/functions/long-function-compiles-linearly.ms`.
