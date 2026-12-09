[Wiki](../index.md) › [Compiler and build](index.md)

# Lowering borrows what the checker already holds as a borrow

Decision: container reads and `hold`/`&T` results the ownership checker holds as lexical borrows must not copy (`src/compiler/lower/lower_types.c`, `lower_native*.c`). Lowering reads entries in place (`msrt_map_get_ptr`, `list.get.u`) and wraps nullable borrows in `alt.view` (of an option) (a borrowed optional that is never dropped), while boxed recursive optionals convert element addresses via `conv` (`elem_origin`, `list.addr`).

- **Indexing:** `m[k]` read as a borrow (a receiver such as `m[k].append(x)`, a field read) views the entry through `msrt_map_get_ptr`; only an owned read copies. A copying read there made appends to a `Map[K, List[V]]` group quadratic (element-types `nested-generics`, 2026-11-29).
- **Interfaces:** Converting a borrowed value to an interface builds a view (`iface.borrow`, vtable tag 1) that frees only the box on drop, except mutating (`var fn`) interfaces which keep copying.
- **Strict-copy gate:** Lowering fails the build (`MS_COPY_PROBE=strict` or implicit-copy error) whenever a borrowed place reaches an owning position without a declared copy. Fix gaps by: (1) teaching ownership/borrowing to track the borrow, (2) moving at last use, or (3) emitting an explicit `.clone()` or declared copy.
- **Match payloads and `for` loop elements:** the checker alone decides whether an arm or loop body owns its bound value: a subject or `List` iterable that is an owner (a local, a `var`, or a `move` parameter) at its last read gets `facts->last` and its payload/element names join `owners` (`own/moves.c`); `lower_stmt.c` and `lower_for.c` read that mark, and `ms_own_closers` runs after `ms_own_moves` so `var` bindings consumed at last read get `MS_CLOSER_MOVED` and disown their slot cleanly (#7403). Also `lower_expr.c` must respect `fn->or_view` before consuming a last-read optional during a `fn_take_field_into_slot` probe.
- **Native borrow declarations & taint:** Native borrowing operations (`view`, `split`, `lines`, `chars`, `keys`, `values`, `slice`) are declared in `src/stdlib/*.ms` and classified by `src/compiler/own/result_borrows.c`, never matched by name in C. Copy elision (`opt_copyelim.c`) taints memory addresses holding views (`cpe_view_tainted`) so loops over `split` do not elide `.clone()`.

Apply when: adding a lowering path for an accessor result, payload binding, `alt.view` (of an option), or `result_borrows` rule.
Evidence: `src/compiler/own/result_borrows.c`, `src/compiler/opt/opt_copyelim.c`, [fixture](../../../tests/lang/ownership/borrowed-container-reads.ms), [proposal](../../proposals/borrowed-results.md).
Verify: `ms build --emit mir` shows `msrt_map_get_ptr` and `alt.view` (of an option) (no `msrt_map_get`); `make copy-check` passes.
