[Wiki](../index.md) › [Compiler and build](index.md)

# Error is an indirect record, one pointer wide

Verified (2026-11-29): the C port reads `TypeDef.indirect` in MIR, both emitters and the shape table, but nothing sets it, so `Error` is inline (11 words) and `T!` is about 97 bytes. Everything below about the indirect representation describes the Rust port.

A prototype that set the flag (in `lower_record`) made a three-stage `map` stream 10% faster, but it was rejected. The suite under callgrind was flat, a fallible recursive frame grew from 0x68 to 0x98, and every `Error` paid an allocation. Review also found two problems. `xs[0].details.clear()` on a list element moved the field out and then put it back with `type.set`, whose expansion drops the old field (`mir_lower_ops.c`), so it double-freed. Drop glue also needed a null check for a blank `Error` put back into a cell. Revisit only with a realistic fallible workload that gains, and avoid dropping a moved-out field on put-back (`type.set` without prior drop).

Verified (2026-12-09): with `Error` the only failure, `errors_50M` first ran 1.4x slower than with a one-word custom error. The size of `Error` was not why: setting the flag made it 2x slower still. Building an `Error` calls `msrt_map_new`, lowering tests the unwinding flag after it, and after inlining every caller re-read the flag on its success path. [The unwinding flag is clear in normal code](the-unwinding-flag-is-clear-in-normal-code.md) removed that. Callgrind, 5M iterations: 70.62M instructions with a custom error on `main`, 70.83M with `Error`; the 0.3% is the failure path building and dropping the `Error`. Marking `msrt_map_new` a leaf looks like the fix and is not: it removes the test whose passing edge gives LLVM the fact, and the count rises to 80.8M. Read the MIR and count instructions before blaming layout.

## Temporary slots are shared between blocks

Verified: the emitter gives block-confined temporaries one shared slot (`emit_slot_pool`, `compiler/emit/emit_cx.h`); a slot whose address is stored, returned, branched with or used in a second block keeps its own. Do not share a slot where the runtime keeps the address past the call (a task argument): sharing a slot the runtime held crashed the HTTP e2e fixtures with SIGSEGV. `MS_POISON_SLOTS=1` (`make poison-check`) fills dead slots and catches stale views.

## Empty maps and the park path

An empty map is seven zero words, so building an `Error` needs no call or 56 B slot (`runtime/core/map.c`). Frames that stay on the stack while a task parks (`switch_away`, promise wait) were 208 to 784 B and are now about 100 B: mark cold or heavy helpers `noinline`, because LLVM sizes a frame for the largest inlined path and every parked task pays for an inlined cold path.

## A collection field in an indirect record is a nullable pointer

Rust port only: the C runtime shape walkers have no boxed-collection case, so JSON of an `Error` with such a field crashes. Remove the emitter half (`header_store`, `MOP_Free` with a field immediate) if the flag is ever set again.
