[Wiki](../index.md) › [Compiler and build](index.md)

# Error is inline (11 words); indirect `Error` was rejected

Verified: `TypeDef.indirect` exists in MIR and both emitters, but nothing sets it — `Error` is **inline** (11 words; `T!` is ~97 bytes).

- **Why indirect `Error` was rejected:** prototyping `indirect` on `Error` was flat on the suite, grew recursive frames (`0x68` → `0x98`), paid a heap allocation per error, and ran 2x slower on `errors_50M`. The actual slowdown on `errors_50M` was re-reading the unwinding flag after `msrt_map_new` ([fixed in mir-optimizer](mir-optimizer.md); callgrind 70.83M vs 70.62M). Revisit only with a realistic fallible workload that gains; if ever re-enabled, fix `type.set` put-back double-free (`mir_lower_ops.c`), null-guard drop glue, and add boxed-collection support to the shape walker.
- **Temporary slot sharing (`emit_slot_pool`, `compiler/emit/emit_cx.h`):** block-confined temporaries share one slot; any slot whose address escapes, crosses a block, or is held by the runtime past a call keeps its own. Verify with `MS_POISON_SLOTS=1` (`make poison-check`).
- **Empty maps & park frames:** an empty map is seven zero words (`runtime/core/map.c`), so building an `Error` needs no call or 56 B slot. Mark cold/heavy helpers `noinline` on park paths (`switch_away`, promise wait) so LLVM does not bloat every parked task's stack frame.
