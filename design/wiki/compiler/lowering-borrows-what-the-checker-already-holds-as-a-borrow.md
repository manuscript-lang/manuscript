[Wiki](../index.md) › [Compiler and build](index.md)

# Lowering borrows what the checker already holds as a borrow

Decision: container reads and `hold`/`&T` results the ownership checker holds as lexical borrows must not copy (`src/compiler/lower/lower_conv.c`, `lower_native*.c`). Lowering reads entries in place (`msrt_map_get_ptr`, `list.get.u`) and wraps nullable borrows in `opt.view` (a borrowed optional that is never dropped), while boxed recursive optionals use `opt.view_at(addr)` (`elem_origin`, `list.addr`).

- **Indexing:** `m[k]` read as a borrow (a receiver such as `m[k].append(x)`, a field read) views the entry through `msrt_map_get_ptr`; only an owned read copies. A copying read there made appends to a `Map[K, List[V]]` group quadratic (element-types `nested-generics`, 2026-11-29).
- **Interfaces:** Converting a borrowed value to an interface builds a view (`iface.borrow`, vtable tag 1) that frees only the box on drop, except mutating (`var fn`) interfaces which keep copying.
- **Strict-copy gate:** Lowering fails the build (`MS_COPY_PROBE=strict` or implicit-copy error) whenever a borrowed place reaches an owning position without a declared copy. Fix gaps by: (1) teaching ownership/borrowing to track the borrow, (2) moving at last use, or (3) emitting an explicit `.clone()` or declared copy.
- **Match payloads:** the checker alone decides whether an arm owns its payload: a subject that is an owner (a local, or a `move` parameter) at its last read gets `facts->last` and its payload names join `owners` (`own/moves.c`); `lower_match.c` only reads that mark, and leaves a resource instance to its slot take. Lowering once re-derived "owned local" itself and bound a `move` parameter's payload as a view (#7403).
- **Native borrow declarations & taint:** Native borrowing operations (`view`, `split`, `lines`, `chars`, `keys`, `values`, `slice`) are declared in `src/stdlib/*.ms` and classified by `src/compiler/own/result_borrows.c`, never matched by name in C. Copy elision (`opt_copyelim.c`) taints memory addresses holding views (`cpe_view_tainted`) so loops over `split` do not elide `.clone()`.

Apply when: adding a lowering path for an accessor result, payload binding, `opt.view`, or `result_borrows` rule.
Evidence: `src/compiler/own/result_borrows.c`, `src/compiler/opt/opt_copyelim.c`, [fixture](../../../tests/lang/ownership/borrowed-container-reads.ms), [proposal](../../proposals/borrowed-results.md).
Verify: `ms build --emit mir` shows `msrt_map_get_ptr` and `opt.view` (no `msrt_map_get`); `make copy-check` passes.
