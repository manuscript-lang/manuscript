[Wiki](../index.md) › [Runtime](index.md)

# `main` skips plain frees at exit, and the stack limit lives in the region

Verified: freeing huge structures at `main` exit is gated behind `msrt_exit_frees` (`src/compiler/opt/opt_exit_drops.c`), while the `stats` preset (`make leak-check`) and `MS_FREE_AT_EXIT=1` enable exit frees so heap-leak checks observe zero live blocks (`release_process_memory` in `src/runtime/entry/start.c`, `ctest -R leak_check`).

- `lastuse` runs before `exit_drops` (#7185) so plain temporaries and `MIR_OBJ_VALUE` objects (`BigInt`) free at last use inside `main`, keeping peak RSS and unwind code size bounded; closures, interface values, and `MIR_OBJ_HANDLE` are never gated (`mir_drops_plain_memory`).
- The stack recursion limit lives in the region cell (`STACK_LIMIT_CELL`); `publish_region` updates segment cells on task switches, and cyclic self-recursive functions keep `depth.enter` on cycle back-edges (`il_cycle_breakers`).
- Natives that take owned values and fault on bounds carry `@checks=<native>` (`fn_native_precheck`), and in-place mutators carry `@keeps` so fault exits never leak or double-close.

Apply when: changing exit cleanup, `opt_exit_drops.c`, `STACK_LIMIT_CELL`, `@checks`/`@keeps` natives, or leak checks.
Evidence: `src/compiler/opt/opt_exit_drops.c`, `src/runtime/entry/start.c`, `cmake/LeakCheck.cmake`.
Verify: `ctest -R leak_check`, `make leak-check`, `tests/lang/stdlib/main-temporaries-free-at-statement-end.ms`.
